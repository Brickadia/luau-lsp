#include "LSP/SemanticTokens.hpp"
#include "LSP/Workspace.hpp"

#include "Luau/AstQuery.h"
#include "LSP/CommentReferences.hpp"
#include "LSP/LuauExt.hpp"

static void fillBuiltinGlobals(std::unordered_map<Luau::AstName, Luau::TypeId>& builtins, const Luau::AstNameTable& names, const Luau::ScopePtr& env)
{
    Luau::ScopePtr current = env;
    while (true)
    {
        for (auto& [global, binding] : current->bindings)
        {
            Luau::AstName name = names.get(global.c_str());

            if (name.value)
                builtins.insert_or_assign(name, binding.typeId);
        }

        if (current->parent)
            current = current->parent;
        else
            break;
    }
}

enum struct AstLocalInfo
{
    // local is self
    Self,
    // local is a function parameter
    Parameter,
};

static lsp::SemanticTokenTypes inferTokenType(const Luau::TypeId ty, lsp::SemanticTokenTypes base)
{
    if (!ty)
        return base;

    auto followedTy = Luau::follow(ty);

    if (auto ftv = Luau::get<Luau::FunctionType>(followedTy))
    {
        if (isMethod(ftv))
            return lsp::SemanticTokenTypes::Method;
        else
            return lsp::SemanticTokenTypes::Function;
    }
    else if (Luau::get<Luau::IntersectionType>(followedTy))
    {
        if (isOverloadedMethod(followedTy))
            return lsp::SemanticTokenTypes::Method;
        else if (Luau::isOverloadedFunction(followedTy))
            return lsp::SemanticTokenTypes::Function;
    }
    else if (auto ttv = Luau::get<Luau::TableType>(followedTy))
    {
        if (ttv->name && ttv->name == "RBXScriptSignal")
        {
            return lsp::SemanticTokenTypes::Event;
        }
    }

    return base;
}

/// Whether a table is an enum: all it holds are values of the type that it is named after, such as
/// `Color: { Red: Color, Blue: Color }`
static bool isEnum(const std::string& name, const Luau::TypeId ty)
{
    auto table = Luau::get<Luau::TableType>(Luau::follow(ty));
    return table && !table->props.empty() &&
           std::all_of(table->props.begin(), table->props.end(),
               [&](const auto& prop)
               {
                   auto type = prop.second.readTy ? Luau::get<Luau::ExternType>(Luau::follow(*prop.second.readTy)) : nullptr;
                   return type && type->name == name;
               });
}

static lsp::SemanticTokenTypes inferPropertyTokenType(const std::string& name, const Luau::TypeId ty, const Luau::TypeId parentTy)
{
    if (isEnum(name, ty))
        return lsp::SemanticTokenTypes::Enum;
    if (auto type = Luau::get<Luau::ExternType>(Luau::follow(ty)); type && isEnum(type->name, parentTy))
        return lsp::SemanticTokenTypes::EnumMember;
    return inferTokenType(ty, lsp::SemanticTokenTypes::Property);
}

static const auto kBuiltinModifiers = lsp::SemanticTokenModifiers::DefaultLibrary | lsp::SemanticTokenModifiers::Readonly;

static std::pair<lsp::SemanticTokenTypes, lsp::SemanticTokenModifiers> inferBuiltinTokenType(const std::string& name, const Luau::TypeId ty)
{
    // If it starts with an uppercase letter, flag it as a class
    // Otherwise, flag it as a builtin
    if (!name.empty() && isupper(static_cast<unsigned char>(name[0])))
        return {lsp::SemanticTokenTypes::Class, lsp::SemanticTokenModifiers::DefaultLibrary};
    return {inferTokenType(ty, lsp::SemanticTokenTypes::Variable), kBuiltinModifiers};
}

/// Whether the syntax highlighting colors a name as a constant in code, which it does for names in capitals
static bool isConstantName(const std::string& name)
{
    return std::all_of(name.begin(), name.end(),
        [](unsigned char c)
        {
            return isupper(c) || isdigit(c) || c == '_';
        });
}

struct SemanticTokensVisitor : public Luau::AstVisitor
{
    const Luau::ModulePtr& module;
    const std::unordered_map<Luau::AstName, Luau::TypeId>& builtinGlobals;
    std::vector<SemanticToken> tokens{};
    std::unordered_map<Luau::AstLocal*, AstLocalInfo> localMap{};
    std::unordered_set<Luau::AstType*> syntheticTypes{};

    explicit SemanticTokensVisitor(const Luau::ModulePtr& module, const std::unordered_map<Luau::AstName, Luau::TypeId>& builtinGlobals)
        : module(module)
        , builtinGlobals(builtinGlobals)
    {
    }

    // HACK: Luau introduces some synthetic tokens in the AST for types
    // { T } gets converted to { [number]: T } (where number is an introduced AstTypeReference)
    // string? gets converted to string | nil (where nil is an introduced AstTypeReference)
    // We do not want to highlight these synthetic tokens, as they don't exist in real code.
    // We apply visitors in these locations to try and check for synthetic tokens, and mark them as such
    bool visit(Luau::AstTypeTable* table) override
    {
        // Prevent overlapping tokens for `{ T }` sugar (e.g. `{ string }`): the parser gives the synthetic
        // `number` index type a zero-width location, which we use to detect and skip it here.
        if (table->indexer && table->indexer->indexType->location.begin == table->indexer->indexType->location.end)
            syntheticTypes.emplace(table->indexer->indexType);
        return true;
    }

    bool visit(Luau::AstTypeUnion* unionType) override
    {
        // If the union contains a "nil" part, but it has the the size of only 1 column, then it is synthetic
        // Note that the union could contain > 2 parts:
        //  T? -> T | nil
        //  U | V? -> U | V | nil
        for (const auto& ty : unionType->types)
            if (auto ref = ty->as<Luau::AstTypeReference>())
                if (!ref->prefix && !ref->hasParameterList && ref->name == "nil" && ref->location.end.column == ref->location.begin.column + 1)
                    syntheticTypes.emplace(ref);
        return true;
    }


    bool visit(Luau::AstType* type) override
    {
        return true;
    }

    bool visit(Luau::AstTypeReference* ref) override
    {
        // Ignore synthetic type references
        if (syntheticTypes.find(ref) != syntheticTypes.end())
            return false;

        // HACK: The location information provided only gives location for the whole reference
        // but we do not want to highlight punctuation inside of it (Module.Type<Param> should not highlight . < >)
        // So we use the start position and consider the end positions separately.
        // Here, we make the assumption that there is no comments or newlines present in between the punctuation

        auto startPosition = ref->location.begin;
        // Highlight prefix if exists
        if (ref->prefix)
        {
            Luau::Position endPosition{startPosition.line, startPosition.column + static_cast<unsigned int>(strlen(ref->prefix->value))};
            tokens.emplace_back(SemanticToken{startPosition, endPosition, lsp::SemanticTokenTypes::Namespace, lsp::SemanticTokenModifiers::None});
            startPosition = {endPosition.line, endPosition.column + 1};
        }

        // Highlight name
        Luau::Position endPosition{startPosition.line, startPosition.column + static_cast<unsigned int>(strlen(ref->name.value))};
        tokens.emplace_back(SemanticToken{startPosition, endPosition, lsp::SemanticTokenTypes::Type, lsp::SemanticTokenModifiers::None});

        // Do not highlight parameters as they will be visited later
        return true;
    }

    bool visit(Luau::AstTypePack* type) override
    {
        return true;
    }

    bool visit(Luau::AstTypePackGeneric* type) override
    {
        // HACK: do not highlight punctuation
        Luau::Position endPosition{
            type->location.begin.line, type->location.begin.column + static_cast<unsigned int>(strlen(type->genericName.value))};
        tokens.emplace_back(SemanticToken{type->location.begin, endPosition, lsp::SemanticTokenTypes::Namespace, lsp::SemanticTokenModifiers::None});
        return true;
    }

    bool visit(Luau::AstStatLocal* local) override
    {
        auto scope = Luau::findScopeAtPosition(*module, local->location.begin);
        if (!scope)
            return true;

        for (auto var : local->vars)
        {
            auto ty = scope->lookup(var);
            if (ty)
            {
                auto type = inferTokenType(*ty, lsp::SemanticTokenTypes::Variable);
                if (type == lsp::SemanticTokenTypes::Variable)
                    return true; // No special semantic token needed, fall back to syntax highlighting
                tokens.emplace_back(SemanticToken{var->location.begin, var->location.end, type, lsp::SemanticTokenModifiers::None});
            }
        }

        return true;
    }

    // bool visit(Luau::AstStatFunction* func) override
    // {
    //     tokens.emplace_back(SemanticToken{
    //         func->name->location.begin, func->name->location.end, lsp::SemanticTokenTypes::Function, lsp::SemanticTokenModifiers::None});
    //     return true;
    // }

    // bool visit(Luau::AstStatLocalFunction* func) override
    // {
    //     tokens.emplace_back(SemanticToken{
    //         func->name->location.begin, func->name->location.end, lsp::SemanticTokenTypes::Function, lsp::SemanticTokenModifiers::None});
    //     return true;
    // }

    bool visit(Luau::AstExprFunction* func) override
    {
        if (func->self)
            localMap.insert_or_assign(func->self, AstLocalInfo::Self);

        bool first = true;
        for (auto arg : func->args)
        {
            if (first && !func->self && arg->name == "self")
            {
                tokens.emplace_back(SemanticToken{
                    arg->location.begin, arg->location.end, lsp::SemanticTokenTypes::Property, lsp::SemanticTokenModifiers::DefaultLibrary});
                localMap.insert_or_assign(arg, AstLocalInfo::Self);
            }
            else
            {
                tokens.emplace_back(
                    SemanticToken{arg->location.begin, arg->location.end, lsp::SemanticTokenTypes::Parameter, lsp::SemanticTokenModifiers::None});
                localMap.insert_or_assign(arg, AstLocalInfo::Parameter);
            }

            first = false;
        }
        return true;
    }

    bool visit(Luau::AstExprLocal* local) override
    {
        auto defaultType = lsp::SemanticTokenTypes::Variable;
        if (localMap.find(local->local) != localMap.end())
        {
            auto localInfo = localMap.at(local->local);
            if (localInfo == AstLocalInfo::Self)
            {
                tokens.emplace_back(SemanticToken{
                    local->location.begin, local->location.end, lsp::SemanticTokenTypes::Property, lsp::SemanticTokenModifiers::DefaultLibrary});

                return true;
            }
            else if (localInfo == AstLocalInfo::Parameter)
            {
                defaultType = lsp::SemanticTokenTypes::Parameter;
            }
        }

        auto type = defaultType;
        if (auto ty = module->astTypes.find(local))
            type = inferTokenType(*ty, defaultType);

        if (type == lsp::SemanticTokenTypes::Variable)
            return true;

        tokens.emplace_back(SemanticToken{local->location.begin, local->location.end, type, lsp::SemanticTokenModifiers::None});
        return true;
    }

    bool visit(Luau::AstExprGlobal* global) override
    {
        auto it = builtinGlobals.find(global->name);
        if (it != builtinGlobals.end() && strlen(global->name.value) > 0)
        {
            auto [type, modifiers] = inferBuiltinTokenType(global->name.value, it->second);
            tokens.emplace_back(SemanticToken{global->location.begin, global->location.end, type, modifiers});
        }
        else
        {
            auto ty = module->astTypes.find(global);
            if (!ty)
                return true;

            auto type = inferTokenType(*ty, lsp::SemanticTokenTypes::Variable);
            if (type == lsp::SemanticTokenTypes::Variable)
                return true;

            tokens.emplace_back(SemanticToken{global->location.begin, global->location.end, type, lsp::SemanticTokenModifiers::None});
        }

        return true;
    }

    bool visit(Luau::AstExprIndexName* index) override
    {
        auto parentTy = module->astTypes.find(index->expr);
        if (!parentTy)
            return true;

        auto parentIsBuiltin = false;
        if (auto global = index->expr->as<Luau::AstExprGlobal>())
            parentIsBuiltin = builtinGlobals.find(global->name) != builtinGlobals.end();

        auto ty = Luau::follow(*parentTy);
        if (auto propInformation = lookupProp(ty, std::string(index->index.value)); propInformation.size() == 1 && propInformation[0].property.readTy)
        {
            auto prop = propInformation[0].property;

            auto type = Luau::hasTag(prop.tags, "EnumItem") ? inferTokenType(*prop.readTy, lsp::SemanticTokenTypes::EnumMember)
                                                            : inferPropertyTokenType(index->index.value, *prop.readTy, ty);
            auto modifiers = lsp::SemanticTokenModifiers::None;
            if (parentIsBuiltin)
            {
                modifiers = modifiers | kBuiltinModifiers;
            }
            else if (types::isMetamethod(std::string(index->index.value)))
            {
                modifiers = modifiers | lsp::SemanticTokenModifiers::DefaultLibrary;
            }
            tokens.emplace_back(SemanticToken{index->indexLocation.begin, index->indexLocation.end, type, modifiers});
        }

        return true;
    }

    bool visit(Luau::AstExprTable* tbl) override
    {
        for (const auto& item : tbl->items)
        {
            if (item.kind == Luau::AstExprTable::Item::Kind::Record)
            {
                if (auto ty = module->astTypes.find(item.value))
                {
                    auto type = inferTokenType(*ty, lsp::SemanticTokenTypes::Property);
                    tokens.emplace_back(SemanticToken{item.key->location.begin, item.key->location.end, type, lsp::SemanticTokenModifiers::None});
                }
            }
        }

        return true;
    }

    bool visit(Luau::AstStatBlock* block) override
    {
        for (Luau::AstStat* stat : block->body)
        {
            stat->visit(this);
        }

        return false;
    }
};

std::vector<SemanticToken> getSemanticTokens(const Luau::Frontend& frontend, const Luau::ModulePtr& module, const Luau::SourceModule* sourceModule)
{
    std::unordered_map<Luau::AstName, Luau::TypeId> builtinGlobals{};
    // The scope around the module has the globals of its environment, which can have more definitions than the global scope
    fillBuiltinGlobals(
        builtinGlobals, *sourceModule->names, module->hasModuleScope() ? module->getModuleScope()->parent : frontend.globals.globalScope);

    SemanticTokensVisitor visitor{module, builtinGlobals};
    visitor.visit(sourceModule->root);
    return visitor.tokens;
}

std::vector<SemanticToken> getReferenceTokens(const Luau::ScopePtr& scope, const CommentReference& reference)
{
    std::vector<SemanticToken> tokens;
    auto start = reference.location.begin;
    auto addToken = [&](const std::string& name, lsp::SemanticTokenTypes type, lsp::SemanticTokenModifiers modifiers)
    {
        Luau::Position end{start.line, start.column + static_cast<unsigned int>(name.size())};
        tokens.emplace_back(SemanticToken{start, end, type, modifiers});
        start = {end.line, end.column + 1};
    };

    if (reference.isFile)
        return {SemanticToken{reference.location.begin, reference.location.end, lsp::SemanticTokenTypes::Link, lsp::SemanticTokenModifiers::None}};

    if (resolveCommentType(scope, reference))
    {
        if (reference.prefix)
            addToken(*reference.prefix, lsp::SemanticTokenTypes::Namespace, lsp::SemanticTokenModifiers::None);
        addToken(reference.name, lsp::SemanticTokenTypes::Type, lsp::SemanticTokenModifiers::None);
        return tokens;
    }

    auto value = resolveCommentValue(scope, reference);
    if (!value)
        return tokens;

    // The same colors as in code
    const bool isBuiltin = !value->symbol.local && !value->isTypeMember;
    const auto first = reference.prefix.value_or(reference.name);
    auto parent = Luau::follow(value->binding.typeId);
    auto [type, modifiers] = inferBuiltinTokenType(first, parent);
    if (value->isTypeMember)
    {
        type = lsp::SemanticTokenTypes::Type;
        modifiers = lsp::SemanticTokenModifiers::None;
    }
    else if (!isBuiltin)
    {
        type = inferTokenType(parent, lsp::SemanticTokenTypes::Variable);
        modifiers = type == lsp::SemanticTokenTypes::Variable && isConstantName(first) ? lsp::SemanticTokenModifiers::Readonly
                                                                                       : lsp::SemanticTokenModifiers::None;
    }
    addToken(first, type, modifiers);
    if (!reference.prefix)
        return tokens;

    modifiers = isBuiltin ? kBuiltinModifiers : lsp::SemanticTokenModifiers::None;
    for (size_t i = 0; i < reference.path.size(); ++i)
    {
        addToken(reference.path[i], inferPropertyTokenType(reference.path[i], value->path[i], parent), modifiers);
        parent = value->path[i];
        modifiers = lsp::SemanticTokenModifiers::None;
    }
    addToken(reference.name, inferPropertyTokenType(reference.name, value->type(), parent), modifiers);
    return tokens;
}

void addCommentTokens(
    std::vector<SemanticToken>& tokens, const Luau::Module& module, const Luau::SourceModule& sourceModule, const TextDocument& textDocument)
{
    for (const auto& reference : findCommentReferences(sourceModule, textDocument))
    {
        if (auto scope = Luau::findScopeAtPosition(module, reference.location.begin))
        {
            auto referenceTokens = getReferenceTokens(scope, reference);
            tokens.insert(tokens.end(), referenceTokens.begin(), referenceTokens.end());
        }
    }
}

size_t convertTokenType(const lsp::SemanticTokenTypes tokenType)
{
    return static_cast<size_t>(tokenType);
}

std::vector<size_t> packTokens(const TextDocument* textDocument, std::vector<SemanticToken>& tokens)
{
    // Sort the tokens into the correct ordering
    std::sort(tokens.begin(), tokens.end(),
        [](const SemanticToken& a, const SemanticToken& b)
        {
            return a.start < b.start;
        });

    // Pack the tokens
    std::vector<size_t> result{};
    result.reserve(tokens.size() * 5); // Each token will take up 5 slots in the result

    size_t lastLine = 0;
    size_t lastChar = 0;

    for (auto& token : tokens)
    {
        auto start = textDocument->convertPosition(token.start);
        auto end = textDocument->convertPosition(token.end);

        auto line = start.line;
        auto startChar = start.character;

        auto deltaLine = line - lastLine;
        auto deltaStartChar = deltaLine == 0 ? startChar - lastChar : startChar;
        auto length = end.character - start.character;

        result.insert(
            result.end(), {deltaLine, deltaStartChar, length, convertTokenType(token.tokenType), static_cast<size_t>(token.tokenModifiers)});

        lastLine = line;
        lastChar = startChar;
    }

    return result;
}

std::optional<lsp::SemanticTokens> WorkspaceFolder::semanticTokens(
    const lsp::SemanticTokensParams& params, const LSPCancellationToken& cancellationToken)
{
    auto moduleName = fileResolver.getModuleName(params.textDocument.uri);
    auto textDocument = fileResolver.getTextDocument(params.textDocument.uri);
    if (!textDocument)
        throw JsonRpcException(lsp::ErrorCode::RequestFailed, "No managed text document for " + params.textDocument.uri.toString());

    // Run the type checker to ensure we are up to date
    // TODO: this relies on the autocomplete typechecker, which we don't really need for semantic tokens
    checkStrict(moduleName, cancellationToken);
    throwIfCancelled(cancellationToken);

    auto sourceModule = frontend.getSourceModule(moduleName);
    auto module = getModule(moduleName, /* forAutocomplete: */ true);
    if (!sourceModule || !module)
        return std::nullopt;

    auto tokens = getSemanticTokens(frontend, module, sourceModule);
    addCommentTokens(tokens, *module, *sourceModule, *textDocument);
    lsp::SemanticTokens result;
    result.data = packTokens(textDocument, tokens);
    return result;
}

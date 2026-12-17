#include "LSP/Workspace.hpp"

#include "Luau/AstQuery.h"
#include "Luau/Module.h"
#include "Luau/ToString.h"
#include "Luau/VisitType.h"
#include "LSP/LuauExt.hpp"
#include "LSP/Utils.hpp"
#include "LSP/DocumentationParser.hpp"

// Prints a named table or non-table alias as its own definition. The options keep nested aliases unexpanded.
static std::string toStringOwnFields(Luau::TypeId ty, Luau::ToStringOptions& opts)
{
    ty = Luau::follow(ty);

    if (auto ttv = Luau::get<Luau::TableType>(ty); ttv && ttv->name)
    {
        Luau::TableType fields = *ttv;
        fields.name = std::nullopt;
        fields.syntheticName = std::nullopt;
        fields.instantiatedTypeParams.clear();
        fields.instantiatedTypePackParams.clear();

        Luau::Type unnamed{Luau::TypeVariant{std::move(fields)}};
        return Luau::toString(&unnamed, opts);
    }

    if (ty->aliasOrigin)
    {
        Luau::Type unaliased{ty->ty};
        unaliased.documentationSymbol = ty->documentationSymbol;
        return Luau::toString(&unaliased, opts);
    }

    return Luau::toString(ty, opts);
}

// Writes the declaration of a named table: its name, and its own fields.
static std::string toStringDeclaration(Luau::TypeId ty, Luau::ToStringOptions& opts)
{
    return "type " + Luau::toString(ty, opts) + " = " + toStringOwnFields(ty, opts);
}

// Finds the one named table a type holds, through being optional and through lists.
static std::optional<Luau::TypeId> findHeldTable(Luau::TypeId ty)
{
    for (int depth = 0; depth < 8; ++depth)
    {
        ty = Luau::follow(ty);

        if (auto utv = Luau::get<Luau::UnionType>(ty))
        {
            std::optional<Luau::TypeId> only;

            for (Luau::TypeId option : utv->options)
            {
                option = Luau::follow(option);

                if (Luau::isNil(option))
                    continue;

                if (only)
                    return std::nullopt;

                only = option;
            }

            if (!only)
                return std::nullopt;

            ty = *only;
            continue;
        }

        auto ttv = Luau::get<Luau::TableType>(ty);

        if (!ttv)
            return std::nullopt;

        if (ttv->name)
            return ty;

        if (!ttv->indexer || !ttv->props.empty())
            return std::nullopt;

        ty = ttv->indexer->indexResultType;
    }

    return std::nullopt;
}

// Finds the table type a literal is expected to be. Of several, the one whose string constants the literal's fields match.
static std::optional<Luau::TypeId> findExpectedTable(Luau::TypeId expected, const Luau::AstExprTable* literal)
{
    expected = Luau::follow(expected);
    std::vector<Luau::TypeId> tables;

    if (auto utv = Luau::get<Luau::UnionType>(expected))
    {
        for (Luau::TypeId option : utv->options)
        {
            option = Luau::follow(option);

            if (Luau::get<Luau::TableType>(option))
                tables.push_back(option);
        }
    }
    else if (Luau::get<Luau::TableType>(expected))
    {
        tables.push_back(expected);
    }

    if (tables.size() == 1)
        return tables[0];

    std::optional<Luau::TypeId> match;

    for (Luau::TypeId table : tables)
    {
        auto ttv = Luau::get<Luau::TableType>(table);
        bool fits = true;
        bool told = false;

        for (const auto& item : literal->items)
        {
            auto key = item.key ? item.key->as<Luau::AstExprConstantString>() : nullptr;
            auto value = item.value ? item.value->as<Luau::AstExprConstantString>() : nullptr;

            if (!key || !value)
                continue;

            auto prop = ttv->props.find(std::string(key->value.data, key->value.size));

            if (prop == ttv->props.end() || !prop->second.readTy)
                continue;

            auto singleton = Luau::get<Luau::SingletonType>(Luau::follow(*prop->second.readTy));
            auto constant = singleton ? Luau::get<Luau::StringSingleton>(singleton) : nullptr;

            if (!constant)
                continue;

            if (constant->value == std::string(value->value.data, value->value.size))
                told = true;
            else
                fits = false;
        }

        if (!fits || !told)
            continue;

        if (match)
            return std::nullopt;

        match = table;
    }

    return match;
}

// Finds generic and unsolved types. The type a generic call expects of an argument has them.
struct UnresolvedTypeFinder : Luau::TypeOnceVisitor
{
    bool found = false;

    UnresolvedTypeFinder()
        : Luau::TypeOnceVisitor("UnresolvedTypeFinder", /* skipBoundTypes */ true)
    {
    }

    bool visit(Luau::TypeId) override
    {
        return !found;
    }

    bool visit(Luau::TypeId, const Luau::GenericType&) override
    {
        found = true;
        return false;
    }

    bool visit(Luau::TypeId, const Luau::FreeType&) override
    {
        found = true;
        return false;
    }

    bool visit(Luau::TypeId, const Luau::BlockedType&) override
    {
        found = true;
        return false;
    }

    bool visit(Luau::TypeId, const Luau::FunctionType&) override
    {
        return false;
    }

    bool visit(Luau::TypeId, const Luau::ExternType&) override
    {
        return false;
    }
};

static bool isResolved(Luau::TypeId ty)
{
    UnresolvedTypeFinder finder;
    finder.traverse(ty);
    return !finder.found;
}

// Lifted from lutf8lib.cpp
/*
** Decode one UTF-8 sequence, returning NULL if byte sequence is invalid.
*/
static const char* utf8_decode(const char* o, int* val)
{
    static const unsigned int limits[] = {0xFF, 0x7F, 0x7FF, 0xFFFF};
    const unsigned char* s = (const unsigned char*)o;
    unsigned int c = s[0];
    unsigned int res = 0; // final result
    if (c < 0x80)         // ascii?
        res = c;
    else
    {
        int count = 0; // to count number of continuation bytes
        while (c & 0x40)
        {                                   // still have continuation bytes?
            int cc = s[++count];            // read next byte
            if ((cc & 0xC0) != 0x80)        // not a continuation byte?
                return NULL;                // invalid byte sequence
            res = (res << 6) | (cc & 0x3F); // add lower 6 bits from cont. byte
            c <<= 1;                        // to test next bit
        }
        res |= ((c & 0x7F) << (count * 5)); // add first byte
        if (count > 3 || res > 0x10FFFF || res <= limits[count])
            return NULL; // invalid byte sequence
        if (unsigned(res - 0xD800) < 0x800)
            return NULL; // surrogate
        s += count;      // skip continuation bytes read
    }
    if (val)
        *val = res;
    return (const char*)s + 1; // +1 to include first byte
}

static std::optional<size_t> utflen(const char* s, size_t len)
{
    size_t n = 0;
    size_t posi = 0;
    while (posi < len)
    {
        const char* s1 = utf8_decode(s + posi, NULL);
        if (s1 == NULL)
        {
            return std::nullopt;
        }
        posi = (int)(s1 - s);
        n++;
    }
    return n;
}

/// Construct the initial type description from a typeFun, i.e. Foo<T>
static std::string toStringTypeFun(const std::string typeName, const Luau::TypeFun& typeFun)
{
    std::string output = typeName;
    if (!typeFun.typeParams.empty() || !typeFun.typePackParams.empty())
    {
        output += "<";
        bool addComma = false;
        for (const auto& typeParam : typeFun.typeParams)
        {
            if (addComma)
                output += ", ";
            output += Luau::toString(Luau::follow(typeParam.ty));
            if (typeParam.defaultValue)
            {
                output += " = " + Luau::toString(Luau::follow(typeParam.defaultValue.value()));
            }
            addComma = true;
        }
        for (const auto& typePack : typeFun.typePackParams)
        {
            if (addComma)
                output += ", ";
            output += Luau::toString(Luau::follow(typePack.tp));
            if (typePack.defaultValue)
            {
                output += " = " + Luau::toString(Luau::follow(typePack.defaultValue.value()));
            }
            addComma = true;
        }
        output += ">";
    }
    return output;
}

struct DocumentationLocation
{
    Luau::ModuleName moduleName;
    Luau::Location location;
};

static std::optional<DocumentationLocation> getPropertyDocumentationLocation(const PropLookup& lookup)
{
    auto definitionModuleName = Luau::getDefinitionModuleName(lookup.baseTableTy);
    if (!definitionModuleName)
        return std::nullopt;

    if (lookup.property.location)
        return DocumentationLocation{*definitionModuleName, *lookup.property.location};
    if (lookup.property.typeLocation)
        return DocumentationLocation{*definitionModuleName, *lookup.property.typeLocation};
    return std::nullopt;
}

std::optional<lsp::Hover> WorkspaceFolder::hover(const lsp::HoverParams& params, const LSPCancellationToken& cancellationToken)
{
    auto config = client->getConfiguration(rootUri);

    if (!config.hover.enabled)
        return std::nullopt;

    auto moduleName = fileResolver.getModuleName(params.textDocument.uri);
    auto textDocument = fileResolver.getTextDocument(params.textDocument.uri);
    if (!textDocument)
        throw JsonRpcException(lsp::ErrorCode::RequestFailed, "No managed text document for " + params.textDocument.uri.toString());

    auto position = textDocument->convertPosition(params.position);

    // Run the type checker to ensure we are up to date
    checkStrict(moduleName, cancellationToken, /* forAutocomplete: */ false);
    throwIfCancelled(cancellationToken);

    auto sourceModule = frontend.getSourceModule(moduleName);
    auto module = getModule(moduleName, /* forAutocomplete: */ false);
    if (!sourceModule)
        return std::nullopt;

    if (Luau::isWithinComment(*sourceModule, position))
        return std::nullopt;

    if (auto hover = platform->handleHover(*textDocument, *sourceModule, position))
        return hover;

    auto exprOrLocal = Luau::findExprOrLocalAtPosition(*sourceModule, position);
    auto node = findNodeOrTypeAtPosition(*sourceModule, position);
    auto scope = Luau::findScopeAtPosition(*module, position);
    if (!node || !scope)
        return std::nullopt;

    std::optional<std::pair<std::string, Luau::TypeFun>> typeAliasInformation = std::nullopt;
    std::optional<Luau::TypeId> type = std::nullopt;
    std::optional<std::string> documentationSymbol = getDocumentationSymbolAtPosition(*sourceModule, *module, position);
    std::optional<DocumentationLocation> documentationLocation = std::nullopt;
    std::optional<std::string> tableKeyName = std::nullopt;
    // The named table a table literal under the cursor is expected to be.
    std::optional<Luau::TypeId> literalTable = std::nullopt;
    // The named table that the field or list literal under the cursor takes.
    std::optional<Luau::TypeId> fieldTable = std::nullopt;
    // A field's own documentation comment is more specific than its type's documentation.
    bool documentationLocationIsField = false;

    std::optional<std::vector<Luau::AstNode*>> cachedAncestry;
    auto getAncestry = [&]() -> const std::vector<Luau::AstNode*>&
    {
        if (!cachedAncestry)
            cachedAncestry = Luau::findAstAncestryOfPosition(*sourceModule, position);
        return *cachedAncestry;
    };

    if (auto ref = node->as<Luau::AstTypeReference>())
    {
        std::string typeName;
        std::optional<Luau::TypeFun> typeFun;
        if (ref->prefix)
        {
            typeName = std::string(ref->prefix->value) + "." + ref->name.value;
            typeFun = scope->lookupImportedType(ref->prefix->value, ref->name.value);
        }
        else
        {
            typeName = ref->name.value;
            typeFun = scope->lookupType(ref->name.value);
        }
        if (!typeFun)
            return std::nullopt;
        typeAliasInformation = std::make_pair(typeName, *typeFun);
        type = typeFun->type;
    }
    else if (auto alias = node->as<Luau::AstStatTypeAlias>())
    {
        auto typeName = alias->name.value;
        auto typeFun = scope->lookupType(typeName);
        if (!typeFun)
            return std::nullopt;
        typeAliasInformation = std::make_pair(typeName, *typeFun);
        type = typeFun->type;
    }
    else if (auto typeTable = node->as<Luau::AstTypeTable>())
    {
        if (auto tableTy = module->astResolvedTypes.find(typeTable))
        {
            type = *tableTy;

            // Check if we are inside one of the properties
            for (auto& prop : typeTable->props)
            {
                if (prop.location.containsClosed(position))
                {
                    auto parentType = Luau::follow(*tableTy);
                    if (auto definitionModuleName = Luau::getDefinitionModuleName(parentType))
                        documentationLocation = {definitionModuleName.value(), prop.location};
                    auto resolvedProperty = lookupProp(parentType, prop.name.value);
                    if (resolvedProperty.size() == 1 && resolvedProperty[0].property.readTy)
                        type = resolvedProperty[0].property.readTy;
                    break;
                }
            }
        }
    }
    else if (auto astType = node->asType())
    {
        if (auto ty = module->astResolvedTypes.find(astType))
        {
            type = *ty;
        }
    }
    else if (auto local = exprOrLocal.getLocal()) // TODO: can we just use node here instead of also calling exprOrLocal?
    {
        type = scope->lookup(local);
        documentationLocation = {moduleName, local->location};
    }
    else if (auto expr = exprOrLocal.getExpr())
    {
        const auto& ancestry = getAncestry();
        auto parentNode = ancestry.size() >= 2 ? ancestry.at(ancestry.size() - 2) : nullptr;

        // A string key of a table literal shows the field it fills: the declared property of the table's expected
        // type (with its documentation), else the type of the assigned value. Other keys get the normal hover.
        if (auto parent = parentNode ? parentNode->as<Luau::AstExprTable>() : nullptr)
        {
            for (const auto& [kind, key, value] : parent->items)
            {
                if (!key || !key->location.contains(position))
                    continue;

                if (auto keyString = key->as<Luau::AstExprConstantString>())
                {
                    tableKeyName = std::string(keyString->value.data, keyString->value.size);
                    if (auto expectedType = module->astExpectedTypes.find(parent))
                    {
                        auto expectedTable = findExpectedTable(*expectedType, parent);
                        auto props = lookupProp(expectedTable ? *expectedTable : Luau::follow(*expectedType), *tableKeyName);
                        if (props.size() == 1 && props[0].property.readTy)
                        {
                            type = props[0].property.readTy;
                            fieldTable = findHeldTable(*props[0].property.readTy);
                            documentationLocation = getPropertyDocumentationLocation(props[0]);
                            documentationLocationIsField = true;
                        }
                    }

                    if (!type)
                    {
                        if (auto it = module->astTypes.find(value))
                            type = *it;
                    }
                }
                break;
            }
        }

        // A table literal shows the fields it may set, not the ones it does.
        if (auto literal = expr->as<Luau::AstExprTable>(); literal && !tableKeyName)
        {
            if (auto expectedType = module->astExpectedTypes.find(literal))
            {
                auto expectedTable = findExpectedTable(*expectedType, literal);
                if (expectedTable && Luau::get<Luau::TableType>(*expectedTable)->name)
                {
                    literalTable = expectedTable;
                    type = expectedTable;
                }
                else if (expectedTable && isResolved(*expectedTable))
                {
                    type = expectedTable;
                    fieldTable = findHeldTable(*expectedTable);
                }
            }
        }

        // Handle table properties (so that we can get documentation info)
        if (auto index = expr->as<Luau::AstExprIndexName>())
        {
            if (auto parentIt = module->astTypes.find(index->expr))
            {
                auto parentType = Luau::follow(*parentIt);
                auto indexName = index->index.value;
                if (auto propInformation = lookupProp(parentType, indexName); !propInformation.empty())
                {
                    if (propInformation.size() == 1 && propInformation[0].property.readTy)
                        type = propInformation[0].property.readTy;
                    if (auto location = getPropertyDocumentationLocation(propInformation[0]))
                    {
                        documentationLocation = location;
                        documentationLocationIsField = true;
                    }
                }
            }
        }

        // Handle local variables separately to retrieve documentation location info
        if (auto local = expr->as<Luau::AstExprLocal>(); !documentationLocation.has_value() && local && local->local)
        {
            documentationLocation = {moduleName, local->local->location};
        }

        if (!type)
        {
            if (auto it = module->astTypes.find(expr))
            {
                type = *it;
            }
            else if (auto global = expr->as<Luau::AstExprGlobal>())
            {
                type = scope->lookup(global->name);
            }
            else if (auto local = expr->as<Luau::AstExprLocal>())
            {
                type = scope->lookup(local->local);
            }
        }
    }

    if (!type)
        return std::nullopt;
    type = Luau::follow(*type);

    // At a call site, callable tables/extern types show their __call signature (without self), functions/overloads
    // show their resolved overload/generic instantiation, and string-dispatch intersections pick the active overload.
    std::optional<Luau::FunctionType> callSignature = std::nullopt;
    if (!typeAliasInformation && !literalTable)
    {
        auto expr = exprOrLocal.getExpr();
        const Luau::AstExprCall* activeCall = nullptr;
        if (!tableKeyName && expr)
        {
            const auto& ancestry = getAncestry();
            auto call = ancestry.size() >= 2 ? ancestry.at(ancestry.size() - 2)->as<Luau::AstExprCall>() : nullptr;
            if (call && call->func == expr)
                activeCall = call;
        }

        const bool isFunction = Luau::get<Luau::FunctionType>(*type) != nullptr;
        const bool isIntersection = !isFunction && Luau::get<Luau::IntersectionType>(*type) != nullptr;
        const std::optional<Luau::TypeId> callMetamethod = !isFunction && !isIntersection && activeCall ? findCallMetamethod(*type) : std::nullopt;

        std::optional<Luau::TypeId> resolvedCallType = std::nullopt;
        if (activeCall)
        {
            if (auto it = module->astOverloadResolvedTypes.find(activeCall))
            {
                auto resolvedType = Luau::follow(*it);
                if (Luau::get<Luau::FunctionType>(resolvedType))
                    resolvedCallType = resolvedType;
            }
        }

        if (callMetamethod)
        {
            Luau::TypeId targetType = resolvedCallType ? *resolvedCallType : Luau::follow(*callMetamethod);
            if (auto ftv = Luau::get<Luau::FunctionType>(targetType))
            {
                callSignature = *ftv;
                callSignature->hasSelf = true;
                type = targetType;
                documentationSymbol = std::nullopt;
            }
        }
        else if (resolvedCallType)
        {
            type = *resolvedCallType;
        }
        else if (isIntersection)
        {
            if (auto selected = selectStringDispatchOverload(*type, activeCall))
                type = *selected;
        }
    }

    if (!documentationSymbol)
        documentationSymbol = type.value()->documentationSymbol;

    Luau::ToStringOptions opts;
    opts.exhaustive = true;
    opts.useLineBreaks = true;
    opts.functionTypeArguments = true;
    opts.hideNamedFunctionTypeParameters = false;
    opts.hideTableKind = !config.hover.showTableKinds;
    opts.hideTableAliasExpansions = true;
    opts.declarationOrder = true;
    opts.maxTypeLength = 0;
    opts.scope = scope;
    // A declaration shows its own fields. Anything that only has the type shows its name.
    bool isDeclaration = typeAliasInformation || node->is<Luau::AstTypeTable>();
    std::string typeString = isDeclaration ? toStringOwnFields(*type, opts) : Luau::toString(*type, opts);

    // If we have a function and its corresponding name
    if (literalTable)
    {
        typeString = codeBlock("luau", toStringDeclaration(*literalTable, opts));
    }
    else if (typeAliasInformation)
    {
        auto [typeName, typeFun] = typeAliasInformation.value();
        typeString = codeBlock("luau", "type " + toStringTypeFun(typeName, typeFun) + " = " + typeString);
    }
    else if (tableKeyName)
    {
        typeString = codeBlock("luau", *tableKeyName + ": " + typeString);
    }
    else if (auto ftv = Luau::get<Luau::FunctionType>(*type))
    {
        types::NameOrExpr name = "";
        if (auto localName = exprOrLocal.getName())
            name = localName->value;
        else if (auto expr = exprOrLocal.getExpr())
            name = expr;

        types::ToStringNamedFunctionOpts funcOpts;
        funcOpts.hideTableKind = !config.hover.showTableKinds;
        funcOpts.multiline = config.hover.multilineFunctionDefinitions;
        funcOpts.hideSelf = callSignature.has_value();
        if (callSignature)
            ftv = &*callSignature;
        typeString = codeBlock("luau", types::toStringNamedFunction(module, ftv, name, scope, funcOpts));
    }
    else if (exprOrLocal.getLocal() || node->as<Luau::AstExprLocal>())
    {
        const Luau::AstLocal* local = exprOrLocal.getLocal();
        if (!local)
            local = node->as<Luau::AstExprLocal>()->local;

        std::string builder = local->isConst ? "const " : "local ";
        if (auto name = exprOrLocal.getName())
            builder += name->value;
        else
            builder += Luau::getIdentifier(node->asExpr()).value;
        builder += ": " + typeString;
        typeString = codeBlock("luau", builder);
    }
    else if (auto global = node->as<Luau::AstExprGlobal>())
    {
        // TODO: should we indicate this is a global somehow?
        std::string builder = "type ";
        builder += global->name.value;
        builder += " = " + typeString;
        typeString = codeBlock("luau", builder);
    }
    else if (auto string = node->as<Luau::AstExprConstantString>())
    {
        if (auto assetHover = brickadiaContent.hoverAssetId(*this, *sourceModule, module, string, params.textDocument.uri))
            return assetHover;

        if (config.hover.includeStringLength)
        {
            auto byteLen = string->value.size;
            auto utf8Len = utflen(string->value.data, string->value.size);
            if (utf8Len && utf8Len != byteLen)
                typeString = codeBlock("luau", "string (" + std::to_string(byteLen) + " bytes, " + std::to_string(utf8Len.value()) + " characters)");
            else
                typeString = codeBlock("luau", "string (" + std::to_string(byteLen) + " bytes)");
        }
        else
            typeString = codeBlock("luau", "string");
    }
    else
    {
        typeString = codeBlock("luau", typeString);
    }

    auto printLocationDocumentation = [&]()
    {
        return documentationLocation ? printMoonwaveDocumentation(getComments(documentationLocation->moduleName, documentationLocation->location))
                                     : std::string{};
    };

    std::string documentation = documentationLocationIsField ? printLocationDocumentation() : std::string{};
    if (documentation.empty() && documentationSymbol)
        documentation = printDocumentation(client->documentation, *documentationSymbol).value_or("");
    if (documentation.empty())
        documentation = getDocumentationForType(*type).value_or("");
    if (documentation.empty())
        documentation = getDocumentationForAstNode(moduleName, node, scope).value_or("");
    if (documentation.empty() && !documentationLocationIsField)
        documentation = printLocationDocumentation();

    if (!documentation.empty())
    {
        typeString += kDocumentationBreaker;
        typeString += documentation;
    }

    if (fieldTable)
    {
        typeString += kDocumentationBreaker;
        typeString += codeBlock("luau", toStringDeclaration(*fieldTable, opts));
    }

    return lsp::Hover{{lsp::MarkupKind::Markdown, typeString}};
}

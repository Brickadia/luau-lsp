#include "LSP/FunctionDetails.hpp"

#include <map>
#include <set>
#include <string_view>

#include "Luau/Module.h"
#include "Luau/ToString.h"
#include "Luau/TypePack.h"
#include "LSP/DocumentationParser.hpp"
#include "LSP/LuauExt.hpp"
#include "LSP/Utils.hpp"
#include "LSP/Workspace.hpp"

/// Keeps characters in a message from being read as Markdown
static std::string escapeMarkdown(std::string_view text)
{
    std::string result;
    for (char c : text)
    {
        if (std::string_view("\\`*_[]<>~&").find(c) != std::string_view::npos)
            result += '\\';
        result += c;
    }
    return result;
}

static bool isLiteral(Luau::AstExpr* expr)
{
    return expr->is<Luau::AstExprConstantString>() || expr->is<Luau::AstExprConstantNumber>() || expr->is<Luau::AstExprConstantBool>();
}

namespace
{
struct FindDeclaredValue : public Luau::AstVisitor
{
    Luau::Location nameLocation;
    Luau::AstExpr* value = nullptr;
    /// The variable that was declared, or the name of the field
    Luau::AstLocal* local = nullptr;
    std::string_view field;

    explicit FindDeclaredValue(const Luau::Location& nameLocation)
        : nameLocation(nameLocation)
    {
    }

    bool visit(Luau::AstExprTable* table) override
    {
        for (const auto& item : table->items)
        {
            auto key = item.key ? item.key->as<Luau::AstExprConstantString>() : nullptr;
            if (key && key->location == nameLocation)
            {
                value = item.value;
                field = {key->value.data, key->value.size};
            }
        }
        return true;
    }

    bool visit(Luau::AstStatLocal* stat) override
    {
        for (size_t i = 0; i < stat->vars.size && i < stat->values.size; ++i)
        {
            if (stat->vars.data[i]->location == nameLocation)
            {
                value = stat->values.data[i];
                local = stat->vars.data[i];
            }
        }
        return true;
    }

    bool visit(Luau::AstStatAssign* stat) override
    {
        for (size_t i = 0; i < stat->vars.size && i < stat->values.size; ++i)
        {
            auto index = stat->vars.data[i]->as<Luau::AstExprIndexName>();
            if (index && (index->indexLocation == nameLocation || index->location == nameLocation))
            {
                value = stat->values.data[i];
                field = index->index.value;
            }
        }
        return true;
    }
};

struct FindReassignment : public Luau::AstVisitor
{
    const FindDeclaredValue& declared;
    bool found = false;

    explicit FindReassignment(const FindDeclaredValue& declared)
        : declared(declared)
    {
    }

    void check(Luau::AstExpr* target, Luau::AstExpr* value)
    {
        if (value == declared.value)
            return;
        if (auto local = target->as<Luau::AstExprLocal>())
            found |= declared.local && local->local == declared.local;
        else if (auto index = target->as<Luau::AstExprIndexName>())
            found |= !declared.local && index->index.value == declared.field;
    }

    bool visit(Luau::AstStatAssign* stat) override
    {
        for (size_t i = 0; i < stat->vars.size; ++i)
            check(stat->vars.data[i], i < stat->values.size ? stat->values.data[i] : nullptr);
        return true;
    }

    bool visit(Luau::AstStatCompoundAssign* stat) override
    {
        check(stat->var, nullptr);
        return true;
    }
};

struct FindFunctions : public Luau::AstVisitor
{
    std::vector<Luau::AstExprFunction*> functions;

    bool visit(Luau::AstExprFunction* function) override
    {
        functions.push_back(function);
        return true;
    }
};

/// Finds the calls a function makes itself. Functions declared inside it only run if they are called.
struct FindCalls : public Luau::AstVisitor
{
    std::vector<Luau::AstExprCall*> calls;

    bool visit(Luau::AstExprFunction*) override
    {
        return false;
    }

    bool visit(Luau::AstExprCall* call) override
    {
        calls.push_back(call);
        return true;
    }
};
} // namespace

Luau::AstExpr* findDeclaredValue(Luau::AstStatBlock* root, const Luau::Location& nameLocation)
{
    FindDeclaredValue declared{nameLocation};
    root->visit(&declared);
    if (!declared.value)
        return nullptr;

    FindReassignment reassignment{declared};
    root->visit(&reassignment);
    return reassignment.found ? nullptr : declared.value;
}

Luau::AstExpr* findConstantValue(Luau::AstStatBlock* root, const Luau::Location& nameLocation)
{
    auto value = findDeclaredValue(root, nameLocation);
    return value && isLiteral(value) ? value : nullptr;
}

/// Finds the errors of a function by following its calls to `error` and `assert`, also through the functions it calls
struct RaisedErrorFinder
{
    WorkspaceFolder& workspace;

    struct Error
    {
        RaisedError documentation;
        /// Set if the message is an argument, which only the caller knows
        std::optional<size_t> argument;
    };

    using FunctionKey = std::pair<Luau::ModuleName, Luau::Position>;
    std::map<FunctionKey, std::vector<Error>> found;
    std::map<Luau::ModuleName, std::vector<Luau::AstExprFunction*>> functions;

    const std::vector<Error>& find(const Luau::FunctionType* type, Luau::AstExprFunction** functionOut = nullptr)
    {
        // Keeps hovering quick in large projects
        constexpr size_t kMaxFunctions = 500;
        static const std::vector<Error> kNone;

        if (!type || !type->definition || !type->definition->definitionModuleName || found.size() >= kMaxFunctions)
            return kNone;

        const auto& moduleName = *type->definition->definitionModuleName;
        auto module = workspace.getModule(moduleName, /* forAutocomplete: */ false);
        auto sourceModule = workspace.frontend.getSourceModule(moduleName);
        if (!module || !sourceModule || !sourceModule->root)
            return kNone;

        auto [known, isNewModule] = functions.try_emplace(moduleName);
        if (isNewModule)
        {
            FindFunctions finder;
            sourceModule->root->visit(&finder);
            known->second = std::move(finder.functions);
        }

        Luau::AstExprFunction* function = nullptr;
        for (auto candidate : known->second)
            if (candidate->location == type->definition->definitionLocation)
                function = candidate;
        if (!function)
            return kNone;
        if (functionOut)
            *functionOut = function;

        // Added before looking inside, so that a function that calls itself is not followed forever
        auto [entry, isNew] = found.try_emplace(FunctionKey{moduleName, function->location.begin});
        if (!isNew)
            return entry->second;

        // The types inside a module are dropped if it was only checked for its problems
        if (module->internalTypes->types.empty())
        {
            workspace.modulesMissingTypes.push_back(moduleName);
            return entry->second;
        }

        std::vector<Error> errors;
        FindCalls finder;
        function->body->visit(&finder);
        for (auto call : finder.calls)
            addErrorsOfCall(*module, *sourceModule, function, call, errors);

        // Following the calls can't move the entry, as a map keeps its elements in place
        entry->second = std::move(errors);
        return entry->second;
    }

    void addErrorsOfCall(const Luau::Module& module, const Luau::SourceModule& sourceModule, Luau::AstExprFunction* function, Luau::AstExprCall* call,
        std::vector<Error>& errors)
    {
        if (auto global = call->func->as<Luau::AstExprGlobal>())
        {
            size_t message = global->name == "assert" ? 1 : 0;
            if ((global->name == "error" || global->name == "assert") && call->args.size > message)
                return add(errors, describe(module, sourceModule, function, call->args.data[message]));
        }

        auto type = module.astTypes.find(call->func);
        if (!type)
            return;

        Luau::AstExprFunction* callee = nullptr;
        for (const auto& error : find(Luau::get<Luau::FunctionType>(Luau::follow(*type)), &callee))
        {
            if (!error.argument)
            {
                add(errors, error);
                continue;
            }

            // `self` is not in the list of arguments when written with a colon
            size_t argument = *error.argument + (callee->self ? 1 : 0);
            if (call->self && argument == 0)
                continue;
            argument -= call->self ? 1 : 0;
            if (argument < call->args.size)
                add(errors, describe(module, sourceModule, function, call->args.data[argument]));
        }
    }

    static void add(std::vector<Error>& errors, const Error& error)
    {
        for (const auto& existing : errors)
            if (existing.argument == error.argument && existing.documentation.name == error.documentation.name &&
                existing.documentation.description == error.documentation.description)
                return;
        errors.push_back(error);
    }

    Error describe(const Luau::Module& module, const Luau::SourceModule& sourceModule, Luau::AstExprFunction* function, Luau::AstExpr* message)
    {
        auto whole = message;

        // The message of `message:format(...)` is `message`
        while (true)
        {
            auto call = message->as<Luau::AstExprCall>();
            auto method = call && call->self ? call->func->as<Luau::AstExprIndexName>() : nullptr;
            if (auto group = message->as<Luau::AstExprGroup>())
                message = group->expr;
            else if (method && method->index == "format")
                message = method->expr;
            else
                break;
        }

        if (auto string = message->as<Luau::AstExprConstantString>())
            return Error{{"", escapeMarkdown({string->value.data, string->value.size})}, std::nullopt};

        if (auto local = message->as<Luau::AstExprLocal>())
        {
            for (size_t i = 0; i < function->args.size; ++i)
                if (function->args.data[i] == local->local)
                    return Error{{local->local->name.value, "The message given by the caller."}, i};

            if (auto description = describeConstant(sourceModule.name, local->local->location); !description.empty())
                return Error{{local->local->name.value, description}, std::nullopt};
        }
        else if (auto index = message->as<Luau::AstExprIndexName>())
        {
            if (auto table = module.astTypes.find(index->expr))
            {
                for (const auto& lookup : lookupProp(Luau::follow(*table), index->index.value))
                {
                    auto moduleName = Luau::getDefinitionModuleName(lookup.baseTableTy);
                    auto location = lookup.property.location ? lookup.property.location : lookup.property.typeLocation;
                    if (!moduleName || !location)
                        continue;
                    if (auto description = describeConstant(*moduleName, *location); !description.empty())
                        return Error{{index->index.value, description}, std::nullopt};
                }
            }
        }

        // Only known when the function runs, so show how it is made
        return Error{{"", inlineCode(workspace.getSourceText(sourceModule.name, whole->location))}, std::nullopt};
    }

    /// The comment above a constant explains the error better than its message does
    std::string describeConstant(const Luau::ModuleName& moduleName, const Luau::Location& location)
    {
        auto documentation = printMoonwaveDocumentation(workspace.getComments(moduleName, location));
        trim(documentation);
        if (!documentation.empty())
            return documentation;

        auto sourceModule = workspace.frontend.getSourceModule(moduleName);
        auto value = sourceModule && sourceModule->root ? findConstantValue(sourceModule->root, location) : nullptr;
        if (auto string = value ? value->as<Luau::AstExprConstantString>() : nullptr)
            return escapeMarkdown({string->value.data, string->value.size});
        return "";
    }
};

FunctionDetails WorkspaceFolder::findFunctionDetails(const Luau::TypeId ty)
{
    FunctionDetails result;
    RaisedErrorFinder finder{*this};
    auto type = Luau::get<Luau::FunctionType>(Luau::follow(ty));
    Luau::AstExprFunction* function = nullptr;
    for (const auto& error : finder.find(type, &function))
        result.errors.push_back(error.documentation);
    if (!function)
        return result;

    Luau::ToStringOptions opts;
    opts.hideTableKind = true;
    opts.maxTypeLength = 100;

    // The type also counts `self` when the function is declared with a colon
    auto [types, tail] = Luau::flatten(type->argTypes);
    size_t offset = function->self ? 1 : 0;
    for (size_t i = 0; i < function->args.size; ++i)
    {
        // Callers don't pass it themselves
        if (i == 0 && function->args.data[i]->name == "self")
            continue;
        result.parameters.push_back({function->args.data[i]->name.value, i + offset < types.size() ? Luau::toString(types[i + offset], opts) : ""});
    }

    if (function->vararg)
    {
        auto variadic = tail ? Luau::get<Luau::VariadicTypePack>(Luau::follow(*tail)) : nullptr;
        result.parameters.push_back({"...", variadic ? Luau::toString(variadic->ty, opts) : ""});
    }
    return result;
}

std::string WorkspaceFolder::getSourceText(const Luau::ModuleName& moduleName, const Luau::Location& location)
{
    auto textDocument = fileResolver.getOrCreateTextDocumentFromModuleName(moduleName);
    if (!textDocument)
        return "";
    return textDocument->getText(lsp::Range{textDocument->convertPosition(location.begin), textDocument->convertPosition(location.end)});
}

std::optional<Luau::ModuleName> WorkspaceFolder::findRequiredModule(const Luau::ModuleName& moduleName, const Luau::Location& nameLocation)
{
    auto sourceModule = frontend.getSourceModule(moduleName);
    auto trace = frontend.requireTrace.find(moduleName);
    if (!sourceModule || !sourceModule->root || trace == frontend.requireTrace.end())
        return std::nullopt;

    auto value = findDeclaredValue(sourceModule->root, nameLocation);
    if (!value || !value->is<Luau::AstExprCall>())
        return std::nullopt;
    auto required = trace->second.exprs.find(value);
    // The name is empty if there is no such module
    return required && !required->name.empty() ? std::make_optional(required->name) : std::nullopt;
}

std::optional<std::string> WorkspaceFolder::findConstantText(const Luau::ModuleName& moduleName, const Luau::Location& nameLocation)
{
    auto sourceModule = frontend.getSourceModule(moduleName);
    auto value = sourceModule && sourceModule->root ? findConstantValue(sourceModule->root, nameLocation) : nullptr;
    if (!value)
        return std::nullopt;
    return getSourceText(moduleName, value->location);
}

std::string WorkspaceFolder::showConstantFields(const Luau::TypeId type, const std::string& printedType)
{
    // Keeps hovering quick for large tables
    constexpr size_t kMaxFields = 100;

    auto table = Luau::get<Luau::TableType>(Luau::follow(type));
    if (!table || table->definitionModuleName.empty() || table->props.size() > kMaxFields)
        return printedType;

    // Finds the name in a line such as `    read Name: string,`. Only the table's own fields are indented once.
    // This isn't a regex, as those can overflow the stack on a long line.
    auto getFieldName = [](const std::string& line) -> std::string
    {
        const std::string indent = "    ";
        const std::string read = "read ";
        if (!Luau::startsWith(line, indent) || line.back() == '{' || line.back() == '(')
            return "";
        const size_t begin = indent.size() + (line.compare(indent.size(), read.size(), read) == 0 ? read.size() : 0);
        const size_t end = line.find(": ", begin);
        if (end == std::string::npos || end + 2 >= line.size())
            return "";
        return line.substr(begin, end - begin);
    };

    std::string result;
    for (const auto& part : Luau::split(printedType, '\n'))
    {
        std::string line(part);
        if (auto name = getFieldName(line); !name.empty())
        {
            auto prop = table->props.find(name);
            auto location = prop != table->props.end() ? prop->second.location : std::nullopt;
            auto value = location ? findConstantText(table->definitionModuleName, *location) : std::nullopt;
            if (value && value->find('\n') == std::string::npos)
                line.insert(line.back() == ',' ? line.size() - 1 : line.size(), " = " + *value);
        }
        result += (result.empty() ? "" : "\n") + line;
    }
    return result;
}

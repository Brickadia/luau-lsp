#include "LSP/CommentReferences.hpp"

#include <algorithm>
#include <string_view>

#include "Luau/AstQuery.h"
#include "Luau/StringUtils.h"
#include "LSP/Workspace.hpp"

static bool isIdentifier(std::string_view text)
{
    auto isLetter = [](char c)
    {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
    };

    return !text.empty() && isLetter(text[0]) &&
           std::all_of(text.begin(), text.end(),
               [&](char c)
               {
                   return isLetter(c) || (c >= '0' && c <= '9');
               });
}

/// Whether text is the path of a script, such as `./server.luau` or `./define/define.luau`
static bool isScriptPath(std::string_view text)
{
    constexpr std::string_view kStart = "./";
    constexpr std::string_view kExtension = ".luau";
    if (text.size() <= kStart.size() + kExtension.size() || text.substr(0, kStart.size()) != kStart ||
        text.substr(text.size() - kExtension.size()) != kExtension)
        return false;
    return text[text.size() - kExtension.size() - 1] != '/' && std::all_of(text.begin(), text.end(),
                                                                   [](unsigned char c)
                                                                   {
                                                                       return isalnum(c) || c == '_' || c == '-' || c == '.' || c == '/';
                                                                   });
}

static void findReferencesInLine(std::string_view line, unsigned int lineNumber, size_t begin, size_t end, std::vector<CommentReference>& result)
{
    size_t position = begin;
    while ((position = line.find('`', position)) < end)
    {
        // As in Markdown, code opened by several backticks is closed by the same number of them
        size_t contentBegin = std::min(line.find_first_not_of('`', position), end);
        size_t tickCount = contentBegin - position;

        size_t contentEnd;
        size_t closeEnd = contentBegin;
        while (true)
        {
            contentEnd = line.find('`', closeEnd);
            if (contentEnd >= end)
                break;
            closeEnd = std::min(line.find_first_not_of('`', contentEnd), end);
            if (closeEnd - contentEnd == tickCount)
                break;
        }

        if (contentEnd >= end)
        {
            position = contentBegin;
            continue;
        }

        if (tickCount == 1)
        {
            std::string content{line.substr(contentBegin, contentEnd - contentBegin)};
            const Luau::Location location{Luau::Position{lineNumber, static_cast<unsigned int>(contentBegin)},
                Luau::Position{lineNumber, static_cast<unsigned int>(contentEnd)}};

            if (isScriptPath(content))
            {
                result.emplace_back(CommentReference{std::nullopt, {}, "", /* isMethod= */ false, /* isFile= */ true, location});
                position = closeEnd;
                continue;
            }

            // Only the last name can be a method
            auto separator = content.find_last_of(".:");
            const bool isMethod = separator != std::string::npos && content[separator] == ':';
            if (isMethod)
                content[separator] = '.';
            auto parts = Luau::split(content, '.');

            // Splitting leaves out an empty part at the end
            if (!content.empty() && content.back() != '.' && std::all_of(parts.begin(), parts.end(), isIdentifier))
            {
                result.emplace_back(CommentReference{
                    parts.size() == 1 ? std::nullopt : std::make_optional(std::string(parts.front())),
                    parts.size() <= 2 ? std::vector<std::string>{} : std::vector<std::string>(parts.begin() + 1, parts.end() - 1),
                    std::string(parts.back()),
                    isMethod,
                    /* isFile= */ false,
                    location,
                });
            }
        }

        position = closeEnd;
    }
}

std::vector<CommentReference> findReferencesInLine(const std::string& line)
{
    std::vector<CommentReference> result;
    findReferencesInLine(line, 0, 0, line.size(), result);
    return result;
}

static void findReferencesInComment(
    const Luau::Location& comment, std::string_view text, const std::vector<size_t>& lineOffsets, std::vector<CommentReference>& result)
{
    for (unsigned int lineNumber = comment.begin.line; lineNumber <= comment.end.line && lineNumber < lineOffsets.size(); ++lineNumber)
    {
        size_t lineEnd = lineNumber + 1 < lineOffsets.size() ? lineOffsets[lineNumber + 1] : text.size();
        auto line = text.substr(lineOffsets[lineNumber], lineEnd - lineOffsets[lineNumber]);

        size_t begin = lineNumber == comment.begin.line ? comment.begin.column : 0;
        size_t end = lineNumber == comment.end.line ? std::min<size_t>(comment.end.column, line.size()) : line.size();
        findReferencesInLine(line, lineNumber, begin, end, result);
    }
}

std::vector<CommentReference> findCommentReferences(const Luau::SourceModule& sourceModule, const TextDocument& textDocument)
{
    std::vector<CommentReference> result;
    if (sourceModule.commentLocations.empty())
        return result;

    const auto text = textDocument.getText();
    const auto& lineOffsets = textDocument.getLineOffsets();
    for (const auto& comment : sourceModule.commentLocations)
        findReferencesInComment(comment.location, text, lineOffsets, result);
    return result;
}

std::optional<CommentReference> findCommentReferenceAtPosition(
    const Luau::SourceModule& sourceModule, const TextDocument& textDocument, const Luau::Position& position)
{
    for (auto& reference : findCommentReferences(sourceModule, textDocument))
        if (reference.location.containsClosed(position))
            return reference;
    return std::nullopt;
}

std::string CommentReference::fullName() const
{
    std::string result = prefix ? *prefix + "." : "";
    for (const auto& part : path)
        result += part + ".";
    if (isMethod)
        result.back() = ':';
    return result + name;
}

std::optional<ResolvedCommentType> resolveCommentType(const Luau::Module& module, const CommentReference& reference)
{
    auto scope = Luau::findScopeAtPosition(module, reference.location.begin);
    return scope ? resolveCommentType(scope, reference) : std::nullopt;
}

std::optional<ResolvedCommentType> resolveCommentType(const Luau::ScopePtr& scope, const CommentReference& reference)
{
    // Types are at most inside a module
    if (!reference.path.empty() || reference.isMethod)
        return std::nullopt;

    if (reference.prefix)
    {
        if (auto typeFun = scope->lookupImportedType(*reference.prefix, reference.name))
            return ResolvedCommentType{scope, reference.prefix, *typeFun};
        return std::nullopt;
    }

    if (auto typeFun = scope->lookupType(reference.name))
        return ResolvedCommentType{scope, std::nullopt, *typeFun};

    std::optional<ResolvedCommentType> match;
    for (auto current = scope; current; current = current->parent)
    {
        for (const auto& [prefix, types] : current->importedTypeBindings)
        {
            auto it = types.find(reference.name);
            if (it == types.end())
                continue;

            // The same module can be required under several names
            if (match && Luau::follow(match->typeFun.type) != Luau::follow(it->second.type))
                return std::nullopt;
            if (!match || prefix < *match->prefix)
                match = ResolvedCommentType{scope, prefix, it->second};
        }
    }
    return match;
}

Luau::TypeId ResolvedCommentValue::type() const
{
    return Luau::follow(properties.empty() ? binding.typeId : *properties[0].property.readTy);
}

/// Finds the property that the reference names, starting from the type of its prefix
static bool resolveProperties(ResolvedCommentValue& value, const CommentReference& reference)
{
    auto parent = Luau::follow(value.binding.typeId);
    for (const auto& part : reference.path)
    {
        auto lookups = lookupProp(parent, part);
        if (lookups.empty() || !lookups[0].property.readTy)
            return false;
        parent = Luau::follow(*lookups[0].property.readTy);
        value.path.push_back(parent);
    }
    for (const auto& lookup : lookupProp(parent, reference.name))
        if (lookup.property.readTy)
            value.properties.push_back(lookup);
    return !value.properties.empty();
}

std::optional<ResolvedCommentValue> resolveCommentValue(const Luau::Module& module, const CommentReference& reference)
{
    auto scope = Luau::findScopeAtPosition(module, reference.location.begin);
    return scope ? resolveCommentValue(scope, reference) : std::nullopt;
}

std::optional<ResolvedCommentValue> resolveCommentValue(const Luau::ScopePtr& scope, const CommentReference& reference)
{
    if (auto binding = scope->linearSearchForBindingPair(reference.prefix.value_or(reference.name), /* traverseScopeChain= */ true))
    {
        ResolvedCommentValue result{scope, binding->first, binding->second};
        if (!reference.prefix || resolveProperties(result, reference))
            return result;
    }
    if (!reference.prefix)
        return std::nullopt;

    // A type can have the same name as a variable, such as the function that creates it
    auto type = resolveCommentType(
        scope, CommentReference{std::nullopt, {}, *reference.prefix, /* isMethod= */ false, /* isFile= */ false, reference.location});
    if (!type)
        return std::nullopt;
    ResolvedCommentValue result{scope, Luau::Symbol{}, Luau::Binding{type->typeFun.type}, /* isTypeMember= */ true};
    if (!resolveProperties(result, reference))
        return std::nullopt;
    return result;
}

std::optional<Uri> WorkspaceFolder::findFileInComment(const TextDocument& textDocument, const CommentReference& reference) const
{
    auto folder = textDocument.uri().parent();
    if (!reference.isFile || !folder)
        return std::nullopt;

    const auto path = textDocument.getText(
        lsp::Range{textDocument.convertPosition(reference.location.begin), textDocument.convertPosition(reference.location.end)});

    // Comments can come from mods of others, so they can't lead outside of the workspace
    const auto root = !rootUri.path.empty() && rootUri.isAncestorOf(*folder) ? rootUri : *folder;
    for (; folder && root.isAncestorOf(*folder); folder = folder->parent())
    {
        auto file = folder->resolvePath(path);
        if (root.isAncestorOf(file) && file.isFile())
            return file;
    }
    return std::nullopt;
}

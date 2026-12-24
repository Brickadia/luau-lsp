// Gives the names in the text of a hover the same colors as in code. The client replaces the names of the colors with those of the theme,
// see `hoverColors.ts`.

#include <algorithm>

#include "Luau/StringUtils.h"
#include "LSP/CommentReferences.hpp"
#include "LSP/SemanticTokens.hpp"

/// Starts a hover that has colors. The client only allows HTML if this is at the very start, where text from comments can't be.
static constexpr std::string_view kColoredHover = "<!--luau-colors-->";

/// Marks a name with its semantic tokens, such as `<span style="color:var(--luau-class-defaultLibrary);">Enum</span>`
static std::string printColoredReference(const std::string& line, const std::vector<SemanticToken>& tokens)
{
    std::string result = "<code>";
    size_t position = tokens.front().start.column;
    for (const auto& token : tokens)
    {
        // The dot or colon before the name
        result += line.substr(position, token.start.column - position);

        result += "<span style=\"color:var(--luau-" + json(token.tokenType).get<std::string>();
        for (auto modifier : lsp::SemanticTokenModifiersList)
            if (static_cast<uint16_t>(token.tokenModifiers) & static_cast<uint16_t>(modifier))
                result += "-" + json(modifier).get<std::string>();
        result += ");\">" + line.substr(token.start.column, token.end.column - token.start.column) + "</span>";
        position = token.end.column;
    }
    return result + "</code>";
}

/// Colors the names in a line. Finds nothing if none of them exist.
static std::optional<std::string> colorLine(const std::string& line, const std::vector<Luau::ScopePtr>& scopes)
{
    std::string result;
    size_t position = 0;
    for (const auto& reference : findReferencesInLine(line))
    {
        std::vector<SemanticToken> tokens;
        for (size_t i = 0; i < scopes.size() && tokens.empty(); ++i)
            tokens = getReferenceTokens(scopes[i], reference);
        if (tokens.empty())
            continue;

        // The colored name also replaces the backticks around it
        result += line.substr(position, reference.location.begin.column - 1 - position) + printColoredReference(line, tokens);
        position = reference.location.end.column + 1;
    }
    return position == 0 ? std::nullopt : std::make_optional(result + line.substr(position));
}

std::string colorReferences(const std::string& markdown, const std::vector<Luau::ScopePtr>& scopes)
{
    // Only this function may start a hover with it
    if (Luau::startsWith(markdown, kColoredHover))
        return "\n" + markdown;

    // Coloring needs HTML, and comments can come from mods of others. Instead of telling their HTML apart from text, a hover with
    // anything that could be HTML outside of a plain code block is left without colors. The client then shows HTML as text.
    if (markdown.find('\r') != std::string::npos || markdown.find("~~~") != std::string::npos)
        return markdown;

    constexpr std::string_view kFence = "```";
    std::string result{kColoredHover};
    std::string codeBlockFence;
    bool isColored = false;
    const auto lines = Luau::split(markdown, '\n');
    for (const auto& part : lines)
    {
        std::string line{part};
        if (&part != &lines.front())
            result += '\n';

        if (!codeBlockFence.empty())
        {
            if (line == codeBlockFence)
                codeBlockFence.clear();
            else if (line.find(kFence) != std::string::npos)
                return markdown;
        }
        else if (Luau::startsWith(line, kFence))
        {
            codeBlockFence = line.substr(0, line.find_first_not_of('`'));
            if (line.find('`', codeBlockFence.size()) != std::string::npos)
                return markdown;
        }
        else if (line.find('<') != std::string::npos || line.find(kFence) != std::string::npos)
            return markdown;
        else if (auto colored = colorLine(line, scopes))
        {
            line = *colored;
            isColored = true;
        }
        result += line;
    }
    return isColored ? result : markdown;
}

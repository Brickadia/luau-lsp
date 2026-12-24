#include "LSP/BoundedJson.hpp"
#include "LSP/DocumentationParser.hpp"
#include "LSP/Workspace.hpp"
#include "LSP/LuauDocumentation.hpp"
#include "LSP/LuauExt.hpp"
#include "LuauFileUtils.hpp"
#include <limits>
#include <sstream>
#include <filesystem>
#include <regex>
#include <algorithm>
#include <unordered_set>

Luau::FunctionParameterDocumentation parseDocumentationParameter(const json& j)
{
    std::string name;
    std::string documentation;
    if (j.contains("name"))
        j.at("name").get_to(name);
    if (j.contains("documentation"))
        j.at("documentation").get_to(documentation);
    return Luau::FunctionParameterDocumentation{name, documentation};
}

void parseDocumentation(const std::vector<std::string>& documentationFiles, Luau::DocumentationDatabase& database, const Client* client)
{
    if (documentationFiles.empty())
    {
        client->sendLogMessage(lsp::MessageType::Warning, "No documentation file given. Documentation will not be provided");
        return;
    }

    constexpr uintmax_t kMaxDocumentationFileBytes = 64u * 1024u * 1024u;
    for (auto& documentationFile : documentationFiles)
    {
        auto resolvedFilePath = resolvePath(documentationFile);
        if (Luau::FileUtils::isUncOrDevicePath(resolvedFilePath))
        {
            client->sendLogMessage(lsp::MessageType::Warning, "Refusing to read UNC/device documentation path: " + resolvedFilePath);
            continue;
        }
        std::error_code sizeEc;
#ifdef _WIN32
        const std::filesystem::path docFsPath(Luau::FileUtils::fromUtf8(resolvedFilePath));
#else
        const std::filesystem::path docFsPath(resolvedFilePath);
#endif
        const uintmax_t docSize = std::filesystem::file_size(docFsPath, sizeEc);
        if (!sizeEc && docSize > kMaxDocumentationFileBytes)
        {
            client->sendLogMessage(lsp::MessageType::Error, "Documentation file exceeds size limit: " + resolvedFilePath);
            continue;
        }
        if (auto contents = Luau::FileUtils::readFile(resolvedFilePath))
        {
            try
            {
                auto docs = parseJsonBounded(*contents, /*maxDepth=*/32, /*maxNodes=*/500000);
                if (docs.is_discarded() || !docs.is_object())
                    throw std::runtime_error("Invalid or excessively nested documentation JSON");
                for (auto& [symbol, info] : docs.items())
                {
                    std::string documentation;
                    std::string learnMoreLink;
                    std::string codeSample;
                    if (info.contains("documentation"))
                        info.at("documentation").get_to(documentation);
                    if (symbol == "@luau/global/error")
                        documentation += getErrorLevelsDocumentation();
                    if (info.contains("learn_more_link"))
                        info.at("learn_more_link").get_to(learnMoreLink);
                    if (info.contains("code_sample"))
                        info.at("code_sample").get_to(codeSample);
                    if (info.contains("keys"))
                    {
                        Luau::DenseHashMap<std::string, Luau::DocumentationSymbol> keys{};
                        for (auto& [k, v] : info.at("keys").items())
                        {
                            keys[k] = v;
                        }
                        database[symbol] = Luau::TableDocumentation{documentation, keys, learnMoreLink, codeSample};
                    }
                    else if (info.contains("overloads"))
                    {
                        Luau::DenseHashMap<std::string, Luau::DocumentationSymbol> overloads{};
                        for (auto& [sig, sym] : info.at("overloads").items())
                        {
                            overloads[sig] = sym;
                        }
                        database[symbol] = Luau::OverloadedFunctionDocumentation{overloads};
                    }
                    else if (info.contains("params") || info.contains("returns"))
                    {
                        std::vector<Luau::FunctionParameterDocumentation> parameters;
                        std::vector<std::string> returns;
                        if (info.contains("params"))
                        {
                            for (auto& param : info.at("params"))
                            {
                                parameters.push_back(parseDocumentationParameter(param));
                            }
                        }
                        if (info.contains("returns"))
                            info.at("returns").get_to(returns);
                        database[symbol] = Luau::FunctionDocumentation{documentation, parameters, returns, learnMoreLink, codeSample};
                    }
                    else
                    {
                        database[symbol] = Luau::BasicDocumentation{documentation, learnMoreLink, codeSample};
                    }
                }
            }
            catch (const std::exception& e)
            {
                client->sendLogMessage(
                    lsp::MessageType::Error, "Failed to load documentation database for " + resolvedFilePath + ": " + std::string(e.what()));
                client->sendWindowMessage(lsp::MessageType::Error, "Failed to load documentation database: " + std::string(e.what()));
            }
        }
        else
        {
            client->sendLogMessage(
                lsp::MessageType::Error, "Failed to read documentation file for " + resolvedFilePath + ". Documentation will not be provided");
            client->sendWindowMessage(lsp::MessageType::Error, "Failed to read documentation file. Documentation will not be provided");
        }
    }
}

static bool isSafeLearnMoreLink(std::string_view url)
{
    if (url.rfind("https://", 0) != 0 && url.rfind("http://", 0) != 0)
        return false;
    for (unsigned char c : url)
    {
        if (c <= 0x20 || c == 0x7F || c == '<' || c == '>' || c == '(' || c == ')' || c == '"' || c == '\'' || c == '\\')
            return false;
    }
    return true;
}

/// The number of characters in UTF-8 text, for lining up columns
static size_t displayWidth(std::string_view text)
{
    return std::count_if(text.begin(), text.end(),
        [](char c)
        {
            return (static_cast<unsigned char>(c) & 0xC0) != 0x80;
        });
}

/// Splits text into lines of at most `width` characters. Only a single word can be longer
static std::vector<std::string> wrapText(const std::string& text, size_t width)
{
    std::vector<std::string> lines{""};
    std::istringstream words(text);
    for (std::string word; words >> word;)
    {
        auto& line = lines.back();
        if (line.empty())
            line = word;
        else if (displayWidth(line) + 1 + displayWidth(word) <= width)
            line += " " + word;
        else
            lines.push_back(word);
    }
    return lines;
}

/// Starts a section, with a heading that stands out from the text before it
static void startSection(std::string& result, const std::string& title)
{
    trim_end(result);
    if (!result.empty())
        result += "\n\n";
    result += "### " + title + "\n";
}

/// Prints parameters as code, one on each line, with the descriptions as comments behind them.
/// Editors only color the types inside a code block.
static std::string printParameters(const std::vector<std::pair<std::string, std::string>>& parameters)
{
    // Fits in VS Code's hover with its default font
    constexpr size_t kMaxWidth = 60;
    constexpr size_t kMinDescriptionWidth = 25;
    static const std::string kSeparator = " -- ";

    // Longer parameters don't move the other descriptions
    size_t nameWidth = 0;
    for (const auto& [name, _] : parameters)
        if (displayWidth(name) + kSeparator.size() + kMinDescriptionWidth <= kMaxWidth)
            nameWidth = std::max(nameWidth, displayWidth(name));

    std::string result;
    for (const auto& [name, description] : parameters)
    {
        if (!result.empty())
            result += "\n";
        result += name;
        if (description.find_first_not_of(" \t\r\n") == std::string::npos)
            continue;

        size_t column = displayWidth(name);
        for (const auto& line : wrapText(description, kMaxWidth - kSeparator.size() - nameWidth))
        {
            result += std::string(nameWidth - std::min(nameWidth, column), ' ') + kSeparator + line + "\n";
            column = 0;
        }
        result.pop_back();
    }
    return codeBlock("luau", result);
}

static std::optional<std::string> printDocumentationImpl(const Luau::DocumentationDatabase& database, const Luau::DocumentationSymbol& symbol,
    bool includeParamsAndReturns, std::unordered_set<Luau::DocumentationSymbol>& visited, int depth);

static std::string resolveDocumentationTextImpl(const Luau::DocumentationDatabase& database, const std::string& textOrSymbol,
    std::unordered_set<Luau::DocumentationSymbol>& visited, int depth)
{
    if (textOrSymbol.empty())
        return "";
    if (auto resolved = printDocumentationImpl(database, textOrSymbol, /* includeParamsAndReturns= */ false, visited, depth))
        return *resolved;
    return textOrSymbol;
}

static std::optional<std::string> printDocumentationImpl(const Luau::DocumentationDatabase& database, const Luau::DocumentationSymbol& symbol,
    bool includeParamsAndReturns, std::unordered_set<Luau::DocumentationSymbol>& visited, int depth)
{
    constexpr int kMaxDocumentationDepth = 16;
    if (depth >= kMaxDocumentationDepth || !visited.insert(symbol).second)
        return std::nullopt;

    struct VisitedGuard
    {
        std::unordered_set<Luau::DocumentationSymbol>& set;
        const Luau::DocumentationSymbol& sym;
        ~VisitedGuard()
        {
            set.erase(sym);
        }
    } guard{visited, symbol};

    if (auto documentation = database.find(symbol))
    {
        std::string result;
        if (auto* basic = documentation->get_if<Luau::BasicDocumentation>())
        {
            result = basic->documentation;
            if (isSafeLearnMoreLink(basic->learnMoreLink))
                result += "\n\n[Learn More](" + basic->learnMoreLink + ")";
            if (!basic->codeSample.empty())
                result += "\n\n" + codeBlock("luau", basic->codeSample);
        }
        else if (auto* func = documentation->get_if<Luau::FunctionDocumentation>())
        {
            result = func->documentation;
            if (includeParamsAndReturns)
            {
                bool hasParamDocs = false;
                for (const auto& param : func->parameters)
                {
                    if (!param.documentation.empty())
                    {
                        hasParamDocs = true;
                        break;
                    }
                }

                if (hasParamDocs)
                {
                    startSection(result, "Parameters");
                    std::vector<std::pair<std::string, std::string>> rows;
                    for (const auto& param : func->parameters)
                    {
                        auto paramDoc = resolveDocumentationTextImpl(database, param.documentation, visited, depth + 1);
                        if (paramDoc.empty())
                            continue;
                        rows.emplace_back(param.name, paramDoc);
                    }
                    result += printParameters(rows);
                }

                bool hasReturnDocs = false;
                for (const auto& ret : func->returns)
                {
                    if (!ret.empty())
                    {
                        hasReturnDocs = true;
                        break;
                    }
                }

                if (hasReturnDocs)
                {
                    startSection(result, "Returns");
                    for (const auto& ret : func->returns)
                    {
                        auto retDoc = resolveDocumentationTextImpl(database, ret, visited, depth + 1);
                        if (!retDoc.empty())
                            result += "\n- " + retDoc;
                    }
                }
            }
            if (isSafeLearnMoreLink(func->learnMoreLink))
                result += "\n\n[Learn More](" + func->learnMoreLink + ")";
            if (!func->codeSample.empty())
                result += "\n\n" + codeBlock("luau", func->codeSample);
        }
        else if (auto* overloaded = documentation->get_if<Luau::OverloadedFunctionDocumentation>())
        {
            if (overloaded->overloads.size() > 0)
            {
                // Use the first overload
                if (auto firstOverloadDocs =
                        printDocumentationImpl(database, overloaded->overloads.begin()->second, includeParamsAndReturns, visited, depth + 1))
                    result = *firstOverloadDocs;

                auto remainingOverloads = overloaded->overloads.size() - 1;
                result += "\n\n*+" + std::to_string(remainingOverloads) + " overload" + (remainingOverloads == 1 ? "*" : "s*");
            }
        }
        else if (auto* tbl = documentation->get_if<Luau::TableDocumentation>())
        {
            result = tbl->documentation;
            if (isSafeLearnMoreLink(tbl->learnMoreLink))
                result += "\n\n[Learn More](" + tbl->learnMoreLink + ")";
            if (!tbl->codeSample.empty())
                result += "\n\n" + codeBlock("luau", tbl->codeSample);
        }
        return result;
    }

    return std::nullopt;
}

static std::string resolveDocumentationText(const Luau::DocumentationDatabase& database, const std::string& textOrSymbol)
{
    std::unordered_set<Luau::DocumentationSymbol> visited;
    return resolveDocumentationTextImpl(database, textOrSymbol, visited, 0);
}

/// Returns a markdown string of the provided documentation
/// If we can't find any documentation for the given symbol, then we return nullopt
std::optional<std::string> printDocumentation(
    const Luau::DocumentationDatabase& database, const Luau::DocumentationSymbol& symbol, bool includeParamsAndReturns)
{
    std::unordered_set<Luau::DocumentationSymbol> visited;
    return printDocumentationImpl(database, symbol, includeParamsAndReturns, visited, 0);
}

std::optional<std::string> printParameterDocumentation(
    const Luau::DocumentationDatabase& database, const Luau::DocumentationSymbol& symbol, size_t paramIndex, bool hasSelfArgName)
{
    if (auto docs = printDocumentation(database, symbol + "/param/" + std::to_string(paramIndex), /* includeParamsAndReturns= */ false))
        return docs;

    auto documentation = database.find(symbol);
    if (!documentation)
        return std::nullopt;

    const auto* func = documentation->get_if<Luau::FunctionDocumentation>();
    if (!func || func->parameters.empty())
        return std::nullopt;

    size_t docIdx = paramIndex;
    if (hasSelfArgName && func->parameters[0].name != "self")
    {
        if (paramIndex == 0)
            return std::nullopt;
        docIdx = paramIndex - 1;
    }

    if (docIdx < func->parameters.size())
    {
        auto paramDoc = resolveDocumentationText(database, func->parameters[docIdx].documentation);
        if (!paramDoc.empty())
            return paramDoc;
    }
    else if (func->parameters.back().name == "...")
    {
        auto paramDoc = resolveDocumentationText(database, func->parameters.back().documentation);
        if (!paramDoc.empty())
            return paramDoc;
    }

    return std::nullopt;
}

/// Whether a line starts a list item, such as `* item`, `- item` or `1. item`
static bool isListItem(const std::string& line)
{
    // This isn't a regex, as those can overflow the stack on a long line
    const size_t begin = line.find_first_not_of(" \t");
    if (begin == std::string::npos)
        return false;

    size_t end = begin + 1;
    if (isdigit(static_cast<unsigned char>(line[begin])))
    {
        end = line.find_first_not_of("0123456789", begin);
        if (end == std::string::npos || (line[end] != '.' && line[end] != ')'))
            return false;
        ++end;
    }
    else if (line[begin] != '*' && line[begin] != '+' && line[begin] != '-')
        return false;
    return end < line.size() && isspace(static_cast<unsigned char>(line[end]));
}

std::string printMoonwaveDocumentation(const std::vector<std::string>& comments, const FunctionDetails& function)
{
    if (comments.empty() && function.parameters.empty() && function.errors.empty())
        return "";

    std::string result;
    std::vector<std::string> fields{};
    std::vector<std::string> params{};
    std::vector<std::string> returns{};
    std::vector<std::string> throws{};

    // The tag that the following lines belong to, until a blank line or another tag
    std::string* continuedTag = nullptr;

    // How far the list item that the following lines belong to is indented, until a blank line or a line that isn't indented further
    std::optional<size_t> listItemIndent;
    bool inCodeBlock = false;

    for (auto& comment : comments)
    {
        if (continuedTag && !Luau::startsWith(comment, "@") && comment.find_first_not_of(" \t\r\n") != std::string::npos)
        {
            *continuedTag += " " + comment;
            continue;
        }
        continuedTag = nullptr;

        if (Luau::startsWith(comment, "@param "))
            continuedTag = &params.emplace_back(comment);
        else if (Luau::startsWith(comment, "@return "))
            continuedTag = &returns.emplace_back(comment);
        else if (Luau::startsWith(comment, "@error "))
            continuedTag = &throws.emplace_back(comment);
        else if (Luau::startsWith(comment, "@field "))
            continuedTag = &fields.emplace_back(comment);
        else if (comment == "@private")
            result += "**Private**\n";
        else if (comment == "@yields")
            result += "**Yields**\n";
        else if (comment == "@unreleased")
            result += "**Unreleased**\n";
        else if (comment == "@server")
            result += "**Server**\n";
        else if (comment == "@client")
            result += "**Client**\n";
        else if (comment == "@plugin")
            result += "**Plugin**\n";
        else if (comment == "@readonly")
            result += "**Read Only**\n";
        else if (Luau::startsWith(comment, "@deprecated "))
        {
            result += "**Deprecated** ";

            auto description = comment.substr(12);
            auto version = description;

            if (auto space = description.find(' '); space != std::string::npos)
            {
                version = description.substr(0, space);
                description = description.substr(space);
            }

            if (version == description)
                result += "`" + version + "`" + "\n";
            else
                result += "`" + version + "`" + description + "\n";
        }
        else if (Luau::startsWith(comment, "@since "))
            result += "**Since** `" + comment.substr(7) + "`\n";
        else if (comment == "@ignore" || Luau::startsWith(comment, "@tag ") || Luau::startsWith(comment, "@within ") ||
                 Luau::startsWith(comment, "@class ") || Luau::startsWith(comment, "@function ") || Luau::startsWith(comment, "@method ") ||
                 Luau::startsWith(comment, "@prop ") || Luau::startsWith(comment, "@interface ") || Luau::startsWith(comment, "@type ") ||
                 Luau::startsWith(comment, "@__index ") || Luau::startsWith(comment, "@external "))
            // Ignore
            continue;
        else
        {
            const size_t indent = comment.find_first_not_of(" \t\r\n");
            const bool isCodeFence = indent != std::string::npos && comment.compare(indent, 3, "```") == 0;

            if (!inCodeBlock)
            {
                if (indent == std::string::npos)
                    listItemIndent = std::nullopt;
                else if (isListItem(comment))
                    listItemIndent = indent;
                else if (listItemIndent && indent <= *listItemIndent)
                {
                    // Markdown would add this line to the list item, unless a blank line separates them
                    result += "\n";
                    listItemIndent = std::nullopt;
                }
            }
            if (isCodeFence)
                inCodeBlock = !inCodeBlock;

            result += comment + "\n";
        }
    }

    if (!fields.empty())
    {
        startSection(result, "Fields");
        for (auto& field : fields)
        {
            auto fieldText = field.substr(7);

            // Parse name
            auto fieldName = fieldText;
            if (auto space = fieldText.find(' '); space != std::string::npos)
            {
                fieldName = fieldText.substr(0, space);
                fieldText = fieldText.substr(space);
            }

            if (fieldText == fieldName)
                result += "\n- `" + fieldName + "`";
            else
                result += "\n- `" + fieldName + "`" + fieldText;
        }
    }

    if (!params.empty() || !function.parameters.empty())
    {
        startSection(result, "Parameters");
        std::vector<std::pair<std::string, std::string>> rows;
        for (const auto& parameter : function.parameters)
            rows.emplace_back(parameter.type.empty() ? parameter.name : parameter.name + ": " + parameter.type, "");
        for (auto& param : params)
        {
            auto paramText = param.substr(7);
            auto space = paramText.find(' ');
            auto description = space == std::string::npos ? "" : paramText.substr(space);
            trim(description);

            // The name and description can be separated by a pipe: `@param name | description`
            if (Luau::startsWith(description, "|"))
                description.erase(0, 1);

            // The type can be written before the description: `@param name type -- description`
            std::string type;
            if (auto delim = description.find(" -- "); delim != std::string::npos)
            {
                type = description.substr(0, delim);
                description.erase(0, delim + 4);
            }

            auto name = paramText.substr(0, space);
            auto known = std::find_if(function.parameters.begin(), function.parameters.end(),
                [&](const auto& parameter)
                {
                    return parameter.name == name;
                });
            if (known != function.parameters.end())
                rows[known - function.parameters.begin()].second = description;
            else
                rows.emplace_back(type.empty() ? name : name + ": " + type, description);
        }
        result += printParameters(rows);
    }

    if (!returns.empty())
    {
        startSection(result, "Returns");
        for (auto& ret : returns)
        {
            auto returnText = ret.substr(8);

            // Parse return type
            auto retType = returnText;
            if (auto delim = returnText.find(" --"); delim != std::string::npos)
            {
                retType = returnText.substr(0, delim);
                returnText = returnText.substr(delim);
            }

            if (!retType.empty() && retType != returnText)
                result += "\n- `" + retType + "`" + returnText;
            else
                result += "\n- " + returnText;
        }
    }

    std::vector<std::pair<std::string, std::string>> errors;
    for (auto& thr : throws)
    {
        // The name and description can be separated by a pipe or two dashes: `@error name | description`
        auto description = thr.substr(7);
        std::string name;
        for (std::string delimiter : {" | ", " -- "})
        {
            if (auto delim = description.find(delimiter); delim != std::string::npos)
            {
                name = description.substr(0, delim);
                description.erase(0, delim + delimiter.size());
                break;
            }
        }
        trim(name);
        trim(description);
        errors.emplace_back(name, description);
    }

    const size_t taggedCount = errors.size();
    for (const auto& raised : function.errors)
    {
        auto isTagged = std::any_of(errors.begin(), errors.begin() + taggedCount,
            [&](const auto& error)
            {
                return error.first.empty() ? error.second == raised.description : error.first == raised.name;
            });
        if (!isTagged)
            errors.emplace_back(raised.name, raised.description);
    }

    if (!errors.empty())
    {
        startSection(result, "Errors");
        for (const auto& [name, description] : errors)
        {
            result += "\n- ";
            if (!name.empty())
                result += "**`" + name + "`**";
            if (!name.empty() && !description.empty())
                result += ": ";
            // Written on one line, so that it stays inside its list item
            for (const auto& word : wrapText(description, 0))
                result += word + " ";
            trim_end(result);
        }
    }

    return result;
}

struct AttachCommentsVisitor : public Luau::AstVisitor
{
    Luau::Position pos;
    std::vector<Luau::Comment> moduleComments; // A list of all comments in the module
    Luau::Position closestPreviousNode{0, 0};

    explicit AttachCommentsVisitor(const Luau::Location node, std::vector<Luau::Comment> moduleComments)
        : pos(node.begin)
        , moduleComments(std::move(moduleComments))
    {
    }

    std::vector<Luau::Comment> attachComments()
    {
        std::vector<Luau::Comment> candidates{};

        // Gather candidate comments (between previous node and target)
        for (auto& comment : moduleComments)
            // The comment needs to be present before the node for it to be attached
            if (comment.location.begin <= pos)
                // They should be after the closest previous node
                if (comment.location.begin >= closestPreviousNode)
                    candidates.emplace_back(comment);

        if (candidates.empty())
            return {};

        // Sort by end position descending (closest to target first)
        std::sort(candidates.begin(), candidates.end(),
            [](const Luau::Comment& a, const Luau::Comment& b)
            {
                return a.location.end > b.location.end;
            });

        // Filter to only adjacent comments
        // A comment is adjacent if there's no blank line between it and the target
        std::vector<Luau::Comment> result{};
        unsigned int adjacentLine = pos.line;

        for (const auto& comment : candidates)
        {
            if (comment.location.end.line + 1 >= adjacentLine)
            {
                result.emplace_back(comment);
                adjacentLine = comment.location.begin.line;
            }
            else
                break;
        }

        // Reverse to restore chronological order
        std::reverse(result.begin(), result.end());
        return result;
    }

    bool visit(Luau::AstExprTable* tbl) override
    {
        if (tbl->location.begin >= pos)
            return false;
        if (tbl->location.begin > closestPreviousNode)
            closestPreviousNode = tbl->location.begin;

        for (Luau::AstExprTable::Item item : tbl->items)
        {
            if (item.value->location.begin >= pos)
                continue;
            if (item.value->location.begin > closestPreviousNode)
                closestPreviousNode = item.value->location.begin;
            item.value->visit(this);
            if (item.value->location.end <= pos && item.value->location.end > closestPreviousNode)
                closestPreviousNode = item.value->location.end;
        }

        return false;
    }

    bool visit(Luau::AstTypeTable* tbl) override
    {
        if (tbl->location.begin >= pos)
            return false;
        if (tbl->location.begin > closestPreviousNode)
            closestPreviousNode = tbl->location.begin;

        for (Luau::AstTableProp item : tbl->props)
        {
            if (item.type->location.begin >= pos)
                continue;
            if (item.type->location.begin > closestPreviousNode)
                closestPreviousNode = item.type->location.begin;
            item.type->visit(this);
            if (item.type->location.end <= pos && item.type->location.end > closestPreviousNode)
                closestPreviousNode = item.type->location.end;
        }

        return false;
    }

    bool visit(Luau::AstStatDeclareExternType* klass) override
    {
        if (klass->location.begin >= pos)
            return false;
        if (klass->location.begin > closestPreviousNode)
            closestPreviousNode = klass->location.begin;

        for (const auto& item : klass->props)
        {
            if (item.ty->location.begin >= pos)
                continue;
            closestPreviousNode = std::max(closestPreviousNode, item.ty->location.begin);
            item.ty->visit(this);
            if (item.ty->location.end <= pos)
                closestPreviousNode = std::max(closestPreviousNode, item.ty->location.end);
        }

        return false;
    }

    bool visit(Luau::AstStatBlock* block) override
    {
        // If the position is after the block, then it can be ignored
        // If the position is within the block, then we know we can cut anything before the block,
        // so set the previous node location to the block entry
        if (block->location.begin >= pos)
            return false;
        if (block->location.begin > closestPreviousNode)
            closestPreviousNode = block->location.begin;

        for (Luau::AstStat* stat : block->body)
        {
            if (stat->location.begin >= pos)
                continue;
            stat->visit(this);
            if (stat->location.end <= pos && stat->location.end > closestPreviousNode)
                closestPreviousNode = stat->location.end;
        }

        return false;
    }

    bool visit(Luau::AstType* ty) override
    {
        return true;
    }

    bool visit(Luau::AstTypePack* ty) override
    {
        return true;
    }
};

std::vector<Luau::Comment> getCommentLocations(const Luau::SourceModule* module, const Luau::Location& node)
{
    if (!module || !module->root)
        return {};

    AttachCommentsVisitor visitor{node, module->commentLocations};
    visitor.visit(module->root);
    return visitor.attachComments();
}

/// Get all moonwave-style documentation comments
/// Performs transformations so that the comments are normalised to lines inside of it (i.e., trimming whitespace, removing comment start/end)
std::vector<std::string> WorkspaceFolder::getComments(const Luau::ModuleName& moduleName, const Luau::Location& node)
{
    Luau::SourceModule* sourceModule;
    TextDocumentPtr textDocument{nullptr};

    if (auto it = definitionsFileState.find(moduleName); it != definitionsFileState.end())
    {
        sourceModule = &it->second.sourceModule;
        textDocument = TextDocumentPtr(&it->second.textDocument);
    }
    else
    {
        sourceModule = frontend.getSourceModule(moduleName);
        if (!sourceModule)
            return {};

        textDocument = fileResolver.getOrCreateTextDocumentFromModuleName(moduleName);
        if (!textDocument)
            return {};
    }

    return readComments(moduleName, **textDocument, getCommentLocations(sourceModule, node), /* includeAllComments= */ false);
}

/// Whether a statement only requires modules, as in `local Module = require("./module")`
static bool isRequireStatement(const Luau::AstStat* stat)
{
    auto local = stat->as<Luau::AstStatLocal>();
    return local && local->values.size > 0 &&
           std::all_of(local->values.begin(), local->values.end(),
               [](const Luau::AstExpr* value)
               {
                   auto call = value->as<Luau::AstExprCall>();
                   auto function = call ? call->func->as<Luau::AstExprGlobal>() : nullptr;
                   return function && function->name == "require";
               });
}

std::vector<std::string> WorkspaceFolder::getModuleComments(const Luau::ModuleName& moduleName)
{
    auto sourceModule = frontend.getSourceModule(moduleName);
    auto textDocument = fileResolver.getOrCreateTextDocumentFromModuleName(moduleName);
    if (!sourceModule || !sourceModule->root || !textDocument)
        return {};

    // The lines that hold the modules this one requires, and the line where the rest of its code starts
    std::vector<std::pair<unsigned int, unsigned int>> requireLines;
    auto codeLine = std::numeric_limits<unsigned int>::max();
    for (auto stat : sourceModule->root->body)
    {
        if (!isRequireStatement(stat))
        {
            codeLine = stat->location.begin.line;
            break;
        }
        requireLines.emplace_back(stat->location.begin.line, stat->location.end.line);
    }
    auto isRequireLine = [&](unsigned int line)
    {
        return std::any_of(requireLines.begin(), requireLines.end(),
            [&](const auto& lines)
            {
                return line >= lines.first && line <= lines.second;
            });
    };

    std::vector<Luau::Comment> commentLocations;
    // A comment right above code describes that instead, and one behind code belongs to its line
    auto isModuleComment = [&]()
    {
        const auto nextLine = commentLocations.empty() ? 0 : commentLocations.back().location.end.line + 1;
        return !commentLocations.empty() && nextLine < codeLine && !isRequireLine(nextLine);
    };
    for (const auto& comment : sourceModule->commentLocations)
    {
        const auto line = comment.location.begin.line;
        if (line >= codeLine)
            break;
        if (!commentLocations.empty() && line > commentLocations.back().location.end.line + 1)
        {
            if (isModuleComment())
                break;
            commentLocations.clear();
        }
        const bool isDirective = std::any_of(sourceModule->hotcomments.begin(), sourceModule->hotcomments.end(),
            [&](const auto& directive)
            {
                return directive.location.begin == comment.location.begin;
            });
        if (!isDirective && !isRequireLine(line))
            commentLocations.push_back(comment);
    }
    if (!isModuleComment())
        return {};
    return readComments(moduleName, **textDocument, commentLocations, /* includeAllComments= */ true);
}

std::vector<std::string> WorkspaceFolder::readComments(
    const Luau::ModuleName& moduleName, const TextDocument& textDocument, const std::vector<Luau::Comment>& commentLocations, bool includeAllComments)
{
    if (commentLocations.empty())
        return {};
    if (commentSources)
        commentSources->emplace_back(moduleName, commentLocations.front().location.begin);

    std::vector<std::string> comments{};
    for (auto& comment : commentLocations)
    {
        if (comment.type == Luau::Lexeme::Type::BrokenComment)
            continue;

        auto commentText = textDocument.getText(
            lsp::Range{textDocument.convertPosition(comment.location.begin), textDocument.convertPosition(comment.location.end)});

        // Trim whitespace
        trim(commentText);

        // Parse the comment text for information
        if (comment.type == Luau::Lexeme::Type::Comment)
        {
            if (Luau::startsWith(commentText, "--- "))
            {
                comments.emplace_back(commentText.substr(4));
            }
            else if (commentText == "---")
            {
                comments.emplace_back("\n");
            }
            else if (includeAllComments && !Luau::startsWith(commentText, "---"))
            {
                comments.emplace_back(commentText == "--" ? "\n" : commentText.substr(Luau::startsWith(commentText, "-- ") ? 3 : 2));
            }
        }
        else if (comment.type == Luau::Lexeme::Type::BlockComment)
        {
            std::regex comment_regex("^--\\[(=*)\\[");
            std::smatch comment_match;

            if (std::regex_search(commentText, comment_match, comment_regex))
            {
                LUAU_ASSERT(comment_match.size() == 2);
                // Construct "--[=[" and "--]=]" which will be ignored
                std::string start_string = "--[" + std::string(comment_match[1].length(), '=') + "[";
                std::string end_string = "]" + std::string(comment_match[1].length(), '=') + "]";

                // Parse each line separately
                for (auto& line : Luau::split(commentText, '\n'))
                {
                    auto lineText = std::string(line);
                    trim_end(lineText);

                    auto trimmedLineText = std::string(line);
                    trim(trimmedLineText);
                    if (trimmedLineText == start_string || trimmedLineText == end_string)
                        continue;
                    comments.emplace_back(lineText);
                }

                // Trim common indentation, but ignore empty lines
                size_t indentLevel = std::string::npos;
                for (auto& line : comments)
                {
                    if (line == "")
                        continue;
                    indentLevel = std::min(indentLevel, line.find_first_not_of(" \n\r\t"));
                }
                for (auto& line : comments)
                {
                    if (line == "")
                        continue;
                    line.erase(0, indentLevel);
                }
            }
        }
    }

    return comments;
}

std::optional<std::string> WorkspaceFolder::getDocumentationForType(const Luau::TypeId ty, bool includeFunctionDetails)
{
    auto followedTy = Luau::follow(ty);
    if (auto ftv = Luau::get<Luau::FunctionType>(followedTy); ftv && ftv->definition && ftv->definition->definitionModuleName)
    {
        auto comments = getComments(ftv->definition->definitionModuleName.value(), ftv->definition->definitionLocation);
        return printMoonwaveDocumentation(
            comments, includeFunctionDetails && !comments.empty() ? findFunctionDetails(followedTy) : FunctionDetails{});
    }
    else if (auto ttv = Luau::get<Luau::TableType>(followedTy); ttv && !ttv->definitionModuleName.empty())
    {
        return printMoonwaveDocumentation(getComments(ttv->definitionModuleName, ttv->definitionLocation));
    }
    else if (auto etv = Luau::get<Luau::ExternType>(followedTy); etv && !etv->definitionModuleName.empty() && etv->definitionLocation)
    {
        return printMoonwaveDocumentation(getComments(etv->definitionModuleName, *etv->definitionLocation));
    }
    return std::nullopt;
}

std::optional<std::string> WorkspaceFolder::getDocumentationForTypeReference(const Luau::ModuleName& moduleName, const Luau::ScopePtr& scope,
    const std::optional<Luau::AstName>& prefix, const Luau::Name& typeName, bool forAutocomplete)
{
    if (prefix)
    {
        auto importedModuleName = lookupImportedModule(*scope, prefix->value);
        if (!importedModuleName)
            return std::nullopt;
        auto importedModule = getModule(*importedModuleName, /* forAutocomplete: */ forAutocomplete);
        if (!importedModule)
            return std::nullopt;
        if (const auto it = importedModule->exportedTypeBindings.find(typeName);
            it != importedModule->exportedTypeBindings.end() && it->second.definitionLocation)
            return printMoonwaveDocumentation(getComments(*importedModuleName, *it->second.definitionLocation));
        return std::nullopt;
    }
    else
    {
        auto typeLocation = lookupTypeLocation(*scope, typeName);
        if (!typeLocation)
            return std::nullopt;
        return printMoonwaveDocumentation(getComments(moduleName, *typeLocation));
    }
}

std::optional<std::string> WorkspaceFolder::getDocumentationForAstNode(
    const Luau::ModuleName& moduleName, const Luau::AstNode* node, const Luau::ScopePtr scope)
{
    if (auto ref = node->as<Luau::AstTypeReference>())
        return getDocumentationForTypeReference(moduleName, scope, ref->prefix, ref->name.value, /* forAutocomplete= */ false);
    else if (auto alias = node->as<Luau::AstStatTypeAlias>())
    {
        return printMoonwaveDocumentation(getComments(moduleName, alias->location));
    }
    return std::nullopt;
}

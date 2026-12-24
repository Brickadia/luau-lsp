#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>

#include "Luau/ToString.h"
#include "LSP/DocumentationParser.hpp"
#include "LSP/LuauDocumentation.hpp"
#include "LSP/LuauExt.hpp"
#include "LSP/Workspace.hpp"
#include "LuauFileUtils.hpp"

static constexpr std::string_view kLuauGlobal = "@luau/global/";

/// A folder that only this user can write to. Elsewhere, someone else could replace the file with a link to one of the user's files.
static std::optional<std::filesystem::path> getUserCacheDirectory()
{
#ifdef _WIN32
    // Windows has a temporary folder for each user
    std::error_code error;
    auto directory = std::filesystem::temp_directory_path(error);
    return error ? std::nullopt : std::make_optional(directory);
#else
    // Other systems share theirs. A relative path would be inside the folder that the server was started in, which may not be trusted.
    if (auto cache = std::getenv("XDG_CACHE_HOME"); cache && std::filesystem::path(cache).is_absolute())
        return std::filesystem::path(cache);
    if (auto home = std::getenv("HOME"); home && std::filesystem::path(home).is_absolute())
        return std::filesystem::path(home) / ".cache";
    return std::nullopt;
#endif
}

const Uri& getStandardLibraryUri()
{
    static const Uri uri = []
    {
        auto directory = getUserCacheDirectory();
        return directory ? Uri::file((*directory / "brickadia-luau" / "LuauStandardLibrary.d.luau").u8string()) : Uri{};
    }();
    return uri;
}

namespace
{
/// Writes declarations, and remembers where each name is
struct DeclarationWriter
{
    const WorkspaceFolder& workspace;
    std::string text;
    size_t line = 0;
    std::unordered_map<Luau::DocumentationSymbol, lsp::Range> locations;

    void writeLine(const std::string& content)
    {
        text += content + "\n";
        ++line;
    }

    void writeComment(const std::string& indent, const std::string& comment)
    {
        std::istringstream lines(comment);
        for (std::string content; std::getline(lines, content);)
        {
            trim_end(content);
            writeLine(indent + (content.empty() ? "---" : "--- " + content));
        }
    }

    void writeDocumentation(const std::string& indent, const Luau::DocumentationSymbol& symbol)
    {
        if (auto description = workspace.printDocumentationForSymbol(symbol, /* includeParamsAndReturns= */ false))
            writeComment(indent, *description);

        const Luau::DocumentationDatabase* own = &workspace.documentation;
        const Luau::DocumentationDatabase* shared = workspace.client ? &workspace.client->documentation : nullptr;
        for (auto database : {own, shared})
        {
            auto documentation = database ? database->find(symbol) : nullptr;
            auto function = documentation ? documentation->get_if<Luau::FunctionDocumentation>() : nullptr;
            if (!function)
                continue;
            for (const auto& parameter : function->parameters)
                if (!parameter.documentation.empty())
                    writeComment(indent, "@param " + parameter.name + " | " + parameter.documentation);
            break;
        }
    }

    void writeDeclaration(const Luau::DocumentationSymbol& symbol, const std::string& before, const std::string& name, const std::string& after)
    {
        // The names only have ASCII characters
        locations[symbol] = lsp::Range{{line, before.size()}, {line, before.size() + name.size()}};
        writeLine(before + name + after);
    }

    void writeGlobal(const std::string& name, Luau::TypeId type)
    {
        Luau::ToStringOptions opts;
        opts.exhaustive = true;
        opts.functionTypeArguments = true;
        opts.hideTableKind = true;
        opts.maxTypeLength = 0;
        opts.maxTableLength = 0;

        auto symbol = std::string(kLuauGlobal) + name;
        writeLine("");
        writeDocumentation("", symbol);

        if (auto function = Luau::get<Luau::FunctionType>(type))
        {
            auto declaration = Luau::toStringNamedFunction(name, *function, opts);
            writeDeclaration(symbol, "declare function ", name, declaration.substr(std::min(name.size(), declaration.size())));
            return;
        }

        auto table = Luau::get<Luau::TableType>(type);
        if (!table || table->props.empty())
        {
            writeDeclaration(symbol, "declare ", name, ": " + Luau::toString(type, opts));
            return;
        }

        writeDeclaration(symbol, "declare ", name, ": {");
        bool isFirst = true;
        for (const auto& [propName, prop] : table->props)
        {
            if (!prop.readTy)
                continue;
            if (!isFirst)
                writeLine("");
            isFirst = false;

            auto propSymbol = symbol + "." + propName;
            writeDocumentation("\t", propSymbol);
            writeDeclaration(propSymbol, "\t", propName, ": " + Luau::toString(*prop.readTy, opts) + ",");
        }
        writeLine("}");
    }
};
} // namespace

void WorkspaceFolder::loadStandardLibrary()
{
    if (!standardLibraryLocations.empty())
        return;

    std::map<std::string, Luau::TypeId> globals;
    for (const auto& [symbol, binding] : frontend.globals.globalScope->bindings)
        if (binding.documentationSymbol && Luau::startsWith(*binding.documentationSymbol, kLuauGlobal))
            globals.emplace(symbol.c_str(), Luau::follow(binding.typeId));

    DeclarationWriter writer{*this};
    writer.writeLine("-- The parts of Luau's standard library that this project can use.");
    writer.writeLine("-- The language server writes this file so that they can be looked up. Editing it changes nothing.");
    for (const auto& [name, documentation] : getBuiltinTypes())
    {
        if (!frontend.globals.globalScope->lookupType(name))
            continue;
        writer.writeLine("");
        writer.writeComment("", documentation);
        writer.writeDeclaration(kBuiltinTypeSymbol + name, "type ", name, "");
    }
    for (const auto& [name, type] : globals)
        writer.writeGlobal(name, type);
    standardLibraryLocations = std::move(writer.locations);
    standardLibraryText = std::move(writer.text);
}

std::vector<lsp::Location> WorkspaceFolder::gotoStandardLibrary(const std::optional<Luau::DocumentationSymbol>& documentationSymbol)
{
    if (!documentationSymbol || !Luau::startsWith(*documentationSymbol, "@luau/"))
        return {};

    const auto& uri = getStandardLibraryUri();
    if (uri.path.empty())
        return {};

    loadStandardLibrary();
    auto location = standardLibraryLocations.find(documentationSymbol->substr(0, documentationSymbol->find("/overload/")));
    if (location == standardLibraryLocations.end())
        return {};

    // The file can be removed or written by another project in the meantime
#ifdef _WIN32
    const std::filesystem::path path(Luau::FileUtils::fromUtf8(uri.fsPath()));
#else
    const std::filesystem::path path(uri.fsPath());
#endif
    std::ifstream existing(path, std::ios::binary);
    std::string current{std::istreambuf_iterator<char>(existing), std::istreambuf_iterator<char>()};
    existing.close();
    if (current != standardLibraryText)
    {
        std::error_code error;
        std::filesystem::create_directories(path.parent_path(), error);
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        file << standardLibraryText;
        file.close();
        if (!file)
            return {};
    }

    return {lsp::Location{uri, location->second}};
}

/// The file as it is now. Another project may have written it, with other declarations and comments than this one would.
static TextDocument readStandardLibraryFile()
{
    const auto& uri = getStandardLibraryUri();
    return TextDocument(uri, "luau", 0, Luau::FileUtils::readFile(uri.fsPath()).value_or(""));
}

/// Finds what is named at a position in the standard library file. If it is declared there, also returns its declaration.
static std::pair<Luau::DocumentationSymbol, std::string> findStandardLibraryName(const TextDocument& document, const lsp::Position& position)
{
    if (position.line >= document.lineCount())
        return {};

    const auto column = document.convertPosition(position).column;
    const auto word = getWordAtPosition(document, document.convertPosition(position));
    auto line = document.getLine(position.line);
    trim_end(line);
    if (word.empty())
        return {};

    // The name that the line declares, after what is before it
    auto isDeclared = [&](const std::string& before)
    {
        return Luau::startsWith(line, before + word) && column >= before.size() && column <= before.size() + word.size();
    };
    // Libraries only show their name, and members don't show the comma after them
    auto getDeclaration = [&]
    {
        auto declaration = line;
        trim(declaration);
        for (const std::string end : {": {", ","})
            if (endsWith(declaration, end))
                declaration.erase(declaration.size() - end.size());
        return declaration;
    };

    const auto global = std::string(kLuauGlobal) + word;
    if (isDeclared("declare function ") || (isDeclared("declare ") && word != "function"))
        return {global, getDeclaration()};
    if (isDeclared("\t") && Luau::startsWith(line, "\t" + word + ":"))
    {
        const std::string before = "declare ";
        for (size_t above = position.line; above-- > 0;)
            if (auto library = document.getLine(above); Luau::startsWith(library, before))
                return {std::string(kLuauGlobal) + library.substr(before.size(), library.find(':') - before.size()) + "." + word, getDeclaration()};
        return {};
    }

    const bool isComment = line.find_first_not_of('\t') == line.find("--");
    // Words in comments are only names if they are in backticks
    if (isComment && line.find("`" + word + "`") == std::string::npos)
        return {};
    if (getBuiltinTypes().count(word))
        return {kBuiltinTypeSymbol + word, "type " + word};
    if (isComment)
        return {global, ""};
    return {};
}

std::optional<lsp::Hover> WorkspaceFolder::hoverStandardLibrary(const lsp::HoverParams& params)
{
    auto [symbol, declaration] = findStandardLibraryName(readStandardLibraryFile(), params.position);
    if (symbol.empty())
        return std::nullopt;

    auto documentation = Luau::startsWith(symbol, kBuiltinTypeSymbol) ? getBuiltinTypeDocumentation(symbol.substr(kBuiltinTypeSymbol.size()))
                                                                      : printDocumentationForSymbol(symbol);
    const bool isDocumented = documentation && !documentation->empty();
    if (declaration.empty())
    {
        // Named in a comment, so it may not exist
        loadStandardLibrary();
        if (!standardLibraryLocations.count(symbol))
            return std::nullopt;
        declaration = "declare " + symbol.substr(kLuauGlobal.size());
    }

    auto contents = codeBlock("luau", declaration);
    if (isDocumented)
        contents += kDocumentationBreaker + *documentation;
    return lsp::Hover{{lsp::MarkupKind::Markdown, contents}};
}

lsp::DefinitionResult WorkspaceFolder::gotoDefinitionInStandardLibrary(const lsp::DefinitionParams& params)
{
    auto symbol = findStandardLibraryName(readStandardLibraryFile(), params.position).first;
    return symbol.empty() ? std::vector<lsp::Location>{} : gotoStandardLibrary(symbol);
}

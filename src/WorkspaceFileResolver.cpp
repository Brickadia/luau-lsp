#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <optional>
#include <unordered_map>
#include <iostream>
#include "Luau/Ast.h"
#include "Luau/Compiler.h"
#include "Luau/LuauConfig.h"
#include "LSP/Utils.hpp"
#include "LSP/WorkspaceFileResolver.hpp"

#include "Luau/TimeTrace.h"
#include "LuauFileUtils.hpp"

#include "Plugin/PluginManager.hpp"
#include "Plugin/PluginTextDocument.hpp"
#include "Plugin/SourceMapping.hpp"

#include "lua.h"
#include "lualib.h"
#include "nlohmann/json.hpp"

struct LuauConfigInterruptInfo
{
    double deadline = 0.0;
    std::shared_ptr<Luau::FrontendCancellationToken> cancellationToken;
    std::string module;
    bool timedOut = false;
    bool cancelled = false;
};

Luau::ModuleName WorkspaceFileResolver::getModuleName(const Uri& name) const
{
    // Handle non-file schemes
    if (name.scheme != "file")
        return name.toString();

    if (auto virtualPath = platform->resolveToVirtualPath(name))
        return *virtualPath;

    return name.fsPath();
}

Uri WorkspaceFileResolver::getUri(const Luau::ModuleName& moduleName) const
{
    if (platform->isVirtualPath(moduleName))
    {
        if (auto uri = platform->resolveToRealPath(moduleName))
            return *uri;
    }

    // TODO: right now we map to file paths for module names, unless it's a non-file uri. Should we store uris directly instead?
    // Then this would be Uri::parse
    return Uri::file(moduleName);
}

const TextDocument* WorkspaceFileResolver::getManagedTextDocument(const lsp::DocumentUri& uri) const
{
    auto it = managedFiles.find(uri);
    if (it != managedFiles.end())
        return &it->second;

    return nullptr;
}

const TextDocument* WorkspaceFileResolver::getTextDocument(const lsp::DocumentUri& uri) const
{
    // Get the original managed document
    auto* original = getManagedTextDocument(uri);
    if (!original)
        return nullptr;

    // If no plugins active, return original
    if (!pluginManager || !pluginManager->hasPlugins())
        return original;

    // Check cache for existing plugin document
    auto it = pluginDocuments.find(uri);
    if (it != pluginDocuments.end() && it->second && it->second->version() == original->version())
        return it->second.get();

    // Apply plugins to transform the document
    auto moduleName = getModuleName(uri);
    auto transformed = applyPluginTransformation(original->getText(), uri, moduleName);

    if (!transformed)
        return original;

    auto pluginDoc = std::make_unique<Luau::LanguageServer::Plugin::PluginTextDocument>(
        original->uri(),
        original->languageId(),
        original->version(),
        original->getText(),
        std::move(transformed->transformedSource),
        Luau::LanguageServer::Plugin::SourceMapping{std::move(transformed->edits)});

    pluginDocuments[uri] = std::move(pluginDoc);
    return pluginDocuments[uri].get();
}

void WorkspaceFileResolver::invalidatePluginDocument(const lsp::DocumentUri& uri)
{
    pluginDocuments.erase(uri);
}

void WorkspaceFileResolver::clearPluginDocuments()
{
    pluginDocuments.clear();
}

std::optional<Luau::LanguageServer::Plugin::TransformResult> WorkspaceFileResolver::applyPluginTransformation(
    const std::string& source, const Uri& uri, const std::string& moduleName) const
{
    if (!pluginManager || !pluginManager->hasPlugins())
        return std::nullopt;

    // Plugins should not apply to their own source files
    if (pluginManager->isPluginFile(uri))
        return std::nullopt;

    auto edits = pluginManager->transform(source, uri, moduleName);
    if (edits.empty())
        return std::nullopt;

    try
    {
        return Luau::LanguageServer::Plugin::SourceMapping::fromEdits(source, edits);
    }
    catch (const std::exception& e)
    {
        if (client)
            client->sendLogMessage(lsp::MessageType::Error, "Failed to apply plugin transformation: " + std::string(e.what()));
        return std::nullopt;
    }
}

const TextDocument* WorkspaceFileResolver::getTextDocumentFromModuleName(const Luau::ModuleName& name) const
{
    // managedFiles is keyed by URI. If module name is a URI that maps to a managed file, return that directly
    if (auto document = getTextDocument(Uri::parse(name)))
        return document;

    return getTextDocument(getUri(name));
}

TextDocumentPtr WorkspaceFileResolver::getOrCreateTextDocumentFromModuleName(const Luau::ModuleName& name)
{
    if (auto document = getTextDocumentFromModuleName(name))
        return TextDocumentPtr(document);

    if (auto filePath = platform->resolveToRealPath(name))
        if (auto source = readSource(name))
            return TextDocumentPtr(*filePath, "luau", source->source);

    return TextDocumentPtr(nullptr);
}

std::optional<Luau::SourceCode> WorkspaceFileResolver::readSource(const Luau::ModuleName& name)
{
    LUAU_TIMETRACE_SCOPE("WorkspaceFileResolver::readSource", "LSP");
    auto uri = getUri(name);
    auto sourceType = platform->sourceCodeTypeFromPath(uri);

    // Check if this is a managed file - use getTextDocument which handles plugin transformation
    if (auto* textDoc = getTextDocument(uri))
        return Luau::SourceCode{textDoc->getText(), sourceType};

    // Fallback to reading from platform
    if (auto source = platform->readSourceCode(name, uri))
    {
        if (auto transformed = applyPluginTransformation(*source, uri, name))
            return Luau::SourceCode{std::move(transformed->transformedSource), sourceType};
        return Luau::SourceCode{*source, sourceType};
    }

    return std::nullopt;
}

std::optional<Luau::ModuleInfo> WorkspaceFileResolver::resolveModule(
    const Luau::ModuleInfo* context, Luau::AstExpr* node, const Luau::TypeCheckLimits& limits)
{
    return platform->resolveModule(context, node, limits);
}

std::string WorkspaceFileResolver::getHumanReadableModuleName(const Luau::ModuleName& name) const
{
    if (platform->isVirtualPath(name))
    {
        if (auto realPath = platform->resolveToRealPath(name))
        {
            return realPath->fsPath() + " [" + name + "]";
        }
        else
        {
            return name;
        }
    }
    else
    {
        return name;
    }
}

const Luau::Config& WorkspaceFileResolver::getConfig(const Luau::ModuleName& name, const Luau::TypeCheckLimits& limits) const
{
    LUAU_TIMETRACE_SCOPE("WorkspaceFileResolver::getConfig", "Frontend");
    auto uri = getUri(name);
    auto base = uri.parent();

    if (base && isInitLuauFile(uri))
        base = base->parent();

    if (!base)
        return defaultConfig;

    return readConfigRec(*base, limits);
}

std::optional<std::string> WorkspaceFileResolver::parseConfig(const Uri& configPath, const std::string& contents, Luau::Config& result, bool compat)
{
    LUAU_ASSERT(configPath.parent());

    Luau::ConfigOptions::AliasOptions aliasOpts;
    aliasOpts.configLocation = configPath.parent()->fsPath();
    aliasOpts.overwriteAliases = true;

    Luau::ConfigOptions opts;
    opts.aliasOptions = std::move(aliasOpts);
    opts.compat = compat;

    return Luau::parseConfig(contents, result, opts);
}

struct LuauConfigMemoryAllocator
{
    size_t bytesUsed = 0;
    size_t maxBytes = 16u * 1024u * 1024u;

    static void* allocate(void* ud, void* ptr, size_t osize, size_t nsize)
    {
        auto* allocator = static_cast<LuauConfigMemoryAllocator*>(ud);
        const size_t oldSize = ptr ? osize : 0;

        if (nsize == 0)
        {
            if (oldSize <= allocator->bytesUsed)
                allocator->bytesUsed -= oldSize;
            else
                allocator->bytesUsed = 0;
            std::free(ptr);
            return nullptr;
        }

        if (oldSize > allocator->bytesUsed)
            return nullptr;

        const size_t afterFree = allocator->bytesUsed - oldSize;
        if (nsize > allocator->maxBytes || afterFree > allocator->maxBytes - nsize)
            return nullptr;

        void* newPtr = std::realloc(ptr, nsize);
        if (!newPtr)
            return nullptr;

        allocator->bytesUsed = afterFree + nsize;
        return newPtr;
    }
};

std::optional<std::string> WorkspaceFileResolver::parseLuauConfig(
    const Uri& configPath, const std::string& contents, Luau::Config& result, const Luau::TypeCheckLimits& limits)
{
    LUAU_ASSERT(configPath.parent());

    constexpr double kLuauConfigTimeoutSec = 1.5;
    double deadline = Luau::TimeTrace::getClock() + kLuauConfigTimeoutSec;
    if (limits.finishTime && *limits.finishTime < deadline)
        deadline = *limits.finishTime;

    LuauConfigMemoryAllocator allocator;
    std::unique_ptr<lua_State, void (*)(lua_State*)> state{lua_newstate(LuauConfigMemoryAllocator::allocate, &allocator), lua_close};
    lua_State* L = state.get();
    if (!L)
        return "Failed to allocate Luau configuration VM";

    luaL_openlibs(L);
    // Replace print before luaL_sandbox and luau_load so even LOP_GETIMPORT caches the no-op.
    lua_pushcfunction(
        L,
        [](lua_State*) -> int
        {
            return 0;
        },
        "print");
    lua_setglobal(L, "print");
    luaL_sandbox(L);

    Luau::CompileOptions compileOpts;
    std::string bytecode = Luau::compile(contents, compileOpts);
    if (luau_load(L, "=.config.luau", bytecode.data(), bytecode.size(), 0) != 0)
    {
        const char* err = lua_isstring(L, -1) ? lua_tostring(L, -1) : "Failed to load .config.luau";
        return std::string(err ? err : "Failed to load .config.luau");
    }

    LuauConfigInterruptInfo info{deadline, limits.cancellationToken, configPath.fsPath(), false, false};
    lua_setthreaddata(L, &info);
    lua_callbacks(L)->interrupt = [](lua_State* statePtr, int gc)
    {
        if (gc >= 0)
            return;
        auto* interruptInfo = static_cast<LuauConfigInterruptInfo*>(lua_getthreaddata(statePtr));
        if (!interruptInfo)
            return;
        if (Luau::TimeTrace::getClock() > interruptInfo->deadline)
        {
            interruptInfo->timedOut = true;
            lua_break(statePtr);
            return;
        }
        if (interruptInfo->cancellationToken && interruptInfo->cancellationToken->requested())
        {
            interruptInfo->cancelled = true;
            lua_break(statePtr);
        }
    };

    const int status = lua_resume(L, nullptr, 0);
    if (info.timedOut)
        return "Luau configuration timed out";
    if (info.cancelled)
        throw Luau::UserCancelError{info.module};
    if (status == LUA_BREAK || status == LUA_YIELD)
        return "configuration execution cannot yield";
    if (status != LUA_OK)
    {
        const char* err = lua_isstring(L, -1) ? lua_tostring(L, -1) : "configuration execution failed";
        return std::string(err ? err : "configuration execution failed");
    }

    if (lua_gettop(L) < 1 || lua_type(L, -1) != LUA_TTABLE)
        return "configuration did not return a table";

    // Locate the "luau" sub-table via raw iteration (no metamethods, bounded depth/entries).
    constexpr size_t kMaxConfigEntries = 2048;
    bool foundLuau = false;
    if (!lua_checkstack(L, 8))
        return "configuration stack overflow";

    lua_pushnil(L);
    size_t rootCount = 0;
    while (lua_next(L, -2) != 0)
    {
        if (++rootCount > kMaxConfigEntries)
            return "configuration table has too many entries";

        if (lua_type(L, -2) == LUA_TSTRING)
        {
            size_t kLen = 0;
            const char* kStr = lua_tolstring(L, -2, &kLen);
            if (kStr && toLower(std::string(kStr, kLen)) == "luau")
            {
                if (lua_type(L, -1) != LUA_TTABLE)
                    return "configuration value for key \"luau\" must be a table";
                foundLuau = true;
                // Keep luau table on top of stack; remove key below it.
                lua_remove(L, -2);
                break;
            }
        }
        lua_pop(L, 1);
    }

    if (!foundLuau)
        return std::nullopt;

    nlohmann::json jsonObj = nlohmann::json::object();
    lua_pushnil(L);
    size_t luauCount = 0;
    while (lua_next(L, -2) != 0)
    {
        if (++luauCount > kMaxConfigEntries)
            return "configuration \"luau\" table has too many entries";

        if (lua_type(L, -2) != LUA_TSTRING)
            return "configuration keys in \"luau\" table must be strings";

        size_t kLen = 0;
        const char* kStr = lua_tolstring(L, -2, &kLen);
        const std::string key = toLower(std::string(kStr ? kStr : "", kLen));

        if (key == "languagemode")
        {
            if (lua_type(L, -1) != LUA_TSTRING)
                return "configuration value for key \"languagemode\" must be a string";
            size_t vLen = 0;
            const char* vStr = lua_tolstring(L, -1, &vLen);
            jsonObj["languageMode"] = std::string(vStr ? vStr : "", vLen);
        }
        else if (key == "linterrors")
        {
            if (lua_type(L, -1) != LUA_TBOOLEAN)
                return "configuration value for key \"linterrors\" must be a boolean";
            jsonObj["lintErrors"] = lua_toboolean(L, -1) != 0;
        }
        else if (key == "typeerrors")
        {
            if (lua_type(L, -1) != LUA_TBOOLEAN)
                return "configuration value for key \"typeerrors\" must be a boolean";
            jsonObj["typeErrors"] = lua_toboolean(L, -1) != 0;
        }
        else if (key == "lint")
        {
            if (lua_type(L, -1) != LUA_TTABLE)
                return "configuration value for key \"lint\" must be a table";
            nlohmann::json lintObj = nlohmann::json::object();
            lua_pushnil(L);
            size_t count = 0;
            while (lua_next(L, -2) != 0)
            {
                if (++count > kMaxConfigEntries)
                    return "configuration \"lint\" table has too many entries";
                if (lua_type(L, -2) != LUA_TSTRING)
                    return "configuration keys in \"lint\" table must be strings";
                if (lua_type(L, -1) != LUA_TBOOLEAN)
                    return "configuration values in \"lint\" table must be booleans";
                size_t lkLen = 0;
                const char* lkStr = lua_tolstring(L, -2, &lkLen);
                lintObj[std::string(lkStr ? lkStr : "", lkLen)] = lua_toboolean(L, -1) != 0;
                lua_pop(L, 1);
            }
            jsonObj["lint"] = std::move(lintObj);
        }
        else if (key == "globals")
        {
            if (lua_type(L, -1) != LUA_TTABLE)
                return "configuration value for key \"globals\" must be an array of strings";
            std::vector<std::pair<size_t, std::string>> entries;
            lua_pushnil(L);
            size_t count = 0;
            while (lua_next(L, -2) != 0)
            {
                if (++count > kMaxConfigEntries)
                    return "configuration \"globals\" table has too many entries";
                if (lua_type(L, -2) != LUA_TNUMBER)
                    return "configuration array \"globals\" must only have numeric keys";
                const double rawIdx = lua_tonumber(L, -2);
                if (!std::isfinite(rawIdx) || rawIdx < 1.0 || rawIdx > static_cast<double>(kMaxConfigEntries) ||
                    std::floor(rawIdx) != rawIdx)
                    return "configuration array \"globals\" contains invalid numeric key";
                if (lua_type(L, -1) != LUA_TSTRING)
                    return "configuration value in \"globals\" table must be a string";
                size_t gLen = 0;
                const char* gStr = lua_tolstring(L, -1, &gLen);
                entries.emplace_back(static_cast<size_t>(rawIdx), std::string(gStr ? gStr : "", gLen));
                lua_pop(L, 1);
            }
            std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
            nlohmann::json globalsArr = nlohmann::json::array();
            for (size_t idx = 0; idx < entries.size(); ++idx)
            {
                if (entries[idx].first != idx + 1)
                    return "configuration array \"globals\" contains invalid numeric key";
                globalsArr.push_back(std::move(entries[idx].second));
            }
            jsonObj["globals"] = std::move(globalsArr);
        }
        else if (key == "aliases")
        {
            if (lua_type(L, -1) != LUA_TTABLE)
                return "configuration value for key \"aliases\" must be a table";
            nlohmann::json aliasesObj = nlohmann::json::object();
            lua_pushnil(L);
            size_t count = 0;
            while (lua_next(L, -2) != 0)
            {
                if (++count > kMaxConfigEntries)
                    return "configuration \"aliases\" table has too many entries";
                if (lua_type(L, -2) != LUA_TSTRING)
                    return "configuration keys in \"aliases\" table must be strings";
                if (lua_type(L, -1) != LUA_TSTRING)
                    return "configuration values in \"aliases\" table must be strings";
                size_t akLen = 0, avLen = 0;
                const char* akStr = lua_tolstring(L, -2, &akLen);
                const char* avStr = lua_tolstring(L, -1, &avLen);
                aliasesObj[std::string(akStr ? akStr : "", akLen)] = std::string(avStr ? avStr : "", avLen);
                lua_pop(L, 1);
            }
            jsonObj["aliases"] = std::move(aliasesObj);
        }

        lua_pop(L, 1);
    }

    if (jsonObj.empty())
        return std::nullopt;

    std::string serialized;
    try
    {
        serialized = jsonObj.dump();
    }
    catch (const nlohmann::json::exception&)
    {
        return "configuration contains invalid UTF-8 string";
    }

    return WorkspaceFileResolver::parseConfig(configPath, serialized, result);
}

const Luau::Config& WorkspaceFileResolver::readConfigRec(const Uri& uri, const Luau::TypeCheckLimits& limits) const
{
    auto it = configCache.find(uri);
    if (it != configCache.end())
        return it->second;

    Luau::Config result = defaultConfig;
    if (const auto& parent = uri.parent(); parent && (rootUri.path.empty() || rootUri.isAncestorOf(*parent)))
        result = readConfigRec(*parent, limits);

    auto configPath = uri.resolvePath(Luau::kConfigName);
    auto luauConfigPath = uri.resolvePath(Luau::kLuauConfigName);

    const bool allowLuauConfig = !client || client->workspaceTrusted;
    if (allowLuauConfig)
    {
        if (std::optional<std::string> contents = Luau::FileUtils::readFile(luauConfigPath.fsPath()))
        {
            if (client)
                client->sendLogMessage(lsp::MessageType::Info, "Loading Luau configuration from " + luauConfigPath.fsPath());

            std::optional<std::string> error =
                contents->size() > 1024 * 1024 ? std::optional<std::string>("Luau configuration file exceeds 1 MiB limit")
                                               : parseLuauConfig(luauConfigPath, *contents, result, limits);
            if (error)
            {
                if (client)
                {
                    lsp::Diagnostic diagnostic{{{0, 0}, {0, 0}}};
                    diagnostic.message = *error;
                    diagnostic.severity = lsp::DiagnosticSeverity::Error;
                    diagnostic.source = "Luau";
                    client->publishDiagnostics({luauConfigPath, std::nullopt, {diagnostic}});
                }
                else
                    // TODO: this should never be reached anymore
                    std::cerr << luauConfigPath.toString() << ": " << *error;
            }
            else
            {
                if (client)
                    // Clear errors presented for file
                    client->publishDiagnostics({luauConfigPath, std::nullopt, {}});
            }
        }
    }
    if (std::optional<std::string> contents = Luau::FileUtils::readFile(configPath.fsPath()))
    {
        if (client)
            client->sendLogMessage(lsp::MessageType::Info, "Loading Luau configuration from " + configPath.fsPath());

        std::optional<std::string> error = parseConfig(configPath, *contents, result);
        if (error)
        {
            if (client)
            {
                lsp::Diagnostic diagnostic{{{0, 0}, {0, 0}}};
                diagnostic.message = *error;
                diagnostic.severity = lsp::DiagnosticSeverity::Error;
                diagnostic.source = "Luau";
                client->publishDiagnostics({configPath, std::nullopt, {diagnostic}});
            }
            else
                // TODO: this should never be reached anymore
                std::cerr << configPath.toString() << ": " << *error;
        }
        else
        {
            if (client)
                // Clear errors presented for file
                client->publishDiagnostics({configPath, std::nullopt, {}});
        }
    }

    return configCache[uri] = result;
}

void WorkspaceFileResolver::clearConfigCache()
{
    configCache.clear();
}

bool WorkspaceFileResolver::isPluginFile(const Luau::ModuleName& name) const
{
    if (!pluginManager || !pluginManager->hasPlugins())
        return false;

    auto uri = getUri(name);
    if (uri.scheme != "file")
        return false;

    return pluginManager->isPluginFile(uri);
}

std::optional<std::string> WorkspaceFileResolver::getEnvironmentForModule(const Luau::ModuleName& name) const
{
    if (isPluginFile(name))
        return "LSPPlugin";

    const bool hasContentDefs = hasContentDefinitions;
    const bool hasTerrainDefs = hasTerrainDefinitions;
    if (!hasContentDefs && !hasTerrainDefs && runtimeEnvironmentOverride.empty())
        return std::nullopt;

    if (hasContentDefs || hasTerrainDefs)
    {
        auto uri = getUri(name);
        if (uri.scheme == "file")
        {
            const std::filesystem::path parentPath = std::filesystem::path(uri.fsPath()).parent_path();
            std::vector<std::filesystem::path> segments(parentPath.begin(), parentPath.end());
            for (auto it = segments.rbegin(); it != segments.rend(); ++it)
            {
                if (*it == "define")
                {
                    if (hasContentDefs)
                        return ContentEnvironment;
                    break;
                }
                if (*it == "assets")
                {
                    if (hasTerrainDefs)
                        return TerrainEnvironment;
                    break;
                }
                if (*it == "server" || *it == "client" || *it == "gamemode")
                    break;
            }
        }
    }

    if (!runtimeEnvironmentOverride.empty())
        return runtimeEnvironmentOverride;

    return RuntimeEnvironment;
}

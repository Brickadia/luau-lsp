#include "LSP/Workspace.hpp"

#include <memory>

#include "LSP/Diagnostics.hpp"
#include "LSP/DocumentationParser.hpp"
#include "LSP/LuauExt.hpp"
#include "Platform/LSPPlatform.hpp"
#include "Plugin/PluginManager.hpp"
#include "Plugin/PluginDefinitions.hpp"
#include "glob/match.h"
#include "Luau/BuiltinDefinitions.h"
#include "Luau/Clone.h"
#include "Luau/NotNull.h"
#include "Luau/Parser.h"
#include "Luau/TimeTrace.h"
#include "Luau/TypeInfer.h"
#include "LuauFileUtils.hpp"

LUAU_FASTFLAG(LuauSolverV2)

void throwIfCancelled(const LSPCancellationToken& cancellationToken)
{
    if (cancellationToken && cancellationToken->requested())
        throw RequestCancelledException();
}

const Luau::ModulePtr WorkspaceFolder::getModule(const Luau::ModuleName& moduleName, bool forAutocomplete) const
{
    if (FFlag::LuauSolverV2 || !forAutocomplete)
        return frontend.moduleResolver.getModule(moduleName);
    else
        return frontend.moduleResolverForAutocomplete.getModule(moduleName);
}

void WorkspaceFolder::openTextDocument(const lsp::DocumentUri& uri, const lsp::DidOpenTextDocumentParams& params)
{
    LUAU_ASSERT(isReady);
    fileResolver.managedFiles.emplace(
        std::make_pair(uri, TextDocument(uri, params.textDocument.languageId, params.textDocument.version, params.textDocument.text)));

    // Mark the file as dirty as we don't know what changes were made to it
    auto moduleName = fileResolver.getModuleName(uri);
    frontend.markDirty(moduleName);
    if (brickadiaContent.updateDocument(uri, params.textDocument.text))
        refreshRuntimeContentOverlay();
}

static bool isWorkspaceDiagnosticsEnabled(const Client* client, const ClientConfiguration& config)
{
    return client->getWorkspaceDiagnosticsToken() && config.diagnostics.workspace;
}

void WorkspaceFolder::updateTextDocument(const lsp::DocumentUri& uri, const lsp::DidChangeTextDocumentParams& params)
{
    LUAU_ASSERT(isReady);

    if (fileResolver.managedFiles.find(uri) == fileResolver.managedFiles.end())
    {
        client->sendLogMessage(lsp::MessageType::Error, "Text Document not loaded locally: " + uri.toString());
        return;
    }
    auto& textDocument = fileResolver.managedFiles.at(uri);
    textDocument.update(params.contentChanges, params.textDocument.version);
    if (brickadiaContent.updateDocument(uri, textDocument.getText()))
        refreshRuntimeContentOverlay();

    // Invalidate plugin cache for this document - forces re-transformation on next access
    fileResolver.invalidatePluginDocument(uri);

    // Keep a vector of reverse dependencies marked dirty to extend diagnostics for them
    std::vector<Luau::ModuleName> markedDirty{};

    // Mark the module dirty for the typechecker
    frontend.markDirty(fileResolver.getModuleName(uri), &markedDirty);

    // In pull based diagnostics module, documentDiagnostics will update the necessary files
    // But if we are still using push-based diagnostics, we need to send updates
    auto config = client->getConfiguration(rootUri);
    if (!usingPullDiagnostics(client->capabilities))
    {
        // Convert the diagnostics report into a series of diagnostics published for each relevant file
        auto diagnostics = documentDiagnostics(lsp::DocumentDiagnosticParams{{uri}}, /* cancellationToken= */ nullptr);
        client->publishDiagnostics(lsp::PublishDiagnosticsParams{uri, params.textDocument.version, diagnostics.items});

        // Compute diagnostics for reverse dependencies
        // TODO: should we put this inside documentDiagnostics so it works in the pull based model as well? (its a reverse BFS which is expensive)
        if (config.diagnostics.includeDependents)
        {
            for (auto& moduleName : markedDirty)
            {
                auto dirtyUri = fileResolver.getUri(moduleName);
                if (dirtyUri != uri && diagnostics.relatedDocuments.find(dirtyUri) == diagnostics.relatedDocuments.end() &&
                    !isIgnoredFile(dirtyUri, config))
                {
                    auto dependencyDiags = documentDiagnostics(
                        lsp::DocumentDiagnosticParams{{dirtyUri}}, /* cancellationToken=*/nullptr, /* allowUnmanagedFiles= */ true);
                    client->publishDiagnostics(lsp::PublishDiagnosticsParams{dirtyUri, std::nullopt, dependencyDiags.items});
                }
            }
        }
    }
}

void WorkspaceFolder::onDidSaveTextDocument(const lsp::DocumentUri& uri, const lsp::DidSaveTextDocumentParams& params)
{
    LUAU_ASSERT(isReady);

    auto config = client->getConfiguration(rootUri);
    if (isWorkspaceDiagnosticsEnabled(client, config))
    {
        Luau::DenseHashSet<Luau::ModuleName> dependents{};
        frontend.traverseDependents(fileResolver.getModuleName(uri),
            [&dependents](Luau::SourceNode& sourceNode)
            {
                if (dependents.contains(sourceNode.name))
                    return false;

                dependents.insert(sourceNode.name);
                return true;
            });

        lsp::WorkspaceDiagnosticReportPartialResult report;

        // Convert the diagnostics report into a series of diagnostics published for each relevant file
        auto diagnostics = documentDiagnostics(lsp::DocumentDiagnosticParams{{uri}}, /* cancellationToken= */ nullptr);

        lsp::WorkspaceDocumentDiagnosticReport mainDocumentReport;
        mainDocumentReport.uri = uri;
        mainDocumentReport.kind = diagnostics.kind;
        mainDocumentReport.items = diagnostics.items;
        mainDocumentReport.items = diagnostics.items;
        report.items.emplace_back(mainDocumentReport);

        for (auto& moduleName : dependents)
        {
            auto dirtyUri = fileResolver.getUri(moduleName);
            if (dirtyUri != uri && !isIgnoredFile(dirtyUri, config))
            {
                auto dependencyDiags =
                    documentDiagnostics(lsp::DocumentDiagnosticParams{{dirtyUri}}, /* cancellationToken= */ nullptr, /* allowUnmanagedFiles= */ true);

                lsp::WorkspaceDocumentDiagnosticReport documentReport;
                documentReport.uri = dirtyUri;
                documentReport.kind = dependencyDiags.kind;
                documentReport.items = dependencyDiags.items;
                documentReport.items = dependencyDiags.items;
                report.items.emplace_back(documentReport);
            }
        }

        client->sendProgress({*client->getWorkspaceDiagnosticsToken(), report});
    }
}

// The frontend erases a module whose source is gone, which destroys its types. The retained type graph of
// an already-checked dependent may reference those types, and marking the dependents dirty is not enough:
// fragment autocomplete deliberately reads the stale type graph of a dirty module. Flag the dependents as
// having invalid dependencies so that their stale type graphs are not used until they have been rechecked
static void invalidateDependents(Luau::Frontend& frontend, const Luau::ModuleName& moduleName)
{
    frontend.traverseDependents(moduleName,
        [](Luau::SourceNode& sourceNode)
        {
            bool alreadyInvalid = sourceNode.hasInvalidModuleDependency(false) && sourceNode.hasInvalidModuleDependency(true);
            sourceNode.setInvalidModuleDependency(true, /* forAutocomplete= */ false);
            sourceNode.setInvalidModuleDependency(true, /* forAutocomplete= */ true);
            return !alreadyInvalid;
        });
}

void WorkspaceFolder::closeTextDocument(const lsp::DocumentUri& uri)
{
    fileResolver.managedFiles.erase(uri);
    if (brickadiaContent.closeDocument(uri))
        refreshRuntimeContentOverlay();

    // Mark the module as dirty as we no longer track its changes
    auto config = client->getConfiguration(rootUri);
    auto moduleName = fileResolver.getModuleName(uri);
    if (!uri.exists())
        invalidateDependents(frontend, moduleName);
    frontend.markDirty(moduleName);

    // Refresh workspace diagnostics to clear diagnostics on ignored files
    if (!config.diagnostics.workspace || isIgnoredFile(uri))
        clearDiagnosticsForFile(uri);
}

void WorkspaceFolder::clearDiagnosticsForFiles(const std::vector<lsp::DocumentUri>& uris) const
{
    if (!client->capabilities.textDocument || !client->capabilities.textDocument->diagnostic)
    {
        for (const auto& uri : uris)
            client->publishDiagnostics(lsp::PublishDiagnosticsParams{uri, std::nullopt, {}});
    }
    else if (client->getWorkspaceDiagnosticsToken())
    {
        std::vector<lsp::WorkspaceDocumentDiagnosticReport> reports;
        reports.reserve(uris.size());
        for (const auto& uri : uris)
        {
            lsp::WorkspaceDocumentDiagnosticReport report;
            report.uri = uri;
            report.kind = lsp::DocumentDiagnosticReportKind::Full;
            reports.push_back(report);
        }
        lsp::WorkspaceDiagnosticReportPartialResult report{reports};
        client->sendProgress({client->getWorkspaceDiagnosticsToken().value(), report});
    }
    else
    {
        client->refreshWorkspaceDiagnostics();
    }
}

void WorkspaceFolder::clearDiagnosticsForFile(const lsp::DocumentUri& uri)
{
    clearDiagnosticsForFiles({uri});
}

static const char* kWatchedFilesProgressToken = "luau/onDidChangeWatchedFiles";

void WorkspaceFolder::onDidChangeWatchedFiles(const std::vector<lsp::FileEvent>& changes)
{
    client->sendTrace("workspace: processing " + std::to_string(changes.size()) + " watched files changes");

    client->createWorkDoneProgress(kWatchedFilesProgressToken);
    client->sendWorkDoneProgressBegin(kWatchedFilesProgressToken, "Luau: Processing " + std::to_string(changes.size()) + " file changes");

    auto config = client->getConfiguration(rootUri);

    std::vector<Luau::ModuleName> dirtyFiles;
    std::vector<Luau::ModuleName> deletedModules;
    std::vector<Uri> deletedFiles;
    bool pluginFileChanged = false;
    bool overlayDirty = false;

    for (const auto& change : changes)
    {
        platform->onDidChangeWatchedFiles(change);
        if (brickadiaContent.onDidChangeWatchedFile(change))
            overlayDirty = true;

        if (change.uri.filename() == ".luaurc" || change.uri.filename() == ".config.luau")
        {
            client->sendLogMessage(lsp::MessageType::Info, "Acknowledge config changed for workspace " + name + ", clearing configuration cache");
            fileResolver.clearConfigCache();

            // Recompute diagnostics
            recomputeDiagnostics(config);
        }
        else if (change.uri.extension() == ".lua" || change.uri.extension() == ".luau")
        {
            if (isDefinitionFile(change.uri, config))
                continue;

            if (!pluginFileChanged && isPluginFile(change.uri))
                pluginFileChanged = true;

            auto moduleName = fileResolver.getModuleName(change.uri);

            if (change.type == lsp::FileChangeType::Deleted)
            {
                // Fully erase the module from the frontend's caches (including `sourceNodes`, which
                // is what drives string require auto-import suggestions) so a renamed/deleted file
                // stops being suggested. This also marks any dependents dirty so they get rechecked.
                invalidateDependents(frontend, moduleName);
                deletedModules.push_back(moduleName);
                deletedFiles.push_back(change.uri);
            }
            else
            {
                // Note: we should always mark as dirty, even if the file is ignored
                frontend.markDirty(moduleName, &dirtyFiles);
            }
        }
    }

    if (overlayDirty)
        refreshRuntimeContentOverlay();

    if (pluginFileChanged)
        reloadPlugins();

    if (!deletedModules.empty())
        frontend.clearModules(deletedModules);

    // Parse require graph for files if indexing enable
    if (config.index.enabled && appliedFirstTimeConfiguration)
        frontend.parseModules(dirtyFiles);

    // Clear the diagnostics for files in case it was not managed
    clearDiagnosticsForFiles(deletedFiles);

    client->sendWorkDoneProgressEnd(kWatchedFilesProgressToken);
}

/// Whether the file has been marked as ignored by any of the ignored lists in the configuration
bool WorkspaceFolder::isIgnoredFile(const Uri& uri, const std::optional<ClientConfiguration>& givenConfig) const
{
    // We want to test globs against a relative path to workspace, since that's what makes most sense
    auto relativePathString = uri.lexicallyRelative(rootUri);
    auto config = givenConfig ? *givenConfig : client->getConfiguration(rootUri);
    std::vector<std::string> patterns = config.ignoreGlobs; // TODO: extend further?
    for (auto& pattern : patterns)
    {
        if (glob::gitignore_glob_match(relativePathString, pattern))
        {
            return true;
        }
    }
    return false;
}

bool WorkspaceFolder::isIgnoredFileForAutoImports(const Uri& uri, const std::optional<ClientConfiguration>& givenConfig) const
{
    // We want to test globs against a relative path to workspace, since that's what makes most sense
    auto relativePathString = uri.lexicallyRelative(rootUri);
    auto config = givenConfig ? *givenConfig : client->getConfiguration(rootUri);
    std::vector<std::string> patterns = config.completion.imports.ignoreGlobs;
    for (auto& pattern : patterns)
    {
        if (glob::gitignore_glob_match(relativePathString, pattern))
        {
            return true;
        }
    }
    return false;
}

static Uri resolveFileUri(const Uri& rootUri, const std::string& file)
{
    if (Luau::FileUtils::isAbsolutePath(file))
        return Uri::file(file);
    if (!rootUri.path.empty() && rootUri.scheme == "file")
        return rootUri.resolvePath(file);
    return Uri::file(file);
}

bool WorkspaceFolder::isDefinitionFile(const Uri& path, const std::optional<ClientConfiguration>& givenConfig) const
{
    if (path == getStandardLibraryUri())
        return true;

    for (const auto* files : {&resolvedDefinitionsFiles, &resolvedContentDefinitionsFiles, &resolvedTerrainDefinitionsFiles})
    {
        for (const auto& [_, file] : *files)
        {
            if (resolveFileUri(rootUri, file) == path)
                return true;
        }
    }

    auto config = givenConfig ? *givenConfig : client->getConfiguration(rootUri);
    for (const auto* files : {&config.types.definitionFiles, &config.types.contentDefinitionFiles, &config.types.terrainDefinitionFiles})
    {
        for (const auto& [_, file] : *files)
        {
            if (rootUri.resolvePath(resolvePath(file)) == path)
                return true;
        }
    }

    return false;
}

bool WorkspaceFolder::isDocumentationFile(const Uri& path) const
{
    for (const auto& file : resolvedDocumentationFiles)
    {
        if (resolveFileUri(rootUri, file) == path)
            return true;
    }
    return false;
}

bool WorkspaceFolder::hasDefinitionFileChangedOnDisk(const Uri& uri) const
{
    for (const auto& [_, state] : definitionsFileState)
    {
        if (state.textDocument.uri() == uri)
        {
            auto contents = Luau::FileUtils::readFile(uri.fsPath());
            if (!contents)
                return true;
            return *contents != state.textDocument.getText();
        }
    }
    return true;
}

void WorkspaceFolder::loadDocumentation()
{
    documentation.clear();
    if (!resolvedDocumentationFiles.empty())
        parseDocumentation(resolvedDocumentationFiles, documentation, client);
}

void WorkspaceFolder::reloadDocumentation(const ClientConfiguration& configuration)
{
    BrickadiaResolvedTypes resolvedTypes = resolveWorkspaceTypeFiles(
        rootUri,
        client ? client->definitionsFiles : std::unordered_map<std::string, std::string>{},
        client ? client->contentDefinitionsFiles : std::unordered_map<std::string, std::string>{},
        client ? client->terrainDefinitionsFiles : std::unordered_map<std::string, std::string>{},
        client ? client->documentationFiles : std::vector<std::string>{},
        configuration.types,
        !client || client->workspaceTrusted);
    resolvedDocumentationFiles = std::move(resolvedTypes.documentationFiles);
    loadDocumentation();
}

std::vector<std::pair<Uri, std::string>> WorkspaceFolder::getExternalWatchTargets() const
{
    std::vector<std::pair<Uri, std::string>> targets;
    auto addTarget = [&](const std::filesystem::path& dir, const std::string& pattern)
    {
        if (dir.empty() || pattern.empty())
            return;
        const Uri dirUri = Uri::file(dir.string());
        for (const auto& [existingDir, existingPattern] : targets)
        {
            if (existingDir == dirUri && existingPattern == pattern)
                return;
        }
        targets.emplace_back(dirUri, pattern);
    };

    auto maybeWatchFile = [&](const std::string& file, bool isDefFile)
    {
        if (Luau::FileUtils::isUncOrDevicePath(file))
            return;
        const Uri fileUri = resolveFileUri(rootUri, file);
        if (fileUri.scheme != "file" || !fileUri.authority.empty() || Luau::FileUtils::isUncOrDevicePath(fileUri.fsPath()))
            return;
        const std::filesystem::path fsPath(fileUri.fsPath());
        const std::filesystem::path parentDir = fsPath.parent_path();
        const std::string fileName = fsPath.filename().string();
        if (parentDir.empty() || fileName.empty())
            return;

        const bool insideWorkspace = !rootUri.path.empty() && rootUri.scheme == "file" && rootUri.isAncestorOf(fileUri);
        const auto ext = fileUri.extension();
        const bool coveredByBaseWatcher =
            insideWorkspace && (ext == ".luau" || ext == ".lua" || fileName == "BrickadiaDocs.json");
        if (!coveredByBaseWatcher)
            addTarget(parentDir, fileName);

        if (isDefFile && !insideWorkspace)
            addTarget(parentDir, "BrickadiaContentIndex.json");
    };

    for (const auto& [_, file] : resolvedDefinitionsFiles)
        maybeWatchFile(file, true);
    for (const auto& [_, file] : resolvedContentDefinitionsFiles)
        maybeWatchFile(file, true);
    for (const auto& [_, file] : resolvedTerrainDefinitionsFiles)
        maybeWatchFile(file, true);
    for (const auto& file : resolvedDocumentationFiles)
        maybeWatchFile(file, false);

    return targets;
}

std::optional<std::string> WorkspaceFolder::printDocumentationForSymbol(
    const Luau::DocumentationSymbol& symbol, bool includeParamsAndReturns) const
{
    if (auto doc = printDocumentation(documentation, symbol, includeParamsAndReturns))
        return doc;
    if (client)
        return printDocumentation(client->documentation, symbol, includeParamsAndReturns);
    return std::nullopt;
}

std::optional<std::string> WorkspaceFolder::printParameterDocumentationForSymbol(
    const Luau::DocumentationSymbol& symbol, size_t paramIndex, bool hasSelfArgName) const
{
    if (auto doc = printParameterDocumentation(documentation, symbol, paramIndex, hasSelfArgName))
        return doc;
    if (client)
        return printParameterDocumentation(client->documentation, symbol, paramIndex, hasSelfArgName);
    return std::nullopt;
}

bool WorkspaceFolder::isPluginFile(const Uri& uri) const
{
    return fileResolver.pluginManager && fileResolver.pluginManager->isPluginFile(uri);
}

void WorkspaceFolder::reloadPlugins()
{
    if (!fileResolver.pluginManager)
        return;

    client->sendLogMessage(lsp::MessageType::Info, "Plugin file changed, reloading plugins");

    fileResolver.pluginManager->reload();
    fileResolver.clearPluginDocuments();

    // Any source node could have plugin transformations applied (including non-managed files), so mark all dirty
    for (const auto& [name, _] : frontend.sourceNodes)
        frontend.markDirty(name);
}

// Runs `Frontend::check` on the module and DISCARDS THE TYPE GRAPH.
// Uses the diagnostic type checker, so strictness and DM awareness is not enforced
// NOTE: do NOT use this if you later retrieve a ModulePtr (via frontend.moduleResolver.getModule). Instead use `checkStrict`
// NOTE: use `frontend.parse` if you do not care about typechecking
Luau::CheckResult WorkspaceFolder::checkSimple(const Luau::ModuleName& moduleName, const LSPCancellationToken& cancellationToken)
{
    try
    {
        Luau::FrontendOptions options{/* retainFullTypeGraphs: */ false, /* forAutocomplete: */ false, /* runLintChecks: */ true};
        options.moduleTimeLimitSec = 5.0;
        options.cancellationToken = cancellationToken;
        return frontend.check(moduleName, options);
    }
    catch (Luau::InternalCompilerError& err)
    {
        // TODO: RecursionLimitException is leaking out of frontend.check
        // https://github.com/Roblox/luau/issues/975
        // Remove this try-catch block once the above issue is fixed
        client->sendLogMessage(lsp::MessageType::Warning, "Luau InternalCompilerError caught in " + moduleName + ": " + err.what());
        return Luau::CheckResult{};
    }
}

// Runs `Frontend::check` on the module whilst retaining the type graph.
// Uses the autocomplete typechecker to enforce strictness and DM awareness.
// NOTE: a disadvantage of the autocomplete typechecker is that it has a timeout restriction that
// can often be hit
Luau::CheckResult WorkspaceFolder::checkStrict(
    const Luau::ModuleName& moduleName, const LSPCancellationToken& cancellationToken, bool forAutocomplete)
{
    if (FFlag::LuauSolverV2)
        forAutocomplete = false;

    // HACK: note that a previous call to `Frontend::check(moduleName, { retainTypeGraphs: false })`
    // and then a call `Frontend::check(moduleName, { retainTypeGraphs: true })` will NOT actually
    // retain the type graph if the module is not marked dirty.
    // We do a manual check and dirty marking to fix this
    auto module = getModule(moduleName, forAutocomplete);
    if (module && module->internalTypes->types.empty()) // If we didn't retain type graphs, then the internalTypes arena is empty
        frontend.markDirty(moduleName);

    Luau::FrontendOptions options{/* retainFullTypeGraphs: */ true, forAutocomplete, /* runLintChecks: */ true};
    options.moduleTimeLimitSec = 5.0;
    options.cancellationToken = cancellationToken;
    return frontend.check(moduleName, options);
}

static const char* kIndexProgressToken = "luau/indexFiles";

void WorkspaceFolder::indexFiles(const ClientConfiguration& config)
{
    LUAU_TIMETRACE_SCOPE("WorkspaceFolder::indexFiles", "LSP");
    if (!config.index.enabled)
        return;

    if (isNullWorkspace())
        return;

    client->sendTrace("workspace: indexing all files");
    client->createWorkDoneProgress(kIndexProgressToken);
    client->sendWorkDoneProgressBegin(kIndexProgressToken, "Luau: Indexing");

    constexpr size_t kMaxIndexFilesHardCap = 100000;
    const size_t maxFiles = std::min(config.index.maxFiles, kMaxIndexFilesHardCap);

    std::vector<Luau::ModuleName> moduleNames;
    std::vector<std::string> directories{rootUri.fsPath()};

    if (client->workspaceTrusted)
    {
        auto luauConfig = fileResolver.readConfigRec(rootUri, limits);
        for (const auto& [aliasName, aliasInfo] : luauConfig.aliases)
        {
            auto uri = resolveAliasLocation(aliasInfo);
            if (!rootUri.isAncestorOf(uri))
            {
                const std::string aliasPath = uri.fsPath();
                if (Luau::FileUtils::isUncOrDevicePath(aliasPath))
                    continue;
                if (uri.isDirectory())
                    directories.emplace_back(aliasPath);
                else
                    moduleNames.emplace_back(fileResolver.getModuleName(uri));
            }
        }
    }

    bool sentMessage = false;
    for (const auto& directory : directories)
    {
        if (moduleNames.size() >= maxFiles)
            break;

        client->sendTrace("workspace: indexing files from '" + directory + "'");
        Luau::FileUtils::traverseDirectoryRecursiveWhile(directory,
            [&](auto& path) -> bool
            {
                if (moduleNames.size() >= maxFiles)
                {
                    if (!sentMessage)
                    {
                        client->sendWindowMessage(
                            lsp::MessageType::Warning, "The maximum workspace index limit (" + std::to_string(maxFiles) +
                                                           ") has been hit. This may cause some language features to only work partially "
                                                           "(Find All References, Rename). If necessary, consider increasing the limit");
                        sentMessage = true;
                    }
                    return false;
                }

                auto uri = Uri::file(path);
                auto ext = uri.extension();
                if ((ext == ".lua" || ext == ".luau") && !isDefinitionFile(uri, config) && !isIgnoredFile(uri, config))
                {
                    auto moduleName = fileResolver.getModuleName(uri);
                    moduleNames.emplace_back(moduleName);
                }
                return true;
            });
    }

    client->sendWorkDoneProgressReport(kIndexProgressToken, std::to_string(moduleNames.size()) + " files");

    frontend.clearStats();
    frontend.parseModules(moduleNames);

    client->sendLogMessage(lsp::MessageType::Info,
        "Indexed " + std::to_string(frontend.stats.files) + " files (" + std::to_string(frontend.stats.lines) +
            " lines)\n Time read: " + std::to_string(frontend.stats.timeRead) + "\n Time parse: " + std::to_string(frontend.stats.timeParse));

    client->sendWorkDoneProgressEnd(kIndexProgressToken, "Indexed " + std::to_string(moduleNames.size()) + " files");
    client->sendTrace("workspace: indexing all files COMPLETED");
}

static void clearDisabledGlobals(const Client* client, const Luau::GlobalTypes& globalTypes, const std::vector<std::string>& disabledGlobals)
{
    const auto targetScope = globalTypes.globalScope;
    for (const auto& disabledGlobal : disabledGlobals)
    {
        std::string library = disabledGlobal;
        std::optional<std::string> method = std::nullopt;

        if (const auto separator = disabledGlobal.find('.'); separator != std::string::npos)
        {
            library = disabledGlobal.substr(0, separator);
            method = disabledGlobal.substr(separator + 1);
        }

        const auto globalName = globalTypes.globalNames.names->get(library.c_str());
        if (globalName.value == nullptr)
        {
            client->sendLogMessage(lsp::MessageType::Warning, "disabling globals: skipping unknown global - " + disabledGlobal);
            continue;
        }

        if (auto binding = targetScope->bindings.find(globalName); binding != targetScope->bindings.end())
        {
            if (method)
            {
                const auto typeId = Luau::follow(binding->second.typeId);
                if (const auto ttv = Luau::getMutable<Luau::TableType>(typeId))
                {
                    if (contains(ttv->props, *method))
                    {
                        client->sendLogMessage(lsp::MessageType::Info, "disabling globals: erasing global - " + disabledGlobal);
                        ttv->props.erase(*method);
                    }
                    else
                        client->sendLogMessage(lsp::MessageType::Warning, "disabling globals: could not find method - " + disabledGlobal);
                }
                else if (const auto ctv = Luau::getMutable<Luau::ExternType>(typeId))
                {
                    if (contains(ctv->props, *method))
                    {
                        client->sendLogMessage(lsp::MessageType::Info, "disabling globals: erasing global - " + disabledGlobal);
                        ctv->props.erase(*method);
                    }
                    else
                        client->sendLogMessage(lsp::MessageType::Warning, "disabling globals: could not find method - " + disabledGlobal);
                }
                else
                {
                    client->sendLogMessage(lsp::MessageType::Warning,
                        "disabling globals: cannot clear method from global, only tables or classes are supported - " + disabledGlobal);
                }
            }
            else
            {
                client->sendLogMessage(lsp::MessageType::Info, "disabling globals: erasing global - " + disabledGlobal);
                targetScope->bindings.erase(globalName);
            }
        }
        else
        {
            client->sendLogMessage(lsp::MessageType::Warning, "disabling globals: skipping unknown global - " + disabledGlobal);
        }
    }
}

Luau::LoadDefinitionFileResult WorkspaceFolder::loadDefinitionFile(
    const std::string& packageName, const std::string& source, std::optional<nlohmann::json> metadata)
{
    auto result = types::registerDefinitions(frontend, frontend.globals, packageName, source);
    if (!FFlag::LuauSolverV2)
        types::registerDefinitions(frontend, frontend.globalsForAutocomplete, packageName, source);

    platform->mutateRegisteredDefinitions(frontend.globals, metadata);
    platform->mutateRegisteredDefinitions(frontend.globalsForAutocomplete, metadata);

    if (result.success)
    {
        TextDocument textDocument(Uri(), "luau", 0, source);
        auto [it, _] = definitionsFileState.insert_or_assign(
            packageName, DefinitionsFileState{std::move(textDocument), result.sourceModule, std::move(result.module)});
        brickadiaContent.indexDefinitionsFile(packageName, it->second.sourceModule, source);
    }

    return result;
}

void WorkspaceFolder::registerTypes(const std::vector<std::string>& disabledGlobals)
{
    LUAU_TIMETRACE_SCOPE("WorkspaceFolder::initialize", "LSP");
    client->sendTrace("workspace initialization: registering Luau globals");
    Luau::registerBuiltinGlobals(frontend, frontend.globals);
    if (!FFlag::LuauSolverV2)
        Luau::registerBuiltinGlobals(frontend, frontend.globalsForAutocomplete);

    Luau::attachTag(Luau::getGlobalBinding(frontend.globals, "require"), "Require");
    if (!FFlag::LuauSolverV2)
        Luau::attachTag(Luau::getGlobalBinding(frontend.globalsForAutocomplete, "require"), "Require");

    // Register LSPPlugin environment for plugin type checking
    client->sendTrace("workspace initialization: registering LSPPlugin environment");
    frontend.registerBuiltinDefinition(
        "LSPPlugin",
        [this](Luau::Frontend& frontend, Luau::GlobalTypes& globals, Luau::ScopePtr scope)
        {
            auto result = frontend.loadDefinitionFile(
                globals, scope, Luau::LanguageServer::Plugin::LSPPLUGIN_DEFINITIONS, "@LSPPlugin", /* captureComments */ true);
            if (result.success)
            {
                TextDocument textDocument(Uri::parse("internal://environments/LSPPlugin"), "luau", 0, Luau::LanguageServer::Plugin::LSPPLUGIN_DEFINITIONS);
                definitionsFileState.emplace(
                    "@LSPPlugin", DefinitionsFileState{std::move(textDocument), std::move(result.sourceModule), std::move(result.module)});
            }
            else
            {
                client->sendLogMessage(lsp::MessageType::Warning, "Failed to register plugin type definitions");
            }
        });
    frontend.addEnvironment("LSPPlugin");
    frontend.applyBuiltinDefinitionToEnvironment("LSPPlugin", "LSPPlugin");
    client->sendTrace("workspace initialization: registering LSPPlugin environment COMPLETED");

    if (resolvedDefinitionsFiles.empty())
        client->sendLogMessage(lsp::MessageType::Info, "No definitions file configured or discovered for workspace " + name);

    // Process definitions files in a stable order, by package name
    std::vector<std::pair<std::string, std::string>> definitionsFilesToProcess{
        resolvedDefinitionsFiles.begin(), resolvedDefinitionsFiles.end()};
    std::sort(definitionsFilesToProcess.begin(), definitionsFilesToProcess.end());

    // Split runtime, define-stage, and terrain globals into separate environments.
    const bool useSplitEnvironments = !resolvedContentDefinitionsFiles.empty() || !resolvedTerrainDefinitionsFiles.empty();
    if (useSplitEnvironments)
    {
        registerEnvironment(RuntimeEnvironment, resolvedDefinitionsFiles, {});
        if (!resolvedContentDefinitionsFiles.empty())
        {
            registerEnvironment(ContentEnvironment, resolvedContentDefinitionsFiles,
                {"buffer", "collectgarbage", "coroutine", "debug", "gcinfo", "getfenv", "loadstring", "os", "setfenv", "vector"});
        }
        if (!resolvedTerrainDefinitionsFiles.empty())
        {
            registerEnvironment(TerrainEnvironment, resolvedTerrainDefinitionsFiles,
                {"collectgarbage", "coroutine", "debug", "gcinfo", "getfenv", "loadstring", "newproxy", "os", "setfenv", "utf8", "vector"});
        }
        definitionsFilesToProcess.clear();
    }

    for (const auto& [packageName, definitionsFile] : definitionsFilesToProcess)
    {
        auto resolvedFilePath = resolvePath(definitionsFile);
        if (Luau::FileUtils::isUncOrDevicePath(resolvedFilePath))
            continue;
        client->sendLogMessage(lsp::MessageType::Info, "Loading definitions file: " + packageName + " - " + resolvedFilePath);

        auto definitionsContents = Luau::FileUtils::readFile(resolvedFilePath);
        if (!definitionsContents)
        {
            client->sendWindowMessage(
                lsp::MessageType::Error, "Failed to read definitions file " + resolvedFilePath + ". Extended types will not be provided");
            continue;
        }

        // Parse definitions file metadata
        client->sendTrace("workspace initialization: parsing definitions file metadata");
        auto metadata = types::parseDefinitionsFileMetadata(*definitionsContents);
        if (!definitionsFileMetadata)
            definitionsFileMetadata = metadata;
        client->sendTrace("workspace initialization: parsing definitions file metadata COMPLETED", json(definitionsFileMetadata).dump());

        client->sendTrace("workspace initialization: registering types definition");
        auto result = loadDefinitionFile(packageName, *definitionsContents, metadata);
        client->sendTrace("workspace initialization: registering types definition COMPLETED");

        auto uri = Uri::file(resolvedFilePath);

        // Update the text document URI to point to the actual file on disk
        if (auto it = definitionsFileState.find(packageName); result.success && it != definitionsFileState.end())
            it->second.textDocument = TextDocument(uri, "luau", 0, *definitionsContents);

        reportDefinitionsFile(uri, resolvedFilePath, result);
    }

    if (!disabledGlobals.empty())
    {
        client->sendTrace("workspace initialization: removing disabled globals");
        clearDisabledGlobals(client, frontend.globals, disabledGlobals);
        if (!FFlag::LuauSolverV2)
            clearDisabledGlobals(client, frontend.globalsForAutocomplete, disabledGlobals);
        client->sendTrace("workspace initialization: removing disabled globals COMPLETED");
    }

    Luau::freeze(frontend.globals.globalTypes);
    if (!FFlag::LuauSolverV2)
        Luau::freeze(frontend.globalsForAutocomplete.globalTypes);

    Luau::ScopePtr runtimeBaseScope =
        useSplitEnvironments ? frontend.getEnvironmentScope(RuntimeEnvironment) : frontend.globals.globalScope;
    const auto contentName = frontend.globals.globalNames.names->get("Content");
    hasBrickadiaRuntimeDefs =
        runtimeBaseScope && runtimeBaseScope->lookupType("ScriptComponent").has_value() && contentName.value && runtimeBaseScope->lookup(contentName).has_value();

    runtimeReservedTypeNames.clear();
    if (hasBrickadiaRuntimeDefs)
    {
        for (Luau::ScopePtr scope = runtimeBaseScope; scope; scope = scope->parent)
        {
            for (const auto& [name, _] : scope->exportedTypeBindings)
                runtimeReservedTypeNames.insert(name);
            for (const auto& [name, _] : scope->privateTypeBindings)
                runtimeReservedTypeNames.insert(name);
        }
    }
}

void WorkspaceFolder::reportDefinitionsFile(const Uri& uri, const std::string& resolvedFilePath, const Luau::LoadDefinitionFileResult& result)
{
    if (result.success)
    {
        // Clear any set diagnostics
        client->publishDiagnostics({uri, std::nullopt, {}});
        return;
    }

    client->sendWindowMessage(lsp::MessageType::Error, "Failed to read definitions file " + resolvedFilePath + ". Extended types will not be provided");

    // Display relevant diagnostics
    std::vector<lsp::Diagnostic> diagnostics;
    for (auto& error : result.parseResult.errors)
        diagnostics.emplace_back(createParseErrorDiagnostic(error));

    if (result.module)
        for (auto& error : result.module->errors)
            diagnostics.emplace_back(createTypeErrorDiagnostic(error, &fileResolver));

    client->publishDiagnostics({uri, std::nullopt, diagnostics});
}

void WorkspaceFolder::registerEnvironment(
    const char* name, const std::unordered_map<std::string, std::string>& files, const std::vector<std::string>& hiddenGlobals)
{
    client->sendTrace(std::string("workspace initialization: registering ") + name + " environment");

    std::vector<std::pair<std::string, std::string>> sortedFiles{files.begin(), files.end()};
    std::sort(sortedFiles.begin(), sortedFiles.end());

    frontend.registerBuiltinDefinition(name,
        [this, sortedFiles, hiddenGlobals](Luau::Frontend& frontend, Luau::GlobalTypes& globals, Luau::ScopePtr scope)
        {
            for (const auto& [packageName, definitionsFile] : sortedFiles)
            {
                auto resolvedFilePath = resolvePath(definitionsFile);
                if (Luau::FileUtils::isUncOrDevicePath(resolvedFilePath))
                    continue;
                brickadiaContent.addDefinitionsFilePath(resolvedFilePath);
                client->sendLogMessage(lsp::MessageType::Info, "Loading definitions file: " + packageName + " - " + resolvedFilePath);

                auto definitionsContents = Luau::FileUtils::readFile(resolvedFilePath);
                if (!definitionsContents)
                {
                    client->sendWindowMessage(
                        lsp::MessageType::Error, "Failed to read definitions file " + resolvedFilePath + ". Extended types will not be provided");
                    continue;
                }

                auto uri = Uri::file(resolvedFilePath);
                auto result = frontend.loadDefinitionFile(globals, scope, *definitionsContents, packageName, /* captureComments */ true);

                if (result.success)
                {
                    auto [it, _] = definitionsFileState.insert_or_assign(packageName,
                        DefinitionsFileState{TextDocument(uri, "luau", 0, *definitionsContents), std::move(result.sourceModule), std::move(result.module)});
                    brickadiaContent.indexDefinitionsFile(packageName, it->second.sourceModule, *definitionsContents);
                }

                reportDefinitionsFile(uri, resolvedFilePath, result);
            }

            // Shadow the builtin with nil so this environment rejects it.
            for (const auto& hidden : hiddenGlobals)
                Luau::addGlobalBinding(globals, scope, hidden, Luau::Binding{frontend.builtinTypes->nilType});
        });

    frontend.addEnvironment(name);
    frontend.applyBuiltinDefinitionToEnvironment(name, name);
}

static Luau::LoadDefinitionFileResult loadOverlayDefinitionFile(Luau::Frontend& frontend, const Luau::ScopePtr& baseScope,
    const Luau::ScopePtr& targetScope, Luau::TypeArena& targetArena, std::string_view source, const std::string& packageName)
{
    Luau::SourceModule sourceModule;
    sourceModule.name = packageName;
    sourceModule.humanReadableName = packageName;

    Luau::ParseOptions parseOpts;
    parseOpts.allowDeclarationSyntax = true;
    parseOpts.captureComments = true;
    Luau::ParseResult parseResult =
        Luau::Parser::parse(source.data(), source.size(), *sourceModule.names, *sourceModule.allocator, parseOpts);
    sourceModule.root = parseResult.root;
    sourceModule.mode = Luau::Mode::Definition;
    sourceModule.hotcomments = std::move(parseResult.hotcomments);
    sourceModule.commentLocations = std::move(parseResult.commentLocations);
    if (!parseResult.errors.empty())
        return Luau::LoadDefinitionFileResult{false, std::move(parseResult), std::move(sourceModule), nullptr};

    Luau::InternalErrorReporter iceHandler{frontend.onInternalError, sourceModule.name};
    Luau::ModulePtr checkedModule;
    try
    {
        if (frontend.getLuauSolverMode() == Luau::SolverMode::New)
        {
            Luau::Frontend::Stats dummyStats;
            checkedModule = Luau::check(
                sourceModule,
                Luau::Mode::Definition,
                {},
                frontend.builtinTypes,
                Luau::NotNull{&iceHandler},
                Luau::NotNull{&frontend.moduleResolver},
                Luau::NotNull{frontend.fileResolver},
                baseScope,
                frontend.globals.globalTypeFunctionScope,
                {},
                frontend.options,
                {},
                /* recordJsonLog */ false,
                dummyStats,
                {});
        }
        else
        {
            Luau::TypeChecker typeChecker(
                frontend.globals.globalScope, &frontend.moduleResolver, frontend.builtinTypes, &iceHandler);
            checkedModule = typeChecker.check(sourceModule, Luau::Mode::Definition, baseScope);
        }

        if (!checkedModule || !checkedModule->errors.empty())
            return Luau::LoadDefinitionFileResult{false, std::move(parseResult), std::move(sourceModule), std::move(checkedModule)};

        targetScope->bindings.clear();
        targetScope->exportedTypeBindings.clear();

        Luau::CloneState cloneState{frontend.globals.builtinTypes};
        std::vector<Luau::TypeId> typesToPersist;
        typesToPersist.reserve(checkedModule->declaredGlobals.size() + checkedModule->exportedTypeBindings.size());

        for (const auto& [name, ty] : checkedModule->declaredGlobals)
        {
            Luau::TypeId globalTy = Luau::clone(ty, targetArena, cloneState);
            targetScope->bindings[frontend.globals.globalNames.names->getOrAdd(name.c_str())] = {globalTy, Luau::Location(), false, {}, {}};
            typesToPersist.push_back(globalTy);
        }

        for (const auto& [name, ty] : checkedModule->exportedTypeBindings)
        {
            Luau::TypeFun globalTy = Luau::clone(ty, targetArena, cloneState);
            targetScope->exportedTypeBindings[name] = globalTy;
            typesToPersist.push_back(globalTy.type);
        }

        for (Luau::TypeId ty : typesToPersist)
            Luau::persist(ty);
        Luau::freeze(targetArena);
    }
    catch (const std::exception&)
    {
        return Luau::LoadDefinitionFileResult{false, std::move(parseResult), std::move(sourceModule), nullptr};
    }

    return Luau::LoadDefinitionFileResult{true, std::move(parseResult), std::move(sourceModule), std::move(checkedModule)};
}

void WorkspaceFolder::refreshRuntimeContentOverlay()
{
    if (!hasBrickadiaRuntimeDefs)
        return;

    Luau::ScopePtr baseScope =
        (!resolvedContentDefinitionsFiles.empty() || !resolvedTerrainDefinitionsFiles.empty())
            ? frontend.getEnvironmentScope(RuntimeEnvironment)
            : frontend.globals.globalScope;

    std::string overlay = brickadiaContent.buildRuntimeOverlayDefinitions(runtimeReservedTypeNames);
    if (overlay == lastRuntimeOverlaySource)
        return;

    lastRuntimeOverlaySource = overlay;

    auto invalidateRuntimeModules = [this]()
    {
        for (const auto& [modName, sourceNode] : frontend.sourceNodes)
        {
            const auto env = fileResolver.getEnvironmentForModule(modName);
            if (env != ContentEnvironment && env != TerrainEnvironment && env != "LSPPlugin")
            {
                frontend.moduleResolver.eraseModule(modName);
                frontend.moduleResolverForAutocomplete.eraseModule(modName);
                sourceNode->setInvalidModuleDependency(true, false);
                sourceNode->setInvalidModuleDependency(true, true);
                frontend.markDirty(modName);
            }
        }
    };

    bool environmentChanged = false;

    if (overlay.empty())
    {
        definitionsFileState.erase("@RuntimeContent");
        if (!fileResolver.runtimeEnvironmentOverride.empty())
        {
            fileResolver.runtimeEnvironmentOverride.clear();
            environmentChanged = true;
        }
        invalidateRuntimeModules();
        if (runtimeOverlayScope)
        {
            runtimeOverlayScope->bindings.clear();
            runtimeOverlayScope->exportedTypeBindings.clear();
        }
        runtimeOverlayTypes.reset();
    }
    else
    {
        static constexpr const char* kOverlayEnvName = "Runtime_overlay";

        if (!runtimeOverlayScope)
        {
            runtimeOverlayScope = frontend.addEnvironment(kOverlayEnvName);
            runtimeOverlayScope->parent = baseScope;
        }

        auto nextArena = std::make_unique<Luau::TypeArena>();
        auto stagedScope = std::make_shared<Luau::Scope>(baseScope);
        auto result = loadOverlayDefinitionFile(frontend, baseScope, stagedScope, *nextArena, overlay, "@RuntimeContent");
        if (result.success)
        {
            // Drop cached runtime modules before replacing the previous overlay TypeArena.
            invalidateRuntimeModules();
            runtimeOverlayScope->bindings = std::move(stagedScope->bindings);
            runtimeOverlayScope->exportedTypeBindings = std::move(stagedScope->exportedTypeBindings);
            runtimeOverlayTypes = std::move(nextArena);

            TextDocument textDocument(Uri::parse("internal://environments/RuntimeContent"), "luau", 0, overlay);
            definitionsFileState.insert_or_assign("@RuntimeContent",
                DefinitionsFileState{std::move(textDocument), std::move(result.sourceModule), std::move(result.module)});
            fileResolver.runtimeEnvironmentOverride = kOverlayEnvName;
            environmentChanged = true;
        }
        else
        {
            for (const auto& err : result.parseResult.errors)
                client->sendLogMessage(lsp::MessageType::Warning, "Runtime overlay parse error: " + err.getMessage());
            if (result.module)
                for (const auto& err : result.module->errors)
                    client->sendLogMessage(lsp::MessageType::Warning, "Runtime overlay type error: " + Luau::toString(err));
        }
    }

    if (environmentChanged && isReady && client)
        recomputeDiagnostics(client->getConfiguration(rootUri));
}

void WorkspaceFolder::lazyInitialize()
{
    if (isReady)
        return;

    LUAU_TIMETRACE_SCOPE("WorkspaceFolder::lazyInitialize", "LSP");

    if (isNullWorkspace())
    {
        client->sendTrace("initializing null workspace");
        auto config = client->getConfiguration(rootUri);
        setupWithConfiguration(config);
    }
    else
    {
        client->sendTrace("initializing workspace: " + rootUri.toString());
        auto config = client->getConfiguration(rootUri);
        setupWithConfiguration(config);
    }

    isReady = true;
}

void WorkspaceFolder::setupWithConfiguration(const ClientConfiguration& configuration)
{
    LUAU_TIMETRACE_SCOPE("WorkspaceFolder::setupWithConfiguration", "LSP");
    client->sendTrace("workspace: setting up with configuration");

    // Apply first-time configuration
    if (!appliedFirstTimeConfiguration)
    {
        appliedFirstTimeConfiguration = true;

        const bool workspaceTrusted = !client || client->workspaceTrusted;
        BrickadiaResolvedTypes resolvedTypes = resolveWorkspaceTypeFiles(
            rootUri,
            client ? client->definitionsFiles : std::unordered_map<std::string, std::string>{},
            client ? client->contentDefinitionsFiles : std::unordered_map<std::string, std::string>{},
            client ? client->terrainDefinitionsFiles : std::unordered_map<std::string, std::string>{},
            client ? client->documentationFiles : std::vector<std::string>{},
            configuration.types,
            workspaceTrusted);
        resolvedDefinitionsFiles = std::move(resolvedTypes.definitionFiles);
        resolvedContentDefinitionsFiles = std::move(resolvedTypes.contentDefinitionFiles);
        resolvedTerrainDefinitionsFiles = std::move(resolvedTypes.terrainDefinitionFiles);
        resolvedDocumentationFiles = std::move(resolvedTypes.documentationFiles);
        fileResolver.hasContentDefinitions = !resolvedContentDefinitionsFiles.empty();
        fileResolver.hasTerrainDefinitions = !resolvedTerrainDefinitionsFiles.empty();

        brickadiaContent.setWorkspaceRoot(rootUri);
        brickadiaContent.setWorkspaceTrusted(workspaceTrusted);
        for (const auto& [_, file] : resolvedContentDefinitionsFiles)
            brickadiaContent.addDefinitionsFilePath(resolvePath(file));
        for (const auto& [_, file] : resolvedTerrainDefinitionsFiles)
            brickadiaContent.addDefinitionsFilePath(resolvePath(file));
        for (const auto& [_, file] : resolvedDefinitionsFiles)
            brickadiaContent.addDefinitionsFilePath(resolvePath(file));

        client->sendTrace("workspace: first time configuration, setting appropriate platform");
        platform = LSPPlatform::getPlatform(configuration, &fileResolver, this);
        fileResolver.platform = platform.get();
        fileResolver.requireSuggester = fileResolver.platform->getRequireSuggester();

        registerTypes(configuration.types.disabledGlobals);
        loadDocumentation();
    }

    client->sendTrace("workspace: apply platform-specific configuration");

    platform->setupWithConfiguration(configuration);

    // Configure plugins (disabled in untrusted workspaces)
    if ((!client || client->workspaceTrusted) && configuration.plugins.enabled && !configuration.plugins.paths.empty())
    {
        client->sendTrace("workspace: configuring plugins");

        // Always recreate the plugin manager to ensure clean state
        fileResolver.pluginManager = std::make_unique<Luau::LanguageServer::Plugin::PluginManager>(client, Luau::NotNull<WorkspaceFolder>{this});

        size_t loadedCount = fileResolver.pluginManager->configure(configuration.plugins.paths, configuration.plugins.timeoutMs);
        client->sendLogMessage(lsp::MessageType::Info, "Loaded " + std::to_string(loadedCount) + " of " +
            std::to_string(configuration.plugins.paths.size()) + " plugins");

        // Clear plugin document cache when plugins change
        fileResolver.clearPluginDocuments();
    }
    else if (fileResolver.pluginManager)
    {
        // Plugins disabled - clear plugin manager and caches
        fileResolver.pluginManager.reset();
        fileResolver.clearPluginDocuments();
    }

    refreshRuntimeContentOverlay();

    if (configuration.index.enabled)
        indexFiles(configuration);

    client->sendTrace("workspace: setting up with configuration COMPLETED");
}

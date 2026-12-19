// Source: https://github.com/Roblox/luau/blob/master/CLI/Analyze.cpp; licensed under MIT License
#include "Analyze/AnalyzeCli.hpp"
#include "Analyze/CliConfigurationParser.hpp"
#include "Analyze/CliClient.hpp"
#include "Flags.hpp"

#include "LSP/Workspace.hpp"
#include "LSP/ClientConfiguration.hpp"
#include "Luau/TypeAttach.h"
#include "Luau/PrettyPrinter.h"
#include "LuauFileUtils.hpp"
#include "LSP/LuauExt.hpp"
#include <iostream>
#include <memory>
#include <unordered_set>
#include <vector>

LUAU_FASTFLAG(DebugLuauTimeTracing)
LUAU_FASTFLAG(LuauSolverV2)


static void report(ReportFormat format, const char* name, const Luau::Location& loc, const char* type, const char* message)
{
    switch (format)
    {
    case ReportFormat::Default:
        fprintf(stderr, "%s(%d,%d): %s: %s\n", name, loc.begin.line + 1, loc.begin.column + 1, type, message);
        break;

    case ReportFormat::Luacheck:
    {
        // Note: luacheck's end column is inclusive but our end column is exclusive
        // In addition, luacheck doesn't support multi-line messages, so if the error is multiline we'll fake end column as 100 and hope for the best
        unsigned int columnEnd = (loc.begin.line == loc.end.line) ? loc.end.column : 100;

        // Use stdout to match luacheck behavior
        fprintf(stdout, "%s:%d:%d-%d: (W0) %s: %s\n", name, loc.begin.line + 1, loc.begin.column + 1, columnEnd, type, message);
        break;
    }

    case ReportFormat::Gnu:
        // Note: GNU end column is inclusive but our end column is exclusive
        fprintf(stderr, "%s:%d.%d-%d.%d: %s: %s\n", name, loc.begin.line + 1, loc.begin.column + 1, loc.end.line + 1, loc.end.column, type, message);
        break;
    }
}

FilePathInformation getFilePath(const WorkspaceFileResolver* fileResolver, const Luau::ModuleName& moduleName)
{
    auto path = fileResolver->platform->resolveToRealPath(moduleName);
    LUAU_ASSERT(path);

    // For consistency, we want to map the error.moduleName to a relative path (if it is a real path)
    Luau::ModuleName errorFriendlyName = moduleName;
    if (!fileResolver->platform->isVirtualPath(moduleName))
        errorFriendlyName = path->lexicallyRelative(fileResolver->rootUri);

    return {*path, fileResolver->getHumanReadableModuleName(errorFriendlyName)};
}

static bool reportError(WorkspaceFolder& workspace, ReportFormat format, const Luau::TypeError& error)
{
    auto [uri, relativePath] = getFilePath(&workspace.fileResolver, error.moduleName);

    if (workspace.isIgnoredFile(uri))
        return false;

    if (const auto* syntaxError = Luau::get_if<Luau::SyntaxError>(&error.data))
        report(format, relativePath.c_str(), error.location, "SyntaxError", syntaxError->message.c_str());
    else
        report(format, relativePath.c_str(), error.location, "TypeError",
            Luau::toString(error, Luau::TypeErrorToStringOptions{workspace.frontend.fileResolver}).c_str());

    return true;
}

static void reportWarning(ReportFormat format, const char* name, const Luau::LintWarning& warning)
{
    report(format, name, warning.location, Luau::LintWarning::getName(warning.code), warning.text.c_str());
}

bool analyzeFile(
    WorkspaceFolder& workspace, const std::string& path, ReportFormat format, bool annotate, std::unordered_set<std::string>& reportedModules)
{
    Luau::ModuleName name = workspace.fileResolver.getModuleName(Uri::file(path));

    // Use checkStrict when annotating or checking Brickadia AssetId references to retain expected type maps
    const bool checkAssetIds = workspace.brickadiaContent.hasDefinitions();
    Luau::CheckResult cr = (annotate || checkAssetIds)
                               ? workspace.checkStrict(name, /* cancellationToken= */ nullptr, /* forAutocomplete= */ false)
                               : workspace.checkSimple(name, /* cancellationToken= */ nullptr);

    auto sourceModule = workspace.frontend.getSourceModule(name);
    if (!sourceModule)
    {
        std::cerr << "Error opening " << name << "\n";
        return false;
    }

    // The check result holds the errors of every module checked for this file. For a module that was already checked, it holds
    // the module's errors again, along with those of every module it requires. Only report the errors of modules no previous file reported.
    std::unordered_set<std::string> modulesInResult;
    unsigned int reportedErrors = 0;
    for (auto& error : cr.errors)
    {
        if (reportedModules.find(error.moduleName) != reportedModules.end())
            continue;

        modulesInResult.insert(error.moduleName);
        reportedErrors += reportError(workspace, format, error);
    }
    reportedModules.insert(modulesInResult.begin(), modulesInResult.end());

    // For the human readable module name, we use a relative version
    auto [fileUri, relativePath] = getFilePath(&workspace.fileResolver, path);
    for (auto& error : cr.lintResult.errors)
        reportWarning(format, relativePath.c_str(), error);
    for (auto& warning : cr.lintResult.warnings)
        reportWarning(format, relativePath.c_str(), warning);

    if (checkAssetIds)
    {
        TextDocumentPtr docPtr = workspace.fileResolver.getOrCreateTextDocumentFromModuleName(name);
        if (docPtr)
        {
            std::vector<lsp::Diagnostic> assetDiags;
            workspace.brickadiaContent.collectDiagnostics(
                workspace, **docPtr, *sourceModule, workspace.getModule(name, false), fileUri, assetDiags);
            for (const auto& diag : assetDiags)
            {
                const Luau::Location loc{(*docPtr)->convertPosition(diag.range.start), (*docPtr)->convertPosition(diag.range.end)};
                const bool isError = diag.severity == lsp::DiagnosticSeverity::Error;
                report(format, relativePath.c_str(), loc, isError ? "TypeError" : "UnknownAssetId", diag.message.c_str());
                if (isError)
                    ++reportedErrors;
            }
        }
    }

    if (annotate)
    {
        Luau::SourceModule* sm = workspace.frontend.getSourceModule(name);
        Luau::ModulePtr m = workspace.getModule(name);

        Luau::attachTypeData(*sm, *m);

        std::string annotated = Luau::prettyPrintWithTypes(*sm->root);

        printf("%s", annotated.c_str());
    }

    return reportedErrors == 0 && cr.lintResult.errors.empty();
}

std::vector<std::string> getFilesToAnalyze(const std::vector<std::string>& paths, WorkspaceFolder* workspace)
{
    auto cwd = Luau::FileUtils::getCurrentWorkingDirectory();
    LUAU_ASSERT(cwd);
    auto cwdUri = Uri::file(*cwd);

    std::vector<std::string> files;
    for (const auto& pathString : paths)
    {
        Uri uri = cwdUri.resolvePath(pathString);
        if (!uri.exists())
        {
            std::cerr << "Cannot get " << uri.fsPath() << ": path does not exist\n";
            exit(1);
        }

        if (uri.isDirectory())
        {
            Luau::FileUtils::traverseDirectoryRecursive(uri.fsPath(),
                [&](const auto& path)
                {
                    auto uri = Uri::file(path);
                    auto ext = uri.extension();
                    if (ext == ".lua" || ext == ".luau")
                    {
                        if (!workspace || !workspace->isIgnoredFile(uri))
                            files.push_back(uri.fsPath());
                    }
                });
        }
        else
        {
            files.push_back(uri.fsPath());
        }
    }
    return files;
}

void applySettings(const std::string& settingsContents, CliClient& client)
{
    client.globalConfig = dottedToClientConfiguration(settingsContents);

    // Merge definitions from settings into client.definitionsFiles
    for (const auto& pair : client.globalConfig.types.definitionFiles)
        client.definitionsFiles.insert(pair);
    for (const auto& pair : client.globalConfig.types.contentDefinitionFiles)
        client.contentDefinitionsFiles.insert(pair);
    for (const auto& pair : client.globalConfig.types.terrainDefinitionFiles)
        client.terrainDefinitionsFiles.insert(pair);
    for (const auto& doc : client.globalConfig.types.documentationFiles)
        client.documentationFiles.push_back(doc);

    // Process any fflags
    registerFastFlagsCLI(client.globalConfig.fflags.override);
    applyRequiredFlags();
    if (!client.globalConfig.fflags.enableByDefault)
        std::cerr << "warning: `luau-lsp.fflags.enableByDefault` is not respected in CLI Analyze mode. Please instead use the CLI option "
                     "`--no-flags-enabled` to configure this.\n";
}

std::unordered_map<std::string, std::string> processDefinitionsFilePaths(const argparse::ArgumentParser& program, const std::string& argument)
{
    std::unordered_map<std::string, std::string> definitionsFiles{};
    size_t backwardsCompatibilityNameSuffix = 0;
    for (const auto& definition : program.get<std::vector<std::string>>(argument))
    {
        std::string packageName = definition;
        std::string filePath = definition;

        size_t eqIndex = definition.find('=');
        if (eqIndex == std::string::npos)
        {
            // TODO: Remove Me - backwards compatibility
            packageName = "@definitions";
            if (backwardsCompatibilityNameSuffix > 0)
                packageName += std::to_string(backwardsCompatibilityNameSuffix);
            backwardsCompatibilityNameSuffix += 1;
        }
        else
        {
            packageName = definition.substr(0, eqIndex);
            filePath = definition.substr(eqIndex + 1, definition.length());
        }

        if (!Luau::startsWith(packageName, "@"))
            packageName = "@" + packageName;

        definitionsFiles.emplace(packageName, filePath);
    }

    return definitionsFiles;
}

int startAnalyze(const argparse::ArgumentParser& program)
{
    ReportFormat format = ReportFormat::Default;
    bool annotate = program.is_used("--annotate");
    auto baseLuaurc = program.present<std::string>("--base-luaurc");
    auto settingsPath = program.present<std::string>("--settings");
    FFlag::DebugLuauTimeTracing.value = program.is_used("--timetrace");

    CliClient client;

    auto currentWorkingDirectory = Luau::FileUtils::getCurrentWorkingDirectory();
    if (!currentWorkingDirectory)
    {
        fprintf(stderr, "Failed to determine current working directory\n");
        return 1;
    }

    if (settingsPath)
    {
        if (std::optional<std::string> contents = Luau::FileUtils::readFile(*settingsPath))
        {
            applySettings(contents.value(), client);
        }
        else
        {
            fprintf(stderr, "Failed to read settings at '%s'\n", settingsPath->c_str());
            return 1;
        }
    }

    // Apply CLI args after settings so they take precedence
    auto cliIgnoreGlobs = program.get<std::vector<std::string>>("--ignore");
    client.globalConfig.ignoreGlobs.insert(client.globalConfig.ignoreGlobs.end(), cliIgnoreGlobs.begin(), cliIgnoreGlobs.end());
    for (const auto& [key, value] : processDefinitionsFilePaths(program))
        client.definitionsFiles.insert_or_assign(key, value);
    for (const auto& [key, value] : processDefinitionsFilePaths(program, "--content-definitions"))
        client.contentDefinitionsFiles.insert_or_assign(key, value);
    for (const auto& [key, value] : processDefinitionsFilePaths(program, "--terrain-definitions"))
        client.terrainDefinitionsFiles.insert_or_assign(key, value);

    auto filesArg = program.present<std::vector<std::string>>("files");
    if (!filesArg || filesArg->empty())
    {
        fprintf(stderr, "error: no files provided\n");
        return 1;
    }

    auto reportFormatter = program.get<std::string>("--formatter");
    if (reportFormatter == "default")
        format = ReportFormat::Default;
    else if (reportFormatter == "plain")
        format = ReportFormat::Luacheck;
    else if (reportFormatter == "gnu")
        format = ReportFormat::Gnu;

#if !defined(LUAU_ENABLE_TIME_TRACE)
    if (FFlag::DebugLuauTimeTracing)
    {
        printf("To run with --timetrace, Luau has to be built with LUAU_ENABLE_TIME_TRACE enabled\n");
        return 1;
    }
#endif

    if (auto platformArg = program.present("--platform"))
    {
        if (platformArg == "standard")
            client.globalConfig.platform.type = LSPPlatformConfig::Standard;
    }

    client.globalConfig.index.enabled = false;

    // Workspace diagnostics are an editor feature. CLI only reports given files
    client.globalConfig.diagnostics.workspace = false;

    std::optional<Luau::Config> defaultConfig;
    if (baseLuaurc)
    {
        Luau::Config result;
        if (std::optional<std::string> contents = Luau::FileUtils::readFile(*baseLuaurc))
        {
            std::optional<std::string> error = WorkspaceFileResolver::parseConfig(Uri::file(*baseLuaurc), *contents, result);
            if (error)
            {
                fprintf(stderr, "%s: %s\n", baseLuaurc->c_str(), error->c_str());
                return 1;
            }
            defaultConfig = std::move(result);
        }
        else
        {
            fprintf(stderr, "Failed to read base .luaurc configuration at '%s'\n", baseLuaurc->c_str());
            return 1;
        }
    }

    auto rootUri = Uri::file(*currentWorkingDirectory);
    WorkspaceFolder workspace(&client, "CLI", rootUri, defaultConfig);
    workspace.setupWithConfiguration(client.globalConfig);
    workspace.isReady = true;

    auto files = getFilesToAnalyze(*filesArg, &workspace);

    if (files.empty())
    {
        fprintf(stderr, "error: no files provided\n");
        return 1;
    }

    int failed = 0;
    std::unordered_set<std::string> reportedModules;

    for (const auto& path : files)
        failed += !analyzeFile(workspace, path, format, annotate, reportedModules);

    if (!client.diagnostics.empty())
    {
        failed += int(client.diagnostics.size());

        for (const auto& [path, err] : client.diagnostics)
            fprintf(stderr, "%s: %s\n", path.fsPath().c_str(), err.c_str());
    }

    if (format == ReportFormat::Luacheck)
        return 0;
    else
        return failed ? 1 : 0;
}

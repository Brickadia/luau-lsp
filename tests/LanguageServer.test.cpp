#include "doctest.h"
#include "LSP/LanguageServer.hpp"
#include "Protocol/Lifecycle.hpp"
#include "TempDir.h"
#include "TestClient.h"

#include <atomic>

static std::atomic<int> lsTestCounter{0};

TEST_SUITE_BEGIN("LanguageServer");

LUAU_FASTFLAG(DebugLuauTimeTracing)

TEST_CASE("language_server_handles_fflags_in_initialization_options")
{
    TestClient client;
    LanguageServer server(&client, std::nullopt);

    InitializationOptions initializationOptions{};
    initializationOptions.fflags.insert_or_assign("DebugLuauTimeTracing", "True");

    lsp::InitializeParams params;
    params.initializationOptions = initializationOptions;
    server.onRequest(0, "initialize", params);

    CHECK_EQ(FFlag::DebugLuauTimeTracing.value, true);

    server.shutdown();

    // NOTE: Setting FFlags can virally affect other tests! We must reset here
    FFlag::DebugLuauTimeTracing.value = false;
}

TEST_CASE("language_server_lazily_initializes_workspace_folders")
{
    TestClient client;
    LanguageServer server(&client, std::nullopt);

    // Indexing throws errors as the workspace doesn't exist
    client.globalConfig.index.enabled = false;

    auto workspaceUri = Uri::file("project");

    lsp::InitializeParams initializeParams;
    std::vector<lsp::WorkspaceFolder> workspaceFolders;
    workspaceFolders.emplace_back(lsp::WorkspaceFolder{workspaceUri, "project"});
    initializeParams.workspaceFolders = workspaceFolders;

    server.onRequest(0, "initialize", initializeParams);
    server.onNotification("initialized", std::make_optional(lsp::InitializedParams{}));

    auto uri = workspaceUri.resolvePath("example.luau");
    auto workspaceFolder = server.findWorkspace(uri, /* shouldInitialize= */ false);

    REQUIRE(workspaceFolder);
    CHECK_FALSE(workspaceFolder->isNullWorkspace());
    CHECK_FALSE(workspaceFolder->isReady);

    lsp::DidOpenTextDocumentParams openParams;
    openParams.textDocument = {uri, "luau", 0, "print()"};
    server.onNotification("textDocument/didOpen", std::make_optional(openParams));

    CHECK(workspaceFolder->isReady);

    server.shutdown();
}

TEST_CASE("language_server_can_process_string_ids")
{
    TestClient client;
    LanguageServer server(&client, std::nullopt);

    auto workspaceUri = Uri::file("project");
    lsp::InitializeParams initializeParams;
    std::vector<lsp::WorkspaceFolder> workspaceFolders;
    workspaceFolders.emplace_back(lsp::WorkspaceFolder{workspaceUri, "project"});
    initializeParams.workspaceFolders = workspaceFolders;

    server.handleMessage(json_rpc::JsonRpcMessage{"0", "initialize", initializeParams});
    server.shutdown();

    REQUIRE(client.errorQueue.empty());
}

TEST_CASE("language_server_isolates_multi_root_mod_and_terrain_workspaces")
{
    TempDir root("luau_lsp_multiroot_" + std::to_string(lsTestCounter.fetch_add(1)));
    root.write_child("mods/.types/Brickadia.d.luau", "declare ModGlobal: number\n");
    root.write_child("mods/.types/BrickadiaContent.d.luau", "declare ModDefineGlobal: number\n");
    root.write_child("mods/.types/BrickadiaDocs.json",
        R"({ "@brickadia/global/ModGlobal": { "documentation": "Mod doc." } })");
    const std::string modFile = root.write_child("mods/my_mod/main.luau", "--!strict\nlocal x: number = ModGlobal\n");
    const std::filesystem::path modDir = std::filesystem::path(modFile).parent_path();

    const std::string terrainDefs = root.write_child("terrain/Terrain.d.luau", "declare TerrainGlobal: string\n");
    root.write_child("terrain/BrickadiaDocs.json",
        R"({ "@terrain/global/TerrainGlobal": { "documentation": "Terrain doc." } })");
    const std::string terrainFile = root.write_child("terrain/gen.luau", "--!strict\nlocal s: string = TerrainGlobal\n");
    const std::filesystem::path terrainDir = std::filesystem::path(terrainDefs).parent_path();

    TestClient client;
    client.globalConfig.index.enabled = false;
    LanguageServer server(&client, std::nullopt);

    lsp::InitializeParams initializeParams;
    initializeParams.workspaceFolders = {
        lsp::WorkspaceFolder{Uri::file(modDir.string()), "my_mod"},
        lsp::WorkspaceFolder{Uri::file(terrainDir.string()), "terrain"},
    };
    server.onRequest(0, "initialize", initializeParams);
    server.onNotification("initialized", std::make_optional(lsp::InitializedParams{}));

    const Uri modUri = Uri::file(modFile);
    const Uri terrainUri = Uri::file(terrainFile);

    server.onNotification("textDocument/didOpen",
        std::make_optional(lsp::DidOpenTextDocumentParams{{modUri, "luau", 0, "--!strict\nlocal x: number = ModGlobal\n"}}));
    server.onNotification("textDocument/didOpen",
        std::make_optional(lsp::DidOpenTextDocumentParams{{terrainUri, "luau", 0, "--!strict\nlocal s: string = TerrainGlobal\n"}}));

    auto modWs = server.findWorkspace(modUri, false);
    auto terrainWs = server.findWorkspace(terrainUri, false);
    REQUIRE(modWs != terrainWs);
    CHECK(modWs->fileResolver.hasContentDefinitions);
    CHECK_FALSE(terrainWs->fileResolver.hasContentDefinitions);

    CHECK(modWs->frontend.check(modWs->fileResolver.getModuleName(modUri)).errors.empty());
    CHECK(terrainWs->frontend.check(terrainWs->fileResolver.getModuleName(terrainUri)).errors.empty());

    auto modHover = modWs->hover({{{modUri}, {1, 20}}}, nullptr);
    REQUIRE(modHover.has_value());
    CHECK(modHover->contents.value.find("Mod doc.") != std::string::npos);

    auto terrainHover = terrainWs->hover({{{terrainUri}, {1, 20}}}, nullptr);
    REQUIRE(terrainHover.has_value());
    CHECK(terrainHover->contents.value.find("Terrain doc.") != std::string::npos);

    server.shutdown();
}

TEST_CASE("language_server_reloads_workspace_when_external_defs_or_docs_change")
{
    TempDir root("luau_lsp_reload_watched_" + std::to_string(lsTestCounter.fetch_add(1)));
    const std::string defsPath = root.write_child(".types/Brickadia.d.luau", "declare VersionedGlobal: number\n");
    const std::string docsPath = root.write_child(".types/BrickadiaDocs.json",
        R"({ "@brickadia/global/VersionedGlobal": { "documentation": "Doc v1" } })");
    const std::string modManifest = root.write_child("mod/bundle.json", "{}\n");
    const std::filesystem::path modDir = std::filesystem::path(modManifest).parent_path();

    TestClient client;
    client.globalConfig.index.enabled = false;
    LanguageServer server(&client, std::nullopt);

    lsp::InitializeParams initializeParams;
    initializeParams.capabilities.workspace = lsp::ClientWorkspaceCapabilities{};
    initializeParams.capabilities.workspace->didChangeWatchedFiles = lsp::DidChangeWatchedFilesClientCapabilities{true, true};
    initializeParams.workspaceFolders = {lsp::WorkspaceFolder{Uri::file(modDir.string()), "mod"}};

    server.onRequest(0, "initialize", initializeParams);
    server.onNotification("initialized", std::make_optional(lsp::InitializedParams{}));

    const Uri docUri = Uri::file((modDir / "main.luau").string());
    server.onNotification("textDocument/didOpen",
        std::make_optional(lsp::DidOpenTextDocumentParams{{docUri, "luau", 1, "--!strict\nlocal s: string = VersionedGlobal\n"}}));

    auto wsBefore = server.findWorkspace(docUri, false);
    CHECK(!wsBefore->frontend.check(wsBefore->fileResolver.getModuleName(docUri)).errors.empty());

    // Confirm external RelativePattern watcher was registered for parent .types/ files.
    bool registeredExternalWatcher = false;
    for (const auto& [method, params] : client.requestQueue)
    {
        if (method == "client/registerCapability" && params && params->dump().find("externalTypeFilesWatcher") != std::string::npos)
            registeredExternalWatcher = true;
    }
    CHECK(registeredExternalWatcher);

    // Update parent .types/Brickadia.d.luau so VersionedGlobal is now string, and notify via didChangeWatchedFiles.
    root.write_child(".types/Brickadia.d.luau", "declare VersionedGlobal: string\n");
    lsp::DidChangeWatchedFilesParams defChange{{{Uri::file(defsPath), lsp::FileChangeType::Changed}}};
    server.onNotification("workspace/didChangeWatchedFiles", std::make_optional(defChange));

    auto wsAfter = server.findWorkspace(docUri, false);
    REQUIRE(wsAfter != wsBefore);
    REQUIRE(wsAfter->fileResolver.getManagedTextDocument(docUri) != nullptr);
    CHECK(wsAfter->frontend.check(wsAfter->fileResolver.getModuleName(docUri)).errors.empty());

    // Update BrickadiaDocs.json and confirm docs reload in-place without rebuilding the workspace.
    root.write_child(".types/BrickadiaDocs.json",
        R"({ "@brickadia/global/VersionedGlobal": { "documentation": "Doc v2" } })");
    lsp::DidChangeWatchedFilesParams docsChange{{{Uri::file(docsPath), lsp::FileChangeType::Changed}}};
    server.onNotification("workspace/didChangeWatchedFiles", std::make_optional(docsChange));

    CHECK(server.findWorkspace(docUri, false) == wsAfter);
    auto hover = wsAfter->hover({{{docUri}, {1, 20}}}, nullptr);
    REQUIRE(hover.has_value());
    CHECK(hover->contents.value.find("Doc v2") != std::string::npos);

    server.shutdown();
}

TEST_CASE("language_server_reloads_workspace_when_types_configuration_changes")
{
    TempDir root("luau_lsp_reload_config_" + std::to_string(lsTestCounter.fetch_add(1)));
    root.write_child("v1.d.luau", "declare ConfigGlobal: number\n");
    root.write_child("v2.d.luau", "declare ConfigGlobal: string\n");

    TestClient client;
    client.globalConfig.index.enabled = false;
    LanguageServer server(&client, std::nullopt);

    const Uri rootUri = Uri::file(root.path());
    lsp::InitializeParams initializeParams;
    initializeParams.workspaceFolders = {lsp::WorkspaceFolder{rootUri, "cfg"}};
    server.onRequest(0, "initialize", initializeParams);
    server.onNotification("initialized", std::make_optional(lsp::InitializedParams{}));

    ClientConfiguration cfg1;
    cfg1.index.enabled = false;
    cfg1.types.definitionFiles = {{"@cfg", "v1.d.luau"}};
    client.configStore.insert_or_assign(rootUri, cfg1);

    const Uri docUri = rootUri.resolvePath("main.luau");
    server.onNotification("textDocument/didOpen",
        std::make_optional(lsp::DidOpenTextDocumentParams{{docUri, "luau", 1, "--!strict\nlocal s: string = ConfigGlobal\n"}}));

    auto wsBefore = server.findWorkspace(docUri, false);
    CHECK(!wsBefore->frontend.check(wsBefore->fileResolver.getModuleName(docUri)).errors.empty());

    ClientConfiguration cfg2 = cfg1;
    cfg2.types.definitionFiles = {{"@cfg", "v2.d.luau"}};
    client.configStore.insert_or_assign(rootUri, cfg2);
    REQUIRE(client.configChangedCallback);
    client.configChangedCallback(rootUri, cfg2, &cfg1);

    auto wsAfter = server.findWorkspace(docUri, false);
    REQUIRE(wsAfter != wsBefore);
    CHECK(wsAfter->frontend.check(wsAfter->fileResolver.getModuleName(docUri)).errors.empty());

    server.shutdown();
}

TEST_SUITE_END();

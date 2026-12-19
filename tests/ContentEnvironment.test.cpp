#include "doctest.h"
#include "Fixture.h"

#include <atomic>

static std::atomic<int> contentFixtureCounter{0};

struct ContentEnvironmentFixture
{
    std::unique_ptr<TestClient> client;
    TempDir tempDir;
    WorkspaceFolder workspace;

    ContentEnvironmentFixture()
        : client(std::make_unique<TestClient>(TestClient{}))
        , tempDir("luau_lsp_content_test_" + std::to_string(contentFixtureCounter.fetch_add(1)))
        , workspace(client.get(), "$TEST_WORKSPACE", Uri::file(tempDir.path()), std::nullopt)
    {
        client->globalConfig = Luau::LanguageServer::defaultTestClientConfiguration();
        client->definitionsFiles.emplace("@runtime", tempDir.write_child("Runtime.d.luau", "declare RuntimeOnly: number\n"));
        client->contentDefinitionsFiles.emplace("@content", tempDir.write_child("Content.d.luau", "declare ContentOnly: number\n"));
        client->terrainDefinitionsFiles.emplace("@terrain",
            tempDir.write_child("Terrain.d.luau", "export type TerrainVec3 = { x: number, y: number, z: number }\ndeclare TerrainOnly: number\n"));
        workspace.fileResolver.defaultConfig.mode = Luau::Mode::Strict;
        workspace.setupWithConfiguration(client->globalConfig);
        workspace.isReady = true;
    }

    Luau::CheckResult check(const std::string& name, const std::string& source)
    {
        const Uri uri = Luau::LanguageServer::newDocument(workspace, name, source);
        return workspace.frontend.check(workspace.fileResolver.getModuleName(uri));
    }

    static std::string describe(const Luau::CheckResult& result)
    {
        std::string text;
        for (const auto& error : result.errors)
            text += Luau::toString(error) + "\n";
        return text;
    }
};

TEST_SUITE_BEGIN("ContentEnvironment");

TEST_CASE_FIXTURE(ContentEnvironmentFixture, "define_scripts_see_only_content_globals")
{
    auto result = check("pkg/define/data.luau", "local a: number = ContentOnly\n");
    CHECK(result.errors.empty());

    result = check("pkg/define/updates.luau", "local a = RuntimeOnly\n");
    CHECK(result.errors.size() == 1);
}

TEST_CASE_FIXTURE(ContentEnvironmentFixture, "runtime_scripts_see_only_runtime_globals")
{
    auto result = check("pkg/server/main.luau", "local a: number = RuntimeOnly\n");
    CHECK(result.errors.empty());

    result = check("pkg/server/other.luau", "local a = ContentOnly\n");
    CHECK(result.errors.size() == 1);
}

TEST_CASE_FIXTURE(ContentEnvironmentFixture, "define_scripts_lose_hidden_builtins")
{
    auto result = check("pkg/define/data.luau", "local t = os.time()\n");
    CHECK(!result.errors.empty());

    result = check("pkg/define/updates.luau", "local d = debug.traceback()\n");
    CHECK(!result.errors.empty());

    result = check("pkg/server/main.luau", "local t = os.time()\n");
    CHECK(result.errors.empty());
}

TEST_CASE_FIXTURE(ContentEnvironmentFixture, "define_scripts_keep_require_typing")
{
    tempDir.write_child("pkg/define/helpers.luau", "return { count = 1 }\n");

    auto result = check("pkg/define/data.luau", "local helpers = require(\"./helpers\")\nlocal n: number = helpers.count\n");
    CHECK_MESSAGE(result.errors.empty(), describe(result));

    result = check("pkg/define/final.luau", "local helpers = require(\"./helpers\")\nlocal s: string = helpers.count\n");
    CHECK(result.errors.size() == 1);
}

TEST_CASE_FIXTURE(ContentEnvironmentFixture, "environment_is_chosen_by_define_folder")
{
    CHECK(workspace.fileResolver.getEnvironmentForModule(workspace.fileResolver.getModuleName(workspace.rootUri.resolvePath("pkg/define/data.luau"))) ==
          std::optional<std::string>{ContentEnvironment});
    CHECK(workspace.fileResolver.getEnvironmentForModule(workspace.fileResolver.getModuleName(workspace.rootUri.resolvePath("pkg/define/terrain.luau"))) ==
          std::optional<std::string>{ContentEnvironment});
    CHECK(workspace.fileResolver.getEnvironmentForModule(workspace.fileResolver.getModuleName(workspace.rootUri.resolvePath("pkg/define/shared/util.luau"))) ==
          std::optional<std::string>{ContentEnvironment});
    CHECK(workspace.fileResolver.getEnvironmentForModule(workspace.fileResolver.getModuleName(workspace.rootUri.resolvePath("pkg/assets/terrain/biomes/basic_hills.luau"))) ==
          std::optional<std::string>{TerrainEnvironment});
    CHECK(workspace.fileResolver.getEnvironmentForModule(workspace.fileResolver.getModuleName(workspace.rootUri.resolvePath("pkg/assets/terrain/shared/util.luau"))) ==
          std::optional<std::string>{TerrainEnvironment});
    CHECK(workspace.fileResolver.getEnvironmentForModule(workspace.fileResolver.getModuleName(workspace.rootUri.resolvePath("pkg/assets/world.luau"))) ==
          std::optional<std::string>{TerrainEnvironment});
    CHECK(workspace.fileResolver.getEnvironmentForModule(workspace.fileResolver.getModuleName(workspace.rootUri.resolvePath("pkg/server/terrain/util.luau"))) ==
          std::optional<std::string>{RuntimeEnvironment});
    CHECK(workspace.fileResolver.getEnvironmentForModule(workspace.fileResolver.getModuleName(workspace.rootUri.resolvePath("pkg/define.luau"))) ==
          std::optional<std::string>{RuntimeEnvironment});
    CHECK(workspace.fileResolver.getEnvironmentForModule(workspace.fileResolver.getModuleName(workspace.rootUri.resolvePath("pkg/undefined/x.luau"))) ==
          std::optional<std::string>{RuntimeEnvironment});
}

TEST_CASE_FIXTURE(ContentEnvironmentFixture, "terrain_scripts_see_only_terrain_globals_and_keep_require_typing")
{
    auto result = check("pkg/assets/terrain/biomes/basic_hills.luau",
        "local n: number = TerrainOnly\nlocal function f(p: TerrainVec3): number return p.z end\nlocal b = buffer.create(4)\n");
    CHECK_MESSAGE(result.errors.empty(), describe(result));

    result = check("pkg/assets/terrain/biomes/bad_runtime.luau", "local a = RuntimeOnly\n");
    CHECK(result.errors.size() == 1);

    result = check("pkg/assets/terrain/biomes/bad_content.luau", "local a = ContentOnly\n");
    CHECK(result.errors.size() == 1);

    result = check("pkg/assets/terrain/biomes/bad_os.luau", "local t = os.time()\n");
    CHECK(!result.errors.empty());

    result = check("pkg/assets/terrain/biomes/bad_utf8.luau", "local c = utf8.len(\"a\")\n");
    CHECK(!result.errors.empty());

    tempDir.write_child("pkg/assets/terrain/world.luau", "return { scale = TerrainOnly }\n");
    result = check("pkg/assets/terrain/biomes/uses_world.luau",
        "local World = require(\"../world\")\nlocal s: number = World.scale\n");
    CHECK_MESSAGE(result.errors.empty(), describe(result));

    result = check("pkg/server/not_terrain.luau", "local a = TerrainOnly\n");
    CHECK(result.errors.size() == 1);
}

TEST_CASE("auto_discovers_brickadia_defs_and_docs_from_ancestor_types_dir")
{
    TempDir root("luau_lsp_autodiscover_mod_" + std::to_string(contentFixtureCounter.fetch_add(1)));
    root.write_child(".types/Brickadia.d.luau", "declare RuntimeGlobal: number\n");
    root.write_child(".types/BrickadiaContent.d.luau", "declare ContentGlobal: number\n");
    root.write_child(".types/BrickadiaTerrain.d.luau", "export type TerrainVec3 = { x: number, y: number, z: number }\ndeclare TerrainGlobal: number\n");
    root.write_child(".types/BrickadiaDocs.json",
        R"({
            "@brickadia/global/RuntimeGlobal": { "documentation": "Auto-discovered runtime doc." },
            "@terrain/global/TerrainGlobal": { "documentation": "Auto-discovered mod terrain doc." }
        })");
    const std::string modManifest = root.write_child("my_mod/bundle.json", "{}\n");
    const std::filesystem::path modDir = std::filesystem::path(modManifest).parent_path();

    TestClient client;
    client.globalConfig = Luau::LanguageServer::defaultTestClientConfiguration();

    WorkspaceFolder workspace(&client, "my_mod", Uri::file(modDir.string()), std::nullopt);
    workspace.fileResolver.defaultConfig.mode = Luau::Mode::Strict;
    workspace.setupWithConfiguration(client.globalConfig);
    workspace.isReady = true;

    CHECK(workspace.fileResolver.hasContentDefinitions);
    CHECK(workspace.fileResolver.hasTerrainDefinitions);

    const Uri runtimeUri = Luau::LanguageServer::newDocument(workspace, "server/main.luau", "local n: number = RuntimeGlobal\n");
    CHECK(workspace.frontend.check(workspace.fileResolver.getModuleName(runtimeUri)).errors.empty());

    const Uri defineUri = Luau::LanguageServer::newDocument(workspace, "define/items.luau", "local n: number = ContentGlobal\n");
    CHECK(workspace.frontend.check(workspace.fileResolver.getModuleName(defineUri)).errors.empty());

    const Uri terrainUri = Luau::LanguageServer::newDocument(
        workspace, "assets/terrain/biomes/basic_hills.luau", "local n: number = TerrainGlobal\nlocal function f(p: TerrainVec3): number return p.z end\n");
    CHECK(workspace.frontend.check(workspace.fileResolver.getModuleName(terrainUri)).errors.empty());

    const Uri wrongEnvUri = Luau::LanguageServer::newDocument(workspace, "define/bad.luau", "local n = RuntimeGlobal\n");
    CHECK(!workspace.frontend.check(workspace.fileResolver.getModuleName(wrongEnvUri)).errors.empty());

    const Uri wrongTerrainEnvUri = Luau::LanguageServer::newDocument(workspace, "assets/terrain/biomes/bad.luau", "local n = RuntimeGlobal\n");
    CHECK(!workspace.frontend.check(workspace.fileResolver.getModuleName(wrongTerrainEnvUri)).errors.empty());

    auto hover = workspace.hover({{{runtimeUri}, {0, 20}}}, nullptr);
    REQUIRE(hover.has_value());
    CHECK(hover->contents.value.find("Auto-discovered runtime doc.") != std::string::npos);

    auto terrainHover = workspace.hover({{{terrainUri}, {0, 20}}}, nullptr);
    REQUIRE(terrainHover.has_value());
    CHECK(terrainHover->contents.value.find("Auto-discovered mod terrain doc.") != std::string::npos);

    auto watchTargets = workspace.getExternalWatchTargets();
    CHECK(!watchTargets.empty());
}

TEST_CASE("auto_discovers_terrain_defs_and_sibling_docs_without_content_env")
{
    TempDir root("luau_lsp_autodiscover_terrain_" + std::to_string(contentFixtureCounter.fetch_add(1)));
    root.write_child(".types/Brickadia.d.luau", "declare RuntimeGlobal: number\n");
    root.write_child(".types/BrickadiaContent.d.luau", "declare ContentGlobal: number\n");
    root.write_child(".types/BrickadiaTerrain.d.luau", "declare ModTerrainGlobal: number\n");
    const std::string terrainDefs = root.write_child("terrain/Terrain.d.luau", "declare TerrainGlobal: number\n");
    root.write_child("terrain/BrickadiaDocs.json",
        R"({ "@terrain/global/TerrainGlobal": { "documentation": "Terrain global doc." } })");
    const std::filesystem::path terrainDir = std::filesystem::path(terrainDefs).parent_path();

    TestClient client;
    client.globalConfig = Luau::LanguageServer::defaultTestClientConfiguration();

    WorkspaceFolder workspace(&client, "terrain", Uri::file(terrainDir.string()), std::nullopt);
    workspace.fileResolver.defaultConfig.mode = Luau::Mode::Strict;
    workspace.setupWithConfiguration(client.globalConfig);
    workspace.isReady = true;

    CHECK_FALSE(workspace.fileResolver.hasContentDefinitions);
    CHECK_FALSE(workspace.fileResolver.hasTerrainDefinitions);
    CHECK(workspace.isDefinitionFile(Uri::file(terrainDefs)));

    const Uri scriptUri = Luau::LanguageServer::newDocument(workspace, "define/gen.luau", "local n: number = TerrainGlobal\n");
    CHECK(workspace.frontend.check(workspace.fileResolver.getModuleName(scriptUri)).errors.empty());

    auto hover = workspace.hover({{{scriptUri}, {0, 20}}}, nullptr);
    REQUIRE(hover.has_value());
    CHECK(hover->contents.value.find("Terrain global doc.") != std::string::npos);
}

TEST_CASE("workspace_config_loads_types_and_docs_without_cli_flags")
{
    TempDir root("luau_lsp_config_types_" + std::to_string(contentFixtureCounter.fetch_add(1)));
    root.write_child("defs/custom.d.luau", "declare CustomApi: string\n");
    root.write_child("defs/custom_content.d.luau", "declare CustomDefineApi: boolean\n");
    root.write_child("defs/custom_terrain.d.luau", "declare CustomTerrainApi: number\n");
    root.write_child("defs/custom_docs.json",
        R"({ "@custom/global/CustomApi": { "documentation": "Custom config doc." } })");

    TestClient client;
    client.globalConfig = Luau::LanguageServer::defaultTestClientConfiguration();
    client.globalConfig.types.definitionFiles = {{"custom", "defs/custom.d.luau"}};
    client.globalConfig.types.contentDefinitionFiles = {{"custom_content", "defs/custom_content.d.luau"}};
    client.globalConfig.types.terrainDefinitionFiles = {{"custom_terrain", "defs/custom_terrain.d.luau"}};
    client.globalConfig.types.documentationFiles = {"defs/custom_docs.json"};

    WorkspaceFolder workspace(&client, "custom", Uri::file(root.path()), std::nullopt);
    workspace.fileResolver.defaultConfig.mode = Luau::Mode::Strict;
    workspace.setupWithConfiguration(client.globalConfig);
    workspace.isReady = true;

    const Uri runtimeUri = Luau::LanguageServer::newDocument(workspace, "main.luau", "local s: string = CustomApi\n");
    CHECK(workspace.frontend.check(workspace.fileResolver.getModuleName(runtimeUri)).errors.empty());

    const Uri defineUri = Luau::LanguageServer::newDocument(workspace, "define/d.luau", "local b: boolean = CustomDefineApi\n");
    CHECK(workspace.frontend.check(workspace.fileResolver.getModuleName(defineUri)).errors.empty());

    const Uri terrainUri = Luau::LanguageServer::newDocument(workspace, "assets/terrain/biomes/hills.luau", "local n: number = CustomTerrainApi\n");
    CHECK(workspace.frontend.check(workspace.fileResolver.getModuleName(terrainUri)).errors.empty());

    auto hover = workspace.hover({{{runtimeUri}, {0, 20}}}, nullptr);
    REQUIRE(hover.has_value());
    CHECK(hover->contents.value.find("Custom config doc.") != std::string::npos);
}

TEST_CASE("is_brickadia_workspace_detects_manifests_and_definitions")
{
    TempDir empty("luau_lsp_detect_empty_" + std::to_string(contentFixtureCounter.fetch_add(1)));
    CHECK_FALSE(isBrickadiaWorkspace(empty.path()));

    TempDir manifest("luau_lsp_detect_manifest_" + std::to_string(contentFixtureCounter.fetch_add(1)));
    manifest.write_child("bundle.json", "{}\n");
    CHECK(isBrickadiaWorkspace(manifest.path()));

    TempDir typesDir("luau_lsp_detect_types_" + std::to_string(contentFixtureCounter.fetch_add(1)));
    typesDir.write_child(".types/Brickadia.d.luau", "declare Foo: number\n");
    const std::string nested = typesDir.write_child("mods/a/main.luau", "return 1\n");
    CHECK(isBrickadiaWorkspace(std::filesystem::path(nested).parent_path()));

    TempDir terrain("luau_lsp_detect_terrain_" + std::to_string(contentFixtureCounter.fetch_add(1)));
    terrain.write_child("Terrain.d.luau", "declare Bar: number\n");
    CHECK(isBrickadiaWorkspace(terrain.path()));
}

TEST_SUITE_END();

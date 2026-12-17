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
    CHECK(workspace.fileResolver.getEnvironmentForModule(workspace.fileResolver.getModuleName(workspace.rootUri.resolvePath("pkg/define.luau"))) ==
          std::optional<std::string>{RuntimeEnvironment});
    CHECK(workspace.fileResolver.getEnvironmentForModule(workspace.fileResolver.getModuleName(workspace.rootUri.resolvePath("pkg/undefined/x.luau"))) ==
          std::optional<std::string>{RuntimeEnvironment});
}

TEST_SUITE_END();

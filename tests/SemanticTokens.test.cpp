#include "doctest.h"
#include "Fixture.h"
#include "LSP/SemanticTokens.hpp"

TEST_SUITE_BEGIN("SemanticTokens");

std::optional<SemanticToken> getSemanticToken(const std::vector<SemanticToken>& tokens, const Luau::Position& start)
{
    for (const auto& token : tokens)
        if (token.start == start)
            return token;
    return std::nullopt;
}

TEST_CASE_FIXTURE(Fixture, "explicit_self_method_has_method_semantic_token")
{
    check(R"(
        type myClass = {
            foo: (self: myClass) -> ()
        }
        local a: myClass = nil
        a:foo()
    )");

    auto tokens = getSemanticTokens(workspace.frontend, getMainModule(), getMainSourceModule());
    REQUIRE(!tokens.empty());

    auto token = getSemanticToken(tokens, Luau::Position{5, 10});
    REQUIRE(token);
    CHECK_EQ(token->tokenType, lsp::SemanticTokenTypes::Method);
    CHECK_EQ(token->tokenModifiers, lsp::SemanticTokenModifiers::None);
}

TEST_CASE_FIXTURE(Fixture, "explicit_self_overloaded_method_has_method_semantic_token")
{
    check(R"(
        type myClass = {
            foo: ((self: myClass) -> ()) & ((self: myClass, myArg: boolean) -> ()),
        }
        local a: myClass = nil
        a:foo()
    )");

    auto tokens = getSemanticTokens(workspace.frontend, getMainModule(), getMainSourceModule());
    REQUIRE(!tokens.empty());

    auto token = getSemanticToken(tokens, Luau::Position{5, 10});
    REQUIRE(token);
    CHECK_EQ(token->tokenType, lsp::SemanticTokenTypes::Method);
    CHECK_EQ(token->tokenModifiers, lsp::SemanticTokenModifiers::None);
}

TEST_CASE_FIXTURE(Fixture, "references_of_self_within_a_method_have_semantic_tokens")
{
    check(R"(
        local T = {}
        function T:foo()
            self.value = true
        end
    )");

    auto tokens = getSemanticTokens(workspace.frontend, getMainModule(), getMainSourceModule());
    REQUIRE(!tokens.empty());

    auto token = getSemanticToken(tokens, Luau::Position{3, 12});
    REQUIRE(token);
    CHECK_EQ(token->tokenType, lsp::SemanticTokenTypes::Property);
    CHECK_EQ(token->tokenModifiers, lsp::SemanticTokenModifiers::DefaultLibrary);
}

TEST_CASE_FIXTURE(Fixture, "references_of_explicitly_declared_self_in_a_non_method_function_definition_have_semantic_token")
{
    check(R"(
        local T = {}
        function T.foo(self: any)
            self.value = true
        end
    )");

    auto tokens = getSemanticTokens(workspace.frontend, getMainModule(), getMainSourceModule());
    REQUIRE(!tokens.empty());

    auto parameter = getSemanticToken(tokens, Luau::Position{2, 23});
    REQUIRE(parameter);
    CHECK_EQ(parameter->tokenType, lsp::SemanticTokenTypes::Property);
    CHECK_EQ(parameter->tokenModifiers, lsp::SemanticTokenModifiers::DefaultLibrary);

    auto usage = getSemanticToken(tokens, Luau::Position{3, 12});
    REQUIRE(usage);
    CHECK_EQ(usage->tokenType, lsp::SemanticTokenTypes::Property);
    CHECK_EQ(usage->tokenModifiers, lsp::SemanticTokenModifiers::DefaultLibrary);
}

TEST_CASE_FIXTURE(Fixture, "explicitly_declared_self_parameter_does_not_have_semantic_token_modifier_in_method_function_definition")
{
    check(R"(
        local T = {}
        function T:foo(self: any)
        end
    )");

    auto tokens = getSemanticTokens(workspace.frontend, getMainModule(), getMainSourceModule());
    REQUIRE(!tokens.empty());

    auto parameter = getSemanticToken(tokens, Luau::Position{2, 23});
    REQUIRE(parameter);
    CHECK_EQ(parameter->tokenType, lsp::SemanticTokenTypes::Parameter);
    CHECK_EQ(parameter->tokenModifiers, lsp::SemanticTokenModifiers::None);
}

TEST_CASE_FIXTURE(Fixture,
    "references_of_explicitly_declared_self_in_a_non_method_function_definition_does_not_have_semantic_token_if_self_was_not_first_parameter")
{
    check(R"(
        local T = {}
        function T.foo(input: any, self: any)
            self.value = true
        end
    )");

    auto tokens = getSemanticTokens(workspace.frontend, getMainModule(), getMainSourceModule());
    REQUIRE(!tokens.empty());

    auto parameter = getSemanticToken(tokens, Luau::Position{2, 35});
    REQUIRE(parameter);
    CHECK_EQ(parameter->tokenType, lsp::SemanticTokenTypes::Parameter);
    CHECK_EQ(parameter->tokenModifiers, lsp::SemanticTokenModifiers::None);

    auto usage = getSemanticToken(tokens, Luau::Position{3, 12});
    REQUIRE(usage);
    CHECK_EQ(usage->tokenType, lsp::SemanticTokenTypes::Parameter);
    CHECK_EQ(usage->tokenModifiers, lsp::SemanticTokenModifiers::None);
}

TEST_CASE_FIXTURE(Fixture, "semantic_tokens_respects_cancellation")
{
    auto cancellationToken = std::make_shared<Luau::FrontendCancellationToken>();
    cancellationToken->cancel();
    
    auto document = newDocument("a.luau", "local x = 1");
    CHECK_THROWS_AS(workspace.semanticTokens(lsp::SemanticTokensParams{{{document}}}, cancellationToken), RequestCancelledException);
}

TEST_CASE_FIXTURE(Fixture, "array_sugar_type_does_not_produce_overlapping_synthetic_token")
{
    check(R"(
local x: { string } = {}
)");

    auto tokens = getSemanticTokens(workspace.frontend, getMainModule(), getMainSourceModule());

    // The synthetic `number` index type introduced by `{ T }` desugaring must not produce
    // a semantic token, as it would overlap with the real `string` type reference token.
    auto synthetic = getSemanticToken(tokens, Luau::Position{1, 9});
    CHECK(!synthetic);

    auto real = getSemanticToken(tokens, Luau::Position{1, 11});
    REQUIRE(real);
    CHECK_EQ(real->tokenType, lsp::SemanticTokenTypes::Type);
}

TEST_CASE_FIXTURE(Fixture, "types_in_backticks_in_comments_have_semantic_tokens")
{
    newDocument("required.luau", R"(
        export type Bar = { y: number }
        return {}
    )");

    auto uri = newDocument("main.luau", R"(
        type Foo = { x: number }
        local Required = require("./required.luau")
        -- Foo `Foo` `Unknown` ``Foo`` `Required.Bar` é `Foo`
    )");
    workspace.checkStrict(workspace.fileResolver.getModuleName(uri), nullptr);

    auto moduleName = workspace.fileResolver.getModuleName(uri);
    auto module = workspace.getModule(moduleName, /* forAutocomplete: */ true);
    auto sourceModule = workspace.frontend.getSourceModule(moduleName);
    auto textDocument = workspace.fileResolver.getTextDocument(uri);
    REQUIRE(module);
    REQUIRE(sourceModule);
    REQUIRE(textDocument);

    std::vector<SemanticToken> tokens;
    addCommentTokens(tokens, *module, *sourceModule, *textDocument);

    REQUIRE_EQ(tokens.size(), 4);
    CHECK((tokens[0].start == Luau::Position{3, 16}));
    CHECK((tokens[0].end == Luau::Position{3, 19}));
    CHECK_EQ(tokens[0].tokenType, lsp::SemanticTokenTypes::Type);

    CHECK((tokens[1].start == Luau::Position{3, 40}));
    CHECK((tokens[1].end == Luau::Position{3, 48}));
    CHECK_EQ(tokens[1].tokenType, lsp::SemanticTokenTypes::Namespace);
    CHECK((tokens[2].start == Luau::Position{3, 49}));
    CHECK((tokens[2].end == Luau::Position{3, 52}));
    CHECK_EQ(tokens[2].tokenType, lsp::SemanticTokenTypes::Type);

    // The accented letter is two bytes, but one character to the editor
    CHECK((textDocument->convertPosition(tokens[3].start) == lsp::Position{3, 57}));
}

TEST_CASE_FIXTURE(Fixture, "constants_in_comments_are_readonly")
{
    // As the syntax highlighting does in code, only names in capitals are colored as constants
    auto uri = newDocument("main.luau", "-- `MAX_SIZE` `limit`\nconst MAX_SIZE = 1\nconst limit = 2\n");
    auto result = workspace.semanticTokens(lsp::SemanticTokensParams{lsp::TextDocumentIdentifier{uri}}, nullptr);
    REQUIRE(result);
    REQUIRE_EQ(result->data.size(), 10);
    CHECK_EQ(result->data[3], static_cast<size_t>(lsp::SemanticTokenTypes::Variable));
    CHECK_EQ(result->data[4], static_cast<size_t>(lsp::SemanticTokenModifiers::Readonly));
    CHECK_EQ(result->data[8], static_cast<size_t>(lsp::SemanticTokenTypes::Variable));
    CHECK_EQ(result->data[9], static_cast<size_t>(lsp::SemanticTokenModifiers::None));
}

TEST_CASE_FIXTURE(Fixture, "script_paths_in_comments_are_links")
{
    // Only the first line has paths, which start with `./`
    auto uri =
        newDocument("main.luau", "-- `./server.luau` `./define/my-file.luau`\n"
                                 "-- `server.luau` `define/define.luau` `../define.luau` `/a.luau` `.\\a.luau`\n"
                                 "-- `./.luau` `./a/.luau` `./a b.luau` `./<b>.luau` `./server.lua` ./server.luau\nlocal server = { luau = 1 }\n");
    auto result = workspace.semanticTokens(lsp::SemanticTokensParams{lsp::TextDocumentIdentifier{uri}}, nullptr);
    REQUIRE(result);
    std::vector<std::pair<size_t, size_t>> links; // Start and length
    for (size_t i = 0; i < result->data.size(); i += 5)
        if (result->data[i + 3] == static_cast<size_t>(lsp::SemanticTokenTypes::Link))
            links.emplace_back(result->data[i + 1], result->data[i + 2]);
    REQUIRE_EQ(links.size(), 2);
    CHECK_EQ(links[0].first, 4);
    CHECK_EQ(links[0].second, 13);
    CHECK_EQ(links[1].first, 16);
    CHECK_EQ(links[1].second, 21);
}

TEST_CASE_FIXTURE(Fixture, "variables_in_backticks_in_comments_have_semantic_tokens")
{
    auto uri = newDocument("main.luau", R"(
        local PREFIX = "a"
        local Table = { x = 1 }
        local function run() end
        -- `PREFIX` `Table.x` `run` `Table.missing`
    )");
    workspace.checkStrict(workspace.fileResolver.getModuleName(uri), nullptr);

    auto moduleName = workspace.fileResolver.getModuleName(uri);
    auto module = workspace.getModule(moduleName, /* forAutocomplete: */ true);
    auto sourceModule = workspace.frontend.getSourceModule(moduleName);
    auto textDocument = workspace.fileResolver.getTextDocument(uri);
    REQUIRE(module);
    REQUIRE(sourceModule);
    REQUIRE(textDocument);

    std::vector<SemanticToken> tokens;
    addCommentTokens(tokens, *module, *sourceModule, *textDocument);

    REQUIRE_EQ(tokens.size(), 4);
    CHECK_EQ(tokens[0].tokenType, lsp::SemanticTokenTypes::Variable);
    CHECK_EQ(tokens[1].tokenType, lsp::SemanticTokenTypes::Variable);
    CHECK_EQ(tokens[2].tokenType, lsp::SemanticTokenTypes::Property);
    CHECK_EQ(tokens[3].tokenType, lsp::SemanticTokenTypes::Function);
}

TEST_SUITE_END();

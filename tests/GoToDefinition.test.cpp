#include <filesystem>
#include <fstream>

#include "doctest.h"
#include "Fixture.h"
#include "LuauFileUtils.hpp"

#include "LSP/IostreamHelpers.hpp"

TEST_SUITE_BEGIN("GoToDefinition");

TEST_CASE_FIXTURE(Fixture, "local_variable_definition")
{
    auto [source, position] = sourceWithMarker(R"(
        --!strict
        local value = 5

        local y = val|ue
    )");
    auto document = newDocument("main.luau", source);

    auto params = lsp::DefinitionParams{};
    params.textDocument = lsp::TextDocumentIdentifier{document};
    params.position = position;

    auto result = workspace.gotoDefinition(params, nullptr);
    REQUIRE_EQ(result.size(), 1);
    CHECK_EQ(result[0].uri, document);
    CHECK_EQ(result[0].range.start, lsp::Position{2, 14});
    CHECK_EQ(result[0].range.end, lsp::Position{2, 19});
}

TEST_CASE_FIXTURE(Fixture, "local_variable_definition_pointing_to_a_table")
{
    auto [source, position] = sourceWithMarker(R"(
        local process = { call = function() end }
        local value = pro|cess.call()
    )");
    auto document = newDocument("main.luau", source);

    auto params = lsp::DefinitionParams{};
    params.textDocument = lsp::TextDocumentIdentifier{document};
    params.position = position;

    auto result = workspace.gotoDefinition(params, nullptr);
    REQUIRE_EQ(result.size(), 1);
    CHECK_EQ(result[0].uri, document);
    CHECK_EQ(result[0].range.start, lsp::Position{1, 14});
    CHECK_EQ(result[0].range.end, lsp::Position{1, 21});
}

TEST_CASE_FIXTURE(Fixture, "local_inlined_primitive_table_property_definition")
{
    auto [source, position] = sourceWithMarker(R"(
        --!strict
        local T = {
            value = 5
        }

        local y = T.val|ue
    )");
    auto document = newDocument("main.luau", source);

    auto params = lsp::DefinitionParams{};
    params.textDocument = lsp::TextDocumentIdentifier{document};
    params.position = position;

    auto result = workspace.gotoDefinition(params, nullptr);
    REQUIRE_EQ(result.size(), 1);
    CHECK_EQ(result[0].uri, document);
    CHECK_EQ(result[0].range.start, lsp::Position{3, 12});
    CHECK_EQ(result[0].range.end, lsp::Position{3, 17});
}

TEST_CASE_FIXTURE(Fixture, "local_separate_primitive_table_property_definition")
{
    auto [source, position] = sourceWithMarker(R"(
        --!strict
        local T = {}
        T.value = 5

        local y = T.val|ue
    )");
    auto document = newDocument("main.luau", source);

    auto params = lsp::DefinitionParams{};
    params.textDocument = lsp::TextDocumentIdentifier{document};
    params.position = position;

    auto result = workspace.gotoDefinition(params, nullptr);
    REQUIRE_EQ(result.size(), 1);
    CHECK_EQ(result[0].uri, document);
    CHECK_EQ(result[0].range.start, lsp::Position{3, 10});
    CHECK_EQ(result[0].range.end, lsp::Position{3, 15});
}

TEST_CASE_FIXTURE(Fixture, "local_inlined_function_table_property_definition")
{
    auto [source, position] = sourceWithMarker(R"(
        --!strict
        local T = {
            useFunction = function() end
        }

        local y = T.useFu|nction()
    )");
    auto document = newDocument("main.luau", source);

    auto params = lsp::DefinitionParams{};
    params.textDocument = lsp::TextDocumentIdentifier{document};
    params.position = position;

    auto result = workspace.gotoDefinition(params, nullptr);
    REQUIRE_EQ(result.size(), 1);
    CHECK_EQ(result[0].uri, document);
    CHECK_EQ(result[0].range.start, lsp::Position{3, 12});
    CHECK_EQ(result[0].range.end, lsp::Position{3, 23});
}

TEST_CASE_FIXTURE(Fixture, "local_separate_anonymous_function_table_property_definition")
{
    auto [source, position] = sourceWithMarker(R"(
        --!strict
        local T = {}
        T.useFunction = function()
        end

        local y = T.useFu|nction()
    )");
    auto document = newDocument("main.luau", source);

    auto params = lsp::DefinitionParams{};
    params.textDocument = lsp::TextDocumentIdentifier{document};
    params.position = position;

    auto result = workspace.gotoDefinition(params, nullptr);
    REQUIRE_EQ(result.size(), 1);
    CHECK_EQ(result[0].uri, document);
    CHECK_EQ(result[0].range.start, lsp::Position{3, 10});
    CHECK_EQ(result[0].range.end, lsp::Position{3, 21});
}

TEST_CASE_FIXTURE(Fixture, "local_named_function_table_definition")
{
    auto [source, position] = sourceWithMarker(R"(
        --!strict
        local T = {}
        function T.useFunction()
        end

        local y = T.useFu|nction()
    )");
    auto document = newDocument("main.luau", source);

    auto params = lsp::DefinitionParams{};
    params.textDocument = lsp::TextDocumentIdentifier{document};
    params.position = position;

    auto result = workspace.gotoDefinition(params, nullptr);
    REQUIRE_EQ(result.size(), 1);
    CHECK_EQ(result[0].uri, document);
    CHECK_EQ(result[0].range.start, lsp::Position{3, 19});
    CHECK_EQ(result[0].range.end, lsp::Position{3, 30});
}

TEST_CASE_FIXTURE(Fixture, "type_alias_definition")
{
    auto [source, position] = sourceWithMarker(R"(
        --!strict
        type Foo = string

        local y: Fo|o = ""
    )");
    auto document = newDocument("main.luau", source);

    auto params = lsp::DefinitionParams{};
    params.textDocument = lsp::TextDocumentIdentifier{document};
    params.position = position;

    auto result = workspace.gotoDefinition(params, nullptr);
    REQUIRE_EQ(result.size(), 1);
    CHECK_EQ(result[0].uri, document);
    CHECK_EQ(result[0].range.start, lsp::Position{2, 8});
    CHECK_EQ(result[0].range.end, lsp::Position{2, 25});
}

TEST_CASE_FIXTURE(Fixture, "methods_on_explicitly_defined_self")
{
    auto [source, position] = sourceWithMarker(R"(
        local Test = {}
        Test.__index = Test

        function Test.new()
            local self = setmetatable({}, Test)
            return self
        end

        function Test.someFunc(self: Test)
        end

        function Test:anotherFunc()
        end

        function Test.anotherCallingFunc(self: Test)
            self:some|Func()
            self:anotherFunc()
        end

        export type Test = typeof(Test.new())

        return Test
    )");
    auto document = newDocument("main.luau", source);

    auto params = lsp::DefinitionParams{};
    params.textDocument = lsp::TextDocumentIdentifier{document};
    params.position = position;

    auto result = workspace.gotoDefinition(params, nullptr);
    REQUIRE_EQ(result.size(), 1);
    CHECK_EQ(result[0].uri, document);
    CHECK_EQ(result[0].range.start, lsp::Position{9, 22});
    CHECK_EQ(result[0].range.end, lsp::Position{9, 30});

    params.position.line += 1;
    result = workspace.gotoDefinition(params, nullptr);
    REQUIRE_EQ(result.size(), 1);
    CHECK_EQ(result[0].uri, document);
    CHECK_EQ(result[0].range.start, lsp::Position{12, 22});
    CHECK_EQ(result[0].range.end, lsp::Position{12, 33});
}

TEST_CASE_FIXTURE(Fixture, "variable_that_holds_a_module_goes_to_its_file")
{
    auto required = newDocument("required.luau", "--!strict\nlocal Module = { x = 1 }\nreturn Module\n");
    auto document = newDocument("main.luau", "const Module = require(\"./required.luau\")\n"
                                             "print(Module.x)\n"
                                             "-- `Module`\n"
                                             "local function shadow(Module: { x: number }) return Module.x end\n"
                                             "local missing = require(\"./missing.luau\")\n"
                                             "local changed = require(\"./required.luau\")\n"
                                             "changed = { x = 2 }\n"
                                             "print(shadow, missing, changed)\n");
    auto find = [&](size_t line, size_t column)
    {
        lsp::DefinitionParams params;
        params.textDocument = lsp::TextDocumentIdentifier{document};
        params.position = lsp::Position{line, column};
        return workspace.gotoDefinition(params, nullptr);
    };

    // The declaration, a use and a comment
    for (const auto& position : {lsp::Position{0, 8}, lsp::Position{1, 8}, lsp::Position{2, 6}})
    {
        auto result = find(position.line, position.character);
        REQUIRE_EQ(result.size(), 1);
        CHECK_EQ(result[0].uri, required);
        CHECK_EQ(result[0].range.start, lsp::Position{0, 0});
    }
    // Others lead to where the variable is declared
    for (const auto& [position, line] : std::vector<std::pair<lsp::Position, size_t>>{{{3, 53}, 3}, {{7, 16}, 4}, {{7, 25}, 5}})
    {
        auto result = find(position.line, position.character);
        REQUIRE_EQ(result.size(), 1);
        CHECK_EQ(result[0].uri, document);
        CHECK_EQ(result[0].range.start.line, line);
    }
}

TEST_CASE_FIXTURE(Fixture, "cross_module_inlined_function_table_property_definition")
{
    auto required = newDocument("required.luau", R"(
        --!strict
        return {
            useFunction = function(x: string)
            end,
        }
    )");

    auto [source, position] = sourceWithMarker(R"(
        --!strict
        local utilities = require("./required.luau")

        local y = utilities.useFu|nction("testing")
    )");
    auto document = newDocument("main.luau", source);

    auto params = lsp::DefinitionParams{};
    params.textDocument = lsp::TextDocumentIdentifier{document};
    params.position = position;

    auto result = workspace.gotoDefinition(params, nullptr);
    REQUIRE_EQ(result.size(), 1);
    CHECK_EQ(result[0].uri, required);
    CHECK_EQ(result[0].range.start, lsp::Position{3, 12});
    CHECK_EQ(result[0].range.end, lsp::Position{3, 23});
}

TEST_CASE_FIXTURE(Fixture, "cross_module_indirect_variable_inlined_function_table_property_definition")
{
    auto required = newDocument("required.luau", R"(
        --!strict
        local T = {
            useFunction = function(x: string)
            end,
        }
        return T
    )");

    auto [source, position] = sourceWithMarker(R"(
        --!strict
        local utilities = require("./required.luau")

        local y = utilities.useFu|nction("testing")
    )");
    auto document = newDocument("main.luau", source);

    auto params = lsp::DefinitionParams{};
    params.textDocument = lsp::TextDocumentIdentifier{document};
    params.position = position;

    auto result = workspace.gotoDefinition(params, nullptr);
    REQUIRE_EQ(result.size(), 1);
    CHECK_EQ(result[0].uri, required);
    CHECK_EQ(result[0].range.start, lsp::Position{3, 12});
    CHECK_EQ(result[0].range.end, lsp::Position{3, 23});
}

TEST_CASE_FIXTURE(Fixture, "cross_module_table_property_referencing_local_variable_definition")
{
    auto required = newDocument("required.luau", R"(
        --!strict
        local function useFunction(x: string)
        end

        return {
            useFunction = useFunction
        }
    )");

    auto [source, position] = sourceWithMarker(R"(
        --!strict
        local utilities = require("./required.luau")

        local y = utilities.useFu|nction("testing")
    )");
    auto document = newDocument("main.luau", source);

    auto params = lsp::DefinitionParams{};
    params.textDocument = lsp::TextDocumentIdentifier{document};
    params.position = position;

    auto result = workspace.gotoDefinition(params, nullptr);
    REQUIRE_EQ(result.size(), 1);
    CHECK_EQ(result[0].uri, required);
    CHECK_EQ(result[0].range.start, lsp::Position{6, 12});
    CHECK_EQ(result[0].range.end, lsp::Position{6, 23});
}

TEST_CASE_FIXTURE(Fixture, "cross_module_separate_function_table_property_definition")
{
    auto required = newDocument("required.luau", R"(
        --!strict
        local T = {}
        T.useFunction = function(x: string)
        end

        return T
    )");

    auto [source, position] = sourceWithMarker(R"(
        --!strict
        local utilities = require("./required.luau")

        local y = utilities.useFu|nction("testing")
    )");
    auto document = newDocument("main.luau", source);

    auto params = lsp::DefinitionParams{};
    params.textDocument = lsp::TextDocumentIdentifier{document};
    params.position = position;

    auto result = workspace.gotoDefinition(params, nullptr);
    REQUIRE_EQ(result.size(), 1);
    CHECK_EQ(result[0].uri, required);
    CHECK_EQ(result[0].range.start, lsp::Position{3, 10});
    CHECK_EQ(result[0].range.end, lsp::Position{3, 21});
}

TEST_CASE_FIXTURE(Fixture, "cross_module_named_function_table_property_definition")
{
    auto required = newDocument("required.luau", R"(
        --!strict
        local T = {}
        function T.useFunction(x: string)
        end

        return T
    )");

    auto [source, position] = sourceWithMarker(R"(
        --!strict
        local utilities = require("./required.luau")

        local y = utilities.useFu|nction("testing")
    )");
    auto document = newDocument("main.luau", source);

    auto params = lsp::DefinitionParams{};
    params.textDocument = lsp::TextDocumentIdentifier{document};
    params.position = position;

    auto result = workspace.gotoDefinition(params, nullptr);
    REQUIRE_EQ(result.size(), 1);
    CHECK_EQ(result[0].uri, required);
    CHECK_EQ(result[0].range.start, lsp::Position{3, 19});
    CHECK_EQ(result[0].range.end, lsp::Position{3, 30});
}

TEST_CASE_FIXTURE(Fixture, "cross_module_imported_type_alias_definition")
{
    auto required = newDocument("required.luau", R"(
        --!strict
        export type Foo = string

        return {}
    )");

    auto [source, position] = sourceWithMarker(R"(
        --!strict
        local utilities = require("./required.luau")

        local y: utilities.Fo|o = ""
    )");
    auto document = newDocument("main.luau", source);

    auto params = lsp::DefinitionParams{};
    params.textDocument = lsp::TextDocumentIdentifier{document};
    params.position = position;

    auto result = workspace.gotoDefinition(params, nullptr);
    REQUIRE_EQ(result.size(), 1);
    CHECK_EQ(result[0].uri, required);
    CHECK_EQ(result[0].range.start, lsp::Position{2, 8});
    CHECK_EQ(result[0].range.end, lsp::Position{2, 32});
}

TEST_CASE_FIXTURE(Fixture, "cross_module_imported_type_alias_definition_after_check_without_retaining_type_graphs")
{
    auto required = newDocument("required.luau", R"(
        --!strict
        export type Foo = string

        return {}
    )");

    auto [source, position] = sourceWithMarker(R"(
        --!strict
        local utilities = require("./required.luau")

        local y: utilities.Fo|o = ""
    )");
    auto document = newDocument("main.luau", source);

    // This test explicitly expects type graphs to not be retained (i.e., the required module scope was cleared)
    // We should still be able to find the type references.
    workspace.checkSimple(workspace.fileResolver.getModuleName(document), /* cancellationToken= */ nullptr);

    auto params = lsp::DefinitionParams{};
    params.textDocument = lsp::TextDocumentIdentifier{document};
    params.position = position;

    auto result = workspace.gotoDefinition(params, nullptr);
    REQUIRE_EQ(result.size(), 1);
    CHECK_EQ(result[0].uri, required);
    CHECK_EQ(result[0].range.start, lsp::Position{2, 8});
    CHECK_EQ(result[0].range.end, lsp::Position{2, 32});
}

TEST_CASE_FIXTURE(Fixture, "cross_module_imported_type_alias_definition_after_check_without_retaining_type_graphs_goto_type_definition")
{
    auto required = newDocument("required.luau", R"(
        --!strict
        export type Foo = string

        return {}
    )");

    auto [source, position] = sourceWithMarker(R"(
        --!strict
        local utilities = require("./required.luau")

        local y: utilities.Fo|o = ""
    )");
    auto document = newDocument("main.luau", source);

    // This test explicitly expects type graphs to not be retained (i.e., the required module scope was cleared)
    // We should still be able to find the type references.
    workspace.checkSimple(workspace.fileResolver.getModuleName(document), /* cancellationToken= */ nullptr);

    auto params = lsp::TypeDefinitionParams{};
    params.textDocument = lsp::TextDocumentIdentifier{document};
    params.position = position;

    auto result = workspace.gotoTypeDefinition(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->uri, required);
    CHECK_EQ(result->range.start, lsp::Position{2, 8});
    CHECK_EQ(result->range.end, lsp::Position{2, 32});
}

TEST_CASE_FIXTURE(Fixture, "go_to_definition_of_a_named_function_returns_the_underlying_definition_and_not_the_require_stmt")
{
    auto required = newDocument("required.luau", R"(
        --!strict
        local function useFunction(x: string)
        end

        return useFunction
    )");

    auto [source, position] = sourceWithMarker(R"(
        --!strict
        local useFunction = require("./required.luau")

        local y = useFu|nction("testing")
    )");
    auto document = newDocument("main.luau", source);

    auto params = lsp::DefinitionParams{};
    params.textDocument = lsp::TextDocumentIdentifier{document};
    params.position = position;

    auto result = workspace.gotoDefinition(params, nullptr);
    REQUIRE_EQ(result.size(), 1);
    CHECK_EQ(result[0].uri, required);
    CHECK_EQ(result[0].range.start, lsp::Position{2, 23});
    CHECK_EQ(result[0].range.end, lsp::Position{2, 34});
}

TEST_CASE_FIXTURE(Fixture, "go_to_definition_of_an_anonymous_function_returns_the_underlying_definition_and_not_the_require_stmt")
{
    auto required = newDocument("required.luau", R"(
        --!strict
        return function(x: string)
        end
    )");

    auto [source, position] = sourceWithMarker(R"(
        --!strict
        local useFunction = require("./required.luau")

        local y = useFu|nction("testing")
    )");
    auto document = newDocument("main.luau", source);

    auto params = lsp::DefinitionParams{};
    params.textDocument = lsp::TextDocumentIdentifier{document};
    params.position = position;

    auto result = workspace.gotoDefinition(params, nullptr);
    REQUIRE_EQ(result.size(), 1);
    CHECK_EQ(result[0].uri, required);
    CHECK_EQ(result[0].range.start, lsp::Position{2, 15});
    CHECK_EQ(result[0].range.end, lsp::Position{2, 15});
}

TEST_CASE_FIXTURE(Fixture, "go_to_definition_works_for_a_string_require_path")
{
    auto [source, position] = sourceWithMarker(R"(
        local X = require("./te|st")
    )");
    auto document = newDocument("main.luau", source);

    auto params = lsp::DefinitionParams{};
    params.textDocument = lsp::TextDocumentIdentifier{document};
    params.position = position;

    auto result = workspace.gotoDefinition(params, nullptr);
    REQUIRE_EQ(result.size(), 1);
    CHECK_EQ(result[0].uri, workspace.rootUri.resolvePath("test.lua"));
    CHECK_EQ(result[0].range.start, lsp::Position{0, 0});
    CHECK_EQ(result[0].range.end, lsp::Position{0, 0});
}

TEST_CASE_FIXTURE(Fixture, "property_on_table_type_without_actual_definition")
{
    auto [source, position] = sourceWithMarker(R"(
        type Process = {
            spawn: (string) -> string
        }

        local process = {} :: Process
        local value = process.sp|awn()
    )");
    auto document = newDocument("main.luau", source);

    auto params = lsp::DefinitionParams{};
    params.textDocument = lsp::TextDocumentIdentifier{document};
    params.position = position;

    auto result = workspace.gotoDefinition(params, nullptr);
    REQUIRE_EQ(result.size(), 1);
    CHECK_EQ(result[0].uri, document);
    CHECK_EQ(result[0].range.start, lsp::Position{2, 12});
    CHECK_EQ(result[0].range.end, lsp::Position{2, 17});
}

TEST_CASE_FIXTURE(Fixture, "property_on_the_return_of_a_function_call")
{
    auto [source, position] = sourceWithMarker(R"(
        type Result = {
            unwrap: (Result) -> boolean
        }

        type Process = {
            spawn: (string) -> Result
        }

        local process = {} :: Process
        local value = process.spawn("test"):unwr|ap()
    )");
    auto document = newDocument("main.luau", source);

    auto params = lsp::DefinitionParams{};
    params.textDocument = lsp::TextDocumentIdentifier{document};
    params.position = position;

    auto result = workspace.gotoDefinition(params, nullptr);
    REQUIRE_EQ(result.size(), 1);
    CHECK_EQ(result[0].uri, document);
    CHECK_EQ(result[0].range.start, lsp::Position{2, 12});
    CHECK_EQ(result[0].range.end, lsp::Position{2, 18});
}

TEST_CASE_FIXTURE(Fixture, "go_to_type_definition_returns_the_table_location")
{
    auto [source, position] = sourceWithMarker(R"(
        type Process = {
            spawn: (string) -> Result
        }

        local process = {} :: Process
        local value = pr|ocess.spawn("test")
    )");
    auto document = newDocument("main.luau", source);

    auto params = lsp::TypeDefinitionParams{};
    params.textDocument = lsp::TextDocumentIdentifier{document};
    params.position = position;

    auto result = workspace.gotoTypeDefinition(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->uri, document);
    CHECK_EQ(result->range.start, lsp::Position{1, 23});
    CHECK_EQ(result->range.end, lsp::Position{3, 9});
}

TEST_CASE_FIXTURE(Fixture, "go_to_definition_respects_cancellation")
{
    auto cancellationToken = std::make_shared<Luau::FrontendCancellationToken>();
    cancellationToken->cancel();

    auto document = newDocument("a.luau", "local x = 1");
    CHECK_THROWS_AS(workspace.gotoDefinition(lsp::DefinitionParams{{{document}}}, cancellationToken), RequestCancelledException);
}

TEST_CASE_FIXTURE(Fixture, "go_to_type_definition_respects_cancellation")
{
    auto cancellationToken = std::make_shared<Luau::FrontendCancellationToken>();
    cancellationToken->cancel();

    auto document = newDocument("a.luau", "local x = 1");
    CHECK_THROWS_AS(workspace.gotoTypeDefinition(lsp::TypeDefinitionParams{{{document}}}, cancellationToken), RequestCancelledException);
}

TEST_CASE_FIXTURE(Fixture, "go_to_definition_for_property_on_union_type_with_same_definition")
{
    auto document = newDocument("main.luau", R"(
        type BaseNode<HOS> = {
            has_one_supporter: HOS,
        }

        type Node = BaseNode<true> | BaseNode<false>

        local x: Node = {} :: any
        local y = x.has_one_supporter
    )");

    auto params = lsp::DefinitionParams{};
    params.textDocument = lsp::TextDocumentIdentifier{document};
    params.position = lsp::Position{8, 20}; // x.has_one_supporter

    auto result = workspace.gotoDefinition(params, nullptr);
    REQUIRE_EQ(result.size(), 1);
    CHECK_EQ(result[0].uri, document);
    CHECK_EQ(result[0].range, lsp::Range{{2, 12}, {2, 29}});
}

TEST_CASE_FIXTURE(Fixture, "go_to_definition_for_property_on_union_type_with_different_definitions")
{
    auto document = newDocument("main.luau", R"(
        type A = {
            prop: number,
        }

        type B = {
            prop: string,
        }

        type Union = A | B

        local x: Union = {} :: any
        local y = x.prop
    )");

    auto params = lsp::DefinitionParams{};
    params.textDocument = lsp::TextDocumentIdentifier{document};
    params.position = lsp::Position{12, 20}; // x.prop

    auto result = workspace.gotoDefinition(params, nullptr);
    REQUIRE_EQ(result.size(), 2);
    CHECK_EQ(result[0].uri, document);
    CHECK_EQ(result[1].uri, document);
    CHECK_EQ(result[0].range, lsp::Range{{2, 12}, {2, 16}});
    CHECK_EQ(result[1].range, lsp::Range{{6, 12}, {6, 16}});
}

TEST_CASE_FIXTURE(Fixture, "go_to_definition_on_original_global_function_definition")
{
    auto [source, position] = sourceWithMarker(R"(
        function global|Function()
        end
    )");

    auto document = newDocument("main.luau", source);

    auto params = lsp::DefinitionParams{};
    params.textDocument = lsp::TextDocumentIdentifier{document};
    params.position = position;

    auto result = workspace.gotoDefinition(params, nullptr);
    REQUIRE_EQ(result.size(), 1);
    CHECK_EQ(result[0].uri, document);
    CHECK_EQ(result[0].range, lsp::Range{{1, 17}, {1, 31}});
}

TEST_CASE_FIXTURE(Fixture, "go_to_definition_on_original_local_function_definition")
{
    auto [source, position] = sourceWithMarker(R"(
        local function local|Function()
        end
    )");

    auto document = newDocument("main.luau", source);

    auto params = lsp::DefinitionParams{};
    params.textDocument = lsp::TextDocumentIdentifier{document};
    params.position = position;

    auto result = workspace.gotoDefinition(params, nullptr);
    REQUIRE_EQ(result.size(), 1);
    CHECK_EQ(result[0].uri, document);
    CHECK_EQ(result[0].range, lsp::Range{{1, 23}, {1, 36}});
}

TEST_CASE_FIXTURE(Fixture, "type_in_a_comment_goes_to_its_definition")
{
    auto [source, position] = sourceWithMarker(R"(
        type Foo = { x: number }
        -- Reads a `F|oo`
    )");
    auto document = newDocument("main.luau", source);

    auto params = lsp::DefinitionParams{};
    params.textDocument = lsp::TextDocumentIdentifier{document};
    params.position = position;

    auto result = workspace.gotoDefinition(params, nullptr);
    REQUIRE_EQ(result.size(), 1);
    CHECK_EQ(result[0].uri, document);
    CHECK_EQ(result[0].range.start.line, 1);
}

TEST_CASE_FIXTURE(Fixture, "type_from_a_required_module_in_a_comment_goes_to_its_definition")
{
    auto required = newDocument("required.luau", R"(
        --- Documentation of Foo
        export type Foo = { x: number }
        return {}
    )");

    auto [source, position] = sourceWithMarker(R"(
        -- Uses `Required.F|oo`
        local Required = require("./required.luau")
    )");
    auto document = newDocument("main.luau", source);

    auto params = lsp::DefinitionParams{};
    params.textDocument = lsp::TextDocumentIdentifier{document};
    params.position = position;

    auto result = workspace.gotoDefinition(params, nullptr);
    REQUIRE_EQ(result.size(), 1);
    CHECK_EQ(result[0].uri, required);
    CHECK_EQ(result[0].range.start.line, 2);
}

TEST_CASE_FIXTURE(Fixture, "unprefixed_type_from_a_required_module_in_a_comment_goes_to_its_definition")
{
    auto required = newDocument("required.luau", R"(
        --- Documentation of Foo
        export type Foo = { x: number }
        return {}
    )");

    auto [source, position] = sourceWithMarker(R"(
        -- Uses `F|oo`
        local Required = require("./required.luau")
    )");
    auto document = newDocument("main.luau", source);

    auto params = lsp::DefinitionParams{};
    params.textDocument = lsp::TextDocumentIdentifier{document};
    params.position = position;

    auto result = workspace.gotoDefinition(params, nullptr);
    REQUIRE_EQ(result.size(), 1);
    CHECK_EQ(result[0].uri, required);
}

TEST_CASE_FIXTURE(Fixture, "ordinary_words_in_a_comment_have_no_definition")
{
    auto [source, position] = sourceWithMarker(R"(
        type Foo = { x: number }
        -- Reads a F|oo
    )");
    auto document = newDocument("main.luau", source);

    auto params = lsp::DefinitionParams{};
    params.textDocument = lsp::TextDocumentIdentifier{document};
    params.position = position;

    auto result = workspace.gotoDefinition(params, nullptr);
    CHECK(result.empty());
}

TEST_CASE_FIXTURE(Fixture, "variable_in_a_comment_goes_to_its_definition")
{
    auto [source, position] = sourceWithMarker(R"(
        local PREFIX = "a"
        -- Starts with `PRE|FIX`
    )");
    auto document = newDocument("main.luau", source);

    auto params = lsp::DefinitionParams{};
    params.textDocument = lsp::TextDocumentIdentifier{document};
    params.position = position;

    auto result = workspace.gotoDefinition(params, nullptr);
    REQUIRE_EQ(result.size(), 1);
    CHECK_EQ(result[0].uri, document);
    CHECK_EQ(result[0].range.start.line, 1);
}

TEST_CASE_FIXTURE(Fixture, "member_of_a_required_module_in_a_comment_goes_to_its_definition")
{
    auto required = newDocument("required.luau", R"(
        local Required = {}
        --- Documentation of run
        function Required.run(x: number): string
            return tostring(x)
        end
        return Required
    )");

    auto [source, position] = sourceWithMarker(R"(
        local Required = require("./required.luau")
        -- See `Required.r|un`
    )");
    auto document = newDocument("main.luau", source);

    auto params = lsp::DefinitionParams{};
    params.textDocument = lsp::TextDocumentIdentifier{document};
    params.position = position;

    auto result = workspace.gotoDefinition(params, nullptr);
    REQUIRE_EQ(result.size(), 1);
    CHECK_EQ(result[0].uri, required);
    CHECK_EQ(result[0].range.start.line, 3);
}

TEST_CASE_FIXTURE(Fixture, "go_to_definition_of_a_standard_library_function_error")
{
    auto [source, marker] = sourceWithMarker(R"(
        er|ror("message")
    )");
    auto uri = newDocument("main.luau", source);

    lsp::DefinitionParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = marker;

    auto result = workspace.gotoDefinition(params, nullptr);
    REQUIRE_EQ(result.size(), 1);
    CHECK_EQ(result[0].uri, getStandardLibraryUri());
    CHECK(workspace.isDefinitionFile(result[0].uri));

    auto text = Luau::FileUtils::readFile(result[0].uri.fsPath());
    REQUIRE(text);
    auto lines = Luau::split(*text, '\n');
    auto line = std::string(lines[result[0].range.start.line]);
    CAPTURE(line);
    CHECK_EQ(line.find("declare function error<T>(message: T, level: number?): never"), 0);
    CHECK_EQ(line.substr(result[0].range.start.character, result[0].range.end.character - result[0].range.start.character), "error");
}

TEST_CASE_FIXTURE(Fixture, "names_inside_the_standard_library_file_can_be_looked_up")
{
    auto uri = newDocument("main.luau", "local x = math.floor(1.5)");
    auto opened = workspace.gotoDefinition(lsp::DefinitionParams{lsp::TextDocumentIdentifier{uri}, lsp::Position{0, 16}}, nullptr);
    REQUIRE_EQ(opened.size(), 1);
    auto text = Luau::FileUtils::readFile(getStandardLibraryUri().fsPath());
    REQUIRE(text);
    std::vector<std::string> lines;
    for (auto line : Luau::split(*text, '\n'))
        lines.emplace_back(line);

    // Looks up the first `name` in the first line that starts with `start`
    auto check = [&](const std::string& start, const std::string& name, const std::string& declaration, const std::string& description)
    {
        CAPTURE(start);
        CAPTURE(name);
        auto line = std::find_if(lines.begin(), lines.end(),
            [&](const auto& candidate)
            {
                return candidate.rfind(start, 0) == 0;
            });
        REQUIRE(line != lines.end());
        lsp::TextDocumentIdentifier document{getStandardLibraryUri()};
        lsp::Position position{static_cast<size_t>(line - lines.begin()), line->find(name) + 1};

        auto hover = workspace.hover(lsp::HoverParams{document, position}, nullptr);
        REQUIRE(hover);
        CHECK_EQ(hover->contents.value.find("```luau\n" + declaration), 0);
        CHECK(hover->contents.value.find(description) != std::string::npos);

        auto definition = workspace.gotoDefinition(lsp::DefinitionParams{document, position}, nullptr);
        REQUIRE_EQ(definition.size(), 1);
        CHECK(lines.at(definition[0].range.start.line).find(declaration) != std::string::npos);
    };
    check("type string", "string", "type string", "Text, or any other");
    check("\tfloor: ", "floor", "floor: ", "");
    check("\tfloor: ", "number", "type number", "64-bit floating-point");
    check("declare math", "math", "declare math", "");
    check("--- A 64-bit floating-point number", "math", "declare math", "");

    // The file may have been written by a project with other documentation
    for (size_t i = 0; i < 5; ++i)
        lines.insert(lines.begin(), "-- Another line");
    std::string shifted;
    for (const auto& line : lines)
        shifted += line + "\n";
    std::ofstream(std::filesystem::u8path(getStandardLibraryUri().fsPath()), std::ios::binary) << shifted;
    lsp::Position floor{static_cast<size_t>(std::find_if(lines.begin(), lines.end(),
                                                [](const auto& line)
                                                {
                                                    return line.rfind("\tfloor: ", 0) == 0;
                                                }) -
                                            lines.begin()),
        2};
    auto hover = workspace.hover(lsp::HoverParams{lsp::TextDocumentIdentifier{getStandardLibraryUri()}, floor}, nullptr);
    REQUIRE(hover);
    CHECK_EQ(hover->contents.value.find("```luau\nfloor: "), 0);

    lsp::Position prose{static_cast<size_t>(std::find(lines.begin(), lines.end(), "type string") - lines.begin() - 1), 5};
    CHECK_FALSE(workspace.hover(lsp::HoverParams{lsp::TextDocumentIdentifier{getStandardLibraryUri()}, prose}, nullptr));
}

TEST_CASE_FIXTURE(Fixture, "go_to_definition_of_a_standard_library_member_floor")
{
    auto [source, marker] = sourceWithMarker(R"(
        print(math.fl|oor(1.5))
    )");
    auto uri = newDocument("main.luau", source);

    lsp::DefinitionParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = marker;

    auto result = workspace.gotoDefinition(params, nullptr);
    REQUIRE_EQ(result.size(), 1);
    CHECK_EQ(result[0].uri, getStandardLibraryUri());
    CHECK(workspace.isDefinitionFile(result[0].uri));

    auto text = Luau::FileUtils::readFile(result[0].uri.fsPath());
    REQUIRE(text);
    auto lines = Luau::split(*text, '\n');
    auto line = std::string(lines[result[0].range.start.line]);
    CAPTURE(line);
    CHECK_EQ(line.find("\tfloor: "), 0);
    CHECK_EQ(line.substr(result[0].range.start.character, result[0].range.end.character - result[0].range.start.character), "floor");
}

TEST_CASE_FIXTURE(Fixture, "go_to_definition_of_a_string_method_format")
{
    auto [source, marker] = sourceWithMarker(R"(
        local message = "a %s"
        print(message:for|mat("b"))
    )");
    auto uri = newDocument("main.luau", source);

    lsp::DefinitionParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = marker;

    auto result = workspace.gotoDefinition(params, nullptr);
    REQUIRE_EQ(result.size(), 1);
    CHECK_EQ(result[0].uri, getStandardLibraryUri());
    CHECK(workspace.isDefinitionFile(result[0].uri));

    auto text = Luau::FileUtils::readFile(result[0].uri.fsPath());
    REQUIRE(text);
    auto lines = Luau::split(*text, '\n');
    auto line = std::string(lines[result[0].range.start.line]);
    CAPTURE(line);
    CHECK_EQ(line.find("\tformat: "), 0);
    CHECK_EQ(line.substr(result[0].range.start.character, result[0].range.end.character - result[0].range.start.character), "format");
}

TEST_CASE_FIXTURE(Fixture, "go_to_definition_in_a_comment_of_a_standard_library_member_floor")
{
    auto [source, marker] = sourceWithMarker(R"(
        -- See `math.fl|oor`
        local x = 1
    )");
    auto uri = newDocument("main.luau", source);

    lsp::DefinitionParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = marker;

    auto result = workspace.gotoDefinition(params, nullptr);
    REQUIRE_EQ(result.size(), 1);
    CHECK_EQ(result[0].uri, getStandardLibraryUri());
    CHECK(workspace.isDefinitionFile(result[0].uri));

    auto text = Luau::FileUtils::readFile(result[0].uri.fsPath());
    REQUIRE(text);
    auto lines = Luau::split(*text, '\n');
    auto line = std::string(lines[result[0].range.start.line]);
    CAPTURE(line);
    CHECK_EQ(line.find("\tfloor: "), 0);
    CHECK_EQ(line.substr(result[0].range.start.character, result[0].range.end.character - result[0].range.start.character), "floor");
}

TEST_CASE_FIXTURE(Fixture, "path_of_a_script_in_a_comment_opens_the_script")
{
    // The folder above the workspace has a file that must not be found
    workspace.rootUri = Uri::file(tempDir.path()).resolvePath("open");
    tempDir.write_child("outside.luau", "");
    for (auto file :
        {"open/mod/define/define.luau", "open/mod/server/player.luau", "open/mod/player.luau", "open/top.luau", "open/mod/server/names.luau"})
        tempDir.write_child(file, "return {}\n");

    auto go = [&](const std::string& path, const std::string& document = "mod/server/server.luau")
    {
        auto uri = newDocument(document, "");
        updateDocument(uri, "-- See `" + path + "`.\nlocal names = { luau = 1 }\nreturn names\n");
        lsp::DefinitionParams params;
        params.textDocument = lsp::TextDocumentIdentifier{uri};
        params.position = lsp::Position{0, 9};
        return workspace.gotoDefinition(params, nullptr);
    };
    auto check = [&](const std::string& path, const std::string& expected)
    {
        CAPTURE(path);
        auto result = go(path);
        REQUIRE_EQ(result.size(), 1);
        CHECK_EQ(result[0].uri, workspace.rootUri.resolvePath(expected));
        CHECK_EQ(result[0].range, lsp::Range{{0, 0}, {0, 0}});
    };

    check("./define/define.luau", "mod/define/define.luau");
    check("./../define/define.luau", "mod/define/define.luau");
    check("./player.luau", "mod/server/player.luau");
    check("./mod/player.luau", "mod/player.luau");
    check("./top.luau", "top.luau");

    CHECK(go("./missing.luau").empty());
    CHECK(go("./define.luau").empty());
    CHECK(go("./outside.luau").empty());
    CHECK(go("./../../../outside.luau").empty());
    CHECK(go("./" + Uri::file(tempDir.path()).resolvePath("outside.luau").path).empty());
    // A file that isn't in the workspace only finds those next to it or below
    CHECK_EQ(go("./outside.luau", "../main.luau").size(), 1);
    CHECK(go("./../outside.luau", "../other/main.luau").empty());

    // Without the start of a path, it can only be a name
    CHECK(go("player.luau").empty());
    CHECK(go("define/define.luau").empty());
    CHECK(go("../define/define.luau").empty());
    auto result = go("names.luau");
    REQUIRE_EQ(result.size(), 1);
    CHECK_EQ(result[0].uri, workspace.rootUri.resolvePath("mod/server/server.luau"));
}

TEST_SUITE_END();

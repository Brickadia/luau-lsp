#include "doctest.h"
#include "Fixture.h"
#include "LSP/DocumentationParser.hpp"

TEST_SUITE_BEGIN("Hover");

TEST_CASE_FIXTURE(Fixture, "show_string_length_on_hover")
{
    auto source = R"(
        local x = "this is a string"
    )";

    auto uri = newDocument("foo.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = lsp::Position{1, 18};

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "string (16 bytes)"));
}

TEST_CASE_FIXTURE(Fixture, "hover_shows_const_for_a_const_local")
{
    auto source = R"(
        const x = 5
        local y = x
    )";

    auto uri = newDocument("foo.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};

    // The declaration
    params.position = lsp::Position{1, 14};
    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "const x: number"));

    // A use of the binding
    params.position = lsp::Position{2, 18};
    result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "const x: number"));
}

TEST_CASE_FIXTURE(Fixture, "hover_shows_local_for_a_non_const_local")
{
    auto source = R"(
        local x = 5
    )";

    auto uri = newDocument("foo.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = lsp::Position{1, 14};

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "local x: number"));
}

TEST_CASE_FIXTURE(Fixture, "show_string_utf8_characters_on_hover")
{
    auto source = R"(
        local x = "this is an emoji: 😁"
    )";

    auto uri = newDocument("foo.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = lsp::Position{1, 18};

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "string (22 bytes, 19 characters)"));
}

TEST_CASE_FIXTURE(Fixture, "basic_type_alias_declaration")
{
    auto source = R"(
        type Identity = string
    )";

    auto uri = newDocument("foo.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = lsp::Position{1, 18};

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "type Identity = string"));
}

TEST_CASE_FIXTURE(Fixture, "type_alias_declaration_with_single_generic")
{
    auto source = R"(
        type Identity<T> = T
    )";

    auto uri = newDocument("foo.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = lsp::Position{1, 18};

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "type Identity<T> = T"));
}

TEST_CASE_FIXTURE(Fixture, "type_alias_declaration_with_generic_default_value")
{
    auto source = R"(
        type Identity<T = string> = T
    )";

    auto uri = newDocument("foo.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = lsp::Position{1, 18};

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "type Identity<T = string> = T"));
}

TEST_CASE_FIXTURE(Fixture, "type_alias_declaration_with_multiple_generics")
{
    auto source = R"(
        type Identity<T, U = string> = T
    )";

    auto uri = newDocument("foo.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = lsp::Position{1, 18};

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "type Identity<T, U = string> = T"));
}

TEST_CASE_FIXTURE(Fixture, "type_alias_declaration_generic_type_pack")
{
    auto source = R"(
        type Identity<T...> = (any) -> T...
    )";

    auto uri = newDocument("foo.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = lsp::Position{1, 18};

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "type Identity<T...> = (any) -> (T...)"));
}

TEST_CASE_FIXTURE(Fixture, "type_alias_declaration_generic_type_pack_with_default")
{
    auto source = R"(
        type Identity<T... = ...string> = (any) -> T...
    )";

    auto uri = newDocument("foo.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = lsp::Position{1, 18};

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "type Identity<T... = ...string> = (any) -> (T...)"));
}

TEST_CASE_FIXTURE(Fixture, "complex_type_alias_declaration_with_generics")
{
    auto source = R"(
        type Identity<T, U = number, V... = ...string> = (T, U) -> V...
    )";

    auto uri = newDocument("foo.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = lsp::Position{1, 18};

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "type Identity<T, U = number, V... = ...string> = (T, U) -> (V...)"));
}

TEST_CASE_FIXTURE(Fixture, "includes_documentation_for_a_type_table")
{
    auto source = R"(
        --- This is documentation for Foo
        type Foo = {
        }
    )";

    auto uri = newDocument("foo.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = lsp::Position{2, 14};

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "type Foo = {  }") + kDocumentationBreaker + "This is documentation for Foo\n");
}

TEST_CASE_FIXTURE(Fixture, "includes_documentation_for_a_type_table_when_hovering_over_variable_with_type")
{
    auto source = R"(
        --- This is documentation for Foo
        type Foo = {
        }
        local x: Foo = nil
    )";

    auto uri = newDocument("foo.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = lsp::Position{4, 14};

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "local x: Foo") + kDocumentationBreaker + "This is documentation for Foo\n");
}

TEST_CASE_FIXTURE(Fixture, "hover_names_the_type_of_a_value_and_a_declaration_shows_its_own_fields")
{
    auto source = R"(
        type Inner = { a: number, b: string }
        type Outer = { inner: Inner, list: { Inner }, maybe: Inner? }
        local x: Outer = nil
        local y: Outer? = nil
    )";

    auto uri = newDocument("foo.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = lsp::Position{3, 14};

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "local x: Outer"));

    params.position = lsp::Position{4, 14};
    result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "local y: Outer?"));

    params.position = lsp::Position{3, 18};
    result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "type Outer = {\n    inner: Inner,\n    list: {Inner},\n    maybe: Inner?\n}"));
}

TEST_CASE_FIXTURE(Fixture, "hover_on_a_table_literal_shows_the_fields_it_may_set")
{
    auto source = R"(
        type Inner = { a: number?, b: string? }
        --- An outer thing
        type Outer = { inner: Inner?, list: { Inner }?, name: string? }
        local x: Outer = {
            name = "x",
            inner = { a = 1 },
        }
    )";

    auto uri = newDocument("foo.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = lsp::Position{4, 25};

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(
        result->contents.value,
        codeBlock("luau", "type Outer = {\n    inner: Inner?,\n    list: {Inner}?,\n    name: string?\n}") + kDocumentationBreaker + "An outer thing\n"
    );

    params.position = lsp::Position{6, 20};
    result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "type Inner = {\n    a: number?,\n    b: string?\n}"));
}

TEST_CASE_FIXTURE(Fixture, "hover_on_a_table_key_shows_the_fields_of_the_table_the_field_takes")
{
    auto source = R"(
        type Inner = { a: number?, b: string? }
        type Outer = {
            --- The inner ones
            list: { Inner }?,
            name: string?,
        }
        local x: Outer = {
            name = "x",
            list = {},
        }
    )";

    auto uri = newDocument("foo.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = lsp::Position{9, 13};

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(
        result->contents.value,
        codeBlock("luau", "list: {Inner}?") + kDocumentationBreaker + "The inner ones\n" + kDocumentationBreaker +
            codeBlock("luau", "type Inner = {\n    a: number?,\n    b: string?\n}")
    );

    params.position = lsp::Position{8, 13};
    result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "name: string?"));
}

TEST_CASE_FIXTURE(Fixture, "hover_on_a_table_literal_picks_the_expected_table_its_constants_name")
{
    auto source = R"(
        type Wheel = { type: "Wheel", radius: number? }
        type Wing = { type: "Wing", span: number? }
        type Holder = { part: (Wheel | Wing)? }
        local x: Holder = {
            part = { type = "Wing", span = 2 },
        }
    )";

    auto uri = newDocument("foo.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = lsp::Position{5, 19};

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "type Wing = {\n    type: \"Wing\",\n    span: number?\n}"));

    params.position = lsp::Position{5, 38};
    result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "span: number?"));
}

TEST_CASE_FIXTURE(Fixture, "hover_on_a_field_of_a_global_names_its_type_and_shows_the_field_documentation")
{
    loadDefinition("@test", R"(
        export type ThingDef = { size: number? }
        export type Kind<T, Id> = {
            define: (id: string, def: T) -> Id,
            all: () -> () -> (Id, T),
        }
        declare Things: {
            --- A thing to define
            Thing: Kind<ThingDef, string>,
        }
    )");

    auto uri = newDocument("foo.luau", "local kind = Things.Thing\n");

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = lsp::Position{0, 22};

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "Kind<ThingDef, string>") + kDocumentationBreaker + "A thing to define\n");
}
TEST_CASE_FIXTURE(Fixture, "hover_inside_a_definition_passed_to_a_function_shows_the_fields_at_every_depth")
{
    loadDefinition("@test", R"(
        export type FiringDef = { type: "Firing", shots: number? }
        export type ReloadingDef = { type: "Reloading", amount: number? }
        export type BehaviorDef = FiringDef | ReloadingDef
        export type StateDef = {
            --- What the state does
            behavior: BehaviorDef?,
            name: string?,
        }
        export type MachineDef = {
            --- The states
            states: { StateDef }?,
        }
        export type Kind<T, Id> = {
            define: (id: string, def: T) -> Id,
        }
        declare Things: {
            Machine: Kind<MachineDef, string>,
        }
    )");

    auto source = R"(
        Things.Machine.define("a", {
            states = {
                {
                    name = "Main",
                    behavior = { type = "Reloading", amount = 1 },
                },
            },
        })
    )";

    auto uri = newDocument("foo.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};

    // The definition's opening brace.
    params.position = lsp::Position{1, 35};
    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "type MachineDef = {\n    states: {StateDef}?\n}"));

    // The states key.
    params.position = lsp::Position{2, 14};
    result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(
        result->contents.value,
        codeBlock("luau", "states: {StateDef}?") + kDocumentationBreaker + "The states\n" + kDocumentationBreaker +
            codeBlock("luau", "type StateDef = {\n    behavior: BehaviorDef?,\n    name: string?\n}")
    );

    // The opening brace of the states list.
    params.position = lsp::Position{2, 21};
    result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(
        result->contents.value,
        codeBlock("luau", "{StateDef}") + kDocumentationBreaker + "The states\n" + kDocumentationBreaker +
            codeBlock("luau", "type StateDef = {\n    behavior: BehaviorDef?,\n    name: string?\n}")
    );

    // The opening brace of one state.
    params.position = lsp::Position{3, 16};
    result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "type StateDef = {\n    behavior: BehaviorDef?,\n    name: string?\n}"));

    // The opening brace of its behavior, and a key in it.
    params.position = lsp::Position{5, 31};
    result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "type ReloadingDef = {\n    type: \"Reloading\",\n    amount: number?\n}"));

    params.position = lsp::Position{5, 54};
    result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "amount: number?"));
}
TEST_CASE_FIXTURE(Fixture, "hover_on_a_table_key_shows_the_alias_its_field_was_declared_with")
{
    loadDefinition("@test", R"(
        declare extern type Texture with
        end
        export type AssetId<T> = string
        export type ThingDef = {
            --- The icon
            icon: AssetId<Texture>?,
            name: string?,
        }
        export type Kind<T> = {
            define: (id: AssetId<T>, def: T) -> T,
        }
        declare Things: {
            Thing: Kind<ThingDef>,
        }
    )");

    auto source = R"(
        Things.Thing.define("a", {
            icon = "base:icon",
            name = "x",
        })
    )";

    auto uri = newDocument("foo.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};

    // Luau reduces the alias to string, so the field shows what its definition spells.
    params.position = lsp::Position{2, 13};
    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "icon: AssetId<Texture>?") + kDocumentationBreaker + "The icon\n");

    params.position = lsp::Position{3, 13};
    result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "name: string?"));
}
TEST_CASE_FIXTURE(Fixture, "hover_preserves_aliases_inside_tables_arrays_unions_locals_and_functions")
{
    loadDefinition("@test", R"(
        declare extern type Texture with
        end
        export type AssetId<T> = string
        export type ByteColor = string | { r: number?, g: number?, b: number?, a: number? }
        export type Mode = "Fast" | "Slow"
        export type BehaviorFire = {
            type: "Fire",
            overrideProjectile: AssetId<Projectile>?,
            mode: Mode?,
        }
        export type Behavior = BehaviorFire | { type: "Idle" }
        export type Explosion = {
            projectile: AssetId<Projectile>?,
        }
        export type Projectile = {
            impactExplosion: AssetId<Explosion>?,
            colors: { ByteColor }?,
            icons: { AssetId<Texture> }?,
            behaviors: { Behavior }?,
        }
        export type Kind<T> = {
            define: (id: AssetId<T>, def: T) -> T,
        }
        declare Content: {
            Projectile: Kind<Projectile>,
            Explosion: Kind<Explosion>,
        }
    )");

    auto source = R"(
        local p = Content.Projectile.define("a", {
            impactExplosion = "b",
            colors = { "ff0000" },
            icons = { "tex" },
            behaviors = { { type = "Fire", overrideProjectile = "p" } },
        })
        local ex = p.impactExplosion
        local c: ByteColor = "ff0000"
        local id: AssetId<Projectile> = "p"
        local fn = Content.Projectile.define
    )";

    auto uri = newDocument("foo.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};

    // Table literal of BehaviorFire keeps AssetId<Projectile>? and Mode? unexpanded.
    params.position = lsp::Position{5, 27};
    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(
        result->contents.value,
        codeBlock("luau", "type BehaviorFire = {\n    type: \"Fire\",\n    overrideProjectile: AssetId<Projectile>?,\n    mode: Mode?\n}")
    );

    // Table literal of Projectile keeps AssetId<Explosion>?, {ByteColor}?, {AssetId<Texture>}?, {Behavior}? without cycling.
    params.position = lsp::Position{1, 49};
    result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(
        result->contents.value,
        codeBlock("luau", "type Projectile = {\n    impactExplosion: AssetId<Explosion>?,\n    colors: {ByteColor}?,\n    icons: {AssetId<Texture>}?,\n    behaviors: {Behavior}?\n}")
    );

    // Table keys keep union and array aliases.
    params.position = lsp::Position{3, 14};
    result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "colors: {ByteColor}?"));

    params.position = lsp::Position{4, 14};
    result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "icons: {AssetId<Texture>}?"));

    // Dot-indexed property keeps AssetId<Explosion>?.
    params.position = lsp::Position{7, 24};
    result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "AssetId<Explosion>?"));

    // Locals keep ByteColor and AssetId<Projectile>.
    params.position = lsp::Position{8, 14};
    result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "local c: ByteColor"));

    params.position = lsp::Position{9, 14};
    result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "local id: AssetId<Projectile>"));

    // Function signature keeps instantiated AssetId<Projectile>.
    params.position = lsp::Position{10, 40};
    result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "function Kind.define(id: AssetId<Projectile>, def: Projectile): Projectile"));
}
TEST_CASE_FIXTURE(Fixture, "hover_on_a_list_literal_shows_the_list_it_is_expected_to_be")
{
    auto source = R"(
        type Inner = { a: number?, b: string? }
        type Outer = { list: { Inner }?, inputs: { "Fire" | "Reload" }? }
        local x: Outer = {
            list = {
                { a = 1 },
                { b = "x" },
            },
            inputs = { "Fire" },
        }
        local function first<T>(items: { T }): T
            return items[1]
        end
        local y = first({ 1, 2 })
    )";

    auto uri = newDocument("foo.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};

    // Elements of different shapes are still one list of the declared type.
    params.position = lsp::Position{4, 19};
    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(
        result->contents.value,
        codeBlock("luau", "{Inner}") + kDocumentationBreaker + codeBlock("luau", "type Inner = {\n    a: number?,\n    b: string?\n}")
    );

    params.position = lsp::Position{8, 21};
    result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "{\"Fire\" | \"Reload\"}"));

    // A generic parameter says nothing about the list, so it shows what it holds.
    params.position = lsp::Position{13, 24};
    result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "{number}"));
}
TEST_CASE_FIXTURE(Fixture, "hover_wraps_alternatives_only_when_they_are_long_and_indents_them")
{
    auto source = R"(
        type BehaviorNumberOneDef = { a: number }
        type BehaviorNumberTwoDef = { b: number }
        type BehaviorNumberThreeDef = { c: number }
        type BehaviorNumberFourDef = { d: number }
        type BehaviorNumberFiveDef = { e: number }
        type BehaviorNumberSixDef = { f: number }
        type Holder = {
            part: (BehaviorNumberOneDef | BehaviorNumberTwoDef | BehaviorNumberThreeDef | BehaviorNumberFourDef | BehaviorNumberFiveDef | BehaviorNumberSixDef)?,
            bare: BehaviorNumberOneDef | BehaviorNumberTwoDef | BehaviorNumberThreeDef | BehaviorNumberFourDef | BehaviorNumberFiveDef | BehaviorNumberSixDef,
            op: ("<" | "<=" | "==" | ">" | ">=" | "~=")?,
        }
    )";

    auto uri = newDocument("foo.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = lsp::Position{7, 15};

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(
        result->contents.value,
        codeBlock(
            "luau",
            "type Holder = {\n"
            "    part: (\n"
            "        BehaviorNumberFiveDef\n"
            "        | BehaviorNumberFourDef\n"
            "        | BehaviorNumberOneDef\n"
            "        | BehaviorNumberSixDef\n"
            "        | BehaviorNumberThreeDef\n"
            "        | BehaviorNumberTwoDef\n"
            "    )?,\n"
            "    bare: BehaviorNumberFiveDef\n"
            "        | BehaviorNumberFourDef\n"
            "        | BehaviorNumberOneDef\n"
            "        | BehaviorNumberSixDef\n"
            "        | BehaviorNumberThreeDef\n"
            "        | BehaviorNumberTwoDef,\n"
            "    op: (\"<\" | \"<=\" | \"==\" | \">\" | \">=\" | \"~=\")?\n"
            "}"
        )
    );
}
TEST_CASE_FIXTURE(Fixture, "hover_never_truncates_a_type")
{
    std::string source = "local x = {\n";

    for (int i = 0; i < 80; ++i)
        source += "    someRatherLongFieldName" + std::to_string(i) + " = " + std::to_string(i) + ",\n";

    source += "}\n";

    auto uri = newDocument("foo.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = lsp::Position{0, 6};

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK(result->contents.value.find("TRUNCATED") == std::string::npos);
    CHECK(result->contents.value.find("someRatherLongFieldName79") != std::string::npos);
}
TEST_CASE_FIXTURE(Fixture, "includes_documentation_for_a_member_of_a_type_table")
{
    auto source = R"(
        --- This is documentation for Foo
        type Foo = {
            --- This is a member bar
            bar: string,
        }
    )";

    auto uri = newDocument("foo.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = lsp::Position{4, 13};

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "string") + kDocumentationBreaker + "This is a member bar\n");
}

TEST_CASE_FIXTURE(Fixture, "includes_documentation_for_a_member_of_a_type_table_when_hovering_over_property")
{
    auto source = R"(
        --- This is documentation for Foo
        type Foo = {
            --- This is a member bar
            bar: string,
        }
        local x: Foo
        local y = x.bar
    )";

    auto uri = newDocument("foo.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = lsp::Position{7, 21};

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "string") + kDocumentationBreaker + "This is a member bar\n");
}

TEST_CASE_FIXTURE(Fixture, "includes_documentation_for_a_member_of_an_intersected_type_table_when_hovering_over_property")
{
    auto source = R"(
        type A = {
            --- Example sick number
            Hello: number
        }

        type B = {
            --- Example sick string
            Heya: string
        } & A

        local item: B = nil
        print(item.Heya)
    )";

    auto uri = newDocument("foo.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = lsp::Position{12, 21};

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "string") + kDocumentationBreaker + "Example sick string\n");
}

TEST_CASE_FIXTURE(Fixture, "includes_documentation_for_a_function")
{
    auto source = R"(
        --- This is documentation for Foo
        function foo()
        end
    )";

    auto uri = newDocument("foo.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = lsp::Position{2, 18};

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "function foo(): ()") + kDocumentationBreaker + "This is documentation for Foo\n");
}

TEST_CASE_FIXTURE(Fixture, "includes_documentation_for_a_function_call")
{
    auto source = R"(
        --- This is documentation for Foo
        function foo()
        end
        foo()
    )";

    auto uri = newDocument("foo.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = lsp::Position{4, 9};

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "function foo(): ()") + kDocumentationBreaker + "This is documentation for Foo\n");
}

TEST_CASE_FIXTURE(Fixture, "includes_documentation_for_type_alias_declarations")
{
    auto source = R"(
        --- The metre (or meter in [US spelling]; symbol: m) is the [base unit] of [length]
        --- in the [International System of Units] (SI)
        export type Meters = number
    )";

    auto uri = newDocument("meters.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = lsp::Position{3, 21};

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "type Meters = number") + kDocumentationBreaker +
                                         "The metre (or meter in [US spelling]; symbol: m) is the [base unit] of [length]\n" +
                                         "in the [International System of Units] (SI)\n");
}

TEST_CASE_FIXTURE(Fixture, "includes_documentation_for_type_alias_declarations_of_intersected_tables")
{
    auto source = R"(
        type Foo = {
            foo: "Foo",
        }

        type Bar = {
            bar: "Bar",
        }

        --- The terms foobar (/ˈfuːbɑːr/), foo, bar, baz, qux, quux, and others are used as
        --- metasyntactic variables and placeholder names in computer programming or computer-related documentation
        export type Foobar = Foo & Bar
    )";

    auto uri = newDocument("meters.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = lsp::Position{11, 21};

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "type Foobar = Bar & Foo") + kDocumentationBreaker +
                                         "The terms foobar (/ˈfuːbɑːr/), foo, bar, baz, qux, quux, and others are used as\n" +
                                         "metasyntactic variables and placeholder names in computer programming or computer-related documentation\n");
}

TEST_CASE_FIXTURE(Fixture, "includes_documentation_for_type_references")
{
    auto source = R"(
        type Foo = {
            foo: "Foo",
        }

        type Bar = {
            bar: "Bar",
        }

        --- This is the intersection of two types
        export type Foobar = Foo & Bar

        function consumer(value: Foobar)
        end
    )";

    auto uri = newDocument("meters.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = lsp::Position{12, 36};

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "type Foobar = Bar & Foo") + kDocumentationBreaker +
                                         "This is the intersection of two types\n");
}

TEST_CASE_FIXTURE(Fixture, "includes_documentation_for_external_type_references")
{
    auto source = newDocument("types.luau", R"(
        --- This is a type
        export type Value = string
    )");

    auto uri = newDocument("source.luau", R"(
        local Types = require("types.luau")

        local x: Types.Value
    )");

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = lsp::Position{3, 25};

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "type Types.Value = string") + kDocumentationBreaker + "This is a type\n");
}

TEST_CASE_FIXTURE(Fixture, "show_type_of_global_variable")
{
    auto source = R"(
        print(DocumentedGlobalVariable)
    )";

    auto uri = newDocument("foo.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = lsp::Position{1, 23};

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "type DocumentedGlobalVariable = number"));
}

TEST_CASE_FIXTURE(Fixture, "hover_on_a_called_extern_type_shows_its_call_signature")
{
    loadDefinition("@test", R"(
        declare extern type Vec with
            x: number
        end
        declare extern type VecConstructor with
            --- Creates a Vec.
            function __call(self, x: number?, y: number?): Vec
            read zero: Vec
        end
        declare Vec: VecConstructor
    )");

    auto uri = newDocument("foo.luau", "local v = Vec(1, 2)\nlocal z = Vec.zero\n");

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = lsp::Position{0, 11};

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "function Vec(x: number?, y: number?): Vec") + kDocumentationBreaker + "Creates a Vec.\n");

    params.position = lsp::Position{1, 11};
    result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "type Vec = VecConstructor"));
}

TEST_CASE_FIXTURE(Fixture, "includes_documentation_for_a_global_type_table_from_definitions_file")
{
    auto source = R"(
        local x: DocumentedTable = nil
    )";

    auto uri = newDocument("foo.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = lsp::Position{1, 24};

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "type DocumentedTable = {\n"
                                                       "    member1: string\n"
                                                       "}") +
                                         kDocumentationBreaker + "This is a documented table\n");
}

TEST_CASE_FIXTURE(Fixture, "includes_documentation_for_a_global_type_table_from_definitions_file_when_hovering_over_variable_with_type")
{
    auto source = R"(
        local x: DocumentedTable = nil
    )";

    auto uri = newDocument("foo.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = lsp::Position{1, 14};

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "local x: DocumentedTable") +
                                         kDocumentationBreaker + "This is a documented table\n");
}

TEST_CASE_FIXTURE(Fixture, "includes_documentation_for_a_global_type_table_from_definitions_file_when_hovering_over_property")
{
    auto source = R"(
        local x: DocumentedTable = nil
        local y = x.member1
    )";

    auto uri = newDocument("foo.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = lsp::Position{2, 23};

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "string") + kDocumentationBreaker + "This is documented member1 of the table\n");
}

TEST_CASE_FIXTURE(Fixture, "includes_documentation_for_a_global_function_call_from_definitions_file")
{
    auto source = R"(
        DocumentedGlobalFunction()
    )";

    auto uri = newDocument("foo.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = lsp::Position{1, 20};

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value,
        codeBlock("luau", "function DocumentedGlobalFunction(): number") + kDocumentationBreaker + "This is a documented global function\n");
}

TEST_CASE_FIXTURE(Fixture, "includes_documentation_when_hovering_over_class_type_from_definitions_file")
{
    auto source = R"(
        local x: DocumentedClass
    )";

    auto uri = newDocument("foo.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = lsp::Position{1, 23};

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "type DocumentedClass") + kDocumentationBreaker + "This is a documented class\n");
}

TEST_CASE_FIXTURE(Fixture, "includes_documentation_when_hovering_over_variable_with_class_type")
{
    auto source = R"(
        local x: DocumentedClass
    )";

    auto uri = newDocument("foo.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = lsp::Position{1, 14};

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "local x: DocumentedClass") + kDocumentationBreaker + "This is a documented class\n");
}

TEST_CASE_FIXTURE(Fixture, "includes_documentation_when_hovering_over_class_type_property")
{
    auto source = R"(
        local x: DocumentedClass
        local y = x.member1
    )";

    auto uri = newDocument("foo.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = lsp::Position{2, 23};

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "string") + kDocumentationBreaker + "This is a documented member1 of the class\n");
}

TEST_CASE_FIXTURE(Fixture, "includes_documentation_when_hovering_over_class_type_method_call")
{
    auto source = R"(
        local x: DocumentedClass
        local y = x:function1()
    )";

    auto uri = newDocument("foo.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = lsp::Position{2, 23};

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value,
        codeBlock("luau", "function DocumentedClass:function1(): number") + kDocumentationBreaker + "This is a documented function1 of the class\n");
}

// TEST_CASE_FIXTURE(Fixture, "includes_documentation_when_hovering_over_global_variable_from_definitions_file")
//{
//     auto source = R"(
//          print(DocumentedGlobalVariable)
//      )";
//
//     auto uri = newDocument("foo.luau", source);
//
//     lsp::HoverParams params;
//     params.textDocument = lsp::TextDocumentIdentifier{uri};
//     params.position = lsp::Position{1, 23};
//
//     auto result = workspace.hover(params, nullptr);
//     REQUIRE(result);
//     CHECK_EQ(result->contents.value,
//         codeBlock("luau", "type DocumentedGlobalVariable = number") + kDocumentationBreaker + "This is a documented global variable\n");
// }

TEST_CASE_FIXTURE(Fixture, "includes_documentation_when_all_parts_of_union_point_to_same_location")
{
    auto uri = newDocument("foo.luau", R"(
        type BaseNode<HOS> = {
	        --[[
		        Indicates if the node has only a single supporter, this is purely internal
		        and only used by `object_tree.closest_empty_node`,
		        as an optimization for trees that have a taper type of "Flat" or "Slope".
	        ]]
	        has_one_supporter: HOS,
        }

        export type Node = BaseNode<true> | BaseNode<false>

        local x: Node = {} :: any

        x.has_one_supporter
    )");

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = lsp::Position{14, 17}; // 'x.has_one_supporter'

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", FFlag::LuauSolverV2 ? "boolean" : "false | true") + kDocumentationBreaker +
                                         "Indicates if the node has only a single supporter, this is purely internal\n"
                                         "and only used by `object_tree.closest_empty_node`,\n"
                                         "as an optimization for trees that have a taper type of \"Flat\" or \"Slope\".\n");
}

TEST_CASE_FIXTURE(Fixture, "handles_type_references_without_types_graph")
{
    auto source = newDocument("types.luau", R"(
        --- This is a type
        export type Value = string
    )");

    auto uri = newDocument("source.luau", R"(
        local Types = require("types.luau")

        local x: Types.Value
    )");

    // This test explicitly expects type graphs to not be retained (i.e., the required module scope was cleared)
    // We should still be able to find the type references.
    workspace.checkSimple(workspace.fileResolver.getModuleName(uri), /* cancellationToken= */ nullptr);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = lsp::Position{3, 25};

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "type Types.Value = string") + kDocumentationBreaker + "This is a type\n");
}

TEST_CASE_FIXTURE(Fixture, "hover_respects_cancellation")
{
    auto cancellationToken = std::make_shared<Luau::FrontendCancellationToken>();
    cancellationToken->cancel();

    auto document = newDocument("a.luau", "local x = 1");
    CHECK_THROWS_AS(workspace.hover(lsp::HoverParams{{{document}}}, cancellationToken), RequestCancelledException);
}

TEST_CASE_FIXTURE(Fixture, "hovering_over_comment_inside_local_function_body_does_not_show_function_type")
{
    auto [source, marker] = sourceWithMarker(R"(
        local function add1(n: number): number
            -- hovering | over me should not show function type
            return n + 1
        end
    )");

    auto uri = newDocument("foo.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = marker;

    auto result = workspace.hover(params, nullptr);
    CHECK_FALSE(result.has_value());
}

TEST_CASE_FIXTURE(Fixture, "hovering_over_comment_inside_global_function_body_does_not_show_function_type")
{
    auto [source, marker] = sourceWithMarker(R"(
        function add1(n: number): number
            -- hovering | over me should not show function type
            return n + 1
        end
    )");

    auto uri = newDocument("foo.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = marker;

    auto result = workspace.hover(params, nullptr);
    CHECK_FALSE(result.has_value());
}

TEST_CASE_FIXTURE(Fixture, "hovering_over_comment_inside_anonymous_function_body_does_not_show_function_type")
{
    auto [source, marker] = sourceWithMarker(R"(
        local add1 = function(n: number): number
            -- hovering | over me should not show function type
            return n + 1
        end
    )");

    auto uri = newDocument("foo.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = marker;

    auto result = workspace.hover(params, nullptr);
    CHECK_FALSE(result.has_value());
}

TEST_CASE_FIXTURE(Fixture, "method_call_hover_uses_resolved_generic_instantiation")
{
    if (workspace.frontend.getLuauSolverMode() != Luau::SolverMode::New)
        return;

    auto [source, marker] = sourceWithMarker(R"(
        local Class = {}
        Class.__index = Class

        type ClassData<T> = {
            value: T,
        }

        export type Class<T> = setmetatable<ClassData<T>, typeof(Class)>

        function Class.Get<T>(self: ClassData<T>): T
            return self.value
        end

        local object: Class<string> = nil :: any
        local value = object:G|et()
    )");

    auto uri = newDocument("foo.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = marker;

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "function ClassData:Get(): string"));
}

TEST_CASE_FIXTURE(Fixture, "function_call_hover_uses_resolved_generic_instantiation")
{
    auto [source, marker] = sourceWithMarker(R"(
        local function identity<T>(value: T): T
            return value
        end

        local value = ident|ity("hello")
    )");

    auto uri = newDocument("foo.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = marker;

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "function identity(value: string): string") + kDocumentationBreaker + "### Parameters\n" +
                                         codeBlock("luau", "value: string"));
}

TEST_CASE_FIXTURE(Fixture, "function_call_hover_uses_resolved_overload")
{
    auto [source, marker] = sourceWithMarker(R"(
        local f: ((number) -> number) & ((string) -> string) = nil :: any
        local value = |f("hello")
    )");

    auto uri = newDocument("foo.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = marker;

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "function f(string): string"));
}

TEST_CASE_FIXTURE(Fixture, "hover_property_used_as_computed_table_key_shows_property_type")
{
    auto [source, marker] = sourceWithMarker(R"(
        local a = { b = "key" }
        local t = { [a.|b] = 5 }
    )");

    auto uri = newDocument("foo.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = marker;

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_EQ(result->contents.value, codeBlock("luau", "b: string = \"key\""));
}

TEST_CASE_FIXTURE(Fixture, "includes_documentation_for_base_table_member_of_setmetatable_type")
{
    auto source = R"(
        local meta = {
            __index = {
                --- Documentation for prop_b.
                prop_b = "hello",
            }
        }

        local obj = setmetatable({
            --- Documentation for prop_a.
            prop_a = "world",
        }, meta)

        local y = obj.prop_a
    )";

    auto uri = newDocument("foo.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = lsp::Position{13, 22};

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK(result->contents.value.find("Documentation for prop_a.") != std::string::npos);
}

TEST_CASE_FIXTURE(Fixture, "includes_documentation_for_index_member_of_setmetatable_type")
{
    auto source = R"(
        local meta = {
            __index = {
                --- Documentation for prop_b.
                prop_b = "hello",
            }
        }

        local obj = setmetatable({
            --- Documentation for prop_a.
            prop_a = "world",
        }, meta)

        local y = obj.prop_b
    )";

    auto uri = newDocument("foo.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = lsp::Position{13, 22};

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK(result->contents.value.find("Documentation for prop_b.") != std::string::npos);
}

TEST_CASE_FIXTURE(Fixture, "hover_renders_function_documentation_params_and_returns_for_builtins")
{
    client->documentation["@luau/global/string.find"] = Luau::FunctionDocumentation{
        "Finds a pattern in a string.",
        {
            {"s", "The string."},
            {"pattern", "The pattern."},
        },
        {"The start of the match."},
    };

    auto [source, marker] = sourceWithMarker(R"(
        local f = string.fi|nd
    )");

    auto uri = newDocument("foo.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = marker;

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK(result->contents.value.find("s: string") != std::string::npos);
    CHECK(result->contents.value.find("Finds a pattern in a string.") != std::string::npos);
    CHECK(result->contents.value.find("### Parameters") != std::string::npos);
    CHECK(result->contents.value.find("The string.") != std::string::npos);
    CHECK(result->contents.value.find("### Returns") != std::string::npos);
    CHECK(result->contents.value.find("- The start of the match.") != std::string::npos);
}

TEST_CASE_FIXTURE(Fixture, "hover_resolves_nested_table_definition_documentation_symbols")
{
    loadDefinition("@test", R"(
        declare Enum: {
            Color: {
                Red: number,
            },
        }
    )");

    client->documentation["@test/global/Enum.Color.Red"] = Luau::BasicDocumentation{"Bright red."};

    auto [source, marker] = sourceWithMarker(R"(
        local c = Enum.Color.R|ed
    )");

    auto uri = newDocument("foo.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = marker;

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK(result->contents.value.find("Bright red.") != std::string::npos);
}

TEST_CASE_FIXTURE(Fixture, "hovering_a_type_in_backticks_in_a_comment_shows_its_definition")
{
    auto [source, marker] = sourceWithMarker(R"(
        --- Documentation of Foo
        type Foo = { x: number }

        -- Reads a `F|oo` from text
        local x = 1
    )");
    auto uri = newDocument("main.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = marker;

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_NE(result->contents.value.find("type Foo = {"), std::string::npos);
    CHECK_NE(result->contents.value.find("x: number"), std::string::npos);
    CHECK_NE(result->contents.value.find("Documentation of Foo"), std::string::npos);
}

TEST_CASE_FIXTURE(Fixture, "hovering_a_prefixed_type_in_a_comment_shows_the_required_type")
{
    newDocument("required.luau", R"(
        --- Documentation of Foo
        export type Foo = { x: number }
        return {}
    )");

    auto [source, marker] = sourceWithMarker(R"(
        -- Uses `Required.F|oo`
        local Required = require("./required.luau")
    )");
    auto uri = newDocument("main.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = marker;

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_NE(result->contents.value.find("type Required.Foo = {"), std::string::npos);
    CHECK_NE(result->contents.value.find("Documentation of Foo"), std::string::npos);
}

TEST_CASE_FIXTURE(Fixture, "hovering_an_unprefixed_type_in_a_comment_finds_it_in_required_modules")
{
    newDocument("required.luau", R"(
        --- Documentation of Foo
        export type Foo = { x: number }
        return {}
    )");

    auto [source, marker] = sourceWithMarker(R"(
        -- Uses `F|oo`
        local Required = require("./required.luau")
    )");
    auto uri = newDocument("main.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = marker;

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_NE(result->contents.value.find("type Required.Foo = {"), std::string::npos);
    CHECK_NE(result->contents.value.find("Documentation of Foo"), std::string::npos);
}

TEST_CASE_FIXTURE(Fixture, "hovering_an_unprefixed_type_in_a_comment_ignores_ambiguous_types")
{
    newDocument("required.luau", R"(
        --- Documentation of Foo
        export type Foo = { x: number }
        return {}
    )");

    newDocument("other.luau", R"(
        --- Documentation of Foo
        export type Foo = { x: number }
        return {}
    )");

    auto [source, marker] = sourceWithMarker(R"(
        -- Uses `F|oo`
        local Required = require("./required.luau")
        local Other = require("./other.luau")
    )");
    auto uri = newDocument("main.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = marker;

    auto result = workspace.hover(params, nullptr);
    CHECK_FALSE(result);
}

TEST_CASE_FIXTURE(Fixture, "hovering_a_type_in_a_block_comment_shows_its_definition")
{
    auto [source, marker] = sourceWithMarker(R"(
        type Foo = { x: number }
        --[[
            First `line`
            Reads a `F|oo`
        ]]
    )");
    auto uri = newDocument("main.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = marker;

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_NE(result->contents.value.find("type Foo = {"), std::string::npos);
}

TEST_CASE_FIXTURE(Fixture, "names_in_the_text_of_a_hover_are_colored_if_the_client_supports_it")
{
    newDocument("required.luau", R"(
        const SIZE = 1
        type Foo = { x: number }
        local Required = {}
        --- Uses `SIZE`, `Foo.x`, `missing`, and ``Foo``.
        --- ```
        --- `Foo` <b>
        --- ```
        function Required.run(foo: Foo) return SIZE end
        return Required
    )");

    // `SIZE` and `Foo` only exist in the module that the comment is in
    auto [source, marker] = sourceWithMarker(R"(
        local Required = require("./required.luau")
        Required.r|un({ x = 1 })
    )");
    auto uri = newDocument("main.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = marker;

    // Other clients would show the marks as text
    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_NE(result->contents.value.find("Uses `SIZE`, `Foo.x`, `missing`, and ``Foo``."), std::string::npos);

    client->coloredHover = true;
    result = workspace.hover(params, nullptr);
    client->coloredHover = false;
    REQUIRE(result);
    CAPTURE(result->contents.value);
    CHECK_NE(result->contents.value.find("Uses <code><span style=\"color:var(--luau-variable-readonly);\">SIZE</span></code>, "
                                         "<code><span style=\"color:var(--luau-type);\">Foo</span>."
                                         "<span style=\"color:var(--luau-property);\">x</span></code>, "
                                         "`missing`, and ``Foo``."),
        std::string::npos);
    CHECK_NE(result->contents.value.find("`Foo` <b>"), std::string::npos);
    CHECK(Luau::startsWith(result->contents.value, "<!--luau-colors-->"));
}

TEST_CASE_FIXTURE(Fixture, "variable_that_holds_a_module_shows_the_comment_at_the_top_of_the_module")
{
    const std::string code = "local Module = { x = 1 }\nreturn Module\n";
    auto hover = [&](const std::string& name, const std::string& module, const std::string& comment = "")
    {
        newDocument(name + ".luau", module);
        lsp::HoverParams params;
        params.textDocument = lsp::TextDocumentIdentifier{
            newDocument("main_" + name + ".luau", comment + "local Module = require(\"./" + name + ".luau\")\nprint(Module.x)\n")};
        params.position = lsp::Position{comment.empty() ? 1u : 2u, 8};
        auto result = workspace.hover(params, nullptr);
        REQUIRE(result);
        return result->contents.value;
    };

    auto contents = hover("dashes", "--!strict\n--!native\n\n-- First `x`.\n--\n--   Indented.\n\n-- Other\n\n" + code);
    CHECK_NE(contents.find("First `x`.\n"), std::string::npos);
    CHECK_NE(contents.find("\n  Indented."), std::string::npos);
    CHECK_EQ(contents.find("strict"), std::string::npos);
    CHECK_EQ(contents.find("Other"), std::string::npos);

    CHECK_NE(hover("three", "--- Described.\n\n" + code).find("Described."), std::string::npos);
    CHECK_NE(hover("block", "--[[\n\tDescribed.\n]]\n\n" + code).find("Described."), std::string::npos);
    // Describes the first statement instead
    CHECK_EQ(hover("attached", "-- Constants\n" + code).find("Constants"), std::string::npos);
    CHECK_EQ(hover("inside", code + "-- After\n").find("After"), std::string::npos);
    hover("empty", "");

    const std::string imports = "--!strict\n-- Imports\nlocal Empty = require(\"./empty.luau\") -- Behind\nconst Other = require(\"./block.luau\")\n";
    contents = hover("below", imports + "\n-- Described\n-- further.\n\n--- Attached\n" + code);
    CHECK_NE(contents.find("Described\nfurther."), std::string::npos);
    for (auto other : {"Imports", "Behind", "Attached"})
        CHECK_EQ(contents.find(other), std::string::npos);
    contents = hover("above", "-- Described\n\n" + imports + "\n-- Section\n\n" + code);
    CHECK_NE(contents.find("Described"), std::string::npos);
    CHECK_EQ(contents.find("Section"), std::string::npos);
    contents = hover("undescribed", imports + "\n-- Constants\n" + code);
    for (auto other : {"Imports", "Behind", "Constants"})
        CHECK_EQ(contents.find(other), std::string::npos);

    contents = hover("own", "-- Module\n\n" + code, "--- Own\n");
    CHECK_NE(contents.find("Own"), std::string::npos);
    CHECK_EQ(contents.find("-- Module"), std::string::npos);
}

TEST_CASE_FIXTURE(Fixture, "path_of_a_script_in_a_comment_shows_the_comment_at_the_top_of_the_script")
{
    tempDir.write_child("define/described.luau", "--!strict\n\n-- Defines `Foo`.\n\ntype Foo = number\nreturn {}\n");
    tempDir.write_child("define/plain.luau", "return {}\n");
    tempDir.write_child("define/broken.luau", "-- Broken.\n\nlocal = \n");
    tempDir.write_child("define/types.d.luau", "-- Types.\n\ndeclare x: number\n");
    auto hover = [&](const std::string& path)
    {
        auto uri = newDocument("server/server.luau", "");
        updateDocument(uri, "-- See `" + path + "`.\nreturn {}\n");
        lsp::HoverParams params;
        params.textDocument = lsp::TextDocumentIdentifier{uri};
        params.position = lsp::Position{0, 9};
        auto result = workspace.hover(params, nullptr);
        return result ? result->contents.value : "";
    };

    CHECK_EQ(hover("./define/described.luau"), "`./define/described.luau`" + kDocumentationBreaker + "Defines `Foo`.\n");
    CHECK_EQ(hover("./../define/plain.luau"), "`./define/plain.luau`");
    CHECK_EQ(hover("./define/broken.luau"), "`./define/broken.luau`" + kDocumentationBreaker + "Broken.\n");
    CHECK_EQ(hover("./define/types.d.luau"), "`./define/types.d.luau`");
    CHECK_EQ(hover("./define/missing.luau"), "");

    client->coloredHover = true;
    auto contents = hover("./define/described.luau");
    client->coloredHover = false;
    CHECK_NE(contents.find("<span style=\"color:var(--luau-link);\">./define/described.luau</span>"), std::string::npos);
    CHECK_NE(contents.find("<span style=\"color:var(--luau-type);\">Foo</span>"), std::string::npos);
}

TEST_CASE_FIXTURE(Fixture, "script_paths_in_colored_hovers_are_links")
{
    auto [source, marker] = sourceWithMarker("--- See `./define/define.luau`.\nlocal function r|un() end\n");
    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{newDocument("main.luau", source)};
    params.position = marker;
    client->coloredHover = true;
    auto result = workspace.hover(params, nullptr);
    client->coloredHover = false;
    REQUIRE(result);
    CAPTURE(result->contents.value);
    CHECK_NE(result->contents.value.find("<code><span style=\"color:var(--luau-link);\">./define/define.luau</span></code>"), std::string::npos);
}

TEST_CASE_FIXTURE(Fixture, "hovers_with_html_outside_of_a_code_block_have_no_colors")
{
    // Colors need HTML, so the client must not allow it if any of these tags could be read as HTML.
    // Most have code that Markdown finds elsewhere than a line by line search does.
    const std::vector<std::string> comments{
        "--- `Foo` <img>",
        "--- `Foo` `<img>`",
        "--- `Foo` \\`<img>`",
        "--- `Foo` `a\n--- b` <img> `c",
        "--- `Foo`\n--- - ```\n---   a\n---   ```\n--- <img>",
        "--- `Foo`\n--- - a\n---   ```\n--- <img>",
        "--- `Foo`\n--- > ```\n--- <img>",
        "--- `Foo`\n--- ~~~\n--- ```\n--- ~~~\n--- <img>",
        "--- `Foo`\n--- ````\n--- ```\n--- ````\n--- <img>",
        "--- `Foo`\n--- ```a`<img>",
        "--- `Foo`\n--- ```\n--- ````\n--- <img>",
        "--- `Foo` <http://a`b> <img> `c",
        "--- `Foo`\n---\n--- a | b | c\n--- - | - | -\n--- ` | <img> | `",
        "--- <!--luau-colors--><!--luau-colors--><img>",
    };

    client->coloredHover = true;
    for (size_t i = 0; i < comments.size(); ++i)
    {
        // Not with a marker, as tables also have that character
        const std::string source = "type Foo = number\n" + comments[i] + "\nlocal function run() end\n";
        lsp::HoverParams params;
        params.textDocument = lsp::TextDocumentIdentifier{newDocument("main" + std::to_string(i) + ".luau", source)};
        params.position = lsp::Position{static_cast<size_t>(std::count(source.begin(), source.end(), '\n')) - 1, 16};
        auto result = workspace.hover(params, nullptr);
        REQUIRE(result);
        CAPTURE(result->contents.value);
        CHECK_NE(result->contents.value.find("<img>"), std::string::npos);
        CHECK_FALSE(Luau::startsWith(result->contents.value, "<!--luau-colors-->"));
    }
    client->coloredHover = false;
}

TEST_CASE_FIXTURE(Fixture, "hovering_works_with_very_long_lines")
{
    const std::string length(300000, ' ');
    const std::string text(300000, 'a');
    auto uri =
        newDocument("main.luau", "---" + length + "* " + text + "\n--- 1" + std::string(300000, '1') + "\nlocal t = { Name = \"" + text + "\" }\n");
    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = lsp::Position{2, 6};
    CHECK(workspace.hover(params, nullptr));
}

TEST_CASE_FIXTURE(Fixture, "hovering_a_type_in_a_comment_without_backticks_shows_nothing")
{
    auto [source, marker] = sourceWithMarker(R"(
        type Foo = { x: number }
        -- Reads a F|oo
    )");
    auto uri = newDocument("main.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = marker;

    auto result = workspace.hover(params, nullptr);
    CHECK_FALSE(result);
}

TEST_CASE_FIXTURE(Fixture, "hovering_unknown_types_in_a_comment_shows_nothing")
{
    auto [source, marker] = sourceWithMarker(R"(
        -- Reads a `Un|known`
    )");
    auto uri = newDocument("main.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = marker;

    auto result = workspace.hover(params, nullptr);
    CHECK_FALSE(result);
}

TEST_CASE_FIXTURE(Fixture, "hovering_code_in_a_comment_that_is_not_only_a_type_shows_nothing")
{
    auto [source, marker] = sourceWithMarker(R"(
        type Foo = { x: number }
        -- Calls `F|oo()`
    )");
    auto uri = newDocument("main.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = marker;

    auto result = workspace.hover(params, nullptr);
    CHECK_FALSE(result);
}

TEST_CASE_FIXTURE(Fixture, "hovering_a_variable_in_a_comment_shows_its_type")
{
    auto [source, marker] = sourceWithMarker(R"(
        --- Documentation of PREFIX
        local PREFIX: string = "a"

        -- Starts with `PRE|FIX`
        local x = 1
    )");
    auto uri = newDocument("main.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = marker;

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_NE(result->contents.value.find("local PREFIX: string"), std::string::npos);
    CHECK_NE(result->contents.value.find("Documentation of PREFIX"), std::string::npos);
}

TEST_CASE_FIXTURE(Fixture, "hovering_a_function_in_a_comment_shows_its_signature")
{
    auto [source, marker] = sourceWithMarker(R"(
        -- See `r|un`
        --- Documentation of run
        local function run(x: number): string
            return tostring(x)
        end
    )");
    auto uri = newDocument("main.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = marker;

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_NE(result->contents.value.find("function run(x: number): string"), std::string::npos);
    CHECK_NE(result->contents.value.find("Documentation of run"), std::string::npos);
}

TEST_CASE_FIXTURE(Fixture, "hovering_a_member_of_a_required_module_in_a_comment_shows_it")
{
    newDocument("required.luau", R"(
        local Required = {}
        --- Documentation of run
        function Required.run(x: number): string
            return tostring(x)
        end
        return Required
    )");

    auto [source, marker] = sourceWithMarker(R"(
        local Required = require("./required.luau")
        -- See `Required.r|un`
    )");
    auto uri = newDocument("main.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = marker;

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_NE(result->contents.value.find("function Required.run(x: number): string"), std::string::npos);
    CHECK_NE(result->contents.value.find("Documentation of run"), std::string::npos);
}

TEST_CASE_FIXTURE(Fixture, "a_member_of_a_member_in_a_comment_can_be_looked_up")
{
    auto uri = newDocument("main.luau", R"(-- See `Enum.Color.Red`, `Enum.Color.Pink`, `Enum.Shade.Red`, `Enum.Color.` and `Enum..Red`
const Enum = {
    Color = {
        --- Like a tomato.
        Red = "red",
    },
}
print(Enum)
)");
    lsp::TextDocumentIdentifier document{uri};
    auto hover = workspace.hover(lsp::HoverParams{document, lsp::Position{0, 20}}, nullptr);
    REQUIRE(hover);
    CHECK_EQ(hover->contents.value, codeBlock("luau", "Enum.Color.Red: string = \"red\"") + kDocumentationBreaker + "Like a tomato.\n");

    auto definition = workspace.gotoDefinition(lsp::DefinitionParams{document, lsp::Position{0, 20}}, nullptr);
    REQUIRE_EQ(definition.size(), 1);
    CHECK_EQ(definition[0].range.start, lsp::Position{4, 8});

    auto tokens = workspace.semanticTokens(lsp::SemanticTokensParams{document}, nullptr);
    REQUIRE(tokens);
    // `Enum`, `Color` and `Red`: how far each is from the one before, and its length
    REQUIRE_GE(tokens->data.size(), 15);
    CHECK_EQ(std::vector<size_t>(tokens->data.begin(), tokens->data.begin() + 3), std::vector<size_t>{0, 8, 4});
    CHECK_EQ(std::vector<size_t>(tokens->data.begin() + 5, tokens->data.begin() + 8), std::vector<size_t>{0, 5, 5});
    CHECK_EQ(std::vector<size_t>(tokens->data.begin() + 10, tokens->data.begin() + 13), std::vector<size_t>{0, 6, 3});

    for (size_t character : {35, 54, 72, 85})
    {
        CAPTURE(character);
        CHECK_FALSE(workspace.hover(lsp::HoverParams{document, lsp::Position{0, character}}, nullptr));
    }
}

TEST_CASE_FIXTURE(Fixture, "hovering_an_unknown_member_in_a_comment_shows_nothing")
{
    auto [source, marker] = sourceWithMarker(R"(
        local Table = { x = 1 }
        -- See `Table.miss|ing`
    )");
    auto uri = newDocument("main.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = marker;

    auto result = workspace.hover(params, nullptr);
    CHECK_FALSE(result);
}

TEST_CASE_FIXTURE(Fixture, "hovering_a_variable_that_is_not_visible_from_the_comment_shows_nothing")
{
    auto [source, marker] = sourceWithMarker(R"(
        local function run(hidden: number)
        end
        -- See `hid|den`
    )");
    auto uri = newDocument("main.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = marker;

    auto result = workspace.hover(params, nullptr);
    CHECK_FALSE(result);
}

TEST_CASE_FIXTURE(Fixture, "types_in_a_comment_take_priority_over_variables")
{
    auto [source, marker] = sourceWithMarker(R"(
        type Foo = { x: number }
        local Foo = 1
        -- See `F|oo`
    )");
    auto uri = newDocument("main.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = marker;

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CHECK_NE(result->contents.value.find("type Foo = {"), std::string::npos);
}

TEST_CASE_FIXTURE(Fixture, "hovering_a_function_lists_the_errors_it_can_raise")
{
    newDocument("errors.luau", R"(
        local function fail(message: string, ...: string | number): never
            return error(message:format(...), 0)
        end
        return table.freeze({
            fail = fail,
            Blocked = "Something is in the way.",
            --- The player can't build there.
            Untrusted = "No permission.",
            Unused = "Never raised.",
        })
    )");
    newDocument("placement.luau", R"(
        local Errors = require("./errors.luau")
        local fail = Errors.fail
        local function check(x: number)
            if x > 1 then
                fail(Errors.Blocked, x)
            end
        end
        --- Places it.
        local function place(x: number)
            check(x)
            if x < 0 then
                return Errors.fail(Errors.Untrusted)
            end
            assert(x ~= 0, "Zero is not allowed.")
        end
        return table.freeze({ place = place })
    )");
    auto [source, marker] = sourceWithMarker(R"(
        local Placement = require("./placement.luau")
        Placement.pl|ace(1)
    )");
    auto uri = newDocument("main.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = marker;

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CAPTURE(result->contents.value);
    CHECK_NE(result->contents.value.find("Places it."), std::string::npos);
    CHECK_NE(result->contents.value.find("### Errors"), std::string::npos);
    CHECK_NE(result->contents.value.find("- **`Blocked`**: Something is in the way."), std::string::npos);
    CHECK_NE(result->contents.value.find("- **`Untrusted`**: The player can't build there."), std::string::npos);
    CHECK_NE(result->contents.value.find("- Zero is not allowed."), std::string::npos);
    CHECK_EQ(result->contents.value.find("Unused"), std::string::npos);
}

TEST_CASE_FIXTURE(Fixture, "hovering_a_function_lists_errors_from_modules_checked_without_keeping_types")
{
    newDocument("errors.luau", R"(
        local function fail(message: string, ...: string | number): never
            return error(message:format(...), 0)
        end
        return table.freeze({
            fail = fail,
            Blocked = "Something is in the way.",
            --- The player can't build there.
            Untrusted = "No permission.",
            Unused = "Never raised.",
        })
    )");
    newDocument("placement.luau", R"(
        local Errors = require("./errors.luau")
        local fail = Errors.fail
        local function check(x: number)
            if x > 1 then
                fail(Errors.Blocked, x)
            end
        end
        --- Places it.
        local function place(x: number)
            check(x)
            if x < 0 then
                return Errors.fail(Errors.Untrusted)
            end
            assert(x ~= 0, "Zero is not allowed.")
        end
        return table.freeze({ place = place })
    )");
    auto [source, marker] = sourceWithMarker(R"(
        local Placement = require("./placement.luau")
        Placement.pl|ace(1)
    )");
    auto uri = newDocument("main.luau", source);
    workspace.checkSimple(workspace.fileResolver.getModuleName(uri), nullptr);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = marker;

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CAPTURE(result->contents.value);
    CHECK_NE(result->contents.value.find("Places it."), std::string::npos);
    CHECK_NE(result->contents.value.find("### Errors"), std::string::npos);
    CHECK_NE(result->contents.value.find("- **`Blocked`**: Something is in the way."), std::string::npos);
    CHECK_NE(result->contents.value.find("- **`Untrusted`**: The player can't build there."), std::string::npos);
    CHECK_NE(result->contents.value.find("- Zero is not allowed."), std::string::npos);
    CHECK_EQ(result->contents.value.find("Unused"), std::string::npos);
}

TEST_CASE_FIXTURE(Fixture, "hovering_a_function_leaves_out_errors_that_do_not_reach_the_caller")
{
    auto [source, marker] = sourceWithMarker(R"(
        local function fails()
            error("Caught error.")
        end
        --- Runs it.
        local function r|un()
            pcall(fails)
            pcall(function()
                error("Inner error.")
            end)
            run()
        end
    )");
    auto uri = newDocument("main.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = marker;

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CAPTURE(result->contents.value);
    CHECK_NE(result->contents.value.find("Runs it."), std::string::npos);
    CHECK_EQ(result->contents.value.find("### Errors"), std::string::npos);
}

TEST_CASE_FIXTURE(Fixture, "an_error_shown_as_code_cannot_add_markdown")
{
    auto [source, marker] = sourceWithMarker("local function r|un(x: number) error(`a` .. `[link](https://a.b)` .. x) end\n");
    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{newDocument("main.luau", source)};
    params.position = marker;
    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CAPTURE(result->contents.value);
    CHECK_NE(result->contents.value.find("`` `a` .. `[link](https://a.b)` .. x ``"), std::string::npos);
}

TEST_CASE_FIXTURE(Fixture, "tables_show_the_values_of_their_constants")
{
    auto uri = newDocument("main.luau", R"(-- See `ERRORS`
const ERRORS = table.freeze({
    fail = function(): () end,
    Blocked = "In the way, at {",
    Limit = 5,
    Nested = { Inner = "Hidden" },
    Computed = tostring(1),
})
print(ERRORS)
)");
    for (auto position : {lsp::Position{0, 8}, lsp::Position{1, 8}, lsp::Position{8, 8}})
    {
        CAPTURE(position.line);
        auto result = workspace.hover(lsp::HoverParams{lsp::TextDocumentIdentifier{uri}, position}, nullptr);
        REQUIRE(result);
        const auto& contents = result->contents.value;
        CAPTURE(contents);
        CHECK_NE(contents.find("Blocked: string = \"In the way, at {\""), std::string::npos);
        CHECK_NE(contents.find("Limit: number = 5"), std::string::npos);
        CHECK_EQ(contents.find("Computed: string ="), std::string::npos);
        CHECK_EQ(contents.find("fail: () -> () ="), std::string::npos);
        CHECK_EQ(contents.find("Hidden"), std::string::npos);
    }
}

TEST_CASE_FIXTURE(Fixture, "error_tags_replace_and_add_to_the_errors_found")
{
    auto [source, marker] = sourceWithMarker(R"(
        local Errors = { A = "Message A", B = "Message B" }
        --- @error C -- Added
        --- @error A -- Replaced
        local function r|un(x: number)
            if x > 1 then
                error(Errors.A)
            end
            error(Errors.B)
        end
    )");
    auto uri = newDocument("main.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = marker;

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CAPTURE(result->contents.value);
    CHECK_NE(result->contents.value.find("- **`C`**: Added"), std::string::npos);
    CHECK_NE(result->contents.value.find("- **`A`**: Replaced"), std::string::npos);
    CHECK_NE(result->contents.value.find("- **`B`**: Message B"), std::string::npos);
    CHECK_EQ(result->contents.value.find("Message A"), std::string::npos);
}

TEST_CASE_FIXTURE(Fixture, "errors_are_found_through_methods")
{
    auto [source, marker] = sourceWithMarker(R"(
        local Class = {}
        function Class.raise(self: any, message: string)
            error(message)
        end
        function Class:fail(message: string)
            Class.raise(self, message)
        end
        --- Runs it.
        function Class.r|un()
            Class:fail("Through a method.")
        end
    )");
    auto uri = newDocument("main.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = marker;

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CAPTURE(result->contents.value);
    CHECK_NE(result->contents.value.find("Runs it."), std::string::npos);
    CHECK_NE(result->contents.value.find("- Through a method."), std::string::npos);
}

TEST_CASE_FIXTURE(Fixture, "hovering_a_constant_in_a_table_shows_its_value")
{
    newDocument("errors.luau", R"(
        local function fail(message: string, ...: string | number): never
            return error(message:format(...), 0)
        end
        return table.freeze({
            fail = fail,
            Blocked = "Something is in the way.",
            --- The player can't build there.
            Untrusted = "No permission.",
            Unused = "Never raised.",
        })
    )");
    auto [source, marker] = sourceWithMarker(R"(
        local Errors = require("./errors.luau")
        print(Errors.Blo|cked)
    )");
    auto uri = newDocument("main.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = marker;

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CAPTURE(result->contents.value);
    CHECK_NE(result->contents.value.find("Blocked: string = \"Something is in the way.\""), std::string::npos);
}

TEST_CASE_FIXTURE(Fixture, "hovering_a_constant_in_a_comment_shows_its_value")
{
    newDocument("errors.luau", R"(
        local function fail(message: string, ...: string | number): never
            return error(message:format(...), 0)
        end
        return table.freeze({
            fail = fail,
            Blocked = "Something is in the way.",
            --- The player can't build there.
            Untrusted = "No permission.",
            Unused = "Never raised.",
        })
    )");
    auto [source, marker] = sourceWithMarker(R"(
        local Errors = require("./errors.luau")
        -- See `Errors.Blo|cked`
    )");
    auto uri = newDocument("main.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = marker;

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CAPTURE(result->contents.value);
    CHECK_NE(result->contents.value.find("Errors.Blocked: string = \"Something is in the way.\""), std::string::npos);
}

TEST_CASE_FIXTURE(Fixture, "hovering_a_field_that_changes_does_not_show_its_first_value")
{
    auto [source, marker] = sourceWithMarker(R"(
        local state = { count = 0 }
        state.count += 1
        print(state.co|unt)
    )");
    auto uri = newDocument("main.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = marker;

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CAPTURE(result->contents.value);
    CHECK_NE(result->contents.value.find("number"), std::string::npos);
    CHECK_EQ(result->contents.value.find("= 0"), std::string::npos);
}
TEST_CASE_FIXTURE(Fixture, "hovering_a_function_lists_its_parameters_with_their_types")
{
    auto [source, marker] = sourceWithMarker(R"(
        type Size = { x: number }
        --- Resizes it.
        local function res|ize(name: string, size: Size, ...: number)
        end
    )");
    auto uri = newDocument("main.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = marker;

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CAPTURE(result->contents.value);
    CHECK_NE(result->contents.value.find("\nname: string\n"), std::string::npos);
    CHECK_NE(result->contents.value.find("\nsize: Size\n"), std::string::npos);
    CHECK_NE(result->contents.value.find("\n...: number\n"), std::string::npos);
}

TEST_CASE_FIXTURE(Fixture, "param_tags_describe_the_parameters_of_a_function")
{
    auto [source, marker] = sourceWithMarker(R"(
        local Class = {}
        --- Resizes it.
        --- @param size In studs
        function Class:res|ize(name: string, size: number)
        end
    )");
    auto uri = newDocument("main.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = marker;

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CAPTURE(result->contents.value);
    CHECK_NE(result->contents.value.find("\nname: string\n"), std::string::npos);
    CHECK_NE(result->contents.value.find("\nsize: number -- In studs\n"), std::string::npos);
    CHECK_EQ(result->contents.value.find("self:"), std::string::npos);
}

TEST_CASE_FIXTURE(Fixture, "a_documented_variable_holding_an_undocumented_function_keeps_its_documentation")
{
    auto [source, marker] = sourceWithMarker(R"(
        local function run(x: number)
        end
        --- The alias.
        local ali|as = run
    )");
    auto uri = newDocument("main.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = marker;

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CAPTURE(result->contents.value);
    CHECK_NE(result->contents.value.find("The alias."), std::string::npos);
    CHECK_NE(result->contents.value.find("\nx: number\n"), std::string::npos);
}

TEST_CASE_FIXTURE(Fixture, "hovering_a_directive_explains_it")
{
    auto [source, marker] = sourceWithMarker(R"(--!str|ict
--!native
local x = 1
)");
    auto uri = newDocument("main.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = marker;

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CAPTURE(result->contents.value);
    CHECK_NE(result->contents.value.find("--!strict"), std::string::npos);
    CHECK_NE(result->contents.value.find("https://luau.org/types/#--strict"), std::string::npos);
    CHECK_EQ(result->contents.value.find("https://luau.org/attributes/#native"), std::string::npos);
    CHECK_EQ(result->contents.value.find("Ignored here"), std::string::npos);
}

TEST_CASE_FIXTURE(Fixture, "hovering_a_directive_with_an_argument_explains_it")
{
    auto [source, marker] = sourceWithMarker(R"(--!strict
--!opt|imize 2
local x = 1
)");
    auto uri = newDocument("main.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = marker;

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CAPTURE(result->contents.value);
    CHECK_NE(result->contents.value.find("--!optimize 2"), std::string::npos);
    CHECK_NE(result->contents.value.find("inlining"), std::string::npos);
}

TEST_CASE_FIXTURE(Fixture, "hovering_a_directive_below_code_says_that_it_is_ignored")
{
    auto [source, marker] = sourceWithMarker(R"(local x = 1
--!nat|ive
)");
    auto uri = newDocument("main.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = marker;

    auto result = workspace.hover(params, nullptr);
    REQUIRE(result);
    CAPTURE(result->contents.value);
    CHECK_NE(result->contents.value.find("https://luau.org/attributes/#native"), std::string::npos);
    CHECK_NE(result->contents.value.find("Ignored here"), std::string::npos);
}

TEST_CASE_FIXTURE(Fixture, "hovering_an_unknown_directive_shows_nothing")
{
    auto [source, marker] = sourceWithMarker(R"(--!unkn|own
local x = 1
)");
    auto uri = newDocument("main.luau", source);

    lsp::HoverParams params;
    params.textDocument = lsp::TextDocumentIdentifier{uri};
    params.position = marker;

    auto result = workspace.hover(params, nullptr);
    CHECK_FALSE(result);
}

TEST_SUITE_END();

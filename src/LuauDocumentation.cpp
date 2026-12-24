#include "LSP/LuauDocumentation.hpp"

#include <unordered_map>

#include "LSP/DocumentationParser.hpp"
#include "LSP/Utils.hpp"

const std::map<std::string, const char*>& getBuiltinTypes()
{
    static const std::map<std::string, const char*> kBuiltinTypes{
        {"any", "Any value, without type checking. Everything can be done with it, even if it fails when the script runs."},
        {"boolean", "Either `true` or `false`."},
        {"buffer", "A block of memory with a fixed size, for binary data. Its functions are in the `buffer` library."},
        {"integer", "A signed 64-bit whole number, which is separate from `number`. Its functions are in the `integer` library."},
        {"never", "No value at all. A function that returns `never` doesn't return, such as `error`."},
        {"nil", "The absence of a value. A type that ends in `?` also allows `nil`."},
        {"number", "A 64-bit floating-point number. Whole numbers are exact up to 2^53. The `math` library has functions for it."},
        {"string", "Text, or any other sequence of bytes. Its functions are in the `string` library, and can be called on the text itself."},
        {"thread", "A coroutine, which can pause and continue later. Its functions are in the `coroutine` library."},
        {"unknown", "Any value, like `any`, but it has to be checked before it can be used."},
    };
    return kBuiltinTypes;
}

std::optional<std::string> getBuiltinTypeDocumentation(const std::string& name)
{
    auto it = getBuiltinTypes().find(name);
    return it == getBuiltinTypes().end() ? std::nullopt : std::optional<std::string>(it->second);
}

const char* getErrorLevelsDocumentation()
{
    return R"(

The levels, for a message that is text:
- `0`: adds nothing to the message
- `1` (default): adds the file and line that called `error`
- `2`: adds the file and line that called the function that called `error`
- `3` and up: goes one caller further for each level)";
}

std::optional<std::string> printDirectiveDocumentation(const Luau::HotComment& directive)
{
    static const std::unordered_map<std::string, const char*> kDescriptions{
        {"strict", "In `strict` mode, Luau is smarter about tracking types across statements. "
                   "For example, after `foo = 1` it infers that `foo` must be a `number`, even if `foo` was declared without a type.\n\n"
                   "[Luau documentation](https://luau.org/types/#--strict)"},
        {"nonstrict", "In `nonstrict` mode, the type checker is more forgiving: if it can't figure out what type something is early on, "
                      "it infers the type could be anything (the `any` type) and lets you proceed without errors.\n\n"
                      "[Luau documentation](https://luau.org/types/#--nonstrict)"},
        {"nocheck", "`nocheck` mode completely disables the type inference engine for the file.\n\n"
                    "[Luau documentation](https://luau.org/types/#--nocheck)"},
        {"native", "Requests that the script be compiled with native code generation, which can improve performance for compute-heavy functions. "
                   "It is the script-level equivalent of the `@native` attribute. Native code generation is an optional component of Luau.\n\n"
                   "[Luau documentation](https://luau.org/attributes/#native)"},
        {"optimize", "Sets the optimization level of the compiler:\n"
                     "- `0`: no optimization\n"
                     "- `1`: baseline optimization level that doesn't prevent debuggability\n"
                     "- `2`: includes optimizations that harm debuggability such as inlining\n\n"
                     "[Luau documentation](https://luau.org/performance/#function-inlining-and-loop-unrolling)"},
        {"nolint", "`--!nolint NAME` at the top of the file suppresses the warning with that name. "
                   "`--!nolint` can be used to completely disable all warnings. "
                   "The type checker is separate from the linter, and will still be enabled.\n\n"
                   "[Luau documentation](https://luau.org/lint/)"},
    };

    auto description = kDescriptions.find(directive.content.substr(0, directive.content.find_first_of(" \t")));
    if (description == kDescriptions.end())
        return std::nullopt;

    auto contents = codeBlock("luau", "--!" + directive.content) + kDocumentationBreaker + description->second;
    if (!directive.header)
        contents += "\n\n**Ignored here.** It has to be above the first line of code.";
    return contents;
}

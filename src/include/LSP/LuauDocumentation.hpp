#pragma once
#include <map>
#include <optional>
#include <string>

#include "Luau/Ast.h"
#include "Luau/ParseResult.h"

// Descriptions of parts of Luau that the bundled documentation files leave out. All text written for this is in LuauDocumentation.cpp.

/// The types that are built into Luau, such as `string`, and their descriptions
const std::map<std::string, const char*>& getBuiltinTypes();
std::optional<std::string> getBuiltinTypeDocumentation(const std::string& name);

/// Explains the levels of `error`, which the documentation files only mention
const char* getErrorLevelsDocumentation();

/// Explains directives, which are comments that change how Luau treats the file, such as `--!strict`.
/// The descriptions follow Luau's own documentation, which each one links to.
std::optional<std::string> printDirectiveDocumentation(const Luau::HotComment& directive);

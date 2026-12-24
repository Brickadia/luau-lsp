#pragma once

#include <optional>
#include <string>
#include <vector>

#include "nlohmann/json.hpp"
#include "Luau/Documentation.h"
#include "Luau/Module.h"
#include "Luau/Location.h"
#include "LSP/Client.hpp"
#include "LSP/FunctionDetails.hpp"

using json = nlohmann::json;

const std::string kDocumentationBreaker = "\n----------\n";

Luau::FunctionParameterDocumentation parseDocumentationParameter(const json& j);
void parseDocumentation(const std::vector<std::string>& documentationFiles, Luau::DocumentationDatabase& database, const Client* client);

/// Returns a markdown string of the provided documentation
/// If we can't find any documentation for the given symbol, then we return nullopt
std::optional<std::string> printDocumentation(
    const Luau::DocumentationDatabase& database, const Luau::DocumentationSymbol& symbol, bool includeParamsAndReturns = true);

/// Returns a markdown string for a function parameter, checking both `<symbol>/param/<idx>` and `FunctionDocumentation::parameters`
std::optional<std::string> printParameterDocumentation(const Luau::DocumentationDatabase& database, const Luau::DocumentationSymbol& symbol,
    size_t paramIndex, bool hasSelfArgName = false);

/// Returns a markdown string of moonwave-parsed comments, ending with a list of errors.
/// The tags in the comments add descriptions to the function's parameters and errors.
std::string printMoonwaveDocumentation(const std::vector<std::string>& comments, const FunctionDetails& function = {});

/// Get comments attached to a node (given the node's location)
std::vector<Luau::Comment> getCommentLocations(const Luau::SourceModule* module, const Luau::Location& node);

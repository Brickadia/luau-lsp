#pragma once
#include "Luau/Location.h"
#include "Luau/Module.h"
#include "Luau/Frontend.h"
#include "Protocol/SemanticTokens.hpp"

class TextDocument;
struct CommentReference;

struct SemanticToken
{
    Luau::Position start;
    Luau::Position end;
    lsp::SemanticTokenTypes tokenType;
    lsp::SemanticTokenModifiers tokenModifiers;
};

std::vector<SemanticToken> getSemanticTokens(const Luau::Frontend& frontend, const Luau::ModulePtr& module, const Luau::SourceModule* sourceModule);

/// Finds the tokens of a name written in backticks, one for each of its parts, or the one token of a script's path.
/// Empty if the name doesn't exist.
std::vector<SemanticToken> getReferenceTokens(const Luau::ScopePtr& scope, const CommentReference& reference);

/// Adds tokens for the types and variables named in backticks inside comments
void addCommentTokens(
    std::vector<SemanticToken>& tokens, const Luau::Module& module, const Luau::SourceModule& sourceModule, const TextDocument& textDocument);

#pragma once
#include <optional>
#include <string>
#include <vector>

#include "Luau/Module.h"
#include "Luau/Scope.h"
#include "LSP/LuauExt.hpp"

class TextDocument;

/// A name written in backticks inside a comment, such as `Foo`, `Module.Foo`, `Enum.Color.Red` or `Foo:Method`
struct CommentReference
{
    std::optional<std::string> prefix;
    /// The names between the prefix and the last one, such as `Color` in `Enum.Color.Red`
    std::vector<std::string> path;
    std::string name;
    /// Whether the last name comes after a colon instead of a dot
    bool isMethod = false;
    /// Whether it is the path of a script instead, such as `./define/define.luau`. The names are empty then.
    bool isFile = false;
    /// The location of the whole name, without the backticks
    Luau::Location location;

    std::string fullName() const;
};

struct ResolvedCommentType
{
    Luau::ScopePtr scope;
    /// The name the type's module was required as, if it comes from another module.
    /// Set even if the comment left it out.
    std::optional<std::string> prefix;
    Luau::TypeFun typeFun;
};

struct ResolvedCommentValue
{
    Luau::ScopePtr scope;
    /// The variable, or the one before the first dot if a property was named. Empty if that is a type.
    Luau::Symbol symbol;
    Luau::Binding binding;
    /// Whether the name before the first dot is a type, as in `Foo:Method`
    bool isTypeMember = false;
    /// The types of the names in the reference's path
    std::vector<Luau::TypeId> path;
    /// The property after the last dot. Holds several if the variable's type is a union, and none if there was no dot.
    std::vector<PropLookup> properties;

    Luau::TypeId type() const;
};

/// Finds everything in the module's comments that is written like a reference. The names might not exist.
std::vector<CommentReference> findCommentReferences(const Luau::SourceModule& sourceModule, const TextDocument& textDocument);

std::optional<CommentReference> findCommentReferenceAtPosition(
    const Luau::SourceModule& sourceModule, const TextDocument& textDocument, const Luau::Position& position);

/// Finds what is written like a reference in one line of text
std::vector<CommentReference> findReferencesInLine(const std::string& line);

/// Finds the type visible from the comment. A name without a prefix can also be a type exported by a required module,
/// as long as only one such type has that name.
std::optional<ResolvedCommentType> resolveCommentType(const Luau::Module& module, const CommentReference& reference);
std::optional<ResolvedCommentType> resolveCommentType(const Luau::ScopePtr& scope, const CommentReference& reference);

/// Finds the variable visible from the comment, or its property, or else the property of a type. Types take priority, so look for those first.
std::optional<ResolvedCommentValue> resolveCommentValue(const Luau::Module& module, const CommentReference& reference);
std::optional<ResolvedCommentValue> resolveCommentValue(const Luau::ScopePtr& scope, const CommentReference& reference);

/// Gives the names in backticks in a hover's text the same colors as in code, if they exist in one of the scopes, which are tried in order.
/// Only for clients that can show them, see `Client::coloredHover`.
std::string colorReferences(const std::string& markdown, const std::vector<Luau::ScopePtr>& scopes);

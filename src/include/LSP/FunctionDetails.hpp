#pragma once
#include <optional>
#include <string>
#include <vector>

#include "Luau/Ast.h"
#include "Luau/Location.h"

/// An error that a function can raise, as listed in its documentation
struct RaisedError
{
    /// The name of the constant that holds the message, or empty if the message has no name
    std::string name;
    /// Written in Markdown
    std::string description;
};

/// What the documentation of a function shows without it being written in a comment
struct FunctionDetails
{
    struct Parameter
    {
        std::string name;
        std::string type;
    };

    std::vector<Parameter> parameters;
    std::vector<RaisedError> errors;
};

/// Finds what a table field or local variable is declared with, given the location of its name.
/// Finds nothing if the module assigns another value to it.
Luau::AstExpr* findDeclaredValue(Luau::AstStatBlock* root, const Luau::Location& nameLocation);

/// Finds the literal that a table field or local variable is declared with, given the location of its name.
/// Finds nothing if the module assigns another value to it, as it is then not a constant.
Luau::AstExpr* findConstantValue(Luau::AstStatBlock* root, const Luau::Location& nameLocation);

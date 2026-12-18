#pragma once

#include <cstddef>
#include <string>
#include <string_view>

#include "nlohmann/json.hpp"

struct BoundedJsonSax : nlohmann::json::json_sax_t
{
    size_t maxDepth = 32;
    size_t maxNodes = 500000;
    size_t depth = 0;
    size_t nodes = 0;

    bool countNode()
    {
        return ++nodes <= maxNodes;
    }

    bool null() override
    {
        return countNode();
    }
    bool boolean(bool) override
    {
        return countNode();
    }
    bool number_integer(number_integer_t) override
    {
        return countNode();
    }
    bool number_unsigned(number_unsigned_t) override
    {
        return countNode();
    }
    bool number_float(number_float_t, const string_t&) override
    {
        return countNode();
    }
    bool string(string_t&) override
    {
        return countNode();
    }
    bool binary(binary_t&) override
    {
        return countNode();
    }
    bool start_object(std::size_t) override
    {
        return ++depth <= maxDepth && countNode();
    }
    bool key(string_t&) override
    {
        return countNode();
    }
    bool end_object() override
    {
        if (depth > 0)
            --depth;
        return true;
    }
    bool start_array(std::size_t) override
    {
        return ++depth <= maxDepth && countNode();
    }
    bool end_array() override
    {
        if (depth > 0)
            --depth;
        return true;
    }
    bool parse_error(std::size_t, const std::string&, const nlohmann::detail::exception&) override
    {
        return false;
    }
};

inline nlohmann::json parseJsonBounded(std::string_view input, size_t maxDepth = 32, size_t maxNodes = 500000)
{
    BoundedJsonSax validator;
    validator.maxDepth = maxDepth;
    validator.maxNodes = maxNodes;
    if (!nlohmann::json::sax_parse(input.begin(), input.end(), &validator))
        return nlohmann::json(nlohmann::json::value_t::discarded);
    return nlohmann::json::parse(input.begin(), input.end(), nullptr, /* allow_exceptions= */ false);
}

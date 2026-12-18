#pragma once
#include <stdexcept>
#include <string>
#include <vector>

#include "Catalog.hpp"

using Args = std::vector<std::string>;

// Wrong command syntax (exit code 2), as opposed to a failed operation.
struct UsageError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

TableDef requireTable(const Catalog& catalog, const std::string& name);

#pragma once
#include <functional>
#include <optional>

#include "Common.hpp"
#include "Storage.hpp"

struct Condition {
    int column = 0;
    DataType type = DataType::STRING;
    std::string op;
    std::string value;

    bool matches(const storage::Row& row) const;
};

// A leaf condition, or an and/or over its children.
struct Expr {
    enum class Kind { Leaf, And, Or };
    Kind kind = Kind::Leaf;
    Condition leaf;
    std::vector<Expr> children;

    bool matches(const storage::Row& row) const;
};

// No expression matches every row.
struct Filter {
    std::optional<Expr> root;

    bool active() const { return root.has_value(); }
    bool matches(const storage::Row& row) const { return !root || root->matches(row); }
};

// Index of `name`, or -1. In a joined table the columns are called
// "table.column", and the bare column name works if only one table has it.
int findColumn(const TableDef& table, const std::string& name);
int requireColumn(const TableDef& table, const std::string& name);

using Resolver = std::function<int(const std::string&)>;

// Parses an optional `<keyword> <expression>` at args[next] and advances `next`.
//   expression: term (or term)*    term: factor (and factor)*
//   factor:     ( expression )  |  <col> <op> <value>
// `resolve` maps a name to a column of `table`.
Filter parseExpression(const std::string& keyword, const Args& args, size_t& next,
                       const TableDef& table, const Resolver& resolve);
Filter parseWhere(const Args& args, size_t& next, const TableDef& table);

// For update and delete: nothing may follow the WHERE clause, so that a mistyped
// one can never widen to "all rows".
Filter parseFilter(const Args& args, size_t from, const TableDef& table);

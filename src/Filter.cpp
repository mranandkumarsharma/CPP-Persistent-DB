#include "Filter.hpp"

#include <algorithm>

#include "DataType.hpp"

bool Condition::matches(const storage::Row& row) const {
    const std::string& cell = row[column];
    if (op == "like") return cell.find(value) != std::string::npos;
    if (op == "=") return valuesEqual(type, cell, value);
    if (op == "!=") return !valuesEqual(type, cell, value);
    if (cell.empty()) return false;  // no value is neither above nor below
    const int order = compareValues(type, cell, value);
    if (op == "<") return order < 0;
    if (op == "<=") return order <= 0;
    if (op == ">") return order > 0;
    return order >= 0;
}

bool Expr::matches(const storage::Row& row) const {
    if (kind == Kind::Leaf) return leaf.matches(row);
    const auto test = [&](const Expr& child) { return child.matches(row); };
    return kind == Kind::And ? std::all_of(children.begin(), children.end(), test)
                             : std::any_of(children.begin(), children.end(), test);
}

int findColumn(const TableDef& table, const std::string& name) {
    int found = table.columnIndex(name);
    if (found >= 0 || name.find('.') != std::string::npos) return found;
    const std::string suffix = "." + name;
    for (size_t i = 0; i < table.columns.size(); ++i) {
        const std::string& full = table.columns[i].name;
        if (full.size() <= suffix.size() ||
            full.compare(full.size() - suffix.size(), suffix.size(), suffix) != 0) {
            continue;
        }
        if (found >= 0) {
            throw std::runtime_error("Ambiguous column: " + name + " (write it as table.column)");
        }
        found = static_cast<int>(i);
    }
    return found;
}

int requireColumn(const TableDef& table, const std::string& name) {
    const int index = findColumn(table, name);
    if (index < 0) throw std::runtime_error("Column not found: " + name);
    return index;
}

namespace {

constexpr int kMaxDepth = 64;

// The word forms avoid the operating system shell treating < and > as redirects.
std::string parseOperator(const std::string& op) {
    if (op == "=" || op == "like" || op == "!=" || op == "<" || op == "<=" || op == ">" ||
        op == ">=") {
        return op;
    }
    if (op == "ne") return "!=";
    if (op == "lt") return "<";
    if (op == "lte") return "<=";
    if (op == "gt") return ">";
    if (op == "gte") return ">=";
    throw UsageError("Unsupported operator: " + op);
}

struct Parser {
    const std::string& keyword;
    const Args& args;
    size_t& next;
    const TableDef& table;
    const Resolver& resolve;

    UsageError invalid() const {
        return UsageError("Invalid " + keyword + " clause. Use: " + keyword +
                          " <col> <op> <value> [and|or ...], with ( ) as separate words");
    }

    bool take(const char* word) {
        if (next >= args.size() || args[next] != word) return false;
        ++next;
        return true;
    }

    // One level of `and` or `or`; a single operand is returned as it is.
    Expr chain(const char* word, Expr::Kind kind, int depth) {
        const auto operand = [&] {
            return kind == Expr::Kind::Or ? chain("and", Expr::Kind::And, depth) : factor(depth);
        };
        Expr first = operand();
        if (!take(word)) return first;
        Expr result;
        result.kind = kind;
        result.children.push_back(std::move(first));
        do {
            result.children.push_back(operand());
        } while (take(word));
        return result;
    }

    Expr factor(int depth) {
        if (take("(")) {
            if (depth >= kMaxDepth) throw invalid();
            Expr inner = chain("or", Expr::Kind::Or, depth + 1);
            if (!take(")")) throw invalid();
            return inner;
        }
        if (args.size() - std::min(next, args.size()) < 3) throw invalid();
        Expr expr;
        Condition& c = expr.leaf;
        c.column = resolve(args[next]);
        c.type = table.columns[c.column].type;
        c.op = parseOperator(args[next + 1]);
        c.value = args[next + 2];
        const bool ordering = c.op[0] == '<' || c.op[0] == '>';
        if (ordering && (c.value.empty() || !isValidValue(c.type, c.value))) {
            throw std::runtime_error("Cannot compare column " + args[next] + " with: " + c.value);
        }
        next += 3;
        return expr;
    }
};

}  // namespace

Filter parseExpression(const std::string& keyword, const Args& args, size_t& next,
                       const TableDef& table, const Resolver& resolve) {
    Filter filter;
    Parser parser{keyword, args, next, table, resolve};
    if (parser.take(keyword.c_str())) filter.root = parser.chain("or", Expr::Kind::Or, 0);
    return filter;
}

Filter parseWhere(const Args& args, size_t& next, const TableDef& table) {
    return parseExpression("where", args, next, table,
                           [&](const std::string& name) { return requireColumn(table, name); });
}

Filter parseFilter(const Args& args, size_t from, const TableDef& table) {
    size_t next = from;
    const Filter filter = parseWhere(args, next, table);
    if (next != args.size()) throw UsageError("Unexpected argument: " + args[next]);
    return filter;
}

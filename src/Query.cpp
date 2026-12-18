#include "Query.hpp"

#include <algorithm>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <unordered_map>
#include <utility>

#include "DataType.hpp"
#include "Filter.hpp"
#include "Index.hpp"
#include "Storage.hpp"
#include "Utility.hpp"

using storage::Row;

// Display width in code points, so that UTF-8 text lines up.
size_t width(const std::string& s) {
    return std::count_if(s.begin(), s.end(), [](unsigned char c) { return (c & 0xC0) != 0x80; });
}

void printTable(const Row& header, const std::vector<Row>& rows) {
    std::vector<size_t> widths;
    for (const auto& h : header) widths.push_back(width(h));
    for (const auto& row : rows) {
        for (size_t i = 0; i < row.size(); ++i) widths[i] = std::max(widths[i], width(row[i]));
    }
    const auto separator = [&] {
        for (size_t w : widths) std::cout << '+' << std::string(w + 2, '-');
        std::cout << "+\n";
    };
    const auto line = [&](const Row& row) {
        for (size_t i = 0; i < row.size(); ++i) {
            std::cout << "| " << row[i] << std::string(widths[i] - width(row[i]) + 1, ' ');
        }
        std::cout << "|\n";
    };
    separator();
    line(header);
    separator();
    for (const auto& row : rows) line(row);
    separator();
}

namespace {

size_t parseLimit(const std::string& text) {
    if (text.empty() || text.size() > 9 || text.find_first_not_of("0123456789") != std::string::npos) {
        throw UsageError("limit needs a whole number: " + text);
    }
    return std::stoul(text);
}

// A table or join result together with its rows.
struct Relation {
    TableDef table;
    std::vector<Row> rows;
};

Relation loadRelation(const TableDef& table, bool qualify) {
    Relation relation{table, storage::readRows(table.name, table.columns.size())};
    if (qualify) {
        for (auto& col : relation.table.columns) col.name = table.name + "." + col.name;
    }
    return relation;
}

// The join columns implied by a foreign key, in either direction.
std::pair<int, int> foreignKeyJoin(const Relation& left, const std::vector<TableDef>& joined,
                                   const TableDef& right) {
    std::vector<std::pair<int, int>> matches;
    for (const auto& table : joined) {
        for (const auto& col : table.columns) {
            if (col.hasForeignKey && col.fkTable == right.name) {
                matches.emplace_back(left.table.columnIndex(table.name + "." + col.name),
                                     right.columnIndex(col.fkColumn));
            }
        }
        for (size_t i = 0; i < right.columns.size(); ++i) {
            const ColumnDef& col = right.columns[i];
            if (col.hasForeignKey && col.fkTable == table.name) {
                matches.emplace_back(left.table.columnIndex(table.name + "." + col.fkColumn),
                                     static_cast<int>(i));
            }
        }
    }
    if (matches.size() != 1 || matches[0].first < 0 || matches[0].second < 0) {
        throw std::runtime_error((matches.size() > 1 ? "Several foreign keys link to "
                                                     : "No foreign key links to ") +
                                 right.name + "; use: join " + right.name + " on <col> = <col>");
    }
    return matches[0];
}

// Hash join. With `keepUnmatched` (left join) the right-hand cells are empty.
Relation join(const Relation& left, const Relation& right, int leftColumn, int rightColumn,
              bool keepUnmatched) {
    const DataType type = left.table.columns[leftColumn].type;
    if (right.table.columns[rightColumn].type != type) {
        throw std::runtime_error("Cannot join columns of different types: " +
                                 left.table.columns[leftColumn].name + " and " +
                                 right.table.columns[rightColumn].name);
    }
    std::unordered_map<std::string, std::vector<const Row*>> index;
    for (const auto& row : right.rows) {
        if (!row[rightColumn].empty()) index[canonical(type, row[rightColumn])].push_back(&row);
    }

    Relation result{left.table, {}};
    result.table.columns.insert(result.table.columns.end(), right.table.columns.begin(),
                                right.table.columns.end());
    const Row none(right.table.columns.size());
    for (const auto& row : left.rows) {
        const auto found = row[leftColumn].empty()
                               ? index.end()
                               : index.find(canonical(type, row[leftColumn]));
        const auto emit = [&](const Row& other) {
            Row combined = row;
            combined.insert(combined.end(), other.begin(), other.end());
            result.rows.push_back(std::move(combined));
        };
        if (found != index.end()) {
            for (const Row* other : found->second) emit(*other);
        } else if (keepUnmatched) {
            emit(none);
        }
    }
    return result;
}

// Parses any number of `[left] join <table> [on <col> = <col>]` from args[next].
Relation parseJoins(const Args& args, size_t& next, const Catalog& catalog, const TableDef& first) {
    const auto joinAhead = [&] {
        return next < args.size() &&
               (args[next] == "join" ||
                (args[next] == "left" && next + 1 < args.size() && args[next + 1] == "join"));
    };
    if (!joinAhead()) return loadRelation(first, false);

    std::vector<TableDef> joined{first};
    Relation result = loadRelation(first, true);
    while (joinAhead()) {
        const bool keepUnmatched = args[next] == "left";
        next += keepUnmatched ? 2 : 1;
        if (next >= args.size()) throw UsageError("join needs a table name");
        const TableDef table = requireTable(catalog, args[next++]);
        for (const auto& other : joined) {
            if (other.name == table.name) {
                throw std::runtime_error("A table can appear only once: " + table.name);
            }
        }
        const Relation right = loadRelation(table, true);

        std::pair<int, int> on;
        if (next < args.size() && args[next] == "on") {
            if (args.size() - next < 4 || args[next + 2] != "=") {
                throw UsageError("Use: join <table> on <col> = <col>");
            }
            // The two columns may be written in either order.
            std::string a = args[next + 1], b = args[next + 3];
            if (findColumn(right.table, b) < 0) std::swap(a, b);
            on = {requireColumn(result.table, a), requireColumn(right.table, b)};
            next += 4;
        } else {
            on = foreignKeyJoin(result, joined, table);
        }
        result = join(result, right, on.first, on.second, keepUnmatched);
        joined.push_back(table);
    }
    return result;
}

// One column of an aggregated result: a grouped column or a function over a group.
struct Item {
    std::string function;  // empty for a plain column
    int column = -1;       // -1 for count(*)
    std::string label;
};

// Accepts "sum(age)" or "sum:age" (the latter needs no quoting in a shell).
std::optional<std::pair<std::string, std::string>> parseAggregate(const std::string& text) {
    std::string function, argument;
    const size_t open = text.find('(');
    const size_t colon = text.find(':');
    if (open != std::string::npos && text.back() == ')') {
        function = trim(text.substr(0, open));
        argument = trim(text.substr(open + 1, text.size() - open - 2));
    } else if (colon != std::string::npos) {
        function = trim(text.substr(0, colon));
        argument = trim(text.substr(colon + 1));
    } else {
        return std::nullopt;
    }
    if (function != "count" && function != "sum" && function != "avg" && function != "min" &&
        function != "max") {
        return std::nullopt;
    }
    return std::make_pair(function, argument);
}

Item parseItem(const std::string& text, const TableDef& table) {
    const auto aggregate = parseAggregate(text);
    if (!aggregate) {
        const int column = requireColumn(table, text);
        return {"", column, table.columns[column].name};
    }
    const auto& [function, argument] = *aggregate;
    const std::string label = function + "(" + argument + ")";
    if (argument == "*") {
        if (function != "count") throw UsageError("Only count can take *");
        return {function, -1, label};
    }
    const int column = requireColumn(table, argument);
    if ((function == "sum" || function == "avg") && table.columns[column].type == DataType::STRING) {
        throw std::runtime_error(function + " needs a numeric column: " + argument);
    }
    return {function, column, label};
}

std::string formatNumber(double value) {
    std::ostringstream out;
    out << std::setprecision(15) << value;
    return out.str();
}

DataType resultType(const Item& item, const TableDef& table) {
    if (item.function == "count") return DataType::INT;
    if (item.function == "avg") return DataType::FLOAT;
    return table.columns[item.column].type;
}

// Empty values are ignored; a function with nothing to work on gives "".
std::string evaluate(const Item& item, const TableDef& table, const std::vector<const Row*>& rows) {
    if (item.function.empty()) return (*rows.front())[item.column];
    if (item.column < 0) return std::to_string(rows.size());
    const DataType type = table.columns[item.column].type;
    std::vector<std::string> values;
    for (const Row* row : rows) {
        if (!(*row)[item.column].empty()) values.push_back((*row)[item.column]);
    }
    if (item.function == "count") return std::to_string(values.size());
    if (values.empty()) return "";
    if (item.function == "min" || item.function == "max") {
        const bool smallest = item.function == "min";
        return *std::min_element(values.begin(), values.end(), [&](const auto& a, const auto& b) {
            const int order = compareValues(type, a, b);
            return smallest ? order < 0 : order > 0;
        });
    }
    if (item.function == "sum" && type == DataType::INT) {
        long long total = 0;
        for (const auto& value : values) {
            const long long next = std::stoll(value);
            if ((next > 0 && total > std::numeric_limits<long long>::max() - next) ||
                (next < 0 && total < std::numeric_limits<long long>::min() - next)) {
                throw std::runtime_error("Integer overflow in " + item.label);
            }
            total += next;
        }
        return std::to_string(total);
    }
    double total = 0;
    for (const auto& value : values) total += std::stod(value);
    return formatNumber(item.function == "avg" ? total / static_cast<double>(values.size()) : total);
}

// Turns filtered rows into one row per group (or a single row without `group by`).
Relation aggregate(const TableDef& table, const std::vector<Row>& rows,
                   const std::vector<Item>& items, const std::vector<int>& groupBy) {
    for (const auto& item : items) {
        if (item.function.empty() &&
            std::find(groupBy.begin(), groupBy.end(), item.column) == groupBy.end()) {
            throw std::runtime_error("Column " + item.label + " must appear in group by");
        }
    }
    std::map<Row, size_t> seen;
    std::vector<std::vector<const Row*>> groups;  // in order of first appearance
    for (const auto& row : rows) {
        Row key;
        for (int c : groupBy) key.push_back(canonical(table.columns[c].type, row[c]));
        const auto found = seen.emplace(std::move(key), groups.size());
        if (found.second) groups.emplace_back();
        groups[found.first->second].push_back(&row);
    }
    if (groups.empty() && groupBy.empty()) groups.emplace_back();

    Relation result;
    for (const auto& item : items) {
        ColumnDef col;
        col.name = item.label;
        col.type = resultType(item, table);
        result.table.columns.push_back(col);
    }
    for (const auto& group : groups) {
        Row row;
        for (const auto& item : items) row.push_back(evaluate(item, table, group));
        result.rows.push_back(std::move(row));
    }
    return result;
}

bool startsJoin(const Args& args, size_t next) {
    return next < args.size() && (args[next] == "join" || args[next] == "left");
}

// The rows of a single table that may match, through an index when possible.
std::vector<Row> candidates(const TableDef& table, const Filter& filter, std::string* plan) {
    if (auto selection = indexes::select(table, filter)) {
        if (plan) {
            *plan = "index " + selection->plan + ": read " +
                    std::to_string(selection->rows.size()) + " row(s)";
        }
        return std::move(selection->rows);
    }
    auto rows = storage::readRows(table.name, table.columns.size());
    if (plan) *plan = "full scan: read " + std::to_string(rows.size()) + " row(s)";
    return rows;
}

// dikhao <table> [[left] join <t> [on a = b]]... [columns a,b] [where ...]
//        [group by a,b] [having ...] [order by col [asc|desc]] [limit n]
// With `plan`, describes how rows would be read instead of printing them.
void select(const Args& args, std::string* plan) {
    if (args.empty()) throw UsageError("dikhao needs a table name");
    const Catalog catalog = Catalog::load();
    const TableDef base = requireTable(catalog, args[0]);
    size_t next = 1;
    const bool joined = startsJoin(args, next);
    Relation relation = joined ? parseJoins(args, next, catalog, base) : Relation{base, {}};
    const TableDef& table = relation.table;
    const auto take = [&](const char* word) {
        if (next >= args.size() || args[next] != word) return false;
        ++next;
        return true;
    };
    const auto value = [&]() -> const std::string& {
        if (next >= args.size()) throw UsageError("Missing value after " + args[next - 1]);
        return args[next++];
    };

    std::vector<std::string> requested;
    if (take("columns")) {
        requested = split(value(), ',');
        if (requested.empty()) throw UsageError("columns needs at least one column name");
    }
    const Filter filter = parseWhere(args, next, table);
    std::vector<int> groupBy;
    if (take("group")) {
        if (!take("by")) throw UsageError("Use: group by <col>[,<col>]");
        for (const auto& name : split(value(), ',')) groupBy.push_back(requireColumn(table, name));
        if (groupBy.empty()) throw UsageError("group by needs a column");
    }

    if (!joined) {
        relation.rows = candidates(base, filter, plan);
    } else if (plan) {
        *plan = "hash join: all joined tables are read";
    }
    std::vector<Row> matches;
    for (auto& row : relation.rows) {
        if (filter.matches(row)) matches.push_back(std::move(row));
    }

    const bool grouped = !groupBy.empty() ||
                         std::any_of(requested.begin(), requested.end(), [](const auto& name) {
                             return parseAggregate(name).has_value();
                         });
    Relation source{table, {}};
    std::vector<int> columns;  // the columns of `source` to print
    std::vector<Item> items;
    if (grouped) {
        for (const auto& name : requested) items.push_back(parseItem(name, table));
        if (items.empty()) {
            for (int c : groupBy) items.push_back({"", c, table.columns[c].name});
            items.push_back({"count", -1, "count(*)"});
        }
        source = aggregate(table, matches, items, groupBy);
        for (size_t i = 0; i < items.size(); ++i) columns.push_back(static_cast<int>(i));
    } else {
        for (const auto& name : requested) columns.push_back(requireColumn(table, name));
        if (columns.empty()) {
            for (size_t i = 0; i < table.columns.size(); ++i) columns.push_back(static_cast<int>(i));
        }
        source.rows = std::move(matches);
    }

    // Finds a selected column of an aggregated result, for `having` and `order by`.
    const auto selected = [&](const std::string& name) {
        const Item wanted = parseItem(name, table);
        for (size_t i = 0; i < items.size(); ++i) {
            if (items[i].function == wanted.function && items[i].column == wanted.column) {
                return static_cast<int>(i);
            }
        }
        throw std::runtime_error("Not one of the selected columns: " + name);
    };
    if (next < args.size() && args[next] == "having") {
        if (!grouped) throw UsageError("having needs group by or an aggregate");
        const Filter having = parseExpression("having", args, next, source.table, selected);
        source.rows.erase(std::remove_if(source.rows.begin(), source.rows.end(),
                                         [&](const Row& row) { return !having.matches(row); }),
                          source.rows.end());
    }

    int orderBy = -1;
    bool descending = false;
    if (take("order")) {
        if (!take("by")) throw UsageError("Use: order by <col> [asc|desc]");
        const std::string& name = value();
        orderBy = grouped ? selected(name) : requireColumn(table, name);
        descending = take("desc");
        if (!descending) take("asc");
    }
    std::optional<size_t> limit;
    if (take("limit")) limit = parseLimit(value());
    if (next != args.size()) throw UsageError("Unexpected argument: " + args[next]);

    if (orderBy >= 0) {
        const DataType type = source.table.columns[orderBy].type;
        std::stable_sort(source.rows.begin(), source.rows.end(), [&](const Row& a, const Row& b) {
            const int order = compareValues(type, a[orderBy], b[orderBy]);
            return descending ? order > 0 : order < 0;
        });
    }
    if (limit && source.rows.size() > *limit) source.rows.resize(*limit);

    Row header;
    for (int c : columns) header.push_back(source.table.columns[c].name);
    std::vector<Row> output;
    for (const auto& row : source.rows) {
        Row projected;
        for (int c : columns) projected.push_back(row[c]);
        output.push_back(std::move(projected));
    }
    if (!plan) printTable(header, output);
}

}  // namespace

void selectRows(const Args& args) {
    select(args, nullptr);
}

void countRows(const Args& args) {
    if (args.empty()) throw UsageError("count needs a table name");
    const TableDef table = requireTable(Catalog::load(), args[0]);
    const Filter filter = parseFilter(args, 1, table);
    const auto rows = candidates(table, filter, nullptr);
    std::cout << std::count_if(rows.begin(), rows.end(),
                               [&](const Row& row) { return filter.matches(row); })
              << "\n";
}

void explainQuery(const Args& args) {
    if (args.size() < 2 || (args[0] != "dikhao" && args[0] != "count")) {
        throw UsageError("Use: explain (dikhao|count) <table> ...");
    }
    const Args rest(args.begin() + 1, args.end());
    std::string plan;
    if (args[0] == "dikhao") {
        select(rest, &plan);
    } else {
        const TableDef table = requireTable(Catalog::load(), rest[0]);
        candidates(table, parseFilter(rest, 1, table), &plan);
    }
    std::cout << plan << "\n";
}

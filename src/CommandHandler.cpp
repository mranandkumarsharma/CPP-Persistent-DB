#include "CommandHandler.hpp"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#ifdef _WIN32
  #include <io.h>
  #define isatty _isatty
  #define fileno _fileno
#else
  #include <unistd.h>
#endif

#include "Catalog.hpp"
#include "Storage.hpp"
#include "Utility.hpp"

namespace {

using Args = std::vector<std::string>;
using storage::Row;

struct UsageError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

const char* const kHelp =
    "Usage: cdb [--db <folder>] <command> [args...]\n"
    "  table_banao <table> <col:type[:pk][:notnull][:fk=tbl.col]> ...\n"
    "  insert_karo <table> <value> ...\n"
    "  dikhao <table> [[left] join <table> [on <col> = <col>]] [columns a,b] [where ...] [group by a,b] [order by <col> [asc|desc]] [limit <n>]\n"
    "  update_karo <table> change <col>=<value> [where ...]\n"
    "  delete_karo <table> [where ...]\n"
    "  describe_kro <table>\n"
    "  drop_kro_table <table>\n"
    "  count <table> [where ...]\n"
    "  import_csv <table> <file>\n"
    "  export_csv <table> <file>\n"
    "    columns may use count(*) count sum avg min max, also written sum:col\n"
    "  list_tables\n"
    "  shell                      interactive mode; also begin, commit, rollback\n"
    "  help | --version\n"
    "where <col> <op> <value> [and|or <col> <op> <value>]...\n"
    "  <op>: = != < <= > >= like  (or: ne lt lte gt gte)\n";

TableDef requireTable(const Catalog& catalog, const std::string& name) {
    auto table = catalog.getTable(name);
    if (!table) throw std::runtime_error("Table not found: " + name);
    return *table;
}

struct Condition {
    int column = 0;
    DataType type = DataType::STRING;
    std::string op;
    std::string value;

    bool matches(const Row& row) const {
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
};

// Conditions in "or of ands" form; empty matches every row.
struct Filter {
    std::vector<std::vector<Condition>> groups;

    bool active() const { return !groups.empty(); }
    bool matches(const Row& row) const {
        return !active() || std::any_of(groups.begin(), groups.end(), [&](const auto& group) {
            return std::all_of(group.begin(), group.end(),
                               [&](const Condition& c) { return c.matches(row); });
        });
    }
};

// Index of `name`, or -1. In a joined table the columns are called
// "table.column", and the bare column name works if only one table has it.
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

// Parses an optional `where <cond> [(and|or) <cond>]...` starting at args[next]
// and advances `next` past it. `and` binds tighter than `or`.
Filter parseWhere(const Args& args, size_t& next, const TableDef& table) {
    Filter filter;
    if (next >= args.size() || args[next] != "where") return filter;
    filter.groups.emplace_back();
    while (true) {
        ++next;  // past "where", "and" or "or"
        if (args.size() - next < 3) {
            throw UsageError("Invalid WHERE clause. Use: where <col> <op> <value> [and|or ...]");
        }
        Condition condition;
        condition.column = requireColumn(table, args[next]);
        condition.type = table.columns[condition.column].type;
        condition.op = parseOperator(args[next + 1]);
        condition.value = args[next + 2];
        const bool ordering = condition.op[0] == '<' || condition.op[0] == '>';
        if (ordering && (condition.value.empty() || !isValidValue(condition.type, condition.value))) {
            throw std::runtime_error("Cannot compare column " + args[next] + " with: " +
                                     condition.value);
        }
        filter.groups.back().push_back(condition);
        next += 3;
        if (next >= args.size() || (args[next] != "and" && args[next] != "or")) return filter;
        if (args[next] == "or") filter.groups.emplace_back();
    }
}

// For update and delete: nothing may follow the WHERE clause, so that a mistyped
// one can never widen to "all rows".
Filter parseFilter(const Args& args, size_t from, const TableDef& table) {
    size_t next = from;
    const Filter filter = parseWhere(args, next, table);
    if (next != args.size()) throw UsageError("Unexpected argument: " + args[next]);
    return filter;
}

// An empty value means "no value": allowed unless the column is pk or notnull.
void checkValue(const ColumnDef& col, const std::string& value) {
    if (value.find_first_of("\r\n") != std::string::npos) {
        throw std::runtime_error("Line breaks are not allowed in values: column " + col.name);
    }
    if (value.empty()) {
        if (col.notNull || col.isPrimaryKey) {
            throw std::runtime_error("Column '" + col.name + "' cannot be empty");
        }
    } else if (!isValidValue(col.type, value)) {
        throw std::runtime_error("Invalid " + toString(col.type) + " value for column '" +
                                 col.name + "': " + value);
    }
}

// Index of the distinct non-empty values in one column.
std::unordered_set<std::string> indexColumn(const std::vector<Row>& rows, int column, DataType type) {
    std::unordered_set<std::string> index;
    index.reserve(rows.size());
    for (const auto& row : rows) {
        if (!row[column].empty()) index.insert(canonical(type, row[column]));
    }
    return index;
}

// Primary key uniqueness for one column across all rows.
void checkUnique(const std::vector<Row>& rows, int column, const ColumnDef& col) {
    std::unordered_set<std::string> seen;
    seen.reserve(rows.size());
    for (const auto& row : rows) {
        if (!seen.insert(canonical(col.type, row[column])).second) {
            throw std::runtime_error("Duplicate primary key in column '" + col.name +
                                     "': " + row[column]);
        }
    }
}

// Every non-empty foreign key in `rows` must exist in the referenced column.
// `own` is the content the table being changed will have, for self-references.
void checkForeignKey(const Catalog& catalog, const TableDef& table, int column,
                     const std::vector<Row>& rows, const std::vector<Row>& own) {
    const ColumnDef& col = table.columns[column];
    if (!col.hasForeignKey) return;
    const TableDef target = requireTable(catalog, col.fkTable);
    const int targetColumn = target.columnIndex(col.fkColumn);
    if (targetColumn < 0) {
        throw std::runtime_error("FK references missing column: " + col.fkTable + "." +
                                 col.fkColumn);
    }
    const auto index = indexColumn(
        target.name == table.name ? own : storage::readRows(target.name, target.columns.size()),
        targetColumn, col.type);
    for (const auto& row : rows) {
        if (!row[column].empty() && !index.count(canonical(col.type, row[column]))) {
            throw std::runtime_error("Foreign key violation: " + row[column] + " not found in " +
                                     col.fkTable + "." + col.fkColumn);
        }
    }
}

// Rejects a change to `table` that would leave a referencing row without its parent.
void checkReferences(const Catalog& catalog, const TableDef& table, const std::vector<Row>& before,
                     const std::vector<Row>& after) {
    for (const auto& child : catalog.tables()) {
        for (size_t c = 0; c < child.columns.size(); ++c) {
            const ColumnDef& col = child.columns[c];
            if (!col.hasForeignKey || col.fkTable != table.name) continue;
            const int parent = table.columnIndex(col.fkColumn);
            if (parent < 0) continue;
            const auto childRows = child.name == table.name
                                       ? after
                                       : storage::readRows(child.name, child.columns.size());
            const auto old = indexColumn(before, parent, col.type);
            const auto kept = indexColumn(after, parent, col.type);
            for (const auto& row : childRows) {
                if (row[c].empty()) continue;
                const std::string key = canonical(col.type, row[c]);
                if (old.count(key) && !kept.count(key)) {
                    throw std::runtime_error("Foreign key violation: " + child.name + "." +
                                             col.name + " still references " + row[c]);
                }
            }
        }
    }
}

bool confirm(const std::string& question) {
    std::cout << question << " (yes/no): " << std::flush;
    std::string answer;
    return std::getline(std::cin, answer) && trim(answer) == "yes";
}

ColumnDef parseColumn(const std::string& spec) {
    const auto parts = split(spec, ':');
    if (parts.size() < 2) throw UsageError("Invalid column spec: " + spec);
    ColumnDef col;
    col.name = parts[0];
    if (!isIdentifier(col.name)) throw UsageError("Invalid column name: " + col.name);
    try {
        col.type = getDataType(parts[1]);
    } catch (const std::invalid_argument&) {
        throw UsageError("Invalid type in: " + spec);
    }
    for (size_t i = 2; i < parts.size(); ++i) {
        if (parts[i] == "pk") {
            col.isPrimaryKey = true;
        } else if (parts[i] == "notnull") {
            col.notNull = true;
        } else if (parts[i].rfind("fk=", 0) == 0) {
            const auto target = split(parts[i].substr(3), '.');
            if (target.size() != 2) throw UsageError("Invalid fk in: " + spec + " (use fk=Table.Column)");
            col.hasForeignKey = true;
            col.fkTable = target[0];
            col.fkColumn = target[1];
        } else {
            throw UsageError("Unknown modifier in: " + spec + " (use pk/notnull/fk=...)");
        }
    }
    return col;
}

void createTable(const Args& args) {
    if (args.size() < 2) throw UsageError("table_banao needs a table name and at least one column");
    TableDef table;
    table.name = args[0];
    if (!isIdentifier(table.name) || table.name == "catalog") {
        throw UsageError("Invalid table name: " + table.name);
    }

    std::set<std::string> names;
    int primaryKeys = 0;
    for (size_t i = 1; i < args.size(); ++i) {
        const ColumnDef col = parseColumn(args[i]);
        if (!names.insert(col.name).second) throw UsageError("Duplicate column: " + col.name);
        primaryKeys += col.isPrimaryKey;
        table.columns.push_back(col);
    }
    if (primaryKeys > 1) throw UsageError("Only one primary key column is supported");

    storage::Transaction transaction;
    Catalog catalog = Catalog::load();
    if (catalog.getTable(table.name)) {
        throw std::runtime_error("Table already exists: " + table.name);
    }
    for (const auto& col : table.columns) {
        if (!col.hasForeignKey) continue;
        const auto target = catalog.getTable(col.fkTable);
        if (!target) throw std::runtime_error("FK references missing table: " + col.fkTable);
        const int index = target->columnIndex(col.fkColumn);
        if (index < 0) {
            throw std::runtime_error("FK references missing column: " + col.fkTable + "." + col.fkColumn);
        }
        if (target->columns[index].type != col.type) {
            throw std::runtime_error("FK type mismatch for column: " + col.name);
        }
    }

    const std::string path = storage::dataPath(table.name);
    if (!storage::readFile(path).value_or("").empty()) {
        throw std::runtime_error("Refusing to overwrite existing data file: " + path);
    }
    storage::writeRows(table.name, {});
    catalog.addTable(table);
    catalog.save();
    transaction.commit();
    std::cout << "Table '" << table.name << "' created.\n";
}

// Validates `added` against the table and appends them, all or nothing.
void addRows(const Catalog& catalog, const TableDef& table, const std::vector<Row>& added) {
    auto rows = storage::readRows(table.name, table.columns.size());
    rows.insert(rows.end(), added.begin(), added.end());
    for (size_t i = 0; i < table.columns.size(); ++i) {
        const ColumnDef& col = table.columns[i];
        const int column = static_cast<int>(i);
        for (const auto& row : added) checkValue(col, row[i]);
        if (col.isPrimaryKey) checkUnique(rows, column, col);
        checkForeignKey(catalog, table, column, added, rows);
    }
    storage::writeRows(table.name, rows);
}

void checkWidth(const TableDef& table, const Row& row) {
    if (row.size() != table.columns.size()) {
        throw std::runtime_error("Expected " + std::to_string(table.columns.size()) +
                                 " values, got " + std::to_string(row.size()));
    }
}

void insertRow(const Args& args) {
    if (args.empty()) throw UsageError("insert_karo needs a table name");
    storage::Transaction transaction;
    const Catalog catalog = Catalog::load();
    const TableDef table = requireTable(catalog, args[0]);
    const Row row(args.begin() + 1, args.end());
    checkWidth(table, row);
    addRows(catalog, table, {row});
    transaction.commit();
    std::cout << "Inserted 1 row into '" << table.name << "'.\n";
}

void exportCsv(const Args& args) {
    if (args.size() != 2) throw UsageError("Use: export_csv <table> <file>");
    const TableDef table = requireTable(Catalog::load(), args[0]);
    if (std::filesystem::exists(args[1])) {
        throw std::runtime_error("File already exists: " + args[1]);
    }
    Row header;
    for (const auto& col : table.columns) header.push_back(col.name);
    const auto rows = storage::readRows(table.name, table.columns.size());
    std::string content = storage::encodeRow(header) + '\n';
    for (const auto& row : rows) content += storage::encodeRow(row) + '\n';
    storage::writeAtomically(args[1], content);
    std::cout << "Exported " << rows.size() << " row(s) to " << args[1] << ".\n";
}

// The first line names the columns, in any order. All rows are added, or none.
void importCsv(const Args& args) {
    if (args.size() != 2) throw UsageError("Use: import_csv <table> <file>");
    std::ifstream in(args[1], std::ios::binary);
    if (!in) throw std::runtime_error("Cannot open " + args[1]);

    storage::Transaction transaction;
    const Catalog catalog = Catalog::load();
    const TableDef table = requireTable(catalog, args[0]);
    std::vector<int> order;  // table column for each CSV column
    std::vector<Row> added;
    std::string line;
    for (size_t number = 1; std::getline(in, line); ++number) {
        if (number == 1 && line.rfind("\xEF\xBB\xBF", 0) == 0) line.erase(0, 3);
        if (trim(line).empty()) continue;
        const auto bad = [&](const std::string& why) {
            return std::runtime_error(args[1] + ":" + std::to_string(number) + ": " + why);
        };
        Row fields;
        if (!storage::decodeRow(line, fields)) throw bad("bad quoting (multi-line values are not supported)");
        if (fields.size() != table.columns.size()) throw bad("wrong number of values");
        if (order.empty()) {
            std::set<int> seen;
            for (const auto& name : fields) {
                const int column = table.columnIndex(name);
                if (column < 0 || !seen.insert(column).second) throw bad("unexpected column: " + name);
                order.push_back(column);
            }
            continue;
        }
        Row row(fields.size());
        for (size_t i = 0; i < fields.size(); ++i) row[order[i]] = fields[i];
        added.push_back(std::move(row));
    }
    if (order.empty()) throw std::runtime_error("No header line in " + args[1]);
    addRows(catalog, table, added);
    transaction.commit();
    std::cout << "Imported " << added.size() << " row(s) into '" << table.name << "'.\n";
}

void countRows(const Args& args) {
    if (args.empty()) throw UsageError("count needs a table name");
    const TableDef table = requireTable(Catalog::load(), args[0]);
    const Filter filter = parseFilter(args, 1, table);
    const auto rows = storage::readRows(table.name, table.columns.size());
    std::cout << std::count_if(rows.begin(), rows.end(),
                               [&](const Row& row) { return filter.matches(row); })
              << "\n";
}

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

// dikhao <table> [[left] join <t> [on a = b]]... [columns a,b] [where ...]
//        [order by col [asc|desc]] [limit n]
void selectRows(const Args& args) {
    if (args.empty()) throw UsageError("dikhao needs a table name");
    const Catalog catalog = Catalog::load();
    size_t next = 1;
    Relation relation = parseJoins(args, next, catalog, requireTable(catalog, args[0]));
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

    int orderBy = -1;
    bool descending = false;
    if (take("order")) {
        if (!take("by")) throw UsageError("Use: order by <col> [asc|desc]");
        const std::string& name = value();
        if (grouped) {
            const Item wanted = parseItem(name, table);
            for (size_t i = 0; i < items.size() && orderBy < 0; ++i) {
                if (items[i].function == wanted.function && items[i].column == wanted.column) {
                    orderBy = static_cast<int>(i);
                }
            }
            if (orderBy < 0) {
                throw std::runtime_error("order by needs one of the selected columns: " + name);
            }
        } else {
            orderBy = requireColumn(table, name);
        }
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
    printTable(header, output);
}

void listTables(const Args& args) {
    if (!args.empty()) throw UsageError("list_tables takes no arguments");
    std::set<std::string> names;
    const Catalog catalog = Catalog::load();
    for (const auto& table : catalog.tables()) names.insert(table.name);
    // Tables from early versions exist only as metadata/<name>.meta.
    for (const auto& name : storage::listFiles("metadata", ".meta")) {
        if (name != "catalog") names.insert(name);
    }
    for (const auto& name : names) std::cout << name << "\n";
}

void updateRows(const Args& args) {
    if (args.size() < 3 || args[1] != "change") {
        throw UsageError("Use: update_karo <table> change <col>=<value> [where ...]");
    }
    const size_t equals = args[2].find('=');
    if (equals == std::string::npos) throw UsageError("Invalid change format. Use <col>=<value>");
    const std::string column = trim(args[2].substr(0, equals));
    const std::string value = args[2].substr(equals + 1);

    storage::Transaction transaction;
    const Catalog catalog = Catalog::load();
    const TableDef table = requireTable(catalog, args[0]);
    const int index = table.columnIndex(column);
    if (index < 0) throw std::runtime_error("Column not found: " + column);
    const ColumnDef& col = table.columns[index];
    const Filter filter = parseFilter(args, 3, table);
    checkValue(col, value);

    const auto before = storage::readRows(table.name, table.columns.size());
    auto after = before;
    size_t count = 0;
    for (auto& row : after) {
        if (!filter.matches(row)) continue;
        row[index] = value;
        ++count;
    }
    if (count > 0) {
        if (col.isPrimaryKey) checkUnique(after, index, col);
        checkForeignKey(catalog, table, index, after, after);
        checkReferences(catalog, table, before, after);
        storage::writeRows(table.name, after);
    }
    transaction.commit();
    std::cout << "Updated " << count << " row(s).\n";
}

void deleteRows(const Args& args) {
    if (args.empty()) throw UsageError("delete_karo needs a table name");
    const Filter requested =
        parseFilter(args, 1, requireTable(Catalog::load(), args[0]));
    if (!requested.active() &&
        !confirm("Are you sure you want to delete ALL records from table '" + args[0] + "'?")) {
        std::cout << "Deletion cancelled.\n";
        return;
    }

    storage::Transaction transaction;
    const Catalog catalog = Catalog::load();
    const TableDef table = requireTable(catalog, args[0]);
    const Filter filter = parseFilter(args, 1, table);
    const auto before = storage::readRows(table.name, table.columns.size());
    std::vector<Row> after;
    for (const auto& row : before) {
        if (!filter.matches(row)) after.push_back(row);
    }
    if (after.size() != before.size()) {
        checkReferences(catalog, table, before, after);
        storage::writeRows(table.name, after);
    }
    transaction.commit();
    std::cout << "Deleted " << before.size() - after.size() << " row(s).\n";
}

void dropTable(const Args& args) {
    if (args.size() != 1) throw UsageError("Use: drop_kro_table <table>");
    const std::string& name = args[0];
    requireTable(Catalog::load(), name);
    if (!confirm("Are you sure you want to permanently delete the table '" + name + "'?")) {
        std::cout << "Table drop cancelled.\n";
        return;
    }

    storage::Transaction transaction;
    Catalog catalog = Catalog::load();
    requireTable(catalog, name);
    for (const auto& other : catalog.tables()) {
        for (const auto& col : other.columns) {
            if (other.name != name && col.hasForeignKey && col.fkTable == name) {
                throw std::runtime_error("Cannot drop '" + name + "': referenced by " +
                                         other.name + "." + col.name);
            }
        }
    }
    catalog.removeTable(name);
    catalog.save();
    storage::removeFile("metadata/" + name + ".meta");  // legacy schema, if any
    storage::removeFile(storage::dataPath(name));
    transaction.commit();
    std::cout << "Table '" << name << "' dropped.\n";
}

void describeTable(const Args& args) {
    if (args.size() != 1) throw UsageError("Use: describe_kro <table>");
    const TableDef table = requireTable(Catalog::load(), args[0]);
    std::vector<Row> rows;
    for (const auto& col : table.columns) {
        std::string constraints;
        if (col.isPrimaryKey) constraints += "pk ";
        if (col.notNull) constraints += "notnull ";
        if (col.hasForeignKey) constraints += "fk=" + col.fkTable + "." + col.fkColumn;
        rows.push_back({col.name, toString(col.type), trim(constraints)});
    }
    printTable({"Column Name", "Type", "Constraints"}, rows);
}

void dispatch(const std::string& command, const Args& args) {
    if (command == "table_banao") createTable(args);
    else if (command == "insert_karo") insertRow(args);
    else if (command == "dikhao") selectRows(args);
    else if (command == "update_karo") updateRows(args);
    else if (command == "delete_karo") deleteRows(args);
    else if (command == "drop_kro_table") dropTable(args);
    else if (command == "describe_kro") describeTable(args);
    else if (command == "list_tables") listTables(args);
    else if (command == "count") countRows(args);
    else if (command == "export_csv") exportCsv(args);
    else if (command == "import_csv") importCsv(args);
    else if (command == "help" || command == "--help") std::cout << kHelp;
    else if (command == "--version") std::cout << "cdb " << CDB_VERSION << "\n";
    else throw UsageError("Unknown command: " + command);
}

// Runs one command, reporting errors. Returns its exit code.
int run(const std::string& command, const Args& args) {
    try {
        // Reads lock too, so they never see a half-applied commit. Commands that
        // prompt take the lock themselves, after the answer.
        std::optional<storage::Transaction> reading;
        if ((command == "dikhao" || command == "describe_kro" || command == "list_tables" ||
             command == "count" || command == "export_csv") &&
            storage::exists()) {
            reading.emplace();
        }
        dispatch(command, args);
        if (reading) reading->commit();
        return 0;
    } catch (const UsageError& e) {
        std::cerr << "Error: " << e.what() << "\nRun 'cdb help' for usage.\n";
        return 2;
    } catch (const std::exception& e) {
        std::cerr << "Error: " << e.what() << "\n";
        return 1;
    }
}

// Reads commands until `exit` or end of input. Returns 1 if any command failed.
int shell() {
    const bool terminal = isatty(fileno(stdin)) != 0;
    if (terminal) std::cout << "Type 'help' for commands, 'exit' to quit.\n";
    int status = 0;
    std::string line;
    std::optional<storage::Transaction> transaction;
    while (true) {
        if (terminal) std::cout << "cdb> " << std::flush;
        if (!std::getline(std::cin, line)) break;
        Args words;
        try {
            words = tokenize(line);
        } catch (const std::invalid_argument& e) {
            std::cerr << "Error: " << e.what() << "\n";
            status = 1;
            continue;
        }
        if (words.empty()) continue;
        if (words[0] == "exit" || words[0] == "quit") break;
        const std::string& command = words[0];
        if (words.size() == 1 && (command == "begin" || command == "commit" || command == "rollback")) {
            try {
                if ((command == "begin") == transaction.has_value()) {
                    throw std::runtime_error(transaction ? "A transaction is already open"
                                                         : "No transaction is open");
                }
                if (command == "begin") {
                    transaction.emplace();
                } else {
                    if (command == "commit") transaction->commit();
                    transaction.reset();
                }
                std::cout << command << " ok\n";
            } catch (const std::exception& e) {
                std::cerr << "Error: " << e.what() << "\n";
                status = 1;
            }
        } else if (run(command, Args(words.begin() + 1, words.end())) != 0) {
            status = 1;
        }
        std::cout << std::flush;
    }
    if (transaction) {
        std::cerr << "Error: transaction not committed; changes discarded\n";
        status = 1;
    }
    return status;
}

}  // namespace

int CommandHandler::execute(int argc, char** argv) {
    if (argc > 2 && std::string(argv[1]) == "--db") {
        storage::setRoot(argv[2]);
        argc -= 2;
        argv += 2;
    }
    if (argc < 2) {
        std::cerr << kHelp;
        return 2;
    }
    if (std::string(argv[1]) == "shell" && argc == 2) return shell();
    return run(argv[1], Args(argv + 2, argv + argc));
}

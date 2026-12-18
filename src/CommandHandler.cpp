#include "CommandHandler.hpp"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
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
    "Usage: cdb <command> [args...]\n"
    "  table_banao <table> <col:type[:pk][:notnull][:fk=tbl.col]> ...\n"
    "  insert_karo <table> <value> ...\n"
    "  dikhao <table> [columns a,b] [where ...] [order by <col> [asc|desc]] [limit <n>]\n"
    "  update_karo <table> change <col>=<value> [where ...]\n"
    "  delete_karo <table> [where ...]\n"
    "  describe_kro <table>\n"
    "  drop_kro_table <table>\n"
    "  list_tables\n"
    "  shell                      interactive mode\n"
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

int requireColumn(const TableDef& table, const std::string& name) {
    const int index = table.columnIndex(name);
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

bool containsValue(const std::vector<Row>& rows, int column, DataType type,
                   const std::string& value) {
    return std::any_of(rows.begin(), rows.end(), [&](const Row& row) {
        return valuesEqual(type, row[column], value);
    });
}

// Primary key uniqueness for one column across all rows.
void checkUnique(const std::vector<Row>& rows, int column, const ColumnDef& col) {
    for (size_t i = 0; i < rows.size(); ++i) {
        for (size_t j = i + 1; j < rows.size(); ++j) {
            if (valuesEqual(col.type, rows[i][column], rows[j][column])) {
                throw std::runtime_error("Duplicate primary key in column '" + col.name +
                                         "': " + rows[j][column]);
            }
        }
    }
}

// Every non-empty foreign key in `rows` must exist in the referenced column.
void checkForeignKey(const Catalog& catalog, const ColumnDef& col, const std::vector<Row>& rows,
                     int column) {
    if (!col.hasForeignKey) return;
    const TableDef target = requireTable(catalog, col.fkTable);
    const int targetColumn = target.columnIndex(col.fkColumn);
    if (targetColumn < 0) {
        throw std::runtime_error("FK references missing column: " + col.fkTable + "." +
                                 col.fkColumn);
    }
    const auto targetRows = storage::readRows(target.name, target.columns.size());
    for (const auto& row : rows) {
        if (!row[column].empty() && !containsValue(targetRows, targetColumn, col.type, row[column])) {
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
            for (const auto& row : childRows) {
                if (row[c].empty()) continue;
                if (containsValue(before, parent, col.type, row[c]) &&
                    !containsValue(after, parent, col.type, row[c])) {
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

    storage::Lock lock;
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
    if (std::filesystem::exists(path) && std::filesystem::file_size(path) > 0) {
        throw std::runtime_error("Refusing to overwrite existing data file: " + path);
    }
    storage::writeRows(table.name, {});
    catalog.addTable(table);
    catalog.save();
    std::cout << "Table '" << table.name << "' created.\n";
}

void insertRow(const Args& args) {
    if (args.empty()) throw UsageError("insert_karo needs a table name");
    storage::Lock lock;
    const Catalog catalog = Catalog::load();
    const TableDef table = requireTable(catalog, args[0]);
    const Row row(args.begin() + 1, args.end());
    if (row.size() != table.columns.size()) {
        throw std::runtime_error("Expected " + std::to_string(table.columns.size()) +
                                 " values, got " + std::to_string(row.size()));
    }

    auto rows = storage::readRows(table.name, table.columns.size());
    rows.push_back(row);
    for (size_t i = 0; i < row.size(); ++i) {
        const ColumnDef& col = table.columns[i];
        checkValue(col, row[i]);
        if (col.isPrimaryKey &&
            std::any_of(rows.begin(), rows.end() - 1, [&](const Row& other) {
                return valuesEqual(col.type, other[i], row[i]);
            })) {
            throw std::runtime_error("Duplicate primary key in column '" + col.name + "': " + row[i]);
        }
    }
    for (size_t i = 0; i < row.size(); ++i) {
        const ColumnDef& col = table.columns[i];
        if (!col.hasForeignKey || row[i].empty()) continue;
        if (col.fkTable != table.name) {
            checkForeignKey(catalog, col, {row}, static_cast<int>(i));
            continue;
        }
        // Self-reference: `rows` already holds the new row, which may point at itself.
        const int target = table.columnIndex(col.fkColumn);
        if (target < 0 || !containsValue(rows, target, col.type, row[i])) {
            throw std::runtime_error("Foreign key violation: " + row[i] + " not found in " +
                                     col.fkTable + "." + col.fkColumn);
        }
    }
    storage::writeRows(table.name, rows);
    std::cout << "Inserted 1 row into '" << table.name << "'.\n";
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

// dikhao <table> [columns a,b] [where ...] [order by col [asc|desc]] [limit n]
void selectRows(const Args& args) {
    if (args.empty()) throw UsageError("dikhao needs a table name");
    const TableDef table = requireTable(Catalog::load(), args[0]);
    size_t next = 1;
    const auto take = [&](const char* word) {
        if (next >= args.size() || args[next] != word) return false;
        ++next;
        return true;
    };
    const auto value = [&]() -> const std::string& {
        if (next >= args.size()) throw UsageError("Missing value after " + args[next - 1]);
        return args[next++];
    };

    std::vector<int> columns;
    if (take("columns")) {
        for (const auto& name : split(value(), ',')) columns.push_back(requireColumn(table, name));
        if (columns.empty()) throw UsageError("columns needs at least one column name");
    } else {
        for (size_t i = 0; i < table.columns.size(); ++i) columns.push_back(static_cast<int>(i));
    }
    const Filter filter = parseWhere(args, next, table);

    int orderBy = -1;
    bool descending = false;
    if (take("order")) {
        if (!take("by")) throw UsageError("Use: order by <col> [asc|desc]");
        orderBy = requireColumn(table, value());
        descending = take("desc");
        if (!descending) take("asc");
    }
    std::optional<size_t> limit;
    if (take("limit")) limit = parseLimit(value());
    if (next != args.size()) throw UsageError("Unexpected argument: " + args[next]);

    std::vector<Row> matches;
    for (auto& row : storage::readRows(table.name, table.columns.size())) {
        if (filter.matches(row)) matches.push_back(std::move(row));
    }
    if (orderBy >= 0) {
        const DataType type = table.columns[orderBy].type;
        std::stable_sort(matches.begin(), matches.end(), [&](const Row& a, const Row& b) {
            const int order = compareValues(type, a[orderBy], b[orderBy]);
            return descending ? order > 0 : order < 0;
        });
    }
    if (limit && matches.size() > *limit) matches.resize(*limit);

    Row header;
    for (int c : columns) header.push_back(table.columns[c].name);
    std::vector<Row> output;
    for (const auto& row : matches) {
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
    if (std::filesystem::is_directory("metadata")) {
        for (const auto& entry : std::filesystem::directory_iterator("metadata")) {
            const auto& path = entry.path();
            if (path.extension() == ".meta" && path.stem() != "catalog") {
                names.insert(path.stem().string());
            }
        }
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

    storage::Lock lock;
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
        if (col.hasForeignKey) {
            if (col.fkTable == table.name) {
                const int target = table.columnIndex(col.fkColumn);
                if (!value.empty() && !containsValue(after, target, col.type, value)) {
                    throw std::runtime_error("Foreign key violation: " + value + " not found");
                }
            } else {
                checkForeignKey(catalog, col, {Row{value}}, 0);
            }
        }
        checkReferences(catalog, table, before, after);
        storage::writeRows(table.name, after);
    }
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

    storage::Lock lock;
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

    storage::Lock lock;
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
    std::filesystem::remove("metadata/" + name + ".meta");  // legacy schema, if any
    std::filesystem::remove(storage::dataPath(name));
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
    else if (command == "help" || command == "--help") std::cout << kHelp;
    else if (command == "--version") std::cout << "cdb " << CDB_VERSION << "\n";
    else throw UsageError("Unknown command: " + command);
}

// Runs one command, reporting errors. Returns its exit code.
int run(const std::string& command, const Args& args) {
    try {
        dispatch(command, args);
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
        if (run(words[0], Args(words.begin() + 1, words.end())) != 0) status = 1;
        std::cout << std::flush;
    }
    return status;
}

}  // namespace

int CommandHandler::execute(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << kHelp;
        return 2;
    }
    if (std::string(argv[1]) == "shell" && argc == 2) return shell();
    return run(argv[1], Args(argv + 2, argv + argc));
}

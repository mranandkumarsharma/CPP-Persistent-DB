#include "CommandHandler.hpp"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_set>
#include <vector>

#ifdef _WIN32
  #include <io.h>
  #define isatty _isatty
  #define fileno _fileno
#else
  #include <unistd.h>
#endif

#include "Catalog.hpp"
#include "Common.hpp"
#include "Filter.hpp"
#include "Index.hpp"
#include "Query.hpp"
#include "Storage.hpp"
#include "Utility.hpp"

using storage::Row;

TableDef requireTable(const Catalog& catalog, const std::string& name) {
    auto table = catalog.getTable(name);
    if (!table) throw std::runtime_error("Table not found: " + name);
    return *table;
}

namespace {


const char* const kHelp =
    "Usage: cdb [--db <folder>] <command> [args...]\n"
    "  table_banao <table> <col:type[:pk][:notnull][:fk=tbl.col]> ...\n"
    "  insert_karo <table> <value> ...\n"
    "  dikhao <table> [[left] join <table> [on <col> = <col>]] [columns a,b] [where ...]\n"
    "                 [group by a,b] [having ...] [order by <col> [asc|desc]] [limit <n>]\n"
    "  update_karo <table> change <col>=<value> [where ...]\n"
    "  delete_karo <table> [where ...]\n"
    "  describe_kro <table>\n"
    "  drop_kro_table <table>\n"
    "  count <table> [where ...]\n"
    "  import_csv <table> <file>\n"
    "  export_csv <table> <file>\n"
    "    columns may use count(*) count sum avg min max, also written sum:col\n"
    "  add_column <table> <col:type> | rename_column <table> <old> <new>\n"
    "  drop_column <table> <col>\n"
    "  explain (dikhao|count) <table> ...\n"
    "  list_tables\n"
    "  shell                      interactive mode; also begin, commit, rollback\n"
    "  help | --version\n"
    "where <col> <op> <value> [and|or ...]   ( ) group, as separate words\n"
    "  <op>: = != < <= > >= like  (or: ne lt lte gt gte)\n";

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

std::set<std::string> tableNames(const Catalog& catalog) {
    std::set<std::string> names;
    for (const auto& table : catalog.tables()) names.insert(table.name);
    // Tables from early versions exist only as metadata/<name>.meta.
    for (const auto& name : storage::listFiles("metadata", ".meta")) {
        if (name != "catalog") names.insert(name);
    }
    return names;
}

void createTable(const Args& args) {
    if (args.size() < 2) throw UsageError("table_banao needs a table name and at least one column");
    TableDef table;
    table.name = args[0];
    if (!isIdentifier(table.name) || sameIgnoringCase(table.name, "catalog")) {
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
    // Many disks take "Users" and "users" for the same file.
    for (const auto& name : tableNames(catalog)) {
        if (sameIgnoringCase(name, table.name)) {
            throw std::runtime_error("Table already exists: " + name);
        }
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
    storage::writeAtomically(args[1], content, storage::Kind::Export);
    std::cout << "Exported " << rows.size() << " row(s) to " << args[1] << ".\n";
}

// The first line names the columns, in any order. All rows are added, or none.
void importCsv(const Args& args) {
    if (args.size() != 2) throw UsageError("Use: import_csv <table> <file>");
    std::istringstream in(storage::readWhole(args[1]));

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

void listTables(const Args& args) {
    if (!args.empty()) throw UsageError("list_tables takes no arguments");
    for (const auto& name : tableNames(Catalog::load())) std::cout << name << "\n";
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

void renameReferences(Catalog& catalog, const std::string& table, const std::string& from,
                      const std::string& to) {
    for (auto& other : catalog.tables()) {
        for (auto& col : other.columns) {
            if (col.hasForeignKey && col.fkTable == table && col.fkColumn == from) col.fkColumn = to;
        }
    }
}

// Saves a changed definition, moving a table from the legacy format if needed.
void saveTable(Catalog& catalog, const TableDef& table) {
    auto& tables = catalog.tables();
    const auto found = std::find_if(tables.begin(), tables.end(),
                                    [&](const TableDef& t) { return t.name == table.name; });
    if (found != tables.end()) {
        *found = table;
    } else {
        tables.push_back(table);
        storage::removeFile("metadata/" + table.name + ".meta");
    }
    catalog.save();
}

void addColumn(const Args& args) {
    if (args.size() != 2) throw UsageError("Use: add_column <table> <col:type[:notnull][:fk=tbl.col]>");
    const ColumnDef col = parseColumn(args[1]);
    if (col.isPrimaryKey) {
        throw std::runtime_error("A primary key can only be set when the table is created");
    }
    storage::Transaction transaction;
    Catalog catalog = Catalog::load();
    TableDef table = requireTable(catalog, args[0]);
    if (table.columnIndex(col.name) >= 0) throw std::runtime_error("Column already exists: " + col.name);
    auto rows = storage::readRows(table.name, table.columns.size());
    if (col.notNull && !rows.empty()) {
        throw std::runtime_error("A notnull column cannot be added to a table that has rows");
    }
    if (col.hasForeignKey) {
        const TableDef target = requireTable(catalog, col.fkTable);
        const int column = target.columnIndex(col.fkColumn);
        if (column < 0 || target.columns[column].type != col.type) {
            throw std::runtime_error("Invalid foreign key for column: " + col.name);
        }
    }
    for (auto& row : rows) row.emplace_back();
    table.columns.push_back(col);
    storage::writeRows(table.name, rows);
    saveTable(catalog, table);
    transaction.commit();
    std::cout << "Added column '" << col.name << "'.\n";
}

void renameColumn(const Args& args) {
    if (args.size() != 3) throw UsageError("Use: rename_column <table> <old> <new>");
    if (!isIdentifier(args[2])) throw UsageError("Invalid column name: " + args[2]);
    storage::Transaction transaction;
    Catalog catalog = Catalog::load();
    TableDef table = requireTable(catalog, args[0]);
    const int column = table.columnIndex(args[1]);
    if (column < 0) throw std::runtime_error("Column not found: " + args[1]);
    if (table.columnIndex(args[2]) >= 0) throw std::runtime_error("Column already exists: " + args[2]);
    table.columns[column].name = args[2];
    // Same content, but it makes the indexes, which are named after columns, be built again.
    storage::writeRows(table.name, storage::readRows(table.name, table.columns.size()));
    saveTable(catalog, table);
    renameReferences(catalog, table.name, args[1], args[2]);
    catalog.save();
    transaction.commit();
    std::cout << "Renamed '" << args[1] << "' to '" << args[2] << "'.\n";
}

void dropColumn(const Args& args) {
    if (args.size() != 2) throw UsageError("Use: drop_column <table> <col>");
    requireTable(Catalog::load(), args[0]);
    if (!confirm("Permanently delete column '" + args[1] + "' and its values?")) {
        std::cout << "Column drop cancelled.\n";
        return;
    }
    storage::Transaction transaction;
    Catalog catalog = Catalog::load();
    TableDef table = requireTable(catalog, args[0]);
    const int column = table.columnIndex(args[1]);
    if (column < 0) throw std::runtime_error("Column not found: " + args[1]);
    if (table.columns.size() == 1) throw std::runtime_error("A table needs at least one column");
    for (const auto& other : catalog.tables()) {
        for (const auto& col : other.columns) {
            if (col.hasForeignKey && col.fkTable == table.name && col.fkColumn == args[1]) {
                throw std::runtime_error("Referenced by " + other.name + "." + col.name);
            }
        }
    }
    auto rows = storage::readRows(table.name, table.columns.size());
    for (auto& row : rows) row.erase(row.begin() + column);
    table.columns.erase(table.columns.begin() + column);
    storage::writeRows(table.name, rows);
    saveTable(catalog, table);
    transaction.commit();
    std::cout << "Dropped column '" << args[1] << "'.\n";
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
    else if (command == "explain") explainQuery(args);
    else if (command == "add_column") addColumn(args);
    else if (command == "rename_column") renameColumn(args);
    else if (command == "drop_column") dropColumn(args);
    else if (command == "export_csv") exportCsv(args);
    else if (command == "import_csv") importCsv(args);
    else if (command == "help" || command == "--help") std::cout << kHelp;
    else if (command == "--version") std::cout << "cdb " << CDB_VERSION << "\n";
    else throw UsageError("Unknown command: " + command);
}

// Rebuilds indexes after a change. The change is already saved, so a failure
// here is only a warning: queries fall back to reading the whole table.
void refreshIndexes() {
    try {
        storage::Transaction lock;  // no other command may write meanwhile
        indexes::refresh(Catalog::load());
    } catch (const std::exception& e) {
        std::cerr << "Warning: could not update indexes: " << e.what() << "\n";
    }
}

bool changesData(const std::string& command) {
    static const std::set<std::string> commands = {
        "table_banao", "insert_karo", "update_karo", "delete_karo", "import_csv",
        "add_column",  "rename_column", "drop_column"};
    return commands.count(command) > 0;
}

// Runs one command, reporting errors. Returns its exit code.
int run(const std::string& command, const Args& args, bool inTransaction = false) {
    try {
        // Reads lock too, so they never see a half-applied commit. Commands that
        // prompt take the lock themselves, after the answer.
        std::optional<storage::Transaction> reading;
        if ((command == "dikhao" || command == "describe_kro" || command == "list_tables" ||
             command == "count" || command == "explain" || command == "export_csv") &&
            storage::exists()) {
            reading.emplace();
        }
        dispatch(command, args);
        if (reading) reading->commit();
        // Inside `begin`, this happens once, at `commit`.
        if (changesData(command) && !inTransaction) refreshIndexes();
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
                    const bool saved = command == "commit";
                    if (saved) transaction->commit();
                    transaction.reset();
                    if (saved) refreshIndexes();
                }
                std::cout << command << " ok\n";
            } catch (const storage::UnfinishedCommit& e) {
                transaction.reset();
                std::cerr << "Error: " << e.what() << "\n";
                status = 1;
            } catch (const std::exception& e) {
                std::cerr << "Error: " << e.what() << "\n";
                status = 1;
            }
        } else if (run(command, Args(words.begin() + 1, words.end()), transaction.has_value()) != 0) {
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

#pragma once
#include <optional>
#include <string>
#include <vector>

#include "DataType.hpp"

struct ColumnDef {
    std::string name;
    DataType type = DataType::STRING;
    bool isPrimaryKey = false;
    bool notNull = false;
    bool hasForeignKey = false;
    std::string fkTable;
    std::string fkColumn;
};

struct TableDef {
    std::string name;
    std::vector<ColumnDef> columns;

    // Index of the named column, or -1.
    int columnIndex(const std::string& column) const;
};

// Table metadata, persisted in metadata/catalog.meta. Tables created by early
// versions (metadata/<table>.meta, JSON) are still readable.
class Catalog {
public:
    // Throws std::runtime_error if the catalog is corrupt.
    static Catalog load();
    // Atomically replaces the catalog file; throws on failure.
    void save() const;

    bool addTable(const TableDef& table);  // false if it already exists
    void removeTable(const std::string& name);
    std::optional<TableDef> getTable(const std::string& name) const;
    const std::vector<TableDef>& tables() const { return tables_; }
    std::vector<TableDef>& tables() { return tables_; }

private:
    std::vector<TableDef> tables_;

    static std::string serialize(const Catalog& catalog);
    static Catalog parse(const std::string& text);
    static std::optional<TableDef> loadLegacy(const std::string& name);
};

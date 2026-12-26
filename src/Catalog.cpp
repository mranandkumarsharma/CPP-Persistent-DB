#include "Catalog.hpp"

#include <algorithm>
#include <sstream>
#include <stdexcept>

#include <nlohmann/json.hpp>

#include "Storage.hpp"
#include "Utility.hpp"

namespace {

const char* const kCatalogPath = "metadata/catalog.meta";

[[noreturn]] void corrupt(size_t line, const std::string& why) {
    throw std::runtime_error(std::string(kCatalogPath) + ":" + std::to_string(line) + ": " + why);
}

}  // namespace

int TableDef::columnIndex(const std::string& column) const {
    for (size_t i = 0; i < columns.size(); ++i) {
        if (columns[i].name == column) return static_cast<int>(i);
    }
    return -1;
}

// Format:
//   [table orders]
//   col order_id INT pk
//   col user_id INT notnull fk=users.id
//   end
std::string Catalog::serialize(const Catalog& catalog) {
    std::ostringstream out;
    for (const auto& table : catalog.tables_) {
        out << "[table " << table.name << "]\n";
        for (const auto& col : table.columns) {
            out << "col " << col.name << " " << toString(col.type);
            if (col.isPrimaryKey) out << " pk";
            if (col.notNull) out << " notnull";
            if (col.hasForeignKey) out << " fk=" << col.fkTable << "." << col.fkColumn;
            out << "\n";
        }
        out << "end\n";
    }
    return out.str();
}

// Strict on purpose: anything skipped here would be lost on the next save().
Catalog Catalog::parse(const std::string& text) {
    Catalog catalog;
    std::istringstream in(text);
    std::string line;
    TableDef current;
    bool inTable = false;
    size_t number = 0;

    while (std::getline(in, line)) {
        ++number;
        line = trim(line);
        if (line.empty()) continue;

        if (line.rfind("[table ", 0) == 0 && line.back() == ']') {
            if (inTable) corrupt(number, "missing 'end'");
            inTable = true;
            current = TableDef{};
            current.name = trim(line.substr(7, line.size() - 8));
            if (!isSafeName(current.name)) corrupt(number, "invalid table name");
        } else if (line == "end" && inTable) {
            catalog.tables_.push_back(current);
            inTable = false;
        } else if (line.rfind("col ", 0) == 0 && inTable) {
            std::istringstream fields(line.substr(4));
            ColumnDef col;
            std::string type, flag;
            if (!(fields >> col.name >> type)) corrupt(number, "incomplete column");
            try {
                col.type = getDataType(type);
            } catch (const std::invalid_argument& e) {
                corrupt(number, e.what());
            }
            while (fields >> flag) {
                const size_t dot = flag.find('.');
                if (flag == "pk") {
                    col.isPrimaryKey = true;
                } else if (flag == "notnull") {
                    col.notNull = true;
                } else if (flag.rfind("fk=", 0) == 0 && dot != std::string::npos) {
                    col.hasForeignKey = true;
                    col.fkTable = flag.substr(3, dot - 3);
                    col.fkColumn = flag.substr(dot + 1);
                } else {
                    corrupt(number, "unknown column flag '" + flag + "'");
                }
            }
            current.columns.push_back(col);
        } else {
            corrupt(number, "unexpected line");
        }
    }
    if (inTable) corrupt(number, "missing 'end'");
    return catalog;
}

std::optional<TableDef> Catalog::loadLegacy(const std::string& name) {
    if (!isSafeName(name) || name == "catalog") return std::nullopt;
    const auto content = storage::readFile("metadata/" + name + ".meta");
    if (!content) return std::nullopt;
    try {
        const auto json = nlohmann::json::parse(*content);
        TableDef table;
        table.name = name;
        for (const auto& item : json.at("columns")) {
            ColumnDef col;
            col.name = item.at("name").get<std::string>();
            col.type = getDataType(item.at("type").get<std::string>());
            table.columns.push_back(col);
        }
        return table;
    } catch (const std::exception& e) {
        throw std::runtime_error("Corrupt schema file for table '" + name + "': " + e.what());
    }
}

Catalog Catalog::load() {
    const auto content = storage::readFile(kCatalogPath);
    return content ? parse(*content) : Catalog{};
}

void Catalog::save() const {
    const std::string text = serialize(*this);
    // Early versions allowed names that this format cannot hold, such as "first name".
    // Written as they are, they would make every table unreadable.
    for (const auto& table : tables_) {
        for (const auto& col : table.columns) {
            if (col.name.empty() || col.name.find_first_of(" \t\r\n\v\f") != std::string::npos) {
                throw std::runtime_error("Column '" + col.name + "' of table '" + table.name +
                                         "' must be renamed first (rename_column): names cannot hold spaces");
            }
        }
    }
    storage::writeFile(kCatalogPath, text);
}

bool Catalog::addTable(const TableDef& table) {
    if (getTable(table.name)) return false;
    tables_.push_back(table);
    return true;
}

void Catalog::removeTable(const std::string& name) {
    tables_.erase(std::remove_if(tables_.begin(), tables_.end(),
                                 [&](const TableDef& t) { return t.name == name; }),
                  tables_.end());
}

std::optional<TableDef> Catalog::getTable(const std::string& name) const {
    for (const auto& table : tables_) {
        if (table.name == name) return table;
    }
    return loadLegacy(name);
}

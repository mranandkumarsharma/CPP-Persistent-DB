#include "Index.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>

#include "DataType.hpp"
#include "Utility.hpp"

namespace fs = std::filesystem;

namespace indexes {
namespace {

// Layout: magic, data size, data mtime, entry count, one position per entry,
// then the entries (key length, key, row offset) in key order.
const char kMagic[8] = {'C', 'D', 'B', 'I', 'D', 'X', '1', '\n'};
constexpr uint64_t kHeader = 32;

struct Stamp {
    uint64_t size = 0;
    int64_t modified = 0;
};

std::string indexPath(const std::string& table, const std::string& column) {
    return "data/" + table + "." + column + ".idx";
}

std::optional<Stamp> stampOf(const std::string& table) {
    std::error_code error;
    const fs::path path = storage::fullPath(storage::dataPath(table));
    const auto size = fs::file_size(path, error);
    if (error) return std::nullopt;
    const auto modified = fs::last_write_time(path, error);
    if (error) return std::nullopt;
    return Stamp{size, static_cast<int64_t>(modified.time_since_epoch().count())};
}

template <typename T>
void put(std::string& out, T value) {
    out.append(reinterpret_cast<const char*>(&value), sizeof value);
}

template <typename T>
bool get(std::istream& in, T& value) {
    return static_cast<bool>(in.read(reinterpret_cast<char*>(&value), sizeof value));
}

struct Entry {
    std::string key;
    uint64_t offset;
};

bool indexable(const TableDef& table, int column) {
    const std::string& name = table.columns[column].name;
    // On many disks t.a.idx and t.A.idx are the same file.
    const auto same = [&](const ColumnDef& other) { return sameIgnoringCase(other.name, name); };
    return isIdentifier(table.name) && isIdentifier(name) &&
           std::count_if(table.columns.begin(), table.columns.end(), same) == 1;
}

// Writes one index from the (value, row offset) pairs of a column.
void save(const std::string& path, DataType type, const Stamp& stamp, std::vector<Entry>& entries) {
    std::sort(entries.begin(), entries.end(), [&](const Entry& a, const Entry& b) {
        const int order = compareValues(type, a.key, b.key);
        return order != 0 ? order < 0 : a.offset < b.offset;
    });

    std::string content(kMagic, sizeof kMagic);
    put(content, stamp.size);
    put(content, stamp.modified);
    put(content, static_cast<uint64_t>(entries.size()));
    uint64_t position = kHeader + entries.size() * sizeof(uint64_t);
    for (const auto& e : entries) {
        put(content, position);
        position += sizeof(uint32_t) + e.key.size() + sizeof(uint64_t);
    }
    for (const auto& e : entries) {
        put(content, static_cast<uint32_t>(e.key.size()));
        content += e.key;
        put(content, e.offset);
    }
    storage::writeAtomically(storage::fullPath(path), content, storage::Kind::Index);
}

// Reads the data file once and writes an index for each of `columns`. A column
// holding a value of the wrong type cannot be ordered, so it gets none.
void build(const TableDef& table, const std::vector<int>& columns) {
    const auto stamp = stampOf(table.name);
    if (!stamp || columns.empty()) return;
    std::ifstream data(storage::fullPath(storage::dataPath(table.name)), std::ios::binary);
    if (!data) return;

    std::vector<std::vector<Entry>> entries(columns.size());
    std::vector<bool> usable(columns.size(), true);
    std::string line;
    storage::Row row;
    uint64_t offset = 0;
    while (std::getline(data, line)) {
        const uint64_t start = offset;
        offset += line.size() + 1;
        if (trim(line).empty()) continue;
        // A bad row makes the normal scan report it, with its line number.
        if (!storage::decodeRow(line, row) || row.size() != table.columns.size()) return;
        for (size_t i = 0; i < columns.size(); ++i) {
            const DataType type = table.columns[columns[i]].type;
            const std::string& value = row[columns[i]];
            if (value.empty()) continue;  // never matched by = < > on a value
            if (!isValidValue(type, value)) usable[i] = false;
            else entries[i].push_back({canonical(type, value), start});
        }
    }
    if (offset < stamp->size) return;  // the disk failed before the end
    for (size_t i = 0; i < columns.size(); ++i) {
        const ColumnDef& col = table.columns[columns[i]];
        if (usable[i]) save(indexPath(table.name, col.name), col.type, *stamp, entries[i]);
    }
}

class Reader {
public:
    // Fails unless the index exists and matches the data file.
    bool open(const std::string& path, const Stamp& data) {
        in_.open(storage::fullPath(path), std::ios::binary);
        char magic[sizeof kMagic];
        Stamp built;
        if (!in_ || !in_.read(magic, sizeof magic) || std::memcmp(magic, kMagic, sizeof magic) != 0 ||
            !get(in_, built.size) || !get(in_, built.modified) || !get(in_, count_)) {
            return false;
        }
        dataSize_ = data.size;
        return built.size == data.size && built.modified == data.modified && count_ <= data.size;
    }

    uint64_t count() const { return count_; }

    bool entry(uint64_t i, Entry& out) {
        uint64_t position = 0;
        uint32_t length = 0;
        in_.seekg(static_cast<std::streamoff>(kHeader + i * sizeof(uint64_t)));
        if (!get(in_, position)) return false;
        in_.seekg(static_cast<std::streamoff>(position));
        if (!get(in_, length) || length > dataSize_) return false;
        out.key.resize(length);
        return in_.read(out.key.data(), length) && get(in_, out.offset) && out.offset < dataSize_;
    }

    // First entry not before `value` (or, if `after`, the first one after it).
    bool bound(DataType type, const std::string& value, bool after, uint64_t& result) {
        uint64_t low = 0, high = count_;
        Entry e;
        while (low < high) {
            const uint64_t middle = low + (high - low) / 2;
            if (!entry(middle, e)) return false;
            const int order = compareValues(type, e.key, value);
            if (order < 0 || (after && order == 0)) {
                low = middle + 1;
            } else {
                high = middle;
            }
        }
        result = low;
        return true;
    }

private:
    std::ifstream in_;
    uint64_t count_ = 0;
    uint64_t dataSize_ = 0;
};

struct Plan {
    std::set<uint64_t> offsets;
    std::set<std::string> columns;
};

std::optional<Plan> planLeaf(const TableDef& table, const Stamp& stamp, const Condition& c) {
    const std::string& op = c.op;
    if (op == "like" || op == "!=" || c.value.empty() || !isValidValue(c.type, c.value) ||
        !indexable(table, c.column)) {
        return std::nullopt;
    }
    const std::string& column = table.columns[c.column].name;
    const std::string path = indexPath(table.name, column);

    std::optional<Reader> reader(std::in_place);
    if (!reader->open(path, stamp)) {
        reader.reset();  // close before replacing the file
        try {
            build(table, {c.column});  // the data file was changed outside cdb
        } catch (const std::runtime_error&) {
            return std::nullopt;  // e.g. a read-only folder: scan instead
        }
        reader.emplace();
        if (!reader->open(path, stamp)) return std::nullopt;
    }

    const std::string key = canonical(c.type, c.value);
    uint64_t first = 0, last = reader->count();
    bool ok = true;
    if (op == "=" || op == ">=") ok = reader->bound(c.type, key, false, first);
    if (op == ">") ok = reader->bound(c.type, key, true, first);
    if (ok && (op == "=" || op == "<=")) ok = reader->bound(c.type, key, true, last);
    if (ok && op == "<") ok = reader->bound(c.type, key, false, last);
    // Most of the table: a plain scan is cheaper than that many seeks.
    if (!ok || (last - first) > reader->count() / 3 + 8) return std::nullopt;

    Plan plan;
    Entry e;
    for (uint64_t i = first; i < last; ++i) {
        if (!reader->entry(i, e)) return std::nullopt;
        plan.offsets.insert(e.offset);
    }
    plan.columns.insert(table.name + "." + column);
    return plan;
}

// `and` needs one indexed branch (the most selective); `or` needs all of them.
std::optional<Plan> plan(const TableDef& table, const Stamp& stamp, const Expr& expr) {
    if (expr.kind == Expr::Kind::Leaf) return planLeaf(table, stamp, expr.leaf);
    std::optional<Plan> result;
    for (const auto& child : expr.children) {
        auto part = plan(table, stamp, child);
        if (expr.kind == Expr::Kind::And) {
            if (part && (!result || part->offsets.size() < result->offsets.size())) result = part;
        } else {
            if (!part) return std::nullopt;
            if (!result) result.emplace();
            result->offsets.insert(part->offsets.begin(), part->offsets.end());
            result->columns.insert(part->columns.begin(), part->columns.end());
        }
    }
    return result;
}

}  // namespace

// Removes every index of `table` whose column is not in `keep`.
void removeExcept(const std::string& table, const std::set<std::string>& keep) {
    const fs::path directory = storage::fullPath("data");
    if (!fs::is_directory(directory)) return;
    std::vector<fs::path> found;
    for (const auto& entry : fs::directory_iterator(directory)) {
        const std::string name = entry.path().filename().string();
        if (entry.path().extension() == ".idx" && name.rfind(table + ".", 0) == 0 &&
            !keep.count(entry.path().stem().string().substr(table.size() + 1))) {
            found.push_back(entry.path());
        }
    }
    for (const auto& path : found) fs::remove(path);
}

void refresh(const Catalog& catalog) {
    for (const auto& table : catalog.tables()) {
        const auto stamp = stampOf(table.name);
        if (!stamp) continue;
        std::set<std::string> columns;
        std::vector<int> stale;
        for (size_t i = 0; i < table.columns.size(); ++i) {
            const int column = static_cast<int>(i);
            if (!indexable(table, column)) continue;
            columns.insert(table.columns[i].name);
            Reader reader;
            if (!reader.open(indexPath(table.name, table.columns[i].name), *stamp)) {
                stale.push_back(column);
            }
        }
        removeExcept(table.name, columns);
        build(table, stale);
    }
}

std::optional<Selection> select(const TableDef& table, const Filter& filter) {
    // Uncommitted rows are not in the index, so a changed table is scanned.
    if (!filter.active() || storage::isPending(storage::dataPath(table.name))) return std::nullopt;
    const auto stamp = stampOf(table.name);
    if (!stamp) return std::nullopt;
    const auto found = plan(table, *stamp, *filter.root);
    if (!found) return std::nullopt;

    std::ifstream data(storage::fullPath(storage::dataPath(table.name)), std::ios::binary);
    Selection selection;
    std::string line;
    for (const uint64_t offset : found->offsets) {
        data.seekg(static_cast<std::streamoff>(offset));
        storage::Row row;
        if (!std::getline(data, line) || !storage::decodeRow(line, row) ||
            row.size() != table.columns.size()) {
            return std::nullopt;
        }
        selection.rows.push_back(std::move(row));
    }
    for (const auto& column : found->columns) {
        selection.plan += (selection.plan.empty() ? "" : ", ") + column;
    }
    return selection;
}

}  // namespace indexes

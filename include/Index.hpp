#pragma once
#include <optional>
#include <string>
#include <vector>

#include "Catalog.hpp"
#include "Filter.hpp"

// Sorted on-disk indexes (data/<table>.<column>.idx), one per column, that let a
// query read only the rows it needs. They are maintained automatically and are
// derived from the data file: deleting one never loses data.
namespace indexes {

// Brings every index of every table up to date. Cheap when nothing changed.
// (Storage removes the indexes of a table just before its data changes.)
void refresh(const Catalog& catalog);

struct Selection {
    std::vector<storage::Row> rows;  // candidates, in file order
    std::string plan;                // which indexes were used
};

// Rows that might match, read through indexes, or nothing if the table must be
// scanned. The caller still applies the whole filter to the result.
std::optional<Selection> select(const TableDef& table, const Filter& filter);

}  // namespace indexes

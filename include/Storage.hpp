#pragma once
#include <string>
#include <vector>

namespace storage {

using Row = std::vector<std::string>;

std::string dataPath(const std::string& table);

// CSV encoding of one row (without the newline).
std::string encodeRow(const Row& row);
// False if the line has an unterminated or badly closed quote.
bool decodeRow(const std::string& line, Row& row);

// Reads all rows. Throws rather than skipping a bad row, so that a later
// rewrite can never silently discard data.
std::vector<Row> readRows(const std::string& table, size_t columns);
void writeRows(const std::string& table, const std::vector<Row>& rows);

// Write to a temporary file, flush it to disk, then rename over `path`.
void writeAtomically(const std::string& path, const std::string& content);

// Exclusive inter-process lock on the database in the current directory.
class Lock {
public:
    Lock();
    ~Lock();
    Lock(const Lock&) = delete;
    Lock& operator=(const Lock&) = delete;

private:
    int fd_ = -1;
};

}  // namespace storage

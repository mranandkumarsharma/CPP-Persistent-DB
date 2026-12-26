#pragma once
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace storage {

using Row = std::vector<std::string>;

// Folder holding data/ and metadata/. Defaults to the current directory.
void setRoot(const std::string& directory);

// Paths below are relative to the root. Inside a transaction, reads see the
// pending changes and writes are held back until commit().
std::optional<std::string> readFile(const std::string& path);
void writeFile(const std::string& path, const std::string& content);
void removeFile(const std::string& path);
// Names (without extension) of the files in `directory` with `extension`.
std::vector<std::string> listFiles(const std::string& directory, const std::string& extension);

std::string dataPath(const std::string& table);
// Where a path relative to the root is on disk.
std::string fullPath(const std::string& path);
// True if the open transaction has changed this file.
bool isPending(const std::string& path);

// CSV encoding of one row (without the newline).
std::string encodeRow(const Row& row);
// False if the line has an unterminated or badly closed quote.
bool decodeRow(const std::string& line, Row& row);

// Reads all rows. Throws rather than skipping a bad row, so that a later
// rewrite can never silently discard data.
std::vector<Row> readRows(const std::string& table, size_t columns);
void writeRows(const std::string& table, const std::vector<Row>& rows);

// The paths of these two are used as given (not relative to the root).

// Throws if any part cannot be read.
std::string readWhole(const std::string& path);

// Index: may be lost in a power cut. Export: fails if the temporary file exists.
enum class Kind { Database, Index, Export };
// Writes to a temporary file, flushes it to disk, then renames it over `path`.
void writeAtomically(const std::string& path, const std::string& content, Kind kind = Kind::Database);

// The commit is in the journal but could not be carried out yet: it can no longer
// be undone, and the next command finishes it.
struct UnfinishedCommit : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// A transaction holds an exclusive inter-process lock on the database. Changes
// become visible together at commit(); a journal lets an interrupted commit be
// finished by the next command. Destroying it without commit() discards them.
class Transaction {
public:
    Transaction();
    ~Transaction();
    Transaction(const Transaction&) = delete;
    Transaction& operator=(const Transaction&) = delete;
    void commit();

private:
    bool outer_ = false;  // false when nested inside another transaction
    bool done_ = false;
    std::vector<std::pair<std::string, std::optional<std::string>>> snapshot_;
};

// Whether a database exists under the root (so that reads need not create one).
bool exists();

}  // namespace storage

#include "Storage.hpp"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>

#include <fcntl.h>
#include <sys/stat.h>
#ifdef _WIN32
  #ifndef NOMINMAX
    #define NOMINMAX
  #endif
  #include <io.h>
  #include <sys/locking.h>
  #include <windows.h>
#else
  #include <sys/file.h>
  #include <unistd.h>
#endif

#include "Utility.hpp"

namespace storage {


namespace {

namespace fs = std::filesystem;

const char* const kJournal = "metadata/journal";

std::string root = ".";
int lockDepth = 0;
int lockFd = -1;
// Pending changes of the open transaction; an empty optional means "delete".
std::map<std::string, std::optional<std::string>> pending;

std::runtime_error ioError(const std::string& what, const std::string& path) {
    return std::runtime_error(what + " " + path + ": " + std::strerror(errno));
}

std::string full(const std::string& path) {
    return (fs::path(root) / path).string();
}

std::optional<std::string> readDisk(const std::string& path) {
    if (!fs::exists(full(path))) return std::nullopt;
    std::ifstream in(full(path), std::ios::binary);
    if (!in) throw std::runtime_error("Cannot read " + full(path));
    std::ostringstream buffer;
    buffer << in.rdbuf();
    if (in.bad()) throw std::runtime_error("Error while reading " + full(path));
    return buffer.str();
}

void apply(const std::string& path, const std::optional<std::string>& content) {
    if (content) {
        writeAtomically(full(path), *content);
    } else {
        fs::remove(full(path));
    }
}

// Journal records may only name files that the database itself writes.
bool isDatabasePath(const std::string& path) {
    const size_t slash = path.find('/');
    if (slash == std::string::npos) return false;
    const std::string directory = path.substr(0, slash);
    return (directory == "data" || directory == "metadata") && isSafeName(path.substr(slash + 1));
}

// Format: "W <bytes> <path>\n<content>\n" or "D <path>\n" records, then "end\n".
std::string encodeJournal() {
    std::string out;
    for (const auto& [path, content] : pending) {
        if (content) {
            out += "W " + std::to_string(content->size()) + " " + path + "\n" + *content + "\n";
        } else {
            out += "D " + path + "\n";
        }
    }
    return out + "end\n";
}

// Finishes a commit that was interrupted after its journal was written.
void recover() {
    const auto journal = readDisk(kJournal);
    if (!journal) return;
    const auto damaged = [] {
        return std::runtime_error("Damaged journal " + full(kJournal) + "; nothing was changed");
    };
    std::vector<std::pair<std::string, std::optional<std::string>>> changes;
    std::istringstream in(*journal);
    std::string line;
    bool complete = false;
    while (std::getline(in, line)) {
        if (line == "end") {
            complete = true;
            break;
        }
        std::istringstream header(line);
        std::string kind, path, content;
        size_t size = 0;
        header >> kind;
        if (kind == "W" && header >> size && size <= journal->size()) {
            header >> std::ws;
            std::getline(header, path);
            content.resize(size);
            if (!in.read(content.data(), static_cast<std::streamsize>(size)) || in.get() != '\n') {
                throw damaged();
            }
            changes.emplace_back(path, content);
        } else if (kind == "D") {
            header >> std::ws;
            std::getline(header, path);
            changes.emplace_back(path, std::nullopt);
        } else {
            throw damaged();
        }
        if (!isDatabasePath(path)) throw damaged();
    }
    if (!complete) throw damaged();
    for (const auto& [path, content] : changes) apply(path, content);
    fs::remove(full(kJournal));
}

void acquire() {
    if (lockDepth++ > 0) return;
    try {
        fs::create_directories(full("metadata"));
        const std::string path = full("metadata/.lock");
#ifdef _WIN32
        lockFd = _open(path.c_str(), _O_CREAT | _O_RDWR, _S_IREAD | _S_IWRITE);
        if (lockFd < 0 || _locking(lockFd, _LK_LOCK, 1) != 0) throw ioError("Cannot lock", path);
#else
        lockFd = open(path.c_str(), O_CREAT | O_RDWR, 0644);
        if (lockFd < 0 || flock(lockFd, LOCK_EX) != 0) throw ioError("Cannot lock", path);
#endif
        recover();
    } catch (...) {
        --lockDepth;
        throw;
    }
}

void release() {
    if (--lockDepth > 0 || lockFd < 0) return;
    // Closing the descriptor releases the lock.
#ifdef _WIN32
    _close(lockFd);
#else
    close(lockFd);
#endif
    lockFd = -1;
}

}  // namespace

std::string fullPath(const std::string& path) {
    return full(path);
}

bool isPending(const std::string& path) {
    return pending.count(path) > 0;
}

void setRoot(const std::string& directory) {
    root = directory;
}

std::optional<std::string> readFile(const std::string& path) {
    const auto change = pending.find(path);
    return change != pending.end() ? change->second : readDisk(path);
}

void writeFile(const std::string& path, const std::string& content) {
    Transaction transaction;
    pending[path] = content;
    transaction.commit();
}

void removeFile(const std::string& path) {
    Transaction transaction;
    pending[path] = std::nullopt;
    transaction.commit();
}

std::vector<std::string> listFiles(const std::string& directory, const std::string& extension) {
    std::set<std::string> names;
    if (fs::is_directory(full(directory))) {
        for (const auto& entry : fs::directory_iterator(full(directory))) {
            if (entry.path().extension() == extension) names.insert(entry.path().stem().string());
        }
    }
    for (const auto& [path, content] : pending) {
        const fs::path file(path);
        if (file.parent_path() != directory || file.extension() != extension) continue;
        if (content) {
            names.insert(file.stem().string());
        } else {
            names.erase(file.stem().string());
        }
    }
    return {names.begin(), names.end()};
}

bool exists() {
    return fs::is_directory(full("metadata"));
}

std::string dataPath(const std::string& table) {
    return "data/" + table + ".dat";
}

std::string encodeRow(const Row& row) {
    std::string line;
    for (size_t i = 0; i < row.size(); ++i) {
        const std::string& v = row[i];
        if (i) line += ',';
        const bool quote = v.find_first_of(",\"") != std::string::npos || trim(v) != v ||
                           (v.empty() && row.size() == 1);
        if (!quote) {
            line += v;
            continue;
        }
        line += '"';
        for (char c : v) {
            if (c == '"') line += '"';
            line += c;
        }
        line += '"';
    }
    return line;
}

bool decodeRow(const std::string& line, Row& row) {
    row.clear();
    size_t i = 0;
    while (true) {
        while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) ++i;
        std::string field;
        if (i < line.size() && line[i] == '"') {
            bool closed = false;
            for (++i; i < line.size(); ++i) {
                if (line[i] != '"') {
                    field += line[i];
                } else if (i + 1 < line.size() && line[i + 1] == '"') {
                    field += '"';
                    ++i;
                } else {
                    closed = true;
                    ++i;
                    break;
                }
            }
            while (i < line.size() && (line[i] == ' ' || line[i] == '\t' || line[i] == '\r')) ++i;
            if (!closed || (i < line.size() && line[i] != ',')) return false;
        } else {
            size_t end = line.find(',', i);
            if (end == std::string::npos) end = line.size();
            field = trim(line.substr(i, end - i));
            i = end;
        }
        row.push_back(field);
        if (i >= line.size()) return true;
        ++i;  // skip the comma
    }
}

std::vector<Row> readRows(const std::string& table, size_t columns) {
    const std::string path = dataPath(table);
    const auto content = readFile(path);
    if (!content) throw std::runtime_error("Cannot open data file " + full(path));
    std::istringstream in(*content);

    std::vector<Row> rows;
    std::string line;
    for (size_t number = 1; std::getline(in, line); ++number) {
        if (trim(line).empty()) continue;
        Row row;
        if (!decodeRow(line, row) || row.size() != columns) {
            throw std::runtime_error(
                "Malformed row at " + path + ":" + std::to_string(number) +
                " (nothing was changed). Fix that line by hand: a value containing a comma "
                "must be in double quotes, like \"Doe, Jane\"");
        }
        rows.push_back(std::move(row));
    }
    return rows;
}

void writeRows(const std::string& table, const std::vector<Row>& rows) {
    std::string content;
    for (const auto& row : rows) content += encodeRow(row) + '\n';
    writeFile(dataPath(table), content);
}

void writeAtomically(const std::string& path, const std::string& content) {
    const fs::path parent = fs::path(path).parent_path();
    if (!parent.empty()) fs::create_directories(parent);
    const std::string temp = path + ".tmp";

    std::FILE* file = std::fopen(temp.c_str(), "wb");
    if (!file) throw ioError("Cannot create", temp);
    bool ok = std::fwrite(content.data(), 1, content.size(), file) == content.size() &&
              std::fflush(file) == 0;
#ifdef _WIN32
    ok = ok && _commit(_fileno(file)) == 0;
#else
    ok = ok && fsync(fileno(file)) == 0;
#endif
    ok = std::fclose(file) == 0 && ok;

#ifdef _WIN32
    ok = ok && MoveFileExA(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
#else
    ok = ok && std::rename(temp.c_str(), path.c_str()) == 0;
#endif
    if (!ok) {
        const auto error = ioError("Cannot write", path);
        std::remove(temp.c_str());
        throw error;
    }
#ifndef _WIN32
    // Make the rename itself durable.
    const int directory = open(parent.empty() ? "." : parent.string().c_str(), O_RDONLY);
    if (directory >= 0) {
        fsync(directory);
        close(directory);
    }
#endif
}

Transaction::Transaction() {
    acquire();
    outer_ = lockDepth == 1;
    snapshot_.assign(pending.begin(), pending.end());
}

void Transaction::commit() {
    done_ = true;
    if (!outer_ || pending.empty()) return;
    // A single file is replaced atomically anyway; several need the journal.
    const bool journal = pending.size() > 1;
    if (journal) writeAtomically(full(kJournal), encodeJournal());
    for (const auto& [path, content] : pending) apply(path, content);
    if (journal) fs::remove(full(kJournal));
    pending.clear();
}

Transaction::~Transaction() {
    // Undo only what this level staged and did not commit.
    if (!done_) pending = {snapshot_.begin(), snapshot_.end()};
    if (outer_) pending.clear();
    release();
}

}  // namespace storage

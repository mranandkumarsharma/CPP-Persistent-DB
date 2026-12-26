#include "Storage.hpp"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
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
    return readWhole(full(path));
}

// Sends a written file to the disk. `ordered` only guarantees that it gets there
// before anything written later, which is enough before a rename and much faster.
bool flush(int fd, bool ordered) {
#ifdef _WIN32
    (void)ordered;
    return _commit(fd) == 0;
#else
  #ifdef __APPLE__
    // Here fsync alone may leave the data in the drive's own cache.
    if (fcntl(fd, ordered ? F_BARRIERFSYNC : F_FULLFSYNC) == 0) return true;
  #else
    (void)ordered;
  #endif
    return fsync(fd) == 0;
#endif
}

// Makes renames, new files and removals in a folder survive a power cut.
void flushDirectory(const fs::path& directory) {
#ifdef _WIN32
    (void)directory;
#else
    const int fd = open(directory.empty() ? "." : directory.string().c_str(), O_RDONLY);
    if (fd < 0) return;
    flush(fd, false);
    close(fd);
#endif
}

void makeDirectories(const fs::path& directory) {
    if (directory.empty() || fs::is_directory(directory)) return;
    makeDirectories(directory.parent_path());
    if (fs::create_directory(directory)) flushDirectory(directory.parent_path());
}

void removeDurably(const std::string& path) {
    if (fs::remove(path)) flushDirectory(fs::path(path).parent_path());
}

// An index describes one version of a data file, and file times can be too coarse
// to tell two versions apart. So the indexes go before the file changes.
void removeIndexes(const std::string& path) {
    const fs::path file = full(path);
    if (file.extension() != ".dat" || !fs::is_directory(file.parent_path())) return;
    const std::string prefix = file.stem().string() + ".";
    std::vector<fs::path> found;
    for (const auto& entry : fs::directory_iterator(file.parent_path())) {
        if (entry.path().extension() == ".idx" &&
            entry.path().filename().string().rfind(prefix, 0) == 0) {
            found.push_back(entry.path());
        }
    }
    for (const auto& index : found) fs::remove(index);
}

void applyChange(const std::string& path, const std::optional<std::string>& content) {
    removeIndexes(path);
    if (content) {
        writeAtomically(full(path), *content);
    } else {
        fs::remove(full(path) + ".tmp");  // left behind if a write was killed
        removeDurably(full(path));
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
    for (const auto& [path, content] : changes) applyChange(path, content);
    removeDurably(full(kJournal));
}

void closeLock() {
    if (lockFd < 0) return;
    // Closing the descriptor releases the lock.
#ifdef _WIN32
    _close(lockFd);
#else
    close(lockFd);
#endif
    lockFd = -1;
}

void acquire() {
    if (lockDepth++ > 0) return;
    try {
        makeDirectories(full("metadata"));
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
        closeLock();  // or the next command in this shell would wait for it for ever
        throw;
    }
}

void release() {
    if (--lockDepth == 0) closeLock();
}

}  // namespace

std::string readWhole(const std::string& path) {
    const std::unique_ptr<std::FILE, int (*)(std::FILE*)> file(std::fopen(path.c_str(), "rb"), &std::fclose);
    if (!file) throw ioError("Cannot open", path);
    std::string content;
    std::vector<char> chunk(1 << 16);
    size_t count = 0;
    while ((count = std::fread(chunk.data(), 1, chunk.size(), file.get())) > 0) {
        content.append(chunk.data(), count);
    }
    // Without this check a failing disk would look like a shorter file, and the
    // next change would write only the part that could be read.
    if (std::ferror(file.get())) throw ioError("Cannot read", path);
    return content;
}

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

void writeAtomically(const std::string& path, const std::string& content, Kind kind) {
    const fs::path parent = fs::path(path).parent_path();
    makeDirectories(parent);
    const std::string temp = path + ".tmp";

    std::FILE* file = std::fopen(temp.c_str(), kind == Kind::Export ? "wbx" : "wb");
    if (!file) throw ioError("Cannot create", temp);
#ifdef _WIN32
    const int fd = _fileno(file);
#else
    const int fd = fileno(file);
    struct stat old;
    if (stat(path.c_str(), &old) == 0) fchmod(fd, old.st_mode & 07777);  // keep who may read it
#endif
    bool ok = std::fwrite(content.data(), 1, content.size(), file) == content.size() &&
              std::fflush(file) == 0 && flush(fd, true);
    ok = std::fclose(file) == 0 && ok;

#ifdef _WIN32
    ok = ok && MoveFileExA(temp.c_str(), path.c_str(),
                           MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
    ok = ok && std::rename(temp.c_str(), path.c_str()) == 0;
#endif
    if (!ok) {
        const auto error = ioError("Cannot write", path);
        std::remove(temp.c_str());
        throw error;
    }
    if (kind != Kind::Index) flushDirectory(parent);  // a lost index is built again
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
    if (pending.size() == 1) {
        applyChange(pending.begin()->first, pending.begin()->second);
        pending.clear();
        return;
    }
    writeAtomically(full(kJournal), encodeJournal());
    // From here on the change will happen, now or in recover().
    try {
        for (const auto& [path, content] : pending) applyChange(path, content);
        // If the journal came back after a power cut, it would undo later changes.
        removeDurably(full(kJournal));
    } catch (const std::exception& e) {
        pending.clear();
        throw UnfinishedCommit(std::string(e.what()) + ". The change is safe in " + full(kJournal) +
                               ", and the next command will finish it");
    }
    pending.clear();
}

Transaction::~Transaction() {
    // Undo only what this level staged and did not commit.
    if (!done_) pending = {snapshot_.begin(), snapshot_.end()};
    if (outer_) pending.clear();
    release();
}

}  // namespace storage

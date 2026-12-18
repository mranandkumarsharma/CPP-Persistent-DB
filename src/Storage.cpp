#include "Storage.hpp"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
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

std::runtime_error ioError(const std::string& what, const std::string& path) {
    return std::runtime_error(what + " " + path + ": " + std::strerror(errno));
}

}  // namespace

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
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("Cannot open data file " + path);

    std::vector<Row> rows;
    std::string line;
    for (size_t number = 1; std::getline(in, line); ++number) {
        if (trim(line).empty()) continue;
        Row row;
        if (!decodeRow(line, row) || row.size() != columns) {
            throw std::runtime_error("Malformed row at " + path + ":" + std::to_string(number) +
                                     " (fix it by hand; nothing was changed)");
        }
        rows.push_back(std::move(row));
    }
    if (in.bad()) throw std::runtime_error("Error while reading " + path);
    return rows;
}

void writeRows(const std::string& table, const std::vector<Row>& rows) {
    std::string content;
    for (const auto& row : rows) content += encodeRow(row) + '\n';
    writeAtomically(dataPath(table), content);
}

void writeAtomically(const std::string& path, const std::string& content) {
    std::filesystem::create_directories(std::filesystem::path(path).parent_path());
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
}

Lock::Lock() {
    std::filesystem::create_directories("metadata");
    const char* path = "metadata/.lock";
#ifdef _WIN32
    fd_ = _open(path, _O_CREAT | _O_RDWR, _S_IREAD | _S_IWRITE);
    if (fd_ < 0 || _locking(fd_, _LK_LOCK, 1) != 0) {
#else
    fd_ = open(path, O_CREAT | O_RDWR, 0644);
    if (fd_ < 0 || flock(fd_, LOCK_EX) != 0) {
#endif
        throw ioError("Cannot lock", path);
    }
}

Lock::~Lock() {
    // Closing the descriptor releases the lock.
#ifdef _WIN32
    if (fd_ >= 0) _close(fd_);
#else
    if (fd_ >= 0) close(fd_);
#endif
}

}  // namespace storage

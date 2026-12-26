#include "DataType.hpp"
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>

namespace {

bool parseInt(const std::string& s, long long& out) {
    if (s.empty() || std::isspace(static_cast<unsigned char>(s[0]))) return false;
    char* end = nullptr;
    errno = 0;
    out = std::strtoll(s.c_str(), &end, 10);
    return errno == 0 && end == s.c_str() + s.size();
}

bool parseFloat(const std::string& s, double& out) {
    if (s.empty() || std::isspace(static_cast<unsigned char>(s[0]))) return false;
    char* end = nullptr;
    out = std::strtod(s.c_str(), &end);
    return end == s.c_str() + s.size() && std::isfinite(out);
}

}  // namespace

DataType getDataType(const std::string& typeStr) {
    std::string lower = typeStr;
    for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (lower == "int") return DataType::INT;
    if (lower == "string") return DataType::STRING;
    if (lower == "float") return DataType::FLOAT;
    throw std::invalid_argument("Unknown data type: " + typeStr);
}

std::string toString(DataType type) {
    switch (type) {
        case DataType::INT: return "INT";
        case DataType::STRING: return "STRING";
        case DataType::FLOAT: return "FLOAT";
    }
    return "UNKNOWN";
}

bool isValidValue(DataType type, const std::string& value) {
    long long i = 0;
    double d = 0;
    switch (type) {
        case DataType::INT: return parseInt(value, i);
        case DataType::FLOAT: return parseFloat(value, d);
        case DataType::STRING: return true;
    }
    return false;
}

long long toInt(const std::string& value) {
    long long number = 0;
    if (!parseInt(value, number)) throw std::runtime_error("Not a whole number: " + value);
    return number;
}

double toDouble(const std::string& value) {
    double number = 0;
    if (!parseFloat(value, number)) throw std::runtime_error("Not a number: " + value);
    return number;
}

bool valuesEqual(DataType type, const std::string& a, const std::string& b) {
    if (type == DataType::INT) {
        long long x = 0, y = 0;
        if (parseInt(a, x) && parseInt(b, y)) return x == y;
    } else if (type == DataType::FLOAT) {
        double x = 0, y = 0;
        if (parseFloat(a, x) && parseFloat(b, y)) return x == y;
    }
    return a == b;
}

int compareValues(DataType type, const std::string& a, const std::string& b) {
    if (a.empty() || b.empty()) return static_cast<int>(!a.empty()) - static_cast<int>(!b.empty());
    if (type == DataType::INT) {
        long long x = 0, y = 0;
        if (parseInt(a, x) && parseInt(b, y)) return (x > y) - (x < y);
    } else if (type == DataType::FLOAT) {
        double x = 0, y = 0;
        if (parseFloat(a, x) && parseFloat(b, y)) return (x > y) - (x < y);
    }
    return a.compare(b);
}

std::string canonical(DataType type, const std::string& value) {
    if (type == DataType::INT) {
        long long x = 0;
        if (parseInt(value, x)) return std::to_string(x);
    } else if (type == DataType::FLOAT) {
        double x = 0;
        if (parseFloat(value, x)) {
            char text[40];
            std::snprintf(text, sizeof text, "%.17g", x + 0.0);  // + 0.0 folds -0
            return text;
        }
    }
    return value;
}

#pragma once
#include <string>

enum class DataType { INT, STRING, FLOAT };

// Parses "int", "string" or "float" (case-insensitive); throws std::invalid_argument.
DataType getDataType(const std::string& typeStr);

// Upper-case name, as stored in the catalog.
std::string toString(DataType type);

// True if `value` is a complete, in-range literal of `type`.
bool isValidValue(DataType type, const std::string& value);

// The number in an int or float value; throws std::runtime_error if there is none.
long long toInt(const std::string& value);
double toDouble(const std::string& value);

// Typed equality, so that INT "07" equals "7".
bool valuesEqual(DataType type, const std::string& a, const std::string& b);

// Typed ordering: negative, zero or positive, like strcmp. Empty values sort first.
int compareValues(DataType type, const std::string& a, const std::string& b);

// Canonical spelling, so that equal values give equal strings (used as index keys).
std::string canonical(DataType type, const std::string& value);

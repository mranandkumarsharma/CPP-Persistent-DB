#pragma once
#include <string>
#include <vector>

std::vector<std::string> split(const std::string& str, char delimiter);
std::string trim(const std::string& s);

// Letters, digits and underscores, not starting with a digit, at most 64 chars.
bool isIdentifier(const std::string& name);

bool sameIgnoringCase(const std::string& a, const std::string& b);

// Weaker check for names already on disk: usable as a file name inside data/.
bool isSafeName(const std::string& name);

// Splits a shell-mode line into words, honouring '...' and "..." quotes.
// Throws std::invalid_argument on an unclosed quote.
std::vector<std::string> tokenize(const std::string& line);

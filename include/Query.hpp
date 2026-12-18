#pragma once
#include "Common.hpp"
#include "Storage.hpp"

// Read-only commands.
void selectRows(const Args& args);
void countRows(const Args& args);
void explainQuery(const Args& args);

void printTable(const storage::Row& header, const std::vector<storage::Row>& rows);

# Agent guide — CDB

C++17 command-line database. No dependencies beyond the vendored
`include/nlohmann/json.hpp` (do not edit it).

## Commands

```bash
cmake -S . -B build -DCDB_WERROR=ON -DCDB_SANITIZE=ON
cmake --build build -j
ctest --test-dir build --output-on-failure
```

## Layout

| File | Responsibility |
|---|---|
| `src/CommandHandler.cpp` | Writes, schema changes, constraints, shell |
| `src/Query.cpp` | `dikhao`, `count`, `explain`: joins, grouping, output |
| `src/Filter.cpp` | `where` / `having` expressions |
| `src/Index.cpp` | Automatic per-column indexes and the choice between index and scan |

A new command that changes data must be listed in `changesData`.
| `src/Catalog.cpp` | Table definitions; legacy JSON schema reading |
| `src/Storage.cpp` | CSV rows, atomic writes, transactions, journal, lock |
| `src/DataType.cpp` | Value validation and typed comparison |
| `tests/test_cli.py` | Black-box tests of the binary |

## Rules

- Command names (`table_banao`, `dikhao`, ...) are the public interface; keep them.
- Stay able to read existing `catalog.meta`, `*.dat` and legacy `<table>.meta` files.
- Indexes are derived data: never the only copy of anything, never part of the
  journal or catalog format. A query must give the same result with or without one.
- Never skip or drop data you cannot parse: fail and leave the files untouched.
- Validate everything before writing. Access database files only through
  `storage::readFile` / `writeFile` / `removeFile`, so transactions see them.
- Wrap any read-modify-write in `storage::Transaction` and `commit()` it.
- A malformed `where` clause must be an error, never "match all rows".
- Add a test for every behaviour change.
- File names are case-sensitive on Linux: match `#include` spelling exactly.

## Handoff

Read `handoff.md` (local only, never commit it) before starting, and update it
before you finish any task.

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

| `src/Catalog.cpp` | Table definitions; legacy JSON schema reading |
| `src/Storage.cpp` | CSV rows, atomic writes, transactions, journal, lock |
| `src/DataType.cpp` | Value validation and typed comparison |
| `tests/test_cli.py` | Black-box tests of the binary, with random kills |
| `tests/test_crash.py`, `crash_points.c` | Every crash point and power cut (macOS, no sanitizers) |
| `scripts/ci-retry.sh` | Starts CI again when GitHub had no Mac; test: `scripts/ci-retry-test.sh` |

A new command that changes data must be listed in `changesData`.

## Rules

- Command names (`table_banao`, `dikhao`, ...) are the public interface; keep them.
- Stay able to read existing `catalog.meta`, `*.dat` and legacy `<table>.meta` files.
- Indexes are derived data: never the only copy of anything, never part of the
  journal or catalog format. A query must give the same result with or without one.
- Never skip or drop data you cannot parse: fail and leave the files untouched.
- Validate everything before writing. Access database files only through
  `storage::readFile` / `writeFile` / `removeFile`, so transactions see them.
- Order matters on disk: flush a file before renaming it, flush the folder after, and
  remove the journal durably (`removeDurably`) before anything else is written. A
  journal that comes back after a power cut would undo later changes.
- Indexes are removed before a data file changes; do not rely on file times for changes
  made by `cdb` itself. Renaming a column rewrites the data file for this reason.
- Read files with `storage::readWhole`: streams hide read errors, and a short read
  followed by a write loses rows.
- Names that differ only in case share files on macOS and Windows.
- Wrap any read-modify-write in `storage::Transaction` and `commit()` it.
- A malformed `where` clause must be an error, never "match all rows".
- Add a test for every behaviour change.
- File names are case-sensitive on Linux: match `#include` spelling exactly.

## Handoff

Read `handoff.md` (local only, never commit it) before starting, and update it
before you finish any task.

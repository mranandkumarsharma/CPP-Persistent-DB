# CDB: a small persistent database in C++

A command-line database with typed columns, primary and foreign keys, joins,
aggregates, automatic indexes and transactions. It keeps its promises when it is
killed: every command happens completely or not at all.

```console
$ cdb table_banao users id:int:pk name:string:notnull age:int
Table 'users' created.
$ cdb table_banao orders id:int:pk user_id:int:fk=users.id item:string
Table 'orders' created.
$ cdb insert_karo users 1 Asha 31
Inserted 1 row into 'users'.
$ cdb insert_karo orders 10 1 pen
Inserted 1 row into 'orders'.
$ cdb insert_karo orders 12 9 pad
Error: Foreign key violation: 9 not found in users.id
$ cdb dikhao orders join users columns item,name where age gt 30
+-------------+------------+
| orders.item | users.name |
+-------------+------------+
| pen         | Asha       |
+-------------+------------+
```

The commands are Hindi: `table_banao` makes a table, `insert_karo` inserts,
`dikhao` shows, `update_karo` updates and `delete_karo` deletes.

## Run it in one minute

You need CMake 3.14+ and a C++17 compiler (GCC 9+, Clang 9+ or MSVC 2019+).

```bash
git clone https://github.com/mranandkumarsharma/CPP-Persistent-DB.git
cd CPP-Persistent-DB
cmake -S . -B build
cmake --build build
./build/cdb shell      # then: table_banao t id:int:pk name:string
```

With MSVC the program is `build\Debug\cdb.exe`. With MinGW, add
`-G "MinGW Makefiles"` to the first `cmake` command. Ready-made programs for Linux,
macOS and Windows are on the [releases page](https://github.com/mranandkumarsharma/CPP-Persistent-DB/releases)
(they may be older than this page).

## Limits

- **Made for small data.** Every change writes the whole table and its indexes
  again. On a MacBook, with three columns, one insert takes about 20 ms in a table
  of 10,000 rows, 0.1 s at 100,000 and 1.2 s at a million. Use `import_csv` for
  many rows at once: a million take about a second. Finding a row by its index
  takes 3 ms at any of these sizes.
- **One writer at a time.** Other commands wait, also those that only read. There is
  no server and no network access; use a local disk, not a shared network folder.
- **Not SQL.** No subqueries, no self-joins, no date type, one primary key column, and
  no line breaks inside values.
- **No passwords or encryption.** Anyone who can read the folder can read the data.
- Power cuts are tested by simulation on macOS, and killed processes on Linux, macOS
  and Windows. A disk that fails is noticed only when it reports an error: there are
  no checksums, so keep backups (copy `data/` and `metadata/` while nothing runs).

## Usage

The database lives in `data/` and `metadata/` under the current directory, or
under the folder given by `cdb --db <folder> <command>`.

| Command | Syntax |
|---|---|
| Create table | `cdb table_banao <table> <col:type[:pk][:notnull][:fk=tbl.col]> ...` |
| Insert | `cdb insert_karo <table> <value> ...` |
| Select | `cdb dikhao <table> [join ...] [columns a,b] [where ...] [group by a,b] [order by <col> [asc\|desc]] [limit n]` |
| Update | `cdb update_karo <table> change <col>=<value> [where ...]` |
| Delete | `cdb delete_karo <table> [where ...]` |
| Describe | `cdb describe_kro <table>` |
| Drop | `cdb drop_kro_table <table>` |
| Count | `cdb count <table> [where ...]` |
| Import / export CSV | `cdb import_csv <table> <file>`, `cdb export_csv <table> <file>` |
| List tables | `cdb list_tables` |
| Interactive shell | `cdb shell` |

```bash
cdb table_banao users id:int:pk name:string:notnull age:int
cdb insert_karo users 1 Alice 23
cdb table_banao orders id:int:pk user_id:int:fk=users.id
cdb insert_karo orders 10 1
cdb dikhao users where name like Ali
cdb update_karo users change age=24 where id = 1
cdb dikhao users columns name,age where age gt 18 and name like A order by age desc limit 5
```

A `where` clause is `<col> <op> <value>`, joined with `and` / `or` (`and` binds
tighter; parentheses group). Operators: `=` `!=` `<` `<=` `>` `>=` `like`. On the
command line use `ne` `lt` `lte` `gt` `gte`, or quote the symbol: an unquoted `>`
makes your shell write to a file.

`cdb shell` runs the same commands without the `cdb` prefix, and symbols need no
quoting there.

### Joins

```bash
cdb dikhao orders join users columns item,name
cdb dikhao users left join orders on users.id = orders.user_id where item = ""
```

`join` uses the foreign key between the tables; give `on <col> = <col>` when
there is none, or more than one. `left join` keeps rows with no match, showing
empty values. Columns are named `table.column`; the short name works when only
one table has it. A table can appear only once, so self-joins are not supported.

### Aggregates

```bash
cdb dikhao users columns "count(*),avg(age),max(age)"
cdb dikhao orders join users columns name,count:* group by name order by count:* desc
```

Functions are `count`, `sum`, `avg`, `min` and `max`, written `sum(age)` (quote
it in your shell) or `sum:age`. Empty values are ignored. Every plain column in
`columns` must be listed in `group by`, and `order by` must name a selected
column. Use `having` to filter groups.

### Indexes

Indexes are automatic: every column of every table has one, and they are updated
as part of each command that changes data (at `commit` inside a transaction).

```bash
cdb explain count users where age = 30   # shows which index is used
```

An index is removed just before its table changes and built again after, so an old
one is never used, even if `cdb` is killed in between. They speed up `=`, `<`, `<=`, `>` and `>=` in `dikhao` and `count` on one table.
Each is a sorted file, `data/<table>.<column>.idx`, searched in place, so only
matching rows are read. Joins, `like`, `!=` and conditions matching most of a
table still read the whole file. Deleting an index file loses nothing.

The cost is paid when writing: each change rebuilds the table's indexes, and
each index takes about as much disk space as the data. Columns of one table whose
names differ only in case have no index.

### Grouping and changing tables

```bash
cdb dikhao users where "(" age lt 18 or age gt 65 ")" and name like A
cdb dikhao orders columns user_id,count:* group by user_id having count:* gt 1
cdb add_column users city:string
cdb rename_column users city town
cdb drop_column users town            # asks you to type yes
```

## Upgrading

Data from earlier versions is read as it is, and upgrading never deletes it. One
exception needs a manual step: the first version wrote values containing commas
without quotes. Such a table is refused, unchanged, until you put the value in
double quotes. The database is found relative to the current folder, so run `cdb`
from the same place (or use `--db`).

### Transactions

Inside the shell, `begin` starts a transaction and `commit` or `rollback` ends
it. Leaving the shell without `commit` discards the changes. Other commands wait
while a transaction is open (on Windows they give up after about 10 seconds).

### CSV

The first line of an imported file names the columns, in any order. Every row is
checked first, and either all are added or none. Export will not overwrite a file.

## Rules

- Types are `int` (64-bit), `float` and `string`.
- Table and column names use letters, digits and `_`, and do not start with a digit.
  Two tables cannot have names that differ only in case, since many disks would keep
  them in the same file.
- `like` is a case-sensitive substring match.
- An empty value (`""`) means "no value"; `pk` and `notnull` columns reject it.
- A table can have one primary key column. Foreign keys restrict: a referenced
  row or table cannot be removed or changed while something points to it.
- Values cannot contain line breaks.
- Text is UTF-8. On Windows this needs an MSVC build and Windows 10 1903 or later.
- Deleting every row or dropping a table asks you to type `yes`.
- Exit code: `0` success, `1` failure, `2` wrong usage.

## Storage

`metadata/catalog.meta` holds table definitions and `data/<table>.dat` holds
rows as CSV. Each command (or transaction) is atomic: files are written to a
temporary copy, flushed to the disk and renamed into place. A change to several files
goes to `metadata/journal` first, and the next command finishes it if it was
interrupted. A command that reported success survives a power cut. A lock keeps
concurrent commands apart. Primary and foreign keys are
checked through in-memory indexes.

## Development

```bash
cmake -S . -B build -DCDB_WERROR=ON -DCDB_SANITIZE=ON   # address and undefined-behaviour checks
cmake --build build -j
ctest --test-dir build --output-on-failure              # needs Python 3
```

`tests/test_cli.py` drives the program, and also kills it at random moments. On macOS,
without the sanitizers, `tests/test_crash.py` stops it before every single change to a
file and also drops what had not reached the disk.

Released under the [MIT License](LICENSE). Bundles [nlohmann/json](https://github.com/nlohmann/json) (MIT), used to read
tables created by early versions.

# CDB — Persistent Database in C++

A small persistent database driven from the command line, with typed columns,
primary/foreign keys and `=` / `like` filtering.

## Build

Needs CMake 3.14+ and a C++17 compiler (GCC 9+, Clang 9+ or MSVC 2019+).

```bash
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure   # needs Python 3
```

The executable is `build/cdb` (`build\Debug\cdb.exe` with MSVC). With MinGW,
add `-G "MinGW Makefiles"` to the first command.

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

They speed up `=`, `<`, `<=`, `>` and `>=` in `dikhao` and `count` on one table.
Each is a sorted file, `data/<table>.<column>.idx`, searched in place, so only
matching rows are read. Joins, `like`, `!=` and conditions matching most of a
table still read the whole file. Deleting an index file loses nothing.

The cost is paid when writing: each change rebuilds the table's indexes, and
each index takes about as much disk space as the data.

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
temporary copy and renamed into place, and a journal finishes a commit that was
interrupted. A lock keeps concurrent commands apart. Primary and foreign keys are
checked through in-memory indexes.

Released under the [MIT License](LICENSE). Bundles [nlohmann/json](https://github.com/nlohmann/json) (MIT), used to read
tables created by early versions.

"""Black-box tests of the cdb executable. Run through ctest, or set CDB_BIN."""
import os
import random
import subprocess
import sys
import tempfile
import time
import unittest
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

BIN = os.path.abspath(os.environ.get("CDB_BIN", "build/cdb"))


class CdbTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = Path(self.tmp.name)

    def tearDown(self):
        self.tmp.cleanup()

    def cdb(self, *args, stdin="", code=0):
        result = subprocess.run([BIN, *args], cwd=self.dir, input=stdin,
                                capture_output=True, text=True, encoding="utf-8", timeout=20)
        self.assertEqual(result.returncode, code, f"{args}: {result.stdout}{result.stderr}")
        return result.stdout + result.stderr

    def users(self):
        self.cdb("table_banao", "users", "id:int:pk", "name:string:notnull", "age:int")
        self.cdb("insert_karo", "users", "1", "Alice", "23")
        self.cdb("insert_karo", "users", "2", "Bob", "30")

    def data(self, table="users"):
        return (self.dir / "data" / f"{table}.dat").read_text(encoding="utf-8")

    def test_create_insert_select_describe(self):
        self.users()
        out = self.cdb("dikhao", "users", "where", "name", "like", "li")
        self.assertIn("Alice", out)
        self.assertNotIn("Bob", out)
        self.assertIn("notnull", self.cdb("describe_kro", "users"))

    def test_typed_values(self):
        self.users()
        for bad in ("12abc", "1.5", " 3", "99999999999999999999"):
            self.cdb("insert_karo", "users", bad, "X", "1", code=1)
        self.cdb("update_karo", "users", "change", "age=old", code=1)
        self.cdb("insert_karo", "users", "3", "", "1", code=1)
        self.cdb("insert_karo", "users", "3", "a\nb", "1", code=1)
        self.cdb("insert_karo", "users", "3", "NoAge", "")

    def test_primary_key_is_unique(self):
        self.users()
        self.cdb("insert_karo", "users", "01", "Dup", "1", code=1)
        self.cdb("update_karo", "users", "change", "id=1", "where", "name", "=", "Bob", code=1)
        self.cdb("update_karo", "users", "change", "id=2", "where", "name", "=", "Bob")

    def test_special_characters_round_trip(self):
        self.cdb("table_banao", "t", "v:string")
        for value in ("a,b", 'say "hi"', "  padded  ", "x=y", "héllo", ""):
            self.cdb("insert_karo", "t", value)
            self.assertIn(value, self.cdb("dikhao", "t", "where", "v", "=", value))
        self.cdb("update_karo", "t", "change", "v=k=v", "where", "v", "=", "x=y")
        self.assertIn("k=v", self.cdb("dikhao", "t"))

    def test_bad_where_clause_never_touches_all_rows(self):
        self.users()
        before = self.data()
        for tail in (["where"], ["where", "id", "="], ["wher", "id", "=", "1"],
                     ["where", "id", "=~", "1"], ["where", "id", "=", "1", "extra"]):
            self.cdb("update_karo", "users", "change", "age=0", *tail, code=2)
            self.cdb("delete_karo", "users", *tail, stdin="yes\n", code=2)
        self.assertEqual(before, self.data())

    def test_delete(self):
        self.users()
        self.assertIn("Deleted 1", self.cdb("delete_karo", "users", "where", "id", "=", "1"))
        self.assertIn("cancelled", self.cdb("delete_karo", "users", stdin="no\n"))
        self.assertIn("Bob", self.data())
        self.cdb("delete_karo", "users", stdin="yes\n")
        self.assertEqual("", self.data())

    def test_foreign_keys(self):
        self.users()
        self.cdb("table_banao", "orders", "id:int:pk", "user:int:fk=users.id")
        self.cdb("insert_karo", "orders", "1", "9", code=1)
        self.cdb("insert_karo", "orders", "1", "1")
        self.cdb("delete_karo", "users", "where", "id", "=", "1", code=1)
        self.cdb("update_karo", "users", "change", "id=7", "where", "id", "=", "1", code=1)
        self.cdb("update_karo", "orders", "change", "user=9", code=1)
        self.cdb("drop_kro_table", "users", stdin="yes\n", code=1)
        self.cdb("drop_kro_table", "orders", stdin="yes\n")
        self.cdb("drop_kro_table", "users", stdin="yes\n")

    def test_self_reference(self):
        self.cdb("table_banao", "n", "id:int:pk")
        self.cdb("table_banao", "n", "id:int", code=1)
        (self.dir / "metadata" / "catalog.meta").write_text(
            "[table n]\ncol id INT pk\ncol parent INT fk=n.id\nend\n")
        self.cdb("insert_karo", "n", "1", "1")
        self.cdb("insert_karo", "n", "2", "1")
        self.cdb("insert_karo", "n", "3", "9", code=1)
        self.cdb("delete_karo", "n", "where", "id", "=", "1", code=1)
        self.cdb("delete_karo", "n", stdin="yes\n")

    def test_drop_allows_recreation(self):
        self.users()
        self.cdb("drop_kro_table", "users", stdin="yes\n")
        self.cdb("dikhao", "users", code=1)
        self.users()

    def test_rejects_unsafe_names(self):
        for name in ("../x", "a/b", "catalog", "a b", "1a"):
            self.cdb("table_banao", name, "id:int", code=2)
        self.cdb("table_banao", "t", "a b:int", code=2)
        self.cdb("table_banao", "t", "a:int", "a:int", code=2)
        self.cdb("table_banao", "t", "a:int:pk", "b:int:pk", code=2)

    def test_corrupt_files_are_preserved(self):
        self.users()
        path = self.dir / "data" / "users.dat"
        path.write_text(self.data() + "broken,row\n")
        before = self.data()
        self.cdb("delete_karo", "users", "where", "id", "=", "1", code=1)
        self.assertEqual(before, self.data())
        catalog = self.dir / "metadata" / "catalog.meta"
        catalog.write_text("garbage\n")
        self.cdb("table_banao", "other", "id:int", code=1)
        self.assertEqual("garbage\n", catalog.read_text())

    def test_reads_old_formats(self):
        (self.dir / "metadata").mkdir()
        (self.dir / "data").mkdir()
        (self.dir / "metadata" / "old.meta").write_text(
            '{"columns":[{"name":"id","type":"int"},{"name":"n","type":"string"}]}')
        (self.dir / "data" / "old.dat").write_bytes(b"1, Ann \r\n")
        self.assertIn("Ann", self.cdb("dikhao", "old", "where", "n", "=", "Ann"))
        self.cdb("insert_karo", "old", "2", "Ben")
        self.cdb("table_banao", "old", "id:int", code=1)
        self.cdb("drop_kro_table", "old", stdin="yes\n")
        self.cdb("dikhao", "old", code=1)

    def test_concurrent_inserts_are_not_lost(self):
        self.cdb("table_banao", "t", "id:int:pk")
        with ThreadPoolExecutor(8) as pool:
            list(pool.map(lambda i: self.cdb("insert_karo", "t", str(i)), range(40)))
        self.assertEqual(40, len(self.data("t").splitlines()))

    def names(self, *tail):
        """Names returned by dikhao, in output order."""
        out = self.cdb("dikhao", "p", "columns", "name", *tail)
        return [line.strip("| ") for line in out.splitlines()[3:-1]]

    def people(self):
        self.cdb("table_banao", "p", "name:string", "age:int")
        for name, age in (("a", "9"), ("b", "30"), ("c", "100"), ("d", "")):
            self.cdb("insert_karo", "p", name, age)

    def test_comparisons_and_boolean_logic(self):
        self.people()
        self.assertEqual(["b", "c"], self.names("where", "age", ">", "9"))
        self.assertEqual(["a", "b"], self.names("where", "age", "lte", "30"))
        self.assertEqual(["a", "c", "d"], self.names("where", "age", "!=", "30"))
        # `and` binds tighter than `or`
        self.assertEqual(["a", "c"], self.names("where", "name", "=", "a", "or",
                                                "age", "gt", "10", "and", "name", "ne", "b"))
        self.cdb("dikhao", "p", "where", "age", ">", "x", code=1)
        self.cdb("dikhao", "p", "where", "age", ">", "1", "and", code=2)

    def test_order_limit_and_columns(self):
        self.people()
        self.assertEqual(["d", "a", "b", "c"], self.names("order", "by", "age"))
        self.assertEqual(["c", "b"], self.names("order", "by", "age", "desc", "limit", "2"))
        self.assertEqual([], self.names("limit", "0"))
        self.assertNotIn("age", self.cdb("dikhao", "p", "columns", "name"))
        for tail in (["limit", "-1"], ["order", "age"], ["limit"], ["columns", "name"]):
            self.cdb("dikhao", "p", "limit", "1", *tail, code=2)
        self.cdb("dikhao", "p", "columns", "nope", code=1)

    def test_compound_where_in_update_and_delete(self):
        self.people()
        self.assertIn("Updated 2", self.cdb("update_karo", "p", "change", "age=1", "where",
                                            "name", "=", "a", "or", "name", "=", "b"))
        self.assertIn("Deleted 1", self.cdb("delete_karo", "p", "where", "age", "=", "1",
                                            "and", "name", "=", "b"))
        before = self.data("p")
        self.cdb("delete_karo", "p", "where", "age", "=", "1", "limit", "1", code=2)
        self.assertEqual(before, self.data("p"))

    def test_shell(self):
        out = self.cdb("shell", stdin='table_banao t v:string\ninsert_karo t "two words"\n'
                       "\nlist_tables\ndikhao t where v > a\ndrop_kro_table t\nno\nexit\n"
                       "insert_karo t after-exit\n")
        self.assertIn("two words", out)
        self.assertIn("cancelled", out)
        self.assertNotIn("after-exit", self.data("t"))
        out = self.cdb("shell", stdin='bogus\ninsert_karo t "open\ninsert_karo t ok\n', code=1)
        self.assertIn("Unclosed quote", out)
        self.assertIn("ok", self.data("t"))

    def shop(self):
        self.users()
        self.cdb("insert_karo", "users", "3", "Cy", "40")
        self.cdb("table_banao", "orders", "id:int:pk", "user_id:int:fk=users.id", "item:string")
        for order in (("10", "1", "pen"), ("11", "2", "ink"), ("12", "1", "pad"), ("13", "", "gum")):
            self.cdb("insert_karo", "orders", *order)

    def rows(self, *args):
        lines = self.cdb("dikhao", *args).splitlines()
        return [[c.strip() for c in line.strip("|").split("|")] for line in lines[3:-1]]

    def test_join_uses_the_foreign_key_in_either_direction(self):
        self.shop()
        self.assertEqual([["pen", "Alice"], ["ink", "Bob"], ["pad", "Alice"]],
                         self.rows("orders", "join", "users", "columns", "item,name"))
        self.assertEqual([["Alice", "pen"], ["Alice", "pad"], ["Bob", "ink"]],
                         self.rows("users", "join", "orders", "columns", "name,item"))

    def test_left_join_filter_and_order(self):
        self.shop()
        self.assertEqual([["gum", ""]], self.rows("orders", "left", "join", "users",
                                                  "columns", "item,name", "where", "name", "=", ""))
        self.assertEqual([["Cy", ""], ["Bob", "ink"]],
                         self.rows("users", "left", "join", "orders", "on", "user_id", "=",
                                   "users.id", "columns", "name,item", "where", "users.id", ">", "1",
                                   "order", "by", "users.id", "desc", "limit", "2"))
        self.assertIn("orders.id", self.cdb("dikhao", "orders", "join", "users"))

    def test_join_several_tables(self):
        self.shop()
        self.cdb("table_banao", "notes", "order_id:int:fk=orders.id", "text:string")
        self.cdb("insert_karo", "notes", "12", "rush")
        self.assertEqual([["Alice", "pad", "rush"]],
                         self.rows("users", "join", "orders", "join", "notes",
                                   "columns", "name,item,text"))

    def test_join_errors(self):
        self.shop()
        self.cdb("table_banao", "other", "id:int", "label:string")
        for tail in (["join", "other"], ["join", "orders"], ["join", "missing"],
                     ["join", "other", "on", "item", "=", "other.id"],
                     ["join", "other", "on", "orders.id", "=", "nope"]):
            self.cdb("dikhao", "orders", *tail, code=1)
        self.cdb("dikhao", "orders", "join", "users", "columns", "id", code=1)  # ambiguous
        for tail in (["join"], ["join", "other", "on", "id"], ["left"]):
            self.cdb("dikhao", "orders", *tail, code=2)

    def test_aggregates(self):
        self.shop()
        self.assertEqual([["Alice", "40"]], self.rows("users", "columns", "min(name),max:age"))
        self.assertEqual([["4", "3"]], self.rows("orders", "columns", "count(*),count(user_id)"))
        self.assertEqual([["93", "31"]], self.rows("users", "columns", "sum(age),avg(age)"))
        self.assertEqual([["0", "", ""]],
                         self.rows("users", "columns", "count:*,sum:age,max:name", "where", "id", ">", "99"))

    def test_group_by(self):
        self.shop()
        self.assertEqual([["Alice", "2"], ["Bob", "1"]],
                         self.rows("orders", "join", "users", "columns", "name,count(*)",
                                   "group", "by", "name", "order", "by", "count:*", "desc"))
        self.assertEqual([["Bob", "1"]],
                         self.rows("orders", "join", "users", "columns", "name,count(*)",
                                   "group", "by", "users.name", "order", "by", "name", "desc",
                                   "limit", "1"))
        self.assertEqual([["1", "2"], ["2", "1"], ["", "1"]], self.rows("orders", "group", "by", "user_id"))
        self.assertEqual([], self.rows("orders", "where", "id", "=", "0", "group", "by", "user_id"))

    def test_aggregate_errors(self):
        self.shop()
        for tail in (["columns", "name,count(*)"], ["columns", "sum(name)"],
                     ["group", "by", "nope"], ["columns", "count(*)", "order", "by", "age"],
                     ["columns", "median(age)"]):
            self.cdb("dikhao", "users", *tail, code=1)
        self.cdb("dikhao", "users", "columns", "sum(*)", code=2)
        self.cdb("dikhao", "users", "group", "age", code=2)
        self.cdb("insert_karo", "users", "9", "Big", "9223372036854775807")
        self.assertIn("overflow", self.cdb("dikhao", "users", "columns", "sum(age)", code=1))

    def big(self, count=600):
        self.cdb("table_banao", "n", "id:int:pk", "group:int", "name:string")
        rows = "".join(f"{i},{i % 50},item{i:04d}\n" for i in range(count))
        (self.dir / "n.csv").write_text("id,group,name\n" + rows)
        self.cdb("import_csv", "n", "n.csv")

    def plan(self, *where):
        return self.cdb("explain", "count", "n", "where", *where)

    def count(self, *where):
        return int(self.cdb("count", "n", "where", *where))

    def index_files(self):
        return sorted(p.name for p in (self.dir / "data").glob("*.idx"))

    def hide_indexes(self):
        """Directories in place of the index files force full scans."""
        for name in self.index_files():
            (self.dir / "data" / name).unlink()
            (self.dir / "data" / name).mkdir()

    def test_every_change_updates_the_indexes(self):
        self.cdb("table_banao", "t", "id:int:pk", "v:string")
        self.assertEqual(["t.id.idx", "t.v.idx"], self.index_files())

        def fresh():
            stamp = (self.dir / "data" / "t.dat").stat().st_size
            for name in self.index_files():
                header = (self.dir / "data" / name).read_bytes()[8:16]
                self.assertEqual(stamp, int.from_bytes(header, sys.byteorder), name)

        for command in (["insert_karo", "t", "1", "a"], ["insert_karo", "t", "2", "bb"],
                        ["update_karo", "t", "change", "v=longer", "where", "id", "=", "1"],
                        ["delete_karo", "t", "where", "id", "=", "2"]):
            self.cdb(*command)
            fresh()
        self.cdb("add_column", "t", "n:int")
        self.assertEqual(["t.id.idx", "t.n.idx", "t.v.idx"], self.index_files())
        self.cdb("rename_column", "t", "v", "w")
        self.assertEqual(["t.id.idx", "t.n.idx", "t.w.idx"], self.index_files())
        self.cdb("drop_column", "t", "n", stdin="yes\n")
        self.assertEqual(["t.id.idx", "t.w.idx"], self.index_files())
        self.cdb("shell", stdin="begin\ninsert_karo t 3 c\ncommit\n")
        fresh()
        self.cdb("shell", stdin="begin\ndrop_kro_table t\nyes\nrollback\n")
        self.assertEqual(["t.id.idx", "t.w.idx"], self.index_files())
        self.cdb("drop_kro_table", "t", stdin="yes\n")
        self.assertEqual([], self.index_files())

    def test_indexed_queries_match_full_scans(self):
        self.big()
        queries = [("id", "=", "42"), ("id", "=", "042"), ("id", "<", "7"), ("id", "<=", "7"),
                   ("id", ">", "590"), ("id", ">=", "590"), ("id", "=", "9999"),
                   ("group", "=", "3"), ("name", ">=", "item0590"),
                   ("group", "=", "3", "and", "name", "like", "1"),
                   ("id", "=", "1", "or", "group", "=", "4"),
                   ("(", "id", "<", "9", "or", "id", ">", "595", ")", "and", "group", "!=", "1"),
                   ("group", "=", "x"), ("id", "=", "5", "or", "name", "like", "0001")]
        indexed = [self.cdb("dikhao", "n", "where", *q) for q in queries]
        self.hide_indexes()
        self.assertEqual(indexed, [self.cdb("dikhao", "n", "where", *q) for q in queries])
        for path in (self.dir / "data").glob("*.idx"):
            path.rmdir()
        self.assertIn("index n.id: read 1 row(s)", self.plan("id", "=", "42"))
        self.assertIn("index n.group: read 12 row(s)", self.plan("group", "=", "3"))
        self.assertIn("index n.group, n.id", self.plan("id", "=", "1", "or", "group", "=", "4"))
        self.assertIn("full scan", self.plan("name", "like", "1"))
        self.assertIn("full scan", self.plan("id", ">", "1"))  # most of the table

    def test_index_follows_changes_and_survives_damage(self):
        self.big()
        self.assertEqual(1, self.count("id", "=", "10"))
        self.cdb("delete_karo", "n", "where", "id", "=", "10")
        self.assertEqual(0, self.count("id", "=", "10"))
        self.cdb("insert_karo", "n", "10", "1", "back")
        self.assertEqual(1, self.count("id", "=", "10"))
        data = self.dir / "data" / "n.dat"
        data.write_text(data.read_text().replace("\n20,20,", "\n7000,20,"))  # edited by hand
        self.assertEqual(1, self.count("id", "=", "7000"))
        idx = self.dir / "data" / "n.id.idx"
        for damage in (b"", b"junk" * 100, idx.read_bytes()[:40]):
            idx.write_bytes(damage)
            self.assertEqual(1, self.count("id", "=", "7000"))
        out = self.cdb("shell", stdin="begin\ninsert_karo n 8000 1 x\ncount n where id = 8000\nrollback\n"
                       "count n where id = 8000\n")
        self.assertEqual(["1", "0"], [l for l in out.splitlines() if l.isdigit()])

    def test_indexes_follow_columns_that_swap_names(self):
        self.cdb("table_banao", "t", "a:int", "b:int")
        (self.dir / "t.csv").write_text("a,b\n" + "".join(f"{i},{i + 1000}\n" for i in range(100)))
        self.cdb("import_csv", "t", "t.csv")
        self.cdb("shell", stdin="begin\nrename_column t a x\nrename_column t b a\nrename_column t x b\ncommit\n")
        self.assertEqual("1\n", self.cdb("count", "t", "where", "a", "=", "1005"))
        self.assertEqual("1\n", self.cdb("count", "t", "where", "b", "=", "5"))

    def test_names_that_differ_only_in_case(self):
        # Many disks treat t.a.idx and t.A.idx, or T.dat and t.dat, as one file.
        self.cdb("table_banao", "t", "a:int", "A:int")
        (self.dir / "t.csv").write_text("a,A\n" + "".join(f"{i},{i + 1000}\n" for i in range(100)))
        self.cdb("import_csv", "t", "t.csv")
        self.assertEqual("1\n", self.cdb("count", "t", "where", "a", "=", "5"))
        self.assertEqual("1\n", self.cdb("count", "t", "where", "A", "=", "1005"))
        self.cdb("table_banao", "empty", "id:int")
        self.assertIn("already exists", self.cdb("table_banao", "Empty", "id:int", code=1))
        self.cdb("table_banao", "Catalog", "id:int", code=2)

    def test_indexes_after_many_quick_changes_of_the_same_size(self):
        """File times can be too coarse to tell two such changes apart."""
        self.big()
        script = "".join(f"update_karo n change group={i} where id = 7\ncount n where group = {i}\n"
                         for i in range(100, 160))
        out = self.cdb("shell", stdin=script)
        self.assertEqual(["1"] * 60, [line for line in out.splitlines() if line.isdigit()])

    def test_dropping_in_a_transaction_removes_the_indexes(self):
        self.big()
        self.cdb("shell", stdin="begin\ndrop_kro_table n\nyes\ncommit\n")
        self.assertEqual([], self.index_files())

    def test_parentheses_and_having(self):
        self.shop()
        self.assertEqual([["Alice"], ["Bob"]], self.rows(
            "users", "columns", "name", "where", "(", "id", "=", "1", "or", "id", "=", "2", ")",
            "and", "age", ">", "1"))
        self.assertEqual([["1", "2"]], self.rows(
            "orders", "columns", "user_id,count:*", "group", "by", "user_id", "having", "count:*", ">", "1"))
        self.assertEqual([["1", "2"], ["2", "1"]], self.rows(
            "orders", "columns", "user_id,count:*", "group", "by", "user_id",
            "having", "(", "user_id", "=", "1", "or", "user_id", "=", "2", ")", "and", "count:*", "gt", "0"))
        for tail in (["where", "(", "id", "=", "1"], ["where", "id", "=", "1", ")"],
                     ["where", "(", ")"], ["having", "id", "=", "1"]):
            self.cdb("dikhao", "users", *tail, code=2)
        before = self.data()
        self.cdb("delete_karo", "users", "where", "(", "id", "=", "3", stdin="yes\n", code=2)
        self.assertEqual(before, self.data())

    def test_changing_columns_keeps_data(self):
        self.shop()
        self.cdb("add_column", "users", "city:string")
        self.assertIn("Alice", self.cdb("dikhao", "users", "where", "city", "=", ""))
        self.cdb("add_column", "users", "x:int:notnull", code=1)
        self.cdb("add_column", "users", "x:int:pk", code=1)
        self.cdb("add_column", "users", "name:int", code=1)
        self.cdb("rename_column", "users", "id", "uid")
        self.cdb("insert_karo", "orders", "14", "2", "cap")  # foreign key followed the rename
        self.cdb("insert_karo", "orders", "15", "99", "no", code=1)
        self.cdb("drop_column", "users", "uid", stdin="yes\n", code=1)  # referenced
        self.assertIn("cancelled", self.cdb("drop_column", "users", "age", stdin="no\n"))
        self.cdb("drop_column", "users", "age", stdin="yes\n")
        self.assertIn("1,Alice,", self.data().splitlines()[0])
        self.assertNotIn("age", self.cdb("describe_kro", "users"))

    def test_changing_a_legacy_table(self):
        (self.dir / "metadata").mkdir()
        (self.dir / "data").mkdir()
        (self.dir / "metadata" / "old.meta").write_text('{"columns":[{"name":"id","type":"int"}]}')
        (self.dir / "data" / "old.dat").write_text("1\n2\n")
        self.cdb("add_column", "old", "note:string")
        self.assertFalse((self.dir / "metadata" / "old.meta").exists())
        self.assertEqual("2\n", self.cdb("count", "old"))
        self.assertIn("note", self.cdb("describe_kro", "old"))

    def test_an_unstorable_old_name_cannot_damage_the_catalog(self):
        self.users()
        (self.dir / "metadata" / "old.meta").write_text(
            '{"columns":[{"name":"first name","type":"string"}]}')
        (self.dir / "data" / "old.dat").write_text("Ann\n")
        self.assertIn("first name", self.cdb("add_column", "old", "age:int", code=1))
        self.assertEqual("1\n", self.cdb("count", "old"))
        self.assertEqual("2\n", self.cdb("count", "users"))
        self.cdb("rename_column", "old", "first name", "first_name")
        self.cdb("add_column", "old", "age:int")
        self.assertIn("Ann", self.cdb("dikhao", "old"))

    @unittest.skipIf(os.name == "nt", "POSIX permissions")
    def test_file_permissions_are_kept(self):
        self.users()
        path = self.dir / "data" / "users.dat"
        path.chmod(0o600)
        self.cdb("insert_karo", "users", "3", "Cy", "1")
        self.assertEqual(0o600, path.stat().st_mode & 0o777)

    def test_transactions(self):
        self.users()
        out = self.cdb("shell", stdin="begin\ninsert_karo users 3 Cy 1\ncount users\n"
                       "insert_karo users 3 Dup 1\nrollback\ncount users\n", code=1)
        self.assertEqual(["3", "2"], [l for l in out.splitlines() if l.isdigit()])
        self.cdb("shell", stdin="begin\ntable_banao t id:int\ninsert_karo t 1\n"
                 "drop_kro_table users\nyes\nlist_tables\ncommit\n")
        self.assertEqual("t\n", self.cdb("list_tables"))
        self.assertFalse((self.dir / "data" / "users.dat").exists())
        self.assertFalse((self.dir / "metadata" / "journal").exists())
        before = self.data("t")
        self.cdb("shell", stdin="begin\ninsert_karo t 2\n", code=1)  # never committed
        self.assertEqual(before, self.data("t"))
        self.cdb("shell", stdin="commit\n", code=1)
        self.cdb("shell", stdin="begin\nbegin\nrollback\n", code=1)

    def test_interrupted_commit_is_finished(self):
        self.users()
        journal = self.dir / "metadata" / "journal"
        row = b"7,Zed,1\n"
        journal.write_bytes(b"W %d data/users.dat\n%s\nend\n" % (len(row), row))
        self.assertIn("Zed", self.cdb("dikhao", "users"))
        self.assertFalse(journal.exists())
        for damaged in (b"W 3 data/users.dat\nab", b"D ../x\nend\n", b"D data/users.dat\n"):
            journal.write_bytes(damaged)
            self.cdb("dikhao", "users", code=1)
            self.assertIn("Zed", self.data())

    def test_a_damaged_journal_does_not_block_the_shell(self):
        self.users()
        (self.dir / "metadata" / "journal").write_bytes(b"W 3 data/users.dat\nab")
        out = self.cdb("shell", stdin="count users\ncount users\nlist_tables\n", code=1)
        self.assertEqual(3, out.count("Damaged journal"))

    @unittest.skipIf(os.name == "nt" or getattr(os, "geteuid", lambda: 1)() == 0, "needs folder permissions")
    def test_a_commit_that_cannot_finish_says_so_and_finishes_later(self):
        self.users()
        script = "begin\ninsert_karo users 3 Cy 1\ntable_banao t id:int\ncommit\nrollback\n"
        (self.dir / "data").chmod(0o500)
        try:
            out = self.cdb("shell", stdin=script, code=1)
        finally:
            (self.dir / "data").chmod(0o700)
        self.assertIn("will finish it", out)
        self.assertNotIn("rollback ok", out)  # it is too late for that
        self.assertEqual("3\n", self.cdb("count", "users"))
        self.assertEqual("t\nusers\n", self.cdb("list_tables"))

    def test_an_unreadable_data_file_is_never_taken_for_an_empty_one(self):
        self.users()
        data = self.dir / "data" / "users.dat"
        data.unlink()
        data.mkdir()  # opens, but every read fails
        for command in (["count", "users"], ["dikhao", "users", "where", "id", "=", "1"],
                        ["insert_karo", "users", "3", "Cy", "1"], ["export_csv", "users", "o.csv"]):
            self.cdb(*command, code=1)
        self.assertTrue(data.is_dir())
        (self.dir / "folder.csv").mkdir()
        self.assertIn("folder.csv", self.cdb("import_csv", "users", "folder.csv", code=1))

    def test_killed_writes_lose_nothing(self):
        """Kills writers at random moments: each command must have happened fully or not at all."""
        self.cdb("table_banao", "a", "id:int:pk", "v:string")
        self.cdb("table_banao", "b", "id:int:pk", "a:int:fk=a.id")
        (self.dir / "a.csv").write_text("id,v\n" + "".join(f"{i},{'x' * 200}\n" for i in range(-3000, 0)))
        self.cdb("import_csv", "a", "a.csv")
        started = time.monotonic()
        self.cdb("insert_karo", "a", "0", "first")
        duration = time.monotonic() - started
        picker = random.Random(1)
        done = {0}
        killed = 0
        for i in range(1, 41):
            # Two files in one commit, so that the journal is used.
            process = subprocess.Popen([BIN, "shell"], cwd=self.dir, stdin=subprocess.PIPE,
                                       stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
            process.stdin.write(f"begin\ninsert_karo a {i} new\ninsert_karo b {i} {i}\ncommit\n".encode())
            process.stdin.close()
            time.sleep(picker.uniform(0, 2 * duration))
            process.kill()
            acknowledged = b"commit ok" in process.stdout.read()
            process.stdout.close()
            process.wait()
            killed += not acknowledged
            rows = {int(line.split(",")[0]) for line in self.table_lines("a") if not line.startswith("-")}
            children = {int(line.split(",")[0]) for line in self.table_lines("b")}
            self.assertEqual(rows - {0}, children, f"half a commit after {i}")
            self.assertLessEqual(done, rows, f"lost rows after {i}")
            self.assertTrue(i in rows or not acknowledged, f"{i} was acknowledged and lost")
            self.assertEqual("1\n" if i in rows else "0\n", self.cdb("count", "a", "where", "id", "=", str(i)))
            done = rows
        self.assertEqual("3000\n", self.cdb("count", "a", "where", "id", "<", "0"))
        self.assertGreater(killed, 0)

    def table_lines(self, table):
        self.cdb("list_tables")  # finishes an interrupted commit
        return self.data(table).splitlines()

    def test_db_option(self):
        self.cdb("--db", "other", "table_banao", "t", "id:int")
        self.cdb("--db", "other", "insert_karo", "t", "1")
        self.assertEqual("1\n", self.cdb("--db", "other", "count", "t"))
        self.assertTrue((self.dir / "other" / "data" / "t.dat").exists())
        self.assertFalse((self.dir / "data").exists())

    def test_csv_import_export(self):
        self.users()
        self.cdb("insert_karo", "users", "3", 'Smith, "Jo"', "")
        self.cdb("export_csv", "users", "out.csv")
        self.cdb("export_csv", "users", "out.csv", code=1)
        self.cdb("delete_karo", "users", stdin="yes\n")
        self.assertIn("Imported 3", self.cdb("import_csv", "users", "out.csv"))
        self.assertIn('Smith, "Jo"', self.cdb("dikhao", "users"))
        before = self.data()
        for text in ("id,name,age\n4,Ok,1\n1,Duplicate,1\n", "id,name\n4,x\n",
                     "id,name,name\n4,x,y\n", "id,name,age\n4,x,old\n", ""):
            (self.dir / "bad.csv").write_text(text)
            self.cdb("import_csv", "users", "bad.csv", code=1)
            self.assertEqual(before, self.data())
        (self.dir / "ok.csv").write_text("\ufeffname,age,id\r\nNew,5,4\r\n", encoding="utf-8")
        self.cdb("import_csv", "users", "ok.csv")
        self.assertIn("4,New,5", self.data())

    def test_export_leaves_other_files_alone(self):
        self.users()
        mine = self.dir / "out.csv.tmp"
        mine.write_text("mine")
        self.cdb("export_csv", "users", "out.csv", code=1)
        self.assertEqual("mine", mine.read_text())

    def test_very_small_floats(self):
        self.cdb("table_banao", "f", "x:float")
        for value in ("1e-320", "1", "2.5"):
            self.cdb("insert_karo", "f", value)
        self.assertEqual([["3.5", "1e-320"]], self.rows("f", "columns", "sum(x),min(x)"))

    def test_large_import_with_keys_is_fast(self):
        self.cdb("table_banao", "p", "id:int:pk")
        self.cdb("table_banao", "c", "id:int:pk", "p:int:fk=p.id")
        rows = range(50000)
        (self.dir / "p.csv").write_text("id\n" + "".join(f"{i}\n" for i in rows))
        (self.dir / "c.csv").write_text("id,p\n" + "".join(f"{i},{i}\n" for i in rows))
        self.cdb("import_csv", "p", "p.csv")
        self.cdb("import_csv", "c", "c.csv")
        self.assertEqual("50000\n", self.cdb("count", "c"))

    def test_usage_and_exit_codes(self):
        self.cdb(code=2)
        self.cdb("nope", code=2)
        self.assertIn("insert_karo", self.cdb("help"))
        self.cdb("dikhao", "missing", code=1)
        self.assertFalse((self.dir / "metadata").exists())


if __name__ == "__main__":
    unittest.main()

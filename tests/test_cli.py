"""Black-box tests of the cdb executable. Run through ctest, or set CDB_BIN."""
import os
import subprocess
import tempfile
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
                                capture_output=True, text=True, encoding="utf-8")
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

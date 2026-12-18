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

    def test_usage_and_exit_codes(self):
        self.cdb(code=2)
        self.cdb("nope", code=2)
        self.assertIn("insert_karo", self.cdb("help"))
        self.cdb("dikhao", "missing", code=1)
        self.assertFalse((self.dir / "metadata").exists())


if __name__ == "__main__":
    unittest.main()

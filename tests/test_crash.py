"""Stops cdb before each of its changes to a file, and also loses what was not yet
flushed to disk, as a power cut would. No finished command may be lost, no other may
be left half done. macOS only; run through ctest."""
import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

BIN = os.path.abspath(os.environ["CDB_BIN"])
LIB = os.path.abspath(os.environ["CRASH_LIB"])

SETUP = "table_banao a id:int:pk v:string\ntable_banao b id:int:pk a:int:fk=a.id\ninsert_karo a 1 one\n"
# Each step is one command or transaction; what `state` shows after it is worked out by running it.
STEPS = ["insert_karo a 2 two\n",
         "begin\ninsert_karo a 3 three\ninsert_karo b 1 3\ncommit\n",
         "insert_karo a 4 four\n",  # after a journal was used
         "rename_column a v w\n",
         "begin\ndrop_kro_table b\nyes\ndelete_karo a where id = 1\ncommit\n",
         "table_banao b x:int\n"]


def cdb(folder, script, **env):
    return subprocess.run([BIN, "shell"], cwd=folder, input=script, capture_output=True, text=True, timeout=20,
                          env={**os.environ, "DYLD_INSERT_LIBRARIES": LIB, **{k: str(v) for k, v in env.items()}})


seen_before = {}


def state(folder):
    """Everything a user can see, through full scans and through the indexes."""
    # Many crashes leave the same files. Indexes depend on the time of a data file too.
    key = tuple((str(p.relative_to(folder)), p.read_bytes(), p.suffix == ".dat" and p.stat().st_mtime_ns)
                for p in sorted(folder.rglob("*")) if p.is_file())
    if key not in seen_before:
        seen_before[key] = look(folder)
    return seen_before[key]


def look(folder):
    tables = cdb(folder, "list_tables\n")
    script = "".join(f"describe_kro {t}\ndikhao {t}\n" for t in tables.stdout.split())
    script += "".join(f"count a where id = {i}\n" for i in range(1, 5))
    result = cdb(folder, script)
    return tables.stdout + tables.stderr + result.stdout + result.stderr


class CrashTest(unittest.TestCase):
    def test_every_crash(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            now = root / "now"
            now.mkdir()
            self.assertEqual(0, cdb(now, SETUP).returncode)
            os.sync()
            # What the disk holds for sure: the last flushed version of each folder.
            flushed = {name: self.copy(now / name, root / f"flushed-{name}") for name in ("data", "metadata")}
            before = state(self.copy(now, root / "probe"))
            tried = 0
            for step in STEPS:
                finished = self.copy(now, root / "finished")
                self.assertEqual(0, cdb(finished, step).returncode, step)
                after = state(finished)
                self.assertNotEqual(before, after)
                for point in range(1, 200):
                    trace = root / "trace"
                    trace.unlink(missing_ok=True)
                    crashed = self.copy(now, root / "crashed")
                    code = cdb(crashed, step, CRASH_AT=point, CRASH_TRACE=trace).returncode
                    lines = trace.read_text().splitlines() if trace.exists() else []
                    self.check_flushed_before_rename(lines)
                    kind, path = lines[-1].split("\t") if lines else ("", "")
                    if kind == "sync" and Path(path).name in flushed:
                        name = Path(path).name
                        flushed[name] = self.copy(crashed / name, root / f"flushed-{name}")
                    allowed = {before, after} if code == 99 else {after}
                    for lost in ((), ("data",), ("metadata",), ("data", "metadata")):
                        disk = self.copy(crashed, root / "disk")
                        for name in lost:
                            self.copy(flushed[name], disk / name)
                        seen = state(disk)
                        tried += 1
                        self.assertIn(seen, allowed, f"{step!r} stopped before change {point} (last: {lines[-1:]}), "
                                                     f"losing unflushed changes in {lost}")
                    if code != 99:
                        now = self.copy(crashed, root / "next").rename(root / f"now-{STEPS.index(step)}")
                        break
                else:
                    self.fail("never finished")
                before = after
            self.assertGreater(tried, 100)
            print(f"{tried} crashes tried, {len(seen_before)} different states of the disk")

    def check_flushed_before_rename(self, lines):
        last = {}
        for line in lines:
            kind, path = line.split("\t")
            if kind == "rename":
                name = Path(path).name + ".tmp"
                self.assertEqual("sync", last.get(name), f"{name} was renamed before it was flushed")
            last[Path(path).name] = kind

    @staticmethod
    def copy(source, target):
        shutil.rmtree(target, ignore_errors=True)
        return Path(shutil.copytree(source, target))


if __name__ == "__main__":
    unittest.main()

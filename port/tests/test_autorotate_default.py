#!/usr/bin/env python3
"""Auto-rotate default — behavioural test of the real init.sh.in block.

Extracts the `db_sql` helper and the `ROT_MARK` / accelerometer_rotation
seeding block from init.sh.in and runs them under `busybox sh` against a
temporary executable sqlite3 shim (Python's sqlite3 module, no host sqlite3
binary required).  The shim understands `.timeout MS` on stdin, like the
guest's /system/xbin/sqlite3.  Absolute guest paths (/system, /data) are
mapped into the temporary guest root so the unprivileged test can execute
the init block verbatim.

Covers:
  1. existing settings.db with accelerometer_rotation=1, no ROT_MARK -> 0 + mark
  2. user later sets 1 while ROT_MARK exists -> re-running the block keeps 1
  3. missing settings.db -> does not create ROT_MARK
  4. failing sqlite3 (non-zero exit) -> does not create ROT_MARK
"""
import os
import pathlib
import sqlite3
import tempfile

from t3ds import *

SH = "busybox" if have("busybox") else "sh"
SQLITE3_EXE = "/system/xbin/sqlite3"
SETTINGS_DB = "/data/data/com.android.providers.settings/databases/settings.db"
ROT_MARK = "/data/.cyano3ds_autorotate_off"

init = read(INITRAMFS_SRC / "init.sh.in")

s = init.index("db_sql() {")
e = init.index("\n\t\tsettings_get() {", s)
db_sql_fn = init[s:e]

s = init.index("\t\tROT_MARK=/data/.cyano3ds_autorotate_off")
e = init.index("\t\t# Window/transition animations off.", s)
rot_block = init[s:e]
check("db_sql \"$SETTINGS_DB\"" in rot_block and ROT_MARK in rot_block,
      "failed to extract the autorotate default seeding block from init.sh.in")

# Python-backed sqlite3 shim: handles `.timeout MS` and SQL lines on stdin
# exactly as db_sql feeds them, and can be forced to fail on demand.
SHIM = """#!/usr/bin/env python3
import os, sqlite3, sys
if os.environ.get("AUTOROTATE_SQLITE3_FAIL"):
    sys.stderr.write("simulated sqlite3 failure\\n")
    sys.exit(1)
con = sqlite3.connect(sys.argv[1], timeout=0)
script = sys.stdin.read()
trace = os.environ.get("AUTOROTATE_SQLITE3_TRACE")
if trace:
    with open(trace, "a") as f:
        f.write(script)
for line in script.splitlines():
    line = line.strip()
    if line.startswith(".timeout "):
        con.execute("PRAGMA busy_timeout=" + line.split()[1])
        continue
    if not line or line.startswith("."):
        continue
    for row in con.execute(line):
        print("|".join("" if v is None else str(v) for v in row))
con.commit()
"""


def virtualize(text, root):
    """Map the init script's absolute guest paths into a temporary guest root."""
    return (text.replace(SQLITE3_EXE, "\0SQLITE3\0")
                .replace("/data/", "\0DATA\0")
                .replace("\0SQLITE3\0", str(root / "system/xbin/sqlite3"))
                .replace("\0DATA\0", str(root / "data") + "/"))


def make_guest(root, value=None):
    """Build a guest root with the shim and optionally a seeded settings.db."""
    (root / "system/xbin").mkdir(parents=True)
    (root / "data/data/com.android.providers.settings/databases").mkdir(parents=True)
    shim = root / "system/xbin/sqlite3"
    shim.write_text(SHIM)
    shim.chmod(0o755)
    sdb = root / SETTINGS_DB.lstrip("/")
    if value is not None:
        db = sqlite3.connect(str(sdb))
        db.execute("CREATE TABLE system (_id INTEGER PRIMARY KEY AUTOINCREMENT,"
                   "name TEXT UNIQUE ON CONFLICT REPLACE, value TEXT)")
        db.execute("INSERT INTO system (name, value) VALUES ('accelerometer_rotation', ?)",
                   (value,))
        db.commit()
        db.close()
    return sdb, root / ROT_MARK.lstrip("/")


def run_block(root, env_extra=None):
    """Execute the extracted db_sql + autorotate block under busybox sh."""
    body = ("say() { echo \"$*\"; }\n"
            + f"SETTINGS_DB={SETTINGS_DB}\n"
            + db_sql_fn + "\n"
            + rot_block + "\n")
    script = root / "autorotate-block.sh"
    script.write_text(virtualize(body, root))
    env = dict(os.environ)
    env["LOGF"] = str(root / "log")
    if env_extra:
        env.update(env_extra)
    cmd = ["busybox", "sh", str(script)] if SH == "busybox" else ["sh", str(script)]
    return run(cmd, env=env)


def get_rotation(sdb):
    if not sdb.exists():
        return None
    db = sqlite3.connect(str(sdb))
    try:
        row = db.execute("SELECT value FROM system WHERE name='accelerometer_rotation'").fetchone()
    finally:
        db.close()
    return row[0] if row else None


def set_rotation(sdb, value):
    db = sqlite3.connect(str(sdb))
    db.execute("INSERT OR REPLACE INTO system (name, value) VALUES ('accelerometer_rotation', ?)",
               (value,))
    db.commit()
    db.close()


with tempfile.TemporaryDirectory(prefix="autorotate-test-") as td:
    td = pathlib.Path(td)

    # 1. Existing settings.db with accelerometer_rotation=1, no ROT_MARK.
    guest = td / "initial"
    sdb, mark = make_guest(guest, value="1")
    trace = guest / "shim-trace"
    r = run_block(guest, {"AUTOROTATE_SQLITE3_TRACE": str(trace)})
    check(r.returncode == 0, f"init autorotate block failed on initial run: {r.stderr}")
    check(get_rotation(sdb) == "0",
          f"auto-rotate default did not set accelerometer_rotation=0 (got {get_rotation(sdb)!r})")
    check(mark.is_file(), "ROT_MARK was not created after the one-time default")
    trace_text = trace.read_text() if trace.exists() else ""
    check(".timeout 5000" in trace_text and "accelerometer_rotation', '0'" in trace_text,
          "db_sql did not pass .timeout and the autorotate SQL to the sqlite3 shim")

    # 2. User enables auto-rotate while ROT_MARK exists: re-running preserves 1.
    set_rotation(sdb, "1")
    r = run_block(guest)
    check(r.returncode == 0, f"init autorotate block failed on user-choice run: {r.stderr}")
    check(get_rotation(sdb) == "1",
          f"user's accelerometer_rotation=1 was not preserved (got {get_rotation(sdb)!r})")
    check("left at the user's Settings choice" in r.stdout,
          "the block did not report leaving the user's choice alone")

    # 3. Missing settings.db: no ROT_MARK (first boot handled after bootCompleted).
    guest = td / "no-db"
    sdb, mark = make_guest(guest, value=None)
    r = run_block(guest)
    check(r.returncode == 0, f"init autorotate block failed with no settings.db: {r.stderr}")
    check(not mark.exists(), "ROT_MARK created even though settings.db was missing")
    check(not sdb.exists(), "sqlite3 shim was invoked despite missing settings.db")

    # 4. Failing sqlite3 (non-zero exit): no ROT_MARK, existing value untouched.
    guest = td / "fail"
    sdb, mark = make_guest(guest, value="1")
    r = run_block(guest, {"AUTOROTATE_SQLITE3_FAIL": "1"})
    check(r.returncode == 0, f"init autorotate block returned non-zero on sqlite3 failure: {r.stderr}")
    check(not mark.exists(), "ROT_MARK created even though sqlite3 failed")
    check(get_rotation(sdb) == "1",
          f"setting changed despite sqlite3 failure (got {get_rotation(sdb)!r})")
    check("sqlite3 FAILED" in r.stdout, "the block did not log the sqlite3 failure")

done()

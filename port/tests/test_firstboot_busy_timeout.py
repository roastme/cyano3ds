#!/usr/bin/env python3
"""First-boot settings.db lock contention — behavioural check.

Runs the real `db_sql` shell helper from init.sh.in against a sqlite3 shim
that honours `.timeout MS` (as the guest /system/xbin/sqlite3 does), while a
separate process holds an EXCLUSIVE lock on settings.db the way
SettingsProvider does during Android boot.  Without the busy timeout, the
first-boot screen-off-timeout migration loses the race and CM7/CM6's 60000 ms
default stays active while the console boots.
"""
import pathlib
import sqlite3
import subprocess
import sys
import tempfile
import time

from t3ds import *

init = read(INITRAMFS_SRC / "init.sh.in")
start = init.index("db_sql() {")
end = init.index("\n\t\tsettings_get() {", start)
db_sql_fn = init[start:end]

# The guest shell supports `.timeout MS` on stdin (CM7 external/sqlite/dist/shell.c
# do_meta_command -> sqlite3_busy_timeout) and prints nothing for it.
shim = """#!/usr/bin/env python3
import sqlite3, sys
con = sqlite3.connect(sys.argv[1], timeout=0)
script = sys.stdin.read()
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

holder = """#!/usr/bin/env python3
import sqlite3, sys, time, pathlib
con = sqlite3.connect(sys.argv[1], isolation_level=None)
con.execute("PRAGMA busy_timeout=0")
con.execute("BEGIN EXCLUSIVE")
pathlib.Path(sys.argv[2]).write_text("locked")
time.sleep(0.6)
con.execute("COMMIT")
con.close()
"""


def make_sdb(path):
    con = sqlite3.connect(str(path))
    con.execute("CREATE TABLE system (name TEXT UNIQUE ON CONFLICT REPLACE, value TEXT)")
    con.execute("INSERT INTO system VALUES ('screen_off_timeout', '60000')")
    con.commit()
    con.close()


def locked_write(td, use_helper):
    td.mkdir(parents=True, exist_ok=True)
    sdb = td / "settings.db"
    make_sdb(sdb)
    shim_path = td / "sqlite3"
    shim_path.write_text(shim)
    shim_path.chmod(0o755)
    holder_path = td / "holder.py"
    holder_path.write_text(holder)
    stamp = td / "locked"
    h = subprocess.Popen([sys.executable, str(holder_path), str(sdb), str(stamp)])
    try:
        deadline = time.monotonic() + 5
        while not stamp.exists() and time.monotonic() < deadline:
            time.sleep(0.01)
        check(stamp.exists(), "failed to acquire the EXCLUSIVE test lock")
        sql = "INSERT OR REPLACE INTO system (name, value) VALUES ('screen_off_timeout', '-1');"
        if use_helper:
            body = (db_sql_fn.replace("/system/xbin/sqlite3", f'"{shim_path}"') +
                    f'\ndb_sql "{sdb}" "{sql}"\n')
        else:
            # Same write, but without the `.timeout` dot-command on stdin.
            body = f'printf "%s\\n" "{sql}" | "{shim_path}" "{sdb}"\n'
        script = td / ("helper.sh" if use_helper else "no-timeout.sh")
        script.write_text(body)
        return run(["sh", str(script)], cwd=str(td))
    finally:
        h.wait(timeout=10)


with tempfile.TemporaryDirectory() as td:
    td = pathlib.Path(td)
    # With `.timeout 5000`, db_sql waits out SettingsProvider's lock and
    # writes the -1 default on the first attempt.
    r = locked_write(td / "with-timeout", True)
    con = sqlite3.connect(str(td / "with-timeout" / "settings.db"))
    val = con.execute("SELECT value FROM system WHERE name='screen_off_timeout'").fetchone()
    con.close()
    check(r.returncode == 0 and val == ("-1",),
          f"db_sql lost the settings.db lock race: rc={r.returncode} val={val} err={r.stderr}")

    # The same lock without `.timeout` fails immediately with SQLITE_BUSY —
    # proving the lock is real and `.timeout` is the fix, not a weaker test.
    r2 = locked_write(td / "without-timeout", False)
    con = sqlite3.connect(str(td / "without-timeout" / "settings.db"))
    val2 = con.execute("SELECT value FROM system WHERE name='screen_off_timeout'").fetchone()
    con.close()
    check(r2.returncode != 0 and "database is locked" in r2.stderr and val2 == ("60000",),
          f"control without .timeout unexpectedly succeeded: rc={r2.returncode} "
          f"val={val2} err={r2.stderr}")

done()

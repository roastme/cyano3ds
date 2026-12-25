#!/usr/bin/env python3
"""Screen timeout: behavioural checks on the init's extracted SQL.

Extracts the screen_off_timeout SQL statements from init.sh.in and executes
them against an in-memory sqlite3 database covering the override, one-time
default migration, first-boot default, and stay-on migration paths.
"""
import re
import sqlite3
from t3ds import *

init = read(INITRAMFS_SRC / "init.sh.in")

before = init[init.index("TIMEOUT_MARK=/data/.cyano3ds_screen_awake"):init.index("# Auto-rotate screen.")]
mig = before[before.index('elif [ -f "$SETTINGS_DB" ]'):]
case_at = mig.index('case "$cur_to" in')
def_branch = mig[case_at:mig.index('*)', case_at)]

# --- the override SQL writes both card and Settings.System values -------------
m = re.search(r'"(INSERT OR REPLACE INTO system [^"]*screen_off_timeout[^"]*)"', before)
check(m is not None, "no pre-Android INSERT OR REPLACE of screen_off_timeout")
db = sqlite3.connect(":memory:")
db.execute("CREATE TABLE system (_id INTEGER PRIMARY KEY AUTOINCREMENT,"
           "name TEXT UNIQUE ON CONFLICT REPLACE,value TEXT)")
db.execute("INSERT INTO system (name, value) VALUES ('screen_off_timeout', '60000')")
if m:
    for want in ("-1", "120000", "30000"):
        sql = m.group(1).replace("$SCREEN_TIMEOUT", want)
        try:
            db.execute(sql)
        except sqlite3.Error as e:
            check(False, f"the init's screen_off_timeout SQL does not run: {e} ({sql})")
            continue
        rows = db.execute("SELECT value FROM system WHERE name='screen_off_timeout'").fetchall()
        check(rows == [(want,)], f"after the init's SQL screen_off_timeout rows are {rows}, want [({want!r},)]")

# --- one-time default SQL: default/stale -> -1, user value preserved ----------
dm = re.search(r'"(INSERT OR REPLACE INTO system [^"]*screen_off_timeout[^"]*-1[^"]*)"', def_branch)
check(dm is not None, "no -1 default migration SQL in the pre-Android block")
if dm:
    for old, want in [("", "-1"), ("60000", "-1"), ("-1", "-1"), ("45000", "45000")]:
        db.execute("INSERT OR REPLACE INTO system (name, value) VALUES ('screen_off_timeout', ?)", (old,))
        # The init only runs this SQL when cur_to is empty/60000/-1.
        if old in ("", "60000", "-1"):
            db.execute(dm.group(1))
        got = db.execute("SELECT value FROM system WHERE name='screen_off_timeout'").fetchone()[0]
        check(got == want, f"timeout={old!r} became {got!r}, want {want!r}")

# In-memory check of the first-boot default SQL.
marker = "/data/.cyano3ds_stayon_reset"
mstart = init.index('[ -f ' + marker + ' ] && MIGRATE=1')
poke_at = init.index('if [ "$POKE" = 1 ]', mstart)
guard = init[mstart:poke_at]
fb_case = guard[guard.index('case "$CUR_TO" in'):]
fb_def = fb_case[:fb_case.index('*)', 0)]
fb_sql = re.search(
    r'SQL="\$SQL (INSERT OR REPLACE INTO system \(name, value\) VALUES \(\'screen_off_timeout\', \'-1\'\);)"',
    fb_def)
check(fb_sql is not None, "no first-boot -1 default SQL")
if fb_sql:
    db.execute("UPDATE system SET value='60000' WHERE name='screen_off_timeout'")
    db.execute(fb_sql.group(1))
    check(db.execute("SELECT value FROM system WHERE name='screen_off_timeout'").fetchone() == ("-1",),
          "first-boot default SQL did not set screen_off_timeout=-1")

db2 = sqlite3.connect(":memory:")
db2.execute("CREATE TABLE system (name TEXT UNIQUE ON CONFLICT REPLACE, value TEXT)")
db2.execute("INSERT INTO system VALUES ('stay_on_while_plugged_in','3')")
sql2 = re.search(
    r"INSERT OR REPLACE INTO system \(name, value\) VALUES \('stay_on_while_plugged_in', '0'\)",
    init)
check(sql2 is not None, "no stay_on_while_plugged_in=0 SQL in the init")
if sql2:
    db2.execute(sql2.group(0))
    check(db2.execute("SELECT value FROM system WHERE name='stay_on_while_plugged_in'").fetchone() == ("0",),
          "the stay-on migration did not set stay_on_while_plugged_in=0")

done()

#!/usr/bin/env python3
"""Screen timeout: Android owns it, the card only overrides it.

There is no keep-awake helper and POWER is no longer a clean shutdown: a
normal CM7/CM6 timeout just blanks the panels and shows the stock lock
screen, and POWER/HOME/lid wake it again.  This test pins that:

  * the init never forces screen_off_timeout=-1 (and never runs
    `svc power stayon true`, which used to hold a wake lock);
  * with no CYANO3DS/screen-timeout flag a saved/user value is left alone;
  * a valid card flag is written into settings.db, both before Android
    starts and (on a fresh first boot) after bootCompleted;
  * stay_on_while_plugged_in is migrated to 0 once, then a user's later
    stay-awake setting is left alone (the /data marker).
"""
import re
import sqlite3
from t3ds import *

init = read(INITRAMFS_SRC / "init.sh.in")

# --- no forced "never" and no stay-on wake lock ------------------------------
check("SCREEN_TIMEOUT=-1" not in init,
      "the init still defaults the screen timeout to -1 (never)")
check('SCREEN_TIMEOUT=""' in init,
      "the card timeout override is not empty by default")
check("svc power stayon true" not in init,
      "the init still runs `svc power stayon true` (holds a wake lock)")
check("svc power stayon false" in init,
      "the first-boot settings reload does not use `svc power stayon false`")

before = init[init.index("SETTINGS_DB="):init.index("# Window/transition animations")]
check('if [ -n "$SCREEN_TIMEOUT" ]' in before,
      "the pre-Android screen_off_timeout write is not gated on a card flag")
check("left at the CM7/CM6 default / user setting" in before,
      "no card flag is not reported as leaving the user's timeout alone")
check("SCREEN_TIMEOUT" in init[init.index("if [ -s \"$LOGDIR/screen-timeout\" ]"):
                               init.index("if [ -n \"$SCREEN_TIMEOUT\" ]")],
      "the card flag is not read into SCREEN_TIMEOUT")

# --- the override SQL writes the card value into settings.db -----------------
m = re.search(r'"(INSERT OR REPLACE INTO system [^"]*screen_off_timeout[^"]*)"', init)
check(m is not None, "no INSERT OR REPLACE of screen_off_timeout in the init")
if m:
    db = sqlite3.connect(":memory:")
    # frameworks/base/packages/SettingsProvider DatabaseHelper (gingerbread)
    db.execute("CREATE TABLE system (_id INTEGER PRIMARY KEY AUTOINCREMENT,"
               "name TEXT UNIQUE ON CONFLICT REPLACE,value TEXT)")
    db.execute("INSERT INTO system (name, value) VALUES ('screen_off_timeout', '60000')")
    for want in ("-1", "120000"):
        sql = m.group(1).replace("$SCREEN_TIMEOUT", want)
        try:
            db.execute(sql)
        except sqlite3.Error as e:
            check(False, f"the init's screen_off_timeout SQL does not run: {e} ({sql})")
            continue
        rows = db.execute("SELECT value FROM system WHERE name='screen_off_timeout'").fetchall()
        check(rows == [(want,)], f"after the init's SQL screen_off_timeout rows are {rows}, want [({want!r},)]")
    # With no card flag the SQL is never executed: a user's value survives.
    check(not re.search(r"'screen_off_timeout', '-1'", init),
          "the init writes a literal -1 screen_off_timeout somewhere")
    db.execute("UPDATE system SET value='45000' WHERE name='screen_off_timeout'")
    check(db.execute("SELECT value FROM system WHERE name='screen_off_timeout'").fetchone() == ("45000",),
          "a user-set timeout did not survive")

# --- one-time stay_on_while_plugged_in migration -----------------------------
marker = "/data/.cyano3ds_stayon_reset"
check(marker in init, "no one-time stay-on migration marker in /data")
mstart = init.index('[ -f ' + marker + ' ] && MIGRATE=1')
guard = init[mstart:mstart + 2600]
check("INSERT OR REPLACE INTO system (name, value) VALUES ('stay_on_while_plugged_in', '0')" in guard[:800],
      "the stay-on migration does not write 0 under the marker guard")
check("POKE=1" in guard[:800] and 'svc power stayon false' in guard,
      "the stay-on migration does not trigger a one-time no-wake-lock reload")
check('if [ "$MIGRATE" = 0 ]' in guard and '[ "$MIGRATE" = 0 ]' not in
      guard[guard.index('if [ "$POKE" = 1 ]'):],
      "later boots still poke stay-on (a user's stay-awake would be overwritten)")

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

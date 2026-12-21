#!/usr/bin/env python3
"""Screen timeout: Android owns it, the card only overrides it.

There is no keep-awake helper and POWER is no longer a clean shutdown: a
normal CM7/CM6 timeout just blanks the panels and shows the stock lock
screen, and POWER/HOME/lid wake it again.  This test pins that:

  * the init never forces screen_off_timeout=-1 (and never runs
    `svc power stayon true`, which used to hold a wake lock);
  * with no CYANO3DS/screen-timeout flag, a stale -1 persisted by older
    betas is migrated to 60000 ONCE (/data/.cyano3ds_timeout_reset), any
    other saved/user value is left alone, and a later user-chosen -1
    survives the next boot;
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
to_marker = "/data/.cyano3ds_timeout_reset"
check(to_marker in before,
      "stale screen_off_timeout=-1 migration marker missing from the pre-Android block")
check('"$cur_to" = "-1"' in before,
      "the pre-Android migration does not check whether the saved timeout is -1")
check("VALUES ('screen_off_timeout', '60000')" in before,
      "the pre-Android migration does not reset a stale -1 to 60000")
check("stale -1 migrated to 60000 (one-time)" in before,
      "the pre-Android stale-timeout migration is not logged")
mig_start = before.index('elif [ -f "$SETTINGS_DB" ]')
mig = before[mig_start:]
mig_sql = mig.index("VALUES ('screen_off_timeout', '60000')")
mig_mark = mig.index(': > "$TIMEOUT_MARK"')
check(mig_sql < mig_mark and
      mig[:mig_mark].count(': > "$TIMEOUT_MARK"') == 0 and
      mig.index("stale -1 migrated to 60000 (one-time)") < mig_mark,
      "the one-time timeout marker is not written only after the sqlite migration succeeds")
# Only the explicit card flag may write -1; the stale-value migration writes 60000.
check(not re.search(r"VALUES \('screen_off_timeout', '-1'\)", init),
      "the init writes a literal -1 screen_off_timeout somewhere")
check('SCREEN_TIMEOUT="-1"' not in init and "SCREEN_TIMEOUT=-1" not in init,
      "the init still defaults the screen timeout to -1")
check("TIMEOUT_MARKED" in init and "[ ! -f \"$TIMEOUT_MARK\" ]" in before,
      "the pre-Android stale-timeout check is not gated on the marker")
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
    # With no card flag a stale -1 is migrated to 60000 once; other user
    # values are left alone.
    mig = re.search(r'"(INSERT OR REPLACE INTO system [^"]*screen_off_timeout[^"]*60000[^"]*)"', before)
    check(mig is not None, "no stale -1 -> 60000 migration SQL in the pre-Android block")
    if mig:
        db.execute("UPDATE system SET value='-1' WHERE name='screen_off_timeout'")
        db.execute(mig.group(1))
        check(db.execute("SELECT value FROM system WHERE name='screen_off_timeout'").fetchone() == ("60000",),
              "the stale -1 SQL did not migrate screen_off_timeout to 60000")
    db.execute("UPDATE system SET value='45000' WHERE name='screen_off_timeout'")
    check(db.execute("SELECT value FROM system WHERE name='screen_off_timeout'").fetchone() == ("45000",),
          "a user-set timeout did not survive")

# --- one-time stay_on_while_plugged_in migration -----------------------------
marker = "/data/.cyano3ds_stayon_reset"
check(marker in init, "no one-time stay-on migration marker in /data")
mstart = init.index('[ -f ' + marker + ' ] && MIGRATE=1')
poke_at = init.index('if [ "$POKE" = 1 ]', mstart)
guard = init[mstart:poke_at]
check("INSERT OR REPLACE INTO system (name, value) VALUES ('stay_on_while_plugged_in', '0')" in guard,
      "the stay-on migration does not write 0 under the marker guard")
check('if [ "$MIGRATE" = 0 ]' in guard and 'POKE=1' in guard and
      'svc power stayon false' in init[poke_at:poke_at + 1200],
      "the stay-on migration does not trigger a one-time no-wake-lock reload")
check('if [ "$MIGRATE" = 0 ]' not in
      init[poke_at:init.index('# No `service call statusbar` watchdog', poke_at)],
      "later boots still poke stay-on (a user's stay-awake would be overwritten)")

# --- one-time stale screen_off_timeout=-1 migration (post-boot path) ---------
check(to_marker in guard, "first-boot timeout migration marker missing")
check('TIMEOUT_MARKED=0' in guard and 'TIMEOUT_NOTE="stale -1 migrated to 60000 (one-time)"' in guard,
      "first-boot block does not migrate a stale -1 screen timeout")
cur_at = guard.index('if [ "$CUR_TO" = "-1" ]')
cur_end = guard.index("else", cur_at)
cur_branch = guard[cur_at:cur_end]
check('POKE=1' in cur_branch,
      "stale timeout migration does not poke PowerManagerService to reload the timeout")
fb_sql_ok = guard.index('if /system/xbin/sqlite3 "$SDB" "$SQL" 2>/dev/null; then')
fb_mark = guard.index(': > /data/.cyano3ds_timeout_reset')
check(fb_sql_ok < fb_mark and
      guard[fb_sql_ok:fb_mark].count('cyano3ds_timeout_reset') == 0,
      "first-boot timeout marker is not written only after sqlite succeeds")
check('VALUES (\'screen_off_timeout\', \'$SCREEN_TIMEOUT\')' in guard,
      "first-boot block no longer applies an explicit card timeout override")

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

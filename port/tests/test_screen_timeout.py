#!/usr/bin/env python3
"""Screen timeout: -1 (never auto-sleep/lock) by default, card and
Settings.System overrides, one-time marker.

Beta4's phone-like 60 s default (screen timeout -> stock lock screen ->
suspend) is disabled by default: fresh/upgraded boots default
screen_off_timeout to -1 ("never"), keeping the console awake like pre-beta4
/ Horizon.  /data/.cyano3ds_screen_awake guards the one-time default
migration so a timeout the user later picks in Settings survives the next
boot.  Boot precedence:

  1. CYANO3DS/screen-timeout (temporary card override, does NOT set marker)
  2. Settings.System cyano3ds_screen_timeout (sets marker when applied)
  3. built-in default -1 (sets marker once when no user value exists)

A stored user value (e.g. 45000) is never overwritten, no stale
"60000 default" migration remains, and sqlite failure never sets the marker.
"""
import re
import sqlite3
from t3ds import *

init = read(INITRAMFS_SRC / "init.sh.in")

settings_blk = init[init.index("SETTINGS_DB="):init.index("# Live Android log")]
before = init[init.index("TIMEOUT_MARK=/data/.cyano3ds_screen_awake"):init.index("# Auto-rotate screen.")]
fb = init[init.index('if [ -x /system/bin/svc ]'):init.index('# No `service call statusbar` watchdog')]

# --- defaults and markers ----------------------------------------------------
check('SCREEN_TIMEOUT=""' in before,
      "the card/UI timeout override is not empty by default")
check("/data/.cyano3ds_screen_awake" in before and "/data/.cyano3ds_screen_awake" in fb,
      "new one-time screen-awake migration marker missing")
check(".cyano3ds_timeout_reset" not in init,
      "old beta4 .cyano3ds_timeout_reset marker still present")
check("VALUES ('screen_off_timeout', '60000')" not in init,
      "stale 60000 default migration still present")
check("svc power stayon true" not in init,
      "the init still runs `svc power stayon true` (holds a wake lock)")
check("svc power stayon false" in fb,
      "the first-boot settings reload does not use `svc power stayon false`")
check("one-time default: never auto-sleep/lock" in before,
      "the -1 default is not logged")

# --- precedence: card valid > Settings.System valid > default -1 --------------
card_at = before.index('if [ -s "$LOGDIR/screen-timeout" ]')
ui_at = before.index('valid_screen_timeout "$UI_SCREEN_TIMEOUT"')
write_at = before.index('if [ -n "$SCREEN_TIMEOUT" ]')
check(card_at < ui_at < write_at,
      "screen timeout precedence is not card > Settings.System > default")
check('SCREEN_TIMEOUT_SRC="CYANO3DS/screen-timeout"' in before and
      'SCREEN_TIMEOUT_SRC="Settings.System cyano3ds_screen_timeout"' in before,
      "screen timeout source is not logged for both card and Settings.System")
# A temporary card override must never set the marker.
ovr = before[write_at:before.index('elif [ -f "$SETTINGS_DB" ]', write_at)]
check(ovr.count(': > "$TIMEOUT_MARK"') == 1 and
      '[ "$SCREEN_TIMEOUT_SRC" = "Settings.System cyano3ds_screen_timeout" ]' in ovr,
      "the override branch does not gate the marker on the Settings.System source")
check('[ ! -f "$TIMEOUT_MARK" ]' in before,
      "the one-time default check is not gated on the marker")

# --- pre-Android default migration: marker only after sqlite succeeds --------
mig = before[before.index('elif [ -f "$SETTINGS_DB" ]'):]
case_at = mig.index('case "$cur_to" in')
def_branch = mig[case_at:mig.index('*)', case_at)]
def_sql = def_branch.index("VALUES ('screen_off_timeout', '-1')")
def_mark = def_branch.index(': > "$TIMEOUT_MARK"')
def_fail = def_branch.index("sqlite3 FAILED")
check(def_sql < def_mark < def_fail,
      "the -1 default migration does not write the marker only after sqlite succeeds")
check("''|60000|-1)" in def_branch,
      "the one-time default migration does not detect empty/60000/-1 stale values")
check("user setting" in mig[mig.index('*)', case_at):] and
      ': > "$TIMEOUT_MARK"' in mig[mig.index('*)', case_at):],
      "a non-stale user value is not preserved with the marker set")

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

# --- one-time stay_on_while_plugged_in migration ------------------------------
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

# --- fresh first boot: post-boot migration path ------------------------------
check('/data/.cyano3ds_screen_awake' in guard and 'TIMEOUT_MARKED=0' in guard,
      "first-boot timeout migration marker missing or not guarded")
fb_case = guard[guard.index('case "$CUR_TO" in'):]
fb_def = fb_case[:fb_case.index('*)', 0)]
check("''|60000|-1)" in fb_def and
      "VALUES ('screen_off_timeout', '-1')" in fb_def and
      "-1 (one-time default: never auto-sleep/lock)" in fb_def and
      "POKE=1" in fb_def,
      "first-boot block does not apply the -1 default and poke the settings reload")
fb_user = fb_case[fb_case.index('*)'):fb_case.index('esac')]
check('SET_AWAKE_MARK=1' in fb_def and 'SET_AWAKE_MARK=1' in fb_user and
      'SET_AWAKE_MARK=0' in guard,
      "first-boot block does not set the marker for the default, preserved user value, or UI write")
check("VALUES ('screen_off_timeout', '$SCREEN_TIMEOUT')" in guard,
      "first-boot block no longer applies an explicit card/Settings.System timeout override")
check('[ "$SCREEN_TIMEOUT_SRC" = "Settings.System cyano3ds_screen_timeout" ] && SET_AWAKE_MARK=1' in guard,
      "first-boot block gates the marker on the Settings.System source (not a temporary card override)")
retry_at = guard.index('while [ $i -lt 30 ]')
fb_sql_ok = guard.index('if [ "$SQL_OK" = 1 ]; then')
fb_mark = guard.index(': > /data/.cyano3ds_screen_awake')
check(fb_sql_ok < fb_mark and
      guard[fb_sql_ok:fb_mark].count('cyano3ds_screen_awake') == 0,
      "first-boot screen-awake marker is not written only after sqlite succeeds")
retry = guard[retry_at:fb_sql_ok]
fail_branch = guard[guard.index('echo "first-boot settings: sqlite3 FAILED'):]
check('if /system/xbin/sqlite3 "$SDB" "$SQL" 2>"$SQL_ERR_FILE"; then' in retry and
      'SQL_OK=1' in retry and 'sleep 2' in retry and
      'SQL_ERR=$(tail -n 5 "$SQL_ERR_FILE" 2>/dev/null)' in retry,
      "first-boot SQL write is not retried with bounded sleeps and captured sqlite errors")
check('sqlite3 FAILED after $SQL_TRIES attempts' in fail_branch and
      '${SQL_ERR:-no sqlite3 error output}' in fail_branch and
      'POKE=0' in fail_branch and
      ': > /data/.cyano3ds_stayon_reset' not in fail_branch and
      ': > "$ROT_MARK"' not in fail_branch,
      "first-boot sqlite failure does not log the last error or skips markers/poke")

# In-memory check of the first-boot default SQL.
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

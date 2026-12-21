#!/usr/bin/env python3
"""Auto-rotate is disabled by default, once.

Android/CM enables auto-rotate when an accelerometer is present.  The port
turns it off in settings.db with accelerometer_rotation=0, guarded by
/data/.cyano3ds_autorotate_off so a user who enables it later in Settings
keeps their choice across boots.  Checked on both the pre-Android path
(existing settings.db) and the fresh-first-boot migration after bootCompleted.
"""
import re
import sqlite3
from t3ds import *

init = read(INITRAMFS_SRC / "init.sh.in")
marker = "/data/.cyano3ds_autorotate_off"

check(marker in init, "auto-rotate one-time marker missing from the init")
sql_writes = re.findall(
    r"INSERT OR REPLACE INTO system \(name, value\) VALUES \('accelerometer_rotation', '0'\)",
    init)
check(len(sql_writes) == 2,
      f"expected 2 accelerometer_rotation=0 writes (pre-Android + first boot), got {len(sql_writes)}")

# --- pre-Android path: existing settings.db ---------------------------------
before = init[init.index("ROT_MARK="):init.index("# Window/transition animations")]
check('if [ -f "$SETTINGS_DB" ]' in before and '[ ! -f "$ROT_MARK" ]' in before,
      "the pre-Android autorotate write is not gated on settings.db + marker")
check("auto-rotate disabled by default, one-time" in before,
      "the pre-Android autorotate write is not logged as one-time")
pre_sql = before.index("VALUES ('accelerometer_rotation', '0')")
pre_mark = before.index(': > "$ROT_MARK"')
check(pre_sql < pre_mark and
      before[:pre_mark].count(': > "$ROT_MARK"') == 0 and
      before.index("accelerometer_rotation=0 in settings.db (auto-rotate disabled by default, one-time)") < pre_mark,
      "the pre-Android autorotate marker is not written only after sqlite succeeds")
check("user's Settings choice" in before,
      "the marker-present path does not leave the user's autorotate setting alone")

# --- fresh first boot: post-boot migration ----------------------------------
fb = init[init.index('if [ -x /system/bin/svc ]'):init.index('# No `service call statusbar` watchdog')]
check("ROT_MARKED=1" in fb and '[ -f "$ROT_MARK" ] || ROT_MARKED=0' in fb,
      "the first-boot autorotate migration is not guarded by the marker")
rot_at = fb.index('if [ "$ROT_MARKED" = 0 ]')
rot_sql = fb.index("VALUES ('accelerometer_rotation', '0')", rot_at)
rot_end = fb.index("fi", rot_at)
rot_branch = fb[rot_at:rot_end]
check(rot_at < rot_sql < rot_end and "POKE=1" in rot_branch,
      "the first-boot autorotate migration does not add the row and poke settings reload")
fb_sql_ok = fb.index('if /system/xbin/sqlite3 "$SDB" "$SQL" 2>/dev/null; then')
fb_mark = fb.index('[ "$ROT_MARKED" = 0 ] && : > "$ROT_MARK"')
check(fb_sql_ok < fb_mark and
      fb[fb_sql_ok:fb_mark].count(": > \"$ROT_MARK\"") == 0,
      "the first-boot autorotate marker is not written only after sqlite succeeds")

# --- the SQL really writes 0 and leaves a user value alone -------------------
db = sqlite3.connect(":memory:")
db.execute("CREATE TABLE system (_id INTEGER PRIMARY KEY AUTOINCREMENT,"
           "name TEXT UNIQUE ON CONFLICT REPLACE, value TEXT)")
db.execute("INSERT INTO system (name, value) VALUES ('accelerometer_rotation', '1')")
db.execute("INSERT OR REPLACE INTO system (name, value) VALUES ('accelerometer_rotation', '0')")
check(db.execute("SELECT value FROM system WHERE name='accelerometer_rotation'").fetchone() == ("0",),
      "the autorotate SQL did not set accelerometer_rotation=0")
db.execute("INSERT OR REPLACE INTO system (name, value) VALUES ('accelerometer_rotation', '1')")
check(db.execute("SELECT value FROM system WHERE name='accelerometer_rotation'").fetchone() == ("1",),
      "a user's later accelerometer_rotation=1 value was not preserved")

done()

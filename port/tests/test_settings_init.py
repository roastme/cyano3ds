#!/usr/bin/env python3
"""Settings.System cyano3ds_* handling — behavioural checks.

Runs the real shell blocks extracted from initramfs init.sh.in against a
sqlite3 shim on temporary databases (checking key precedence, default
migration, marker gating and console-log/lid/animation results), checks the
one-shot clearing SQL against in-memory sqlite, and exercises the first-boot
SQLITE_BUSY retry loop with a failing shim.
"""
import pathlib
import re
import sqlite3
import tempfile
from t3ds import *

init = read(INITRAMFS_SRC / "init.sh.in")

# --- one-shot clearing SQL against in-memory sqlite --------------------------
db = sqlite3.connect(":memory:")
db.execute("CREATE TABLE system (name TEXT UNIQUE ON CONFLICT REPLACE, value TEXT)")
for key in ("cyano3ds_inputtest", "cyano3ds_calibrate"):
    db.execute("INSERT INTO system VALUES (?, '1')", (key,))
    sql = re.search(r'"(UPDATE system SET value=\'0\' WHERE name=\'' + key + r'\';)"', init)
    check(sql is not None, f"no one-shot clearing SQL for {key}")
    if sql:
        db.execute(sql.group(1))
        check(db.execute("SELECT value FROM system WHERE name=?", (key,)).fetchone() == ("0",),
              f"clearing SQL did not reset {key} to 0")

# --- behavioural: run the real shell blocks against a sqlite3 shim ----------
def extract(text, start, end):
    a = text.index(start)
    b = text.index(end, a)
    return text[a:b]

helpers = extract(init, "valid_screen_timeout() {", "\nmount -t proc")
db_sql_fn = extract(init, "db_sql() {", "\n\t\tsettings_get() {")
settings_get_fn = extract(init, "settings_get() {", "\n\t\tUI_SCREEN_TIMEOUT=")
clvl_block = extract(init, '\t\tCLVL=""', "\n\t\t# Start capturing Android's own logs")
lid_block = extract(init, '\t\tif [ "$POWER_MODE" = "legacy" ]; then', '\n\t\tsay "lid sleep: $LID_SLEEP_SRC"')
timeout_block = extract(init, "\t\tTIMEOUT_MARK=/data/.cyano3ds_screen_awake", "\n\t\t# Auto-rotate screen.").replace(
    "\t\tTIMEOUT_MARK=/data/.cyano3ds_screen_awake\n", "", 1)
anim_block = extract(init, "\t\tANIM_SCALE=0", "\n\t\t# Automatic brightness")

# Mirrors the guest /system/xbin/sqlite3 shell: SQL may come from stdin
# (with dot commands such as `.timeout MS`) or from the optional SQL argument.
shim = """#!/usr/bin/env python3
import sqlite3, sys
con = sqlite3.connect(sys.argv[1], timeout=0)
script = sys.stdin.read()
if len(sys.argv) > 2:
    if sys.argv[2].startswith("FAIL"):
        sys.exit(1)
    script = sys.argv[2]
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

SCHEMA = """
CREATE TABLE system (name TEXT UNIQUE ON CONFLICT REPLACE, value TEXT);
"""

runner = ["busybox", "sh"] if have("busybox") else ["sh"]


def scenario(td, db_rows, card_files, fail_sqlite=False, power_mode="android"):
    td = pathlib.Path(td)
    card = td / "card"
    card.mkdir(parents=True, exist_ok=True)
    for name, content in card_files.items():
        (card / name).write_text(content)
    sdb = td / "settings.db"
    con = sqlite3.connect(str(sdb))
    con.executescript(SCHEMA)
    for k, v in db_rows.items():
        con.execute("INSERT INTO system VALUES (?, ?)", (k, str(v)))
    con.commit()
    con.close()
    shim_path = td / "sqlite3"
    shim_path.write_text(shim)
    shim_path.chmod(0o755)
    mark = td / "screen_awake"
    body = f"""LOGF=""
LOGDIR="{card}"
SETTINGS_DB="{sdb}"
TIMEOUT_MARK="{mark}"
POWER_MODE="{power_mode}"
SQ="{shim_path}"
BRIGHT_STATE_FILE="{td}/boot-brightness"
set_bl() {{ echo "BL $1=$2"; }}
say() {{ echo "$*"; }}
""" + "\n".join(p.replace("/system/xbin/sqlite3", '"$SQ"')
                for p in [helpers, db_sql_fn, settings_get_fn]) + f"""
UI_SCREEN_TIMEOUT=$(settings_get cyano3ds_screen_timeout)
UI_ANIM_SCALE=$(settings_get cyano3ds_animation_scale)
UI_JIT=$(settings_get cyano3ds_jit)
UI_BRIGHTNESS=$(settings_get cyano3ds_brightness)
UI_BRIGHTNESS_TOP=$(settings_get cyano3ds_brightness_top)
UI_CONSOLE_LOG=$(settings_get cyano3ds_console_log)
UI_DIAG=$(settings_get cyano3ds_diag)
UI_SELFTEST=$(settings_get cyano3ds_selftest)
UI_LID_SLEEP_LEGACY=$(settings_get cyano3ds_lid_sleep_legacy)
UI_LID_SLEEP_ANDROID=$(settings_get cyano3ds_lid_sleep_android)
UI_LID_SLEEP_SHARED=$(settings_get cyano3ds_lid_sleep)
UI_CALIBRATE=$(settings_get cyano3ds_calibrate)
UI_INPUTTEST=$(settings_get cyano3ds_inputtest)
UI_SUSPEND_MODE=$(settings_get cyano3ds_suspend_mode)
"""
    if fail_sqlite:
        # Make the shim fail on every call for this scenario.
        shim_path.write_text("#!/bin/sh\nexit 1\n")
        shim_path.chmod(0o755)
    # Re-run the CLVL and LID/timeout/animation blocks after reading UI keys.
    body += "\n".join(p.replace("/system/xbin/sqlite3", '"$SQ"')
                      for p in [clvl_block, lid_block, timeout_block, anim_block]) + """
echo "RESULT CLVL=${CLVL:-off}"
echo "RESULT LID_SLEEP=$LID_SLEEP"
echo "RESULT LID_SLEEP_SRC=$LID_SLEEP_SRC"
echo "RESULT ANIM_SCALE=$ANIM_SCALE"
echo "RESULT MARK=$([ -f "$TIMEOUT_MARK" ] && echo yes || echo no)"
"""
    p = td / "scenario.sh"
    p.write_text(body)
    r = run(runner + [str(p)], cwd=str(td))
    out = {}
    for line in r.stdout.splitlines():
        if line.startswith("RESULT "):
            k, v = line[7:].split("=", 1)
            out[k] = v
    return out, sqlite3.connect(str(sdb)), r.stderr


with tempfile.TemporaryDirectory() as td:
    all_keys = {
        "cyano3ds_screen_timeout": "90000",
        "cyano3ds_animation_scale": "0.5",
        "cyano3ds_jit": "off",
        "cyano3ds_brightness": "100",
        "cyano3ds_brightness_top": "150",
        "cyano3ds_console_log": "d",
        "cyano3ds_diag": "1",
        "cyano3ds_selftest": "0",
        "cyano3ds_lid_sleep_legacy": "1",
        "cyano3ds_lid_sleep_android": "1",
        "cyano3ds_lid_sleep": "1",
        "cyano3ds_calibrate": "1",
        "cyano3ds_inputtest": "1",
        "cyano3ds_suspend_mode": "deep",
        "screen_off_timeout": "60000",
    }
    # Settings.System supplies overrides (card absent, lowercase console log).
    # Android mode: split android key opts in to lid sleep.
    out, con, err = scenario(pathlib.Path(td) / "ui", all_keys, {})
    check(out.get("CLVL") == "D", f"UI console log not read/uppercased: {out} {err}")
    check(out.get("LID_SLEEP") == "1", f"UI did not opt in to lid sleep: {out} {err}")
    check("cyano3ds_lid_sleep_android" in out.get("LID_SLEEP_SRC", ""),
          f"android mode did not use the mode-specific key: {out} {err}")
    check(out.get("ANIM_SCALE") == "0.5", f"UI animation scale not applied: {out} {err}")
    check(out.get("MARK") == "yes", f"UI timeout did not set the marker: {out} {err}")
    check(con.execute("SELECT value FROM system WHERE name='screen_off_timeout'").fetchone() == ("90000",),
          "UI cyano3ds_screen_timeout did not set screen_off_timeout=90000")
    con.close()

    # Legacy mode with the same DB: split legacy key disables lid sleep even
    # though the shared key and the android key are both 1.
    out, con, err = scenario(pathlib.Path(td) / "ui-legacy",
                             {**all_keys, "cyano3ds_lid_sleep_legacy": "0"}, {},
                             power_mode="legacy")
    check(out.get("LID_SLEEP") == "0", f"legacy split key did not disable lid sleep: {out} {err}")
    check("cyano3ds_lid_sleep_legacy" in out.get("LID_SLEEP_SRC", ""),
          f"legacy mode did not use the mode-specific key: {out} {err}")
    con.close()

    # Fallback to the shared cyano3ds_lid_sleep key when mode-specific keys are
    # unset: legacy default is ON (so 0 disables), android default is OFF
    # (so 1 opts in).
    out, con, err = scenario(pathlib.Path(td) / "fallback-legacy",
                             {"cyano3ds_lid_sleep": "0"}, {}, power_mode="legacy")
    check(out.get("LID_SLEEP") == "0", f"legacy fallback key did not disable lid sleep: {out} {err}")
    con.close()
    out, con, err = scenario(pathlib.Path(td) / "fallback-android",
                             {"cyano3ds_lid_sleep": "1"}, {}, power_mode="android")
    check(out.get("LID_SLEEP") == "1", f"android fallback key did not opt in to lid sleep: {out} {err}")
    con.close()
    # Defaults with neither mode-specific nor shared key set.
    out, con, err = scenario(pathlib.Path(td) / "no-keys", {}, {}, power_mode="legacy")
    check(out.get("LID_SLEEP") == "1", f"legacy default lid sleep is not ON: {out} {err}")
    con.close()
    out, con, err = scenario(pathlib.Path(td) / "no-keys-android", {}, {}, power_mode="android")
    check(out.get("LID_SLEEP") == "0", f"android default lid sleep is not OFF: {out} {err}")
    con.close()

    # Card flags win over Settings.System; card timeout does not set the marker.
    card = {"screen-timeout": "120000", "animation-scale": "2.5",
            "console-log": "E", "lid-sleep": "0"}
    out, con, err = scenario(pathlib.Path(td) / "card", all_keys, card)
    check(out.get("CLVL") == "E", f"card console-log did not win: {out} {err}")
    check(out.get("LID_SLEEP") == "0", f"card lid-sleep=0 did not win: {out} {err}")
    check(out.get("ANIM_SCALE") == "2.5", f"card animation-scale did not win: {out} {err}")
    check(out.get("MARK") == "no", f"temporary card timeout set the marker: {out} {err}")
    check(con.execute("SELECT value FROM system WHERE name='screen_off_timeout'").fetchone() == ("120000",),
          "card CYANO3DS/screen-timeout did not win")
    con.close()
    # Card lid-sleep=1 opts in to lid sleep in android mode over split key=0.
    out, con, err = scenario(pathlib.Path(td) / "card-android",
                             {**all_keys, "cyano3ds_lid_sleep_android": "0"},
                             {"lid-sleep": "1"})
    check(out.get("LID_SLEEP") == "1", f"card lid-sleep=1 did not win in android mode: {out} {err}")
    con.close()

    # Default migration: stale 60000 -> -1, marker set, W console, lid off, anim 0.
    out, con, err = scenario(pathlib.Path(td) / "default", {"screen_off_timeout": "60000"}, {})
    check(con.execute("SELECT value FROM system WHERE name='screen_off_timeout'").fetchone() == ("-1",),
          f"default migration did not set screen_off_timeout=-1: {out} {err}")
    check(out.get("MARK") == "yes" and out.get("CLVL") == "W" and
          out.get("LID_SLEEP") == "0" and out.get("ANIM_SCALE") == "0",
          f"built-in defaults not applied: {out} {err}")
    con.close()

    # Non-stale user value is preserved, marker still set.
    out, con, err = scenario(pathlib.Path(td) / "user", {"screen_off_timeout": "45000"}, {})
    check(con.execute("SELECT value FROM system WHERE name='screen_off_timeout'").fetchone() == ("45000",),
          f"user-set timeout was overwritten: {out} {err}")
    check(out.get("MARK") == "yes", f"user timeout did not set the marker: {out} {err}")
    con.close()

    # sqlite failure never sets the marker.
    out, con, err = scenario(pathlib.Path(td) / "fail", {"screen_off_timeout": "60000"}, {}, fail_sqlite=True)
    check(out.get("MARK") == "no", f"sqlite failure still set the marker: {out} {err}")
    con.close()

# --- first-boot SQLITE_BUSY retry loop --------------------------------------
retry_loop = extract(init, "\t\t\t\tSQL_OK=0", '\n\t\t\t\tif [ "$SQL_OK" = 1 ]; then')
branches = extract(init, '\t\t\t\tif [ "$SQL_OK" = 1 ]; then', '\n\t\t\t\tif [ "$POKE" = 1 ]; then')
shim_retry = """#!/bin/sh
cat >/dev/null
n=$(cat "$3" 2>/dev/null || echo 0)
n=$((n + 1))
echo "$n" > "$3"
if [ "$n" -le "$FAIL_TIMES" ]; then
    echo "database is locked (SQLITE_BUSY)" >&2
    exit 1
fi
echo ok >> "$4"
exit 0
"""


def run_retry(td, fail_times):
    td = pathlib.Path(td)
    td.mkdir(parents=True, exist_ok=True)
    shim = td / "sqlite3"
    shim.write_text(shim_retry)
    shim.chmod(0o755)
    (td / "tries").write_text("0")
    (td / "writes").write_text("")
    body = f"""LOGDIR="{td}"
SDB="{td}/settings.db"
SQL="INSERT OR REPLACE INTO system (name, value) VALUES ('accelerometer_rotation', '0');"
POKE=1
MIGRATE=0
SET_AWAKE_MARK=1
ROT_MARK="{td}/rot_mark"
ROT_MARKED=0
SQ="{shim}"
TRY_FILE="{td}/tries"
WRITE_FILE="{td}/writes"
ERR_FILE="{td}/sqlite.err"
FAIL_TIMES={fail_times}
export FAIL_TIMES
sleep() {{ :; }}
""" + (db_sql_fn + "\n" + retry_loop + "\n" + branches).replace("/system/xbin/sqlite3", '"$SQ"').replace(
        "SQL_ERR_FILE=/mnt/probe/firstboot-sqlite.err", 'SQL_ERR_FILE="$ERR_FILE"').replace(
        'db_sql "$SDB" "$SQL" 2>"$SQL_ERR_FILE"',
        '"$SQ" "$SDB" "$SQL" "$TRY_FILE" "$WRITE_FILE" 2>"$SQL_ERR_FILE"').replace(
        "/data/.cyano3ds_stayon_reset", f'"{td}/stayon_mark"').replace(
        "/data/.cyano3ds_screen_awake", f'"{td}/awake_mark"') + '\necho "POKE_FINAL=$POKE"\n'
    p = td / "retry.sh"
    p.write_text(body)
    return run(runner + [str(p)], cwd=str(td)), td


with tempfile.TemporaryDirectory() as td:
    # Two SQLITE_BUSY attempts, then success on the third: markers and poke set.
    r, d = run_retry(pathlib.Path(td) / "busy-then-ok", 2)
    check("sqlite3 ok on attempt 3" in r.stdout and
          len((d / "writes").read_text().splitlines()) == 1 and
          (d / "awake_mark").exists() and (d / "stayon_mark").exists() and
          (d / "rot_mark").exists() and "POKE_FINAL=1" in r.stdout,
          f"first-boot retry did not recover from SQLITE_BUSY: writes={len((d / 'writes').read_text().splitlines())} "
          f"awake={(d / 'awake_mark').exists()} stayon={(d / 'stayon_mark').exists()} "
          f"rot={(d / 'rot_mark').exists()} {r.stdout} {r.stderr}")
    # Every attempt busy: last sqlite error logged, no markers, no poke.
    r, d = run_retry(pathlib.Path(td) / "always-busy", 100)
    check("sqlite3 FAILED after 30 attempts: database is locked (SQLITE_BUSY)" in r.stdout and
          len((d / "writes").read_text().splitlines()) == 0 and
          not (d / "awake_mark").exists() and not (d / "stayon_mark").exists() and
          not (d / "rot_mark").exists() and "POKE_FINAL=0" in r.stdout,
          f"first-boot sqlite failure did not log the error or skip markers/poke: {r.stdout} {r.stderr}")

done()

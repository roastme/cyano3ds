#!/usr/bin/env python3
"""Settings.System cyano3ds_* keys in initramfs init and selftest.

Card CYANO3DS/<flag> files remain the bring-up/rescue override; Settings.System
keys are the user's choice from the CM7 Cyano3DS settings screen; built-in
defaults apply last.  This test pins the key names, the linear ordering
(SETTINGS_DB / settings read before the console-log block and Android start),
the per-setting precedence, the one-time /data/.cyano3ds_screen_awake marker,
and runs the real extracted shell blocks against a sqlite3 shim on temporary
databases.
"""
import pathlib
import re
import sqlite3
import tempfile
from t3ds import *

init = read(INITRAMFS_SRC / "init.sh.in")
selftest = read(USERLAND / "tests" / "selftest.sh")

settings_db_at = init.index("SETTINGS_DB=/data/data/com.android.providers.settings/databases/settings.db")
settings_get_at = init.index("settings_get() {", settings_db_at)
clvl_at = init.index('CLVL=""', settings_get_at)
logdump_at = init.index("exec logdump", clvl_at)
android_at = init.index("=== starting @@ANDROID_NAME@@ init")
check(settings_db_at < settings_get_at < clvl_at < logdump_at < android_at,
      "settings read / console-log block / Android start are not in the required linear order")
check('if [ -n "$CLVL" ]' in init[clvl_at:init.index("# Settings.System brightness keys", clvl_at)],
      "console-log block does not start logdump with -c $CLVL")
check(init.index("# Flusher:") < android_at and init.index("cap_file /mnt/probe/flips.log") < android_at,
      "the flusher is not still before Android start")

# --- settings_get and the key names ------------------------------------------
check('"SELECT value FROM system WHERE name=\'$1\' LIMIT 1;"' in init[settings_get_at:clvl_at],
      "settings_get does not query Settings.System by key name")
keys = ["brightness", "brightness_top", "screen_timeout", "animation_scale",
        "jit", "console_log", "diag", "selftest", "lid_sleep", "calibrate",
        "inputtest", "suspend_mode", "power_mode"]
for key in keys:
    check(f"settings_get cyano3ds_{key}" in init[settings_get_at:clvl_at],
          f"Settings.System key cyano3ds_{key} is not read at boot")
for var in ["UI_SCREEN_TIMEOUT", "UI_ANIM_SCALE", "UI_JIT", "UI_BRIGHTNESS",
            "UI_BRIGHTNESS_TOP", "UI_CONSOLE_LOG", "UI_DIAG", "UI_SELFTEST",
            "UI_LID_SLEEP", "UI_CALIBRATE", "UI_INPUTTEST", "UI_POWER_MODE"]:
    check(f"{var}=$(settings_get" in init[settings_get_at:clvl_at],
          f"{var} is not populated from Settings.System")
check("Settings.System cyano3ds_* keys read" in init[settings_get_at:clvl_at] and
      "unavailable" in init[settings_get_at:clvl_at],
      "the settings read is not logged with available/unavailable status")

# --- precedence and per-setting behaviour -----------------------------------
check("/data/.cyano3ds_screen_awake" in init,
      "one-time screen-awake marker missing")
check('if [ -s "$LOGDIR/screen-timeout" ]' in init and
      'valid_screen_timeout "$UI_SCREEN_TIMEOUT"' in init and
      init.index('if [ -s "$LOGDIR/screen-timeout" ]') < init.index('valid_screen_timeout "$UI_SCREEN_TIMEOUT"') <
      init.index('INSERT OR REPLACE INTO system (name, value) VALUES (\'screen_off_timeout\', \'$SCREEN_TIMEOUT\')'),
      "screen timeout precedence is not card > Settings.System > default")
check('[ ! -f "$LOGDIR/brightness" ] && valid_brightness "$UI_BRIGHTNESS"' in init and
      '[ ! -f "$LOGDIR/brightness_top" ] && valid_brightness "$UI_BRIGHTNESS_TOP"' in init,
      "Settings.System brightness does not yield to card flags")
check('if [ -e "$LOGDIR/noconsolelog" ]' in init[clvl_at:logdump_at] and
      'elif [ -f "$LOGDIR/console-log" ]' in init[clvl_at:logdump_at] and
      '"$UI_CONSOLE_LOG"' in init[clvl_at:logdump_at],
      "console log precedence is not card > Settings.System > built-in default")
check('CLVL=W' in init[clvl_at:logdump_at] and '[Oo][Ff][Ff]' in init[clvl_at:logdump_at],
      "console log default W / off handling missing")
check('if [ -z "$DIAG" ] && [ ! -e "$LOGDIR/diag" ] && is_true "$UI_DIAG"' in init and
      "diagnostics enabled by Settings.System cyano3ds_diag" in init,
      "diagnostics are not enabled from Settings.System cyano3ds_diag")
check("early hardware inventory stays card-only" in init,
      "the card-only early hardware inventory is not documented")

lid_at = init.index('if [ "$POWER_MODE" = "legacy" ]; then')
lid_end = init.index('say "lid sleep: $LID_SLEEP_SRC"', lid_at)
check('LID_SYSFS="sleep_on_close"' in init[lid_at:lid_end] and
      'LID_SYSFS="lid_enabled"' in init[lid_at:lid_end] and
      'elif is_false "$UI_LID_SLEEP"' in init[lid_at:lid_end] and
      'elif is_true "$UI_LID_SLEEP"' in init[lid_at:lid_end] and
      'if [ "$LID_SLEEP" = 1 ]; then' in init[lid_end:],
      "lid sleep does not handle legacy default-ON / android opt-in")
check("lid sleep: $LID_SLEEP_SRC" in init[lid_at:],
      "lid sleep source/disabled reason is not logged")

jit_at = init.index('if [ -e "$LOGDIR/nojit" ]')
jit_end = init.index('export ANDROID_CACHE=/data', jit_at)
jit = init[jit_at:jit_end]
check(jit.index('$LOGDIR/nojit') < jit.index('$LOGDIR/usejit') < jit.index('"$UI_JIT"') and
      'dalvik.vm.execution-mode=int:fast' in jit and 'dalvik.vm.execution-mode=int:jit' in jit,
      "CM7 JIT precedence is not card > Settings.System > default")

check('is_true "$UI_INPUTTEST"' in init and
      "UPDATE system SET value='0' WHERE name='cyano3ds_inputtest'" in init,
      "inputtest one-shot or Settings.System clearing SQL missing")
check('is_true "$UI_CALIBRATE"' in init and
      "TSCAL_WHY=\"Settings.System cyano3ds_calibrate\"" in init and
      "UPDATE system SET value='0' WHERE name='cyano3ds_calibrate'" in init,
      "calibrate one-shot or Settings.System clearing SQL missing")
cal_at = init.index('TSCAL_WHY=""')
cal_before_ui = init[cal_at:init.index('TSCAL_WHY="Settings.System cyano3ds_calibrate"', cal_at)]
check('if [ -z "$TSCAL_WHY" ] && is_true "$UI_CALIBRATE"; then' in cal_before_ui and
      "touch-cal" not in cal_before_ui,
      "Settings.System calibrate trigger is still gated on touch-cal / touch-cal-asked")
check('is_false "$UI_SELFTEST"' in init and "self-test disabled by" in init,
      "selftest Settings.System opt-out / disabled reason missing")
check('"$UI_SUSPEND_MODE" != light' in init and "deep PDN disabled/unsafe" in init,
      "deep suspend mode is not refused with a warning")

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

# --- selftest.sh light/deep expectations ------------------------------------
check('pass "light screen-off sleep is the default suspend mode' in selftest and
      'fail "deep PDN sleep active' in selftest,
      "selftest does not pass light sleep as default / fail unsafe deep PDN")
check('pass "light screen-off sleep observed' in selftest and
      'fail "deep PDN sleep observed' in selftest,
      "selftest wake counts do not pass light / fail deep")
check('info "no sleeps observed this boot' in selftest,
      "selftest does not report info when no sleeps occurred")
check('pass "lid sleep disabled (opt-in via Cyano3DS settings' in selftest and
      'fail "lid sensor armed' in selftest,
      "selftest lid arming check does not treat disabled-by-default as pass")
check('info "screen timeout source:' in selftest and
      'screen_off_timeout=-1 (never auto-sleep/lock; beta4 power default disabled)' in selftest,
      "selftest does not report the timeout settings source and -1 default")

# --- behavioural: run the real shell blocks against a sqlite3 shim ----------
def extract(text, start, end):
    a = text.index(start)
    b = text.index(end, a)
    return text[a:b]

helpers = extract(init, "valid_screen_timeout() {", "\nmount -t proc")
settings_get_fn = extract(init, "settings_get() {", "\n\t\tUI_SCREEN_TIMEOUT=")
clvl_block = extract(init, '\t\tCLVL=""', "\n\t\t# Start capturing Android's own logs")
lid_block = extract(init, '\t\tif [ "$POWER_MODE" = "legacy" ]; then', '\n\t\tsay "lid sleep: $LID_SLEEP_SRC"')
timeout_block = extract(init, "\t\tTIMEOUT_MARK=/data/.cyano3ds_screen_awake", "\n\t\t# Auto-rotate screen.").replace(
    "\t\tTIMEOUT_MARK=/data/.cyano3ds_screen_awake\n", "", 1)
anim_block = extract(init, "\t\tANIM_SCALE=0", "\n\t\t# Automatic brightness")

shim = """#!/usr/bin/env python3
import sqlite3, sys
if sys.argv[2].startswith("FAIL"):
    sys.exit(1)
con = sqlite3.connect(sys.argv[1])
for row in con.execute(sys.argv[2]):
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
set_bl() {{ echo "BL $1=$2"; }}
say() {{ echo "$*"; }}
""" + "\n".join(p.replace("/system/xbin/sqlite3", '"$SQ"')
                for p in [helpers, settings_get_fn]) + f"""
UI_SCREEN_TIMEOUT=$(settings_get cyano3ds_screen_timeout)
UI_ANIM_SCALE=$(settings_get cyano3ds_animation_scale)
UI_JIT=$(settings_get cyano3ds_jit)
UI_BRIGHTNESS=$(settings_get cyano3ds_brightness)
UI_BRIGHTNESS_TOP=$(settings_get cyano3ds_brightness_top)
UI_CONSOLE_LOG=$(settings_get cyano3ds_console_log)
UI_DIAG=$(settings_get cyano3ds_diag)
UI_SELFTEST=$(settings_get cyano3ds_selftest)
UI_LID_SLEEP=$(settings_get cyano3ds_lid_sleep)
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
        "cyano3ds_lid_sleep": "1",
        "cyano3ds_calibrate": "1",
        "cyano3ds_inputtest": "1",
        "cyano3ds_suspend_mode": "deep",
        "screen_off_timeout": "60000",
    }
    # Settings.System supplies overrides (card absent, lowercase console log).
    out, con, err = scenario(pathlib.Path(td) / "ui", all_keys, {})
    check(out.get("CLVL") == "D", f"UI console log not read/uppercased: {out} {err}")
    check(out.get("LID_SLEEP") == "1", f"UI did not opt in to lid sleep: {out} {err}")
    check(out.get("ANIM_SCALE") == "0.5", f"UI animation scale not applied: {out} {err}")
    check(out.get("MARK") == "yes", f"UI timeout did not set the marker: {out} {err}")
    check(con.execute("SELECT value FROM system WHERE name='screen_off_timeout'").fetchone() == ("90000",),
          "UI cyano3ds_screen_timeout did not set screen_off_timeout=90000")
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
""" + (retry_loop + "\n" + branches).replace("/system/xbin/sqlite3", '"$SQ"').replace(
        "SQL_ERR_FILE=/mnt/probe/firstboot-sqlite.err", 'SQL_ERR_FILE="$ERR_FILE"').replace(
        '"$SQL" 2>"$SQL_ERR_FILE"', '"$SQL" "$TRY_FILE" "$WRITE_FILE" 2>"$SQL_ERR_FILE"').replace(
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

#!/usr/bin/env python3
"""Brightness persistence across boot (issue #16) — executable regression tests.

1. Compiles the real lights HAL (port/userland/device/nintendo3ds/lights/lights.c)
   against tiny host stubs and runs the boot -> framework -> screen-off ->
   wake -> user-slider sequence, asserting the actual values written to the
   two backlight sysfs files.
2. Runs the real Settings.System brightness block from init.sh.in against a
   sqlite3 shim and card files, asserting the boot level state file handed to
   the HAL (card flags > Settings.System > CM7).
3. Runs fix-cm-brightness.py against a synthetic PowerManagerService.java,
   checking idempotence and fail-closed refusal on a bad anchor.
"""
import os
import pathlib
import shutil
import sqlite3
import subprocess
import sys
import tempfile
from t3ds import *

HAL_SRC = USERLAND / "device/nintendo3ds/lights/lights.c"
PATCHER = SCRIPTS / "fix-cm-brightness.py"
COMPILER = shutil.which("gcc") or shutil.which("cc")

STUB_LOG_H = r'''
#ifndef STUB_LOG_H
#define STUB_LOG_H
#include <stdio.h>
#define LOG_TAG "Lights3DS"
#define LOGE(fmt, ...) fprintf(stderr, "E " fmt "\n", ##__VA_ARGS__)
#define LOGI(fmt, ...) fprintf(stderr, "I " fmt "\n", ##__VA_ARGS__)
#endif
'''

STUB_HARDWARE_H = r'''
#ifndef STUB_HARDWARE_H
#define STUB_HARDWARE_H
#include <stdint.h>
#define HARDWARE_MODULE_TAG ((uint32_t)1)
#define HARDWARE_DEVICE_TAG ((uint32_t)1)
#define LIGHTS_HARDWARE_MODULE_ID "lights"
struct hw_module_t;
struct hw_device_t;
struct hw_module_methods_t { int (*open)(const struct hw_module_t *, char const *, struct hw_device_t **); };
struct hw_module_t { uint32_t tag; uint16_t version_major; uint16_t version_minor;
    const char *id; const char *name; const char *author; struct hw_module_methods_t *methods; };
struct hw_device_t { uint32_t tag; uint32_t version; struct hw_module_t *module;
    int (*close)(struct hw_device_t *); };
#endif
'''

STUB_LIGHTS_H = r'''
#ifndef STUB_LIGHTS_H
#define STUB_LIGHTS_H
#include <hardware/hardware.h>
#define LIGHT_ID_BACKLIGHT "backlight"
#define LIGHT_ID_NOTIFICATIONS "notifications"
#define LIGHT_FLASH_NONE 0
struct light_state_t { unsigned int color; int flashMode; int flashOnMS; int flashOffMS; int brightnessMode; };
struct light_device_t { struct hw_device_t common; int (*set_light)(struct light_device_t *, struct light_state_t const *); };
#endif
'''

STUB_PROP_H = r'''
#ifndef STUB_PROP_H
#define STUB_PROP_H
#define __system_property_get stub_property_get
int stub_property_get(const char *name, char *value);
#endif
'''

STUB_PROP_C = r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/system_properties.h>
int stub_property_get(const char *name, char *value)
{
    const char *path = getenv("LIGHTS_TEST_PROP_FILE");
    char line[256];
    char key[128], val[128];
    FILE *fp;
    if (!path || !name) return 0;
    fp = fopen(path, "r");
    if (!fp) return 0;
    while (fgets(line, sizeof(line), fp)) {
        if (sscanf(line, "%127s %127s", key, val) == 2 && !strcmp(key, name)) {
            strncpy(value, val, 7);
            value[7] = '\0';
            fclose(fp);
            return (int)strlen(value);
        }
    }
    fclose(fp);
    return 0;
}
'''

DRIVER_C = r'''
#include "lights.c"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv)
{
    struct hw_device_t *dev = NULL;
    struct light_device_t *ld;
    struct light_state_t state;
    int i, j;

    if (open_lights(&HAL_MODULE_INFO_SYM, LIGHT_ID_BACKLIGHT, &dev) != 0
        || !dev)
        return 2;
    ld = (struct light_device_t *)dev;
    memset(&state, 0, sizeof(state));
    for (i = 1; i < argc; i++) {
        int b = atoi(argv[i]);
        char buf[16];
        state.color = 0xff000000u | ((unsigned int)b << 16)
                      | ((unsigned int)b << 8) | (unsigned int)b;
        ld->set_light(ld, &state);
        printf("%d:", b);
        for (j = 0; j < 2; j++) {
            FILE *fp = fopen(LCD_FILES[j], "r");
            if (!fp || !fgets(buf, sizeof(buf), fp)) {
                printf(" ERR");
            } else {
                printf(" %d", atoi(buf));
            }
            if (fp) fclose(fp);
        }
        printf("\n");
    }
    ld->common.close(&ld->common);
    return 0;
}
'''

LCD_FILES_C = r'''
#include "lights.c"
#include <stdio.h>

int main(void)
{
    struct hw_device_t *dev = NULL;
    if (open_lights(&HAL_MODULE_INFO_SYM, LIGHT_ID_BACKLIGHT, &dev) != 0
        || !dev)
        return 2;
    printf("%s\n%s\n", LCD_FILES[0], LCD_FILES[1]);
    dev->close(dev);
    return 0;
}
'''


def compile_hal(td):
    stubs = td / "stubs"
    (stubs / "cutils").mkdir(parents=True)
    (stubs / "hardware").mkdir(parents=True)
    (stubs / "sys").mkdir(parents=True)
    (stubs / "cutils/log.h").write_text(STUB_LOG_H)
    (stubs / "hardware/hardware.h").write_text(STUB_HARDWARE_H)
    (stubs / "hardware/lights.h").write_text(STUB_LIGHTS_H)
    (stubs / "sys/system_properties.h").write_text(STUB_PROP_H)
    (stubs / "prop.c").write_text(STUB_PROP_C)
    (stubs / "driver.c").write_text(DRIVER_C)

    bl = td / "backlight"
    bl.mkdir()
    (bl / "ctr-bottom").mkdir()
    (bl / "ctr-top").mkdir()
    (bl / "ctr-bottom/brightness").write_text("102\n")
    (bl / "ctr-top/brightness").write_text("102\n")
    state_file = td / "boot-brightness"
    prop_file = td / "prop"

    binary = td / "lights_test"
    cmd = [COMPILER, "-std=gnu99", "-Wall", "-Werror", "-pthread",
           "-I" + str(stubs), "-I" + str(HAL_SRC.parent),
           '-DCTR_BACKLIGHT_DIR="%s"' % str(bl),
           '-DCYANO3DS_BOOT_BRIGHTNESS_FILE="' + str(state_file) + '"',
           '-DCYANO3DS_BRIGHTNESS_USER_PROP="test.cyano3ds.brightness_user"',
           str(stubs / "prop.c"), str(stubs / "driver.c"),
           "-o", str(binary)]
    r = run(cmd)
    check(r.returncode == 0,
          "host build of lights.c failed: %s\n%s" % (" ".join(cmd), r.stderr))
    if r.returncode != 0:
        return None
    return binary, bl, state_file, prop_file


def check_default_lcd_files(td):
    """Compile lights.c with no -DCTR_BACKLIGHT_DIR (the real CM6/CM7 build)
    and verify LCD_FILES has no embedded quote characters."""
    td = pathlib.Path(td)
    stubs = td / "stubs"
    src = stubs / "lcd_files.c"
    src.write_text(LCD_FILES_C)
    binary = stubs / "lcd_files_test"
    cmd = [COMPILER, "-std=gnu99", "-Wall", "-Werror", "-pthread",
           "-I" + str(stubs), "-I" + str(HAL_SRC.parent),
           str(src), str(stubs / "prop.c"), "-o", str(binary)]
    r = run(cmd)
    check(r.returncode == 0,
          "host build of lights.c with default CTR_BACKLIGHT_DIR failed: %s\n%s"
          % (" ".join(cmd), r.stderr))
    if r.returncode != 0:
        return
    r = run([str(binary)])
    check(r.returncode == 0, "lcd_files_test failed: %s" % r.stderr)
    paths = r.stdout.splitlines()
    expected = ["/sys/class/backlight/ctr-bottom/brightness",
                "/sys/class/backlight/ctr-top/brightness"]
    check(paths == expected,
          "default LCD_FILES = %r, want %r (no embedded quotes)" % (paths, expected))
    check(all('"' not in p for p in paths),
          "default LCD_FILES contains a literal quote: %r" % (paths,))


def hal_scenario(binary, bl, state_file, prop_file, state, prop, requests):
    (bl / "ctr-bottom/brightness").write_text("102\n")
    (bl / "ctr-top/brightness").write_text("102\n")
    if state is None:
        state_file.unlink(missing_ok=True)
    else:
        state_file.write_text(state)
    if prop is None:
        prop_file.unlink(missing_ok=True)
    else:
        prop_file.write_text(prop)
    env = dict(os.environ, LIGHTS_TEST_PROP_FILE=str(prop_file))
    r = run([str(binary)] + [str(v) for v in requests], env=env)
    check(r.returncode == 0, "lights_test failed: %s" % r.stderr)
    out = {}
    for line in r.stdout.splitlines():
        parts = line.split()
        req = int(parts[0].rstrip(":"))
        out[req] = (int(parts[1]), int(parts[2]))
    return out, r.stderr


if COMPILER:
    with tempfile.TemporaryDirectory() as td:
        built = compile_hal(pathlib.Path(td))
        if built:
            binary, bl, state_file, prop_file = built
            check_default_lcd_files(pathlib.Path(td))

            # Top panel set to 1, bottom follows CM7: boot's 102 must NOT
            # brighten top; screen off and wake must keep the top override.
            out, err = hal_scenario(binary, bl, state_file, prop_file,
                                    "-1\n1\n", None, [102, 20, 0, 102])
            check(out.get(102) == (102, 1),
                  f"top=1 boot override failed on framework 102: {out}")
            check(out.get(20) == (20, 1),
                  f"top=1 boot override failed on dim: {out}")
            check(out.get(0) == (0, 0),
                  f"screen off must blank both panels: {out}")
            # The last request is also 102; check the final sysfs state.
            check((int((bl / 'ctr-bottom/brightness').read_text()),
                   int((bl / 'ctr-top/brightness').read_text())) == (102, 1),
                  "wake did not restore the top=1 boot override")
            check("boot brightness override cleared" not in err,
                  "boot override was disarmed without a user brightness change")

            # Both panels explicitly dimmed to 1.
            out, err = hal_scenario(binary, bl, state_file, prop_file,
                                    "1\n1\n", None, [102])
            check(out.get(102) == (1, 1),
                  f"both panels set to 1 did not survive framework 102: {out}")

            # Independent per-panel levels (bottom 150, top 1).
            out, err = hal_scenario(binary, bl, state_file, prop_file,
                                    "150\n1\n", None, [102])
            check(out.get(102) == (150, 1),
                  f"per-panel boot levels failed: {out}")

            # Once the user moves the Settings slider, CM7 drives both panels.
            out, err = hal_scenario(binary, bl, state_file, prop_file,
                                    "-1\n1\n",
                                    "test.cyano3ds.brightness_user 1\n",
                                    [80])
            check(out.get(80) == (80, 80),
                  f"user brightness change did not disarm boot override: {out}")
            check("boot brightness override cleared" in err,
                  "no log of boot override disarming on user brightness change")

            # No state file / malformed state: existing CM7 behaviour intact.
            for state in (None, "-1\n-1\n", "garbage\n", "999\n1\n"):
                out, err = hal_scenario(binary, bl, state_file, prop_file,
                                        state, None, [102])
                check(out.get(102) == (102, 102),
                      f"state={state!r} should leave CM7 in control: {out}")

            # Also verify the HAL compiles for ARM (the target architecture).
            arm_cc = shutil.which("arm-linux-gnueabi-gcc")
            if arm_cc:
                stubs = pathlib.Path(td) / "stubs"
                arm_r = run([arm_cc, "-std=gnu99", "-Wall", "-Werror", "-pthread",
                             "-I" + str(stubs), "-c", str(HAL_SRC),
                             "-o", str(pathlib.Path(td) / "lights_arm.o")])
                check(arm_r.returncode == 0,
                      "ARM cross-compile of lights.c failed: %s" % arm_r.stderr)
else:
    check(False, "no C compiler available to test lights.c")


# --- init.sh.in: real shell block writes the per-panel boot state ------------
init = read(INITRAMFS_SRC / "init.sh.in")


def extract(text, start, end):
    a = text.index(start)
    b = text.index(end, a)
    return text[a:b]


helpers = extract(init, "valid_screen_timeout() {", "\nmount -t proc")
db_sql_fn = extract(init, "db_sql() {", "\n\t\tsettings_get() {")
settings_get_fn = extract(init, "settings_get() {", "\n\t\tUI_SCREEN_TIMEOUT=")
bright_block = extract(init, "\t\t# Settings.System brightness keys.",
                       "\n\t\t# Settings.System cyano3ds_diag")
BACKLIGHT_GUARD = "if [ -d /sys/class/backlight ]; then"
check(BACKLIGHT_GUARD in bright_block,
      "init.sh.in brightness block no longer has the /sys/class/backlight guard")
# Headless CI has no backlight class device; bypass the sysfs guard in the
# extracted snippet so the real boot-handoff logic always runs.
bright_block_test = bright_block.replace(BACKLIGHT_GUARD, "if :; then", 1)

shim = """#!/usr/bin/env python3
import sqlite3, sys
con = sqlite3.connect(sys.argv[1], timeout=0)
script = sys.stdin.read() if len(sys.argv) < 3 else sys.argv[2]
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

SCHEMA = "CREATE TABLE system (name TEXT UNIQUE ON CONFLICT REPLACE, value TEXT);"
runner = ["busybox", "sh"] if have("busybox") else ["sh"]


def init_scenario(td, db_rows, card_files):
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
    state_file = td / "boot-brightness"
    body = f"""LOGF=""
LOGDIR="{card}"
SETTINGS_DB="{sdb}"
SQ="{shim_path}"
BRIGHT_STATE_FILE="{state_file}"
set_bl() {{ echo "BL $1=$2" >> "{td}/set_bl.log"; }}
say() {{ echo "$*"; }}
""" + "\n".join(p.replace("/system/xbin/sqlite3", '"$SQ"')
                 for p in [helpers, db_sql_fn, settings_get_fn]) + """
UI_BRIGHTNESS=$(settings_get cyano3ds_brightness)
UI_BRIGHTNESS_TOP=$(settings_get cyano3ds_brightness_top)
""" + bright_block_test
    (td / "scenario.sh").write_text(body)
    r = run(runner + [str(td / "scenario.sh")], cwd=str(td))
    text = state_file.read_text() if state_file.exists() else ""
    return text, r.stderr


with tempfile.TemporaryDirectory() as td:
    cases = [
        ("none", {}, {}, "-1\n-1\n"),
        ("ui-top", {"cyano3ds_brightness_top": "1"}, {}, "-1\n1\n"),
        ("ui-bottom", {"cyano3ds_brightness": "1"}, {}, "1\n1\n"),
        ("ui-split", {"cyano3ds_brightness": "100",
                      "cyano3ds_brightness_top": "1"}, {}, "100\n1\n"),
        ("card-top-wins", {"cyano3ds_brightness": "100"},
         {"brightness_top": "5"}, "100\n5\n"),
        ("card-both-wins", {"cyano3ds_brightness": "100"},
         {"brightness": "1"}, "1\n1\n"),
        ("invalid-ui", {"cyano3ds_brightness": "999",
                        "cyano3ds_brightness_top": "abc"}, {}, "-1\n-1\n"),
    ]
    for name, db_rows, card_files, expected in cases:
        text, err = init_scenario(pathlib.Path(td) / name, db_rows, card_files)
        check(text == expected,
              f"init boot-brightness state for {name}: got {text!r}, want {expected!r}; {err}")


# --- fix-cm-brightness.py: idempotence and fail-closed -----------------------
PMS_ANCHOR = (
    "    public void setBacklightBrightness(int brightness) {\n"
    "        mContext.enforceCallingOrSelfPermission(android.Manifest.permission.DEVICE_POWER, null);\n"
    "        brightness = Math.max(brightness, mScreenDim);\n"
)
with tempfile.TemporaryDirectory() as td:
    pms = pathlib.Path(td) / ("frameworks/base/services/java/com/android/server/"
                              "PowerManagerService.java")
    pms.parent.mkdir(parents=True)
    pms.write_text("package com.android.server;\nclass PowerManagerService {\n"
                   + PMS_ANCHOR + "    }\n}\n")
    for flavor in ("cm7", "cm6"):
        r = run(["python3", str(PATCHER), str(td), flavor])
        check(r.returncode == 0, f"fix-cm-brightness.py {flavor} failed: {r.stderr or r.stdout}")
        first = pms.read_text()
        check("sys.cyano3ds.brightness_user" in first,
              f"fix-cm-brightness.py {flavor} did not insert the property write")
        check(first.count("sys.cyano3ds.brightness_user") == 2,
              "property write was duplicated or incomplete")
        r = run(["python3", str(PATCHER), str(td), flavor])
        check(r.returncode == 0 and pms.read_text() == first,
              f"fix-cm-brightness.py {flavor} is not idempotent")

        bad = pathlib.Path(td) / ("bad-" + flavor)
        bad_pms = bad / pms.relative_to(td)
        bad_pms.parent.mkdir(parents=True)
        bad_text = "class PowerManagerService { /* no anchor */ }\n"
        bad_pms.write_text(bad_text)
        r = run(["python3", str(PATCHER), str(bad), flavor])
        check(r.returncode != 0 and bad_pms.read_text() == bad_text,
              f"fix-cm-brightness.py {flavor} accepted a tree without the anchor")

done()

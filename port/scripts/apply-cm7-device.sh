#!/bin/bash
# apply-cm7-device.sh - install the Nintendo 3DS device tree + CM product into
#                       the CyanogenMod 7.2 (gb-release-7.2) source tree.
#
# Build CM7.2 from source for a `device/nintendo/nintendo3ds` tree.  The tree
# lives under
# port/userland/device/nintendo3ds/ and the CM product under
# port/vendor/cyanogen/products/; this script copies them into $CM7_DIR.
#
# Usage:
#   bash port/scripts/apply-cm7-device.sh [CM7_DIR]
#   CM7_DIR=/path/to/cm7 bash port/scripts/apply-cm7-device.sh
#   (or set CM7_DIR / CM_DIR; defaults to CWD)

set -euo pipefail

REPO="$(cd "$(dirname "$0")/../.." && pwd)"
if [ "$#" -gt 0 ]; then
	CM7_DIR="$1"
elif [ -n "${CM7_DIR:-}" ]; then
	:
elif [ -n "${CM_DIR:-}" ]; then
	CM7_DIR="$CM_DIR"
else
	CM7_DIR="."
fi

say() { printf '\n==> %s\n' "$*"; }

[ -d "$CM7_DIR/build" ] || {
	echo "no CyanogenMod tree at $CM7_DIR" >&2
	exit 1; }

say "1/5  device/nintendo/nintendo3ds"
# AOSP/CM7 resolves TARGET_DEVICE with the glob `device/*/$(TARGET_DEVICE)/
# BoardConfig.mk`, i.e. it needs device/<vendor>/<device>/.  The port's tree
# lives one level flatter, so install it at device/nintendo/nintendo3ds/.
mkdir -p "$CM7_DIR/device/nintendo/nintendo3ds"
cp -a "$REPO/port/userland/device/nintendo3ds/." "$CM7_DIR/device/nintendo/nintendo3ds/"
# remove any older flat install so AndroidProducts.mk is not found twice
[ -d "$CM7_DIR/device/nintendo3ds" ] && rm -rf "$CM7_DIR/device/nintendo3ds"
ls "$CM7_DIR/device/nintendo/nintendo3ds/" | sed 's/^/    /'

say "2/5  vendor/cyanogen/products/cyanogen_nintendo3ds.mk"
mkdir -p "$CM7_DIR/vendor/cyanogen/products"
cp "$REPO/port/vendor/cyanogen/products/cyanogen_nintendo3ds.mk" \
   "$CM7_DIR/vendor/cyanogen/products/"
ls -l "$CM7_DIR/vendor/cyanogen/products/cyanogen_nintendo3ds.mk" | sed 's/^/    /'

# common.mk ships with CM7.2 and references two things this tree does not have:
#   * a `GoogleSearch` module (CM7 expects a vendor/google tree, which we do not
#     sync) -> drop it from the no-Google branch (Provision stays);
#   * vendor/cyanogen/proprietary/RomManager.apk (proprietary, not in git) ->
#     drop the PRODUCT_COPY_FILES line.
# Both make the build fail at "no rule to make target" otherwise.  Idempotent.
python3 - "$CM7_DIR/vendor/cyanogen/products/common.mk" <<'PY'
import sys, pathlib
p = pathlib.Path(sys.argv[1])
s = p.read_text()
s2 = s.replace("        Provision \\\n        GoogleSearch\n", "        Provision\n")
s2 = s2.replace(
    "PRODUCT_COPY_FILES +=  \\\n"
    "    vendor/cyanogen/proprietary/RomManager.apk:system/app/RomManager.apk \\\n",
    "# [3ds] RomManager.apk not present (no proprietary blobs)\n")
if s2 != s:
    p.write_text(s2)
    print("    common.mk: dropped GoogleSearch / RomManager")
else:
    print("    common.mk: already patched")
PY

say "3/5  source patches (Wi-Fi HAL/wpa_supplicant, IME, installd, ThrottleService, theme gid, su, init, camera, settings UI, display, wireless adbd)"
# --- Wi-Fi HAL -------------------------------------------------------------
# The 3DS driver is built into zImage, so the stock HAL's insmod() always fails
# and WifiService reports "Failed to load Wi-Fi driver" (Settings -> "Error").
python3 "$REPO/port/scripts/fix-cm7-wifi.py" "$CM7_DIR"

# ...and the WEXT wpa_supplicant must not use the TI combo scan nor treat the
# missing vendor SIOCSIWPRIV command set as a hung driver (that made
# WifiStateTracker power-cycle Wi-Fi in an on/off loop).
python3 "$REPO/port/scripts/fix-cm7-wpa-wext.py" "$CM7_DIR"

# --- IME -------------------------------------------------------------------
# The bottom screen is always landscape, so Gingerbread's InputMethodService
# would run every text field in fullscreen "extract" mode; its extraction
# fails on this port and the extract editor eats keystrokes.  Always use the
# inline keyboard.  Source-only: applied here before the build, so a full
# droidcore (including CI's fresh sync) carries the fix.
python3 "$REPO/port/scripts/fix-cm7-ime.py" "$CM7_DIR"

# --- installd --------------------------------------------------------------
# installd's dexopt child must keep root: a non-root dexopt SIGSEGVs on this
# port (status 0x000b).  Source-only: applied here before the build.
python3 "$REPO/port/scripts/fix-cm-installd-dexopt-root.py" "$CM7_DIR"

# --- ThrottleService -------------------------------------------------------
# getSubscriberId() in DataRecorder throws SecurityException while the phone
# process is starting after a system_server restart, crash-looping
# system_server in its own init.  Source-only: applied here before the
# build, so a full rebuild keeps the fix; no post-build jar patching.
python3 "$REPO/port/scripts/fix-cm7-throttle.py" "$CM7_DIR"

# --- ThemeManager gid ------------------------------------------------------
# platform.xml maps ACCESS_DRM_THEME to the nonexistent AID group
# "theme_manager"; getGidForName() returns -1 and every thememanager
# zygote child aborts in setgroups() (deadd00d) -- on every APK install.
# Source-only: applied here before the build; no post-build image patching.
python3 "$REPO/port/scripts/fix-cm7-theme-manager-gid.py" "$CM7_DIR"

# --- ARMv6K SMP (hardware TLS in Thumb-1, CP15 memory barriers) -----------
# BoardConfig sets ARCH_ARM_HAVE_TLS_REGISTER/TARGET_CPU_SMP and -mcpu=mpcore.
python3 "$REPO/port/scripts/fix-smp-armv6k.py" "$CM7_DIR"

# --- su / init /dev mount / init.rc / camera HAL ---------------------------
# All source-only, applied before `make` (no post-build binary, jar or
# image patching anywhere in this port's build/packaging path).
# su: force a modern SDK level in activity.cpp so the Superuser intent
# parcel is never built Cupcake-style from a non-zygote process.
python3 "$REPO/port/scripts/fix-su-sdk.py" "$CM7_DIR"
# init: do not mount tmpfs over the initramfs-owned /dev.
python3 "$REPO/port/scripts/fix-cm-init-dev-mount.py" "$CM7_DIR"
# init.rc: 3DS deltas in the source rootdir/init.rc, so the built
# ramdisk is already correct and packaging copies it unchanged.
python3 "$REPO/port/scripts/fix-cm-init-rc.py" "$CM7_DIR" cm7
# camera: build CameraHardwareN3ds into libcameraservice in-tree.
python3 "$REPO/port/scripts/fix-cm7-camera.py" "$CM7_DIR"
# lid -> normal Android sleep/wake (EV_SW/SW_LID is now reported by the
# kernel), and a final log/data flush from the power menu before shutdown.
python3 "$REPO/port/scripts/fix-cm-sleep.py" "$CM7_DIR" cm7
# Settings screen for the Settings.System cyano3ds_* keys read by the boot
# init (display, timeout, animation, JIT, log level, diag, sleep, actions).
python3 "$REPO/port/scripts/fix-cm7-settings.py" "$CM7_DIR"
# Disarm the lights HAL's boot brightness override on user brightness changes.
python3 "$REPO/port/scripts/fix-cm-brightness.py" "$CM7_DIR" cm7
# per-package display orientation override (Sonic Unleashed 180-degree flip)
python3 "$REPO/port/scripts/fix-cm-display.py" "$CM7_DIR" cm7
# Wireless ADB: TCP-only, fail-closed adbd (root shell when explicitly
# enabled; publishes sys.adb.tcp.ready).  Source-only: applied before `make`.
python3 "$REPO/port/scripts/fix-cm-adbd.py" "$CM7_DIR"

say "4/5  register the lunch combo"
VS="$CM7_DIR/vendor/cyanogen/vendorsetup.sh"
if [ -f "$VS" ] && ! grep -q "cyanogen_nintendo3ds" "$VS"; then
	printf 'add_lunch_combo cyanogen_nintendo3ds-eng\n' >> "$VS"
	echo "    appended to vendor/cyanogen/vendorsetup.sh"
else
	echo "    already registered (or vendorsetup.sh absent)"
fi

say "5/5  verify [3ds] source markers"
# Fail here, before any compile, if a patcher did not apply.
python3 "$REPO/port/scripts/scan-cm-source.py" "$CM7_DIR" cm7

echo
echo "==> done.  Build with:"
echo "      cd $CM7_DIR"
echo "      . build/envsetup.sh"
echo "      make droidcore -j2"
echo "      (NOT brunch nintendo3ds — TARGET_NO_KERNEL=true; see docs/CM7.md)"

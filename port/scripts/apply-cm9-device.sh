#!/bin/bash
# apply-cm9-device.sh - install the Nintendo 3DS device tree and register the
#                       CM9.1 (Android 4.0.4 / ICS, API 15) lunch combo.
#
# The ICS device tree lives in
# port/userland/device/nintendo3ds-4.0/; the CM product file is part of that
# tree (cm_nintendo3ds.mk) rather than a separate CM7-style vendor/product
# copy.  CM9's vendor is vendor/cm, and its lunch combos are cm_<device>-*.
#
# Usage:
#   bash port/scripts/apply-cm9-device.sh [CM9_DIR]
#   CM9_DIR=$HOME/cm9/cm9-mnt/cm9-src bash port/scripts/apply-cm9-device.sh

set -euo pipefail

REPO="$(cd "$(dirname "$0")/../.." && pwd)"
CM9_DIR="${1:-${CM9_DIR:-$HOME/cm9/cm9-mnt/cm9-src}}"
DEVICE_SRC="$REPO/port/userland/device/nintendo3ds-4.0"
DEVICE_DST="$CM9_DIR/device/nintendo/nintendo3ds"

say() { printf '\n==> %s\n' "$*"; }
die() { echo "FATAL: $*" >&2; exit 1; }

[ -d "$CM9_DIR/build" ] || die "no CM9 source tree at $CM9_DIR (build/ missing)"
[ -d "$DEVICE_SRC" ] || die "no ICS device tree at $DEVICE_SRC (was it copied from the CM7 tree?)"

say "1/7  device/nintendo/nintendo3ds"
# AndroidProducts.mk resolution needs device/<vendor>/<device>/BoardConfig.mk.
# Remove an older flat install so AndroidProducts.mk is not found twice.
mkdir -p "$CM9_DIR/device/nintendo/nintendo3ds"
[ -d "$CM9_DIR/device/nintendo3ds" ] && rm -rf "$CM9_DIR/device/nintendo3ds"
cp -a "$DEVICE_SRC/." "$DEVICE_DST/"
ls "$DEVICE_DST/" | sed 's/^/    /'

say "2/7  deferred HAL work and graphics files"
# The CM7 fixes for the built-in ath6kl driver insmod, the 0.6.x WEXT
# supplicant and common.mk's GoogleSearch/RomManager entries do not apply to
# ICS.  Do not silently pretend they were applied.
echo "    CM9: Wi-Fi/audio HAL porting is P5/P6, not applied here"
# ICS' EGL loader defaults to the "android" tag when egl.cfg is absent, so we
# ship no egl.cfg.  Drop one left by an older install of this device tree.
if [ -f "$DEVICE_DST/egl.cfg" ]; then
	rm -f "$DEVICE_DST/egl.cfg"
	echo "    removed stale egl.cfg (ICS default is libGLES_android)"
else
	echo "    no egl.cfg present (correct for ICS libagl)"
fi

say "3/7  vendor/cm prebuilts this checkout does not ship"
# vendor/cm/config/common.mk installs two files that only exist after
# `vendor/cm/get-prebuilts` (which fetches Android Terminal Emulator from
# jackpal.github.com).  They are absent from this checkout, and a missing
# PRODUCT_COPY_FILES source is a hard "no rule to make target" build failure,
# so drop those two lines.  Superuser.apk on the next line is present and
# stays.  Idempotent.  Same approach as the CM7 apply script's RomManager.apk
# removal.
python3 - "$CM9_DIR/vendor/cm/config/common.mk" <<'PY'
import pathlib, sys
p = pathlib.Path(sys.argv[1])
s = p.read_text()
old = ("PRODUCT_COPY_FILES +=  \\\n"
       "    vendor/cm/proprietary/Term.apk:system/app/Term.apk \\\n"
       "    vendor/cm/proprietary/lib/armeabi/libjackpal-androidterm4.so:system/lib/libjackpal-androidterm4.so \\\n")
new = ("# [3ds] vendor/cm/proprietary/{Term.apk,libjackpal-androidterm4.so} are\n"
       "# [3ds] not in this checkout (get-prebuilts fetches them); dropped so the\n"
       "# [3ds] build does not fail on a missing copy source.\n"
       "PRODUCT_COPY_FILES +=  \\\n")
if old in s:
    p.write_text(s.replace(old, new, 1))
    print("    common.mk: dropped Term.apk + libjackpal-androidterm4.so")
elif '# [3ds] vendor/cm/proprietary' in s:
    print("    common.mk: already patched")
else:
    print("    common.mk: WARNING could not find the Term.apk block; check by hand")
PY

say "4/7  development/samples/FmRadioTransmitter (CM9 FM API)"
# The AOSP sample compiles against the API-15 SDK stubs (android.hardware.fm),
# which CM9 does not ship: CM9's FM API is the Stericsson one in framework.jar
# (com.stericsson.hardware.fm) and the transmitter service is registered under
# the literal "fm_transmitter" name, with no Context constant.  droidcore
# builds samples/FmRadioTransmitter, so an unfixed sample fails the build.
# Patched in place, idempotent, same style as the CM7 apply script.
FMR="$CM9_DIR/development/samples/FmRadioTransmitter"
if [ -d "$FMR" ]; then
python3 - "$FMR" <<'PY'
import pathlib, sys
root = pathlib.Path(sys.argv[1])
mk = root / "Android.mk"
s = mk.read_text()
old_mk = "LOCAL_SDK_VERSION := current\n"
new_mk = ("# CM9's FM API lives in framework.jar as com.stericsson.hardware.fm; it is\n"
          "# not in the generated SDK stubs, so compile against the framework classes.\n")
if old_mk in s:
    mk.write_text(s.replace(old_mk, new_mk, 1))
    print("    Android.mk: dropped LOCAL_SDK_VERSION := current")
elif "# CM9's FM API lives in framework.jar" in s:
    print("    Android.mk: already patched")
else:
    print("    Android.mk: WARNING no 'LOCAL_SDK_VERSION := current'; check by hand")

java = root / "src/com/example/android/fmradiotransmitter/FmRadioTransmitter.java"
s = java.read_text()
if "com.stericsson.hardware.fm." in s:
    print("    FmRadioTransmitter.java: already patched")
    sys.exit(0)
moved = s.count("android.hardware.fm.")
s = s.replace("android.hardware.fm.", "com.stericsson.hardware.fm.")
old_svc = ("        mFmTransmitter = (FmTransmitter) "
           "getSystemService(Context.RADIO_FM_TRANSMITTER_SERVICE);")
new_svc = ("        // CM9 registers this service under the literal name; Context has no\n"
           "        // RADIO_FM_TRANSMITTER_SERVICE constant (see FmTransmitter's javadoc).\n"
           "        mFmTransmitter = (FmTransmitter) getSystemService(\"fm_transmitter\");")
if old_svc in s:
    s = s.replace(old_svc, new_svc, 1)
    svc = "replaced"
else:
    svc = "WARNING: service lookup not found; check by hand"
java.write_text(s)
print("    FmRadioTransmitter.java: %d android.hardware.fm reference(s) moved, service %s" % (moved, svc))
PY
else
	echo "    no development/samples/FmRadioTransmitter; skipped"
fi

say "5/7  init /dev mount and init.rc (mechanical source patches)"
# CM9 is parked: only the mechanical source patches below, no new CM9
# features and no post-build binary patching.  init must not mount tmpfs
# over the initramfs-owned /dev, and the 3DS init.rc deltas belong in
# the source rootdir/init.rc so packaging copies it unchanged.
python3 "$REPO/port/scripts/fix-cm-init-dev-mount.py" "$CM9_DIR"
python3 "$REPO/port/scripts/fix-cm-init-rc.py" "$CM9_DIR" cm9

say "6/7  register the lunch combo"
[ -d "$CM9_DIR/vendor/cm" ] || die "no vendor/cm at $CM9_DIR/vendor/cm (CM9 product config missing)"
VS="$CM9_DIR/vendor/cm/vendorsetup.sh"
[ -f "$VS" ] || die "no $VS (CM9 vendorsetup.sh missing)"
if grep -q "cm_nintendo3ds-userdebug" "$VS"; then
	echo "    already registered in $VS"
else
	printf 'add_lunch_combo cm_nintendo3ds-userdebug\n' >> "$VS"
	echo "    appended to $VS"
fi

say "7/7  verify [3ds] source markers"
# Fail here, before any compile, if a patcher did not apply.
python3 "$REPO/port/scripts/scan-cm-source.py" "$CM9_DIR" cm9

echo
echo "==> done.  Build with:"
echo "      cd $CM9_DIR"
echo "      . build/envsetup.sh"
echo "      lunch cm_nintendo3ds-userdebug"
echo "      make droidcore -j2"
echo "      (NOT brunch nintendo3ds — TARGET_NO_KERNEL=true)"

#!/bin/bash
# mkinitramfs.sh - build the bring-up initramfs for the 3DS
#
# Produces <out>/initramfs.cpio.gz containing:
#   /init               the bring-up script (a REAL file - see the assertion
#                       at the end of this script, which checks the packed
#                       artefact, not the build tree)
#   /bin/busybox        static armel busybox + applet symlinks
#   /bin/fbtest         fbdev/display self test (diagnostic boots)
#   /bin/fbsay          renders text on a framebuffer; pages the boot
#                       log onto the BOTTOM screen on diagnostic boots
#                       (CYANO3DS/diag).  Normal boots keep the log on the
#                       top-screen console.
#   /etc/inittab        insurance in case something ever runs busybox init
#
# The firm_linux_loader only reserves an 8 MiB window (0x27800000-0x28000000),
# so this stays small: Android's /system lives on the SD card.
#
# Boot log: init writes it to the SD card when the card is writable
# (SD:/CYANO3DS/*.log) and prints it on the TOP-screen console.  The bottom
# screen stays black until Android draws; diag boots (CYANO3DS/diag) also page
# the log onto the bottom screen with fbsay.
#
# Usage: mkinitramfs.sh [out-dir]        (default <repo>/out)

set -euo pipefail

PORT="$(cd "$(dirname "$0")/.." && pwd)"
REPO="$(cd "$PORT/.." && pwd)"
. "$PORT/pins.sh"
OUT="${1:-${OUT:-$REPO/out}}"
# Absolute, because the verification at the end extracts the artefact from a
# scratch directory; a relative out-dir would make it gzip the wrong path and
# report a missing file after a successful build.
mkdir -p "$OUT"
OUT="$(cd "$OUT" && pwd)"
MINIMAL_DIAGNOSTICS="${MINIMAL_DIAGNOSTICS:-0}"
# ---------------------------------------------------------------------------
# Android flavor.  The kernel and the bring-up machinery are shared; only the
# userspace files (the boot-stage directory, the /data restore tar name and the
# user-visible log strings) differ.  Default is CM7.2; ANDROID_FLAVOR=cm6 is the
# CyanogenMod 6 (Froyo) source build for the Old 3DS (out/cm6-init), and
# ANDROID_FLAVOR=cm9 is the CyanogenMod 9.1 (Android 4.0.4 / ICS) source build
# (out/cm9-init, staged by build-cm9-source.sh).  The froyo and gingerbread
# flavors take a prebuilt boot stage from out/froyo-init or out/gingerbread-init.
# ---------------------------------------------------------------------------
ANDROID_FLAVOR="${ANDROID_FLAVOR:-cm7}"
case "$ANDROID_FLAVOR" in
	cm7)
		ANDROID_NAME="Android 2.3.7 (CyanogenMod 7.2)"
		ADIR="cm7-init"
		DATATAR="data-cm7.tar"
		;;
	cm9)
		ANDROID_NAME="Android 4.0.4 (CyanogenMod 9.1)"
		ADIR="cm9-init"
		DATATAR="data-cm9.tar"
		;;
	gingerbread)
		ANDROID_NAME="Android 2.3.3 (Gingerbread)"
		ADIR="gingerbread-init"
		DATATAR="data-gingerbread.tar"
		;;
	cm6)
		ANDROID_NAME="Android 2.2 (CyanogenMod 6)"
		ADIR="cm6-init"
		DATATAR="data-cm6.tar"
		;;
	froyo)
		ANDROID_NAME="Android 2.2 (Froyo)"
		ADIR="froyo-init"
		DATATAR="data-froyo.tar"
		;;
	*)
		ANDROID_FLAVOR="cm7"
		ANDROID_NAME="Android 2.3.7 (CyanogenMod 7.2)"
		ADIR="cm7-init"
		DATATAR="data-cm7.tar"
		;;
esac
SRC="$(cd "$PORT/.." && pwd)/src"
ROOT="$(mktemp -d)"
# mktemp -d gives 0700; the initramfs root entry inherits that and non-root
# processes (Android's zygote runs as AID_NOBODY/9999 while preloading) then
# cannot search "/" at all, so every absolute open fails with EACCES.
chmod 0755 "$ROOT"

say() { printf '\n==> %s\n' "$*"; }
trap 'rm -rf "$ROOT"' EXIT

mkdir -p "$OUT" "$ROOT/bin" "$ROOT/dev" "$ROOT/proc" "$ROOT/sys" \
	 "$ROOT/tmp" "$ROOT/mnt" "$ROOT/etc"
if [ "$MINIMAL_DIAGNOSTICS" = "1" ]; then
	: > "$ROOT/etc/3ds-minimal-diagnostics"
fi

# ---------------------------------------------------------------------------
say "media profiles (camera app: CamcorderProfile)"
# ---------------------------------------------------------------------------
# CM7's MediaProfiles::getInstance() opens the hard-coded path
# /etc/media_profiles.xml and falls back to a built-in default without any
# "hd" quality when that open fails.  Here / is this initramfs, not the system
# image: /system is only a bind mount, so /etc/media_profiles.xml must exist in
# the rootfs or the guest logs "could not find media config xml file" at boot
# and the Camera app's video mode dies in readVideoPreferences().  The copy in
# system.img (/etc/media_profiles.xml, installed by the device product's
# PRODUCT_COPY_FILES) is kept for a chrooted/system-as-root build and is
# otherwise never read.
#
# Froyo (CM6) and Gingerbread (CM7) need different files: GB's MediaProfiles
# keys ImageEncoding levels per camera and exposes two cameras, while Froyo
# keeps all ImageEncoding tags in one global vector (exactly three) and
# exposes one camera.  The shared file has two camera blocks (6 tags), which
# Froyo's CameraProfile rejects with "Unexpected Jpeg encoding quality
# levels 6".  cm6/froyo use the single-camera, three-level file.
case "$ANDROID_FLAVOR" in
	cm6|froyo)
		MP_SRC="$PORT/userland/device-cm6/ctr/media_profiles.xml"
		;;
	*)
		MP_SRC="$PORT/userland/device/nintendo3ds/media_profiles.xml"
		;;
esac
install -m 644 "$MP_SRC" "$ROOT/etc/media_profiles.xml"

# ---------------------------------------------------------------------------
say "Wi-Fi firmware (Atheros AR6014G / Octoblimp staging ath6k)"
# ---------------------------------------------------------------------------
# The Octoblimp driver boots the AR6014 from Nintendo's own four NWM blobs
# (see port/scripts/fix-wifi-octoblimp.py) and asks for them at
# ath6k/AR6002/nwm/.  The driver is built into the kernel and probes before the
# card is mounted, so the firmware has to live in the initramfs rootfs.
REPO_DIR="$REPO"
# NWM_DIR overrides.  Default: firmware/ath6k/AR6002/nwm in the checkout.
NWM="${NWM_DIR:-$REPO_DIR/firmware/ath6k/AR6002/nwm}"
# N3DS_WIFI_FW_REQUIRED: the v0.3.0-beta CM7 card shipped without these
# blobs (the beta2 worktree had no firmware/ directory, and the old warning
# only went to the build log), so Wi-Fi could never come up: ath6k asked for
# ath6k/AR6002/nwm/stub_data.bin and got -ENOENT.  Missing blobs are now a
# build failure; the override is for initramfs-only bring-up work.
if [ -f "$NWM/stub_data.bin" ] && [ -f "$NWM/stub_code.bin" ] && \
   [ -f "$NWM/main_type4.bin" ] && [ -f "$NWM/database.bin" ]; then
	mkdir -p "$ROOT/lib/firmware/ath6k/AR6002/nwm"
	cp "$NWM/stub_data.bin" "$NWM/stub_code.bin" \
	   "$NWM/main_type4.bin" "$NWM/database.bin" \
	   "$ROOT/lib/firmware/ath6k/AR6002/nwm/"
	# Also keep the other Main image around for an A/B run.
	[ -f "$NWM/main_type1.bin" ] && \
		cp "$NWM/main_type1.bin" "$ROOT/lib/firmware/ath6k/AR6002/nwm/"
	ls -l "$ROOT/lib/firmware/ath6k/AR6002/nwm" | sed 's/^/    /'
elif [ "${ALLOW_NO_WIFI_FW:-0}" = 1 ]; then
	echo "    WARNING: ALLOW_NO_WIFI_FW=1 and no NWM Wi-Fi blobs in $NWM: this initramfs will boot without Wi-Fi" >&2
else
	echo "    ERROR: the NWM Wi-Fi blobs are missing from $NWM" >&2
	echo "           (need stub_data.bin, stub_code.bin, main_type4.bin and database.bin)." >&2
	echo "           See docs/BUILD.md step 4; or set NWM_DIR, or ALLOW_NO_WIFI_FW=1" >&2
	echo "           for an initramfs-only bring-up build.  Refusing to pack a" >&2
	echo "           card that cannot bring up Wi-Fi." >&2
	exit 1
fi
# Optional SDK-style AR6014 and generic AR6002 sets, installed when present.
WFW="${WFW_DIR:-$REPO_DIR/firmware/ath6k/AR6014}"
if [ -f "$WFW/athwlan.bin.z77" ]; then
	mkdir -p "$ROOT/lib/firmware/ath6k/AR6014"
	cp "$WFW"/* "$ROOT/lib/firmware/ath6k/AR6014/" 2>/dev/null || true
fi
WREV="${WREV_DIR:-$REPO_DIR/firmware/ath6k/AR6002}"
if [ -f "$WREV/athwlan.bin.z77" ]; then
	mkdir -p "$ROOT/lib/firmware/ath6k/AR6002"
	cp "$WREV"/*.bin "$WREV"/*.data "$ROOT/lib/firmware/ath6k/AR6002/" 2>/dev/null || true
fi

# ---------------------------------------------------------------------------
say "static busybox (armel)"
# ---------------------------------------------------------------------------
command -v arm-linux-gnueabi-gcc >/dev/null || {
	echo "arm-linux-gnueabi-gcc not found" >&2; exit 1; }

# Build busybox into the repo's tools/ dir by default (writable by the
# current user); override with BBDIR.
BBDIR="${BBDIR:-$PORT/../tools}"
BB="$BBDIR/busybox-armel"
if [ ! -x "$BB" ]; then
	mkdir -p "$BBDIR"
	cd "$BBDIR"
	BB_TAR="$SRC/busybox-$BUSYBOX_VERSION.tar.bz2"
	if [ ! -d "busybox-$BUSYBOX_VERSION" ]; then
		[ -f "$BB_TAR" ] || {
			echo "mkinitramfs.sh: missing $BB_TAR" >&2
			echo "  download it first (see docs/BUILD.md step 0):" >&2
			echo "    mkdir -p \"$SRC\"" >&2
			echo "    wget -P \"$SRC\" $BUSYBOX_TARBALL_URL" >&2
			exit 1
		}
		verify_sha256 "$BB_TAR" "$BUSYBOX_TARBALL_SHA256" "busybox-$BUSYBOX_VERSION.tar.bz2" \
			|| { echo "mkinitramfs.sh: refusing to unpack $BB_TAR" >&2; exit 1; }
		tar xjf "$BB_TAR"
	fi
	cd "busybox-$BUSYBOX_VERSION"
	make ARCH=arm CROSS_COMPILE=arm-linux-gnueabi- defconfig >/dev/null
	sed -i 's/^# CONFIG_STATIC is not set/CONFIG_STATIC=y/' .config
	sed -i 's/^CONFIG_TC=y/# CONFIG_TC is not set/' .config
	make ARCH=arm CROSS_COMPILE=arm-linux-gnueabi- -j"$(nproc)" >/dev/null
	cp busybox "$BB"
fi
file "$BB" | sed 's/^/    /'
cp "$BB" "$ROOT/bin/busybox"

# Applet symlinks, relative to busybox like a normal install.  Deliberately no
# "init" symlink: /init must be our script (writing the script through such a
# symlink would make busybox's own `init` applet run instead, spawning shells
# on non-existent /dev/tty2..tty4 and spamming "can't open /dev/ttyN" forever).
# Single source of truth for the applets the init script uses; the same list is
# asserted against `busybox --list` after packing, so a missing applet fails
# the build instead of a symlink at runtime.
INIT_APPLETS="sh mount umount ln ls cat echo sleep dmesg tee sync mkdir mknod
             chmod chown rm mv cp cmp df stat true false
             grep tail head cut tr hexdump dd wc ps free kill pidof poweroff
             reboot basename dirname readlink sed test awk date sort nice
             tar timeout unzip mkfifo mkswap swapon
             i2cget i2cdetect i2ctransfer"
for a in $INIT_APPLETS; do
	ln -sf busybox "$ROOT/bin/$a"
done

# ---------------------------------------------------------------------------
# lateprobe - one snapshot of the running Android bring-up
# ---------------------------------------------------------------------------
# The framework can deadlock after systemReady with the Android log stopped;
# a single probe cannot tell "hung" from "slow", or name the deadlock.  This
# script is called several
# times from /init and from powerkey and appends everything relevant to
# late-diag.txt:
#
#   * ps + the service list                  - what is still alive/registered
#   * /proc/ctr_lcd_flips                    - is the compositor presenting?
#   * every system_server thread's state and kernel wait channel, plus the
#     first line of each kernel stack
#   * bounded dumpsys activity / window / SurfaceFlinger
#   * a Dalvik thread dump (SIGQUIT -> /data/anr/traces.txt)
#
# The Dalvik dump is the decisive one: hung-task detection only reports
# TASK_UNINTERRUPTIBLE (D) waits, and a userspace deadlock is an S-state futex
# wait, so CONFIG_DETECT_HUNG_TASK stays silent by design.
#
# Usage: lateprobe <label> [am]
#   the optional "am" also tries to start the HOME activity, which tells
#   "the home app was never started" apart from "ActivityManager is wedged".
install -m 755 "$PORT/initramfs/bin/lateprobe" "$ROOT/bin/lateprobe"

# ---------------------------------------------------------------------------
# firstframe-probe - three low-frequency Java snapshots during startup
# ---------------------------------------------------------------------------
install -m 755 "$PORT/initramfs/bin/firstframe-probe" "$ROOT/bin/firstframe-probe"

# ---------------------------------------------------------------------------
# heartbeat - prove on the TOP screen that the kernel is still scheduling
# ---------------------------------------------------------------------------
# The system freezes hard (all logs stop at once, no hung-task report, no
# softlockup report).  A spin with IRQs off is invisible to every in-kernel
# detector, so this prints one short line to the console (fb0 = the top screen)
# every few seconds.  If the number keeps climbing after "the hang", the kernel
# is alive and only the SD write path is stuck; if it stops at N, the kernel
# itself stopped scheduling at that moment.  It deliberately touches nothing on
# the SD card.
install -m 755 "$PORT/initramfs/bin/heartbeat" "$ROOT/bin/heartbeat"

# ---------------------------------------------------------------------------
# appwatch - snapshot the first app process the instant it appears
# ---------------------------------------------------------------------------
# The machine may freeze within a second of the first app process forking, so
# the 3-second probe loop can miss it.  This polls /proc with shell builtins
# (no forks) once a second and fires a full stack + Java dump the moment a
# process whose comm contains a dot shows up.
install -m 755 "$PORT/initramfs/bin/appwatch" "$ROOT/bin/appwatch"

# busybox-init insurance: if anything ever runs busybox init again, give it an
# inittab that only opens the console instead of tty2/tty3/tty4.
install -m 644 "$PORT/initramfs/etc/inittab" "$ROOT/etc/inittab"

# ---------------------------------------------------------------------------
say "fbtest + fbsay"
# ---------------------------------------------------------------------------
arm-linux-gnueabi-gcc -static -O2 -Wall -o "$ROOT/bin/fbtest" \
	"$PORT/userland/tests/fbtest.c"
arm-linux-gnueabi-gcc -static -O2 -Wall -I"$PORT/userland/tests" \
	-o "$ROOT/bin/fbsay" "$PORT/userland/tests/fbsay.c"
arm-linux-gnueabi-gcc -static -O2 -Wall \
	-o "$ROOT/bin/logdump" "$PORT/userland/tests/logdump.c"
arm-linux-gnueabi-gcc -static -O2 -Wall \
	-o "$ROOT/bin/kmsgdump" "$PORT/userland/tests/kmsgdump.c"
arm-linux-gnueabi-gcc -static -O2 -Wall \
	-o "$ROOT/bin/androidtest" "$PORT/userland/tests/androidtest.c"
arm-linux-gnueabi-gcc -static -O2 -Wall \
	-o "$ROOT/bin/trace" "$PORT/userland/tests/trace.c"
arm-linux-gnueabi-gcc -static -O2 -Wall \
	-o "$ROOT/bin/powerkey" "$PORT/userland/tests/powerkey.c"
arm-linux-gnueabi-gcc -static -O2 -Wall \
	-o "$ROOT/bin/logwrap" "$PORT/userland/tests/logwrap.c"
arm-linux-gnueabi-gcc -static -O2 -Wall \
	-o "$ROOT/bin/rt" "$PORT/userland/tests/rt.c"
# gyrocal: measures the gyroscope's zero-rate offset at boot and writes it to
# the driver's calibbias, so a console on the table reports no rotation
arm-linux-gnueabi-gcc -static -O2 -Wall \
	-o "$ROOT/bin/gyrocal" "$PORT/userland/tests/gyrocal.c"
# selftest: on-device subsystem checks, run by the init after boot
install -m 755 "$PORT/userland/tests/selftest.sh" "$ROOT/bin/selftest"
# fakevold: answers MountService in place of vold (the card is ours)
arm-linux-gnueabi-gcc -static -O2 -Wall \
	-o "$ROOT/bin/fakevold" "$PORT/userland/storage/fakevold.c"
# pcmtest: record from (or play to) the ALSA PCM through the raw ioctls, so
# the microphone stream can be checked without alsa-lib or Android.
arm-linux-gnueabi-gcc -static -O2 -Wall \
	-o "$ROOT/bin/pcmtest" "$PORT/userland/tests/pcmtest.c" -lm
# hbfb: paint a liveness progress bar straight into a framebuffer (used by
# /bin/heartbeat so the top screen proves the kernel/scheduler is still alive
# even when the SD write path and printk are wedged).
arm-linux-gnueabi-gcc -static -O2 -Wall \
	-o "$ROOT/bin/hbfb" "$PORT/userland/tests/hbfb.c"
# tsdump: raw evdev dump of the 3DS touchscreen, to check on a diagnostic boot
# whether the input core delivers ABS_X/ABS_Y + BTN_TOUCH to userspace at all.
arm-linux-gnueabi-gcc -static -O2 -Wall \
	-o "$ROOT/bin/tsdump" "$PORT/userland/tests/tsdump.c"
# tsmark: draw the touch position on the TOP screen, independent of Android, so
# a tap can be seen to land where the finger is (or not).
arm-linux-gnueabi-gcc -static -O2 -Wall \
	-o "$ROOT/bin/tsmark" "$PORT/userland/tests/tsmark.c"
# tscal: one-shot touchscreen calibration.  Draws five targets on the bottom
# screen, reads the raw taps from the driver's sysfs, fits the two-point
# calibration per axis and applies it to the driver and the SD card.  -lm for
# the least-squares residual (static link).
arm-linux-gnueabi-gcc -static -O2 -Wall -I"$PORT/userland/tests" \
	-o "$ROOT/bin/tscal" "$PORT/userland/tests/tscal.c" -lm
# inputtest: simple on-screen touchscreen + button test.  /init runs it before
# Android when CYANO3DS/inputtest is on the card (see the handover below),
# so the user can verify evdev independently of Android's input pipeline.
arm-linux-gnueabi-gcc -static -O2 -Wall -I"$PORT/userland/tests" \
	-o "$ROOT/bin/inputtest" "$PORT/userland/tests/inputtest.c"
# alsaprobe: optional bionic ALSA PCM probe, built separately (arm-eabi,
# links libasound).  /init runs it
# just before Android (see the handover below) so a kernel PCM hang can be told
# apart from a CM7 hardware/alsa_sound hang.  Skipped if it was not built.
if [ -f "$OUT/alsaprobe" ]; then
	install -m 755 "$OUT/alsaprobe" "$ROOT/bin/alsaprobe"
fi
ls -l "$ROOT/bin/fbtest" "$ROOT/bin/fbsay" "$ROOT/bin/logdump" \
      "$ROOT/bin/kmsgdump" "$ROOT/bin/androidtest" "$ROOT/bin/powerkey" \
      "$ROOT/bin/hbfb" "$ROOT/bin/tsdump" "$ROOT/bin/tsmark" "$ROOT/bin/tscal" \
      "$ROOT/bin/inputtest" \
      | awk '{print "   ", $5, $9}'

# ---------------------------------------------------------------------------
# PortHelper (porthelper.jar) - keep the screen awake + dismiss the keyguard.
#
# The port has no display power management, so PowerManagerService runs its
# normal userspace screen-off timer.  Once the "screen" turns off (mPowerState
# loses SCREEN_ON_BIT/SCREEN_BRIGHT_BIT) WindowManagerService drops every touch
# and consumes every WAKE_DROPPED key, so the UI looks frozen and the panel
# goes dark while audio keeps playing.  `svc power stayon true` only holds a
# SCREEN_DIM lock while mIsPowered, and the 3DS reports a *discharging*
# battery, so it is not enough.
#
# This smali helper polls IPowerManager.userActivity() every 5 s (which resets
# the timeout and keeps the bright bit) and calls
# IWindowManager.disableKeyguard() once.  It only uses interface methods whose
# signatures are stable across the Android flavors --
# userActivity(JZ)V, disableKeyguard(IBinder,String),
# inKeyguardRestrictedInputMode()Z -- so the same jar works on every flavor.
# It runs as root, so the DEVICE_POWER/DISABLE_KEYGUARD checks pass.
# ---------------------------------------------------------------------------
SMALI_JAR="$PORT/../tools/smali.jar"
if [ -f "$SMALI_JAR" ] && command -v java >/dev/null 2>&1 && \
   command -v zip >/dev/null 2>&1; then
	SB="$(mktemp -d)"
	cp "$PORT/initramfs/PortHelper.smali" "$SB/"
	if ( cd "$SB" && java -jar "$SMALI_JAR" a . -o classes.dex >/dev/null 2>&1 ) && \
	   ( cd "$SB" && zip -q -j porthelper.jar classes.dex ); then
		install -m 644 "$SB/porthelper.jar" "$ROOT/bin/porthelper.jar"
	fi
	rm -rf "$SB"
fi
if [ -f "$ROOT/bin/porthelper.jar" ]; then
	echo "    /bin/porthelper.jar installed (keep-awake + keyguard helper)"
else
	echo "    WARNING: could not build porthelper.jar (java/smali/zip missing); the screen will time out" >&2
fi

# ---------------------------------------------------------------------------
# Android boot stage: the flavor's init binary plus its init.rc, patched for the
# 3DS (mounts removed, fb symlink, props), from out/$ADIR (build-cm7-source.sh
# or build-cm6-source.sh writes it).  If they are not there the script fails;
# set ALLOW_NO_ANDROID=1 to build an initramfs without Android anyway.
# ---------------------------------------------------------------------------
AD="$PORT/../out/$ADIR"
if [ -x "$AD/init" ] && [ -f "$AD/init.rc" ]; then
	install -m 755 "$AD/init" "$ROOT/bin/android-init"
	install -m 644 "$AD/init.rc" "$ROOT/init.rc"
	# Bring-up service tweaks:
	#   * servicemanager: drop 'critical' (its crash-loop made init "reboot
	#     into recovery") and run it as root (as 'system' it was not becoming
	#     the binder context manager);
	#   * media: run as root too, so logwrap can log and to rule out a uid
	#     problem (AudioFlinger never got published, stalling system_server).
	python3 "$PORT/initramfs/patch-init-rc.py" "$ROOT/init.rc"
	# The 3DS CM7 boot stage.
	#
	# The screen is kept on by `svc power stayon true` further down (the
	# battery shim reports AC online); the notification shade is left as the
	# normal, working CM7 behaviour.
	# The Dalvik heap is already set in init.rc/default.prop by the flavor build.
	# Bring-up: wrap zygote/servicemanager/media in /bin/logwrap so their exit
	# status, signal and stderr are not swallowed by init.
	sed -i 's|^service zygote /system/bin/app_process |service zygote /bin/logwrap /system/bin/app_process |' "$ROOT/init.rc"
	grep -q "^service zygote /bin/logwrap " "$ROOT/init.rc" && echo "    init.rc: zygote wrapped in logwrap"
	sed -i 's|^service servicemanager /system/bin/servicemanager|service servicemanager /bin/logwrap /system/bin/servicemanager|' "$ROOT/init.rc"
	grep -q "^service servicemanager /bin/logwrap " "$ROOT/init.rc" && echo "    init.rc: servicemanager wrapped in logwrap"
	sed -i 's|^service media /system/bin/mediaserver|service media /bin/logwrap /system/bin/mediaserver|' "$ROOT/init.rc"
	# vold -> fakevold: the card is mounted by this init, not by vold (see
	# port/userland/storage/fakevold.c)
	sed -i 's|^service vold /system/bin/vold|service vold /bin/fakevold|' "$ROOT/init.rc"
	grep -q "^service vold /bin/fakevold" "$ROOT/init.rc" && echo "    init.rc: vold -> /bin/fakevold"
	# TODO(cm9): ICS MountService also sends `cryptfs cryptocomplete`; the 2.3
	# fakevold answers plain 200 there, which a CRYPT_KEEPER caller parses as
	# ENCRYPTION_STATE_ERROR_UNKNOWN.  That does not block boot, so keep the
	# CM7 protocol; check android-log.txt for that message before adding a new
	# reply.
	grep -q "^service media /bin/logwrap " "$ROOT/init.rc" && echo "    init.rc: media wrapped in logwrap"
	# Media scanner: Android indexes the card only when MountService
	# broadcasts ACTION_MEDIA_MOUNTED, and that broadcast comes from vold's
	# "volume state change" event.  The card is mounted by the bring-up init
	# before Android starts, so vold (fakevold) only reports it in "volume
	# list": MountService stores the state and sends no broadcast, and one
	# sent that early would be refused anyway ("Attempt to launch receivers
	# of broadcast intent ... before boot completion",
	# ActivityManagerService.verifyBroadcastLocked).  The external media
	# database stayed empty, so the Music app had no library and the Gallery
	# showed nothing although /mnt/sdcard was mounted and writable.  Ask for
	# the scan once the framework reports boot completion (init answers the
	# property trigger itself; a getprop poll from the bring-up init does not
	# see the property area, so it cannot do this).
	# Also in build-cm7-source.sh, so a boot stage built from scratch has it.
	# The service name must be alphanumeric/underscore only: init's
	# parse_service() rejects a hyphen ("invalid service name") and skips the
	# whole line.  Keep it short too, so "init.svc.<name>" fits PROP_NAME_MAX
	# and the service state is visible.
	if ! grep -q "media_mounted" "$ROOT/init.rc"; then
		cat "$PORT/initramfs/init.rc/media_mounted" >> "$ROOT/init.rc"
		echo "    init.rc: media_mounted after boot completes"
	fi
	# ---------------------------------------------------------------------
	# N3DS_CM7_DHCP_PROPERTY_PUBLISHER is intentionally kept for cm9: ICS
	# 4.0.4's DhcpStateMachine still calls NetworkUtils.runDhcp() ->
	# libnetutils dhcp_do_request(), which waits for dhcp.<iface>.result and
	# the same lease properties; netd does not replace that contract.  The
	# staged cm9 init.rc emits the exact dhcpcd_wlan0 service line this
	# wrapper rewrites (class late_start).
	# ---------------------------------------------------------------------
	#
	# CM7 does not run dhcpcd the way it is documented to be run.  The
	# framework does not fork it: WifiStateTracker calls
	# NetworkUtils.runDhcp() -> system/core/libnetutils/dhcp_utils.c
	# dhcp_do_request(), which does
	#
	#   property_set("ctl.start", "dhcpcd_wlan0:wlan0");
	#   wait_for_property("dhcpcd_wlan0", "running", 10);   <-- step 1
	#   wait_for_property("dhcp.wlan0.result", NULL, 30);   <-- step 2
	#   ... then reads dhcp.wlan0.{ipaddress,mask,gateway,dns1,dns2,server,
	#   leasetime} and requires result == "ok".
	#
	# Nothing in the system publishes those properties here.  The stock
	# publisher is the dhcpcd hook /system/etc/dhcpcd/dhcpcd-hooks/
	# 95-configured ("setprop dhcp.${interface}.result ok"), and dhcpcd does
	# run it ("executing `...dhcpcd-run-hooks', reason BOUND" right after
	# the lease).  It cannot work reliably, because
	# external/dhcpcd/dhcpcd.c:649 calls switchUser() as the *first* statement
	# of main():
	#
	#   setgroups({AID_INET=3003, AID_SHELL=2000});
	#   setgid(AID_DHCP); setuid(AID_DHCP);            /* uid 1014 */
	#
	# and init's property ACL (system/core/init/property_service.c:77) allows
	# the "dhcp." prefix only to AID_SYSTEM (1000) or AID_ROOT -- the check is
	# on the peer's uid *and* its single primary gid, and dhcpcd's primary gid
	# is 1014 while its supplementary groups are 3003/2000.  So the hook's
	# setprops are refused (but see the property_perms note below).
	#
	# Without a root publisher the log reads:
	#
	#   dhcpcd: offered 192.168.1.100 from 192.168.1.1
	#   dhcpcd: acknowledged 192.168.1.100 from 192.168.1.1
	#   dhcpcd: leased 192.168.1.100 for 86400 seconds
	#   dhcpcd: adding IP address 192.168.1.100/24
	#   WifiStateTracker: DHCP request failed: Timed out waiting for DHCP to finish
	#
	# -- DHCP works, the interface is configured, and the framework never
	# hears about it, so it disconnects the Wi-Fi it just authenticated.
	#
	# Fix: run dhcpcd as before (it keeps CAP_NET_ADMIN/NET_RAW after
	# switchUser() and configures the interface itself), but publish the
	# properties ourselves from a *root* context, which init's ACL always
	# allows (check_perms() returns 1 immediately for uid 0).  The hook we
	# install (-c) runs as dhcpcd's uid and only records the lease into a
	# file; the service wrapper waits for that file -- or, if the file never
	# arrives, for dhcpcd to have configured the interface -- and does the
	# setprops.  The wrapper also sets "dhcpcd_wlan0=running" so step 1 does
	# not depend on anything setting a property of that bare name, and it
	# skips the stock 95-configured hook so a *stopped* client cannot set
	# result=failed underneath a request that is still waiting for "ok".
	#
	# (init's property_perms table does also list {"dhcp.", AID_DHCP, 0}, so
	# some of the hook's setprops do land: a stopping client's stock hook can
	# still publish result=failed.  Publishing from root is about ordering and
	# ownership as much as the ACL: one publisher, one writer, no race with a
	# dying client.)
	#
	# (Octoblimp's port solves the same problem the same way for the same
	# framework generation: scripts/android_udhcpc.sh + a "service dhcpcd" in
	# its init.rc that translate a busybox udhcpc lease into dhcp.<iface>.*
	# with setprop.)
	install -m 755 "$PORT/initramfs/bin/dhcpcd-hook.sh" "$ROOT/bin/dhcpcd-hook.sh"

	install -m 755 "$PORT/initramfs/bin/dhcpcd_wlan0.sh" "$ROOT/bin/dhcpcd_wlan0.sh"

	sed -i 's|^service dhcpcd_wlan0 /system/bin/dhcpcd |service dhcpcd_wlan0 /bin/dhcpcd_wlan0.sh # was: /system/bin/dhcpcd |' "$ROOT/init.rc"
	if grep -q "^service dhcpcd_wlan0 /bin/dhcpcd_wlan0.sh" "$ROOT/init.rc"; then
		echo "    init.rc: dhcpcd_wlan0 -> /bin/dhcpcd_wlan0.sh (property publisher)"
	fi
	# Froyo (CM6) names the service plain "dhcpcd" (dhcp_utils.c starts
	# "dhcpcd:wlan0" and waits for init.svc.dhcpcd == running).
	sed -i 's|^service dhcpcd /system/bin/dhcpcd |service dhcpcd /bin/dhcpcd_wlan0.sh # was: /system/bin/dhcpcd |' "$ROOT/init.rc"
	if grep -q "^service dhcpcd /bin/dhcpcd_wlan0.sh" "$ROOT/init.rc"; then
		echo "    init.rc: dhcpcd -> /bin/dhcpcd_wlan0.sh (property publisher)"
	fi
	# TODO(cm9): no memguard for ICS (CM6's userspace oom_adj FIFO / LMK is a
	# 2.3-era path; ICS relies on the kernel lowmemorykiller driver).  Watch
	# CYANO3DS/android-log.txt for repeated system_server/launcher OOM kills on
	# 217 MB before porting it; the CM7/CM6 behaviour is left unchanged.
	if [ "$ANDROID_FLAVOR" = cm6 ]; then
		install -m 755 "$PORT/initramfs/bin/memguard" "$ROOT/bin/memguard"
		# No modem: the radio interface layer daemon is declared but never
		# started (init's "disabled" flag), the same way init.rc ships services
		# that are only started on demand.
		awk '{print} /^service ril-daemon/{print "    disabled"}' \
			"$ROOT/init.rc" > "$ROOT/init.rc.new" && mv "$ROOT/init.rc.new" "$ROOT/init.rc"
		# The rootfs lives in RAM for good.  Bench tools that only diagnostic
		# boots ever ran cost ~5 MB of the 128 MB, so the Froyo image drops them
		# (tscal stays: the touch calibration is the same on both flavors).
		for T in pcmtest inputtest tsdump tsmark rt hbfb trace androidtest; do
			rm -f "$ROOT/bin/$T"
		done
		cat "$PORT/initramfs/init.rc/memguard" >> "$ROOT/init.rc"
		echo "    memguard: zram swap + oom_adj relay + low-memory killer (init.rc service)"
	fi
	install -m 644 "$AD/default.prop" "$ROOT/default.prop"
	# ro.secure=0 (the SDK/emulator default) makes every background ANR pop an
	# AppNotRespondingDialog.  That window carries FLAG_SYSTEM_ERROR, and Android's
	# WindowManagerService.findTargetWindow() drops *all* pointer events that do
	# not land on an error window while one exists ("No window to dispatch
	# pointer action").  On this slow single core the com.android.mms broadcast
	# receiver ANRs every boot, so the dialog was swallowing every touch.  A
	# secure build kills the background app instead of showing the dialog, which
	# keeps input alive.  "ro.*" can only be set once, so replace the line, do
	# not append a duplicate.
	sed -i 's/^ro\.secure=.*/ro.secure=1/' "$ROOT/default.prop"
	# Turn the SDK/emulator debug build flags off.  ro.debuggable=1 makes every
	# app process start a JDWP debugger thread and enables extra runtime
	# bookkeeping; on a single 804 MHz core that is pure overhead.  adb and the
	# mock-location provider are likewise useless here.  (ro.secure=1 above is
	# what keeps the background-ANR dialog away; do not touch it.)
	sed -i 's/^ro\.debuggable=.*/ro.debuggable=0/' "$ROOT/default.prop"
	sed -i 's/^ro\.allow\.mock\.location=.*/ro.allow.mock.location=0/' "$ROOT/default.prop"
	sed -i 's/^persist\.service\.adb\.enable=.*/persist.service.adb.enable=0/' "$ROOT/default.prop"
	# default.prop may already carry a smaller dalvik.vm.heapsize; a later
	# duplicate line does NOT take effect, so replace the line outright.  A
	# large heap keeps zygote from GC-ing - and therefore allocating the
	# mark stack - during its framework bootstrap.
	# cm9 is the exception: build-cm9-source.sh stages the ICS-safe 48m/32m
	# values (init.rc/default.prop and build.prop agree); overwriting them with
	# the CM7 64m heaps would waste RAM on a 217 MB device.
	if [ "$ANDROID_FLAVOR" = cm9 ]; then
		echo "    default.prop: kept the cm9-staged dalvik.vm.heapsize/heapgrowthlimit (48m/32m)"
	else
		sed -i 's/^dalvik\.vm\.heapsize=.*/dalvik.vm.heapsize=64m/' "$ROOT/default.prop"
		sed -i 's/^dalvik\.vm\.heapgrowthlimit=.*/dalvik.vm.heapgrowthlimit=64m/' "$ROOT/default.prop"
	fi
	grep -n 'heapsize\|heapgrowth\|heapstart' "$ROOT/default.prop" | sed 's/^/    default.prop: /'
	grep -n 'ro.secure\|ro.debuggable\|allow.mock\|adb.enable' "$ROOT/default.prop" | sed 's/^/    default.prop: /'
	# No boot animation: bootanimation software-renders the logo shine on the
	# one 268 MHz core while system_server is still starting, and keeps its
	# textures in RAM.  SurfaceFlinger reads this before starting it.
	grep -q '^debug\.sf\.nobootanimation=' "$ROOT/default.prop" || \
		printf '\ndebug.sf.nobootanimation=1\n' >> "$ROOT/default.prop"
	: > "$ROOT/init.nintendo3ds.rc"
	echo "    Android boot stage: /init.rc, /default.prop, /bin/android-init"
elif [ "${ALLOW_NO_ANDROID:-0}" = 1 ]; then
	echo "    WARNING: no Android boot stage ($AD missing); ALLOW_NO_ANDROID=1 set, building a bring-up-only initramfs" >&2
else
	echo "mkinitramfs.sh: no Android boot stage at $AD." >&2
	echo "                Build CM7 first: bash port/scripts/cm7-rootless.sh package" >&2
	echo "                (or set ALLOW_NO_ANDROID=1 for a bring-up-only initramfs)." >&2
	exit 1
fi

# ---------------------------------------------------------------------------
say "/init"
# ---------------------------------------------------------------------------
install -m 755 "$PORT/initramfs/init.sh.in" "$ROOT/init"

# /init is a tracked template (port/initramfs/init.sh.in), not a heredoc, so
# the boot-time shell variables stay literal at build time.  The userspace
# version and the /data restore archive name are baked in as
# @@ANDROID_NAME@@ / @@DATATAR@@ placeholders and always rewritten for the
# selected flavor.  The other scripts/files packed here are tracked under
# port/initramfs/ as well (bin/, etc/, init.rc/).
sed -i \
	-e "s/@@ANDROID_NAME@@/$ANDROID_NAME/g" \
	-e "s/@@DATATAR@@/$DATATAR/g" \
	"$ROOT/init"
if [ "$ANDROID_FLAVOR" = "cm9" ]; then
	# ICS 4.0.4's init.rc exports a different boot classpath from 2.3's:
	# core, core-junit, bouncycastle, ext, framework, android.policy,
	# services, apache-xml and filterfw (system/core/rootdir/init.rc:25).
	# The generated /init hardcodes the Froyo BCP for the root pre-dexopt and
	# the PortHelper/svc helper VMs; app_process refuses to start a VM whose
	# BCP does not match the framework jars, so rewrite all three sites.
	sed -i 's|/system/framework/core.jar:/system/framework/ext.jar:/system/framework/framework.jar:/system/framework/android.policy.jar:/system/framework/services.jar|/system/framework/core.jar:/system/framework/core-junit.jar:/system/framework/bouncycastle.jar:/system/framework/ext.jar:/system/framework/framework.jar:/system/framework/android.policy.jar:/system/framework/services.jar:/system/framework/apache-xml.jar:/system/framework/filterfw.jar|g' "$ROOT/init"
	echo "    /init: ICS boot classpath (9 jars) for dexopt + helper VMs"
elif [ "$ANDROID_FLAVOR" != "froyo" ] && [ "$ANDROID_FLAVOR" != "cm6" ]; then
	# Gingerbread's boot classpath also carries bouncycastle.jar and
	# core-junit.jar.  The generated /init hardcodes the Froyo boot classpath
	# pre-dexopt and for the `svc`/app_process helpers; app_process refuses to
	# start the VM if the BCP does not match the jars the framework was built
	# against, so rewrite it.
	sed -i 's|/system/framework/core.jar:/system/framework/ext.jar:/system/framework/framework.jar:/system/framework/android.policy.jar:/system/framework/services.jar|/system/framework/core.jar:/system/framework/bouncycastle.jar:/system/framework/ext.jar:/system/framework/framework.jar:/system/framework/android.policy.jar:/system/framework/services.jar:/system/framework/core-junit.jar|g' "$ROOT/init"
fi

# ---------------------------------------------------------------------------
say "packing"
# ---------------------------------------------------------------------------
# The initramfs is the rootfs, so every byte stays in RAM for the whole
# boot (~90 KB per unstripped static helper on a 128 MB console).
for f in "$ROOT"/bin/*; do
	[ -f "$f" ] && [ ! -L "$f" ] || continue
	file "$f" | grep -q 'ELF.*not stripped' || continue
	arm-linux-gnueabi-strip --strip-unneeded "$f" 2>/dev/null || true
done
( cd "$ROOT" && find . -print0 | cpio --null -o --format=newc 2>/dev/null | gzip -9 ) \
	> "$OUT/initramfs.cpio.gz"
ls -l "$OUT/initramfs.cpio.gz" | awk '{print "   ", $5, "bytes", $9}'

# ---------------------------------------------------------------------------
say "checking the busybox applets the init script uses"
# Only a handful of applets are compiled into the static busybox; using one that
# is not there fails *silently* at runtime on the console (see the find/-name
# episode).  Fail the build instead.
NEEDED="$INIT_APPLETS"
APPLET_LIST=/tmp/busybox-applets-$$
# The busybox is armel: on an x86 host it only runs under qemu-user (the
# qemu-user-static package in BUILD.md step 0).  Without this, --list fails
# silently and every applet looks missing.
BB_RUN=("$BB")
if ! "$BB" --list >/dev/null 2>&1; then
	command -v qemu-arm-static >/dev/null || {
		echo "FATAL: cannot run $BB on this host and qemu-arm-static is not installed" >&2
		exit 1; }
	BB_RUN=(qemu-arm-static "$BB")
fi
"${BB_RUN[@]}" --list > "$APPLET_LIST" 2>/dev/null || true
for a in $NEEDED; do
	# NOTE: do *not* pipe --list into `grep -q`: with pipefail, grep's early
	# exit closes the pipe, busybox --list dies of SIGPIPE and the pipeline
	# reports failure (141) even though the applet is present.  Collect the
	# list first, then grep the file.
	grep -qx "$a" "$APPLET_LIST" || {
		echo "FATAL: busybox has no '$a' applet (init uses it)" >&2
		rm -f "$APPLET_LIST"
		exit 1; }
done
rm -f "$APPLET_LIST"
echo "    all $(echo $NEEDED | wc -w) applets present"

# ---------------------------------------------------------------------------
say "verifying the packed artefact"
# ---------------------------------------------------------------------------
# /init must be a regular script file, not a symlink to busybox: writing
# through a symlink packs busybox's init applet instead of this script.
V="$(mktemp -d)"
trap 'rm -rf "$ROOT" "$V"' EXIT
( cd "$V" && gzip -dc "$OUT/initramfs.cpio.gz" | cpio -idm 2>/dev/null )

[ -f "$V/init" ] || { echo "FAIL: /init is missing from the image" >&2; exit 1; }
[ -L "$V/init" ] && { echo "FAIL: /init is a symlink, not our script" >&2; exit 1; }
[ -x "$V/init" ] || { echo "FAIL: /init is not executable" >&2; exit 1; }
head -1 "$V/init" | grep -q '^#!/bin/sh' || {
	echo "FAIL: /init has the wrong interpreter: $(head -1 "$V/init")" >&2; exit 1; }
grep -q "bring-up init (PID 1)" "$V/init" || {
	echo "FAIL: /init is not the port's script" >&2; exit 1; }
grep -q "fbsay running" "$V/init" || {
	echo "FAIL: /init is truncated" >&2; exit 1; }
file "$V/bin/busybox" | grep -q "ELF" || {
	echo "FAIL: /bin/busybox is not an ELF (did a redirect follow the symlink?)" >&2
	exit 1; }
[ -x "$V/bin/fbsay" ] && [ -x "$V/bin/fbtest" ] || {
	echo "FAIL: test tools missing" >&2; exit 1; }

echo "    /init is a real $(stat -c%s "$V/init") byte script, busybox is an ELF, tools present"
sz=$(stat -c%s "$OUT/initramfs.cpio.gz")
[ "$sz" -gt 8388608 ] && echo "WARNING: larger than the loader's 8 MiB window" >&2
echo "==> ok"

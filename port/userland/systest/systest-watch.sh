#!/bin/sh
# systest-watch - boot-time self test for SysTest.apk.
#
# Why a card script and not `am start` by hand: on a CM6 (old 3DS) boot the
# console shell is unreachable (the port's /dev/console is tty0/fbcon, the
# 3Beans console port mirrors the UART, so conwrite/conread get nothing), and
# the touchscreen needs a 5-tap calibration before any tap maps to the right
# place.  The one channel that always works is the card, and the initramfs
# already runs /bin/glwatch on every boot.
#
# Install:
#   CYANO3DS/glwatch.sh   = this file        (glwatch execs it when present)
#   CYANO3DS/glprobe      = "PKG=com.cyano3ds.systest\nACT=.SysTest"
#   CYANO3DS/SysTest.apk  = the app          (installed to /system/app at boot)
#
# Then boot and touch nothing.  ~1 min after BOOT-OK the app is started, it
# walks its ten pages by itself (it sees /sdcard/systest.auto) and this script
# copies the report to CYANO3DS/systest-app.txt.
#
# Remove CYANO3DS/glprobe to make ordinary boots inert again.

D=/mnt/sd/CYANO3DS
OUT="$D/systest-app.txt"
PKG=com.cyano3ds.systest
ACT=.SysTest
SETTLE=8
BOOTWAIT=400
RUNWAIT=60

[ -f "$D/glprobe" ] || exit 0
while read -r l; do
	case "$l" in
	PKG=*)    PKG=${l#PKG=} ;;
	ACT=*)    ACT=${l#ACT=} ;;
	SETTLE=*) SETTLE=${l#SETTLE=} ;;
	esac
done < "$D/glprobe" 2>/dev/null

up() { cut -d' ' -f1 /proc/uptime 2>/dev/null; }
say() { echo "$*" >> "$OUT"; sync; }

: > "$OUT"
say "===== systest-watch start uptime=$(up) ====="
say "pkg=$PKG act=$ACT settle=$SETTLE"
say "--- apk(s) on the card ---"
ls -l "$D"/*.apk "$D"/*.APK 2>/dev/null >> "$OUT"
say "--- installed copy ---"
ls -l /system/app/SysTest.apk >> "$OUT" 2>&1

i=0
while [ "$i" -lt "$BOOTWAIT" ] && [ ! -f "$D/BOOT-OK.txt" ]; do
	sleep 2
	i=$((i + 2))
done
say "BOOT-OK after ${i}s (marker present: $([ -f "$D/BOOT-OK.txt" ] && echo yes || echo no))"
sleep "$SETTLE"

# The app pages itself when this file exists (see SysTest.onCreate).
: > /sdcard/systest.auto 2>/dev/null || : > /mnt/sdcard/systest.auto 2>/dev/null
rm -f /sdcard/systest.log

export LD_LIBRARY_PATH=/vendor/lib:/system/lib ANDROID_ROOT=/system \
	ANDROID_DATA=/data ANDROID_CACHE=/data
export BOOTCLASSPATH=/system/framework/core.jar:/system/framework/bouncycastle.jar:/system/framework/ext.jar:/system/framework/framework.jar:/system/framework/android.policy.jar:/system/framework/services.jar:/system/framework/core-junit.jar
export PATH=/system/bin:/system/xbin

say "--- am start ---"
( /system/bin/am start -n "$PKG/$ACT" > /data/am.txt 2>&1 ) &
sleep 15
cat /data/am.txt >> "$OUT" 2>&1
say "pid after start: $(pidof "$PKG" 2>/dev/null)"

sleep "$RUNWAIT"
say "pid after run: $(pidof "$PKG" 2>/dev/null)"
say "--- logcat SYSTEST ---"
logcat -d -s SYSTEST >> "$OUT" 2>&1
say "--- /sdcard/systest.log ---"
cat /sdcard/systest.log >> "$OUT" 2>&1
rm -f /sdcard/systest.auto
sync
say "===== systest-watch done uptime=$(up) ====="

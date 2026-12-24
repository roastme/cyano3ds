#!/bin/bash
# build-kernel.sh - configure and build the Cyano3DS (CM7.2) capable 3DS kernel
#
# Usage: build-kernel.sh [kernel-tree] [dist-dir]
#        defaults: $HOME/p3ds/src/linux-5.11.22  <repo>/out
#
# Produces (in dist/):
#   zImage                    - Linux kernel, loaded by firm_linux_loader
#   nintendo3ds_ktr.dtb       - device tree for New 3DS / New 3DS XL / New 2DS XL
#   nintendo3ds_ctr.dtb       - device tree for the Old 3DS / Old 3DS XL / 2DS
#
# Requires: arm-linux-gnueabi-gcc (armel, matches linux-3ds' own CI toolchain)

set -euo pipefail

PORT="$(cd "$(dirname "$0")/.." && pwd)"
REPO="$(cd "$PORT/.." && pwd)"
KD="${1:-${KD:-$HOME/p3ds/src/linux-5.11.22}}"
OUT="${2:-${OUT:-$REPO/out}}"
DEF=nintendo3ds_android_defconfig

# Hard guard: never build the quarantined 5.11.0-rc1 tree by mistake.
[ -f "$KD/Makefile" ] || { echo "error: no kernel tree at $KD" >&2; exit 1; }
base="$(awk '/^VERSION *=/ {v=$3} /^PATCHLEVEL *=/ {p=$3} /^SUBLEVEL *=/ {s=$3} /^EXTRAVERSION *=/ {e=$3} END {print v "." p "." s e}' "$KD/Makefile")"
if [ "$base" != "5.11.22" ]; then
	echo "error: kernel tree $KD is $base, expected 5.11.22" >&2
	echo "       start from a vanilla linux-5.11.22 tree and run" >&2
	echo "       port/scripts/apply-linux3ds-delta.sh \"$KD\" first" >&2
	exit 1
fi
echo "==> kernel base $base in $KD"

# Resolve OUT to an absolute path before cd'ing into the kernel tree; a
# relative OUT ("out") would otherwise resolve inside $KD, not the caller.
mkdir -p "$OUT"
OUT="$(cd "$OUT" && pwd)"

export ARCH=arm
export CROSS_COMPILE=arm-linux-gnueabi-

# Keep the compiled-in kernel identity neutral.  Settings > About phone >
# Kernel version shows /proc/version, which otherwise embeds the build host's
# user@hostname.  Override with KBUILD_BUILD_USER / KBUILD_BUILD_HOST.
export KBUILD_BUILD_USER="${KBUILD_BUILD_USER:-builder}"
export KBUILD_BUILD_HOST="${KBUILD_BUILD_HOST:-3ds}"

cd "$KD"

# ---------------------------------------------------------------------------
# The committed defconfig is the source of truth.  Copy it into the kernel
# tree; never copy a generated one back over the tracked file.
# ---------------------------------------------------------------------------
PORT_DEF="$PORT/kernel/configs/$DEF"
if [ -f "$PORT_DEF" ]; then
	cp "$PORT_DEF" "arch/arm/configs/$DEF"
	echo "==> using committed $PORT_DEF"
elif [ ! -f "arch/arm/configs/$DEF" ]; then
	# No committed defconfig: derive one from linux-3ds' nintendo3ds_defconfig.
	# The result goes to $OUT; review it and commit it under port/kernel/configs/.
	echo "==> generating arch/arm/configs/$DEF (no committed defconfig found)"
	make nintendo3ds_defconfig >/dev/null

	# Android userspace interfaces
	scripts/config --enable  STAGING
	scripts/config --enable  ANDROID_LEGACY_DRIVERS
	scripts/config --enable  ANDROID_ASHMEM
	scripts/config --enable  ANDROID
	scripts/config --enable  ANDROID_BINDER_IPC
	scripts/config --disable ANDROID_BINDERFS
	scripts/config --set-str ANDROID_BINDER_DEVICES binder
	scripts/config --enable  ANDROID_LOGGER
	scripts/config --enable  KUSER_HELPERS

	# display
	scripts/config --enable  FB
	scripts/config --enable  FRAMEBUFFER_CONSOLE
	scripts/config --enable  FB_CFB_FILLRECT
	scripts/config --enable  FB_CFB_COPYAREA
	scripts/config --enable  FB_CFB_IMAGEBLIT
	scripts/config --enable  CTR_LCD_FB

	# New 3DS ARM11 clock + cpufreq (the TWD timer is clocked from CPU/2)
	scripts/config --enable  COMMON_CLK
	scripts/config --enable  CTR_CPUFREQ

	# New 3DS gyroscope (ITG-1010, IIO) and the MCU accelerometer
	scripts/config --enable  IIO
	scripts/config --enable  CTR_GYRO

	make olddefconfig >/dev/null
	make savedefconfig >/dev/null
	cp defconfig "arch/arm/configs/$DEF"
	mkdir -p "$OUT"
	cp defconfig "$OUT/$DEF.generated"
	echo "==> generated $OUT/$DEF.generated"
	echo "    review it, then: cp $OUT/$DEF.generated $PORT_DEF"
fi

# ---------------------------------------------------------------------------
# Build
# ---------------------------------------------------------------------------
echo "==> make $DEF"
make "$DEF" >/dev/null

# Keep the port's own options enabled even when an older generated defconfig is
# already on disk (the defconfig is only generated once, above).
# Display and clock options.  CTR_LCD_FB depends on FB, and a defconfig
# without these lines silently drops the LCD driver, so they are enforced
# here too.
scripts/config --enable  FB                   \
	       --enable  FRAMEBUFFER_CONSOLE  \
	       --enable  FB_CFB_FILLRECT      \
	       --enable  FB_CFB_COPYAREA      \
	       --enable  FB_CFB_IMAGEBLIT     \
	       --enable  COMMON_CLK           \
	       --enable  ANDROID_LEGACY_DRIVERS \
	       --enable  STAGING
scripts/config --enable  ANDROID_ASHMEM       \
	       --enable  ANDROID_LOGGER       \
	       --enable  ANDROID_ALARM_DEV    \
	       --enable  ANDROID_FB_WAIT      \
	       --enable  PM_WAKELOCKS         \
	       --enable  ANDROID             \
	       --enable  ANDROID_BINDER_IPC  \
	       --disable ANDROID_BINDERFS    \
	       --set-str ANDROID_BINDER_DEVICES binder \
	       --enable  CTR_LCD_FB          \
	       --enable  CTR_BACKLIGHT       \
	       --enable  CTR_CPUFREQ         \
	       --enable  CTR_EXTRAPAD        \
	       --enable  IIO                 \
	       --enable  CTR_GYRO            \
	       --enable  CTR_SND             \
	       --enable  CTR_LID             \
	       --enable  CTR_CAM             \
	       --enable  SUSPEND             \
	       --enable  HOTPLUG_CPU         \
	       --set-val NR_CPUS 4           \
	       --enable  SOUND               \
	       --enable  SND                 \
	       --enable  SND_PCM             \
	       --enable  KUSER_HELPERS       \
	       --enable  NETDEVICES          \
	       --enable  WLAN                \
	       --enable  WLAN_VENDOR_ATH     \
	       --enable  CFG80211            \
	       --enable  CFG80211_WEXT       \
	       --enable  ATH6K_LEGACY        \
	       --disable FW_LOADER_USER_HELPER
# Bring-up: the 3DS WiFi (Atheros AR6014G) is an SDIO card on the second
# controller (ctr_sdhc).  The Octoblimp port drives it with the pre-mainline
# staging ath6k driver (CONFIG_ATH6K_LEGACY), which still speaks the AR6002
# "hw2" protocol that mainline ath6kl dropped.  It is built in so it probes at
# boot (fwmode defaults to 1 = STA) and boots the AR6014 from Nintendo's four
# NWM blobs in the initramfs.  Mainline ath6kl must stay OFF: both drivers
# claim the same SDIO ids and the `wlan%d` interface.  See
# port/scripts/fix-wifi-octoblimp.py.
scripts/config --disable ATH6KL            \
	       --disable ATH6KL_SDIO
# Full preemption: with PREEMPT_VOLUNTARY a long kernel busy-wait (e.g. a
# udelay() loop) is never preempted and starves other tasks while timers
# keep firing. With PREEMPT the timer IRQ preempts it, degrading a stall
# to a slowdown.
scripts/config --enable  PREEMPT              \
	       --disable PREEMPT_VOLUNTARY
# The hung-task detector stays on so a wedged task is named in the log
# even though SMP now gives us the softlockup detector as well.
scripts/config --enable  DETECT_HUNG_TASK          \
	       --set-val DEFAULT_HUNG_TASK_TIMEOUT 20
# Lock debugging, off by default.  A hard freeze with *no* report at all (no
# hung-task, no softlockup, every SD writer stopped at once) is what lockdep
# catches: pxi_txrx() in ctr_pxi.c sleeping under the block layer's
# rcu_read_lock is one (fixed by fix-pxi-notify-defer.py).  These options make
# the 3DS boot ~3-4x slower (about 10 minutes to the launcher), so enable them
# only when hunting a kernel bug.
#scripts/config --enable  DEBUG_KERNEL          \
#	       --enable  LOCKDEP               \
#	       --enable  PROVE_LOCKING         \
#	       --enable  DEBUG_LOCK_ALLOC      \
#	       --enable  DEBUG_SPINLOCK        \
#	       --enable  DEBUG_MUTEXES         \
#	       --enable  DEBUG_ATOMIC_SLEEP
# Keep the heavy options off by default (LOCKDEP=1 turns them on for a
# dedicated deadlock-hunting build): full lockdep slows the boot ~3-4x
# and can hide timing-dependent freezes.
if [ -n "${LOCKDEP:-}" ]; then
	echo "==> LOCKDEP diagnostic build (deadlock detection) - expect a slow boot"
	scripts/config --enable  DEBUG_KERNEL          \
		       --enable  LOCKDEP               \
		       --enable  PROVE_LOCKING         \
		       --enable  DEBUG_LOCK_ALLOC      \
		       --enable  DEBUG_SPINLOCK        \
		       --enable  DEBUG_MUTEXES         \
		       --enable  DEBUG_ATOMIC_SLEEP
elif [ -n "${LOCKDEBUG:-}" ]; then
	echo "==> LOCKDEBUG build (cheap lock/preempt checks, NO lockdep graph)"
	scripts/config --enable  DEBUG_KERNEL         \
		       --enable  DEBUG_SPINLOCK        \
		       --enable  DEBUG_MUTEXES         \
		       --enable  DEBUG_ATOMIC_SLEEP    \
		       --enable  DEBUG_PREEMPT         \
		       --enable  DEBUG_LIST
	# BUG_ON_DATA_CORRUPTION makes the list debug checks call BUG() (panic).
	# Keep it off so corruption is a WARN with a backtrace that the running
	# kmsgdump can write to the SD instead of a panic that kills every writer.
	scripts/config --disable BUG_ON_DATA_CORRUPTION
	scripts/config --disable PROVE_LOCKING         \
		       --disable DEBUG_LOCK_ALLOC      \
		       --disable LOCKDEP               \
		       --disable PROVE_RCU             \
		       --disable TRACE_IRQFLAGS
else
	scripts/config --disable PROVE_LOCKING         \
		       --disable DEBUG_LOCK_ALLOC      \
		       --disable DEBUG_SPINLOCK        \
		       --disable DEBUG_MUTEXES         \
		       --disable LOCKDEP
fi
# DEBUG_ATOMIC_SLEEP is cheap and reports EVERY "sleeping function called
# from invalid context" with a stack trace, whereas full lockdep printed only
# the first site (ctr_pxi.c:82) and then turned itself off.  Keep it on so the
# *next* such site can be found without hiding the freeze behind lockdep's
# slowdown.
scripts/config --enable DEBUG_KERNEL --enable DEBUG_ATOMIC_SLEEP
# Enabling DEBUG_KERNEL makes olddefconfig switch on the debug options that
# default to y under it; none of them is needed on the 268 MHz core, and
# DEBUG_PREEMPT/DEBUG_LIST cost CPU on every lock and list operation.  Only the
# LOCKDEBUG diagnostic build above wants them.
if [ -z "${LOCKDEBUG:-}${LOCKDEP:-}" ]; then
	scripts/config --disable DEBUG_PREEMPT --disable DEBUG_LIST
fi
# Android's init cannot even start without sockets: it opens the property
# service as a PF_UNIX socket ("Failed to open socket 'property_service':
# Function not implemented" = ENOSYS when CONFIG_UNIX is off) and listens for
# kernel uevents on a NETLINK socket.  linux-3ds' defconfig has CONFIG_NET off
# (it ships no network driver), which makes the socket syscalls return
# ENOSYS, so turn the protocol stacks on.  They are pure software; no driver is
# needed for init to get its sockets, and the framework and Wi-Fi need INET.
scripts/config --enable  NET                  \
	       --enable  UNIX                 \
	       --enable  INET                 \
	       --enable  PACKET
# KUSER_HELPERS is mandatory: Android's bionic implements its atomics by
# calling the kernel's kuser cmpxchg helper at 0xffff0fc0.
#
# Note: do NOT enable TLS_REG_EMUL.  It looks tempting ("TLS emulation") but it
# means "emulate the TLS *register* via the undefined-instruction trap" and
# selects switch_tls_none.  SMP builds use the stock TPIDRURO path
# (switch_tls_v6k, HWCAP_TLS advertised for the MPCore part) and do NOT
# mirror into the shared kuser slot at 0xffff0ff0 - hardware-TLS bionic
# (ARCH_ARM_HAVE_TLS_REGISTER in BoardConfig.mk) reads the register.  The
# legacy single-core mirror returns only with CYANO3DS_LEGACY_KUSER_TLS=1
# (see fix-tls-slot.py / apply-kernel-port.sh).
# ANDROID_BINDERFS must be OFF: mainline binder only creates the /dev/binder
# misc device when binderfs is disabled
# ("if (!IS_ENABLED(CONFIG_ANDROID_BINDERFS) && ...)" in drivers/android/binder.c).
# With binderfs enabled the only way in is mounting binderfs, but Android
# (API 10) opens "/dev/binder" literally, so binderfs must stay off.
make olddefconfig >/dev/null

echo "==> building kernel + device trees"
make -j"$(nproc)" zImage dtbs

# Verify the artifacts actually came from 5.11.22, not a stale rc1 vmlinux.
built="$(make -s kernelrelease)"
vline="$(strings vmlinux | grep -m1 '^Linux version ' || true)"
echo "==> resolved kernel version: $base; built kernelrelease: $built"
echo "==> $vline"
case "$built" in
5.11.22*) ;;
*)
	echo "error: kernelrelease '$built' is not 5.11.22 in $KD" >&2
	exit 1
	;;
esac
case "$vline" in
*"Linux version 5.11.22"*) ;;
*)
	echo "error: vmlinux does not report 'Linux version 5.11.22' in $KD" >&2
	exit 1
	;;
esac
case "$vline" in
*"5.11.0-rc1"*)
	echo "error: vmlinux still reports 5.11.0-rc1 in $KD; rebuild from vanilla 5.11.22" >&2
	exit 1
	;;
esac

mkdir -p "$OUT"
cp arch/arm/boot/zImage "$OUT/zImage"
cp arch/arm/boot/dts/nintendo3ds_ktr.dtb "$OUT/" 2>/dev/null || true
# Both trees are built; the Old 3DS (CM6) card needs the CTR one.
cp arch/arm/boot/dts/nintendo3ds_ctr.dtb "$OUT/" 2>/dev/null || true
cp ctr_lcd_fb_stamp 2>/dev/null || true

# Rollback DTBs: copies of the just-built trees with maxcpus=1 restored in
# /chosen/bootargs, for booting a pre-TLS-rebuild Android image (or a known
# good single-core baseline) without rebuilding the kernel.  The standard
# DTBs above carry whatever apply-kernel-port.sh selected (SMP by default).
if command -v fdtput >/dev/null 2>&1; then
	for t in ktr ctr; do
		src="$OUT/nintendo3ds_$t.dtb"
		dst="$OUT/nintendo3ds_$t-maxcpus1.dtb"
		[ -f "$src" ] || continue
		cp "$src" "$dst"
		fdtput -t s "$dst" /chosen bootargs \
			"maxcpus=1 fbcon=rotate:1 fbcon=font:VGA8x8 consoleblank=0" \
			2>/dev/null || rm -f "$dst"
	done
fi

echo
echo "==> artifacts in $OUT"
ls -l "$OUT"
echo
echo "check the Android pieces made it in:"
"${CROSS_COMPILE}objdump" -h arch/arm/boot/zImage >/dev/null 2>&1 || true
grep -c "CONFIG_ANDROID_ASHMEM=y" .config | sed 's/^/  CONFIG_ANDROID_ASHMEM=y : /'
grep -c "CONFIG_ANDROID_BINDER_IPC=y" .config | sed 's/^/  CONFIG_ANDROID_BINDER_IPC=y : /'
grep -c "CONFIG_PM_WAKELOCKS=y" .config | sed 's/^/  CONFIG_PM_WAKELOCKS=y : /'
grep -c "CONFIG_CTR_LCD_FB=y" .config | sed 's/^/  CONFIG_CTR_LCD_FB=y : /'
grep -c "CONFIG_NR_CPUS=4" .config | sed 's/^/  CONFIG_NR_CPUS=4 : /'
grep -c "CONFIG_HOTPLUG_CPU=y" .config | sed 's/^/  CONFIG_HOTPLUG_CPU=y : /'
grep -c "CONFIG_CTR_EXTRAPAD=y" .config | sed 's/^/  CONFIG_CTR_EXTRAPAD=y : /'
grep -c "CONFIG_CTR_GYRO=y" .config | sed 's/^/  CONFIG_CTR_GYRO=y : /'
grep -c "CONFIG_CTR_SND=y" .config | sed 's/^/  CONFIG_CTR_SND=y : /'
grep -c "CONFIG_CTR_LID=y" .config | sed 's/^/  CONFIG_CTR_LID=y : /'
grep -c "CONFIG_CTR_CAM=y" .config | sed 's/^/  CONFIG_CTR_CAM=y : /'
grep -c "CONFIG_SND_PCM=y" .config | sed 's/^/  CONFIG_SND_PCM=y : /'
grep -c "CONFIG_CFG80211=y" .config | sed 's/^/  CONFIG_CFG80211=y : /'
grep -c "CONFIG_CFG80211_WEXT=y" .config | sed 's/^/  CONFIG_CFG80211_WEXT=y : /'
grep -c "CONFIG_ATH6K_LEGACY=y" .config | sed 's/^/  CONFIG_ATH6K_LEGACY=y : /'
grep -c "CONFIG_CTR_SDHC=y" .config | sed 's/^/  CONFIG_CTR_SDHC=y : /'

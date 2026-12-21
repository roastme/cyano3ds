#!/bin/bash
# apply-kernel-port.sh - apply the Cyano3DS (CM7.2-on-Nintendo-3DS) kernel port
#
# Usage: apply-kernel-port.sh [kernel-tree]
#        (default kernel tree: $HOME/p3ds/src/linux-3ds)
#
# Everything this script touches lives in this repository under port/ and
# src/android-staging/ so that the port stays reviewable and re-appliable on a
# pristine linux-3ds checkout.
#
# What it does
#   1. vendors the Android ashmem driver into drivers/staging/android/ and
#      adapts it to the modern (6.x) shrinker API
#   2. installs the 3DS bottom-screen LCD driver (ctr_lcd_fb.c) and wires it
#      into drivers/platform/nintendo3ds/{Kconfig,Makefile}
#   3. replaces the bottom-screen display setup in the device tree and moves the
#      kernel console to the top screen
#
# It is idempotent: running it twice changes nothing.

set -euo pipefail

KD="${1:-$HOME/p3ds/src/linux-3ds}"
PORT="$(cd "$(dirname "$0")/.." && pwd)"   # <repo>/port
SRC="$PORT/../src"                          # <repo>/src (created below if missing)

say() { printf '\n==> %s\n' "$*"; }
die() { printf 'error: %s\n' "$*" >&2; exit 1; }

# Fresh clones have no src/ (it is gitignored); link the tracked android-staging
# pointer automatically instead of failing on the first `cd "$SRC"`.
if [ ! -e "$SRC/android-staging" ]; then
	mkdir -p "$SRC" || die "cannot create $SRC"
	ln -sfn ../port/android-staging "$SRC/android-staging" || \
		die "cannot link $SRC/android-staging"
	echo "note: linked $SRC/android-staging -> ../port/android-staging"
fi
SRC="$(cd "$SRC" && pwd)"

[ -f "$KD/Makefile" ] || die "no kernel tree at $KD"
# The linux-3ds platform port has to be in place before the overlay: on a
# vanilla tree it comes from apply-linux3ds-delta.sh.
[ -d "$KD/drivers/platform/nintendo3ds" ] ||
	die "$KD has no linux-3ds platform port (drivers/platform/nintendo3ds); run port/scripts/apply-linux3ds-delta.sh \"$KD\" first"
[ -d "$PORT/kernel" ] || die "unexpected layout, $PORT/kernel missing"

# ---------------------------------------------------------------------------
say "1/3  Android legacy drivers (ashmem)"
# ---------------------------------------------------------------------------
mkdir -p "$KD/drivers/staging/android"

install -m 644 "$SRC/android-staging/ashmem-v5.4.c" "$KD/drivers/staging/android/ashmem.c"
install -m 644 "$SRC/android-staging/ashmem.h"     "$KD/drivers/staging/android/ashmem.h"
install -m 644 "$SRC/android-staging/uapi-ashmem.h" "$KD/include/uapi/linux/ashmem.h"
install -m 644 "$PORT/kernel/drivers/staging/android/logger.c" "$KD/drivers/staging/android/logger.c"
install -m 644 "$PORT/kernel/drivers/staging/android/alarm-dev.c" "$KD/drivers/staging/android/alarm-dev.c"
install -m 644 "$PORT/kernel/drivers/staging/android/fb-wait.c" "$KD/drivers/staging/android/fb-wait.c"
install -m 644 "$PORT/kernel/drivers/staging/android/Kconfig"  "$KD/drivers/staging/android/Kconfig"
install -m 644 "$PORT/kernel/drivers/staging/android/Makefile" "$KD/drivers/staging/android/Makefile"

# Wire drivers/staging/android into the build (inside the "if STAGING" block).
python3 - "$KD" <<'PY'
import re, sys, pathlib
kd = pathlib.Path(sys.argv[1])

kc = kd / "drivers/staging/Kconfig"
s = kc.read_text()
if "staging/android/Kconfig" not in s:
    s = s.replace('if STAGING\n',
                  'if STAGING\n\nsource "drivers/staging/android/Kconfig"\n', 1)
    kc.write_text(s)
    print("    drivers/staging/Kconfig: added android/Kconfig")

mk = kd / "drivers/staging/Makefile"
s = mk.read_text()
if "android/" not in s:
    s += "\nobj-$(CONFIG_ANDROID_LEGACY_DRIVERS)\t+= android/\n"
    mk.write_text(s)
    print("    drivers/staging/Makefile: added android/")

# ashmem.c was written for 5.x.  The only interfaces that changed for us are
# the shrinker registration API (6.7+) and the fact that shrinker_alloc() needs
# <linux/shrinker.h>.  BSN is the two characters backslash-n, built without
# escape sequences on purpose.
p = kd / "drivers/staging/android/ashmem.c"
BSN = chr(92) + "n"
s = p.read_text()
mod_sh = (kd / "include/linux/shrinker.h").read_text()
if "shrinker_alloc" in mod_sh and "shrinker_alloc" not in s:
    s = re.sub(r"static struct shrinker ashmem_shrinker = \{.*?\};",
               "static struct shrinker *ashmem_shrinker;", s, flags=re.S)
    old = ("	ret = register_shrinker(&ashmem_shrinker);" + chr(10) +
           "	if (ret) {" + chr(10) +
           "		pr_err(\"failed to register shrinker!" + BSN + "\");" + chr(10) +
           "		goto out_demisc;" + chr(10) +
           "	}" + chr(10))
    new = ("	ashmem_shrinker = shrinker_alloc(0, \"ashmem\");" + chr(10) +
           "	if (!ashmem_shrinker) {" + chr(10) +
           "		pr_err(\"failed to allocate shrinker!" + BSN + "\");" + chr(10) +
           "		goto out_demisc;" + chr(10) +
           "	}" + chr(10) +
           "	ashmem_shrinker->scan_objects = ashmem_shrink_scan;" + chr(10) +
           "	ashmem_shrinker->count_objects = ashmem_shrink_count;" + chr(10) +
           "	ashmem_shrinker->seeks = DEFAULT_SEEKS * 4;" + chr(10) +
           "	shrinker_register(ashmem_shrinker);" + chr(10))
    assert old in s, "ashmem.c: shrinker registration block not found"
    s = s.replace(old, new)
    s = s.replace("&ashmem_shrinker", "ashmem_shrinker")
    p.write_text(s)
    print("    ashmem.c: adapted to the modern (6.7+) shrinker API")
else:
    print("    ashmem.c: kernel uses the classic shrinker API, unmodified")

if "#include <linux/shrinker.h>" not in s:
    s = s.replace("#include <linux/mutex.h>",
                  "#include <linux/mutex.h>" + chr(10) +
                  "#include <linux/shrinker.h>", 1)
    p.write_text(s)
PY

# ---------------------------------------------------------------------------
say "2/3  3DS bottom-screen LCD framebuffer driver"
# ---------------------------------------------------------------------------
install -m 644 "$PORT/kernel/drivers/platform/nintendo3ds/ctr_lcd_fb.c" \
	"$KD/drivers/platform/nintendo3ds/ctr_lcd_fb.c"

python3 - "$KD" <<'PY'
import sys, pathlib
kd = pathlib.Path(sys.argv[1])

kc = kd / "drivers/platform/nintendo3ds/Kconfig"
s = kc.read_text()
if "CTR_LCD_FB" not in s:
    entry = '''
config CTR_LCD_FB
	tristate "Nintendo 3DS bottom-screen LCD framebuffer"
	depends on FB
	select FB_CFB_FILLRECT
	select FB_CFB_COPYAREA
	select FB_CFB_IMAGEBLIT
	default y
	help
	  Framebuffer driver for the Nintendo 3DS bottom screen, used as the
	  Android display.  The 3DS LCD panel is wired portrait, so this driver
	  advertises a normal landscape 320x240 RGB565 framebuffer with two
	  buffers and performs the 90 degree transposition into VRAM on flip.

'''
    # must go inside "if NINTENDO3DS_PLATFORM_DEVICES"
    i = s.rindex("\nendif")
    s = s[:i] + entry + s[i:]
    kc.write_text(s)
    print("    drivers/platform/nintendo3ds/Kconfig: added CTR_LCD_FB")

mk = kd / "drivers/platform/nintendo3ds/Makefile"
s = mk.read_text()
if "CTR_LCD_FB" not in s:
    s += "\nobj-$(CONFIG_CTR_LCD_FB)\t+= ctr_lcd_fb.o\n"
    mk.write_text(s)
    print("    drivers/platform/nintendo3ds/Makefile: added ctr_lcd_fb.o")
PY

# ---------------------------------------------------------------------------
say "2b/12 3DS LCD backlight brightness driver"
# ---------------------------------------------------------------------------
# The backlights are the LCD block's two PWM banks (0x10202200 top,
# 0x10202A00 bottom), not an MCU command.  Expose them as backlight class
# devices (max_brightness 255, what Android's lights HAL sends) so the
# Settings slider and a sysfs file can control them.  The driver is passive
# at probe; see ctr_backlight.c for the libn3ds/GodMode9 PWM-enable order and
# why level 0 is not duty 0.
install -m 644 "$PORT/kernel/drivers/platform/nintendo3ds/ctr_backlight.c" \
	"$KD/drivers/platform/nintendo3ds/ctr_backlight.c"

python3 - "$KD" <<'PY'
import sys, pathlib
kd = pathlib.Path(sys.argv[1])

kc = kd / "drivers/platform/nintendo3ds/Kconfig"
s = kc.read_text()
if "CTR_BACKLIGHT" not in s:
    entry = '''
config CTR_BACKLIGHT
	tristate "Nintendo 3DS LCD backlight (PWM brightness)"
	depends on BACKLIGHT_CLASS_DEVICE
	default y
	help
	  Brightness control for the Nintendo 3DS LCD backlights.  Each panel's
	  PWM lives in the LCD block (0x10202240/0x10202A40 duty, +0x04 period
	  and enable); this registers the two as backlight class devices with a
	  0..255 range, which is what Android's lights HAL writes.  The driver
	  only scales the PWM: switching the backlights on and off stays with
	  the MCU (ctr_lid.c).  Passive at probe, so the firmware's brightness
	  survives unless someone writes a level.

'''
    # must go inside "if NINTENDO3DS_PLATFORM_DEVICES"
    i = s.rindex("\nendif")
    s = s[:i] + entry + s[i:]
    kc.write_text(s)
    print("    drivers/platform/nintendo3ds/Kconfig: added CTR_BACKLIGHT")

mk = kd / "drivers/platform/nintendo3ds/Makefile"
s = mk.read_text()
if "CTR_BACKLIGHT" not in s:
    s += "obj-$(CONFIG_CTR_BACKLIGHT)\t+= ctr_backlight.o\n"
    mk.write_text(s)
    print("    drivers/platform/nintendo3ds/Makefile: added ctr_backlight.o")

dtsi = kd / "arch/arm/boot/dts/nintendo3ds.dtsi"
s = dtsi.read_text()
node = '''	/*
	 * Backlight PWM.  The LCD block has one ABL bank per panel; the top
	 * bank is at +0x200, the bottom at +0xA00 (duty at +0x40, period and
	 * PWM enable at +0x44).  This node is only the register window: the
	 * MCU still owns backlight power (the lid/sleep path), and the driver
	 * must not be confused with the PDC framebuffer at 0x10400500.
	 */
	bl: backlight@10202000 {
		compatible = "nintendo,3ds-backlight";
		reg = <0x10202000 0x1000>;
	};

'''
node_marker = "\tbl: backlight@10202000 "
while node_marker in s:
    i = s.index(node_marker)
    c = s.rindex("\t/*", 0, i)          # the comment block above it
    j = s.index("\n\t};\n", i) + len("\n\t};\n")
    while c > 0 and s[c - 1] == '\n':
        c -= 1
    s = s[:c] + s[j:]
assert "\n\tsoc {\n" in s, "nintendo3ds.dtsi: soc anchor not found"
s = s.replace("\n\tsoc {\n", "\n" + node + "\tsoc {\n", 1)
dtsi.write_text(s)
print("    nintendo3ds.dtsi: backlight@10202000 (nintendo,3ds-backlight) in place")
PY

# ---------------------------------------------------------------------------
say "3/3  device tree"
# ---------------------------------------------------------------------------
python3 - "$KD" <<'PY'
import sys, pathlib, re
kd = pathlib.Path(sys.argv[1])

dtsi = kd / "arch/arm/boot/dts/nintendo3ds.dtsi"
s = dtsi.read_text()
node = '''	/*
	 * Bottom screen LCD.  Ordered *after* the top-screen framebuffer node
	 * below on purpose: the first framebuffer to register becomes fb0, and
	 * fbcon binds it as the kernel console.  The console must be the top
	 * screen (the same one firm_linux_loader prints on), so this device
	 * becomes fb1 and Android's /dev/graphics/fb0 is pointed at it from
	 * ueventd/init.  Keeping the console independent of this driver also
	 * means kernel messages stay visible even if this driver fails.
	 *
	 * "vram" is a private 512 KiB window of the 6 MiB VRAM region
	 * (0x18000000-0x18600000) holding the driver's two portrait scanout
	 * buffers (240x320; 230400 bytes each with the bootloader's 24bpp BGR).
	 * The firmware's own buffers end at 0x18192000, so 0x18500000 is out of
	 * the way.
	 */
	lcd: lcd@10400500 {
		compatible = "nintendo,3ds-lcd";
		reg = <0x10400500 0x100>,
		      <0x18500000 0x80000>;
		reg-names = "pdc", "vram";
	};

'''
# remove any older version of our node (the port is applied repeatedly)
node_marker = "\tlcd: lcd@10400500 "
while node_marker in s:
    i = s.index(node_marker)
    c = s.rindex("\t/*", 0, i)          # the comment block above it
    j = s.index("\n\t};\n", i) + len("\n\t};\n")
    while c > 0 and s[c - 1] == '\n':
        c -= 1
    s = s[:c] + s[j:]
assert "\n\tsoc {\n" in s, "nintendo3ds.dtsi: soc anchor not found"
s = s.replace("\n\tsoc {\n", "\n" + node + "\tsoc {\n", 1)
dtsi.write_text(s)
print("    nintendo3ds.dtsi: bottom-screen LCD node in place (after the top-screen fb)")

# Console: keep exactly what linux-3ds uses - top screen, rotate:1 because that
# panel is scanned portrait as well.  No fbcon=map is needed: the console
# framebuffer is the first one registered; fbcon=map:1 with a missing
# fb1 would leave the kernel with no console at all.
for name in ("nintendo3ds_ctr.dts", "nintendo3ds_ktr.dts"):
    p = kd / "arch/arm/boot/dts" / name
    s = p.read_text()
    # fpcon=rotate:1 because the top panel is scanned portrait as well.
    # keep_bootcon is deliberately NOT used: it leaves a second, stale boot
    # console registered next to the real one, which is a known source of
    # confusing/duplicated console output ("tty %d not allocated" style
    # warnings) during bring-up.
    #
    # SMP (merged from the all-cores branch): no maxcpus word, so the kernel brings up every
    # core the SCU reports (2 on Old 3DS, 4 on New 3DS; CONFIG_NR_CPUS=4).
    # This is only safe with BOTH fixes from docs/CM7.md "CPU cores and SMP"
    # in hand: (1) the loader EOI of CPU1's boot-ROM SGI
    # (patch-firm-loader-smp-eoi.py, in firm_linux_loader's start.S - without
    # it CPU1's GIC running priority masks every IPI and TLB flushes wedge),
    # and (2) hardware-TLS userspace (ARCH_ARM_HAVE_TLS_REGISTER := true in
    # BoardConfig.mk + TARGET_CPU_SMP := true, rebuilt CM7/CM6) together with
    # the stock TPIDRURO-only kernel TLS path (fix-tls-slot.py no longer
    # mirrors into the shared 0xffff0ff0 word, which every core would
    # overwrite for a different thread).  An SMP DTB + kernel paired with a
    # pre-rebuild Android image will fault on TLS access.
    #
    # Rollback: CYANO3DS_LEGACY_SINGLE_CORE=1 restores maxcpus=1 here (and
    # pair it with CYANO3DS_LEGACY_KUSER_TLS=1 for the TLS mirror, below).
    # build-kernel.sh also emits *-maxcpus1.dtb copies of whatever this
    # script left in the DTS, so a single-core DTB stays available on the
    # card without rebuilding.
    # No ctr_lcd_fb.debug=1 (the top-screen liveness marker + the softirq
    # stall watchdog that dumps stacks via the slow ARM9 capture path): it
    # fires on busy native games and can stall the UI.  The older command
    # lines in `known` are replaced.
    import os as _os
    if _os.environ.get("CYANO3DS_LEGACY_SINGLE_CORE") == "1":
        want = "maxcpus=1 fbcon=rotate:1 fbcon=font:VGA8x8 consoleblank=0"
    else:
        want = "fbcon=rotate:1 fbcon=font:VGA8x8 consoleblank=0"
    known = [
        "maxcpus=1 fbcon=rotate:1 fbcon=font:VGA8x8 consoleblank=0 ctr_lcd_fb.debug=1",
        "maxcpus=1 fbcon=rotate:1 fbcon=font:VGA8x8",
        "consoleblank=0 maxcpus=1 fbcon=rotate:1 fbcon=font:VGA8x8",
        "maxcpus=1 fbcon=rotate:1 fbcon=font:VGA8x8 consoleblank=0",
        "fbcon=rotate:1 fbcon=font:VGA8x8 consoleblank=0",
        "fbcon=rotate:1 fbcon=font:VGA8x8",
        "keep_bootcon fbcon=rotate:1 fbcon=font:VGA8x8",
        "fbcon=map:1,rotate:1,font:VGA8x8",
        "fbcon=rotate:1,font:VGA8x8",
    ]
    if f'bootargs = "{want}"' in s:
        print(f"    {name}: bootargs already '{want}'")
    else:
        for k in known:
            if f'bootargs = "{k}"' in s:
                p.write_text(s.replace(f'bootargs = "{k}"', f'bootargs = "{want}"'))
                print(f"    {name}: bootargs -> '{want}'")
                break
        else:
            print(f"    {name}: WARNING bootargs not recognised, left alone")
PY

# ---------------------------------------------------------------------------
say "3b/9  kernel: New 3DS ARM11 CPU clock + cpufreq driver"
# ---------------------------------------------------------------------------
# The New 3DS can run its ARM11 at 804 MHz (LGR2) / 536 MHz (LGR1), but
# firm_linux_loader leaves it at 268 MHz because the TWD timer clock scales
# with the CPU clock (PERIPHCLK = CPU/2) and the kernel has to be told.  This
# installs a common-clock provider for PDN_LGR_SOCMODE plus a cpufreq driver,
# and re-parents the TWD timer onto a CPU/2 child so its clock notifier keeps
# the clockevent correct.  The old 3DS is untouched (the provider bails out
# when CFG11_SOCINFO is not LGR1/LGR2).
python3 "$PORT/scripts/add-ctr-cpufreq.py" "$KD"

# ---------------------------------------------------------------------------
say "4/7  kernel: TLS for SMP (TPIDRURO only; legacy slot mirror opt-in)"
# ---------------------------------------------------------------------------
# Old API-10 bionic read its thread pointer from the shared kuser slot at
# 0xffff0ff0, so the port mirrored TPIDRURO into it in switch_tls_v6k and
# set_tls() and made the vectors page kernel-writable for the store.  On SMP
# that shared word is written by every core for a different thread - the
# mirror is now REMOVED (stock TPIDRURO context switching) and the vectors
# forcing undone; hardware-TLS bionic reads the register itself.  HWCAP_TLS
# is not cleared by elf_hwcap_fixup() for the ARM11 MPCore part (only
# ARM1136 r1p0 loses it), and the kuser helper page stays for legacy atomics.
# CYANO3DS_LEGACY_KUSER_TLS=1 (with a maxcpus=1 DTB, above) restores the
# mirror pair for booting a pre-TLS-rebuild image on one core.
python3 "$PORT/scripts/fix-tls-slot.py" "$KD"
python3 "$PORT/scripts/fix-vectors-rw.py" "$KD"

# SMP IPI hardening (Octoblimp): DSB after the GIC SGI write and after a
# secondary's CPU-interface init, ordering both before anything waits on them.
python3 "$PORT/scripts/fix-smp-ipi-barriers.py" "$KD"

# Real-hardware SMP stability (Octoblimp): VFP11 EX state save before a
# context switch, bottom VRAM mapped only write-combining (no mismatched
# Device alias), re-kick IPI_CPU_STOP, and recover/diagnose a lost CSD IPI
# instead of wedging every core in a TLB-flush wait.
python3 "$PORT/scripts/fix-smp-hardware.py" "$KD"

# The CPU ID makes the generic detector conclude ARMv7 from MMFR0; the ARM11
# is ARMv6K.  Force the correct answer (fault hooks, alignment decoding,
# /proc/cpuinfo and the HWCAP userspace sees).
python3 "$PORT/scripts/fix-cpu-arch.py" "$KD"

# CONFIG_CPU_SW_DOMAIN_PAN makes user addresses inaccessible in kernel mode,
# so the cacheflush syscall's cache-maintenance instructions on a user range
# domain-fault (oops) or silently fail to flush.  That breaks libpixelflinger's
# JIT self-modifying code - SurfaceFlinger hangs.  Upstream "ARM: fix
# cacheflush with PAN" enables user access around the flush.
python3 "$PORT/scripts/fix-cacheflush-pan.py" "$KD"

# 16 KiB kernel stacks: a silent hard freeze with no detector firing is what a
# kernel stack overflow in the interrupt path looks like.
python3 "$PORT/scripts/fix-thread-size.py" "$KD"

# ---------------------------------------------------------------------------
say "5/7  kernel: 32-bit binder ABI (protocol 7) for the 32-bit Android userspace"
# ---------------------------------------------------------------------------
python3 "$PORT/scripts/fix-binder-32bit.py" "$KD"

# cgroup v1 permission: CM7's ActivityManagerService calls setProcessGroup()
# for every process, which writes the target tid into /dev/cpuctl/*/tasks.
# The writer is system_server (uid 1000, CAP_SYS_NICE) and the target belongs
# to an app uid, so upstream's uid-only check rejects it.  Let a CAP_SYS_NICE
# holder migrate tasks, as every Android common kernel does.
python3 "$PORT/scripts/fix-cgroup-sched-perm.py" "$KD"

# ---------------------------------------------------------------------------
say "6/8  kernel: bring-up debug instrumentation"
# ---------------------------------------------------------------------------
# ---------------------------------------------------------------------------
say "7/8  kernel: MCU power-off (short power-button press)"
# ---------------------------------------------------------------------------
python3 "$PORT/scripts/add-mcu-poweroff.py" "$KD"

# ---------------------------------------------------------------------------
say "8/9  kernel: pre-console ARM11 heartbeat (top-screen green band)"
# ---------------------------------------------------------------------------
python3 "$PORT/scripts/add-heartbeat.py" "$KD"

# ---------------------------------------------------------------------------
say "9/9  kernel: PXI virtio kick must not sleep in atomic context (defer it)"
# ---------------------------------------------------------------------------
# The block layer calls ->queue_rq under rcu_read_lock() and that reaches
# vpxi_notify -> pxi_txrx, which sleeps.  Defer the kick to a workqueue in
# atomic context instead (busy-polling with IRQs off starves the whole system
# under heavy SD I/O, which looks exactly like a frozen kernel).
python3 "$PORT/scripts/fix-pxi-notify-defer.py" "$KD"

# The in_atomic() probe is unreliable (a preemptible workqueue context
# still counts as non-atomic, yet pxi_txrx() sleeps). Always defer.
python3 "$PORT/scripts/fix-pxi-notify-always.py" "$KD"

# A PXI transaction that times out leaves a late ARM9 response in the FIFO,
# which the next transaction would read as its own first word (protocol
# desync).  Flush both FIFOs on timeout; the ARM9 side is bounded too now.
python3 "$PORT/scripts/fix-pxi-flush-on-timeout.py" "$KD"

# ARM9 capture: export a manager-register write so the
# ctr-diag kthread can hand the ARM9 the shared capture page's physical
# address once; after that the ARM9 polls it with no PXI at all.
python3 "$PORT/scripts/fix-pxi-capture.py" "$KD"

# The virtio-blk completion loop runs with IRQs disabled; a runaway used ring
# there is a silent hard freeze with no detector firing.  Bound it.
python3 "$PORT/scripts/fix-virtblk-loop-guard.py" "$KD"

# ---------------------------------------------------------------------------
# 10/10 3DS touchscreen -- the Octoblimp/Android3DS driver, verbatim
#
# The codec chip's clock (CFG11_SPEAKER_CNT, 10141220h, bit1) is required for
# the touchscreen and is never set on this boot chain (fastboot3DS skips its
# CODEC_init, firm_linux_loader and the linux-3ds TSC driver never touch
# CFG11).  Without it the TSC ADC never runs and the FIFO reads 0xFFFF.
python3 "$PORT/scripts/fix-tsc-speaker-clock.py" "$KD"

# The touchscreen driver is Octoblimp's, vendored verbatim in port/kernel/
# in place of linux-3ds' touch.c.  It medians
# the FIFO's five samples, anchors a contact to its DOWN position, reports the
# newest sample at 60 Hz, registers the panel as INPUT_PROP_DIRECT, and moves
# the circle pad to its own trackball input device.  Keep the vendored file
# byte-identical to Octoblimp's drivers/platform/nintendo3ds/tsc/touch.c.
mkdir -p "$KD/drivers/platform/nintendo3ds/tsc"
install -m 644 "$PORT/kernel/drivers/platform/nintendo3ds/tsc/touch.c" \
	"$KD/drivers/platform/nintendo3ds/tsc/touch.c"

# The Octoblimp driver binds to its own compatible string and reports final
# 320x240 coordinates, so point the DT node at it.  (linux-3ds' node
# advertises touchscreen-size 4096 plus swap/invert properties, which neither
# driver parses.)
python3 - "$KD" <<'PY'
import pathlib, sys
kd = pathlib.Path(sys.argv[1])
dtsi = kd / "arch/arm/boot/dts/nintendo3ds.dtsi"
s = dtsi.read_text()
old = ('compatible = "nintendo,3dstsc-touch";\n'
       '\t\t\t\t\ttouchscreen-size-x = <4096>;\n'
       '\t\t\t\t\ttouchscreen-size-y = <4096>;\n'
       '\t\t\t\t\ttouchscreen-inverted-y;\n'
       '\t\t\t\t\ttouchscreen-swapped-x-y;')
new = ('compatible = "nintendo,android3ds-touchscreen";\n'
       '\t\t\t\t\t/* Driver reports final Android 320x240 coordinates. */\n'
       '\t\t\t\t\ttouchscreen-size-x = <320>;\n'
       '\t\t\t\t\ttouchscreen-size-y = <240>;')
if "nintendo,android3ds-touchscreen" in s:
    print("    dtsi: touch node already binds android3ds-touchscreen")
elif old in s:
    dtsi.write_text(s.replace(old, new, 1))
    print("    dtsi: touch node -> nintendo,android3ds-touchscreen (320x240)")
else:
    sys.exit("dtsi: touch node properties not recognised")
PY

# Map the 3DS face buttons to Android navigation keys (the D-pad already uses
# KEY_UP/DOWN/LEFT/RIGHT which qwerty.kl maps; the rest were BTN_* gamepad
# codes that Android dropped).
python3 "$PORT/scripts/fix-buttons.py" "$KD"

# The physical Home button shares one gpio-keys input device with the power
# button, and powerkey EVIOCGRABs that device (so it reliably sees a short
# power press).  That hides the Home button from Android entirely.  Split the
# node so home + wireless get their own evdev.
python3 "$PORT/scripts/fix-mcu-home-button.py" "$KD"

# New 3DS ZL/ZR buttons (not in HID_PAD; on I2C 2:0x54)
install -m 644 "$PORT/kernel/drivers/platform/nintendo3ds/ctr_extrapad.c" \
	"$KD/drivers/platform/nintendo3ds/ctr_extrapad.c"
python3 - "$KD" <<'PY'
import re, sys, pathlib
kd = pathlib.Path(sys.argv[1])

kc = kd / "drivers/platform/nintendo3ds/Kconfig"
s = kc.read_text()
if "CTR_EXTRAPAD" not in s:
    entry = '''
config CTR_EXTRAPAD
	tristate "Nintendo 3DS New-3DS ZL/ZR buttons (I2C)"
	depends on CTR_I2C
	depends on INPUT
	select INPUT_EVDEV
	default y
	help
	  On the New 3DS, ZL/ZR are not in the HID_PAD register (bits 14/15
	  there are the IRQ-enable/condition bits); the chip that reports them
	  is on I2C bus 2 = 0x10148000 (GBATEK "2:54h", the IR/gyro bus),
	  7-bit address 0x2A.  Read it and report ZL as KEY_VOLUMEDOWN and ZR as
	  KEY_VOLUMEUP input events.

'''
    i = s.rindex("\nendif")
    s = s[:i] + entry + s[i:]
    kc.write_text(s)
    print("    drivers/platform/nintendo3ds/Kconfig: added CTR_EXTRAPAD")
else:
    # fix the help text of a tree written before the bus was corrected
    s2 = s.replace("at 2:0x54, the same bus as the MCU.  Read them and report",
                   "at bus 2 = 0x10148000 (the IR/gyro bus), 7-bit address 0x2A.")
    s2 = s2.replace("Read it and report KEY_BACK / KEY_SEARCH input",
                    "Read it and report ZL as KEY_VOLUMEDOWN and ZR as KEY_VOLUMEUP input")
    s2 = s2.replace("Read it and report ZL as KEY_MENU and ZR as KEY_SEARCH input",
                    "Read it and report ZL as KEY_VOLUMEDOWN and ZR as KEY_VOLUMEUP input")
    if s2 != s:
        kc.write_text(s2)
        print("    drivers/platform/nintendo3ds/Kconfig: updated CTR_EXTRAPAD text")

mk = kd / "drivers/platform/nintendo3ds/Makefile"
s = mk.read_text()
if "CTR_EXTRAPAD" not in s:
    s += "obj-$(CONFIG_CTR_EXTRAPAD)\t+= ctr_extrapad.o\n"
    mk.write_text(s)
    print("    drivers/platform/nintendo3ds/Makefile: added ctr_extrapad.o")

dtsi = kd / "arch/arm/boot/dts/nintendo3ds.dtsi"
s = dtsi.read_text()
extrapad_bus = re.compile(r'&i2c\d+ \{\n\textrapad@2a \{')
if "extrapad@2a" in s:
    # The chip is on I2C bus 2 = 0x10148000 (the IR + gyro bus), NOT
    # 0x10144000 (the MCU bus).  On &i2c2 address 0x2A never ACKs and every
    # read returns FF FF (ctr_i2c does not surface a NACK), so ZL/ZR do not
    # work.  Move a node found on another bus to &i2c3 in place.
    s2 = extrapad_bus.sub('&i2c3 {\n\textrapad@2a {', s)
    s2 = s2.replace(
        "/* New 3DS ZL/ZR (and C-stick): same I2C bus as the MCU.",
        "/* New 3DS ZL/ZR (and C-stick): I2C bus 2 = 0x10148000 (IR/gyro).")
    if s2 != s:
        dtsi.write_text(s2)
        print("    dtsi: extrapad moved to &i2c3 (0x10148000, the IR/gyro bus)")
    else:
        print("    dtsi: extrapad already on &i2c3 (0x10148000)")
else:
    s += """
/* New 3DS ZL/ZR (and C-stick): I2C bus 2 = 0x10148000 (IR/gyro).
 * ZL/ZR are not in HID_PAD; ctr_extrapad reads the I2C device and reports
 * ZL as KEY_VOLUMEDOWN and ZR as KEY_VOLUMEUP.
 */
&i2c3 {
	extrapad@2a {
		compatible = "nintendo,3ds-extrapad";
		reg = <0x2a>;
	};
};
"""
    dtsi.write_text(s)
    print("    dtsi: &i2c3 extrapad@2a (ZL/ZR) added")
PY

# 3DS gyroscope: ITG-3200/ITG-3270 on the Old 3DS (I2C 2:0x68), ITG-1010 on
# the New 3DS XL (2:0xD2/0xD0) and L3GD20H on the small New 3DS (2:0xD6).
# The mainline itg3200 driver has no in_anglvel_en or calibbias attributes,
# so use one IIO driver for all three parts; the Android sensors HAL needs
# the same ABI on both models.
#
# The address comes from the part/strap (0x68, 0x69 or 0x6B); ctr_gyro.c
# probes all three when the node's address does not answer, so it needs
# ctr_i2c.c to report a NAK instead of returning FF.
python3 "$PORT/scripts/fix-i2c-ack.py" "$KD"
python3 "$PORT/scripts/add-ctr-gyro.py" "$KD"

# The MCU charger already exposes a real BAT0/ADP0 through the kernel
# power_supply class.  Add the HEALTH/TECHNOLOGY properties Android's
# BatteryService looks for, and poll the MCU + power_supply_changed() so the
# charging state reaches Android when the charger is plugged in (the driver
# had no uevent source, so the indicator only ever showed the boot value).
python3 "$PORT/scripts/fix-mcu-battery.py" "$KD"

# ---------------------------------------------------------------------------
# 11/11 3DS audio: TSC2117/AIC3010 codec + CSND sound hardware
#
# The 3DS drives its speakers through a TSC2117/AIC3010 codec fed by two I2S
# lines.  I2S1 belongs to the undocumented XpertTeak DSP (needs Nintendo's
# signed dsp1 firmware); I2S2 belongs to the CSND block - the DSi "sound"
# engine with 32 DMA channels that read PCM straight out of main memory.  This
# uses CSND/I2S2, so no DSP firmware is required.
#
# The codec bring-up has to happen in ctr_tsc_probe() before its touchscreen
# child is populated (fix-tsc-snd.py); the CSND half is an ALSA card registered
# from a child "nintendo,3ds-snd" node.
install -m 644 "$PORT/kernel/drivers/platform/nintendo3ds/ctr_snd.c" \
	"$KD/drivers/platform/nintendo3ds/ctr_snd.c"
python3 "$PORT/scripts/fix-tsc-snd.py" "$KD"

python3 - "$KD" <<'PY'
import sys, pathlib, re
kd = pathlib.Path(sys.argv[1])

kc = kd / "drivers/platform/nintendo3ds/Kconfig"
s = kc.read_text()
if "CTR_SND" not in s:
    entry = '''
config CTR_SND
	tristate "Nintendo 3DS audio (TSC2117/AIC3010 codec + CSND)"
	depends on CTR_TSC
	depends on SND
	select SND_PCM
	default y
	help
	  Sound on the Nintendo 3DS.  The codec is a TSC2117/AIC3010 driven
	  over the TSC SPI controller; the samples come from the CSND block
	  (the DSi-style 32-channel DMA sound engine) on the I2S2 line, so no
	  DSP firmware is needed.  Exposes an ALSA PCM playback device and
	  hooks the codec bring-up into the TSC driver via
	  ctr_snd_codec_init().

'''
    i = s.rindex("\nendif")
    s = s[:i] + entry + s[i:]
    kc.write_text(s)
    print("    drivers/platform/nintendo3ds/Kconfig: added CTR_SND")
else:
    print("    drivers/platform/nintendo3ds/Kconfig: CTR_SND already present")

mk = kd / "drivers/platform/nintendo3ds/Makefile"
s = mk.read_text()
if "CTR_SND" not in s:
    s += "obj-$(CONFIG_CTR_SND)\t\t+= ctr_snd.o\n"
    mk.write_text(s)
    print("    drivers/platform/nintendo3ds/Makefile: added ctr_snd.o")
else:
    print("    drivers/platform/nintendo3ds/Makefile: CTR_SND already present")

# ALSA sound node as a child of the TSC SPI device, so it can reuse the
# parent's codec regmap.  ctr_snd_codec_init() runs from the TSC probe, so the
# codec is already up by the time this child probes.
dtsi = kd / "arch/arm/boot/dts/nintendo3ds.dtsi"
s = dtsi.read_text()
if "nintendo,3ds-snd" not in s:
    touch_node = re.compile(
        r'(\t+)(touch: touchscreen \{.*?\n\1\};\n)', re.S)
    m = touch_node.search(s)
    if not m:
        sys.exit("dtsi: touchscreen node not found, cannot add sound node")
    node = (m.group(1) +
            "\n" + m.group(1) + "/* Audio: TSC2117/AIC3010 codec + CSND (I2S2). */\n" +
            m.group(1) + "snd {\n" +
            m.group(1) + "\tcompatible = \"nintendo,3ds-snd\";\n" +
            m.group(1) + "};\n")
    s = s[:m.end()] + node + s[m.end():]
    dtsi.write_text(s)
    print("    dtsi: tsc@0/snd (nintendo,3ds-snd) added")
else:
    print("    dtsi: sound node already present")
PY

# Sleep mode: closing the lid suspends to RAM through PDN sleep and opening it
# (or any MCU interrupt) wakes the console, following open_agb_firm's lid
# sleep (profi200/open_agb_firm PR 295, profi200/libn3ds PR 9).  pm.c adds CPU
# hotplug and the PDN suspend ops, ctr_lid.c the lid trigger and the MCU half
# of the sequence; fb-wait.c (above) tells SurfaceFlinger to stop and resume
# drawing around every suspend.
install -m 644 "$PORT/kernel/arch/arm/mach-ctr/pm.c" "$KD/arch/arm/mach-ctr/pm.c"
install -m 644 "$PORT/kernel/drivers/platform/nintendo3ds/ctr_lid.c" \
	"$KD/drivers/platform/nintendo3ds/ctr_lid.c"
python3 "$PORT/scripts/add-ctr-sleep.py" "$KD"

# CM6 runs the old-3DS/CTR device tree on a New 3DS too.  The SCU then reports
# all four cores while the CTR DT describes only two, so nr_cpu_ids is 2 and
# per-CPU areas exist only for CPUs 0 and 1.  Never mark possible CPUs past
# nr_cpu_ids: cpumask walks would otherwise touch per_cpu_offset() for cores
# that have no per-CPU area.
python3 - "$KD" <<'PY'
import sys, pathlib
kd = pathlib.Path(sys.argv[1])

smp = kd / "arch/arm/mach-ctr/platsmp.c"
s = smp.read_text()
if "if (ncores > nr_cpu_ids)" in s:
    print("    arch/arm/mach-ctr/platsmp.c: nr_cpu_ids cap already present")
else:
    old = ("\t\tncores = scu_get_core_count(scu_base);\n"
           "\t\tfor (i = 0; i != ncores; ++i)\n"
           "\t\t\tset_cpu_possible(i, true);\n")
    new = ("\t\tncores = scu_get_core_count(scu_base);\n"
           "\t\t/*\n"
           "\t\t * CM6 CTR DT has 2 CPUs but a New 3DS SCU reports 4.\n"
           "\t\t * Never mark possible CPUs beyond nr_cpu_ids/per-cpu setup.\n"
           "\t\t */\n"
           "\t\tif (ncores > nr_cpu_ids) {\n"
           "\t\t\tpr_warn(\"ctr-smp: SCU reports %u cores, nr_cpu_ids=%d; ignoring extras\\n\",\n"
           "\t\t\t\tncores, nr_cpu_ids);\n"
           "\t\t\tncores = nr_cpu_ids;\n"
           "\t\t}\n"
           "\t\tfor (i = 0; i != ncores; ++i)\n"
           "\t\t\tset_cpu_possible(i, true);\n")
    assert old in s, "platsmp.c: SCU core loop not found"
    smp.write_text(s.replace(old, new, 1))
    print("    arch/arm/mach-ctr/platsmp.c: cap possible CPUs at nr_cpu_ids")
PY

# Android wakelocks: mainline 5.11 already has the sysfs wakeup-source
# interface CONFIG_PM_WAKELOCKS provides (/sys/power/wake_lock, wake_unlock),
# which is the same surface CM7's hardware/libhardware_legacy/power uses.
# Only three bits differ from Android 2.3: the timeout unit (mainline uses
# ns, Android ms), CAP_BLOCK_SUSPEND (did not exist in GB, so system_server
# and mediaserver do not have it), and the file modes (GB needs to open them
# O_RDWR as uid 1000/1003).  Patch those in place, then let the platform
# suspend ops ask whether a userspace lock is holding.  fb-wait.c above is
# the early-suspend transport: its PM notifier asks SurfaceFlinger to stop
# drawing before tasks are frozen and lets it draw again after resume.
python3 - "$KD" <<'PY'
import sys, pathlib
kd = pathlib.Path(sys.argv[1])

p = kd / "kernel/power/wakelock.c"
s = p.read_text()
if "cyano3ds: Android units" not in s:
    old = "\tif (!capable(CAP_BLOCK_SUSPEND))\n\t\treturn -EPERM;\n"
    assert s.count(old) == 2, "wakelock.c: expected two CAP_BLOCK_SUSPEND checks"
    s = s.replace(old,
        "\t/* cyano3ds: Android 2.3 has no CAP_BLOCK_SUSPEND; system_server\n"
        "\t * (uid 1000) and mediaserver open these 0666 files. */\n")
    assert "\tu64 timeout_ns = 0;\n" in s
    s = s.replace("\tu64 timeout_ns = 0;\n",
                  "\tu64 timeout_ns = 0, timeout_ms;\n", 1)
    old = ("\tif (*str && *str != '\\n') {\n"
           "\t\t/* Find out if there's a valid timeout string appended. */\n"
           "\t\tret = kstrtou64(skip_spaces(str), 10, &timeout_ns);\n"
           "\t\tif (ret)\n"
           "\t\t\treturn -EINVAL;\n"
           "\t}\n")
    assert old in s, "wakelock.c: timeout parse block not found"
    s = s.replace(old,
        "\tif (*str && *str != '\\n') {\n"
        "\t\t/* cyano3ds: Android units (ms), not mainline's ns. */\n"
        "\t\tret = kstrtou64(skip_spaces(str), 10, &timeout_ms);\n"
        "\t\tif (ret || timeout_ms > (u64)(-1) / NSEC_PER_MSEC)\n"
        "\t\t\treturn -EINVAL;\n"
        "\t\ttimeout_ns = timeout_ms * NSEC_PER_MSEC;\n"
        "\t}\n", 1)
    # Android's wake_unlock of a name that was never locked is a no-op;
    # mainline returns -EINVAL.  Keep CM7's (noisy) HAL quiet.
    old = ("\twl = wakelock_lookup_add(buf, len, false);\n"
           "\tif (IS_ERR(wl)) {\n"
           "\t\tret = PTR_ERR(wl);\n"
           "\t\tgoto out;\n"
           "\t}\n")
    assert old in s, "wakelock.c: lookup-add block not found"
    s = s.replace(old,
        "\twl = wakelock_lookup_add(buf, len, false);\n"
        "\tif (IS_ERR(wl)) {\n"
        "\t\t/* cyano3ds: unknown lock is a no-op, not an error */\n"
        "\t\tret = PTR_ERR(wl) == -EINVAL ? 0 : PTR_ERR(wl);\n"
        "\t\tgoto out;\n"
        "\t}\n", 1)
    anchor = "int pm_wake_unlock(const char *buf)\n"
    assert anchor in s, "wakelock.c: pm_wake_unlock not found"
    helper = '''/**
 * pm_wakelocks_active() - is any userspace wakelock currently holding?
 *
 * The platform suspend ops (arch/arm/mach-ctr/pm.c) use this to refuse a
 * suspend while CM7 still holds a lock.  Only the sysfs-created locks count:
 * kernel wakeup sources for devices are managed by their own drivers.
 */
bool pm_wakelocks_active(void)
{
	struct rb_node *node;
	bool active = false;

	mutex_lock(&wakelocks_lock);
	for (node = rb_first(&wakelocks_tree); node; node = rb_next(node)) {
		struct wakelock *wl = rb_entry(node, struct wakelock, node);

		if (wl->ws->active) {
			active = true;
			break;
		}
	}
	mutex_unlock(&wakelocks_lock);
	return active;
}
EXPORT_SYMBOL_GPL(pm_wakelocks_active);

/* cyano3ds: Android units */
'''
    s = s.replace(anchor, helper + anchor, 1)
    p.write_text(s)
    print("    kernel/power/wakelock.c: ms units, no CAP check, pm_wakelocks_active()")
else:
    print("    kernel/power/wakelock.c: already patched")

p = kd / "kernel/power/main.c"
s = p.read_text()
if "cyano3ds: 0664" not in s:
    for name in ("state", "wake_lock", "wake_unlock"):
        old = "power_attr(%s);" % name
        assert old in s, "main.c: power_attr(%s) not found" % name
        # sysfs caps a file at 0664: 0666 makes create_files() WARN.  CM7's
        # init.rc finishes the job with chown radio:system + chmod 0660.
        new = ("/* cyano3ds: 0664 (sysfs max); CM7 init.rc sets 0660 radio:system. */\n"
               "static struct kobj_attribute %s_attr = {\n"
               "\t.attr = { .name = \"%s\", .mode = 0664 },\n"
               "\t.show = %s_show,\n"
               "\t.store = %s_store,\n"
               "};" % (name, name, name, name))
        s = s.replace(old, new, 1)
    p.write_text(s)
    print("    kernel/power/main.c: /sys/power/{state,wake_lock,wake_unlock} 0664")
else:
    print("    kernel/power/main.c: already patched")

p = kd / "include/linux/pm_wakeup.h"
s = p.read_text()
if "pm_wakelocks_active" not in s:
    decl = ("\n/* cyano3ds: userspace wakelocks (CONFIG_PM_WAKELOCKS) */\n"
            "#ifdef CONFIG_PM_WAKELOCKS\n"
            "bool pm_wakelocks_active(void);\n"
            "#else\n"
            "static inline bool pm_wakelocks_active(void) { return false; }\n"
            "#endif\n")
    s = s.rstrip("\n") + "\n" + decl
    p.write_text(s)
    print("    include/linux/pm_wakeup.h: declared pm_wakelocks_active()")
else:
    print("    include/linux/pm_wakeup.h: already patched")
PY

# Phone-like sleep: Android wakelock retry, MCU RTC alarm wake, wake-mappable
# charger/alarm IRQs and the I2C helper the deep-PDN LCD re-init uses.  These
# live in the kernel tree (not in port/kernel/), so they are inline idempotent
# patches rather than new registered scripts.
python3 - "$KD" <<'PY'
import sys, pathlib
kd = pathlib.Path(sys.argv[1])


def patch(path, marker, fn, what):
    s = path.read_text()
    if marker in s:
        print(f"    {path.name}: {what} already present")
        return
    s2 = fn(s)
    if s2 == s or marker not in s2:
        raise SystemExit(f"error: {path}: could not apply {what}")
    path.write_text(s2)
    print(f"    {path.name}: {what}")


# 1. Header declaration for the cancel function pm.c exports.  Non-CTR builds
#    get a no-op so kernel/power/main.c stays generic.
p = kd / "include/linux/suspend.h"
def suspend_h(s):
    decl = ("\n/* cyano3ds: cancel a pending wakelock suspend retry (mach-ctr/pm.c) */\n"
            "#ifdef CONFIG_ARCH_CTR\n"
            "void ctr_pm_cancel_suspend_request(void);\n"
            "#else\n"
            "static inline void ctr_pm_cancel_suspend_request(void) {}\n"
            "#endif\n")
    return s.rstrip("\n") + "\n" + decl
patch(p, "ctr_pm_cancel_suspend_request", suspend_h, "cancel declaration")

# 2. state_store: CM7's power HAL writes "on" on screen-on.  Cancel the
#    pending retry and return success; "mem"/"freeze" are untouched.  Match
#    the literal string, not decode_state()'s result: it maps ANY unknown
#    string to PM_SUSPEND_ON, which must still return -EINVAL.
p = kd / "kernel/power/main.c"
def state_store(s):
    old = "\tstate = decode_state(buf, n);\n"
    if old not in s:
        raise SystemExit("main.c: state_store decode_state not found")
    new = ("\t/* cyano3ds: only a real \"on\" is screen-on; decode_state()\n"
           "\t * accepts unknown strings as PM_SUSPEND_ON too. */\n"
           "\tif (sysfs_streq(buf, \"on\")) {\n"
           "\t\tctr_pm_cancel_suspend_request();\n"
           "\t\terror = 0;\n"
           "\t\tgoto out;\n"
           "\t}\n" + old)
    return s.replace(old, new, 1)
patch(p, "ctr_pm_cancel_suspend_request", state_store, "state_store cancels retry on on")

# 3. mcu/intc.c: make charger plug/unplug (8/9) and RTC alarm (10) real IRQ
#    lines, so they can be mappable wake sources.  Bits 24-29 (LCD acks) stay
#    out of the chip on purpose: the kernel does not handle them.
p = kd / "drivers/platform/nintendo3ds/mcu/intc.c"
def intc(s):
    for n, name in ((8, "charger removed"), (9, "charger plugged in"),
                    (10, "rtc alarm")):
        old = f"\t//REGMAP_IRQ_REG_LINE({n}, 8), // {name}\n"
        new = f"\tREGMAP_IRQ_REG_LINE({n}, 8), // {name} (cyano3ds wake source)\n"
        if old in s:
            s = s.replace(old, new, 1)
    return s
patch(p, "// rtc alarm (cyano3ds wake source)", intc, "charger + RTC alarm IRQ lines")

# 4. mcu/rtc.c: alarm ops.  Registers 0x38..0x3C are the documented BCD alarm
#    (minute, hour, day, month, year); there is no seconds field and no
#    documented enable bit, so "armed" == a valid BCD value and "disabled" is
#    encoded as 0xFF in all five bytes.  UNVERIFIED on real hardware.
p = kd / "drivers/platform/nintendo3ds/mcu/rtc.c"
def rtc(s):
    struct = ("struct ctr_rtc {\n\tstruct regmap *map;\n\tunsigned io_addr;\n};\n")
    if struct not in s:
        raise SystemExit("rtc.c: struct ctr_rtc not found")
    s = s.replace(struct, struct +
                  "\n/* cyano3ds: alarm hooks used by staging/android/alarm-dev.c */\n"
                  "static struct ctr_rtc *ctr_rtc_dev;\n", 1)

    ops = ("static const struct rtc_class_ops ctr_rtc_ops = {\n"
           "\t.read_time = ctr_rtc_get_time,\n"
           "\t.set_time = ctr_rtc_set_time,\n"
           "};\n")
    if ops not in s:
        raise SystemExit("rtc.c: ctr_rtc_ops not found")
    extra = '''/*
 * MCU RTC alarm (3dbrew "I2C registers", device 3):
 *   0x38 minute, 0x39 hour, 0x3A day, 0x3B month, 0x3C year (BCD).
 * The alarm IRQ is MCU line 10, unmapped by intc.c and unmasked by the lid
 * suspend path.  Writing the registers arms the comparison.  UNVERIFIED:
 * exact disable encoding and whether PDN needs a separate wake bit.
 */
int ctr_rtc_set_alarm(const struct rtc_time *tm)
{
	u8 buf[5];

	if (!ctr_rtc_dev)
		return -ENODEV;
	buf[0] = bin2bcd(tm->tm_min);
	buf[1] = bin2bcd(tm->tm_hour);
	buf[2] = bin2bcd(tm->tm_mday);
	buf[3] = bin2bcd(tm->tm_mon + 1);
	buf[4] = bin2bcd(tm->tm_year - 100);
	return regmap_bulk_write(ctr_rtc_dev->map, ctr_rtc_dev->io_addr + 8,
				 buf, sizeof(buf));
}
EXPORT_SYMBOL_GPL(ctr_rtc_set_alarm);

void ctr_rtc_alarm_clear(void)
{
	u8 buf[5] = { 0xff, 0xff, 0xff, 0xff, 0xff };

	/* 0xff is not a valid BCD date: the comparison can never match. */
	if (ctr_rtc_dev)
		regmap_bulk_write(ctr_rtc_dev->map, ctr_rtc_dev->io_addr + 8,
				  buf, sizeof(buf));
}
EXPORT_SYMBOL_GPL(ctr_rtc_alarm_clear);

static int ctr_rtc_read_alarm(struct device *dev, struct rtc_wkalrm *alrm)
{
	u8 buf[5];
	struct rtc_time *tm = &alrm->time;
	int err;

	if (!ctr_rtc_dev)
		return -ENODEV;
	err = regmap_bulk_read(ctr_rtc_dev->map, ctr_rtc_dev->io_addr + 8,
			       buf, sizeof(buf));
	if (err)
		return err;
	tm->tm_min = bcd2bin(buf[0]) % 60;
	tm->tm_hour = bcd2bin(buf[1]) % 24;
	tm->tm_mday = bcd2bin(buf[2]) % 32;
	tm->tm_mon = (bcd2bin(buf[3]) - 1) % 12;
	tm->tm_year = bcd2bin(buf[4]) + 100;
	return 0;
}

static int ctr_rtc_set_alarm_op(struct device *dev, struct rtc_wkalrm *alrm)
{
	return ctr_rtc_set_alarm(&alrm->time);
}

static int ctr_rtc_alarm_irq_enable(struct device *dev, unsigned int enabled)
{
	/* The alarm is armed by writing 0x38..0x3C; the MCU IRQ mask is handled
	 * by the suspend path.  No separate enable bit is documented. */
	return 0;
}

'''
    newops = ("static const struct rtc_class_ops ctr_rtc_ops = {\n"
              "\t.read_time = ctr_rtc_get_time,\n"
              "\t.set_time = ctr_rtc_set_time,\n"
              "\t.read_alarm = ctr_rtc_read_alarm,\n"
              "\t.set_alarm = ctr_rtc_set_alarm_op,\n"
              "\t.alarm_irq_enable = ctr_rtc_alarm_irq_enable,\n"
              "};\n")
    s = s.replace(ops, extra + newops, 1)

    anchor = "\trtc->io_addr = io_addr;\n"
    if anchor in s:
        s = s.replace(anchor, anchor + "\tctr_rtc_dev = rtc;\n", 1)
    rem = ("static int ctr_rtc_remove(struct platform_device *pdev)\n"
           "{\n\treturn 0;\n}")
    if rem in s:
        s = s.replace(rem,
                      ("static int ctr_rtc_remove(struct platform_device *pdev)\n"
                       "{\n\tctr_rtc_dev = NULL;\n\treturn 0;\n}"), 1)
    return s
patch(p, "ctr_rtc_set_alarm", rtc, "RTC alarm ops and hooks")

# 5. mcu/charger.c: expose the charger as a wakeup source and emit a wake
#    event when plug/unplug is observed.  The IRQ lines 8/9 are mappable now;
#    wiring them into the DT node is a TODO (the 2 s poll still works).
p = kd / "drivers/platform/nintendo3ds/mcu/charger.c"
def charger(s):
    if "#include <linux/pm_wakeup.h>" not in s:
        s = s.replace("#include <linux/workqueue.h>\n",
                      "#include <linux/workqueue.h>\n#include <linux/pm_wakeup.h>\n", 1)
    s = s.replace("\tstruct regmap *map;\n",
                  "\tstruct regmap *map;\n\tstruct device *dev;\n", 1)
    anchor = "\tcharger->map = map;\n\tcharger->io_addr = io_addr;\n"
    if anchor not in s:
        raise SystemExit("charger.c: probe anchor not found")
    s = s.replace(anchor, anchor + "\tcharger->dev = dev;\n"
                  "\tdevice_init_wakeup(dev, true);\n", 1)
    change = ("\t\t\tmemcpy(charger->last, data, sizeof(data));\n"
              "\t\t\tcharger->have_last = true;\n")
    if change in s:
        s = s.replace(change, change +
                      "\t\t\tpm_wakeup_event(charger->dev, 0);\n", 1)
    rem = ("\tif (charger)\n\t\tcancel_delayed_work_sync(&charger->work);\n")
    if rem in s:
        s = s.replace(rem, rem + "\tdevice_init_wakeup(&pdev->dev, false);\n", 1)
    return s
patch(p, "device_init_wakeup(dev, true)", charger, "charger wakeup source")

# 6. ctr_i2c.c: exported bus-2 register write for the deep PDN LCD re-init.
p = kd / "drivers/platform/nintendo3ds/ctr_i2c.c"
def i2c(s):
    if "#include <linux/of.h>" not in s:
        s = s.replace("#include <linux/platform_device.h>\n",
                      "#include <linux/platform_device.h>\n#include <linux/of.h>\n", 1)
    anchor = ("struct ctr_i2c {\n\tunsigned irq;\n\tvoid __iomem *base;\n\n"
              "\twait_queue_head_t wq;\n\tstruct i2c_adapter adap;\n};\n")
    if anchor not in s:
        raise SystemExit("ctr_i2c.c: struct ctr_i2c not found")
    helper = '''
/* cyano3ds: panel controllers (bus 2, 0x16/0x17) need a few register writes
 * after whole-system PDN sleep.  Kept here so the register-bashing lives in
 * the I2C driver.  UNVERIFIED: full panel init depends on the controller rev.
 */
static struct i2c_adapter *ctr_i2c_bus2;

int ctr_i2c_write_reg(u8 addr, u8 reg, u8 val)
{
	struct i2c_msg msg;
	u8 buf[2] = { reg, val };

	if (!ctr_i2c_bus2)
		return -ENODEV;
	msg.addr = addr;
	msg.flags = 0;
	msg.len = sizeof(buf);
	msg.buf = buf;
	return i2c_transfer(ctr_i2c_bus2, &msg, 1) == 1 ? 0 : -EIO;
}
EXPORT_SYMBOL_GPL(ctr_i2c_write_reg);

'''
    s = s.replace(anchor, anchor + helper, 1)
    adapter = "\tadap->algo_data\t= i2c;\n"
    if adapter in s:
        s = s.replace(adapter, adapter +
                      "\t/* The LCD panels are on I2C bus 2 = 0x10148000 (the\n"
                      "\t * IR/gyro controller), NOT the MCU bus at 0x10144000.\n"
                      "\t * Match the MMIO resource: on 5.11 the DT node's\n"
                      "\t * ->name is \"<NULL>\" (the node name lives in\n"
                      "\t * ->full_name), so strcmp(of_node->name, ...) never\n"
                      "\t * matched and ctr_i2c_write_reg() returned -ENODEV. */\n"
                      "\t{\n"
                      "\t\tstruct resource *res = platform_get_resource(pdev,\n"
                      "\t\t\t\t\t\t\tIORESOURCE_MEM, 0);\n"
                      "\t\tif (res && res->start == 0x10148000)\n"
                      "\t\t\tctr_i2c_bus2 = adap;\n"
                      "\t}\n", 1)
    remove = ("static int ctr_i2c_remove(struct platform_device *pdev)\n"
              "{\n\tstruct ctr_i2c *i2c = platform_get_drvdata(pdev);\n")
    if remove in s:
        s = s.replace(remove, remove +
                      "\tif (ctr_i2c_bus2 == &i2c->adap)\n"
                      "\t\tctr_i2c_bus2 = NULL;\n", 1)
    return s
patch(p, "ctr_i2c_write_reg", i2c, "bus-2 panel I2C helper")

# Repair trees patched before the bus-2 lookup was fixed (the marker above
# makes patch() a no-op on them): the old code compared ->name against
# "i2c@10144000", which both never matched and named the MCU bus.
s = p.read_text()
old_bus = ("\t/* bus 2 (0x10144000) is the MCU/LCD I2C bus */\n"
           "\tif (dev->of_node && !strcmp(dev->of_node->name, \"i2c@10144000\"))\n"
           "\t\tctr_i2c_bus2 = adap;\n")
new_bus = ("\t/* The LCD panels are on I2C bus 2 = 0x10148000 (the\n"
           "\t * IR/gyro controller), NOT the MCU bus at 0x10144000.\n"
           "\t * Match the MMIO resource: on 5.11 the DT node's\n"
           "\t * ->name is \"<NULL>\" (the node name lives in\n"
           "\t * ->full_name), so strcmp(of_node->name, ...) never\n"
           "\t * matched and ctr_i2c_write_reg() returned -ENODEV. */\n"
           "\t{\n"
           "\t\tstruct resource *res = platform_get_resource(pdev,\n"
           "\t\t\t\t\t\t\tIORESOURCE_MEM, 0);\n"
           "\t\tif (res && res->start == 0x10148000)\n"
           "\t\t\tctr_i2c_bus2 = adap;\n"
           "\t}\n")
if old_bus in s:
    verify = "platform_get_resource(pdev" not in s.replace(old_bus, "")
    if verify:
        s = s.replace(old_bus, new_bus, 1)
        p.write_text(s)
        print("    ctr_i2c.c: fixed panel I2C bus lookup to 0x10148000")

# 7. PDN resets the on-SoC bus controllers too.  Re-apply the probe-time
#    sanity reset on resume; without this the panel I2C writes above would go
#    to a dead controller.  UNVERIFIED on real hardware.
p = kd / "drivers/platform/nintendo3ds/ctr_i2c.c"
def i2c_resume(s):
    if "#include <linux/pm.h>" not in s:
        s = s.replace("#include <linux/platform_device.h>\n",
                      "#include <linux/platform_device.h>\n#include <linux/pm.h>\n", 1)
    anchor = "static int ctr_i2c_remove(struct platform_device *pdev)\n"
    if anchor not in s:
        raise SystemExit("ctr_i2c.c: remove anchor not found")
    func = '''#ifdef CONFIG_PM_SLEEP
static int ctr_i2c_resume(struct device *dev)
{
	struct ctr_i2c *i2c = dev_get_drvdata(dev);

	ctr_i2c_write_cnt(i2c, 0);
	ctr_i2c_write_cntex(i2c, BIT(1));
	ctr_i2c_write_scl(i2c, 5 << 8);
	return 0;
}
#endif

/* resume_early runs after dpm_resume_noirq() re-enables IRQs and before the
 * normal resume callbacks, so ctr_lid's regmap/panel writes see a live bus. */
static const struct dev_pm_ops ctr_i2c_pm_ops = {
	.resume_early = ctr_i2c_resume,
};

'''
    s = s.replace(anchor, func + anchor, 1)
    name = "\t\t.name\t= DRIVER_NAME,\n"
    if name in s:
        s = s.replace(name, name + "\t\t.pm\t= &ctr_i2c_pm_ops,\n", 1)
    return s
patch(p, "ctr_i2c_resume", i2c_resume, "I2C controller resume after PDN")

p = kd / "drivers/platform/nintendo3ds/ctr_spi.c"
def spi_resume(s):
    if "#include <linux/pm.h>" not in s:
        s = s.replace("#include <linux/platform_device.h>\n",
                      "#include <linux/platform_device.h>\n#include <linux/pm.h>\n", 1)
    anchor = "static int ctr_spi_remove(struct platform_device *pdev)\n"
    if anchor not in s:
        raise SystemExit("ctr_spi.c: remove anchor not found")
    func = '''#ifdef CONFIG_PM_SLEEP
static int ctr_spi_resume(struct device *dev)
{
	struct spi_master *master = dev_get_drvdata(dev);
	struct ctr_spi *spi = spi_master_get_devdata(master);

	ctr_spi_write_cnt(spi, 0);
	iowrite32(~BIT(0), spi->base + 0x18);
	iowrite32(~0, spi->base + 0x1C);
	return 0;
}
#endif

/* Same reasoning as the I2C controller: restore before ctr_lid/codec resume. */
static const struct dev_pm_ops ctr_spi_pm_ops = {
	.resume_early = ctr_spi_resume,
};

'''
    s = s.replace(anchor, func + anchor, 1)
    name = "\t\t.name\t= DRIVER_NAME,\n"
    if name in s:
        s = s.replace(name, name + "\t\t.pm\t= &ctr_spi_pm_ops,\n", 1)
    return s
patch(p, "ctr_spi_resume", spi_resume, "SPI controller resume after PDN")
PY

# Cameras: Android3DS/Octoblimp's MT9V113 capture driver (/dev/ctr_cam).
install -m 644 "$PORT/kernel/drivers/platform/nintendo3ds/ctr_cam.c" \
	"$KD/drivers/platform/nintendo3ds/ctr_cam.c"
python3 "$PORT/scripts/add-ctr-cam.py" "$KD"

# Android's VFAT_IOCTL_GET_VOLUME_ID, for MediaProvider once the card is
# reported mounted (fakevold).
python3 "$PORT/scripts/add-vfat-android-volume-id.py" "$KD"

# ---------------------------------------------------------------------------
say "10/10  kernel: Nintendo 3DS WiFi (Octoblimp staging ath6k + AR6014/NWM)"
# ---------------------------------------------------------------------------
# The 3DS WiFi is an Atheros AR6014G on a *second* SD host controller
# (0x10122000, the "nwm" node).  Mainline ath6kl does not support its AR6002
# "hw2" family, so this installs the Octoblimp/Android3DS stack: the
# pre-mainline staging ath6k driver, ported to cfg80211 + WEXT and taught to
# boot the AR6014 from Nintendo's four NWM blobs, together with Octoblimp's
# ctr_sdhc.c SDIO host changes.  fix-wifi-octoblimp.py fetches the driver at a
# pinned commit and applies port/kernel/patches/ath6k_legacy-cyano3ds.patch.
# See docs/WIFI.md.
python3 "$PORT/scripts/fix-wifi-octoblimp.py" "$KD"

# ---------------------------------------------------------------------------
say "11/12  kernel: remove ctr_time (dead clocksource probe)"
# ---------------------------------------------------------------------------
# ctr_time.c probed the MPCore watchdog for 10 ms at every boot, then
# deliberately never registered it (precise 1 ms hrtimers saturate the
# core under Android) and unmapped it
# again.  Dead code costing boot time and a misleading log line, so it
# is gone (recoverable from git history); timekeeping stays on jiffies
# at HZ=1000 by design (see docs/BUILD.md).  This section actively
# removes the Kconfig/Makefile entries and the installed file from
# trees an older apply left behind, so a re-run of this script cleans
# them up instead of silently keeping the dead driver.
python3 - "$KD" <<'PY'
import pathlib, sys
kd = pathlib.Path(sys.argv[1])

kc = kd / "drivers/platform/nintendo3ds/Kconfig"
lines = kc.read_text().splitlines(keepends=True)
out, skip = [], False
for ln in lines:
    if ln.startswith("config CTR_TIME"):
        skip = True
        continue
    if skip and ln.strip() and not ln[0].isspace():
        skip = False	# next config/endif/...: the CTR_TIME block is over
    if not skip:
        out.append(ln)
s = "".join(out)
if s != "".join(lines):
    kc.write_text(s)
    print("    drivers/platform/nintendo3ds/Kconfig: removed CTR_TIME")

mk = kd / "drivers/platform/nintendo3ds/Makefile"
lines = mk.read_text().splitlines(keepends=True)
kept = [ln for ln in lines if "ctr_time.o" not in ln and "CTR_TIME" not in ln]
if len(kept) != len(lines):
    mk.write_text("".join(kept))
    print("    drivers/platform/nintendo3ds/Makefile: removed ctr_time.o")

try:
    (kd / "drivers/platform/nintendo3ds/ctr_time.c").unlink()
    print("    drivers/platform/nintendo3ds/ctr_time.c: removed")
except FileNotFoundError:
    pass
PY

say "12/12  kernel: print the oops PC/LR again at the end of the dump"
# ---------------------------------------------------------------------------
# The top screen is the only console and it scrolls: an ARM dump is ~60 lines
# while the screen holds ~40, so "Internal error", "PC is at" and the register
# block are gone long before the panic line is printed.  Repeat the two
# registers that name the fault (and the faulting address) right before the
# dump ends, where they are still on screen.
python3 - "$KD" <<'PY'
import sys, pathlib
kd = pathlib.Path(sys.argv[1])

tr = kd / "arch/arm/kernel/traps.c"
s = tr.read_text()
if "OOPS-SUM" not in s:
    old = '\tif (in_interrupt())\n\t\tpanic("Fatal exception in interrupt");'
    new = (
        '\t/* Port: no serial and no adb here - the console has already\n'
        '\t * scrolled the head of this dump off the top screen, so print the\n'
        '\t * faulting pair once more at the bottom. */\n'
        '\tif (regs)\n'
        '\t\tpr_emerg("OOPS-SUM: pc=%08lx lr=%08lx sp=%08lx addr=%08lx comm=%s pid=%d\\n",\n'
        '\t\t\t regs->ARM_pc, regs->ARM_lr, regs->ARM_sp,\n'
        '\t\t\t current->thread.address, current->comm,\n'
        '\t\t\t task_pid_nr(current));\n'
        + old)
    assert old in s, "traps.c: oops_end panic block not found"
    tr.write_text(s.replace(old, new, 1))
    print("    arch/arm/kernel/traps.c: oops_end prints OOPS-SUM")

# OOPS-SUM's addr is current->thread.address, but __do_kernel_fault never
# sets it (only __do_user_fault does), so it would read 0 and the FAR
# would be lost with the scrolled-off dump head.  Record it here, where
# die() is about to run.
fa = kd / "arch/arm/mm/fault.c"
s = fa.read_text()
if "3ds-far" not in s:
    old = "\tif (fixup_exception(regs))\n\t\treturn;\n"
    new = (old +
           "\n\t/* 3ds-far: record the fault address for OOPS-SUM; kernel\n"
           "\t * faults otherwise leave thread.address stale (zero). */\n"
           "\tcurrent->thread.address = addr;\n"
           "\tcurrent->thread.error_code = fsr;\n")
    assert s.count(old) == 1, "fault.c: fixup_exception anchor not unique"
    fa.write_text(s.replace(old, new, 1))
    print("    arch/arm/mm/fault.c: __do_kernel_fault records FAR (3ds-far)")
PY

say "done - now run build-kernel.sh"

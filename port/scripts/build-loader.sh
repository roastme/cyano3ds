#!/bin/bash
# build-loader.sh - build the FIRM payload + ARM9 firmware for the 3DS
#
# Usage: build-loader.sh [src-dir] [out-dir]
#        src-dir: pass as arg 1 or set $SRC; out-dir defaults to <repo>/out
#
# Builds, from https://github.com/linux-3ds:
#   firm_linux_loader.firm   (ARM11 FIRM payload: loads zImage/dtb/initramfs,
#                             boots the ARM9 firmware, does the LCD setup)
#   arm9linuxfw.bin          (ARM9 TCM firmware: SD/MMC + PXI/virtio bridge)
#
# Requirements (bash scripts/check-deps.sh loader lists what is missing):
#   arm-none-eabi-gcc            (apt: gcc-arm-none-eabi binutils-arm-none-eabi
#                                 libnewlib-arm-none-eabi)
#   python3 with venv support    (apt: python3-venv)
#   git, make
#
# firmtool is not on PyPI under that name.  The upstream loader's Dockerfile
# installs it from git, and this script does the same, into a private venv
# under $SRC so nothing is installed system-wide (no --break-system-packages).
# The loader repos and firmtool are checked out at the commits pinned in
# port/pins.sh.

set -euo pipefail

PORT="$(cd "$(dirname "$0")/.." && pwd)"
REPO="$(cd "$PORT/.." && pwd)"
. "$PORT/pins.sh"
die() { echo "FATAL: $*" >&2; exit 1; }
if [ "$#" -gt 0 ]; then
	SRC="$1"
elif [ -n "${SRC:-}" ]; then
	:
else
	die "set SRC or pass src-dir as arg 1"
fi
OUT="${2:-${OUT:-$REPO/out}}"
if [ -z "${FIRMTOOL_REPO:-}" ]; then
	FIRMTOOL_REPO="git+${FIRMTOOL_REPO_URL}@${FIRMTOOL_COMMIT}"
	FIRMTOOL_PINNED=1
else
	FIRMTOOL_PINNED=0
fi
VENV="$SRC/.venv-firmtool"
export CC=arm-none-eabi-gcc

bash "$PORT/scripts/check-deps.sh" loader

mkdir -p "$OUT"

# Clone a repo if needed and make sure HEAD is the pinned commit.  Trees with
# local modifications (the port patches are applied in place) are left alone
# when they are already at the pin.
ensure_repo() {
	local name="$1" url="$2" commit="$3" dir="$SRC/$1" head
	if [ ! -d "$dir/.git" ]; then
		[ -e "$dir" ] && die "$dir exists but is not a git checkout"
		git clone --quiet "$url" "$dir" || die "git clone $url failed"
	fi
	head="$(git -C "$dir" rev-parse HEAD 2>/dev/null || true)"
	if [ "$head" != "$commit" ]; then
		if [ -n "$(git -C "$dir" status --porcelain 2>/dev/null)" ]; then
			die "$dir is at ${head:-unknown}, pinned $commit, and has local changes; clean or remove it"
		fi
		git -C "$dir" fetch --quiet "$url" \
			|| die "git fetch $url for $name failed"
		git -C "$dir" checkout --quiet --detach "$commit" \
			|| die "cannot check out $name at pinned $commit"
		echo "    $name: $commit (pinned)"
	else
		echo "    $name: $head (pinned)"
	fi
}

echo "==> cloning/updating sources in $SRC"
ensure_repo firm_linux_loader "$FIRM_LINUX_LOADER_URL" "$FIRM_LINUX_LOADER_COMMIT"
ensure_repo arm9linuxfw "$ARM9LINUXFW_URL" "$ARM9LINUXFW_COMMIT"

echo "==> firmtool (private venv: $VENV)"
if [ -x "$VENV/bin/firmtool" ] && [ "$FIRMTOOL_PINNED" = 1 ]; then
	# Read direct_url.json via the venv's own importlib.metadata: this finds
	# the distribution in site-packages or dist-packages, avoids SIGPIPE from
	# ls | head under pipefail, and checks the exact vcs_info.commit_id.
	du_ok="$("$VENV/bin/python3" - "$FIRMTOOL_COMMIT" <<'PY' || true
import json
import sys
from importlib import metadata

want = sys.argv[1]
try:
    raw = metadata.distribution("firmtool").read_text("direct_url.json")
except (metadata.PackageNotFoundError, OSError):
    raw = None
if raw:
    try:
        info = json.loads(raw)
    except (ValueError, TypeError):
        info = None
    vcs = info.get("vcs_info") if isinstance(info, dict) else None
    if isinstance(vcs, dict) and vcs.get("commit_id") == want:
        sys.stdout.write("ok\n")
PY
)"
	[ "$du_ok" = ok ] || die "$VENV has a different firmtool commit; remove $VENV and re-run (pinned: $FIRMTOOL_COMMIT)"
fi
if [ ! -x "$VENV/bin/firmtool" ]; then
	python3 -m venv "$VENV" || die "python3 -m venv failed (apt: python3-venv)"
	"$VENV/bin/pip" install --quiet "$FIRMTOOL_REPO" \
		|| die "firmtool install from $FIRMTOOL_REPO failed"
fi
export PATH="$VENV/bin:$PATH"
command -v firmtool >/dev/null || die "firmtool is not on PATH after install"

echo "==> firm_linux_loader"
# Leave the New 3DS at 804 MHz instead of downclocking to 268 MHz.  The TWD
# timer clock (CPU/2) is described in the device tree, so the kernel knows the
# right rate; see patch-firm-loader-clock.py for why this is done here rather
# than with a runtime cpufreq switch.
python3 "$PORT/scripts/patch-firm-loader-clock.py" "$SRC/firm_linux_loader"
# CPU1 must EOI its boot-ROM SGI before entering Linux, or its GIC running
# priority masks every later IPI and SMP boots wedge in flush_tlb_page().
# Required for the installer and Android SMP alike (see docs/CM7.md).
python3 "$PORT/scripts/patch-firm-loader-smp-eoi.py" "$SRC/firm_linux_loader"
make -C "$SRC/firm_linux_loader" clean >/dev/null 2>&1 \
	|| echo "    (make clean failed; continuing with the existing objects)"
make -C "$SRC/firm_linux_loader"
[ -f "$SRC/firm_linux_loader/firm_linux_loader.firm" ] \
	|| die "firm_linux_loader.firm was not produced"
cp "$SRC/firm_linux_loader/firm_linux_loader.firm" "$OUT/firm_linux_loader.firm"
# fastboot3DS' file browser shows the file name; give it a recognisable one.
cp "$OUT/firm_linux_loader.firm" "$OUT/Cyano3DS.firm"

# Old-3DS-only variant for the CyanogenMod 6 (Froyo) build: always the CTR
# device tree (128 MB), cores 2/3 stay off and the SoC stays at 268 MHz, even
# on a New 3DS.  Built from a copy so the CM7 loader above is left alone.
if [ "${BUILD_OLD3DS_FIRM:-1}" = 1 ]; then
	echo "==> firm_linux_loader (old-3DS-only variant)"
	rm -rf "$SRC/firm_linux_loader-old3ds"
	cp -a "$SRC/firm_linux_loader" "$SRC/firm_linux_loader-old3ds"
	python3 "$PORT/scripts/patch-firm-loader-old3ds.py" "$SRC/firm_linux_loader-old3ds"
	make -C "$SRC/firm_linux_loader-old3ds" clean >/dev/null 2>&1 || true
	make -C "$SRC/firm_linux_loader-old3ds"
	[ -f "$SRC/firm_linux_loader-old3ds/firm_linux_loader.firm" ] \
		|| die "old-3DS firm_linux_loader.firm was not produced"
	cp "$SRC/firm_linux_loader-old3ds/firm_linux_loader.firm" "$OUT/Cyano3DS-CM6.firm"
fi

echo "==> arm9linuxfw"
# The upstream firmware exposes the SD card read-only (VIRTIO_BLK_F_RO and no
# VIRTIO_BLK_T_OUT handling).  Android needs a writable /data and this port
# wants SD-card boot logs, so patch the virtio block device first.
bash "$PORT/scripts/apply-arm9linuxfw-port.sh" "$SRC/arm9linuxfw"
make -C "$SRC/arm9linuxfw" clean >/dev/null 2>&1 \
	|| echo "    (make clean failed; continuing with the existing objects)"
make -C "$SRC/arm9linuxfw"
# Fail loudly: a missing file here must not leave the script reporting success.
FW_BIN="$(find "$SRC/arm9linuxfw" -maxdepth 2 -name 'arm9linuxfw*.bin' | head -n1)"
[ -n "$FW_BIN" ] || die "no arm9linuxfw*.bin under $SRC/arm9linuxfw"
cp "$FW_BIN" "$OUT/arm9linuxfw.bin"

echo
echo "==> artifacts in $OUT"
ls -l "$OUT"

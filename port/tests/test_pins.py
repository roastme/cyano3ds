#!/usr/bin/env python3
"""Pinned build inputs: port/pins.sh must match the tracked artifacts and be
used by every script that fetches upstream files."""
import hashlib
import re
import subprocess
from t3ds import *

PINS = PORT / "pins.sh"


def pin(name):
    out = subprocess.check_output(
        ["bash", "-c", '. "$1"; printf "%s" "${!2}"', "_", str(PINS), name],
        text=True)
    return out


pins_text = read(PINS)
check("verify_sha256()" in pins_text, "port/pins.sh does not define verify_sha256()")

# The tracked kernel delta must match the pins.
patch = PORT / "kernel/patches/linux-3ds-port-5.11-rc2.delta.patch"
data = patch.read_bytes()
check(hashlib.sha256(data).hexdigest() == pin("LINUX3DS_DELTA_PATCH_SHA256"),
      "LINUX3DS_DELTA_PATCH_SHA256 does not match the tracked delta patch")
check(hashlib.md5(data).hexdigest() == pin("LINUX3DS_DELTA_PATCH_MD5"),
      "LINUX3DS_DELTA_PATCH_MD5 does not match the tracked delta patch")

# Fetches must go through the pinned variables, not literal upstream URLs.
# The common rootless helpers (tools stage + download retry) live in
# lib/rootless-common.sh, sourced by cm7/cm9/cm6-rootless.sh.
ROOTLESS_COMMON = read(SCRIPTS / "lib/rootless-common.sh")
expected = {
    "cm7-rootless.sh": ["REPO_LAUNCHER_SHA256", "REPO_TOOL_REV"],
    "cm9-rootless.sh": ["REPO_LAUNCHER_SHA256", "REPO_TOOL_REV"],
    "cm6-rootless.sh": ["pins.sh"],
    "build-loader.sh": ["FIRM_LINUX_LOADER_COMMIT", "ARM9LINUXFW_COMMIT",
                        "FIRMTOOL_COMMIT"],
    "build-smali-jar.sh": ["SMALI_JAR_SHA256", "GUAVA_JAR_SHA256"],
    "build-baksmali-jar.sh": ["BAKSMALI_JAR_SHA256", "GUAVA_JAR_SHA256"],
    "apply-linux3ds-delta.sh": ["LINUX3DS_DELTA_PATCH_SHA256"],
    "mkinitramfs.sh": ["BUSYBOX_TARBALL_SHA256"],
}
for script, names in expected.items():
    text = read(SCRIPTS / script)
    check("pins.sh" in text, f"{script} does not source port/pins.sh")
    for name in names:
        check(name in text, f"{script} does not use the pinned {name}")

for script in ("cm7-rootless.sh", "cm9-rootless.sh"):
    text = read(SCRIPTS / script)
    check("rootless-common.sh" in text, f"{script} does not source lib/rootless-common.sh")
    for name in ("DEBOOTSTRAP_DEB_SHA256", "UBUNTU_KEYRING_DEB_SHA256"):
        check(name in ROOTLESS_COMMON,
              f"lib/rootless-common.sh does not use the pinned {name}")

for script in ("cm7-rootless.sh", "cm9-rootless.sh"):
    text = read(SCRIPTS / script)
    check("http://old-releases" not in text and "https://storage.googleapis.com" not in text,
          f"{script} still embeds an unpinned download URL")

for script in ("build-smali-jar.sh", "build-baksmali-jar.sh"):
    text = read(SCRIPTS / script)
    check("repo1.maven.org" not in text,
          f"{script} still embeds the unpinned Maven URL")

done()

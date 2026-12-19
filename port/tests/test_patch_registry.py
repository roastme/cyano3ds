#!/usr/bin/env python3
"""The patch-script registry (port/scripts/PATCHES.md) stays in sync.

Every add-/fix-/patch-/scan- Python helper (plus the explicit packaging
helpers verify-system-img.py, nwm-extract.py and blocked-gzip.py) must be
documented once, every applied-by/test-script reference must exist, every
helper must be referenced from the build scripts or docs so it is not left
as dead code, and the deleted post-build image patchers must stay deleted:
Android fixes are source patches applied before `make`, and packaging is
verify-only (scan-cm-source.py / verify-system-img.py).
"""
from t3ds import *

REGISTRY = SCRIPTS / "PATCHES.md"
check(REGISTRY.is_file(), "port/scripts/PATCHES.md is missing")
if not REGISTRY.is_file():
    done()

# Kernel/firmware rows put the target in column 2; CyanogenMod/image rows put
# the apply driver or "manual (...)" there.  Either way the last column lists
# the tests.
raw = {}
for line in read(REGISTRY).splitlines():
    if not line.startswith("| `"):
        continue
    cols = [c.strip() for c in line.strip().strip("|").split("|")]
    if len(cols) < 4:
        check(False, f"malformed PATCHES.md row: {line}")
        continue
    script = cols[0].strip("`")
    check(script not in raw, f"{script} is listed more than once in PATCHES.md")
    raw[script] = cols

# Every helper script should be in the table, and every table entry should exist.
expected = set()
for p in SCRIPTS.iterdir():
    if p.suffix != ".py":
        continue
    if (p.name.startswith(("add-", "fix-", "patch-", "scan-"))
            or p.name in ("nwm-extract.py", "blocked-gzip.py",
                          "verify-system-img.py")):
        expected.add(p.name)

# The new source-side patch/verifier helpers are part of the contract: the CM
# rows need them so a fresh `repo sync` + apply-cm*-device.sh is complete.
for needed in ("fix-su-sdk.py", "fix-cm6-ime.py", "fix-cm-init-dev-mount.py",
               "fix-cm-init-rc.py", "fix-cm6-camera.py", "fix-cm7-camera.py",
               "scan-cm-source.py", "verify-system-img.py"):
    check((SCRIPTS / needed).is_file(), f"expected source helper {needed} is missing")
    check(needed in raw, f"{needed} is missing from port/scripts/PATCHES.md")

# Deleted post-build image patchers/helpers: packaging must never need them
# again, and no registry row may resurrect them.
DELETED = [
    SCRIPTS / n for n in (
        "fix-su.sh", "fix-installd.sh", "fix-throttle-services.py",
        "fix-platform-xml-gid.py", "fix-cm6-ime-fullscreen.py",
        "fix-cm7-ime-fullscreen.py", "patch-framework-res.py",
        "install-system-hals.sh", "build-cm6-hals.sh",
        "build-sensors-hal.sh", "build-lights-hal.sh")
] + [PORT / "userland/camera/build-camera-hal.sh"]
for gone in DELETED:
    rel = gone.relative_to(REPO)
    check(not gone.exists(), f"deleted image helper {rel} is back")
for name in sorted(expected - set(raw)):
    check(False, f"{name} is missing from port/scripts/PATCHES.md")
for name in sorted(set(raw) - expected):
    check(False, f"PATCHES.md lists unknown helper {name}")
    check((SCRIPTS / name).is_file(), f"PATCHES.md lists missing file {name}")

reference_dirs = [PORT / "scripts", PORT / "tests", PORT / "installer",
                  REPO / "docs", REPO / ".github"]
reference_files = [REPO / "README.md", REPO / "port/scripts/PATCHES.md"]
haystacks = []


def gather(path):
    if path.is_dir():
        for child in path.rglob("*"):
            if child.is_file() and child.suffix in (
                    ".sh", ".py", ".md", ".yml", ".yaml", ".c", ".txt"):
                haystacks.append((child, read(child)))
    elif path.is_file():
        haystacks.append((path, read(path)))


for d in reference_dirs:
    gather(d)
for f in reference_files:
    if f.is_file():
        haystacks.append((f, read(f)))

for name, cols in sorted(raw.items()):
    p = SCRIPTS / name
    if not p.is_file():
        continue
    text = read(p)
    first = text.splitlines()[0] if text.splitlines() else ""
    check(first == "#!/usr/bin/env python3",
          f"{name} does not start with #!/usr/bin/env python3")
    header = "\n".join(text.splitlines()[1:25])
    check(any(line.strip() for line in header.splitlines()),
          f"{name} has no descriptive header comment")

    applied = cols[1]
    for token in applied.replace(",", " ").split():
        token = token.strip("`()")
        if token.endswith(".sh"):
            check((SCRIPTS / token).is_file(),
                  f"PATCHES.md says {name} is applied by missing {token}")
            if (SCRIPTS / token).is_file():
                check(name in read(SCRIPTS / token),
                      f"{token} does not reference {name}")

    # The helper must be reachable from a build driver, a test or the docs
    # (PATCHES.md alone does not count).
    referenced = any(
        script_path != p and script_path != REGISTRY and
        name in content and not script_path.name.startswith("PATCHES")
        for script_path, content in haystacks
    )
    check(referenced, f"{name} is not referenced by any script, test or doc")

    for test_name in cols[-1].replace("`", "").split():
        if not test_name.endswith(".py"):
            continue
        tp = PORT / "tests" / test_name
        check(tp.is_file(), f"PATCHES.md names missing test {test_name} for {name}")
        if tp.is_file() and test_name != "test_patch_idempotence.py":
            check(name in read(tp),
                  f"{test_name} is listed for {name} but does not mention it")

# Every Python helper invoked by the build drivers must be in the registry.
import re
driver_files = list(SCRIPTS.glob("apply-*.sh")) + [
    SCRIPTS / n for n in (
        "build-loader.sh", "build-kernel.sh", "build-cm6-source.sh",
        "build-cm7-source.sh", "build-cm9-source.sh", "build-installer.sh",
        "mksd.sh", "mkinitramfs.sh")]
for drv in driver_files:
    if not drv.is_file():
        continue
    for m in re.finditer(r'([A-Za-z0-9_-]+\.py)\b', read(drv)):
        called = m.group(1)
        if not (SCRIPTS / called).is_file():
            continue
        if called not in ("blocked-gzip.py", "nwm-extract.py"):
            check(called in raw,
                  f"{drv.name} calls {called}, which is not in PATCHES.md")

done()

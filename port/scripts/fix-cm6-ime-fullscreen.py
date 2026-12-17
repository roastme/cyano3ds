#!/usr/bin/env python3
"""fix-cm6-ime-fullscreen.py - make CM6's IME accept implicit keyboard requests.

CM6 (Froyo) InputMethodService.onEvaluateFullscreenMode() returns true in
landscape.  The 3DS bottom screen is always landscape (320x240 in the kernel
framebuffer), so onShowInputRequested() rejects every *implicit* show request.
Tapping a text field - Terminal, Contacts, browser URL bar, ... - therefore
never creates the IME window.  Nothing is missing or crashing; the show request
is simply refused by the framework.

This flips the landscape return value in the prebuilt framework.jar from true
to false.  It rewrites that one jar inside a CM6 system.img in place, so a
multi-hour CM6 source rebuild is not needed.  The jar is rebuilt from its
*original* zip entries (only classes.dex is replaced) and needs no signature:
CM6's framework.jar carries only MANIFEST.MF and preloaded-classes.

Usage:
    python3 port/scripts/fix-cm6-ime-fullscreen.py [SYSTEM_IMG]

SYSTEM_IMG defaults to out/cm6/android/system.img relative to the repo root.
Idempotent: running it on an already-patched image is a no-op.
"""

import os
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile

REPO = pathlib.Path(__file__).resolve().parents[2]
DEFAULT_IMG = REPO / "out" / "cm6" / "android" / "system.img"


def find_tool(name: str) -> pathlib.Path:
    # Worktrees inherit tools/ only if someone built it there; the main
    # checkout (a few levels up) usually has the fat jars.  Either is fine.
    candidates = [REPO / "tools" / name]
    for parent in REPO.parents:
        candidates += [parent / "tools" / name,
                       parent / "cyano3ds" / "tools" / name]
    for candidate in candidates:
        if candidate.is_file():
            return candidate
    raise SystemExit(
        "missing tools/%s - build it with port/scripts/build-%s-jar.sh"
        % (name, name.replace(".jar", ""))
    )


BAKSMALI = find_tool("baksmali.jar")
SMALI = find_tool("smali.jar")

JAR = "framework/framework.jar"
IMS = "android/inputmethodservice/InputMethodService.smali"
METHOD = ".method public onEvaluateFullscreenMode()Z"


def run(cmd, **kw):
    return subprocess.run([str(c) for c in cmd], check=True, **kw)


def patch_smali(path: pathlib.Path) -> bool:
    """Flip `const/4 vX, 0x1` -> 0x0 inside onEvaluateFullscreenMode().

    Returns True if the image was changed, False if it was already patched.
    The method has exactly one `const/4 vX, 0x1`: the landscape return-true
    path at the end (`:cond_1f`).  No other constant is touched.
    """
    text = path.read_text()
    start = text.index(METHOD)
    end = text.index(".end method", start)
    method = text[start:end]

    hits = list(re.finditer(r"^(\s*const/4\s+v\d+,\s*)0x1\s*$", method, re.M))
    if not hits:
        if re.search(r":cond_1f\s*\n\s*const/4\s+v\d+,\s*0x0\s*$", method, re.M):
            return False  # already patched
        raise RuntimeError(
            "expected one `const/4 vX, 0x1` in %s, found 0 - refusing to "
            "guess" % IMS
        )
    if len(hits) != 1:
        raise RuntimeError(
            "expected one `const/4 vX, 0x1` in %s, found %d - refusing to "
            "guess" % (IMS, len(hits))
        )

    old_line = hits[0].group(0)
    new_line = hits[0].group(1) + "0x0"
    patched = method[: hits[0].start()] + new_line + method[hits[0].end() :]
    path.write_text(text[:start] + patched + text[end:])
    print("    InputMethodService.onEvaluateFullscreenMode(): landscape return "
          "true -> false")
    return True


def rebuild_jar(stock: pathlib.Path, dex: pathlib.Path, out: pathlib.Path):
    """Rebuild the jar from the original entries, swapping only classes.dex."""
    with tempfile.TemporaryDirectory(prefix="cm6-fwjar-") as work:
        w = pathlib.Path(work)
        run(["unzip", "-q", stock, "-d", w])
        shutil.copyfile(dex, w / "classes.dex")
        out.unlink(missing_ok=True)
        run(["zip", "-q", "-X", "-r", out, "."], cwd=w)


def patch_image(img: pathlib.Path) -> bool:
    if not img.is_file():
        raise SystemExit("no such image: %s" % img)
    for tool in (fuse2fs := shutil.which("fuse2fs"),
                 shutil.which("fusermount"), shutil.which("e2fsck"),
                 shutil.which("unzip"), shutil.which("zip")):
        if not tool:
            raise SystemExit("missing tool: %s" % tool)

    with tempfile.TemporaryDirectory(prefix="cm6-fwimg-") as work:
        w = pathlib.Path(work)
        mnt = w / "mnt"
        mnt.mkdir()
        run([fuse2fs, "-o", "fakeroot", img, mnt])
        try:
            stock = mnt / JAR
            if not stock.is_file():
                raise SystemExit("no %s in %s" % (JAR, img))
            with tempfile.TemporaryDirectory(prefix="cm6-fwdex-") as d:
                d = pathlib.Path(d)
                shutil.copyfile(stock, d / "framework.jar")
                run(["unzip", "-q", "framework.jar", "classes.dex"], cwd=d)
                run(["java", "-jar", BAKSMALI, "d", "classes.dex", "-o", "smali"],
                    cwd=d)
                target = d / "smali" / IMS
                if not target.is_file():
                    raise SystemExit("no %s in framework.jar" % IMS)
                if not patch_smali(target):
                    print("fix-cm6-ime-fullscreen: already applied")
                    return False
                run(["java", "-jar", SMALI, "a", "smali", "-o", "classes-new.dex"],
                    cwd=d)
                fixed = d / "framework-fixed.jar"
                rebuild_jar(d / "framework.jar", d / "classes-new.dex", fixed)
                shutil.copyfile(fixed, stock)
        finally:
            run(["fusermount", "-u", mnt])
        run(["e2fsck", "-fy", img])
    return True


def main() -> int:
    img = pathlib.Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else DEFAULT_IMG
    changed = patch_image(img)
    print("fix-cm6-ime-fullscreen: %s %s" %
          ("patched" if changed else "unchanged", img))
    return 0


if __name__ == "__main__":
    sys.exit(main())

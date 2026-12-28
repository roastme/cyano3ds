#!/usr/bin/env python3
# fix-cm6-ime.py - make CyanogenMod 6's InputMethodService always use the
#                  inline keyboard instead of the fullscreen "extract" editor.
#
# Same defect (and same fix) as CM7's port/scripts/fix-cm7-ime.py: the
# 3DS bottom screen is always landscape, so Froyo's
# onEvaluateFullscreenMode() answers "true" for every field that did not
# set IME_FLAG_NO_FULLSCREEN, startExtractingText() fails on this port
# and the extract editor eats the keystrokes (for example the Wi-Fi
# password field cannot be typed into).  Answer false so the normal
# inline keyboard is used.  The method is byte-identical in the CM6 and
# CM7 trees, so the anchor/replacement match fix-cm7-ime.py exactly.
#
# Source-only fix: apply-cm6-device.sh runs it before `make`, so a
# from-source framework.jar carries it.  There is no post-build
# binary/jar patching.
#
# Usage:
#   python3 port/scripts/fix-cm6-ime.py [CM6_DIR]
# CM6 tree: pass as arg 1, or set $CM6_DIR / $CM_DIR, or run from the tree root (CWD).
#
# Idempotent: safe to run repeatedly.

import os
import pathlib
import sys

def cm6_dir() -> pathlib.Path:
    if len(sys.argv) > 1:
        return pathlib.Path(sys.argv[1])
    for var in ('CM6_DIR', 'CM_DIR'):
        if os.environ.get(var):
            return pathlib.Path(os.environ[var])
    return pathlib.Path.cwd()



CM6_DIR = cm6_dir()
IMS = (CM6_DIR / "frameworks" / "base" / "core" / "java" / "android" /
       "inputmethodservice" / "InputMethodService.java")

MARK = "// [3ds] always inline"

ORIGINAL = """\
        if (mInputEditorInfo != null
                && (mInputEditorInfo.imeOptions & EditorInfo.IME_FLAG_NO_FULLSCREEN) != 0) {
            return false;
        }
        return true;
"""


PATCHED = """\
        if (mInputEditorInfo != null
                && (mInputEditorInfo.imeOptions & EditorInfo.IME_FLAG_NO_FULLSCREEN) != 0) {
            return false;
        }
        %s: the bottom screen is always landscape (320x240), so
        // Froyo's "fullscreen in landscape" answer would put every
        // field into the extract editor, whose startExtractingText() fails
        // on this port and then eats the keystrokes (Wi-Fi password field).
        // Use the inline keyboard instead.
        return false;
""" % MARK


def main() -> int:
    if not IMS.is_file():
        raise SystemExit("no InputMethodService.java at %s (wrong CM6_DIR?)"
                         % IMS)
    s = IMS.read_text()
    if MARK in s:
        print("    InputMethodService: already patched (inline IME)")
        return 0
    if "IME_FLAG_NO_FULLSCREEN) != 0) {\n            return false;\n        }\n" \
            "        return false;\n" in s:
        print("    InputMethodService: onEvaluateFullscreenMode() already "
              "returns false")
        return 0
    if s.count(ORIGINAL) != 1:
        raise SystemExit(
            "expected onEvaluateFullscreenMode() to end with the stock "
            "return true, found %d matches in %s - refusing to guess"
            % (s.count(ORIGINAL), IMS))
    IMS.write_text(s.replace(ORIGINAL, PATCHED))
    print("    InputMethodService: onEvaluateFullscreenMode() -> inline "
          "keyboard")
    return 0


if __name__ == "__main__":
    sys.exit(main())

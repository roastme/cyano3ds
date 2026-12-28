#!/usr/bin/env python3
# fix-cm7-ime.py - make CyanogenMod 7.2's InputMethodService always use the
#                  inline keyboard instead of the fullscreen "extract" editor.
#
# Symptom without it:
#
#     Settings > Wi-Fi > <network> > Password
#     tapping the field shows the keyboard, but every key does nothing;
#     pasting from the field's long-press menu works.
#
#     E InputMethodService: Unexpected null in startExtractingText :
#       mExtractedText = null, input connection = ...InputConnectionWrapper
#
# onEvaluateFullscreenMode() in Gingerbread answers "true whenever the screen
# is landscape" unless the field sets IME_FLAG_NO_FULLSCREEN.  The 3DS bottom
# screen is *always* landscape (320x240, the panel is transposed in the
# kernel), so every field whose app did not opt out gets the fullscreen
# editor.  Its startExtractingText() fails on this port (mExtractedText comes
# back null) and the extract editor then swallows the keystrokes.
#
# The fix is to make the fullscreen answer false: the normal inline keyboard
# is shown, text goes straight through the app's InputConnection, and nothing
# loses the extracted-text handshake.  The screen is small, so the space the
# fullscreen editor would save is not worth a keyboard that cannot type.
#
# Source-only fix: apply-cm7-device.sh runs this before `make`, so a
# from-source framework.jar carries it.  There is no post-build jar or
# image patching.
#
# Usage:
# CM7 tree: pass as arg 1, or set $CM7_DIR / $CM_DIR, or run from the tree root (CWD).
#   python3 port/scripts/fix-cm7-ime.py [CM7_DIR]   # or $CM7_DIR / $CM_DIR, or CWD
#
# Idempotent: safe to run repeatedly.

import os
import pathlib
import sys

def cm7_dir() -> pathlib.Path:
    if len(sys.argv) > 1:
        return pathlib.Path(sys.argv[1])
    for var in ('CM7_DIR', 'CM_DIR'):
        if os.environ.get(var):
            return pathlib.Path(os.environ[var])
    return pathlib.Path.cwd()



CM7_DIR = cm7_dir()
IMS = (CM7_DIR / "frameworks" / "base" / "core" / "java" / "android" /
       "inputmethodservice" / "InputMethodService.java")

MARK = "// [3ds] always inline"

# The tail of onEvaluateFullscreenMode(): the landscape path has already been
# taken, the field did not ask for NO_FULLSCREEN, and the stock code returns
# true.  Anchoring on the NO_FULLSCREEN block keeps this off any other
# `return true;` in the file.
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
        // Gingerbread's "fullscreen in landscape" answer would put every
        // field into the extract editor, whose startExtractingText() fails
        // on this port and then eats the keystrokes (Wi-Fi password field).
        // Use the inline keyboard instead.
        return false;
""" % MARK


def main() -> int:
    if not IMS.is_file():
        raise SystemExit("no InputMethodService.java at %s (wrong CM7_DIR?)"
                         % IMS)
    s = IMS.read_text()
    if MARK in s:
        print("    InputMethodService: already patched (inline IME)")
        return 0
    # An earlier hand edit may have made the same change without our comment.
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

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
# This is the *source* counterpart of port/scripts/fix-cm7-ime-fullscreen.py,
# which flips the same return in a prebuilt system.img's framework.jar with
# baksmali/smali.  apply-cm7-device.sh runs this one, so a full `make
# droidcore` keeps the fix; the smali script is only needed for images that
# were built before this patch existed.
#
# Usage:
#   python3 port/scripts/fix-cm7-ime.py [CM7_DIR]   # default ~/p3ds/cm7
#
# Idempotent: safe to run repeatedly.

import os
import pathlib
import sys

CM7_DIR = pathlib.Path(sys.argv[1] if len(sys.argv) > 1
                       else os.path.expanduser("~/p3ds/cm7"))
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

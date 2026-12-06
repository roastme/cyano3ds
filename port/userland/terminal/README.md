# Terminal: the landscape soft keyboard (AndroidTerm patch)

`build-ate.sh` patches the baked-in AndroidTerm (`/system/app/AndroidTerm.apk`)
so tapping the terminal in the port's landscape-only 320x240 display brings up
LatinIME, and bakes the result back into a system image with the **same**
signing certificate as the original APK.

## Why it is needed

Android 2.3's `InputMethodService`:

* `onEvaluateFullscreenMode()` returns **true** whenever the screen is in
  landscape, unless the editor's `EditorInfo` has
  `IME_FLAG_NO_FULLSCREEN` (`0x80000000` in Gingerbread; it only became
  `0x02000000` in 4.0).
* In fullscreen mode `onShowInputRequested(flags, ...)` returns **false** for
  the implicit show request that a plain `View.onTouchEvent` focus change
  makes (`InputMethodManagerService` only adds `SHOW_EXPLICIT` when an app
  calls `showSoftInput(view, 0)`).

The bottom panel is 320x240, so every activity is landscape. ATE never sets
the flag, so tapping the terminal never shows the keyboard. The patch ORs the
flag into the `EditorInfo` in
`EmulatorView.onCreateInputConnection()` (`EmulatorView-ime-nofullscreen.patch`).

## Usage

```bash
port/scripts/build-smali-jar.sh        # tools/smali.jar (odd: kept out of git)
port/scripts/build-baksmali-jar.sh     # tools/baksmali.jar
port/userland/terminal/build-ate.sh    # -> out/AndroidTerm.apk from out/android/system.img
port/userland/terminal/build-ate.sh --bake   # ...and replace /app/AndroidTerm.apk in it
```

`--system-img IMG`, `--source-apk APK`, `-o OUT.apk`, `--key PEM --cert PEM`
override the defaults. The signing key defaults to CM7's **testkey** dumped
out of `$CM7_IMAGE` (`/mnt/Movies/cc/cm7.img` by default), because
`PackageManager` compares the certificate of the replacement with the installed
package: a different key is ignored ("signatures do not match") and the
package's data is wiped.

## Signing gotcha (cost one boot)

The APK must carry an **attribute-free** PKCS#7 signature, like `signapk`'s.
Android 2.3's Harmony verifier
(`libcore/.../harmony/security/utils/JarUtils.java`) behaves differently
depending on `SignerInfo.authenticatedAttributes`:

* no attributes (`signapk`, and `signapk_lite.py` here): it verifies the
  signature over the raw `CERT.SF` bytes — works;
* attributes present (`jarsigner`): it verifies over
  `getEncodedAuthenticatedAttributes()`, whose encoding does not match what
  `jarsigner` signed — `PackageParser` then reports
  `failed verification of META-INF/….SF` and ignores the package.

So `signapk_lite.py` builds `MANIFEST.MF`/`CERT.SF` (SHA1, Java's 72-byte line
wrapping) and signs `CERT.SF` with `openssl smime -sign -binary -noattr`.

## Evidence

See `work/2026-12-06a-issue4-term-signature.md`: the card with the
`jarsigner`-signed APK lost the package entirely in
`CYANO3DS/android-log.txt`, and the boot with this build shows the keyboard.

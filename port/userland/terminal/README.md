# Terminal: the landscape soft keyboard (AndroidTerm patch)

`build-ate.sh` is an **output-only development tool**: it reads an
explicitly given AndroidTerm APK, patches its smali so tapping the terminal
in the port's landscape-only 320x240 display brings up LatinIME, signs the
result with an explicitly given key, and writes one standalone APK to
`--out`. It never reads from or writes to any disk image, has no
image-bake mode, and never extracts a signing key from an image. It is not part of the
release image path (packaging never calls it).

For a normal card you do not need this tool at all: the framework source
fix (`port/scripts/fix-cm7-ime.py` on CM7, `fix-cm6-ime.py` on CM6, both
applied by `apply-cm*-device.sh` before `make`) makes
`InputMethodService.onEvaluateFullscreenMode()` return false, so the stock
AndroidTerm from the product build shows the inline keyboard. This tool
exists only for experimenting with the app-level patch
(`IME_FLAG_NO_FULLSCREEN` in `EmulatorView`) on a standalone APK.

## Fullscreen IME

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

All inputs are explicit files — nothing is read from an image:

```bash
port/scripts/build-smali-jar.sh        # tools/smali.jar (dev-only)
port/scripts/build-baksmali-jar.sh     # tools/baksmali.jar (dev-only)
port/userland/terminal/build-ate.sh \
    --source-apk path/to/AndroidTerm.apk \
    --key  $CM7_DIR/build/target/product/security/testkey.pem \
    --cert $CM7_DIR/build/target/product/security/testkey.x509.pem \
    -o out/AndroidTerm.apk
```

`--source-apk APK` (the stock APK from your own product build, e.g.
`out/target/product/nintendo3ds/system/app/AndroidTerm.apk`),
`--key PEM` and `--cert PEM` are required; `-o/--out` defaults to
`<repo>/out/AndroidTerm.apk`. The signing key/cert must match the source
APK's own signing certificate (for a CM7 product build, that tree's
`build/target/product/security/testkey.*`), because `PackageManager`
compares the certificate of a replacement with the installed package: a
different key is ignored ("signatures do not match") and the package's data
is wiped. The script refuses a key whose fingerprint differs from the
source APK's.

The output APK is a plain file: install/copy it like any other APK (e.g.
drop it in `CYANO3DS/` on the card). Nothing is baked into `system.img`;
the release images get their keyboard behaviour from the framework source
fix instead.

## Signing requirements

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

A `jarsigner`-signed APK lost the package entirely in
`CYANO3DS/android-log.txt`; a signature made with this script keeps the
keyboard after boot.

# SysTest — an on-device probe for the Cyano3DS port

`SysTest.apk` is a Droid-Info-style report app that runs on **both** images of
this port: CM6/Froyo (Old 3DS, API 8) and CM7/Gingerbread (New 3DS, API 10).
`droidinfo.apk` needs 2.3+, so it cannot be installed on CM6 at all — that is
why this exists.

It draws its own text (no layouts, no aapt), reads `/proc`, `/sys`,
`/dev/input`, the sensor HAL, power_supply, ALSA, and prints live accel/gyro
values with a PASS/FAIL verdict. Everything is written to **logcat tag
`SYSTEST`** and to **`/sdcard/systest.log`** (the only channels that work on
hardware — no adb, no serial).

Pages (Left/Right or tap the top/bottom strip to switch, Up/Down scrolls,
A/Enter beeps + reloads, Y restarts the gyro test):

```
BUILD CPU MEM DISPLAY SENSORS STORAGE POWER AUDIO INPUT GL CAMNET
```

## Build

```bash
port/userland/systest/build.sh                      # -> port/userland/systest/out/SysTest.apk
port/userland/systest/build.sh --check /path/to/cm7-framework.jar
```

`JDK_DIR` points at a JDK when `javac` is not on PATH; `FRAMEWORK_JAR_DIR`
points at the `*-framework.jar` files that `dexcheck.py` checks against.

No aapt/android.jar on the host, so the pipeline is javac (against hand-written
compile-only stubs) → d8 → hand-built binary AXML manifest → zip → SHA-1 v1
signature with an attribute-free PKCS#7 (Gingerbread's verifier rejects JDK
21's SignerInfo). `tools/dexcheck.py` then checks every framework member the
dex references against each `*-framework.jar` it can find, which is
the cheap replacement for a 6-minute boot per `NoSuchMethodError`.

Two traps that cost a hardware boot each:

* **`static final` in a stub gets inlined** — a stub field the image supplies at
  runtime must be plain `static`, or the dex carries the placeholder instead of
  reading `android.os.Build.RELEASE`. Only true API constants may be `final`.
* **The APK must contain a `resources.arsc`** even though the app ships no
  resources. `build.sh` generates a minimal one with `tools/mkres.py`
  automatically. Without it CM7 assigns the app an asset cookie with no
  ResTable block (the TMobile theme engine reworks AssetManager) and the
  framework's own decor-layout inflate dies in
  `AssetManager.getPooledString` → `Unable to start activity`. Froyo tolerates
  the missing arsc, so the CM6 emulator run looks fine and hides the bug.

## Run it on the card (no console needed)

```bash
cp out/SysTest.apk /media/<card>/CYANO3DS/
: > /media/<card>/systest.auto        # card root == guest /sdcard
```

Boot. init binds `CYANO3DS/*.apk` over `/system/app`; the `AutoStart` receiver
sees `BOOT_COMPLETED` plus `systest.auto`, starts the activity in AUTO mode,
which walks all pages by itself and writes `/systest.log` on the card root.
Delete `systest.auto` to make the receiver inert — the app then only runs when
tapped in the launcher.

`CYANO3DS/dexopt-results.txt` and `CYANO3DS/android-log.txt` are where a failed
launch shows up (`OperatingSystem`/`dexopt` lines, `FATAL EXCEPTION`).

## Layout

```
AndroidManifest.xml        source of truth; tools/mkmanifest.py -> binary AXML
src/                       the app (SysTest, SysView, Probes, Report, AutoStart)
stubs/                     compile-only android.* / javax.* API-8 stubs
tools/{mkmanifest,axml,mkres,dexcheck,pminstall,emu}.py
systest-watch.sh           optional card-side launcher for emulator runs
```

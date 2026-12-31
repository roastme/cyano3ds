# Installing on a New Nintendo 3DS

Target: **New 3DS / New 3DS XL / New 2DS XL** with **boot9strap** (or another
bootloader) and **fastboot3DS** or **Luma3DS** installed.

Android runs on the **bottom screen**; the top screen stays the Linux console,
where the kernel messages appear.

> **Old 3DS / CM6.** This guide describes the CM7.2 (New 3DS) card.  The
> CyanogenMod 6 (Android 2.2) card uses the same steps with different names:
> `Cyano3DS-CM6.firm`, `linux/nintendo3ds_ctr.dtb`, `out/cm6-installer/` and
> `Cyano3DS-Install-CM6.firm`.  Build/stage it with `ANDROID_FLAVOR=cm6`; see
> [CM6.md](CM6.md).

> **Read this first.** Cyano3DS boots a FIRM payload from the SD card and does
> not write to the NAND. Even so, before you start:
>
> - open the fastboot3DS menu and make a **NAND backup** (*Miscellaneous…* →
>   *Backup NAND*);
> - make sure one boot slot still points at your normal `boot.firm` (Luma3DS).
>   You will use it to get back.

## In this guide

1. Assemble the card contents and copy them to the SD card (sections 1–2).
2. Run the ext4 installer once — required since 0.3.0 (section 2); optional
   partition-manager mode for card maintenance (section 2, below).
3. Boot Android and what to expect on first boot (sections 3–4).
4. Logs, installing apps, where `/data` lives, sleep and diagnostics
   (sections 5–8).
5. Troubleshooting (section 9).

## 1. Assemble the card contents

Build the port (see [BUILD.md](BUILD.md)), then assemble the staging tree:

```bash
bash port/scripts/mksd.sh --with-android     # -> out/sd/
```

`out/sd/` contains:

```
Cyano3DS.firm                      the payload fastboot3DS boots
linux/zImage                         kernel
linux/nintendo3ds_ktr.dtb            device tree (New 3DS / XL / New 2DS XL)
linux/arm9linuxfw.bin                ARM9 firmware
linux/initramfs.cpio.gz              boot stage (must stay below 8 MiB)
android/system.img                   CM7.2 /system seed (copied into the ext4 partition by the installer)
android/data.img                     /data seed (optional)
```

`mksd.sh` is verify-only: before staging it runs the read-only
`verify-system-img.py` on the system image and **refuses** any image
without the Cyano3DS source-build stamp/markers (su, installd marker,
HALs, …), printing a rebuild-from-source message. There is no supported
way to patch an old/prebuilt image into shape any more — rebuild it from
patched source (`apply-cm*-device.sh` before `make`, then the package
step), or use the packaged images from the GitHub Actions CM6/CM7
workflows ([BUILD.md](BUILD.md#ci-builds-github-actions)). Those
workflows supply `system.img`/`data.img` + the `cm*-init/` boot stage;
the kernel, DTB, firmware, FIRM and initramfs above still come from the
local build steps in [BUILD.md](BUILD.md). (`ALLOW_EMPTY_ANDROID=1` stages
an intentionally empty placeholder instead of a real image — test-only, for
checking the card layout, never for a card you boot.)

## 2. Copy it to the card

Copy the **contents of `out/sd/` to the root of the SD card's FAT32
partition**, merging with what is already there (Luma3DS, the `luma/` folder,
your games). Existing files are left alone.

```
SD root/
├── boot.firm                <- your normal CFW, untouched
├── luma/                    <- existing
├── Cyano3DS.firm          <- new
└── linux/                   <- new
    ├── zImage
    ├── nintendo3ds_ktr.dtb
    ├── arm9linuxfw.bin
    └── initramfs.cpio.gz
```

### Required: the ext4 partition

0.3.0 boots Android only from a real ext4 partition on the card.  It holds
`/system` and `/data`; the FAT32 partition stays first and keeps what the 3DS
itself needs (and Android's external storage), so games, photos and the
`linux/` + `android/` files are untouched.  CM6 on the Old 3DS needs less
space than CM7 on the New 3DS.

Build the installer after the normal build:

```bash
bash port/scripts/build-installer.sh /path/to/src out
# -> out/installer/, out/Cyano3DS-Install.firm

# Old 3DS / CM6:
ANDROID_FLAVOR=cm6 bash port/scripts/build-installer.sh /path/to/src out
# -> out/cm6-installer/, out/Cyano3DS-Install-CM6.firm
```

Copy the `installer/` directory (for CM6: `cm6-installer/`, renamed to
`installer/` on the card) and the installer FIRM to the root of the SD card's
FAT32 partition, next to the normal FIRM and `linux/`.  Then boot the
installer FIRM **once** (fastboot3DS: *Boot from file…*).  On the top screen:

1. it asks how much space Android should get: 192, 256, 320, 384, 512, 768 or
   1024 MiB (the default — 512 on CM7, 384 on CM6 — is marked).  D-pad
   UP/DOWN choose, A uses the highlighted size, B keeps the default, and with
   no key press the default is used after 30 seconds.  More space means more
   room for apps and settings; less leaves more FAT32 space for games and
   photos.  A card file `CYANO3DS/install-size` holding a number skips the
   question (automation);
2. it asks whether to install at all: `Install Android on this card?` with
   A = install, B = cancel.  **Nothing on the card is changed when it is
   cancelled**, and a timeout also cancels, so booting the installer FIRM by
   accident cannot repartition the card.  On a re-run (the partition already
   exists) the same question names the existing size and says that `/system`
   is refreshed while `/data` is kept.  A card file `CYANO3DS/install-yes`
   skips the question for automation;
3. it asks whether to check the card against `installer/SHA256SUMS` (A
   checks, B skips, and no key press checks after 30 seconds).  The check
   reads the chosen ext4 image, `production-initramfs.cpio.gz`,
   `android/system.img` and, when present, `android/data.img`, `linux/zImage`
   and the device tree.  A mismatch stops it before anything is written, and
   usually means the card mixes two releases.  Hashing `system.img` on the
   268 MHz ARM11 is the slowest step, which is why it is asked; a card file
   `CYANO3DS/install-skip-verify` skips the question for automation or
   deliberately modified bring-up cards;
4. it shrinks the FAT32 partition in place and adds the chosen ext4 partition
   after it (no file is moved, and it refuses if a file would be cut off);
5. it writes the matching ext4 filesystem and copies `android/system.img`
   into `/system`;
6. it creates `/data`, then installs the normal initramfs as
   `linux/initramfs.cpio.gz`;
7. it powers off.

After that, boot the normal `Cyano3DS.firm`.  `/data` is now persistent: a
power cut or a yanked card loses only unflushed writes, not the last minute of
settings.  The FAT partition is still Android's external storage
(`/mnt/sdcard`), so the Camera, Gallery and Music apps behave as before.

A card **without** the ext4 partition boots only as far as a top-screen
message telling you to run the installer, then powers off.  The old FAT-only
boot (`/system` a loop image, `/data` a RAM tar) still exists for bring-up: a
card file `CYANO3DS/allow-fat-boot` selects it, and the log says so.  Losing
up to a minute of settings on a power cut is why 0.3.0 does not use it by
default.

Timing: the installer decompresses the whole ext4 image straight onto the new
partition, which is the slow part (a minute or two for CM7's 512 MiB; CM6's
384 MiB image is similar).  The top screen shows `writing ext4 image`.
The *first* Android boot afterwards re-optimises the system apps into the empty
`/data/dalvik-cache` and is slow as well; from the second boot on the odex
cache and all settings are read from the card, so the boot is much shorter
and nothing is re-run.

The installer is re-runnable.  It keeps an existing `/data` and refreshes
`/system`; it never moves FAT file data.  The one exception is switching to
an older Android release (CM7 API 10 to CM6 API 8): the existing `/data` is
incompatible, so before replacing anything the installer shows a
`WARNING: Android downgrade` question.  Choosing `Erase /data and downgrade`
wipes `/data` (apps, settings and saves are lost); the default, B, or a
timeout cancels and leaves the card unchanged.  Same-SDK refreshes and
upgrades keep `/data`.  `CYANO3DS/install-yes` accepts the wipe for
automation.  It needs roughly the chosen ext4
size plus 512 MiB of free card space (~1.1 GiB for the CM7 default, ~0.9 GiB
for CM6) and leaves at least 512 MiB free in FAT.  On a re-run the existing
partition keeps its size.  If it cannot satisfy that, it changes nothing and
writes the reason to `CYANO3DS/install.log`.
If it stops after writing the partition table but before creating
`/dev/vda2`, reboot and run it again: the second run skips the partitioning
step.

### Partition manager mode

The same installer FIRM has a partition-manager mode for inspecting and
maintaining the card. Boot `Cyano3DS-Install.firm` and press **B** at the first
prompt:

```
Cyano3DS installer
Boot which mode?
A = install / update
B = partition manager
no key: install in 30s
```

A or no key keeps the normal install/update flow above. To enter the partition
manager directly (scripted or repeated use), put an empty file
`CYANO3DS/partition-manager` on the card.

The manager works before Android starts, with the FAT32 partition unmounted and
raw block access to the whole card. Each loop first prints a status report to
the top screen and to `CYANO3DS/partmgr.log`:

- card size (total sectors);
- MBR entries with type, start LBA, size and type name (`FAT32`, `ext4`,
  `other`);
- FAT32 volume size and free space (free clusters and highest allocated
  cluster, scanned from the FAT);
- ext4 size, used/free space and volume label;
- a **read-only** ext4 check result (`ext4 check: clean`, or the problems
  found).

It checks the ext4 superblock and group descriptors without writing anything:
magic, feature flags supported by the 5.11 kernel, clean/error flags, block and
inode counts, group descriptor pointers and free-count agreement. This is the
on-device first pass of `e2fsck -fn`, not a full fsck: bitmaps, inode tables,
directory trees and the journal are not traversed. To fully check or **repair**
a filesystem (`e2fsck -fn` / `e2fsck -fy` on the PC), put the card in a card
reader (or dump partition 2 to an image) and run e2fsck there.

The action menu (UP/DOWN choose, **A** runs the highlighted action, **B** or a
60 s timeout exits and powers off) offers:

| Action | What it does |
| --- | --- |
| Verify card checksums | Checks every file listed in `installer/SHA256SUMS` against the card; a mismatch stops before any write (slow on the ARM11: hashes all shipped ext4 images and `android/system.img`). |
| Refresh /system | Checks ext4 read-only, then runs the normal update path: refreshes `/system` from `android/system.img` and keeps `/data`. Requires its own A confirmation. |
| Check ext4 (read-only) | Prints the detailed ext4 check verdict; writes nothing. |
| Wipe / reformat ext4 | Erases `/system` **and `/data`**, writes the matching empty ext4 image, refreshes `/system` and seeds `/data`. Requires its own A confirmation. |
| Recreate ext4 at size | Picks a shipped size (192, 256, 320, 384, 512, 768 or 1024 MiB), then deletes the ext4 entry and recreates it at that size with `ctr-part -r` (FAT stays first, no file is moved), writes the matching ext4 image, refreshes `/system` and seeds `/data`. Requires its own A confirmation. |
| Delete ext4 partition | Removes the ext4 MBR entry and restores the FAT32 volume and MBR entry 1 to the end of the card, so the card is FAT-only again; `/data` becomes unreachable. Requires its own A confirmation. |
| Power off | Syncs, unmounts and powers off. |

Every destructive action asks for a second, explicit **A** confirmation showing
what will be lost, and **B** or a 30 s timeout cancels with the card unchanged.
Before any image write or `/system` refresh the release files are re-checked
against `installer/SHA256SUMS`, and `ctr-part -r` refuses (changing nothing) if
a FAT file would be cut off, fewer than 512 MiB would remain free on FAT, or
the FAT table cannot address the restored volume.

**Limits (v1).** Data-preserving ext4 grow/shrink is not supported: FAT32 must
stay first and ext4 last, so changing the ext4 boundary without erasing `/data`
would require moving FAT file data or a backup/restore pass. Wipe, recreate and
delete all lose `/data` — back up anything you want to keep first. Recreate
only offers sizes for which `installer/` ships an `ext4-<size>.img.gz`; use the
installer directory from the same release as the card.

**Installing APKs.**  The image is built from source with a patched
`installd` whose dexopt child keeps root (applied by
`apply-cm*-device.sh` before the build), so an APK opened in the file
manager or PackageInstaller installs normally.  On an ext4 card the app and its odex survive reboots; on a FAT-only
bring-up card `/data` is the RAM snapshot.  Dropping APKs in `CYANO3DS/` and
rebooting still works.

## 3. Boot it

1. Power off, insert the card, then power on **while holding HOME** to enter
   the fastboot3DS menu.
2. Either:

   **As a boot slot (recommended)** — *Boot setup…* → *Setup [slot N]…* →
   *Select [slot N] firm* → navigate to `/Cyano3DS.firm` and press A →
   *Set [slot N] keycombo* and hold the buttons you want (**hold DOWN (D-pad)**
   is a good choice) → B → B → *Continue boot*.

   **Or ad-hoc** — *Boot from file…* → `/Cyano3DS.firm`.

From then on, hold **DOWN** while powering on to boot Android; power on
normally to get your normal system back.

If fastboot3DS refuses the payload, put the same file in `luma/payloads/` and
hold **START** at power-on to use Luma3DS' chainloader.

## 4. First boot

1. Both screens glitch for a few seconds. The **top screen** becomes the Linux
   console and shows the boot log as it happens. The **bottom screen** stays
   on the display self-test only on diagnostic boots (a file named `diag`
   in `CYANO3DS/` on the card), which also page the boot log there.
2. The boot stage installs any APKs in `CYANO3DS/`, mounts `/system` (from the
   image, or from the ext4 partition if the installer was used), seeds
   `/data`, pre-optimises the system apps and starts Android's `init` as a
   child (not PID 1, so a crash cannot panic the kernel).
3. The **bottom screen** becomes the Android UI: ADWLauncher, the status bar
   and the notification shade.

The first boot is slow either way — Dalvik pre-optimises the whole system
and `PackageManager` scans every package. A couple of minutes is normal.
Where the optimised cache lives depends on the card:

- **ext4 card (normal since 0.3.0):** the cache stays in
  `/data/dalvik-cache` on the ext4 partition, so later boots reuse it
  directly.
- **FAT-only bring-up card:** `/data` is RAM, so the boot stage saves the
  cache to `android/dalvik.tar` on the card and restores it next boot.

**Do not power off while the top screen is counting packages.**

## 5. Logs

The boot stage writes to `CYANO3DS/` on the card:

```
CYANO3DS/init.log            what the boot stage did (mounts, APK installs, …)
CYANO3DS/kmsg.log            kernel log, streamed from /dev/kmsg
CYANO3DS/android-log.txt     Android liblog via logdump
CYANO3DS/dmesg-at-init.log   kernel log up to init
CYANO3DS/dmesg-at-end.log    kernel log at the end of the boot
CYANO3DS/lastboot/           the previous boot's logs
```

Power off, put the card in a PC and read them there. To go back to the normal
system: power off, power on holding **HOME**, and pick the slot that points at
`boot.firm`.

## 6. Installing apps

Drop an APK into `CYANO3DS/` on the card and reboot. The boot stage:

1. binds every `CYANO3DS/*.apk` over `/system/app/NAME.apk`;
2. extracts the APK's own bundled `lib/armeabi/*.so` onto the card
   (`android/apklib/NAME/`) and bind-mounts them into `/system/lib`, so the
   libraries take no RAM;
3. pre-optimises the app so it is ready when the launcher lists it.

A separate `.so` on the card is not needed (a card `.so` still overrides the
one inside the APK). Use `armeabi` (ARMv5/ARMv6) builds — `armeabi-v7a` will
not run on the ARM11.

Apps are installed, not auto-launched: open them from the launcher.

## 7. Where your settings live (`/data`)

On the ext4 card made by the installer, `/data` is a
normal ext4 directory: settings, accounts, Wi-Fi networks and installed apps
survive a reboot or a power cut, and there is no tar snapshot to save. The RAM
`/data` path (a FAT-only bring-up card with `CYANO3DS/allow-fat-boot`) still
saves `android/data-cm7.tar` (settings, accounts, Wi-Fi networks, app data) and
`android/data-cm7-apps.tar` (apps installed from inside Android) every 60 s
when something changed, before the console sleeps on lid close, and on a
power-button shutdown, and restores both at boot; a forced power-off loses at
most the last minute.

The card is also Android's external storage (`/mnt/sdcard`): the Camera saves
to `DCIM/Camera`, and the Gallery and Music apps find files there.

## 8. Sleep, screen timeout and diagnostics

**Sleep:** Android owns sleep, the screen and the lock screen, but automatic
screen-off/lock and lid close sleep are **off by default**
(`screen_off_timeout=-1`, never auto-sleep/lock; `lid_enabled=0` at boot).
To opt in, use the stock **Settings → Cyano3DS**
screen (or stock Display → Screen timeout); changes are stored in
`Settings.System` `cyano3ds_*` keys and apply on the **next restart**. Once a
timeout is enabled it blanks both panels and shows the stock slide lock screen;
POWER, HOME, L and a lid open wake to that lock screen. Touch does not wake
(stock Android behaviour). When lid sleep is enabled, closing the lid reports
`SW_LID` to Android, which turns the screen off and locks it; opening it wakes
it. The lid sensor is then armed (`lid_enabled=1`) about 15 s after Android
reports `bootCompleted`, so a lid shut during boot cannot sleep the console
before it is ready.

**Suspend depth:** light screen-off sleep is the only safe/enabled suspend
mode. Deep whole-system (PDN) sleep (`ctr_deep_sleep=1`,
`cyano3ds_suspend_mode`) is **disabled and not safe yet**: real Kernel11 puts
FCRAM into self-refresh through `PDN_FCRAM_CNT` before PDN sleep and restores
it on wake; without that, hardware testing corrupted RAM (kernel `Bad page
map`/`Bad swap file entry`, random app SIGSEGVs, then a fatal kernel
exception). Deep PDN also woke ~10 ms after entry on the MCU line, and its
panel reset order made the panel I2C power-off fail with `-EIO`. init ignores
a non-light `cyano3ds_suspend_mode` choice. `CYANO3DS/selftest.txt` reports
which mode is active and counts deep vs light sleeps.

**Android wakelocks are real.** The kernel provides `/sys/power/wake_lock`,
`/sys/power/wake_unlock` (the mainline wakeup-source interface, configured for
Android's millisecond timeout unit) and a truthful `/sys/power/state`; the
initramfs does not overlay them with a tmpfs. A held lock blocks suspend: the
panels still go dark but the CPU stays up until the last lock is released.
Reading `state` lists `freeze mem`; writing `mem` requests a real suspend,
which a held lock also refuses. `wait_for_fb_sleep`/`wait_for_fb_wake` remain
the kernel's early-suspend handshake with SurfaceFlinger. Before each real
suspend the kernel calls `/bin/presuspend` (installed in the lid driver's
`presuspend_hook`): it flushes the card logs and `/data` with the same 120 s
bound as before, and holds no wake lock. Android's power menu ends in
`/bin/pre-shutdown`, which flushes logs/data, syncs and powers off without a
second `ACTION_SHUTDOWN` broadcast or process-kill loop.

**Screen timeout:** automatic screen-off/lock is opt-in. Fresh and upgraded
boots default `screen_off_timeout` to `-1` (never auto-sleep/lock, like
pre-beta4 / Horizon) unless you choose a timeout in **Settings → Cyano3DS**
(or stock Display → Screen timeout), which applies on the next restart via
`Settings.System cyano3ds_screen_timeout`. A one-time migration marker,
`/data/.cyano3ds_screen_awake`, prevents re-applying the `-1` default over an
explicit user timeout; a timeout chosen in Settings is sticky across boots.
For bring-up or a temporary override, put milliseconds in
`CYANO3DS/screen-timeout`, e.g. `120000` (or `-1` for never). Precedence is
card flag > `Settings.System cyano3ds_screen_timeout` > `-1` default; the
removable card override is not made sticky. Values are validated (`-1` or
`1`..`2147483647`); anything else is ignored and logged. The value is written
to `settings.db` before Android starts when the DB exists, and after
`bootCompleted` on a fresh first boot. Charging does not block sleep:
`stay_on_while_plugged_in` is reset to `0` once; afterwards you can enable
stay-awake in Settings and it is left alone on later boots.

**Diagnostics:** about two minutes after Android starts, the boot stage writes
`CYANO3DS/selftest.txt`, a PASS/FAIL report on lid sleep, Wi-Fi, audio,
cameras, motion sensors, storage, `/data` saving and screen timeout. It
reports the settings source (`CYANO3DS/` card flag, Settings.System key or
built-in default) and the new expectations: lid sleep disabled by default,
no sleeps this boot when the timeout is `-1`, and light screen-off sleep as the
only valid suspend mode (deep PDN fails). It is written section by section, so
pulling the card early keeps whatever had been checked by then. The top screen
shows Android's warnings and errors live; the Cyano3DS settings screen exposes
console log level, `diag` boot probes and the selftest toggle, and card flags
`CYANO3DS/console-log` (a logcat level letter `V D I W E F`),
`CYANO3DS/noconsolelog`, `CYANO3DS/diag` and `CYANO3DS/noselftest` remain
bring-up/rescue overrides.

## 9. Troubleshooting

| Symptom | Likely cause |
| --- | --- |
| Both screens stay dark | Wrong or missing DTB, or the payload never ran — check the file names under `/linux/` |
| Bottom screen never leaves the boot log | Android did not reach SurfaceFlinger; read `CYANO3DS/init.log` and `android-log.txt` |
| Touch lands in the wrong place | Create an empty `CYANO3DS/calibrate` file on the card and boot: tap the five crosses on the bottom screen. |
| An app installs but crashes on launch | It calls APIs newer than API 10, or needs `armeabi-v7a` |
| `UnsatisfiedLinkError` on launch | The APK is missing its `lib/armeabi/*.so` |
| Boot hangs before the initramfs messages | `initramfs.cpio.gz` is larger than 8 MiB, or the card is not readable |
| Screen will not wake after timeout | Press POWER, HOME or open the lid — you should see the stock lock screen. Touch does not wake by design. If POWER is ignored, check `/system/usr/keylayout/qwerty.kl` has `POWER WAKE` and read `CYANO3DS/android-log.txt`; see [CM7.md](CM7.md#input-and-the-screen) |

#!/usr/bin/env python3
# fix-cm-init-rc.py - apply the 3DS init.rc deltas to the *source* file
#                     system/core/rootdir/init.rc (CM6 / CM7 / CM9).
#
# The build system copies rootdir/init.rc verbatim into the ramdisk
# ($RAMDISK/init.rc) unless the device provides its own, so patching the
# source here makes the built ramdisk correct: build-cm*-source.sh then
# copy init/init.rc/default.prop unchanged (packaging only, no edits).
#
# The transforms preserve the behaviour of the former post-build
# init.rc staging in build-cm6-source.sh / build-cm7-source.sh /
# build-cm9-source.sh, per flavor:
#
#   cm6: ANDROID_CACHE=/data; comment yaffs2/yfs2/rootfs-remount mounts
#        and apanic copy/writes; force panic_on_oops=0 (so an oops cannot
#        kill kmsgdump before it streams the oops head to the card) and
#        panic=0 (no reboot loop on a fatal panic); drop
#        ueventd/dbus/bluetoothd services and their starts, and actions
#        left empty; servicemanager runs as root, not critical; append
#        the Froyo 3DS on init/on boot + Wi-Fi services.
#   cm7: ANDROID_CACHE=/data; comment yaffs2/yfs2/ext4/squashfs/rootfs
#        mounts, apanic, hung_task and lowmemorykiller writes; drop
#        ueventd/dbus/bluetooth*/flash_recovery/setup_fs services and
#        their starts; servicemanager/media run as root; comment the
#        stock adbd service and adb property triggers (replaced by the
#        [3ds] Wireless ADB TCP-only block in the additions); drop actions
#        left empty; append the CM7.2 3DS sections (incl. media_mounted).
#   cm9: mechanical subset only (CM9 is parked): comment
#        yaffs2/yfs2/ext4/squashfs/rootfs mounts, apanic, hung_task and
#        lowmemorykiller writes; drop the same services plus ril-daemon;
#        servicemanager/media run as root; drop empty actions; append
#        the ICS 3DS on init/on boot/on post-fs sections and, if absent,
#        the ICS-class wpa_supplicant/dhcpcd_wlan0 services.  No
#        ANDROID_CACHE rewrite (ICS does not need it).
#
# Idempotent via [3ds] markers / the additions headers: a second run
# leaves the file byte-identical.  Refuses unknown source (no on init /
# servicemanager / cache export / mount anchors and no markers).
#
# Usage:
#   python3 port/scripts/fix-cm-init-rc.py <CM_DIR> <cm6|cm7|cm9>

import pathlib
import re
import sys

HEADERS = {
    "cm6": "Android-3DS port additions (Froyo)",
    "cm7": "Android-3DS port additions (CyanogenMod 7.2, source build)",
    "cm9": "Android-3DS port additions (CyanogenMod 9.1 / ICS, source build)",
}

CM6_ADDITIONS = '''
# ---------------------------------------------------------------------------
# Android-3DS port additions (Froyo)
# ---------------------------------------------------------------------------

on init
    # [3ds] keep oopses non-fatal so kmsgdump can stream the oops head
    # to the card, and never auto-reboot on a panic: leave the diagnostic
    # screen and card logs intact so a clean POWER press recovers.
    write /proc/sys/kernel/panic_on_oops 0
    write /proc/sys/kernel/panic 0
    # Android kernel interfaces.  /dev/binder and /dev/ashmem are misc devices
    # and the port's initramfs already created them; keep them world-accessible
    # for zygote's non-root GC mark-stack open.
    chmod 0666 /dev/binder
    chmod 0666 /dev/ashmem
    chown system log /dev/log/main
    chown system log /dev/log/events
    chmod 0662 /dev/log/main
    chmod 0662 /dev/log/events
    # Android's display is the bottom screen, which the kernel exposes as fb1
    # (fb0 is the kernel console on the top screen).
    mkdir /dev/graphics 0755 root root
    symlink /dev/fb1 /dev/graphics/fb0
    symlink /dev/fb0 /dev/graphics/fb1
    chmod 0666 /dev/fb0
    chmod 0666 /dev/fb1
    # input: touchscreen + buttons, all evdev
    chmod 0660 /dev/input/event0
    chmod 0660 /dev/input/event1
    chmod 0660 /dev/input/event2
    chmod 0660 /dev/input/event3
    chmod 0660 /dev/input/event4
    chmod 0660 /dev/input/event5
    chown root input /dev/input/event0
    chown root input /dev/input/event1
    chown root input /dev/input/event2
    chown root input /dev/input/event3
    chown root input /dev/input/event4
    chown root input /dev/input/event5
    # the property has to be set before zygote reads it
    setprop dalvik.vm.heapsize 32m
    setprop ro.sf.lcd_density 120
    setprop ro.hardware ctr

on boot
    setprop ro.sf.lcd_density 120
    setprop ro.hardware ctr
    setprop wifi.interface wlan0
    mkdir /data/misc/dhcp 0777 dhcp dhcp
    chmod 0777 /data/misc/dhcp
    # wpa_ctrl_open() binds its client socket here; without the directory
    # every connect fails with ENOENT and Wi-Fi never gets past "Turning on"
    mkdir /data/misc/wifi/sockets 0770 wifi wifi
    chmod 0770 /data/misc/wifi/sockets

# ---------------------------------------------------------------------------
# Wi-Fi: Atheros AR6014G on SDIO, driven by the in-kernel ath6kl (cfg80211 +
# CFG80211_WEXT), so Froyo's wpa_supplicant_6 runs with the "wext" driver.
# The control socket must be wpa_<ctrl_interface> (wpa_ctrl.c / wifi.c).
# dhcpcd is started by libnetutils as "dhcpcd:wlan0" (ctl.start with dynamic
# args, which Froyo's init only accepts for oneshot services); mkinitramfs.sh
# swaps /system/bin/dhcpcd for /bin/dhcpcd_wlan0.sh, the root-side property
# publisher that also starts the real dhcpcd (see N3DS_CM7_DHCP_PROPERTY_PUBLISHER).
# ---------------------------------------------------------------------------
service wpa_supplicant /system/bin/wpa_supplicant -Dwext -dd -K -t -iwlan0 -c/data/misc/wifi/wpa_supplicant.conf
    socket wpa_wlan0 dgram 660 wifi wifi
    disabled
    oneshot

service dhcpcd /system/bin/dhcpcd -dd -f /system/etc/dhcpcd/dhcpcd.conf
    disabled
    oneshot
'''

CM7_ADDITIONS = '''
# ---------------------------------------------------------------------------
# Android-3DS port additions (CyanogenMod 7.2, source build)
# ---------------------------------------------------------------------------

on init
    # [3ds] keep oopses non-fatal so kmsgdump can stream the oops head
    # to the card, and never auto-reboot on a panic: leave the diagnostic
    # screen and card logs intact so a clean POWER press recovers.
    write /proc/sys/kernel/panic_on_oops 0
    write /proc/sys/kernel/panic 0
    chmod 0666 /dev/binder
    chmod 0666 /dev/ashmem
    chown system log /dev/log/main
    chown system log /dev/log/events
    chmod 0662 /dev/log/main
    chmod 0662 /dev/log/events
    mkdir /dev/graphics 0755 root root
    symlink /dev/fb1 /dev/graphics/fb0
    symlink /dev/fb0 /dev/graphics/fb1
    chmod 0666 /dev/fb0
    chmod 0666 /dev/fb1
    chmod 0660 /dev/input/event0
    chmod 0660 /dev/input/event1
    chmod 0660 /dev/input/event2
    chmod 0660 /dev/input/event3
    chmod 0660 /dev/input/event4
    chmod 0660 /dev/input/event5
    # ALSA nodes for the CSND/TSC2117 card (created by the port's /init).
    chmod 0666 /dev/snd/controlC0
    chmod 0666 /dev/snd/pcmC0D0p
    chmod 0666 /dev/snd/timer
    chown root input /dev/input/event0
    chown root input /dev/input/event1
    chown root input /dev/input/event2
    chown root input /dev/input/event3
    chown root input /dev/input/event4
    chown root input /dev/input/event5
    setprop dalvik.vm.heapsize 64m
    setprop dalvik.vm.heapgrowthlimit 64m
    setprop dalvik.vm.dexopt-data-only 1
    setprop ro.sf.lcd_density 120
    setprop ro.hardware nintendo3ds

on boot
    setprop ro.sf.lcd_density 120
    setprop ro.hardware nintendo3ds

# on post-fs runs after every on init block.  CM7's do_mkdir() is a plain
# mkdir() that does not create parents, so creating the supplicant socket
# directory from on init failed with ENOENT (the stock on post-fs block above
# is what creates /data/misc/wifi) and wpa_ctrl_open() could not bind its
# client socket -- the framework then logged "Unable to open connection to
# supplicant on \"wlan0\"".  Create it here, after /data/misc/wifi exists.
on post-fs
    # wpa_supplicant/wpa_ctrl keep their private AF_UNIX sockets here
    mkdir /data/misc/wifi/sockets 0770 wifi wifi

# ---------------------------------------------------------------------------
# Wi-Fi: Atheros AR6014G on SDIO, driven by the in-kernel ath6kl (cfg80211 +
# CFG80211_WEXT), so wpa_supplicant_6 runs with the "wext" driver.  The
# control socket name must be wpa_<ctrl_interface> (see
# external/wpa_supplicant_6/.../ctrl_iface_unix.c and wifi.c).
# ---------------------------------------------------------------------------
service wpa_supplicant /system/bin/wpa_supplicant -Dwext -d -t -iwlan0 -c/data/misc/wifi/wpa_supplicant.conf
    socket wpa_wlan0 dgram 660 wifi wifi
    disabled
    oneshot

service dhcpcd_wlan0 /system/bin/dhcpcd -dd -f /system/etc/dhcpcd/dhcpcd.conf wlan0
    user root
    group dhcp inet
    disabled
    oneshot

service iprenew_wlan0 /system/bin/dhcpcd -n
    disabled
    oneshot

# The card is mounted by the bring-up init before Android starts, so vold
# reports it in "volume list" and MountService never broadcasts
# ACTION_MEDIA_MOUNTED; the external media database would stay empty (no Music
# library, empty Gallery).  Ask for the scan once the framework is up.  Kept
# in sync with the copy mkinitramfs.sh appends to a prebuilt init.rc.  The
# service name must be alphanumeric/underscore only (init rejects a hyphen).
on property:sys.boot_completed=1
    start media_mounted

# /system/bin/am is a shell script, and init execve()s the program directly
# ("cannot execve('/system/bin/am'): Exec format error"), so go through sh.
service media_mounted /system/bin/sh /system/bin/am broadcast -a android.intent.action.MEDIA_MOUNTED -d file:///mnt/sdcard
    user root
    group root
    oneshot
    disabled

# [3ds] Wireless ADB (TCP-only, disabled by default; root shell when enabled)
service adbd /sbin/adbd
    disabled
    user root
    group shell log input inet graphics sdcard_rw

on property:service.adb.tcp.port=5555
    start adbd

on property:service.adb.tcp.port=0
    stop adbd

on property:service.adb.tcp.port=-1
    stop adbd
'''

CM9_ADDITIONS = '''
# ---------------------------------------------------------------------------
# Android-3DS port additions (CyanogenMod 9.1 / ICS, source build)
# ---------------------------------------------------------------------------

on init
    # [3ds] keep oopses non-fatal so kmsgdump can stream the oops head
    # to the card, and never auto-reboot on a panic: leave the diagnostic
    # screen and card logs intact so a clean POWER press recovers.
    write /proc/sys/kernel/panic_on_oops 0
    write /proc/sys/kernel/panic 0
    chmod 0666 /dev/binder
    chmod 0666 /dev/ashmem
    chown system log /dev/log/main
    chown system log /dev/log/events
    chmod 0662 /dev/log/main
    chmod 0662 /dev/log/events
    mkdir /dev/graphics 0755 root root
    symlink /dev/fb1 /dev/graphics/fb0
    symlink /dev/fb0 /dev/graphics/fb1
    chmod 0666 /dev/fb0
    chmod 0666 /dev/fb1
    chmod 0660 /dev/input/event0
    chmod 0660 /dev/input/event1
    chmod 0660 /dev/input/event2
    chmod 0660 /dev/input/event3
    chmod 0660 /dev/input/event4
    chmod 0660 /dev/input/event5
    # ALSA nodes for the CSND/TSC2117 card (created by the port's /init).
    chmod 0666 /dev/snd/controlC0
    chmod 0666 /dev/snd/pcmC0D0p
    chmod 0666 /dev/snd/timer
    chown root input /dev/input/event0
    chown root input /dev/input/event1
    chown root input /dev/input/event2
    chown root input /dev/input/event3
    chown root input /dev/input/event4
    chown root input /dev/input/event5
    setprop dalvik.vm.heapsize 48m
    setprop dalvik.vm.heapgrowthlimit 32m
    setprop dalvik.vm.dexopt-data-only 1
    setprop ro.sf.lcd_density 120
    setprop ro.hardware nintendo3ds

on boot
    setprop ro.sf.lcd_density 120
    setprop ro.hardware nintendo3ds

# wpa_ctrl_open() binds a client socket under /data/misc/wifi/sockets; /data is
# already mounted here but the directory is not created by the generic rc.
on post-fs
    mkdir /data/misc/wifi/sockets 0770 wifi wifi
'''

CM9_WPA_SERVICE = '''
service wpa_supplicant /system/bin/wpa_supplicant -Dwext -iwlan0 -c/data/misc/wifi/wpa_supplicant.conf
    class late_start
    socket wpa_wlan0 dgram 660 wifi wifi
    oneshot
'''

CM9_DHCP_SERVICE = '''
service dhcpcd_wlan0 /system/bin/dhcpcd -dd -f /system/etc/dhcpcd/dhcpcd.conf wlan0
    class late_start
    oneshot
'''


def comment(m):
    return "# [3ds] " + m.group(0)


PANIC_OOPS = re.compile(
    r'(?m)^([ \t]*)(?:# \[3ds\] [^\n]*\n\1)?'
    r'write[ \t]+/proc/sys/kernel/panic_on_oops[ \t]+([01])[ \t]*$')


def fix_panic_on_oops(s):
    """Never turn an oops into a panic (panic_on_oops=0).

    AOSP/CM init.rc sets panic_on_oops=1.  On the 3DS the only log channel
    is the SD card, written by the kmsgdump userspace reader: an immediate
    panic stops every writer before the oops head reaches kmsg-oops.txt,
    leaving only the scrolled-off tail of the top-screen console.  Keep the
    oops non-fatal so the full dump is captured durably; genuine panics
    still stop the machine with the panic screen visible for diagnosis.
    Idempotent: a line already at 0 (and its comment) is left untouched.
    """
    def repl(m):
        if m.group(2) == "0":
            return m.group(0)
        ind = m.group(1)
        return (ind + "# [3ds] oops must not panic before kmsgdump"
                " streams the dump to the card\n"
                + ind + "write /proc/sys/kernel/panic_on_oops 0")

    return PANIC_OOPS.sub(repl, s)


def fix_servicemanager(s, drop_services=(), fix_media=False):
    """Comment dropped services + servicemanager/media user fixes.

    Same state machine as the former build-time staging (with the
    header reset the CM7/CM9 versions already had).
    """
    lines = s.splitlines(keepends=True)
    out, svc, dropped = [], None, []
    for ln in lines:
        if ln.startswith('service '):
            svc = ln.split()[1]
            if svc in drop_services:
                out.append('# [3ds] ' + ln)
                dropped.append('%s: disabled' % svc)
                continue
        elif ln and not ln[0].isspace() and not ln.startswith('#'):
            svc = None
        if svc == 'servicemanager' and ln.strip() == 'critical':
            out.append('# [3ds] ' + ln)
            dropped.append('servicemanager: critical removed')
            continue
        if svc == 'servicemanager' and ln.strip() == 'user system':
            out.append('# [3ds] ' + ln)
            dropped.append('servicemanager: user system -> root')
            continue
        if fix_media and svc == 'media' and ln.strip() == 'user media':
            out.append('# [3ds] ' + ln)
            dropped.append('media: user media -> root')
            continue
        if svc in drop_services:
            out.append('# [3ds] ' + ln)
            continue
        out.append(ln)
    return ''.join(out), dropped


def drop_empty_actions(s):
    def _is_header(ln):
        return (ln.startswith('on ') or ln.startswith('service ') or
                ln.startswith('import '))

    def _is_cmd(ln):
        t = ln.strip()
        return bool(t) and not t.startswith('#') and not _is_header(t)

    raw = s.split('\n')
    out, i, n, dropped = [], 0, len(raw), []
    while i < n:
        ln = raw[i]
        if ln.startswith('on '):
            j, ncmds = i + 1, 0
            while j < n and not _is_header(raw[j]):
                if _is_cmd(raw[j]):
                    ncmds += 1
                j += 1
            if ncmds:
                out.extend(raw[i:j])
            else:
                out.append('# [3ds] dropped empty action: ' + ln)
                dropped.append('empty action dropped: ' + ln)
            i = j
        else:
            out.append(ln)
            i += 1
    return '\n'.join(out), dropped


def comment_adbd_blocks(s, flavor_marker):
    """Comment CM7's stock adbd service + adb property triggers.

    Stock CM7 (system/core/rootdir/init.rc, gb-release-7.2) ships
    ``service adbd /sbin/adbd`` (disabled) plus triggers that would
    auto-start it (ro.kernel.qemu=1, persist.service.adb.enable=1) or
    ``restart adbd`` it on service.adb.tcp.port=5555/-1.  On this
    USB-less device adbd is TCP-only and off by default, so the stock
    declarations are commented out and replaced by the
    ``[3ds] Wireless ADB`` block in CM7_ADDITIONS (start on 5555,
    stop on 0/-1, never restart).  Skipped entirely when the additions
    header is already present: our own replacement block would
    otherwise match these patterns on a re-run.  Only the matched
    header/service lines and their indented option/command lines are
    commented; blank lines end a block, so surrounding lines (the
    next service, comments) are untouched.
    """
    if flavor_marker in s:
        return s, []
    on_headers = (
        'on property:ro.kernel.qemu=1',
        'on property:persist.service.adb.enable=1',
        'on property:persist.service.adb.enable=0',
        'on property:service.adb.tcp.port=5555',
        'on property:service.adb.tcp.port=-1',
    )
    lines = s.splitlines(keepends=True)
    out, dropped = [], []
    in_block = False
    for ln in lines:
        parts = ln.split()
        if len(parts) >= 2 and parts[0] == 'service' and parts[1] == 'adbd':
            out.append('# [3ds] ' + ln)
            dropped.append('adbd: stock service commented (replaced)')
            in_block = True
            continue
        hdr = ln.rstrip('\n').rstrip()
        if hdr in on_headers:
            out.append('# [3ds] ' + ln)
            dropped.append('adbd: stock trigger commented: ' + hdr)
            in_block = True
            continue
        if in_block:
            if ln.strip() == '':
                in_block = False
                out.append(ln)
                continue
            if ln and ln[0].isspace():
                out.append('# [3ds] ' + ln)
                continue
            in_block = False
        out.append(ln)
    return ''.join(out), dropped


def transform_cm6(s):
    s = s.replace('export ANDROID_CACHE /cache',
                  'export ANDROID_CACHE /data')
    s = fix_panic_on_oops(s)
    s = re.sub(r'(?m)^[ \t]*mount[ \t]+yaffs2[ \t]+.*$', comment, s)
    s = re.sub(r'(?m)^[ \t]*mount[ \t]+yfs2[ \t]+.*$', comment, s)
    s = re.sub(r'(?m)^[ \t]*mount[ \t]+rootfs[ \t]+rootfs[ \t]+/[ \t]+ro[ \t]+remount[ \t]*$',
               comment, s)
    s = re.sub(r'(?m)^[ \t]*(?:copy|write)[ \t]+/proc/apanic.*$', comment, s)
    drop_services = {"ueventd", "dbus", "bluetoothd", "hfag", "hsag",
                     "opush", "pbap", "map", "flash_recovery", "setup_fs"}
    s, dropped = fix_servicemanager(s, drop_services)
    s = re.sub(r'(?m)^[ \t]*start[ \t]+(ueventd|dbus|bluetoothd)[ \t]*$',
               comment, s)
    s, dropped2 = drop_empty_actions(s)
    dropped += dropped2
    if HEADERS["cm6"] not in s:
        s += CM6_ADDITIONS
    return s, dropped


def transform_cm7(s):
    s = s.replace('export ANDROID_CACHE /cache',
                  'export ANDROID_CACHE /data')
    s = fix_panic_on_oops(s)
    s = re.sub(r'(?m)^[ \t]*mount[ \t]+yaffs2[ \t]+.*$', comment, s)
    s = re.sub(r'(?m)^[ \t]*mount[ \t]+yfs2[ \t]+.*$', comment, s)
    s = re.sub(r'(?m)^[ \t]*mount[ \t]+ext4[ \t]+.*$', comment, s)
    s = re.sub(r'(?m)^[ \t]*mount[ \t]+squashfs[ \t]+.*$', comment, s)
    s = re.sub(r'(?m)^[ \t]*mount[ \t]+rootfs[ \t]+rootfs[ \t]+/[ \t]+ro[ \t]+remount[ \t]*$',
               comment, s)
    s = re.sub(r'(?m)^[ \t]*(?:copy|write)[ \t]+/proc/apanic.*$', comment, s)
    s = re.sub(r'(?m)^[ \t]*write[ \t]+/proc/sys/kernel/hung_task_timeout_secs.*$',
               comment, s)
    s = re.sub(r'(?m)^[ \t]*write[ \t]+/sys/module/lowmemorykiller/.*$',
               comment, s)
    drop_services = {"ueventd", "dbus", "bluetoothd", "hfag", "hsag",
                     "opush", "pbap", "map", "flash_recovery", "setup_fs"}
    s, dropped = fix_servicemanager(s, drop_services, fix_media=True)
    s, dropped_adbd = comment_adbd_blocks(s, HEADERS["cm7"])
    dropped += dropped_adbd
    s = re.sub(r'(?m)^[ \t]*start[ \t]+(ueventd|dbus|bluetoothd)[ \t]*$',
               comment, s)
    s, dropped2 = drop_empty_actions(s)
    dropped += dropped2
    if HEADERS["cm7"] not in s:
        s += CM7_ADDITIONS
    return s, dropped


def transform_cm9(s):
    s = fix_panic_on_oops(s)
    s = re.sub(r'(?m)^[ \t]*mount[ \t]+(yaffs2|yfs2|ext4|squashfs)[ \t]+.*$',
               comment, s)
    s = re.sub(r'(?m)^[ \t]*mount[ \t]+rootfs[ \t]+rootfs[ \t]+/[ \t]+ro[ \t]+remount[ \t]*$',
               comment, s)
    s = re.sub(r'(?m)^[ \t]*(?:copy|write)[ \t]+/proc/apanic.*$', comment, s)
    s = re.sub(r'(?m)^[ \t]*write[ \t]+/proc/sys/kernel/hung_task_timeout_secs.*$',
               comment, s)
    s = re.sub(r'(?m)^[ \t]*write[ \t]+/sys/module/lowmemorykiller/.*$',
               comment, s)
    drop_services = {"ueventd", "dbus", "bluetoothd", "hfag", "hsag",
                     "opush", "pbap", "map", "flash_recovery", "setup_fs",
                     "ril-daemon"}
    s, dropped = fix_servicemanager(s, drop_services, fix_media=True)
    s, dropped2 = drop_empty_actions(s)
    dropped += dropped2
    if HEADERS["cm9"] not in s:
        s += CM9_ADDITIONS
        if 'service wpa_supplicant ' not in s:
            s += CM9_WPA_SERVICE
        if 'service dhcpcd_wlan0 ' not in s:
            s += CM9_DHCP_SERVICE
    return s, dropped


def check_known(s, flavor):
    """Return a refusal reason, or None if s looks like stock/patched rc."""
    has_on_init = any(ln.startswith('on init') for ln in s.splitlines())
    has_svc = 'service servicemanager ' in s
    has_marker = '[3ds]' in s or 'Android-3DS port additions' in s
    has_mount = bool(re.search(
        r'(?m)^[ \t]*mount[ \t]+(yaffs2|yfs2|ext4|squashfs)\b', s))
    missing = []
    if not has_on_init:
        missing.append('on init')
    if not has_svc:
        missing.append('service servicemanager')
    if not (has_mount or has_marker):
        missing.append('yaffs2/yfs2/ext4/squashfs mount (or [3ds] marker)')
    if flavor in ("cm6", "cm7"):
        if ('export ANDROID_CACHE /cache' not in s
                and 'export ANDROID_CACHE /data' not in s):
            missing.append('export ANDROID_CACHE')
    if missing:
        return ('does not look like a %s stock init.rc (missing: %s); '
                'refusing to guess' % (flavor, ', '.join(missing)))
    return None


def main() -> int:
    if len(sys.argv) != 3 or sys.argv[2] not in HEADERS:
        print("usage: fix-cm-init-rc.py <CM_DIR> <cm6|cm7|cm9>",
              file=sys.stderr)
        return 2
    cm_dir = pathlib.Path(sys.argv[1])
    flavor = sys.argv[2]
    target = cm_dir / "system" / "core" / "rootdir" / "init.rc"
    if not target.is_file():
        print("no init.rc at %s (wrong CM_DIR?)" % target, file=sys.stderr)
        return 1
    s = target.read_text()
    reason = check_known(s, flavor)
    if reason:
        print("fix-cm-init-rc: %s: %s" % (target, reason), file=sys.stderr)
        return 1
    if flavor == "cm6":
        out, dropped = transform_cm6(s)
    elif flavor == "cm7":
        out, dropped = transform_cm7(s)
    else:
        out, dropped = transform_cm9(s)
    if out != s:
        target.write_text(out)
        print("    init.rc (%s): 3DS source deltas applied %s"
              % (flavor, HEADERS[flavor]))
    else:
        print("    init.rc (%s): already patched" % flavor)
    for d in dropped:
        print("    init.rc: %s" % d)
    return 0


if __name__ == "__main__":
    sys.exit(main())

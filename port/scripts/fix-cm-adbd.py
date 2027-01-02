#!/usr/bin/env python3
# fix-cm-adbd.py - make CM7's adbd TCP-only and fail-closed (Wireless ADB)
#
# The 3DS has no USB gadget, so adbd must never fall back to USB or to the
# default transport port: it either listens on a strictly-validated
# service.adb.tcp.port or it exits.  This patches, source-only (applied by
# apply-cm7-device.sh before `make`, no post-build binary patching):
#
#   system/core/adb/adb.c  [3ds] N3DS_ADBD_TCP_FAIL_CLOSED / N3DS_ADBD_ROOT
#     * drop the device-side 5037 smart-socket listener (a failed bind used
#       to exit(1) before local_init() could open the TCP port);
#     * clear sys.adb.tcp.ready="0" at startup and strictly parse
#       service.adb.tcp.port with strtol() (empty, non-numeric, trailing
#       garbage, <1 or >65535 all `return 0` -- no /dev/android_adb USB
#       fallback, no default-port fallback);
#     * stay root: never drop to AID_SHELL even though ro.secure=1 stays
#       set in /default.prop (init's property ACL only lets root publish
#       sys.adb.tcp.ready, and adbd is started explicitly, disabled by
#       default, by init.rc).
#
#   system/core/adb/transport_local.c  [3ds] N3DS_ADBD_TCP_READY
#     * publish sys.adb.tcp.ready=<port> only once the listener socket is
#       bound (after close_on_exec()), and sys.adb.tcp.ready="0" plus a
#       deduplicated N3DS_ADBD_TCP_BIND_FAILED log line on bind errors.
#       Guarded by #if !ADB_HOST: this file also builds into the host adb,
#       which has no property service.
#
# SHELL_COMMAND in services.c is deliberately untouched: the device shell
# stays /system/bin/sh.
#
# Usage:
#   python3 port/scripts/fix-cm-adbd.py CM_DIR
#   (CM_DIR may also come from $CM_DIR / $CM6_DIR / $CM7_DIR, or from CWD)
#
# Idempotent: safe to run repeatedly.  Fail-closed: exits non-zero without
# writing anything if a file is missing or an anchor is not found exactly
# once.

import os
import pathlib
import sys

ADB_MARKERS = ("[3ds] N3DS_ADBD_TCP_FAIL_CLOSED", "[3ds] N3DS_ADBD_ROOT")
TL_MARKERS = ("[3ds] N3DS_ADBD_TCP_READY",)

# --- adb.c: stay root ---------------------------------------------------
ADB_ROOT_OLD = """            // don't run as root if ro.secure is set...
#ifndef BOARD_ALWAYS_INSECURE
            secure = 1;
#endif
"""
ADB_ROOT_NEW = """            // don't run as root if ro.secure is set...
#ifndef BOARD_ALWAYS_INSECURE
            /* [3ds] N3DS_ADBD_ROOT: the 3DS adbd is TCP-only and is only
             * ever started explicitly (init.rc: disabled, starts as root)
             * with a valid service.adb.tcp.port -- see the fail-closed
             * parse below.  ro.secure=1 must stay set in /default.prop
             * (it keeps background ANR dialogs from swallowing touch
             * input), and init's property ACL only lets root publish
             * sys.adb.tcp.ready, so never drop to AID_SHELL here. */
            secure = 0;
#endif
"""

# --- adb.c: no device-side 5037 listener, fail-closed TCP port parse ----
ADB_LISTENER_OLD = """    } else {
        char local_name[30];
        build_local_name(local_name, sizeof(local_name), server_port);
        if(install_listener(local_name, "*smartsocket*", NULL)) {
            exit(1);
        }
    }
"""
ADB_LISTENER_NEW = """    } else {
        /* [3ds] N3DS_ADBD_TCP_FAIL_CLOSED: no device-side 5037 listener.
         * 5037 is the PC-side adb server's smart-socket port; a failed
         * bind here used to exit(1) before local_init() below could open
         * the TCP transport port. */
    }
"""

ADB_PORT_OLD = """        /* for the device, start the usb transport if the
        ** android usb device exists and the "service.adb.tcp.port" and
        ** "persist.adb.tcp.port" properties are not set.
        ** Otherwise start the network transport.
        */
    property_get("service.adb.tcp.port", value, "");
    if (!value[0])
        property_get("persist.adb.tcp.port", value, "");
    if (sscanf(value, "%d", &port) == 1 && port > 0) {
        // listen on TCP port specified by service.adb.tcp.port property
        local_init(port);
    } else if (access("/dev/android_adb", F_OK) == 0) {
        // listen on USB
        usb_init();
    } else {
        // listen on default port
        local_init(DEFAULT_ADB_LOCAL_TRANSPORT_PORT);
    }
    init_jdwp();
"""
ADB_PORT_NEW = """        /* for the device, start the usb transport if the
        ** android usb device exists and the "service.adb.tcp.port" and
        ** "persist.adb.tcp.port" properties are not set.
        ** Otherwise start the network transport.
        */
    /* [3ds] N3DS_ADBD_TCP_FAIL_CLOSED: the 3DS has no USB gadget.
     * Publish "not listening" first, then strictly parse the requested
     * TCP port with strtol(): empty, non-numeric, trailing garbage, or
     * a port outside 1..65535 exits the daemon (return 0) instead of
     * falling back to USB (/dev/android_adb) or the default port. */
    property_set("sys.adb.tcp.ready", "0");
    property_get("service.adb.tcp.port", value, "");
    if (!value[0])
        property_get("persist.adb.tcp.port", value, "");
    {
        char *end;
        long requested = strtol(value, &end, 10);
        if (value[0] < '0' || value[0] > '9' || *end != '\\0' ||
            requested < 1 || requested > 65535) {
            return 0;
        }
        port = (int)requested;
    }
    // listen on TCP port specified by service.adb.tcp.port property
    local_init(port);
    init_jdwp();
"""

ADB_HUNKS = [
    (ADB_ROOT_OLD, ADB_ROOT_NEW),
    (ADB_LISTENER_OLD, ADB_LISTENER_NEW),
    (ADB_PORT_OLD, ADB_PORT_NEW),
]

# --- transport_local.c: readiness helper + publish points ----------------
TL_INCLUDE_OLD = '#include "adb.h"\n'
TL_INCLUDE_NEW = """#include "adb.h"

#if !ADB_HOST
/* [3ds] N3DS_ADBD_TCP_READY: publish TCP-listener readiness so Settings
 * can distinguish "adbd running" from "actually listening on 5555".
 * Gingerbread logging is LOGI/LOGE from <cutils/log.h> (not ALOG*
 * spellings from newer Android); property_set is in <cutils/properties.h> (already
 * pulled in by sysdeps.h on Unix, spelled out here for clarity).  This
 * file is also compiled into the host adb (ADB_HOST=1), which has no
 * property service, hence the !ADB_HOST guard. */
#define LOG_TAG "adbd"
#include <cutils/log.h>
#include <cutils/properties.h>

static void n3ds_adbd_tcp_status(int port, int error)
{
    char value[16];
    if (error) {
        property_set("sys.adb.tcp.ready", "0");
        LOGE("N3DS_ADBD_TCP_BIND_FAILED port=%d errno=%d", port, error);
    } else {
        snprintf(value, sizeof(value), "%d", port);
        property_set("sys.adb.tcp.ready", value);
        LOGI("N3DS_ADBD_TCP_LISTENING port=%d", port);
    }
}
#endif
"""

TL_DECL_OLD = """    int port = (int)arg;

    D("transport: server_socket_thread() starting\\n");
"""
TL_DECL_NEW = """    int port = (int)arg;
#if !ADB_HOST
    int last_bind_error = 0;
#endif

    D("transport: server_socket_thread() starting\\n");
"""

TL_BIND_OLD = """            if(serverfd < 0) {
                D("server: cannot bind socket yet\\n");
                adb_sleep_ms(1000);
                continue;
            }
            close_on_exec(serverfd);
"""
TL_BIND_NEW = """            if(serverfd < 0) {
                D("server: cannot bind socket yet\\n");
#if !ADB_HOST
                /* [3ds] N3DS_ADBD_TCP_READY: report each distinct bind
                 * errno once (the retry loop would otherwise spam). */
                {
                    int bind_error = errno;
                    if (bind_error != last_bind_error) {
                        n3ds_adbd_tcp_status(port, bind_error);
                        last_bind_error = bind_error;
                    }
                }
#endif
                adb_sleep_ms(1000);
                continue;
            }
            close_on_exec(serverfd);
#if !ADB_HOST
            /* [3ds] N3DS_ADBD_TCP_READY: only a bound, listening socket
             * (close_on_exec above) may publish readiness. */
            n3ds_adbd_tcp_status(port, 0);
#endif
"""

TL_HUNKS = [
    (TL_INCLUDE_OLD, TL_INCLUDE_NEW),
    (TL_DECL_OLD, TL_DECL_NEW),
    (TL_BIND_OLD, TL_BIND_NEW),
]


def cm_dir() -> pathlib.Path:
    if len(sys.argv) > 1:
        return pathlib.Path(sys.argv[1])
    for var in ("CM_DIR", "CM6_DIR", "CM7_DIR"):
        if os.environ.get(var):
            return pathlib.Path(os.environ[var])
    return pathlib.Path.cwd()


def patch_file(path: pathlib.Path, markers, hunks):
    """Return patched text, or None if already patched.

    Raises ValueError on a partial patch or a missing/duplicate anchor."""
    s = path.read_text()
    present = [m for m in markers if m in s]
    if len(present) == len(markers):
        return None
    if present:
        raise ValueError(
            "%s: partially patched (only %s present); refusing"
            % (path.name, ", ".join(present)))
    for old, new in hunks:
        n = s.count(old)
        if n != 1:
            raise ValueError(
                "%s: anchor found %d times (expected exactly 1), "
                "first 60 chars: %r (CM tree changed?)"
                % (path.name, n, old[:60]))
        s = s.replace(old, new, 1)
    return s


def main() -> int:
    cm = cm_dir()
    adb_c = cm / "system" / "core" / "adb" / "adb.c"
    tl_c = cm / "system" / "core" / "adb" / "transport_local.c"
    for p in (adb_c, tl_c):
        if not p.is_file():
            print("fix-cm-adbd: no such file: %s (pass CM_DIR as argument)"
                  % p, file=sys.stderr)
            return 1
    try:
        planned = [
            (adb_c, patch_file(adb_c, ADB_MARKERS, ADB_HUNKS)),
            (tl_c, patch_file(tl_c, TL_MARKERS, TL_HUNKS)),
        ]
    except ValueError as e:
        print("fix-cm-adbd: %s" % e, file=sys.stderr)
        return 1
    for path, result in planned:
        if result is None:
            print("    %s: already patched" % path.name)
        else:
            path.write_text(result)
            print("    %s: patched (TCP-only adbd)" % path.name)
    return 0


if __name__ == "__main__":
    sys.exit(main())

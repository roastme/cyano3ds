#!/usr/bin/env python3
"""One-shot: install GLTest in the guest and launch it, safely.

Rules learned today (2026-11-13c/13d):
  * never run pm/am/dumpsys in the FOREGROUND over conwrite -- it wedges the
    console permanently;
  * always export the Android env block first or pm prints nothing;
  * redirect inside `{ ... ; }` so every command lands in the output file;
  * kill logdump first, otherwise it eats the log ring buffer.
"""
import importlib.util
import os
import sys
import time

# Phase 0 (2027-01-02): the original hardcoded a personal mount point
# (/media/adminn/...) plus gpu-overnight-internal paths; derive the repo
# root from this file instead so the tool works from any checkout.  The
# push helper itself was NOT imported in Phase 0 (it lives only in the
# gpu-overnight scratch tree) - see README-PHASE0.md.
R = os.path.abspath(os.path.join(os.path.dirname(__file__),
                                 "..", "..", "..", ".."))
PAYLOAD_PUSH = os.environ.get(
    "PAYLOAD_PUSH",
    os.path.join(R, "work/gpu-overnight/tmp/cy/push.py"))
spec = importlib.util.spec_from_file_location("push", PAYLOAD_PUSH)
push = importlib.util.module_from_spec(spec)
spec.loader.exec_module(push)

ENV = [
    "export LD_LIBRARY_PATH=/vendor/lib:/system/lib ANDROID_ROOT=/system "
    "ANDROID_DATA=/data ANDROID_CACHE=/data",
    "export BOOTCLASSPATH=/system/framework/core.jar:/system/framework/bouncycastle.jar:"
    "/system/framework/ext.jar:/system/framework/framework.jar:"
    "/system/framework/android.policy.jar:/system/framework/services.jar:"
    "/system/framework/core-junit.jar",
    "export PATH=/system/bin:/system/xbin",
]


def sh(line, timeout=40):
    out = push.run(line, timeout=timeout)
    print(">> %s\n%s" % (line, out.rstrip()), flush=True)
    return out


def bg(line, out="/data/bg.txt", tries=40, interval=3.0):
    """Background a compound line in the guest; poll out for ENDMARK."""
    sh("rm -f %s" % out)
    sh('nohup sh -c "{ %s ; } > %s 2>&1; echo ENDMARK >> %s" '
       '>/dev/null 2>&1 &' % (line, out, out))
    for _ in range(tries):
        time.sleep(interval)
        r = push.run("cat %s" % out, timeout=25)
        if "ENDMARK" in r:
            return r.replace("ENDMARK", "").strip()
    return push.run("cat %s" % out, timeout=25)


def wait_for(cond, tries=60, interval=5.0, label=""):
    for i in range(tries):
        r = cond()
        if r:
            print("  %s ok after %ds: %r" % (label, (i + 1) * interval, r), flush=True)
            return r
        time.sleep(interval)
    print("  %s TIMEOUT" % label, flush=True)
    return None


def main():
    apk = sys.argv[1] if len(sys.argv) > 1 else \
        os.path.join(R, "work/gpu-overnight/android/testapp/out/GLTest-noattr.apk")

    print("== wait for boot", flush=True)
    wait_for(lambda: (bg("getprop sys.boot_completed", "/data/b1.txt", tries=1)
                      .find("1") >= 0 and "1") or None,
             tries=70, interval=6, label="boot_completed")

    for e in ENV:
        sh(e)

    # logcat is drained by logdump; stop it so we can read the buffer
    sh("killall logdump 2>/dev/null; pkill logdump 2>/dev/null; echo LOGDUMP_OFF")
    bg("logcat -d > /data/log-boot.txt; wc -l /data/log-boot.txt", "/data/b2.txt")

    print("== system_server alive?", flush=True)
    print(bg("ps | grep -E 'system_server|zygote' | grep -v grep", "/data/b3.txt"))

    print("== push", flush=True)
    res = push.push(apk, "/data/GLTest.apk")
    print("  ", " ".join(res.split()), flush=True)
    if "MISSING" in res:
        return 2

    print("== pm install", flush=True)
    out = bg("pm install -r /data/GLTest.apk", "/data/b4.txt", tries=60)
    print(out, flush=True)
    if "Success" not in out:
        print("!! install failed", flush=True)
        return 3

    time.sleep(8)
    print("== package record", flush=True)
    print(bg("dumpsys package com.cyano3ds.gltest | sed -n '1,60p'", "/data/b5.txt"))

    print("== am start", flush=True)
    print(bg("am start -n com.cyano3ds.gltest/.GLTest", "/data/b6.txt"))
    time.sleep(12)
    print(bg("ps | grep gltest | grep -v grep", "/data/b7.txt"))
    return 0


if __name__ == "__main__":
    sys.exit(main())

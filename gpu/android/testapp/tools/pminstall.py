#!/usr/bin/env python3
"""Push an APK into the running guest and install it WITHOUT wedging the
console shell.

Session 2026-11-13c (and again this session): *any* foreground `pm ...` over
conwrite permanently kills the console (no echo, no recovery but an emulator
restart), and `pm` silently prints nothing unless the full Android env is
exported.  So:

  * export the env block first (same as tmp/ab.sh),
  * run pm strictly in the background, writing to /data/inst-bg.txt,
  * poll that file from the host with cheap foreground commands only
    (`cat`, `echo`) -- never app_process/pm in the foreground.

Usage: pminstall.py <local.apk> <guest-path> [extra pm args]
Prints the pm output and exits 0 iff pm said `Success`.
Also: pminstall.py --run '<guest shell line>'   # runs a line the safe way
"""
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "..", "..", "tmp", "cy"))
import push  # noqa: E402  (work/gpu-overnight/tmp/cy/push.py)

ENV = [
    "export LD_LIBRARY_PATH=/vendor/lib:/system/lib ANDROID_ROOT=/system "
    "ANDROID_DATA=/data ANDROID_CACHE=/data",
    "export BOOTCLASSPATH=/system/framework/core.jar:/system/framework/bouncycastle.jar:"
    "/system/framework/ext.jar:/system/framework/framework.jar:"
    "/system/framework/android.policy.jar:/system/framework/services.jar:"
    "/system/framework/core-junit.jar",
    "export PATH=/system/bin:/system/xbin",
]


def sh(line, timeout=60):
    out = push.run(line, timeout=timeout)
    print(">> %s\n%s" % (line, out.rstrip()))
    return out


def bg(line, outfile="/data/inst-bg.txt", tries=90, interval=2.0):
    """Run `line` in the guest in the background, output to outfile, and wait
    for the ===DONE=== sentinel.  Returns the file's contents."""
    sh("rm -f %s" % outfile)
    # NOTE: no `$?` and no quoting games: the line is sent through conwrite
    # escapes, so keep it simple and sentinel-terminated.
    sh("nohup sh -c \"%s > %s 2>&1; echo ===DONE=== >> %s\" "
       ">/dev/null 2>&1 &" % (line, outfile, outfile))
    for _ in range(tries):
        time.sleep(interval)
        out = push.run("cat %s" % outfile, timeout=20)
        if "===DONE===" in out:
            return out
    return ""


def main():
    if sys.argv[1] == "--run":
        print(bg(sys.argv[2], outfile="/data/run-bg.txt"))
        return 0

    src, dest = sys.argv[1], sys.argv[2]
    args = " ".join(sys.argv[3:])

    print("== push %s -> %s" % (src, dest))
    res = push.push(src, dest)
    if "MISSING" in res:
        print("push failed:\n" + res)
        return 2
    print("pushed:", " ".join(res.split()))

    for e in ENV:
        sh(e)
    out = bg("pm install %s %s" % (args, dest))
    print("== pm output:\n" + out.rstrip())
    return 0 if "Success" in out else 1


if __name__ == "__main__":
    sys.exit(main())

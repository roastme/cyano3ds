#!/usr/bin/env python3
"""Talk to a running 3Beans instance: raw console shell + file push.

Self-contained copy of the trick from work/gpu-overnight/tmp/cy/push.py because
the SD card cannot be written from the host while the guest has it mounted (the
guest's FAT cache rewrites the sectors), so the UART console is the transfer
path: run `head -c N > /data/x` in the guest, then stream N bytes on port 4902.

Rules for the console transfer path:
  * never run `pm`/`am` in the FOREGROUND over the console - it wedges the shell
    permanently; background them into a file and poll with `cat`;
  * export the Android env block first or `pm` prints nothing;
  * check `ping()` before pushing bytes into a console that may be wedged.

Usage:
  emu.py status
  emu.py shot OUT.png
  emu.py key l
  emu.py sh 'echo hi'
  emu.py push LOCAL GUEST_PATH
  emu.py install LOCAL.apk          # push to /data + pm install -r, polled
  emu.py start PKG/ACT             # am start, polled for `Complete`/`Error`
  emu.py cat GUEST_PATH
"""
import os
import socket
import sys
import time

CTL = ("127.0.0.1", 4900)
CON = ("127.0.0.1", 4902)

ENV = [
    "export LD_LIBRARY_PATH=/vendor/lib:/system/lib ANDROID_ROOT=/system "
    "ANDROID_DATA=/data ANDROID_CACHE=/data",
    "export BOOTCLASSPATH=/system/framework/core.jar:/system/framework/bouncycastle.jar:"
    "/system/framework/ext.jar:/system/framework/framework.jar:"
    "/system/framework/android.policy.jar:/system/framework/services.jar:"
    "/system/framework/core-junit.jar",
    "export PATH=/system/bin:/system/xbin",
]


def ctl(cmd, timeout=120):
    s = socket.create_connection(CTL, timeout=timeout)
    s.sendall(cmd.encode() + b"\n")
    buf = b""
    while b"\n" not in buf:
        d = s.recv(65536)
        if not d:
            break
        buf += d
    s.close()
    return buf


def drain():
    out = b""
    while True:
        d = ctl("conread")
        if d == b"@@OK\n":
            return out
        out += d


def send(text):
    ctl("conwrite " + text.replace("\\", "\\\\").replace(" ", "\\x20") + "\\n")


def run(line, timeout=60):
    """Run one shell line, return its output (sentinel-tagged)."""
    drain()
    tag = "@@P%d" % (int(time.time() * 1000) % 100000)
    send(line)
    send("echo " + tag)
    buf = b""
    t0 = time.time()
    while time.time() - t0 < timeout:
        d = ctl("conread")
        if d != b"@@OK\n":
            buf += d
        if tag.encode() in buf:
            break
        time.sleep(0.15)
    out = buf.split(tag.encode())[0].decode(errors="replace")
    return "\n".join(l for l in out.splitlines() if l.strip() != line.strip())


def ping():
    tag = "@@Q%d" % (int(time.time() * 1000) % 100000)
    try:
        ctl("conwrite echo\\x20%s\\n" % tag)
    except OSError:
        return False
    t0 = time.time()
    while time.time() - t0 < 10:
        try:
            d = ctl("conread")
        except OSError:
            return False
        if tag.encode() in d:
            return True
        time.sleep(0.2)
    return False


def push(path, dest):
    data = open(path, "rb").read()
    n = len(data)
    if not ping():
        return "WEDGED: console shell does not answer; restart the emulator"
    run("rm -f %s" % dest)
    send("head -c %d > %s" % (n, dest))
    time.sleep(1.5)
    s = socket.create_connection(CON, timeout=180)
    s.sendall(data)
    s.close()
    out = ""
    for _ in range(40):
        time.sleep(0.3)
        out = run("ls -l %s" % dest, timeout=20)
        if str(n) in out:
            return out
    return "MISSING:\n" + out


def sh(line, timeout=60):
    out = run(line, timeout)
    print(">> %s\n%s" % (line, out.rstrip()))
    return out


def bg(line, outfile="/data/bg.txt", tries=90, interval=2.0):
    """Background a compound line, poll the output file for the sentinel."""
    run("rm -f %s" % outfile)
    send('nohup sh -c "{ %s ; } > %s 2>&1; echo ===DONE=== >> %s" '
         '>/dev/null 2>&1 &' % (line, outfile, outfile))
    time.sleep(1.0)
    for _ in range(tries):
        time.sleep(interval)
        out = run("cat %s" % outfile, timeout=20)
        if "===DONE===" in out:
            return out.replace("===DONE===", "")
    return run("cat %s" % outfile, timeout=20)


def env():
    for e in ENV:
        send(e)
    time.sleep(0.5)


def install(apk, dest="/data/SysTest.apk"):
    print(push(apk, dest))
    env()
    out = bg("pm install -r %s" % dest)
    print("== pm:", out.strip())
    return "Success" in out


def start(component, wait=25):
    env()
    out = bg("am start -n %s" % component, outfile="/data/am.txt")
    print("== am:", out.strip())
    return out


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    cmd = sys.argv[1]
    if cmd == "status":
        print(ctl("status").decode(errors="replace").strip())
    elif cmd == "shot":
        print(ctl("shot " + os.path.abspath(sys.argv[2])).decode().strip())
    elif cmd == "key":
        print(ctl("key " + sys.argv[2]).decode().strip())
    elif cmd == "sh":
        print(run(sys.argv[2], 60))
    elif cmd == "cat":
        print(run("cat " + sys.argv[2], 60))
    elif cmd == "push":
        print(push(sys.argv[2], sys.argv[3]))
    elif cmd == "install":
        return 0 if install(sys.argv[2]) else 1
    elif cmd == "start":
        start(sys.argv[2])
    elif cmd == "quit":
        print(ctl("quit").decode().strip())
    else:
        print(__doc__)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())

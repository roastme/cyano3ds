#!/usr/bin/env python3
"""emuctl.py - drive the 3Beans headless emulator running the PICA firm.

  emuctl.py start [--port N] [--keep]   boot the pica dist (kills a previous run)
  emuctl.py shell 'cmd' [--timeout S]   run a command in the guest shell, print output
  emuctl.py con [--timeout S]           drain the debug console
  emuctl.py status | shot FILE [top|bottom|both] | stop
  emuctl.py gpu                         emulator-side GPU log lines from b3.log

The guest side is dbgcon (see linux-3ds/dbgcon), a tiny daemon that bridges the
emulator's debug UART to a busybox sh.  It is the only way to get userspace
output out of a headless boot.
"""
import os
import re
import signal
import socket
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, ".."))
DIST = os.path.join(HERE, "dist")
RUN = os.path.join(HERE, "run")
EMU = os.environ.get("B3_EMU", os.path.join(ROOT, "..", "3Beans", "3beans-headless"))
B3_LOG = os.environ.get("B3_LOG", "1")
PIDFILE = os.path.join(RUN, "emu.pid")


def ctl(port, line, timeout=60):
    """One debug-port command; returns the reply text."""
    s = socket.create_connection(("127.0.0.1", port), timeout=timeout)
    out = []
    try:
        s.sendall(line.encode() + b"\n")
        buf = b""
        while True:
            while b"\n" not in buf:
                d = s.recv(65536)
                if not d:
                    return "".join(out)
                buf += d
            ln, buf = buf.split(b"\n", 1)
            if ln == b"@@OK":
                return "".join(out)
            if ln == b"@@ERR":
                return "".join(out)
            out.append(ln.decode(errors="replace") + "\n")
    finally:
        s.close()


def write_ini(port):
    os.makedirs(RUN, exist_ok=True)
    src = os.path.join(ROOT, "run", "3beans.ini")
    lines = []
    for ln in open(src):
        if ln.startswith("sdPath="):
            ln = "sdPath=%s/sd.img\n" % DIST
        elif ln.startswith("firmPath="):
            ln = "firmPath=%s/firm_linux_loader.firm\n" % DIST
        elif ln.startswith("debugPort="):
            continue
        elif ln.startswith("systemType="):
            continue
        lines.append(ln)
    # B3_SYSTEM=2 boots New 3DS mode (loader then loads nintendo3ds_ktr.dtb)
    lines.append("systemType=%s\n" % os.environ.get("B3_SYSTEM", "0"))
    lines.append("debugPort=%d\n" % port)
    open(os.path.join(RUN, "3beans.ini"), "w").writelines(lines)


def stop(quiet=False):
    if os.path.exists(PIDFILE):
        pid = int(open(PIDFILE).read().strip() or 0)
        if pid:
            try:
                os.kill(pid, signal.SIGTERM)
            except ProcessLookupError:
                pass
            if not quiet:
                print("stopped emulator pid %d" % pid)
        os.unlink(PIDFILE)
    subprocess.run(["pkill", "-f", "3beans-headless --dir %s" % RUN],
                   check=False, stdout=subprocess.DEVNULL)


def start(port, keep):
    if not keep:
        stop(quiet=True)
    write_ini(port)
    log = open(os.path.join(RUN, "b3.log"), "w")
    p = subprocess.Popen([EMU, "--dir", RUN, "--port", str(port),
                          "--log", B3_LOG, "--no-limit"],
                         stdout=log, stderr=subprocess.STDOUT,
                         cwd=RUN, start_new_session=True)
    open(PIDFILE, "w").write(str(p.pid))
    print("emulator pid %d, port %d, log %s/b3.log" % (p.pid, port, RUN))
    return p


def wait_shell(port, timeout=90):
    """Wait until the guest boots and dbgcon answers a shell command."""
    t0 = time.time()
    collected = []
    while time.time() - t0 < timeout:
        try:
            out = ctl(port, "conread", timeout=3)
        except OSError:
            time.sleep(0.5)
            continue
        if out:
            collected.append(out)
            sys.stdout.write(out)
            sys.stdout.flush()
        if "dbgcon ready" in "".join(collected):
            # make sure the shell itself is alive
            ctl(port, r"conwrite echo READY-MARKER\n", timeout=3)
            deadline = time.time() + 10
            while time.time() < deadline:
                out = ctl(port, "conread", timeout=3)
                if out:
                    sys.stdout.write(out)
                    sys.stdout.flush()
                    if "READY-MARKER" in out:
                        print("\n=== guest shell is up ===")
                        return True
                time.sleep(0.2)
        time.sleep(0.4)
    return False


def shell(port, cmd, timeout=120):
    """Run a command through dbgcon and print everything it returns."""
    ctx = "\x05"  # not used; sentinel is plain text
    sentinel = "PICA-DONE-%d" % (int(time.time() * 1000) % 100000)
    line = "conwrite %s; echo %s\\n" % (cmd.replace("\n", " "), sentinel)
    ctl(port, line, timeout=5)
    t0 = time.time()
    buf = ""
    while time.time() - t0 < timeout:
        try:
            out = ctl(port, "conread", timeout=5)
        except OSError:
            time.sleep(0.3)
            continue
        if out:
            buf += out
            if sentinel in buf:
                break
        time.sleep(0.2)
    buf = buf.replace(sentinel, "").rstrip()
    print(buf)
    return buf


def main():
    a = sys.argv[1:]
    port = 4905
    if "--port" in a:
        i = a.index("--port")
        port = int(a[i + 1])
        del a[i:i + 2]

    if not a:
        print(__doc__)
        return 2
    c = a[0]

    if c == "start":
        start(port, "--keep" in a)
        sys.exit(0 if wait_shell(port) else 1)
    if c == "stop":
        stop()
        return 0
    if c == "status":
        print(ctl(port, "status"), end="")
        return 0
    if c == "con":
        print(ctl(port, "conread"), end="")
        return 0
    if c == "shell":
        shell(port, a[1])
        return 0
    if c == "shot":
        print(ctl(port, "shot %s %s" % (a[1], a[2] if len(a) > 2 else "both")), end="")
        return 0
    if c == "gpu":
        pat = re.compile(r"GPU|gpu|PICA|display copy|memory fill")
        for ln in open(os.path.join(RUN, "b3.log"), errors="replace"):
            if pat.search(ln):
                sys.stdout.write(ln)
        return 0
    print(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main())

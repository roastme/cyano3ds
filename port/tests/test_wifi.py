#!/usr/bin/env python3
"""Wi-Fi: NWM firmware on the card, and the DHCP property publisher.

Without the NWM firmware in the initramfs ("request firmware failed
ath6k/AR6002/nwm/stub_data.bin") the AR6014 never runs, so the blobs the init
copies are checked at their GBATEK block sizes.

DHCP: dhcpcd adds the address and default route a second before it writes the
lease, so a publisher that reads the interface sends Android mask 0.0.0.0 and
no DNS.  /bin/dhcpcd_wlan0.sh (port/initramfs/bin/dhcpcd_wlan0.sh, packed by
mkinitramfs.sh) reads dhcpcd's DHCPACK file instead; this runs the real script
on the host against a stub dhcpcd and checks the properties Android ends up
with.
"""
import importlib.util
import re
import struct
import tempfile
import time
from t3ds import *

# --- Unified-diff hunk headers of the ath6k driver patches ---
HUNK = re.compile(r"^@@ -(\d+)(?:,(\d+))? \+(\d+)(?:,(\d+))? @@")


def check_patch_hunks(patch):
    """Every unified-diff hunk's line counts and new-file offsets must agree
    with its body (and with preceding hunks of the same file)."""
    lines = read(patch).splitlines()
    i = 0
    cur_file = None
    prev = None  # (old_start, old_count, new_start, new_count)
    hunks = 0
    while i < len(lines):
        line = lines[i]
        if line.startswith("--- a/"):
            cur_file = line[6:]
            prev = None
            i += 1
            continue
        m = HUNK.match(line)
        if not m:
            i += 1
            continue
        a = int(m.group(1))
        b = int(m.group(2)) if m.group(2) is not None else 1
        c = int(m.group(3))
        d = int(m.group(4)) if m.group(4) is not None else 1
        body = []
        j = i + 1
        while j < len(lines) and not (lines[j].startswith(("--- ", "+++ "))
                                      or HUNK.match(lines[j])):
            if lines[j].startswith((" ", "-", "+")):
                body.append(lines[j])
            elif lines[j].startswith("\\"):
                pass  # "\ No newline at end of file"
            j += 1
        old = sum(1 for x in body if x.startswith((" ", "-")))
        new = sum(1 for x in body if x.startswith((" ", "+")))
        check((old, new) == (b, d),
              f"{patch.name} ({cur_file}) {line}: header -{a},{b} +{c},{d}, "
              f"body has -{old} +{new} lines")
        expected_new = c if prev is None else (
            prev[2] + prev[3] + (a - (prev[0] + prev[1])))
        check(c == expected_new,
              f"{patch.name} ({cur_file}) {line}: new-file offset {c}, "
              f"expected {expected_new} from previous hunk")
        prev = (a, b, c, d)
        hunks += 1
        i = j
    check(hunks > 0, f"{patch.name}: no unified-diff hunks found")


for patch in sorted((REPO / "port/kernel/patches").glob("ath6k_legacy-*.patch")):
    check_patch_hunks(patch)

# --- scrub_upstream_comments() must leave C code untouched ---
spec = importlib.util.spec_from_file_location(
    "fix_wifi_octoblimp", SCRIPTS / "fix-wifi-octoblimp.py")
fix_wifi = importlib.util.module_from_spec(spec)
spec.loader.exec_module(fix_wifi)
with tempfile.TemporaryDirectory() as td:
    td = pathlib.Path(td)
    comment = "/* N3DS_AR6014_CONNECT_SCAN_DWELL_REGRESSION: the #245->#247 split */"
    code = ("int dwell_recovered_at_0x0012ad70_entry = "
            "command_8_with_periods_0xffff_and_dwell_20_ms_invented_105_ms;")
    f = td / "scrub.c"
    f.write_text(comment + "\n" + code + "\n")
    fix_wifi.scrub_upstream_comments(td)
    got = f.read_text().splitlines()
    check(len(got) == 2 and got[0] != comment and got[1] == code,
          f"scrub_upstream_comments modified C code or missed the comment: {got!r}")

nwm = REPO / "firmware/ath6k/AR6002/nwm"
sizes = {"stub_data.bin": 0x38, "stub_code.bin": 0x316, "database.bin": 0x1E8}
if nwm.is_dir() and any(nwm.iterdir()):
    for f, n in sizes.items():
        p = nwm / f
        check(p.exists() and p.stat().st_size == n,
              f"firmware/ath6k/AR6002/nwm/{f} missing or not {n} bytes (GBATEK block size)")
    check((nwm / "main_type4.bin").exists(), "firmware/ath6k/AR6002/nwm/main_type4.bin missing")
else:
    print("test_wifi: note: firmware/ath6k/AR6002/nwm is empty here (console-specific, never committed)")

# --- DHCP property publisher ---
pub = read(INITRAMFS_SRC / "bin/dhcpcd_wlan0.sh")


def ack(ip, mask, gw, dns, lease, server):
    q = lambda a: bytes(int(x) for x in a.split("."))
    m = bytearray(236)
    m[0:4] = b"\x02\x01\x06\x00"
    m[16:20] = q(ip)
    m += b"\x63\x82\x53\x63"
    m += b"\x35\x01\x05" + b"\x36\x04" + q(server) + b"\x33\x04" + struct.pack(">I", lease)
    m += b"\x00"  # a pad option
    m += b"\x01\x04" + q(mask) + b"\x03\x04" + q(gw)
    m += bytes([6, 4 * len(dns)]) + b"".join(q(d) for d in dns)
    m += b"\x0f\x03lan\xff"
    return bytes(m)


if have("busybox"):
    with tempfile.TemporaryDirectory() as td:
        td = pathlib.Path(td)
        dh, props, bin_ = td / "dhcp", td / "props", td / "bin"
        for d in (dh, props, bin_):
            d.mkdir()
        (dh / "dhcpcd-wlan0.lease").write_bytes(ack("10.9.9.9", "255.0.0.0", "10.0.0.1", ["10.0.0.1"], 7, "10.0.0.1"))
        pkt = td / "ack.bin"
        pkt.write_bytes(ack("192.168.0.38", "255.255.255.0", "192.168.0.1",
                            ["192.168.0.1", "8.8.8.8"], 86400, "192.168.0.1"))
        (bin_ / "setprop").write_text(f'#!/bin/sh\nprintf %s "$2" > {props}/"$1"\n')
        (bin_ / "getprop").write_text(f'#!/bin/sh\ncat {props}/"$1" 2>/dev/null\n')
        # dhcpcd: leases 1 s in, then lives on a little (the wrapper waits for it)
        (bin_ / "dhcpcd").write_text(f'#!/bin/sh\nsleep 1\ncp {pkt} {dh}/dhcpcd-wlan0.lease\nsleep 2\n')
        for f in bin_.iterdir():
            f.chmod(0o755)
        s2 = (pub.replace("#!/system/bin/sh", "#!/bin/sh")
                 .replace("/data/misc/dhcp", str(dh))
                 .replace("/system/bin/dhcpcd ", f"{bin_}/dhcpcd ")
                 .replace("/system/bin/log", "true")
                 .replace("/dev/kmsg", "/dev/null")
                 .replace("/bin/pidof dhcpcd", "true")
                 .replace("BB=/bin/busybox", "BB=busybox")
                 .replace("chown 1014:1014", "true"))
        w = td / "dhcpcd_wlan0.sh"
        w.write_text(s2)
        t0 = time.time()
        r = run(["busybox", "sh", str(w), "wlan0"], timeout=30,
                env={"PATH": f"{bin_}:/usr/bin:/bin"})
        check(r.returncode == 0, f"publisher failed: {r.stdout}{r.stderr}")
        got = {p.name: p.read_text() for p in props.iterdir()}
        want = {"dhcp.wlan0.result": "ok", "dhcp.wlan0.ipaddress": "192.168.0.38",
                "dhcp.wlan0.mask": "255.255.255.0", "dhcp.wlan0.gateway": "192.168.0.1",
                "dhcp.wlan0.dns1": "192.168.0.1", "dhcp.wlan0.dns2": "8.8.8.8",
                "dhcp.wlan0.server": "192.168.0.1", "dhcp.wlan0.leasetime": "86400",
                "net.dns1": "192.168.0.1", "dhcpcd_wlan0": "running"}
        for k, v in want.items():
            check(got.get(k) == v, f"publisher set {k}={got.get(k)!r}, want {v!r} (stale lease not removed?)")
        check(time.time() - t0 < 9, "publisher waited for the 10 s interface fallback despite a lease packet")
else:
    print("test_wifi: note: no host busybox, DHCP publisher not run")
done()

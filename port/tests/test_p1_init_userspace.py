#!/usr/bin/env python3
"""P1 init/userspace robustness (behavioural checks).

The numeric card-flag validators, memguard's apply_adj/proc_starttime, and
the DHCP address validators and lease-file parser are extracted from the
real scripts and executed; every shipped shell script is syntax-checked
with sh -n.
"""
import re
import tempfile
from t3ds import *

init = read(INITRAMFS_SRC / "init.sh.in")
memguard = read(INITRAMFS_SRC / "bin/memguard")
heartbeat = read(INITRAMFS_SRC / "bin/heartbeat")
lateprobe = read(INITRAMFS_SRC / "bin/lateprobe")
appwatch = read(INITRAMFS_SRC / "bin/appwatch")
wrapper = read(INITRAMFS_SRC / "bin/dhcpcd_wlan0.sh")
hook = read(INITRAMFS_SRC / "bin/dhcpcd-hook.sh")
dataflush = read(INITRAMFS_SRC / "bin/dataflush.in")
presuspend = read(INITRAMFS_SRC / "bin/presuspend")
pre_shutdown = read(INITRAMFS_SRC / "bin/pre-shutdown")
shutdown = read(INITRAMFS_SRC / "bin/shutdown")
gbcoid = read(INITRAMFS_SRC / "bin/gbcoid-setup")
mkinit = read(SCRIPTS / "mkinitramfs.sh")

runner = ["busybox", "sh"] if have("busybox") else ["sh"]

def sh_n(path_text, name):
    with tempfile.TemporaryDirectory() as td:
        p = pathlib.Path(td) / "s.sh"
        p.write_text(path_text)
        r = run(runner + ["-n", str(p)])
        check(r.returncode == 0, f"{name} fails {runner} -n: {r.stderr[:200]}")

for name, text in [("init.sh.in", init), ("memguard", memguard), ("heartbeat", heartbeat),
                   ("lateprobe", lateprobe), ("appwatch", appwatch),
                   ("dhcpcd_wlan0.sh", wrapper), ("dhcpcd-hook.sh", hook),
                   ("dataflush.in", dataflush), ("presuspend", presuspend),
                   ("pre-shutdown", pre_shutdown), ("shutdown", shutdown),
                   ("gbcoid-setup", gbcoid)]:
    sh_n(text, name)

# The boot-time helpers are tracked files, not heredocs in /init, and are
# installed into the initramfs by mkinitramfs.sh.
for name in ("dataflush.in", "presuspend", "pre-shutdown", "shutdown", "gbcoid-setup"):
    check((INITRAMFS_SRC / "bin" / name).is_file(), f"missing tracked bin/{name}")
    check(f'"$PORT/initramfs/bin/{name}"' in mkinit,
          f"mkinitramfs.sh does not install bin/{name}")
for line in mkinit.splitlines():
    if "initramfs/bin/" in line and "install -m 755" in line:
        check("\"$ROOT/bin/" in line, f"mkinitramfs.sh install line lacks $ROOT/bin/: {line}")
check('s/@@DATATAR@@/$DATATAR/g' in mkinit and '"$ROOT/bin/dataflush"' in mkinit,
      "mkinitramfs.sh does not substitute @@DATATAR@@ in /bin/dataflush")
check("cat > /bin/dataflush" not in init and "cat > /bin/presuspend" not in init and
      "cat > /bin/pre-shutdown" not in init and "cat > /bin/shutdown" not in init,
      "init.sh.in still defines boot-time heredocs for the data-saver scripts")
check("<<'GBCXML'" not in init and "/bin/gbcoid-setup" in init,
      "init.sh.in still defines the GBCoid setup inline or does not call /bin/gbcoid-setup")

# --- numeric card flags are validated ----------------------------------------

def extract(text, start_marker, end_marker):
    a = text.index(start_marker)
    b = text.index(end_marker, a)
    return text[a:b]

with tempfile.TemporaryDirectory() as td:
    td = pathlib.Path(td)
    helpers = extract(init, "valid_screen_timeout() {", "\nmount -t proc")
    body = helpers + r"""
for v in -1 120000 2147483647 1; do valid_screen_timeout "$v" && echo "sto[$v]=ok" || echo "sto[$v]=BAD"; done
for v in 0 -- 2147483648 99999999999999999999 "120000'" "x1" ""; do valid_screen_timeout "$v" && echo "sto[$v]=BAD" || echo "sto[$v]=rejected"; done
for v in 0 0.5 10 2.25 10.0; do valid_anim_scale "$v" && echo "anim[$v]=ok" || echo "anim[$v]=BAD"; done
for v in 1.2.3 .5 5. 11 -1 "" "0.5;DROP" "1a"; do valid_anim_scale "$v" && echo "anim[$v]=BAD" || echo "anim[$v]=rejected"; done
printf ' 120000\n' > FLAG; v=$(card_num_flag FLAG); echo "flag=[$v]"
printf "120000'; DROP TABLE system; --\n" > FLAG; v=$(card_num_flag FLAG); valid_screen_timeout "$v" && echo "inject=BAD" || echo "inject=rejected"
"""
    p = td / "v.sh"
    p.write_text(body.replace("FLAG", str(td / "flag")))
    r = run(runner + [str(p)])
    out = r.stdout
    for want in ["sto[-1]=ok", "sto[120000]=ok", "sto[2147483647]=ok", "sto[0]=rejected",
                 "sto[--]=rejected", "sto[2147483648]=rejected", "sto[99999999999999999999]=rejected",
                 "anim[0]=ok", "anim[0.5]=ok", "anim[10]=ok", "anim[1.2.3]=rejected",
                 "anim[.5]=rejected", "anim[5.]=rejected", "anim[11]=rejected",
                 "flag=[120000]", "inject=rejected"]:
        check(want in out, f"numeric validator: missing {want!r} in:\n{out}{r.stderr}")

# --- memguard: strict FIFO validation + starttime-revalidated kill -----------

with tempfile.TemporaryDirectory() as td:
    td = pathlib.Path(td)
    proc = td / "proc"
    (proc / "4242").mkdir(parents=True)
    fields = ["S"] + [str(i) for i in range(4, 22)] + ["777777"]
    (proc / "4242" / "stat").write_text(f"4242 (app_process) {' '.join(fields)}\n")
    fake = str(proc)
    mg_body = extract(memguard, "apply_adj() {", "\n# protect:")
    mg_body = mg_body.replace("/proc/", fake + "/")
    script = mg_body + f"""
APPLIED=0; FGPID=
apply_adj 4242 0; echo "adj0 val=$(cat {fake}/4242/oom_score_adj) fg=$FGPID applied=$APPLIED"
apply_adj 4242 -17; echo "adj-17 val=$(cat {fake}/4242/oom_score_adj)"
apply_adj 4242 15; echo "adj15 val=$(cat {fake}/4242/oom_score_adj)"
apply_adj 4242 008; echo "adj008 val=$(cat {fake}/4242/oom_score_adj)"
B=$APPLIED
apply_adj 4242 1-2; apply_adj 4242 --5; apply_adj 4242 99; apply_adj 4242 -18; apply_adj 4242 16
apply_adj 42x42 3; apply_adj "" 3; apply_adj 4242 ""; apply_adj 4242 3.5; apply_adj 4242 " 3"
echo "rejects applied=$APPLIED (want $B) val=$(cat {fake}/4242/oom_score_adj)"
echo "start=$(proc_starttime 4242)"
"""
    p = td / "mg.sh"
    p.write_text(script)
    r = run(runner + [str(p)])
    out = r.stdout
    for want in ["adj0 val=0 fg=4242 applied=1", "adj-17 val=-1000", "adj15 val=882",
                 "adj008 val=470", "start=777777"]:
        check(want in out, f"memguard apply_adj: missing {want!r} in:\n{out}{r.stderr}")
    check("rejects applied=4" in out and "val=470" in out,
          f"memguard accepted a malformed FIFO line:\n{out}{r.stderr}")

# --- DHCP: validated lease, no 40 s give-up ----------------------------------

with tempfile.TemporaryDirectory() as td:
    td = pathlib.Path(td)
    bb = "busybox" if have("busybox") else ""
    lease = td / "lease.env"
    # A sourced (not parsed) lease file would run the command substitution
    # on the last line; the parser must only ever quote it back as text.
    lease.write_text("new_ip_address='10.0.0.5'\nnew_routers=''\n"
                     "new_domain_name_servers='8.8.8.8 1.1.1.1'\n"
                     "new_dhcp_lease_time='3600'\n"
                     "evil='$(touch PWNED)'\n")
    # wrapper validators + parser
    wbody = extract(wrapper, "valid_ipv4() {", "\ni=0")
    wscript = f"BB={bb}\n" + wbody + f"""
for v in 10.0.0.5 0.0.0.0 255.255.255.0; do valid_ipv4 "$v" && echo "wip[$v]=ok" || echo "wip[$v]=BAD"; done
for v in 10.0.0.999 256.1.1.1 10.0.0 10.0.0.5.6 "" "10.0.0.5'"; do valid_ipv4 "$v" && echo "wip[$v]=BAD" || echo "wip[$v]=rejected"; done
echo "ip=$(lease_val new_ip_address {lease})"
echo "gw=[$(lease_val new_routers {lease})]"
echo "dns=$(lease_val new_domain_name_servers {lease})"
"""
    p = td / "w.sh"; p.write_text(wscript)
    r = run(runner + [str(p)], cwd=str(td))
    out = r.stdout
    for want in ["wip[10.0.0.5]=ok", "wip[10.0.0.999]=rejected", "wip[256.1.1.1]=rejected",
                 "wip[10.0.0]=rejected", "ip=10.0.0.5", "gw=[]", "dns=8.8.8.8 1.1.1.1"]:
        check(want in out, f"DHCP wrapper parser: missing {want!r} in:\n{out}{r.stderr}")
    check(not (td / "PWNED").exists(), "lease file was executed, not parsed")

    # hook address validator (pure shell)
    hbody = extract(hook, "valid_ipv4() {", '\ncase "$reason"')
    hscript = hbody + r"""
for v in 192.168.1.1 0.0.0.0 255.255.255.0 008.0.0.1; do valid_ipv4 "$v" && echo "hip[$v]=ok" || echo "hip[$v]=BAD"; done
for v in 256.1.1.1 1.2.3 1.2.3.4.5 1.2.3. a.b.c.d "" ".1.2.3" "1.2.3.4'"; do valid_ipv4 "$v" && echo "hip[$v]=BAD" || echo "hip[$v]=rejected"; done
echo "list=$(valid_list 10.0.0.1 bogus 8.8.8.8 999.1.1.1)"
"""
    p = td / "h.sh"; p.write_text(hscript)
    r = run(runner + [str(p)])
    out = r.stdout
    for want in ["hip[192.168.1.1]=ok", "hip[008.0.0.1]=ok", "hip[256.1.1.1]=rejected",
                 "hip[1.2.3]=rejected", "hip[1.2.3.4.5]=rejected", "hip[1.2.3.]=rejected",
                 "list=10.0.0.1 8.8.8.8"]:
        check(want in out, f"DHCP hook validator: missing {want!r} in:\n{out}{r.stderr}")

# --- selftest holds off until bootCompleted + lid arming --------------------
# A cold Old 3DS first boot can take >300 s to reach bootCompleted; the lid
# sensor is armed another 15 s later.  Work on whitespace-normalised text so
# shell wrapping/indentation does not break the check.
st = norm(extract(init, "if [ -x /bin/selftest ]", '/bin/selftest >'))
marker = st.find("PowerManagerService: bootCompleted")
check(marker != -1, "selftest subshell does not wait for PowerManagerService: bootCompleted")
if marker != -1:
    loops = list(re.finditer(r'while\s*\[\s*"?\$i"?\s*-lt\s+(\d+)\s*\]', st[:marker]))
    check(bool(loops), "selftest bootCompleted wait loop has no numeric bound")
    if loops:
        bound = int(loops[-1].group(1))
        check(bound >= 600,
              f"selftest bootCompleted wait bound {bound} s < 600 s (cold Old 3DS boot can exceed 300 s)")
    guard = re.search(r'\[\s*"?\$i"?\s*-lt\s+(\d+)\s*\]\s*&&\s*sleep\s+(\d+)', st[marker:])
    check(guard is not None, "selftest has no post-bootCompleted sleep guard before /bin/selftest")
    if guard is not None:
        check(int(guard.group(2)) >= 20,
              f"selftest post-bootCompleted guard sleeps {guard.group(2)} s < 20 s (lid arms +15 s after bootCompleted)")

# --- gbcoid-setup: seeded preferences, engine lib links, log copy ------------

with tempfile.TemporaryDirectory() as td:
    td = pathlib.Path(td)
    gbc_dir = td / "data" / "com.androidemu.gbc"
    system_lib = td / "system" / "lib"
    probe_dir = td / "probe"
    logdir = td / "CYANO3DS"
    for d in (gbc_dir, system_lib, probe_dir, logdir):
        d.mkdir(parents=True)
    for lib in ("libgbc.so", "libemumedia.so", "libemu.so"):
        (system_lib / lib).write_text("fake")

    env = dict(os.environ, GBC_DIR=str(gbc_dir), SYSTEM_LIB=str(system_lib),
               PROBE_DIR=str(probe_dir), LOGDIR=str(logdir),
               GBC_MAX_TRIES="1", GBC_SLEEP="0")
    r = run([str(INITRAMFS_SRC / "bin" / "gbcoid-setup")], env=env)
    check(r.returncode == 0, f"gbcoid-setup failed: {r.stderr}")

    prefs = gbc_dir / "shared_prefs" / "com.androidemu.gbc_preferences.xml"
    check(prefs.is_file(), "gbcoid-setup did not create GBCoid preferences")
    if prefs.is_file():
        xml = prefs.read_text()
        for want in ('<int name="gamepad_A" value="23" />',
                     '<int name="gamepad_B" value="62" />',
                     '<int name="gamepad_select" value="61" />',
                     '<int name="gamepad_start" value="66" />',
                     '<int name="gamepad_A_turbo" value="71" />',
                     '<int name="gamepad_B_turbo" value="72" />'):
            check(want in xml, f"GBCoid preferences missing {want!r}:\n{xml}")
        mode = prefs.stat().st_mode & 0o777
        check(mode in (0o660, 0o666), f"GBCoid preferences mode {mode:04o} not 0660/0666")

    for lib in ("libgbc.so", "libemumedia.so", "libemu.so"):
        link = gbc_dir / "lib" / lib
        check(link.is_symlink() and link.readlink() == system_lib / lib,
              f"GBCoid engine lib link missing/wrong: {link}")
    check((probe_dir / "gbc-lib.log").is_file(), "gbcoid-setup did not write probe gbc-lib.log")
    check((logdir / "gbc-lib.log").read_text() == (probe_dir / "gbc-lib.log").read_text()
          and "libgbc.so" in (logdir / "gbc-lib.log").read_text(),
          "gbcoid-setup did not copy gbc-lib.log to LOGDIR")

done()

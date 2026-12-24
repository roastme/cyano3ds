#!/usr/bin/env python3
"""P1 init/userspace robustness (improvement audit, second P1 segment).

One tmpfs->SD flusher (atomic, change-skipping, log-capping, bounded probe
tmpfs, rotation that includes tombstones/crash dirs), validated card numeric
flags, an honest DHCP publisher (no invented mask/DNS/lease, parsed-and-
validated lease file, republish on late/renewed leases until dhcpcd exits),
heartbeat gated on the card diag flag with correct task paths, strict
memguard FIFO validation with starttime-revalidated SIGKILL, a normal Android
screen timeout with a one-time stay-on migration, and lateprobe/appwatch that no longer
mask failures, remount debugfs unconditionally, act on stale PIDs, or block
app detection for a minute.

String checks pin the ordering/structure the host cannot run; the numeric
validators, memguard's apply_adj/proc_starttime, the DHCP address validators
and the lease-file parser are extracted from the real scripts and executed.
"""
import tempfile
from t3ds import *

init = read(INITRAMFS_SRC / "init.sh.in")
ninit = norm(init)
memguard = read(INITRAMFS_SRC / "bin/memguard")
heartbeat = read(INITRAMFS_SRC / "bin/heartbeat")
lateprobe = read(INITRAMFS_SRC / "bin/lateprobe")
appwatch = read(INITRAMFS_SRC / "bin/appwatch")
wrapper = read(INITRAMFS_SRC / "bin/dhcpcd_wlan0.sh")
hook = read(INITRAMFS_SRC / "bin/dhcpcd-hook.sh")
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
                   ("dhcpcd_wlan0.sh", wrapper), ("dhcpcd-hook.sh", hook)]:
    sh_n(text, name)

# --- probe tmpfs is bounded ---------------------------------------------------
check("mount -t tmpfs -o size=16m none /mnt/probe" in ninit,
      "/mnt/probe tmpfs has no size bound")

# --- heartbeat/hbfb start only after the card diag flag is read --------------
diag_read = init.index('[ -e "$LOGDIR/diag" ] && DIAG=1')
hb_start = init.index("nice -n -20 heartbeat")
check(diag_read < hb_start, "heartbeat still starts before CYANO3DS/diag is read")
check(init.count("nice -n -20 heartbeat") == 1, "heartbeat started more than once")

# --- FIRST BOOT console heartbeat is gated on a real first boot + BOOT-OK ---
fb_detect = init.index("FIRST_BOOT=0")
fb_android = init.index("Android is starting now")
sysmon = init.index("sysmon: the moment system_server dies")
check(fb_detect < fb_android < sysmon,
      "FIRST_BOOT detection is not before sysmon/Android startup")
check("[ -e /data/system/packages.xml ] || FIRST_BOOT=1" in init,
      "FIRST_BOOT is not detected from the missing package database")
hb_block = init[init.index("Visible progress on a real first boot only"):]
hb_block = hb_block[:hb_block.index("sleep 2")]
check('[ "$FIRST_BOOT" = 1 ]' in hb_block
      and '[ ! -e "$LOGDIR/BOOT-OK.txt" ]' in hb_block,
      "FIRST BOOT heartbeat is not gated on first boot and BOOT-OK")
check("collecting certs" not in init and "/61 packages scanned" not in init,
      "FIRST BOOT heartbeat still prints the bogus package count")

# --- single atomic flusher, bounded logs, wider rotation ---------------------
check(init.count("flush_one() {") == 1, "log flusher is not unique (flush_one defs != 1)")
check("cmp -s \"$src\" \"$dst\"" in ninit, "flusher does not skip unchanged files (cmp)")
check('tmp="${dst%/*}/.${dst##*/}.tmp"' in init, "flusher copy is not tmp+rename atomic")
check("LOG_CAP=262144" in ninit, "card log cap missing")
check('tail -c "$LOG_CAP"' in ninit, "log cap_file does not tail -c")
check("for f in flips.log dataflush.log" in ninit,
      "flusher does not cap flips/dataflush logs")
check("cap_file /mnt/probe/flips.log" in ninit, "probe flips.log is not capped")
for gone, what in [
    ('cp "$f" "$LOGDIR/"', "old non-atomic flusher copy"),
    ('cp /mnt/probe/late-diag.txt "$LOGDIR/late-diag.txt"', "second (late-diag) flusher"),
    ('cp /mnt/probe/ps.txt "$LOGDIR/ps.txt"', "ps-loop direct copy racing the flusher"),
    ('cp /mnt/probe/android-init.log "$LOGDIR/android-init.log"', "ps-loop direct copy racing the flusher"),
    ('>> "$LOGDIR/flips.log"', "flips logger writing straight to the card"),
]:
    check(gone not in init, f"removed racing writer still present: {what}")
check('>> /mnt/probe/flips.log' in ninit, "flips logger does not write the probe tmpfs")
rot = init.index('"$LOGDIR"/tombstones')
check("crash-*" in init[rot:rot + 400], "rotation does not move crash-* dirs")
check('[ -e "$f" ] || continue' in init, "rotation does not handle non-file entries")
check("cmp " in mkinit.split("INIT_APPLETS=")[1].split('"')[1] or "cmp" in
      mkinit[mkinit.index("INIT_APPLETS="):mkinit.index("INIT_APPLETS=") + 400],
      "cmp applet not in INIT_APPLETS (flusher needs it)")

# sqlite stderr goes to the tmpfs boot log, not straight to the card file the
# flusher mirrors (that raced every 10 s).
check('2>>"$LOGDIR/init.log"' not in init, "sqlite stderr still appends directly to the card init.log")
check(init.count('2>>"${LOGF:-/dev/null}"') >= 3, "sqlite stderr not redirected to $LOGF")

# --- numeric card flags are validated, not charset-stripped ------------------
for gone in ["tr -dc '0-9-'", "tr -dc '0-9.'"]:
    check(gone not in init, f"charset-strip still present: {gone}")
check("valid_screen_timeout" in init and "valid_anim_scale" in init,
      "numeric flag validators missing from init")
check("rejected" in init, "invalid numeric flags are not logged as rejected")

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

# --- heartbeat reads the top thread under task/ -------------------------------
for gone in ['"/proc/$top/', "'/proc/$top/"]:
    check(gone not in heartbeat, f"heartbeat still reads {gone} (TID as PID)")
for want in ['"/proc/$SYS/task/$top/stat"', '"/proc/$SYS/task/$top/wchan"',
             '"/proc/$SYS/task/$top/syscall"']:
    check(want in heartbeat, f"heartbeat does not read {want}")

# --- memguard: strict FIFO validation + starttime-revalidated kill -----------
check("''|*[!0-9-]*)" not in memguard, "memguard still allows '-' anywhere in PID/ADJ")
check("proc_starttime" in memguard and "NOWSTART" in memguard and "BESTSTART" in memguard,
      "memguard kill_one does not capture/revalidate starttime")
check(memguard.index("NOWSTART=$(proc_starttime") < memguard.index("kill -9"),
      "memguard SIGKILLs before the starttime revalidation")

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

# --- DHCP: no invented values, validated lease, no 40 s give-up ---------------
for gone, what in [
    ("255.255.255.0", "invented /24 mask"),
    ('dns1="$gw"', "gateway invented as DNS"),
    ("86400", "invented lease time"),
    ('. "$LEASE"', "lease file sourced by the root wrapper"),
    ('while [ "$i" -lt 40 ]', "40 s give-up bound"),
]:
    check(gone not in wrapper, f"DHCP wrapper: {what} still present")
check("valid_ipv4" in wrapper and "lease_val" in wrapper,
      "DHCP wrapper does not validate/parse the lease file")
check("while true; do" in wrapper and 'kill -0 "$DHCPCD_PID"' in wrapper,
      "DHCP wrapper does not poll until dhcpcd exits")
check("incomplete/invalid" in wrapper, "DHCP wrapper does not reject incomplete lease files")
check('setprop dhcp.$IFACE.result failed' in wrapper, "DHCP wrapper never publishes result=failed")

# hook: atomic lease file, validated fields
check("valid_ipv4" in hook and "LEASETMP" in hook and 'mv -f "$LEASETMP"' in hook,
      "DHCP hook does not validate + atomically write the lease file")
check("> /data/misc/dhcp/wlan0.lease.env" not in hook,
      "DHCP hook still writes the lease file non-atomically")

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

# --- no keep-awake helper, no stay-on wake lock -----------------------------
for gone, what in [
    ("PortHelper", "PortHelper kept in the init"),
    ("porthelper.jar", "porthelper.jar still installed/started"),
    ("svc power stayon true", "stayon true still holds a wake lock while charging"),
    ("SCREEN_TIMEOUT=-1", "the screen timeout is still forced to -1"),
    ("disableKeyguard", "the init still disables the stock keyguard"),
]:
    check(gone not in init, f"removed keep-awake path still present: {what}")
check("svc power stayon false" in init and "/data/.cyano3ds_stayon_reset" in init,
      "no first-boot stay-on=0 migration with a no-wake-lock settings reload")
check('if [ -n "$SCREEN_TIMEOUT" ]' in init and
      'valid_screen_timeout "$UI_SCREEN_TIMEOUT"' in init and
      "/data/.cyano3ds_screen_awake" in init,
      "no card/Settings.System timeout override or one-time screen-awake marker")
check("VALUES ('screen_off_timeout', '-1')" in init and
      "one-time default: never auto-sleep/lock" in init and
      ".cyano3ds_timeout_reset" not in init and
      "VALUES ('screen_off_timeout', '60000')" not in init,
      "no one-time -1 default migration (or a stale 60000 migration remains)")

# --- lid sensor arming + generic pre-suspend hook sysfs wiring ----------------
check("LID_SYSFS=\"sleep_on_close\"" in init and
      "LID_SYSFS=\"lid_enabled\"" in init and
      "*/\"$LID_SYSFS\"" in init and
      "*/presuspend_hook" in init,
      "init does not wire switchable sleep_on_close / lid_enabled and presuspend_hook")
check("sleep_hook" not in init and "/bin/lid-sleep-hook" not in init,
      "init still uses the old lid sleep_hook name")
check("/bin/powerkey" in init and "POWERKEY_PID" in init and
      "POWER_MODE" in init,
      "init does not manage /bin/powerkey based on POWER_MODE")
check("/bin/presuspend" in init and "/bin/pre-shutdown" in init,
      "the generic pre-suspend or final shutdown helper is not installed")

# --- lateprobe: no masked grep, no unconditional remount, fresh PIDs ----------
check(lateprobe.count("mount -t debugfs") == 1,
      "lateprobe still mounts debugfs unconditionally (want: ensure_debugfs only)")
check("grep -q ' /sys/kernel/debug ' /proc/mounts" in lateprobe,
      "lateprobe does not check /proc/mounts before mounting debugfs")
check("binder/state 2>/dev/null | head" not in lateprobe and "binder-quick.txt" in lateprobe,
      "lateprobe still masks the binder grep failure behind head")
check("SYS=$(ps" not in lateprobe and "SYS=$(find_sys)" in lateprobe,
      "lateprobe still captures system_server once at startup")
check("now_start=$(proc_starttime" in lateprobe and
      lateprobe.index("now_start=$(proc_starttime") < lateprobe.index("kill -3"),
      "lateprobe SIGQUITs without an immediate starttime revalidation")
check("for LV in loop0 loop1" in lateprobe, "lateprobe loop still clobbers $L (output path)")

# --- appwatch: heavy block backgrounded ---------------------------------------
check(") &" in appwatch, "appwatch heavy block is not backgrounded")
bg = appwatch.index(") &")
check(appwatch.index('seen="$cur"') < bg, "appwatch backgrounds before setting seen")
check('"/bin/lateprobe "watchj" java' in appwatch or "/bin/lateprobe \"watchj\" java" in appwatch,
      "appwatch java dump missing after backgrounding")
check(appwatch.index("/bin/lateprobe") < bg,
      "appwatch lateprobe calls are not inside the background block")

done()

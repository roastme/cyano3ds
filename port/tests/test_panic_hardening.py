#!/usr/bin/env python3
"""Panic hardening and CPU-hotplug RCU fix.

An oops used to become an immediate panic (CM init.rc panic_on_oops=1),
stopping kmsgdump before the oops head reached the SD card.  The second
light-sleep suspend also ran the ARM11 MPCore park/unpark CPU-hotplug path;
5.11's rcutree_prepare_cpu() adjusted the control CPU's dynticks counter
instead of the incoming CPU's, leaving resuscitated CPUs in RCU extended
quiescent state (the hardware log's rcu_momentary_dyntick_idle warning in
multi_cpu_stop(), CPU1/migration/1).  Backport the upstream RCU and
stop_machine fixes rather than skipping CPU freeze.
"""
import pathlib
import subprocess
import tempfile

from t3ds import *


def write(root, rel, text):
    path = root / rel
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text)
    return path


def run_initrc(root, flavor):
    return subprocess.run(
        ["python3", str(SCRIPTS / "fix-cm-init-rc.py"), str(root), flavor],
        capture_output=True, text=True, check=False)


# fix-cm-init-rc.py: panic_on_oops=0, panic=0, idempotent on all flavors.
for flavor in ("cm6", "cm7"):
    rc_txt = ("on init\n"
              "    write /proc/sys/kernel/panic_on_oops 1\n"
              "    export ANDROID_CACHE /cache\n"
              "    mount yaffs2 mtd@system /system\n"
              "\n"
              "service servicemanager /system/bin/servicemanager\n"
              "    user system\n"
              "    critical\n")
    with tempfile.TemporaryDirectory() as td:
        root = pathlib.Path(td)
        rc = write(root, "system/core/rootdir/init.rc", rc_txt)
        r1 = run_initrc(root, flavor)
        check(r1.returncode == 0, f"fix-cm-init-rc.py {flavor} failed: {r1.stderr}")
        s1 = read(rc)
        check("write /proc/sys/kernel/panic_on_oops 0" in s1
              and "write /proc/sys/kernel/panic_on_oops 1" not in s1,
              f"fix-cm-init-rc.py {flavor} did not disable panic_on_oops")
        check("write /proc/sys/kernel/panic 0" in s1,
              f"fix-cm-init-rc.py {flavor} did not set panic=0")
        check("oops must not panic before kmsgdump" in s1,
              f"fix-cm-init-rc.py {flavor} missing panic hardening comment")
        r2 = run_initrc(root, flavor)
        check(r2.returncode == 0, f"fix-cm-init-rc.py {flavor} second run failed")
        check(read(rc) == s1, f"fix-cm-init-rc.py {flavor} is not idempotent")

# initramfs /init sets the same sysctls before Android init starts.
init_src = read(INITRAMFS_SRC / "init.sh.in")
check("echo 0 > /proc/sys/kernel/panic_on_oops" in init_src,
      "initramfs init.sh.in does not clear panic_on_oops early")
check("echo 0 > /proc/sys/kernel/panic" in init_src,
      "initramfs init.sh.in does not clear panic_timeout early")
check('"kernel/panic_on_oops 0" "kernel/panic 0"' in init_src,
      "initramfs init.sh.in does not log the panic sysctls")

# Kernel source: the unsafe CPU-freeze skip is gone; RCU/stop_machine fixes
# are applied idempotently by apply-kernel-port.sh.
pm = read(PORT / "kernel/arch/arm/mach-ctr/pm.c")
check("ctr_pm_skip_cpu_freeze" not in pm,
      "pm.c still exports the unsafe light-sleep CPU-freeze skip")
check("if (num_online_cpus() > 1)" in pm,
      "pm.c lost the SMP sleep invariant")
apply = read(SCRIPTS / "apply-kernel-port.sh")
check("ctr_pm_skip_cpu_freeze" not in apply
      and "if (ctr_pm_skip_cpu_freeze())" not in apply,
      "apply-kernel-port.sh still patches freeze_secondary_cpus")
check("[3ds] rcu_dynticks_eqs_online() moved to rcu_cpu_starting()" in apply,
      "apply-kernel-port.sh missing RCU dynticks hotplug fix")
check("[3ds] stop_machine: rcu_momentary_dyntick_idle after IRQ disable" in apply,
      "apply-kernel-port.sh missing stop_machine rcu_momentary fix")

# Idempotence of both embedded kernel hunks on fixtures.
rcu_fixture = (
    "int rcutree_prepare_cpu(unsigned int cpu)\n"
    "{\n"
    "\trdp->dynticks_nesting = 1;\t/* CPU not up, no tearing. */\n"
    "\trcu_dynticks_eqs_online();\n"
    "\traw_spin_unlock_rcu_node(rnp);\t\t/* irqs remain disabled. */\n"
    "\treturn 0;\n"
    "}\n"
    "\n"
    "void rcu_cpu_starting(unsigned int cpu)\n"
    "{\n"
    "\trdp = per_cpu_ptr(&rcu_data, cpu);\n"
    "\tif (rdp->cpu_started)\n"
    "\t\treturn;\n"
    "\trdp->cpu_started = true;\n"
    "\n"
    "\trnp = rdp->mynode;\n"
    "\tmask = rdp->grpmask;\n"
    "\tWRITE_ONCE(rnp->ofl_seq, rnp->ofl_seq + 1);\n"
    "\tWARN_ON_ONCE(!(rnp->ofl_seq & 0x1));\n"
    "\tsmp_mb(); // Pair with rcu_gp_cleanup()'s ->ofl_seq barrier().\n"
    "}\n")
stop_fixture = (
    "static int multi_cpu_stop(void *data)\n"
    "{\n"
    "\tdo {\n"
    "\t\tif (newstate != curstate) {\n"
    "\t\t\tack_state(msdata);\n"
    "\t\t} else if (curstate > MULTI_STOP_PREPARE) {\n"
    "\t\t\t/*\n"
    "\t\t\t * At this stage all other CPUs we depend on must spin\n"
    "\t\t\t * in the same loop. Any reason for hard-lockup should\n"
    "\t\t\t * be detected and reported on their side.\n"
    "\t\t\t */\n"
    "\t\t\ttouch_nmi_watchdog();\n"
    "\t\t}\n"
    "\t\trcu_momentary_dyntick_idle();\n"
    "\t} while (curstate != MULTI_STOP_EXIT);\n"
    "}\n")
with tempfile.TemporaryDirectory() as td:
    kd = pathlib.Path(td)
    write(kd, "kernel/rcu/tree.c", rcu_fixture)
    write(kd, "kernel/stop_machine.c", stop_fixture)
    for title in ("# CPU-hotplug RCU dynticks bookkeeping",
                  "# stop_machine: rcu_momentary_dyntick_idle()"):
        start = apply.index(title)
        start = apply.index("python3 - \"$KD\" <<'PY'\n", start)
        block = apply[start:].split("\nPY\n", 1)[0].split("\n", 1)[1]
        block = block.replace('kd = pathlib.Path(sys.argv[1])',
                              f'kd = pathlib.Path({str(kd)!r})')
        snapshots = []
        for i in range(2):
            r = subprocess.run(["python3", "-c", block],
                               capture_output=True, text=True)
            check(r.returncode == 0,
                  f"{title} hunk run {i} failed: {r.stderr}")
            snapshots.append({rel: read(kd / rel)
                              for rel in ("kernel/rcu/tree.c",
                                          "kernel/stop_machine.c")})
        check(snapshots[0] == snapshots[1], f"{title} hunk is not idempotent")
    rcu = read(kd / "kernel/rcu/tree.c")
    check(rcu.count("rcu_dynticks_eqs_online();") == 1
          and "[3ds] run on the incoming CPU" in rcu,
          "RCU dynticks fix did not move the call to rcu_cpu_starting()")
    stop = read(kd / "kernel/stop_machine.c")
    check(stop.count("rcu_momentary_dyntick_idle();") == 1
          and "/* [3ds] stop_machine: rcu_momentary_dyntick_idle after IRQ disable */" in stop,
          "stop_machine fix did not restrict rcu_momentary_dyntick_idle()")

# kmsgdump remains the durable oops-capture channel.
kmsgdump = read(USERLAND / "tests/kmsgdump.c")
check("copy_oops_tail(path)" in kmsgdump and "fsync(out)" in kmsgdump,
      "kmsgdump no longer durably captures the oops tail")

done()

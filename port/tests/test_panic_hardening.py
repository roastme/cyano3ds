#!/usr/bin/env python3
"""Panic hardening and CPU-hotplug RCU fix — behavioural checks.

Runs fix-cm-init-rc.py on fixture init.rc files across flavors (checking
panic_on_oops=0, panic=0 and idempotence) and exercises the embedded
kernel-hunk python blocks from apply-kernel-port.sh twice against fixture
RCU / stop_machine source trees (checking correctness and idempotence).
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

# Idempotence of both embedded kernel hunks on fixtures.
apply = read(SCRIPTS / "apply-kernel-port.sh")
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

# Android logger ring: record/wrap/length guards must use >= so a record
# touching the exact buffer size cannot wrap to offset 0 and be mistaken for
# the empty state.  The end watermark preserves unread entries across wraps.
logger = read(PORT / "kernel/drivers/staging/android/logger.c")
check("if (reclen + sizeof(u32) >= LOGGER_BUFFER_SIZE)" in logger,
      "logger.c: record size guard does not reject an exact-size record")
check(logger.count("if (log->tail + entry_sz >= log->size)") == 1
      and "if (log->tail + entry_sz > log->size)" not in logger,
      "logger.c: tail wrap check must use >=")
check(logger.count("len + sizeof(u32) >= log->size") == 2
      and "len + sizeof(u32) > log->size" not in logger,
      "logger.c: both entry length guards must use >=")
check("if (log->head == log->tail)" in logger
      and "log->head = log->tail = log->end = 0;" in logger
      and "log->end - log->head" in logger,
      "logger.c: wrap does not reset head/end on an empty ring or guard GET_LOG_LEN")

# GPIO IRQ storm: level-triggered consumers must be accepted and the irq
# domain must use handle_level_irq so IRQF_ONESHOT threaded handlers mask it.
gpio = read(PORT / "kernel/drivers/platform/nintendo3ds/ctr_gpio.c")
check("girq->handler = handle_level_irq;" in gpio
      and "girq->handler = handle_simple_irq;" not in gpio,
      "ctr_gpio.c: irq domain must use handle_level_irq")
for trig in ("IRQ_TYPE_EDGE_RISING", "IRQ_TYPE_EDGE_FALLING",
             "IRQ_TYPE_LEVEL_HIGH", "IRQ_TYPE_LEVEL_LOW"):
    check(f"type != {trig}" in gpio,
          f"ctr_gpio.c: irq_set_type does not accept {trig}")

# apply-kernel-port.sh installs the fixed ctr_gpio.c into the kernel tree.
install_line = ('install -m 644 "$PORT/kernel/drivers/platform/nintendo3ds/ctr_gpio.c"')
check(install_line in apply
      and '"$KD/drivers/platform/nintendo3ds/ctr_gpio.c"' in apply,
      "apply-kernel-port.sh does not install ctr_gpio.c")

done()

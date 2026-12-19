#!/usr/bin/env python3
"""Run the self-contained patch helpers twice against throw-away trees.

Regressions in an apply script are easy to miss until a second
apply-kernel-port.sh / build-* run duplicates a Kconfig entry or grows a DT
node.  Each fixture here is the minimal pre-patch tree the script expects; the
second run must succeed and leave the touched files byte-identical.
"""
import hashlib
import tempfile
from t3ds import *


def digest(root):
    files = {}
    for p in sorted(root.rglob("*")):
        if p.is_file():
            files[str(p.relative_to(root))] = hashlib.sha256(p.read_bytes()).hexdigest()
    return files


def run_twice(script, root):
    out = []
    for attempt in (1, 2):
        r = run(["python3", str(SCRIPTS / script), str(root)], timeout=30)
        check(r.returncode == 0,
              f"{script} failed on run {attempt}: {r.stderr.strip() or r.stdout.strip()}")
        out.append(digest(root))
    if len(out) == 2:
        check(out[0] == out[1], f"{script} changed files on its second run")
    return out[-1]


def write(root, rel, text):
    p = root / rel
    p.parent.mkdir(parents=True, exist_ok=True)
    p.write_text(text)
    return p


# --- fix-cpu-arch.py --------------------------------------------------------
with tempfile.TemporaryDirectory() as td:
    root = pathlib.Path(td)
    setup = write(root, "arch/arm/kernel/setup.c",
                  "static int __get_cpu_architecture(void)\n{\n\tint cpu_arch;\n"
                  "\treturn CPU_ARCH_UNKNOWN;\n}\n")
    run_twice("fix-cpu-arch.py", root)
    s = read(setup)
    check(s.count("3DS ARM11 is really ARMv6K") == 1, "fix-cpu-arch.py duplicated its override")
    check(s.count("return CPU_ARCH_ARMv6;") == 1, "fix-cpu-arch.py did not force ARMv6")

# --- patch-firm-loader-clock.py --------------------------------------------
with tempfile.TemporaryDirectory() as td:
    root = pathlib.Path(td)
    smp = write(root, "arm11/source/smp.c",
                "\tdownclock();\n\tsetup_overlays();\n\t// upclock();\n\tgic_send_swi(2, 2);\n")
    run_twice("patch-firm-loader-clock.py", root)
    s = read(smp)
    check("upclock(); /* Cyano3DS port" in s, "patch-firm-loader-clock.py did not restore upclock()")
    check(s.count("upclock();") == 1, "patch-firm-loader-clock.py duplicated upclock()")

# --- patch-firm-loader-smp-eoi.py ------------------------------------------
with tempfile.TemporaryDirectory() as td:
    root = pathlib.Path(td)
    start = write(root, "arm11/source/start.S",
                  "\tmrc p15, 0, r0, c0, c0, 5\n"
                  "\tands r0, r0, #3\n"
                  "\t@ Fall through into smp_boot\n")
    run_twice("patch-firm-loader-smp-eoi.py", root)
    s = read(start)
    check(s.count("Cyano3DS SMP EOI") == 1, "patch-firm-loader-smp-eoi.py duplicated its block")
    check("GICC_EOIR" in s and "DSB" in s, "patch-firm-loader-smp-eoi.py did not add GICC_EOIR + DSB")

# --- fix-buttons.py ---------------------------------------------------------
with tempfile.TemporaryDirectory() as td:
    root = pathlib.Path(td)
    dtsi = write(root, "arch/arm/boot/dts/nintendo3ds.dtsi",
                 "\thid_buttons {\n\t\told {\n\t\t\tlinux,code = <1>;\n\t\t};\n\t};\n\n&i2c3 {\n};\n")
    run_twice("fix-buttons.py", root)
    s = read(dtsi)
    check(s.count("hid_buttons {") == 1, "fix-buttons.py duplicated the hid_buttons node")
    check("gpios = <&hid 11 GPIO_ACTIVE_LOW>;" in s, "fix-buttons.py did not rebuild the button map")

# --- fix-mcu-home-button.py -------------------------------------------------
with tempfile.TemporaryDirectory() as td:
    root = pathlib.Path(td)
    dtsi = write(root, "arch/arm/boot/dts/nintendo3ds.dtsi",
                 "\tmcu_buttons {\n\t\tcompatible = \"gpio-keys\";\n"
                 "\t\tpower {\n\t\t\tlinux,code = <KEY_POWER>;\n\t\t};\n"
                 "\t\thome {\n\t\t\tlinux,code = <KEY_MENU>;\n\t\t};\n\t};\n")
    run_twice("fix-mcu-home-button.py", root)
    s = read(dtsi)
    check(s.count("mcu_home_buttons {") == 1, "fix-mcu-home-button.py duplicated its split node")
    check("linux,code = <KEY_HOME>;" in s, "fix-mcu-home-button.py did not map Home to KEY_HOME")

# --- add-ctr-cpufreq.py -----------------------------------------------------
with tempfile.TemporaryDirectory() as td:
    root = pathlib.Path(td)
    write(root, "Makefile", "# fake kernel\n")
    kconfig = write(root, "drivers/platform/nintendo3ds/Kconfig",
                    "if NINTENDO3DS\n\nendif # NINTENDO3DS_PLATFORM_DEVICES\n")
    mk = write(root, "drivers/platform/nintendo3ds/Makefile", "")
    dtsi = write(root, "arch/arm/boot/dts/nintendo3ds.dtsi",
                 "\tcpuclk: refclk268mhz {\n\t\tcompatible = \"fixed-clock\";\n\t};\n\n"
                 "\ttimer: twd-timer@17e00600 {\n"
                 "\t\tclocks = <&refclk>;\n"
                 "\t\t};\n")
    run_twice("add-ctr-cpufreq.py", root)
    check(read(kconfig).count("config CTR_CPUFREQ") == 1,
          "add-ctr-cpufreq.py duplicated the Kconfig entry")
    check(read(mk).count("CONFIG_CTR_CPUFREQ") == 1,
          "add-ctr-cpufreq.py duplicated the Makefile line")
    s = read(dtsi)
    check(s.count("twdclk: twd-clock") == 1, "add-ctr-cpufreq.py duplicated the twdclk node")
    check(s.count("clocks = <&twdclk>;") == 1, "add-ctr-cpufreq.py did not reparent the timer")
    check("clocks = <&refclk>;" not in s, "add-ctr-cpufreq.py left the timer on refclk")

# --- fix-cm6-lowmem.py / fix-cm6-oomadj.py ---------------------------------
with tempfile.TemporaryDirectory() as td:
    root = pathlib.Path(td)
    ams = write(root, "frameworks/base/services/java/com/android/server/am/ActivityManagerService.java",
                "class ActivityManagerService {\n"
                "    static final int MAX_HIDDEN_APPS = 15;\n}\n")
    run_twice("fix-cm6-lowmem.py", root)
    s = read(ams)
    check(s.count("MAX_HIDDEN_APPS = 3;") == 1 and "MAX_HIDDEN_APPS = 15;" not in s,
          "fix-cm6-lowmem.py did not replace MAX_HIDDEN_APPS exactly once")

with tempfile.TemporaryDirectory() as td:
    root = pathlib.Path(td)
    proc = write(root, "frameworks/base/core/jni/android_util_Process.cpp",
                 "        int fd = open(text, O_WRONLY);\n"
                 "        if (fd >= 0) {\n"
                 "            sprintf(text, \"%d\", adj);\n"
                 "            write(fd, text, strlen(text));\n"
                 "            close(fd);\n"
                 "        }\n"
                 "        return true;\n")
    run_twice("fix-cm6-oomadj.py", root)
    s = read(proc)
    check(s.count('open("/dev/oomadj"') == 1,
          "fix-cm6-oomadj.py duplicated the /dev/oomadj write")

# --- fix-cm6-packages-timestamp.py ------------------------------------------
with tempfile.TemporaryDirectory() as td:
    root = pathlib.Path(td)
    pms = write(root, "frameworks/base/services/java/com/android/server/PackageManagerService.java",
                "        public void setTimeStamp(long newStamp, String newStampStr) {\n"
                "            timeStamp = newStamp;\n"
                "            timeStampString = newStampStr;\n"
                "        }\n")
    run_twice("fix-cm6-packages-timestamp.py", root)
    s = read(pms)
    check(s.count("timeStampString = newStampStr != null") == 1
          and "Long.toString(newStamp)" in s,
          "fix-cm6-packages-timestamp.py did not make the timestamp string null-safe")

# --- fix-arm9-pxi-timeout.py (CRLF file) ------------------------------------
with tempfile.TemporaryDirectory() as td:
    root = pathlib.Path(td)
    body = (
        "static void on_pxi_recv(u32 irqn) {\r\n"
        "\tswitch (reg) {\r\n"
        "\t\tcase 0: // READ REGISTER\r\n"
        "\t\t\tdata = vman_reg_read(dev, reg);\r\n"
        "\t\t\twhile(pxi_is_tx_full());\r\n"
        "\t\t\tpxi_send(data);\r\n"
        "\t\t\tbreak;\r\n"
        "\t\tcase 1: // WRITE REGISTER\r\n"
        "\t\t\twhile(pxi_is_rx_empty());\r\n"
        "\t\t\tdata = pxi_recv();\r\n"
        "\t\t\tvman_reg_write(dev, reg, data);\r\n"
        "\t\t\tbreak;\r\n"
        "\t}\r\n"
        "}\r\n"
        "void NORETURN on_pxi_irq(void) {}\r\n")
    p = root / "source/main.c"
    p.parent.mkdir(parents=True)
    p.write_bytes(body.encode())
    run_twice("fix-arm9-pxi-timeout.py", root)
    s = p.read_text()
    check(s.count("PXI_WAIT_TIMEOUT") >= 2, "fix-arm9-pxi-timeout.py did not bound both waits")
    check("while(pxi_is_tx_full());" not in s and "while(pxi_is_rx_empty());" not in s,
          "fix-arm9-pxi-timeout.py left an unbounded wait")

done()

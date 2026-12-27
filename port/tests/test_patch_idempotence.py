#!/usr/bin/env python3
"""Run the self-contained patch helpers twice against throw-away trees.

Regressions in an apply script are easy to miss until a second
apply-kernel-port.sh / build-* run duplicates a Kconfig entry or grows a DT
node.  Each fixture here is the minimal pre-patch tree the script expects; the
second run must succeed and leave the touched files byte-identical.
"""
import hashlib
import tarfile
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


def run_twice_args(script, root, *args):
    out = []
    for attempt in (1, 2):
        r = run(["python3", str(SCRIPTS / script), str(root), *args],
                timeout=30)
        check(r.returncode == 0,
              f"{script} {' '.join(args)} failed on run {attempt}: "
              f"{r.stderr.strip() or r.stdout.strip()}")
        out.append(digest(root))
    if len(out) == 2:
        check(out[0] == out[1],
              f"{script} {' '.join(args)} changed files on its second run")
    return out[-1]


def run_refused(script, root, *args):
    r = run(["python3", str(SCRIPTS / script), str(root), *args], timeout=30)
    check(r.returncode != 0,
          f"{script} {' '.join(args)} unexpectedly accepted unknown source")
    return r


def run_expect_failure(argv):
    r = run(argv, timeout=30)
    check(r.returncode != 0, f"expected failure but succeeded: {argv}")
    return r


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

# --- add-ctr-sleep.py -------------------------------------------------------
with tempfile.TemporaryDirectory() as td:
    root = pathlib.Path(td)
    mkm = write(root, "arch/arm/mach-ctr/Makefile",
                "obj-$(CONFIG_ARCH_CTR) += bottom_lcd.o\n")
    hdr = write(root, "arch/arm/mach-ctr/include/mach/platsmp.h",
                "extern void ctr_secondary_startup(void);\n")
    smp = write(root, "arch/arm/mach-ctr/platsmp.c",
                "static int ctr_smp_boot_secondary(unsigned int cpu)\n{\n"
                "\tvoid __iomem *boot_addr;\n"
                "\tboot_addr = ioremap(0, 4);\n"
                "\t\tscu_enable(scu_base);\n"
                "\t.smp_boot_secondary\t= ctr_smp_boot_secondary,\n}\n")
    kc = write(root, "drivers/platform/nintendo3ds/Kconfig",
               "if NINTENDO3DS\n\nendif\n")
    pmk = write(root, "drivers/platform/nintendo3ds/Makefile", "")
    dtsi = write(root, "arch/arm/boot/dts/nintendo3ds.dtsi",
                 "\t\t\t\tmcu-charger@a {\n\t\t\t\t};\n")
    arm_smp = write(root, "arch/arm/kernel/smp.c",
                    "\tif (smp_ops.cpu_die)\n"
                    "\t\tsmp_ops.cpu_die(cpu);\n\n"
                    "\tpr_warn(\"CPU%u: smp_ops.cpu_die() returned, trying to resuscitate\\n\",\n"
                    "\t\tcpu);\n\n"
                    "\t/*\n"
                    "\t * Do not return to the idle loop - jump back to the secondary\n"
                    "\t * cpu initialisation.\n"
                    "\t */\n"
                    "\t__asm__(\"b secondary_start_kernel\");\n")
    run_twice("add-ctr-sleep.py", root)
    s = read(arm_smp)
    check(s.count("[3ds] A returning cpu_die()") == 1
          and s.count("preempt_count_set(PREEMPT_ENABLED);") == 1,
          "add-ctr-sleep.py did not reset preempt_count exactly once")
    check(s.index("smp_ops.cpu_die(cpu)") < s.index("preempt_count_set")
          < s.index('__asm__("b secondary_start_kernel")'),
          "preempt_count reset is not before the secondary restart jump")
    check("ctr_cpu_unpark" in read(smp) and "CTR_LID" in read(kc)
          and "ctr_lid.o" in read(pmk) and "mcu-lid@f" in read(dtsi)
          and "pm.o" in read(mkm) and "ctr_cpu_die" in read(hdr),
          "add-ctr-sleep.py did not apply its other patches idempotently")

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

# --- fix-cm6-boot-completed.py ----------------------------------------------
with tempfile.TemporaryDirectory() as td:
    root = pathlib.Path(td)
    ams = write(root, "frameworks/base/services/java/com/android/server/am/ActivityManagerService.java",
                "import android.os.SystemProperties;\n"
                "class ActivityManagerService {\n"
                "    void finishBooting() {\n"
                "        synchronized (this) {\n"
                "            if (mFactoryTest != SystemServer.FACTORY_TEST_LOW_LEVEL) {\n"
                "                // Tell anyone interested that we are done booting!\n"
                "                broadcastIntentLocked(null, null,\n"
                "                        new Intent(Intent.ACTION_BOOT_COMPLETED, null),\n"
                "                        null, null, 0, null, null,\n"
                "                        android.Manifest.permission.RECEIVE_BOOT_COMPLETED,\n"
                "                        false, false, MY_PID, Process.SYSTEM_UID);\n"
                "            }\n"
                "        }\n"
                "    }\n"
                "}\n")
    run_twice("fix-cm6-boot-completed.py", root)
    s = read(ams)
    check(s.count('SystemProperties.set("sys.boot_completed", "1");') == 1,
          "fix-cm6-boot-completed.py did not set sys.boot_completed exactly once")
    check(s.index('SystemProperties.set("sys.boot_completed", "1");') <
          s.index("new Intent(Intent.ACTION_BOOT_COMPLETED, null)"),
          "sys.boot_completed must be set before ACTION_BOOT_COMPLETED")
    check("[3ds] publish sys.boot_completed" in s and
          "[3ds] publish sys.boot_completed" in read(SCRIPTS / "scan-cm-source.py") and
          "fix-cm6-boot-completed.py" in read(SCRIPTS / "apply-cm6-device.sh"),
          "fix-cm6-boot-completed.py is not wired into apply/scan markers")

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

# --- fix-su-sdk.py (stock, manual CM6 variant, unknown source) --------------
SU_STOCK = (
    "int send_intent(struct su_initiator *from, struct su_request *to,\n"
    "                const char *socket_path, int type)\n"
    "{\n"
    "    char sdk_version_prop[PROPERTY_VALUE_MAX] = \"0\";\n"
    "    property_get(\"ro.build.version.sdk\", sdk_version_prop, \"0\");\n"
    "\n"
    "    int sdk_version = atoi(sdk_version_prop); \n"
    "\n"
    "    sp<IServiceManager> sm = defaultServiceManager();\n"
    "}\n")
with tempfile.TemporaryDirectory() as td:
    root = pathlib.Path(td)
    act = write(root, "system/extras/su/activity.cpp", SU_STOCK)
    run_twice("fix-su-sdk.py", root)
    s = read(act)
    check(s.count("[3ds] force modern sdk") == 1,
          "fix-su-sdk.py duplicated its marker")
    check(s.count("if (sdk_version < 7) sdk_version = 10;") == 1,
          "fix-su-sdk.py did not insert the sdk clamp exactly once")

SU_MANUAL = SU_STOCK.replace(
    "    int sdk_version = atoi(sdk_version_prop); \n",
    "    int sdk_version = atoi(sdk_version_prop); \n"
    "\n"
    "    /* Cyano3DS: manual edit, force a modern value */\n"
    "    if (sdk_version < 7) sdk_version = 10;\n")
with tempfile.TemporaryDirectory() as td:
    root = pathlib.Path(td)
    act = write(root, "system/extras/su/activity.cpp", SU_MANUAL)
    run_twice("fix-su-sdk.py", root)
    check(read(act) == SU_MANUAL,
          "fix-su-sdk.py rewrote the manual CM6 su edit")

with tempfile.TemporaryDirectory() as td:
    root = pathlib.Path(td)
    bad = SU_STOCK.replace("atoi(sdk_version_prop)", "atoi(other_prop)")
    act = write(root, "system/extras/su/activity.cpp", bad)
    run_refused("fix-su-sdk.py", root)
    check(read(act) == bad, "fix-su-sdk.py modified unknown su source")

# --- fix-cm6-ime.py -----------------------------------------------------------
IME_STOCK = (
    "    public boolean onEvaluateFullscreenMode() {\n"
    "        if (mInputEditorInfo != null\n"
    "                && (mInputEditorInfo.imeOptions & EditorInfo.IME_FLAG_NO_FULLSCREEN) != 0) {\n"
    "            return false;\n"
    "        }\n"
    "        return true;\n"
    "    }\n")
with tempfile.TemporaryDirectory() as td:
    root = pathlib.Path(td)
    ims = write(root, "frameworks/base/core/java/android/inputmethodservice/"
                      "InputMethodService.java", IME_STOCK)
    run_twice("fix-cm6-ime.py", root)
    s = read(ims)
    check(s.count("// [3ds] always inline") == 1,
          "fix-cm6-ime.py duplicated its marker")
    check("        return false;\n    }\n" in s,
          "fix-cm6-ime.py did not make the landscape path return false")
    check("        return true;\n" not in s,
          "fix-cm6-ime.py left the landscape return true in place")

with tempfile.TemporaryDirectory() as td:
    root = pathlib.Path(td)
    bad = IME_STOCK.replace("        return true;\n", "        return 1;\n")
    ims = write(root, "frameworks/base/core/java/android/inputmethodservice/"
                      "InputMethodService.java", bad)
    run_refused("fix-cm6-ime.py", root)
    check(read(ims) == bad, "fix-cm6-ime.py modified unknown IME source")

# --- fix-cm-init-dev-mount.py -------------------------------------------------
INIT_C_STOCK = (
    "    mkdir(\"/dev\", 0755);\n"
    "    mount(\"tmpfs\", \"/dev\", \"tmpfs\", 0, \"mode=0755\");\n"
    "    mkdir(\"/dev/pts\", 0755);\n")
with tempfile.TemporaryDirectory() as td:
    root = pathlib.Path(td)
    init_c = write(root, "system/core/init/init.c", INIT_C_STOCK)
    run_twice("fix-cm-init-dev-mount.py", root)
    s = read(init_c)
    check(s.count("[3ds] initramfs already owns /dev") == 1,
          "fix-cm-init-dev-mount.py duplicated its marker")
    check('mount("tmpfs", "/dev", "tmpfs", 0, "mode=0755"); */' in s,
          "fix-cm-init-dev-mount.py did not comment out the /dev mount")

with tempfile.TemporaryDirectory() as td:
    root = pathlib.Path(td)
    bad = INIT_C_STOCK.replace('"mode=0755"', '"mode=0777"')
    init_c = write(root, "system/core/init/init.c", bad)
    run_refused("fix-cm-init-dev-mount.py", root)
    check(read(init_c) == bad,
          "fix-cm-init-dev-mount.py modified unknown init.c")

with tempfile.TemporaryDirectory() as td:
    root = pathlib.Path(td)
    init_c = write(root, "system/core/init/init.c",
                   "int main(void) { return 0; }\n")
    before = read(init_c)
    run_refused("fix-cm-init-dev-mount.py", root)
    check(read(init_c) == before,
          "fix-cm-init-dev-mount.py wrote to unknown source on refusal")

# --- fix-cm-init-rc.py (cm6 / cm7 / cm9) --------------------------------------
CM6_INITRC = (
    "on init\n"
    "    export ANDROID_CACHE /cache\n"
    "\n"
    "    mkdir /sd-ext 0771 system system\n"
    "\n"
    "    mount rootfs rootfs / ro remount\n"
    "    copy /proc/apanic_console /data/dontpanic/apanic_console\n"
    "    copy /proc/apanic_threads /data/dontpanic/apanic_threads\n"
    "    mount yaffs2 mtd@system /system\n"
    "    mount yaffs2 mtd@userdata /data nosuid nodev\n"
    "\n"
    "service servicemanager /system/bin/servicemanager\n"
    "    user system\n"
    "    critical\n"
    "    onrestart restart zygote\n")

with tempfile.TemporaryDirectory() as td:
    root = pathlib.Path(td)
    rc = write(root, "system/core/rootdir/init.rc", CM6_INITRC)
    run_twice_args("fix-cm-init-rc.py", root, "cm6")
    s = read(rc)
    check(s.count("Android-3DS port additions (Froyo)") == 1,
          "fix-cm-init-rc.py cm6 duplicated its additions")
    check(s.count("# Android-3DS port additions (Froyo)") == 1
          and "service wpa_supplicant /system/bin/wpa_supplicant -Dwext" in s,
          "fix-cm-init-rc.py cm6 did not append the 3DS section")
    check(s.count("export ANDROID_CACHE /data") == 1
          and "export ANDROID_CACHE /cache" not in s,
          "fix-cm-init-rc.py cm6 did not move ANDROID_CACHE to /data")
    check(s.count("# [3ds]     mount rootfs rootfs / ro remount") == 1,
          "fix-cm-init-rc.py cm6 did not comment the rootfs remount")
    check(s.count("# [3ds]     mount yaffs2 mtd@system /system") == 1,
          "fix-cm-init-rc.py cm6 did not comment the yaffs2 mounts")
    check(s.count("# [3ds]     copy /proc/apanic_console") == 1
          and s.count("# [3ds]     copy /proc/apanic_threads") == 1,
          "fix-cm-init-rc.py cm6 did not comment the apanic copies")
    check(s.count("# [3ds]     user system") == 1
          and s.count("# [3ds]     critical") == 1,
          "fix-cm-init-rc.py cm6 did not fix servicemanager")
    check(s.count("service wpa_supplicant ") == 1
          and s.count("service dhcpcd ") == 1,
          "fix-cm-init-rc.py cm6 did not add the Wi-Fi services once")

CM7_INITRC = (
    "on early-init\n"
    "    start ueventd\n"
    "\n"
    "on init\n"
    "    export ANDROID_CACHE /cache\n"
    "    mount yaffs2 mtd@system /system\n"
    "    mount ext4 /dev/block/mmcblk0p2 /system ro\n"
    "    mount rootfs rootfs / ro remount\n"
    "    write /proc/sys/kernel/hung_task_timeout_secs 0\n"
    "    write /sys/module/lowmemorykiller/parameters/adj 0,1,2,4,7,15\n"
    "    copy /proc/apanic_console /data/dontpanic/apanic_console\n"
    "\n"
    "service ueventd /sbin/ueventd\n"
    "    critical\n"
    "\n"
    "service servicemanager /system/bin/servicemanager\n"
    "    user system\n"
    "    critical\n"
    "\n"
    "service media /system/bin/mediaserver\n"
    "    user media\n"
    "\n"
    "service dbus /system/bin/dbus-daemon --system --nofork\n"
    "    user bluetooth\n"
    "\n"
    "on boot\n"
    "    start dbus\n"
    "    write /proc/sys/kernel/panic_on_oops 1\n")

with tempfile.TemporaryDirectory() as td:
    root = pathlib.Path(td)
    rc = write(root, "system/core/rootdir/init.rc", CM7_INITRC)
    run_twice_args("fix-cm-init-rc.py", root, "cm7")
    s = read(rc)
    check(s.count("Android-3DS port additions (CyanogenMod 7.2, source build)") == 1,
          "fix-cm-init-rc.py cm7 duplicated its additions")
    check(s.count("export ANDROID_CACHE /data") == 1
          and "export ANDROID_CACHE /cache" not in s,
          "fix-cm-init-rc.py cm7 did not move ANDROID_CACHE to /data")
    check("# [3ds] dropped empty action: on early-init" in s,
          "fix-cm-init-rc.py cm7 did not drop the emptied on early-init")
    check("# [3ds] service ueventd /sbin/ueventd" in s
          and "# [3ds] service dbus " in s,
          "fix-cm-init-rc.py cm7 did not drop ueventd/dbus services")
    check(s.count("# [3ds]     user media") == 1
          and s.count("# [3ds]     user system") == 1,
          "fix-cm-init-rc.py cm7 did not fix servicemanager/media users")
    check(s.count("# [3ds]     mount yaffs2 mtd@system /system") == 1
          and s.count("# [3ds]     mount ext4 /dev/block/mmcblk0p2 /system ro") == 1
          and s.count("# [3ds]     mount rootfs rootfs / ro remount") == 1,
          "fix-cm-init-rc.py cm7 did not comment the stock mounts")
    check(s.count("# [3ds]     write /proc/sys/kernel/hung_task_timeout_secs 0") == 1
          and s.count("# [3ds]     copy /proc/apanic_console") == 1
          and s.count("# [3ds]     write /sys/module/lowmemorykiller/parameters/adj 0,1,2,4,7,15") == 1,
          "fix-cm-init-rc.py cm7 did not comment apanic/hung_task/LMK writes")
    check(s.count("# [3ds]     start dbus") == 1,
          "fix-cm-init-rc.py cm7 did not comment the dbus start")
    check(s.count("service media_mounted ") == 1,
          "fix-cm-init-rc.py cm7 did not add media_mounted exactly once")

CM9_INITRC = (
    "on init\n"
    "    mount yaffs2 mtd@system /system\n"
    "    write /proc/apanic_console 1\n"
    "    write /sys/module/lowmemorykiller/parameters/adj 0,1,2\n"
    "\n"
    "service servicemanager /system/bin/servicemanager\n"
    "    user system\n"
    "    critical\n"
    "\n"
    "service ril-daemon /system/bin/rild\n"
    "    class main\n"
    "    user radio\n")

with tempfile.TemporaryDirectory() as td:
    root = pathlib.Path(td)
    rc = write(root, "system/core/rootdir/init.rc", CM9_INITRC)
    run_twice_args("fix-cm-init-rc.py", root, "cm9")
    s = read(rc)
    check(s.count("Android-3DS port additions (CyanogenMod 9.1 / ICS, source build)") == 1,
          "fix-cm-init-rc.py cm9 duplicated its additions")
    check("# [3ds] service ril-daemon /system/bin/rild" in s,
          "fix-cm-init-rc.py cm9 did not drop ril-daemon")
    check(s.count("service wpa_supplicant ") == 1
          and s.count("service dhcpcd_wlan0 ") == 1,
          "fix-cm-init-rc.py cm9 did not add the ICS Wi-Fi services once")
    check("service wpa_supplicant /system/bin/wpa_supplicant -Dwext "
          "-iwlan0" in s and "    class late_start" in s,
          "fix-cm-init-rc.py cm9 Wi-Fi services lack -iwlan0/class late_start")
    # The fixture's on init block holds only mounts/writes that get
    # commented out, so the emptied action is dropped with them.
    check(s.count("# [3ds] dropped empty action: on init") == 1
          and "\n    mount yaffs2 mtd@system /system" not in s
          and "\n    write /proc/apanic_console 1" not in s
          and "\n    write /sys/module/lowmemorykiller/parameters/adj 0,1,2" not in s,
          "fix-cm-init-rc.py cm9 did not comment/drop the stock mounts/writes")

with tempfile.TemporaryDirectory() as td:
    root = pathlib.Path(td)
    rc = write(root, "system/core/rootdir/init.rc", "hello world\n")
    before = read(rc)
    run_refused("fix-cm-init-rc.py", root, "cm7")
    check(read(rc) == before,
          "fix-cm-init-rc.py wrote to unknown source on refusal")
    run_refused("fix-cm-init-rc.py", root, "cm9")
    run_expect_failure(["python3", str(SCRIPTS / "fix-cm-init-rc.py"),
                        str(root), "cm5"])

with tempfile.TemporaryDirectory() as td:
    root = pathlib.Path(td)
    bad = CM6_INITRC.replace("export ANDROID_CACHE /cache",
                             "export ANDROID_CACHE /other")
    rc = write(root, "system/core/rootdir/init.rc", bad)
    run_refused("fix-cm-init-rc.py", root, "cm6")
    check(read(rc) == bad, "fix-cm-init-rc.py modified unknown init.rc")

# --- fix-cm6-camera.py ---------------------------------------------------------
CM6_CAM_MK = (
    "LOCAL_PATH:= $(call my-dir)\n"
    "\n"
    "ifeq ($(USE_CAMERA_STUB),)\n"
    "USE_CAMERA_STUB:=false\n"
    "endif\n"
    "\n"
    "ifeq ($(USE_CAMERA_STUB),true)\n"
    "include $(CLEAR_VARS)\n"
    "LOCAL_SRC_FILES:= stub.cpp\n"
    "LOCAL_MODULE:= libcamerastub\n"
    "include $(BUILD_STATIC_LIBRARY)\n"
    "endif\n"
    "\n"
    "include $(CLEAR_VARS)\n"
    "\n"
    "LOCAL_SRC_FILES:=               \\\n"
    "    CameraService.cpp\n"
    "\n"
    "LOCAL_SHARED_LIBRARIES:= \\\n"
    "    libui \\\n"
    "    libutils \\\n"
    "    libbinder \\\n"
    "    libcutils \\\n"
    "    libmedia\n"
    "\n"
    "LOCAL_MODULE:= libcameraservice\n"
    "\n"
    "LOCAL_CFLAGS += -DLOG_TAG=\\\"CameraService\\\"\n"
    "\n"
    "ifeq ($(USE_CAMERA_STUB), true)\n"
    "LOCAL_STATIC_LIBRARIES += libcamerastub\n"
    "LOCAL_CFLAGS += -include CameraHardwareStub.h\n"
    "else\n"
    "LOCAL_SHARED_LIBRARIES += libcamera \n"
    "endif\n"
    "\n"
    "include $(BUILD_SHARED_LIBRARY)\n")

CM6_CAM_SVC = (
    "status_t CameraService::Client::registerPreviewBuffers() {\n"
    "    // don't use a hardcoded format here\n"
    "    ISurface::BufferHeap buffers(w, h, w, h,\n"
    + " " * 33 + "HAL_PIXEL_FORMAT_YCrCb_420_SP,\n"
    "                                 mOrientation,\n"
    "                                 0,\n"
    "                                 mHardware->getPreviewHeap());\n"
    "    return 0;\n"
    "}\n")

with tempfile.TemporaryDirectory() as td:
    root = pathlib.Path(td)
    camdir = "frameworks/base/camera/libcameraservice"
    svc = write(root, camdir + "/CameraService.cpp", CM6_CAM_SVC)
    hdr = write(root, camdir + "/CameraService.h", "// stock Froyo header\n")
    mk = write(root, camdir + "/Android.mk", CM6_CAM_MK)
    write(root, "bionic/libstdc++/include/new",
          "#ifndef __NEW__\n#define __NEW__\n"
          "void* operator new(std::size_t);\n#endif // __NEW__\n")
    run_twice("fix-cm6-camera.py", root)
    s = read(svc)
    check(s.count("N3DS_CAMERA_RGB565") == 1
          and "n3dsFormat" in s and "HAL_PIXEL_FORMAT_RGB_565" in s,
          "fix-cm6-camera.py did not apply the RGB565 preview patch")
    hw = root / camdir / "CameraHardwareN3ds.cpp"
    check(hw.is_file() and "/dev/ctr_cam" in read(hw)
          and "N3DS_CAMERA_HAL" in read(hw),
          "fix-cm6-camera.py did not copy CameraHardwareN3ds.cpp in")
    check(read(hdr) == "// stock Froyo header\n",
          "fix-cm6-camera.py overwrote the Froyo CameraService.h")
    m = read(mk)
    check("[3ds] N3DS camera HAL" in m
          and m.count("    CameraHardwareN3ds.cpp\n") == 1,
          "fix-cm6-camera.py did not build CameraHardwareN3ds.cpp in-tree")
    check("LOCAL_STATIC_LIBRARIES += libcamerastub" not in m
          and "-include CameraHardwareStub.h" not in m,
          "fix-cm6-camera.py left the stub camera linked")
    check("-DN3DS_FROYO" in m and "libjpeg" in m,
          "fix-cm6-camera.py missed the Froyo flags/libjpeg")
    shim = root / camdir / "n3ds-froyo-shim" / "new"
    check(shim.is_file() and 'extern "C++"' in read(shim)
          and "[3ds] Froyo <new> shim" in read(shim),
          "fix-cm6-camera.py did not write the Froyo <new> shim")

with tempfile.TemporaryDirectory() as td:
    root = pathlib.Path(td)
    camdir = "frameworks/base/camera/libcameraservice"
    write(root, camdir + "/CameraService.cpp", CM6_CAM_SVC)
    write(root, camdir + "/CameraService.h", "// stock Froyo header\n")
    mk = write(root, camdir + "/Android.mk", "garbage\n")
    run_refused("fix-cm6-camera.py", root)
    check(read(mk) == "garbage\n"
          and not (root / camdir / "CameraHardwareN3ds.cpp").exists(),
          "fix-cm6-camera.py wrote anything despite unknown Android.mk")

with tempfile.TemporaryDirectory() as td:
    root = pathlib.Path(td)
    camdir = "frameworks/base/camera/libcameraservice"
    bad_svc = CM6_CAM_SVC.replace("HAL_PIXEL_FORMAT_YCrCb_420_SP",
                                  "HAL_PIXEL_FORMAT_YCbCr_420_SP")
    write(root, camdir + "/CameraService.cpp", bad_svc)
    write(root, camdir + "/CameraService.h", "// stock Froyo header\n")
    mk = write(root, camdir + "/Android.mk", CM6_CAM_MK)
    run_refused("fix-cm6-camera.py", root)
    check(read(mk) == CM6_CAM_MK
          and not (root / camdir / "CameraHardwareN3ds.cpp").exists(),
          "fix-cm6-camera.py copied sources despite unknown CameraService.cpp")

# --- fix-cm7-camera.py ---------------------------------------------------------
CM7_CAM_MK = (
    "LOCAL_PATH:= $(call my-dir)\n"
    "\n"
    "ifeq ($(USE_CAMERA_STUB),true)\n"
    "#\n"
    "# libcamerastub\n"
    "#\n"
    "include $(CLEAR_VARS)\n"
    "LOCAL_SRC_FILES:= stub.cpp\n"
    "LOCAL_MODULE:= libcamerastub\n"
    "include $(BUILD_STATIC_LIBRARY)\n"
    "endif # USE_CAMERA_STUB\n"
    "\n"
    "include $(CLEAR_VARS)\n"
    "\n"
    "LOCAL_SRC_FILES:=               \\\n"
    "    CameraService.cpp\n"
    "\n"
    "LOCAL_SHARED_LIBRARIES:= \\\n"
    "    libui \\\n"
    "    libutils \\\n"
    "    libbinder \\\n"
    "    libcutils \\\n"
    "    libmedia \\\n"
    "    libcamera_client \\\n"
    "    libsurfaceflinger_client\n"
    "\n"
    "LOCAL_MODULE:= libcameraservice\n"
    "\n"
    "ifeq ($(USE_CAMERA_STUB), true)\n"
    "LOCAL_STATIC_LIBRARIES += libcamerastub\n"
    "else\n"
    "LOCAL_SHARED_LIBRARIES += libcamera \n"
    "endif\n"
    "\n"
    "include $(BUILD_SHARED_LIBRARY)\n")

with tempfile.TemporaryDirectory() as td:
    root = pathlib.Path(td)
    camdir = "frameworks/base/services/camera/libcameraservice"
    write(root, camdir + "/CameraService.cpp", "// stock CM7 service\n")
    write(root, camdir + "/CameraService.h", "// stock CM7 header\n")
    mk = write(root, camdir + "/Android.mk", CM7_CAM_MK)
    run_twice("fix-cm7-camera.py", root)
    svc_s = read(root / camdir / "CameraService.cpp")
    check(svc_s.count("N3DS_CAMERA_RGB565") == 1,
          "fix-cm7-camera.py did not copy in the tracked CameraService.cpp")
    hw = root / camdir / "CameraHardwareN3ds.cpp"
    check(hw.is_file() and "/dev/ctr_cam" in read(hw)
          and "N3DS_CAMERA_HAL" in read(hw),
          "fix-cm7-camera.py did not copy in CameraHardwareN3ds.cpp")
    m = read(mk)
    check("[3ds] N3DS camera HAL" in m
          and m.count("    CameraHardwareN3ds.cpp\n") == 1,
          "fix-cm7-camera.py did not build CameraHardwareN3ds.cpp in-tree")
    check("LOCAL_STATIC_LIBRARIES += libcamerastub" not in m,
          "fix-cm7-camera.py left the stub camera linked")
    check("USE_CAMERA_STUB:=false" in m and "libjpeg" in m,
          "fix-cm7-camera.py missed the stub override/libjpeg")

with tempfile.TemporaryDirectory() as td:
    root = pathlib.Path(td)
    camdir = "frameworks/base/services/camera/libcameraservice"
    svc = write(root, camdir + "/CameraService.cpp", "// stock CM7 service\n")
    write(root, camdir + "/CameraService.h", "// stock CM7 header\n")
    bad_mk = CM7_CAM_MK.replace("    CameraService.cpp\n",
                                "    CameraService2.cpp\n")
    write(root, camdir + "/Android.mk", bad_mk)
    run_refused("fix-cm7-camera.py", root)
    check(read(svc) == "// stock CM7 service\n",
          "fix-cm7-camera.py copied sources despite unknown Android.mk")

with tempfile.TemporaryDirectory() as td:
    root = pathlib.Path(td)
    camdir = "frameworks/base/services/camera/libcameraservice"
    write(root, camdir + "/Android.mk", "garbage\n")
    run_refused("fix-cm7-camera.py", root)

# --- scan-cm-source.py: refusal, success and --tar round-trip ------------------
with tempfile.TemporaryDirectory() as td:
    root = pathlib.Path(td)
    r = run_refused("scan-cm-source.py", root, "cm7")
    out = r.stdout + r.stderr
    check("missing" in out.lower()
          and "system/core/rootdir/init.rc" in out,
          "scan-cm-source.py refusal did not list the missing markers")

with tempfile.TemporaryDirectory() as td:
    root = pathlib.Path(td) / "tree"
    write(root, "system/core/init/init.c",
          "int main(void) {\n"
          "    mount(\"tmpfs\", \"/dev\", \"tmpfs\", 0, \"mode=0755\");\n"
          "}\n")
    write(root, "system/core/rootdir/init.rc", CM9_INITRC)
    for argv in (["python3", str(SCRIPTS / "fix-cm-init-dev-mount.py"),
                  str(root)],
                 ["python3", str(SCRIPTS / "fix-cm-init-rc.py"),
                  str(root), "cm9"]):
        r = run(argv, timeout=30)
        check(r.returncode == 0,
              f"scan fixture setup failed: {argv}: "
              f"{r.stderr.strip() or r.stdout.strip()}")
    r = run(["python3", str(SCRIPTS / "scan-cm-source.py"),
             str(root), "cm9"], timeout=30)
    check(r.returncode == 0,
          f"scan-cm-source.py cm9 failed on a patched tree: "
          f"{r.stderr.strip() or r.stdout.strip()}")
    tarball = pathlib.Path(td) / "nested" / "checked.tar"
    r = run(["python3", str(SCRIPTS / "scan-cm-source.py"),
             "--tar", str(tarball), str(root), "cm9"], timeout=30)
    check(r.returncode == 0 and tarball.is_file(),
          "scan-cm-source.py --tar did not write its tarball")
    fresh = pathlib.Path(td) / "fresh"
    fresh.mkdir()
    with tarfile.open(str(tarball)) as tf:
        check(sorted(tf.getnames()) == ["system/core/init/init.c",
                                        "system/core/rootdir/init.rc"],
              "scan-cm-source.py --tar packed the wrong files")
        tf.extractall(str(fresh))
    r = run(["python3", str(SCRIPTS / "scan-cm-source.py"),
             str(fresh), "cm9"], timeout=30)
    check(r.returncode == 0,
          f"scan-cm-source.py failed on the tar-extracted tree: "
          f"{r.stderr.strip() or r.stdout.strip()}")
    r = run_refused("scan-cm-source.py", fresh, "cm7")
    check("missing:" in r.stdout,
          "scan-cm-source.py cm7 accepted a cm9-only tree")
    run_expect_failure(["python3", str(SCRIPTS / "scan-cm-source.py"),
                        str(fresh), "cm5"])

# --- apply-kernel-port.sh: phone-sleep inline patches ------------------------
# The wakelock/RTC-alarm/I2C changes are inline heredocs rather than a
# standalone script.  Extract the block and run it twice on a minimal fixture
# carrying every anchor, exactly like apply-kernel-port.sh does on a kernel
# tree; the second run must leave every file byte-identical.
apply = read(SCRIPTS / "apply-kernel-port.sh")
start = apply.find("# Phone-like sleep:")
end = apply.find("# Cameras:", start)
check(start >= 0 and end > start, "phone-sleep patch block missing from apply-kernel-port.sh")
block = apply[start:end]
py = block[block.find("<<'PY'") + len("<<'PY'"):block.rfind("\nPY")]
with tempfile.TemporaryDirectory() as td:
    root = pathlib.Path(td)
    write(root, "include/linux/suspend.h", "#endif /* _LINUX_SUSPEND_H */\n")
    write(root, "kernel/power/main.c",
          "\tstate = decode_state(buf, n);\n"
          "\tif (state < PM_SUSPEND_MAX) {\n"
          "\t\tif (state == PM_SUSPEND_MEM)\n"
          "\t\t\tstate = mem_sleep_current;\n"
          "\n"
          "\t\terror = pm_suspend(state);\n"
          "\t}\n")
    write(root, "drivers/platform/nintendo3ds/mcu/intc.c",
          "\t//REGMAP_IRQ_REG_LINE(8, 8), // charger removed\n"
          "\t//REGMAP_IRQ_REG_LINE(9, 8), // charger plugged in\n"
          "\t//REGMAP_IRQ_REG_LINE(10, 8), // rtc alarm\n")
    write(root, "drivers/platform/nintendo3ds/mcu/rtc.c",
          "struct ctr_rtc {\n\tstruct regmap *map;\n\tunsigned io_addr;\n};\n"
          "\nstatic const struct rtc_class_ops ctr_rtc_ops = {\n"
          "\t.read_time = ctr_rtc_get_time,\n"
          "\t.set_time = ctr_rtc_set_time,\n};\n"
          "\nstatic int ctr_rtc_probe(void)\n{\n\trtc->io_addr = io_addr;\n}\n"
          "static int ctr_rtc_remove(struct platform_device *pdev)\n"
          "{\n\treturn 0;\n}\n")
    write(root, "drivers/platform/nintendo3ds/mcu/charger.c",
          "#include <linux/workqueue.h>\n"
          "struct ctr_charger {\n\tstruct regmap *map;\n};\n"
          "\tcharger->map = map;\n\tcharger->io_addr = io_addr;\n"
          "\t\t\tmemcpy(charger->last, data, sizeof(data));\n"
          "\t\t\tcharger->have_last = true;\n"
          "\tif (charger)\n\t\tcancel_delayed_work_sync(&charger->work);\n")
    write(root, "drivers/platform/nintendo3ds/ctr_i2c.c",
          "#include <linux/platform_device.h>\n"
          "struct ctr_i2c {\n\tunsigned irq;\n\tvoid __iomem *base;\n\n"
          "\twait_queue_head_t wq;\n\tstruct i2c_adapter adap;\n};\n"
          "static int ctr_i2c_master_xfer(struct i2c_adapter *adap, struct i2c_msg *msgs,\n"
          "\t\t\t       int num)\n{\n"
          "\tint i, plen, err;\n"
          "\tstruct i2c_msg *msg;\n"
          "\tstruct ctr_i2c *i2c = container_of(adap, struct ctr_i2c, adap);\n"
          "\n"
          "\tif (!num)\n"
          "\t\treturn 0;\n"
          "\n"
          "\tfor (i = 0; i < num; i++) {\n"
          "\t\tmsg = &msgs[i];\n"
          "\t\tif (!(msg->flags & I2C_M_NOSTART)) {\n"
          "\t\t\terr = ctr_i2c_select_device(i2c, msg, msg->len == 0);\n"
          "\t\t\tif (err)\n"
          "\t\t\t\treturn i ? i : err;\n"
          "\t\t}\n"
          "\t\tif (msg->len != 0) {\n"
          "\t\t\tbool last = i == (num - 1);\n"
          "\t\t\tif (msg->flags & I2C_M_RD) {\n"
          "\t\t\t\tplen = ctr_i2c_msg_read(i2c, msg->buf, msg->len,\n"
          "\t\t\t\t\t\t\tlast);\n"
          "\t\t\t} else {\n"
          "\t\t\t\tplen = ctr_i2c_msg_write(i2c, msg->buf,\n"
          "\t\t\t\t\t\t\t msg->len, last);\n"
          "\t\t\t}\n"
          "\n"
          "\t\t\tif (plen != msg->len)\n"
          "\t\t\t\treturn i ? i : (plen < 0 ? plen : -EIO);\n"
          "\t\t}\n"
          "\t}\n"
          "\n"
          "\treturn num;\n"
          "}\n"
          "\t\tif (!(ctr_i2c_read_cnt(i2c) & I2C_CNT_ERRACK))\n"
          "\t\t\treturn i ? i : ctr_i2c_abort(i2c);\n"
          "\tadap->algo_data\t= i2c;\n"
          "\ti2c->irq = platform_get_irq(pdev, 0);\n"
          "\tif (!i2c->irq)\n"
          "\t\treturn -EINVAL;\n"
          "static int ctr_i2c_remove(struct platform_device *pdev)\n"
          "{\n\tstruct ctr_i2c *i2c = platform_get_drvdata(pdev);\n"
          "\t\t.name\t= DRIVER_NAME,\n")
    write(root, "drivers/platform/nintendo3ds/ctr_spi.c",
          "#include <linux/platform_device.h>\n"
          "static int ctr_spi_remove(struct platform_device *pdev)\n{\n}\n"
          "\t\t.name\t= DRIVER_NAME,\n")
    digests = []
    for attempt in (1, 2):
        r = run(["python3", "-", str(root)], input=py, timeout=30)
        check(r.returncode == 0,
              f"phone-sleep patch block failed on run {attempt}: "
              f"{r.stderr.strip() or r.stdout.strip()}")
        digests.append(digest(root))
    check(digests[0] == digests[1],
          "phone-sleep patch block changed files on its second run")
    s = (root / "drivers/platform/nintendo3ds/mcu/rtc.c").read_text()
    check(s.count("int ctr_rtc_set_alarm(") == 1 and
          "read_alarm = ctr_rtc_read_alarm" in s,
          "RTC alarm patch did not apply exactly once")
    s = (root / "drivers/platform/nintendo3ds/mcu/intc.c").read_text()
    check("REGMAP_IRQ_REG_LINE(10, 8), // rtc alarm (cyano3ds wake source)" in s and
          "//REGMAP_IRQ_REG_LINE(10, 8)" not in s,
          "RTC alarm IRQ line was not unmasked in intc.c")
    for name in ("ctr_i2c.c", "ctr_spi.c"):
        s = (root / "drivers/platform/nintendo3ds" / name).read_text()
        check("resume_early" in s and "SIMPLE_DEV_PM_OPS" not in s,
              f"{name} must restore the bus in resume_early, not normal resume")
    p_i2c = root / "drivers/platform/nintendo3ds/ctr_i2c.c"
    s = p_i2c.read_text()
    check("platform_get_resource(pdev" in s and
          "res->start == 0x10144000" in s and
          "res->start == 0x10148000" not in s,
          "ctr_i2c.c panel bus lookup does not match bus 2 (0x10144000)")
    check("i2c@10144000" not in s and "strcmp(dev->of_node->name" not in s,
          "ctr_i2c.c still matches the stale DT node name")
    check("cyano3ds: retry a NAKed I2C transfer" in s and
          "tries = 8" in s and "goto retry;" in s,
          "ctr_i2c.c does not retry a transient NAKed transfer")
    check("err = platform_get_irq(pdev, 0);" in s and
          "if (err < 0)" in s and "i2c->irq = err;" in s and
          "if (!i2c->irq)" not in s,
          "ctr_i2c.c does not check platform_get_irq() for negative errno")
    s = (root / "include/linux/suspend.h").read_text()
    check("ctr_pm_defer_if_wakelock" in s and
          "ctr_pm_cancel_suspend_request" in s and
          "ctr_pm_schedule_suspend_retry" in s,
          "suspend.h is missing the wakelock deferral/retry helper declaration")
    s = (root / "kernel/power/main.c").read_text()
    check("ctr_pm_defer_if_wakelock()" in s and
          "ctr_pm_cancel_suspend_request" in s and
          'sysfs_streq(buf, "on")' in s and
          "state == PM_SUSPEND_ON" not in s,
          "state_store must match literal on and defer mem on wakelocks")
    # Repair an already-patched tree carrying the old wrong bus lookup and
    # the old suspend.h/state_store patches.
    cur = p_i2c.read_text()
    a = cur.index("\t/* The LCD panels are on 3dbrew I2C bus 2")
    b = cur.index("static int ctr_i2c_remove")
    old_bus = ("\t/* bus 2 (0x10144000) is the MCU/LCD I2C bus */\n"
               "\tif (dev->of_node && !strcmp(dev->of_node->name, \"i2c@10144000\"))\n"
               "\t\tctr_i2c_bus2 = adap;\n")
    pristine_irq = ("\ti2c->irq = platform_get_irq(pdev, 0);\n"
                    "\tif (!i2c->irq)\n"
                    "\t\treturn -EINVAL;\n")
    p_i2c.write_text(cur[:a] + old_bus + pristine_irq + cur[b:])
    p_susp = root / "include/linux/suspend.h"
    susp_txt = p_susp.read_text()
    susp_txt = susp_txt.replace("bool ctr_pm_defer_if_wakelock(void);\n", "")
    susp_txt = susp_txt.replace(
        "static inline bool ctr_pm_defer_if_wakelock(void) { return false; }\n", "")
    susp_txt = susp_txt.replace("void ctr_pm_schedule_suspend_retry(void);\n", "")
    susp_txt = susp_txt.replace(
        "static inline void ctr_pm_schedule_suspend_retry(void) {}\n", "")
    p_susp.write_text(susp_txt)
    p_main = root / "kernel/power/main.c"
    main_txt = p_main.read_text()
    old_defer = ("\t\t/* cyano3ds: a held Android wakelock must not reach\n"
                 "\t\t * pm_suspend(): suspend_prepare() freezes userspace before\n"
                 "\t\t * the platform .begin() can refuse.  Defer instead. */\n"
                 "\t\tif (state == PM_SUSPEND_MEM && ctr_pm_defer_if_wakelock())\n"
                 "\t\t\terror = 0;\n"
                 "\t\telse\n"
                 "\t\t\terror = pm_suspend(state);\n")
    main_txt = main_txt.replace(old_defer, "\t\terror = pm_suspend(state);\n")
    p_main.write_text(main_txt)
    repaired = []
    for attempt in (1, 2):
        r = run(["python3", "-", str(root)], input=py, timeout=30)
        check(r.returncode == 0,
              f"phone-sleep repair failed on run {attempt}: "
              f"{r.stderr.strip() or r.stdout.strip()}")
        repaired.append(digest(root))
    check(repaired[0] == repaired[1],
          "phone-sleep repair changed files on its second run")
    s = p_i2c.read_text()
    check("platform_get_resource(pdev" in s and
          "res->start == 0x10144000" in s and
          "res->start == 0x10148000" not in s and
          "strcmp(dev->of_node->name" not in s and "i2c@10144000" not in s,
          "phone-sleep block did not repair the old ctr_i2c bus lookup")
    check("err = platform_get_irq(pdev, 0);" in s,
          "phone-sleep block did not restore the ctr_i2c platform_get_irq check")
    s = p_susp.read_text()
    check("ctr_pm_defer_if_wakelock" in s and
          "ctr_pm_schedule_suspend_retry" in s,
          "phone-sleep block did not repair the old suspend.h declarations")
    s = p_main.read_text()
    check("ctr_pm_defer_if_wakelock()" in s,
          "phone-sleep block did not repair the old state_store deferral")

# --- fix-pxi-notify-defer.py / fix-pxi-notify-always.py / fix-pxi-capture.py --
# The three PXI scripts touch ctr_pxi.c and ctr_pxi.h in sequence.  A
# half-patched .c/.h pair must be rejected rather than reported as done,
# and ctr_cap_pxi must only be published after virtio init succeeds.
PXI_C = (
    '#include <linux/platform_device.h>\n'
    'static void pxi_initialize_host(struct pxi_host *pxi)\n'
    '{\n'
    '\tmutex_init(&pxi->fifo_lock);\n'
    '}\n'
    '\n'
    'static bool vpxi_notify(struct virtqueue *vq)\n'
    '{\n'
    '\tstruct virtio_pxi_dev *vpd = to_vpxi_dev(vq->vdev);\n'
    '\tstruct pxi_host *pxi = to_pxi_host(vpd);\n'
    '\tvpxi_write_reg(pxi, vpd->id, VPXI_REG_QUEUE_NOTIFY(vq->index), 1);\n'
    '\treturn true;\n'
    '}\n'
    '\n'
    'static int ctr_pxi_probe(struct platform_device *pdev)\n'
    '{\n'
    '\terr = pxi_init_virtio(pxi);\n'
    '\tif (err) {\n'
    '\t\tpr_err("failed to init virtio bridge (%d)", err);\n'
    '\t\treturn err;\n'
    '\t}\n'
    '\n'
    '\tpr_info("discovered %d virtio devices", pxi->vpd_count);\n'
    '\treturn 0;\n'
    '}\n'
    '\n'
    'static int ctr_pxi_remove(struct platform_device *pdev)\n'
    '{\n'
    '\treturn -EINVAL;\n'
    '}\n'
)
PXI_H = 'struct pxi_host {\n\tstruct work_struct irq_worker;\n};\n'


def pxi_tree(root):
    write(root, "drivers/platform/nintendo3ds/ctr_pxi.c", PXI_C)
    write(root, "drivers/platform/nintendo3ds/ctr_pxi.h", PXI_H)


def check_pxi_fail(script, root):
    before = digest(root)
    r = run_expect_failure(["python3", str(SCRIPTS / script), str(root)])
    check(digest(root) == before,
          f"{script} modified files on a half-patched tree")
    check("half-patched" in r.stderr,
          f"{script} did not report a half-patched tree: {r.stderr.strip()}")


with tempfile.TemporaryDirectory() as td:
    root = pathlib.Path(td)
    pxi_tree(root)
    run_twice("fix-pxi-notify-defer.py", root)
    s = (root / "drivers/platform/nintendo3ds/ctr_pxi.c").read_text()
    h = (root / "drivers/platform/nintendo3ds/ctr_pxi.h").read_text()
    rm = s[s.index("static int ctr_pxi_remove"):]
    check("vpxi_notify_work" in s and "notify_work" in h and
          "disable_irq(pxi->sync_irq);" in rm and
          "cancel_work_sync(&pxi->notify_work);" in rm and
          "cancel_work_sync(&pxi->irq_worker);" in rm and
          "disable_irq(pxi->tx_irq);" in rm and
          "disable_irq(pxi->rx_irq);" in rm and
          "return -EINVAL;" not in rm and
          rm.index("disable_irq(pxi->sync_irq);") <
          rm.index("cancel_work_sync(&pxi->notify_work);") <
          rm.index("cancel_work_sync(&pxi->irq_worker);") <
          min(rm.index("disable_irq(pxi->tx_irq);"),
              rm.index("disable_irq(pxi->rx_irq);")),
          "fix-pxi-notify-defer.py did not cancel works before disabling tx/rx IRQs")
    for bad_c, bad_h in ((s.replace("vpxi_notify_work", "vpxi_notify_kick"), h),
                         (s, h.replace("notify_work", "kick_work"))):
        write(root, "drivers/platform/nintendo3ds/ctr_pxi.c", bad_c)
        write(root, "drivers/platform/nintendo3ds/ctr_pxi.h", bad_h)
        check_pxi_fail("fix-pxi-notify-defer.py", root)

    pxi_tree(root)
    run_twice("fix-pxi-notify-defer.py", root)
    run_twice("fix-pxi-notify-always.py", root)
    s = (root / "drivers/platform/nintendo3ds/ctr_pxi.c").read_text()
    h = (root / "drivers/platform/nintendo3ds/ctr_pxi.h").read_text()
    check("notify_pending" in s and "notify_pending" in h and
          "set_bit(0, &pxi->notify_pending);" in s and
          "clear_bit(0, &pxi->notify_pending);" in s and
          "in_atomic() || irqs_disabled()" not in s,
          "fix-pxi-notify-always.py did not always defer the virtio kick")
    for bad_c, bad_h in ((s.replace("notify_pending", "notify_flag"), h),
                         (s, h.replace("notify_pending", "notify_flag"))):
        write(root, "drivers/platform/nintendo3ds/ctr_pxi.c", bad_c)
        write(root, "drivers/platform/nintendo3ds/ctr_pxi.h", bad_h)
        check_pxi_fail("fix-pxi-notify-always.py", root)

    pxi_tree(root)
    run_twice("fix-pxi-notify-defer.py", root)
    run_twice("fix-pxi-notify-always.py", root)
    run_twice("fix-pxi-capture.py", root)
    s = (root / "drivers/platform/nintendo3ds/ctr_pxi.c").read_text()
    rm = s[s.index("static int ctr_pxi_remove"):]
    check(s.count("EXPORT_SYMBOL_GPL(ctr_pxi_mgr_write);") == 1 and
          s.count("static DEFINE_MUTEX(ctr_cap_pxi_lock);") == 1 and
          "ctr_cap_pxi = pxi;" in s and
          "ctr_cap_pxi = NULL;" in rm and
          s.index("ctr_cap_pxi = pxi;") > s.index("err = pxi_init_virtio(pxi);") and
          rm.index("struct pxi_host *pxi = platform_get_drvdata(pdev);") <
          rm.index("ctr_cap_pxi = NULL;") <
          rm.index("disable_irq(pxi->sync_irq);") <
          rm.index("return 0;") and
          s.index("mutex_lock(&ctr_cap_pxi_lock);") < s.index("ctr_cap_pxi = pxi;") and
          s.index("mutex_lock(&ctr_cap_pxi_lock);") <
          s.index("pxi = ctr_cap_pxi;") <
          s.index("vpxi_write_reg(pxi, 0, VPXI_REG_MANAGER(reg), val);") <
          s.index("mutex_unlock(&ctr_cap_pxi_lock);",
                  s.index("vpxi_write_reg(pxi, 0, VPXI_REG_MANAGER(reg), val);")) and
          rm.index("mutex_lock(&ctr_cap_pxi_lock);") <
          rm.index("ctr_cap_pxi = NULL;") <
          rm.index("mutex_unlock(&ctr_cap_pxi_lock);"),
          "fix-pxi-capture.py published or cleared ctr_cap_pxi at the wrong point")
    # Declaration must precede every statement in ctr_pxi_remove().
    remove_body = rm.split("\n", 2)[2]
    check(remove_body.lstrip().startswith("struct pxi_host *pxi = platform_get_drvdata(pdev);"),
          "fix-pxi-capture.py inserted a statement before a declaration")

    # fix-pxi-capture.py must also apply to a pristine pxi_tree.
    pxi_tree(root)
    run_twice("fix-pxi-capture.py", root)
    s = (root / "drivers/platform/nintendo3ds/ctr_pxi.c").read_text()
    check(s.count("EXPORT_SYMBOL_GPL(ctr_pxi_mgr_write);") == 1 and
          "ctr_cap_pxi = pxi;" in s and
          "ctr_cap_pxi = NULL;" in s[s.index("static int ctr_pxi_remove"):],
          "fix-pxi-capture.py failed on a pristine pxi_tree")

    # An anchor failure must not leave a partially modified ctr_pxi.c.
    pxi_tree(root)
    bad = (root / "drivers/platform/nintendo3ds/ctr_pxi.c").read_text().replace(
        "err = pxi_init_virtio(pxi);", "err = pxi_init_virtio_other(pxi);")
    write(root, "drivers/platform/nintendo3ds/ctr_pxi.c", bad)
    before = digest(root)
    run_expect_failure(["python3", str(SCRIPTS / "fix-pxi-capture.py"), str(root)])
    check(digest(root) == before,
          "fix-pxi-capture.py modified ctr_pxi.c despite a missing anchor")

done()

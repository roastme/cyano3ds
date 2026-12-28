#!/usr/bin/env python3
"""Phone-like sleep: Android wakelock retry, MCU RTC alarm wake, wake-mappable
charger/alarm IRQs and the I2C helper the deep-PDN LCD re-init uses.

These patches live in the kernel tree (not in port/kernel/), so they are
inline idempotent edits applied by port/scripts/apply-kernel-port.sh.
"""
import sys, pathlib
kd = pathlib.Path(sys.argv[1])


def patch(path, marker, fn, what):
    s = path.read_text()
    if marker in s:
        print(f"    {path.name}: {what} already present")
        return
    s2 = fn(s)
    if s2 == s or marker not in s2:
        raise SystemExit(f"error: {path}: could not apply {what}")
    path.write_text(s2)
    print(f"    {path.name}: {what}")


# 1. Header declarations for the helpers mach-ctr/pm.c exports.  Non-CTR
#    builds get no-ops so kernel/power/main.c stays generic.
p = kd / "include/linux/suspend.h"
def suspend_h(s):
    decl = ("\n/* cyano3ds: wakelock suspend deferral/retry helpers (mach-ctr/pm.c) */\n"
            "#ifdef CONFIG_ARCH_CTR\n"
            "bool ctr_pm_defer_if_wakelock(void);\n"
            "void ctr_pm_cancel_suspend_request(void);\n"
            "void ctr_pm_schedule_suspend_retry(void);\n"
            "#else\n"
            "static inline bool ctr_pm_defer_if_wakelock(void) { return false; }\n"
            "static inline void ctr_pm_cancel_suspend_request(void) {}\n"
            "static inline void ctr_pm_schedule_suspend_retry(void) {}\n"
            "#endif\n")
    return s.rstrip("\n") + "\n" + decl
patch(p, "ctr_pm_cancel_suspend_request", suspend_h, "defer/cancel/schedule declarations")

# Repair trees patched before ctr_pm_defer_if_wakelock() existed: the marker
# above makes patch() a no-op there, so extend the existing declaration block.
def suspend_h_defer(s):
    old = ("#ifdef CONFIG_ARCH_CTR\n"
           "void ctr_pm_cancel_suspend_request(void);\n"
           "#else\n"
           "static inline void ctr_pm_cancel_suspend_request(void) {}\n"
           "#endif\n")
    new = ("#ifdef CONFIG_ARCH_CTR\n"
           "bool ctr_pm_defer_if_wakelock(void);\n"
           "void ctr_pm_cancel_suspend_request(void);\n"
           "#else\n"
           "static inline bool ctr_pm_defer_if_wakelock(void) { return false; }\n"
           "static inline void ctr_pm_cancel_suspend_request(void) {}\n"
           "#endif\n")
    if old not in s:
        raise SystemExit("suspend.h: existing CTR declaration block not found")
    return s.replace(old, new, 1)
patch(p, "ctr_pm_defer_if_wakelock", suspend_h_defer, "defer declaration repair")

# Repair trees carrying the defer/cancel block before the shell-close retry
# helper was added.
def suspend_h_schedule(s):
    old = ("#ifdef CONFIG_ARCH_CTR\n"
           "bool ctr_pm_defer_if_wakelock(void);\n"
           "void ctr_pm_cancel_suspend_request(void);\n"
           "#else\n"
           "static inline bool ctr_pm_defer_if_wakelock(void) { return false; }\n"
           "static inline void ctr_pm_cancel_suspend_request(void) {}\n"
           "#endif\n")
    new = ("#ifdef CONFIG_ARCH_CTR\n"
           "bool ctr_pm_defer_if_wakelock(void);\n"
           "void ctr_pm_cancel_suspend_request(void);\n"
           "void ctr_pm_schedule_suspend_retry(void);\n"
           "#else\n"
           "static inline bool ctr_pm_defer_if_wakelock(void) { return false; }\n"
           "static inline void ctr_pm_cancel_suspend_request(void) {}\n"
           "static inline void ctr_pm_schedule_suspend_retry(void) {}\n"
           "#endif\n")
    if old in s:
        return s.replace(old, new, 1)
    # Fresh trees patched by suspend_h() already have it; only fail if the
    # marker was somehow missing after patch() skipped.
    if "ctr_pm_schedule_suspend_retry" in s:
        return s
    raise SystemExit("suspend.h: defer/cancel declaration block not found")
patch(p, "ctr_pm_schedule_suspend_retry", suspend_h_schedule, "schedule declaration repair")

# 2. state_store: CM7's power HAL writes "on" on screen-on.  Cancel the
#    pending retry and return success; "mem"/"freeze" are untouched.  Match
#    the literal string, not decode_state()'s result: it maps ANY unknown
#    string to PM_SUSPEND_ON, which must still return -EINVAL.
p = kd / "kernel/power/main.c"
def state_store(s):
    old = "\tstate = decode_state(buf, n);\n"
    if old not in s:
        raise SystemExit("main.c: state_store decode_state not found")
    new = ("\t/* cyano3ds: only a real \"on\" is screen-on; decode_state()\n"
           "\t * accepts unknown strings as PM_SUSPEND_ON too. */\n"
           "\tif (sysfs_streq(buf, \"on\")) {\n"
           "\t\tctr_pm_cancel_suspend_request();\n"
           "\t\terror = 0;\n"
           "\t\tgoto out;\n"
           "\t}\n" + old)
    return s.replace(old, new, 1)
patch(p, "ctr_pm_cancel_suspend_request", state_store, "state_store cancels retry on on")

# 2b. Do not reach pm_suspend() while a userspace wakelock is held:
#     suspend_prepare() freezes userspace before platform .begin() can refuse,
#     so each attempt freezes Android (~0.4 s) for nothing.  Defer to the
#     retry work instead (it polls without freezing) and return success.
def state_store_defer(s):
    old = ("\t\tif (state == PM_SUSPEND_MEM)\n"
           "\t\t\tstate = mem_sleep_current;\n"
           "\n"
           "\t\terror = pm_suspend(state);\n")
    if old not in s:
        raise SystemExit("main.c: state_store mem_sleep/pm_suspend block not found")
    new = ("\t\tif (state == PM_SUSPEND_MEM)\n"
           "\t\t\tstate = mem_sleep_current;\n"
           "\n"
           "\t\t/* cyano3ds: a held Android wakelock must not reach\n"
           "\t\t * pm_suspend(): suspend_prepare() freezes userspace before\n"
           "\t\t * the platform .begin() can refuse.  Defer instead. */\n"
           "\t\tif (state == PM_SUSPEND_MEM && ctr_pm_defer_if_wakelock())\n"
           "\t\t\terror = 0;\n"
           "\t\telse\n"
           "\t\t\terror = pm_suspend(state);\n")
    return s.replace(old, new, 1)
patch(p, "ctr_pm_defer_if_wakelock", state_store_defer,
      "state_store defers mem while a wakelock is held")

# 3. mcu/intc.c: make charger plug/unplug (8/9) and RTC alarm (10) real IRQ
#    lines, so they can be mappable wake sources.  Bits 24-29 (LCD acks) stay
#    out of the chip on purpose: the kernel does not handle them.
p = kd / "drivers/platform/nintendo3ds/mcu/intc.c"
def intc(s):
    for n, name in ((8, "charger removed"), (9, "charger plugged in"),
                    (10, "rtc alarm")):
        old = f"\t//REGMAP_IRQ_REG_LINE({n}, 8), // {name}\n"
        new = f"\tREGMAP_IRQ_REG_LINE({n}, 8), // {name} (cyano3ds wake source)\n"
        if old in s:
            s = s.replace(old, new, 1)
    return s
patch(p, "// rtc alarm (cyano3ds wake source)", intc, "charger + RTC alarm IRQ lines")

# 4. mcu/rtc.c: alarm ops.  Registers 0x38..0x3C are the documented BCD alarm
#    (minute, hour, day, month, year); there is no seconds field and no
#    documented enable bit, so "armed" == a valid BCD value and "disabled" is
#    encoded as 0xFF in all five bytes.  UNVERIFIED on real hardware.
p = kd / "drivers/platform/nintendo3ds/mcu/rtc.c"
def rtc(s):
    struct = ("struct ctr_rtc {\n\tstruct regmap *map;\n\tunsigned io_addr;\n};\n")
    if struct not in s:
        raise SystemExit("rtc.c: struct ctr_rtc not found")
    s = s.replace(struct, struct +
                  "\n/* cyano3ds: alarm hooks used by staging/android/alarm-dev.c */\n"
                  "static struct ctr_rtc *ctr_rtc_dev;\n", 1)

    ops = ("static const struct rtc_class_ops ctr_rtc_ops = {\n"
           "\t.read_time = ctr_rtc_get_time,\n"
           "\t.set_time = ctr_rtc_set_time,\n"
           "};\n")
    if ops not in s:
        raise SystemExit("rtc.c: ctr_rtc_ops not found")
    extra = '''/*
 * MCU RTC alarm (3dbrew "I2C registers", device 3):
 *   0x38 minute, 0x39 hour, 0x3A day, 0x3B month, 0x3C year (BCD).
 * The alarm IRQ is MCU line 10, unmapped by intc.c and unmasked by the lid
 * suspend path.  Writing the registers arms the comparison.  UNVERIFIED:
 * exact disable encoding and whether PDN needs a separate wake bit.
 */
int ctr_rtc_set_alarm(const struct rtc_time *tm)
{
	u8 buf[5];

	if (!ctr_rtc_dev)
		return -ENODEV;
	buf[0] = bin2bcd(tm->tm_min);
	buf[1] = bin2bcd(tm->tm_hour);
	buf[2] = bin2bcd(tm->tm_mday);
	buf[3] = bin2bcd(tm->tm_mon + 1);
	buf[4] = bin2bcd(tm->tm_year - 100);
	return regmap_bulk_write(ctr_rtc_dev->map, ctr_rtc_dev->io_addr + 8,
				 buf, sizeof(buf));
}
EXPORT_SYMBOL_GPL(ctr_rtc_set_alarm);

void ctr_rtc_alarm_clear(void)
{
	u8 buf[5] = { 0xff, 0xff, 0xff, 0xff, 0xff };

	/* 0xff is not a valid BCD date: the comparison can never match. */
	if (ctr_rtc_dev)
		regmap_bulk_write(ctr_rtc_dev->map, ctr_rtc_dev->io_addr + 8,
				  buf, sizeof(buf));
}
EXPORT_SYMBOL_GPL(ctr_rtc_alarm_clear);

static int ctr_rtc_read_alarm(struct device *dev, struct rtc_wkalrm *alrm)
{
	u8 buf[5];
	struct rtc_time *tm = &alrm->time;
	int err;

	if (!ctr_rtc_dev)
		return -ENODEV;
	err = regmap_bulk_read(ctr_rtc_dev->map, ctr_rtc_dev->io_addr + 8,
			       buf, sizeof(buf));
	if (err)
		return err;
	tm->tm_min = bcd2bin(buf[0]) % 60;
	tm->tm_hour = bcd2bin(buf[1]) % 24;
	tm->tm_mday = bcd2bin(buf[2]) % 32;
	tm->tm_mon = (bcd2bin(buf[3]) - 1) % 12;
	tm->tm_year = bcd2bin(buf[4]) + 100;
	return 0;
}

static int ctr_rtc_set_alarm_op(struct device *dev, struct rtc_wkalrm *alrm)
{
	return ctr_rtc_set_alarm(&alrm->time);
}

static int ctr_rtc_alarm_irq_enable(struct device *dev, unsigned int enabled)
{
	/* The alarm is armed by writing 0x38..0x3C; the MCU IRQ mask is handled
	 * by the suspend path.  No separate enable bit is documented. */
	return 0;
}

'''
    newops = ("static const struct rtc_class_ops ctr_rtc_ops = {\n"
              "\t.read_time = ctr_rtc_get_time,\n"
              "\t.set_time = ctr_rtc_set_time,\n"
              "\t.read_alarm = ctr_rtc_read_alarm,\n"
              "\t.set_alarm = ctr_rtc_set_alarm_op,\n"
              "\t.alarm_irq_enable = ctr_rtc_alarm_irq_enable,\n"
              "};\n")
    s = s.replace(ops, extra + newops, 1)

    anchor = "\trtc->io_addr = io_addr;\n"
    if anchor in s:
        s = s.replace(anchor, anchor + "\tctr_rtc_dev = rtc;\n", 1)
    rem = ("static int ctr_rtc_remove(struct platform_device *pdev)\n"
           "{\n\treturn 0;\n}")
    if rem in s:
        s = s.replace(rem,
                      ("static int ctr_rtc_remove(struct platform_device *pdev)\n"
                       "{\n\tctr_rtc_dev = NULL;\n\treturn 0;\n}"), 1)
    return s
patch(p, "ctr_rtc_set_alarm", rtc, "RTC alarm ops and hooks")

# 5. mcu/charger.c: expose the charger as a wakeup source and emit a wake
#    event when plug/unplug is observed.  The IRQ lines 8/9 are mappable now;
#    wiring them into the DT node is a TODO (the 2 s poll still works).
p = kd / "drivers/platform/nintendo3ds/mcu/charger.c"
def charger(s):
    if "#include <linux/pm_wakeup.h>" not in s:
        s = s.replace("#include <linux/workqueue.h>\n",
                      "#include <linux/workqueue.h>\n#include <linux/pm_wakeup.h>\n", 1)
    s = s.replace("\tstruct regmap *map;\n",
                  "\tstruct regmap *map;\n\tstruct device *dev;\n", 1)
    anchor = "\tcharger->map = map;\n\tcharger->io_addr = io_addr;\n"
    if anchor not in s:
        raise SystemExit("charger.c: probe anchor not found")
    s = s.replace(anchor, anchor + "\tcharger->dev = dev;\n"
                  "\tdevice_init_wakeup(dev, true);\n", 1)
    change = ("\t\t\tmemcpy(charger->last, data, sizeof(data));\n"
              "\t\t\tcharger->have_last = true;\n")
    if change in s:
        s = s.replace(change, change +
                      "\t\t\tpm_wakeup_event(charger->dev, 0);\n", 1)
    rem = ("\tif (charger)\n\t\tcancel_delayed_work_sync(&charger->work);\n")
    if rem in s:
        s = s.replace(rem, rem + "\tdevice_init_wakeup(&pdev->dev, false);\n", 1)
    return s
patch(p, "device_init_wakeup(dev, true)", charger, "charger wakeup source")

# 6. ctr_i2c.c: exported bus-2 register write for the deep PDN LCD re-init.
# 3dbrew "I2C devices": device bus 2 is MMIO 0x10144000 (the same controller
# as the MCU); the panel controllers are 7-bit 0x16/0x17 (8-bit 0x2C/0x2E)
# there.  0x10148000 is bus 3 (IR/gyro/extrapad) and NAKs the panels.
# Linux names 0x10144000 "i2c-1" because DT i2c@10161000 is registered first.
p = kd / "drivers/platform/nintendo3ds/ctr_i2c.c"
bus_lookup = ("\t/* The LCD panels are on 3dbrew I2C bus 2 = 0x10144000\n"
              "\t * (the MCU bus; Linux adapter i2c-1), 7-bit addresses\n"
              "\t * 0x16/0x17.  NOT 0x10148000 (bus 3: IR/gyro/extrapad).\n"
              "\t * Match the MMIO resource: on 5.11 the DT node's\n"
              "\t * ->name is \"<NULL>\" (the node name lives in\n"
              "\t * ->full_name), so strcmp(of_node->name, ...) never\n"
              "\t * matched and ctr_i2c_write_reg() returned -ENODEV. */\n"
              "\t{\n"
              "\t\tstruct resource *res = platform_get_resource(pdev,\n"
              "\t\t\t\t\t\t\tIORESOURCE_MEM, 0);\n"
              "\t\tif (res && res->start == 0x10144000)\n"
              "\t\t\tctr_i2c_bus2 = adap;\n"
              "\t}\n")
def i2c(s):
    if "#include <linux/of.h>" not in s:
        s = s.replace("#include <linux/platform_device.h>\n",
                      "#include <linux/platform_device.h>\n#include <linux/of.h>\n", 1)
    anchor = ("struct ctr_i2c {\n\tunsigned irq;\n\tvoid __iomem *base;\n\n"
              "\twait_queue_head_t wq;\n\tstruct i2c_adapter adap;\n};\n")
    if anchor not in s:
        raise SystemExit("ctr_i2c.c: struct ctr_i2c not found")
    helper = '''
/* cyano3ds: panel controllers (bus 2, 0x16/0x17) need a few register writes
 * after whole-system PDN sleep.  Kept here so the register-bashing lives in
 * the I2C driver.  UNVERIFIED: full panel init depends on the controller rev.
 */
static struct i2c_adapter *ctr_i2c_bus2;

int ctr_i2c_write_reg(u8 addr, u8 reg, u8 val)
{
	struct i2c_msg msg;
	u8 buf[2] = { reg, val };

	if (!ctr_i2c_bus2)
		return -ENODEV;
	msg.addr = addr;
	msg.flags = 0;
	msg.len = sizeof(buf);
	msg.buf = buf;
	return i2c_transfer(ctr_i2c_bus2, &msg, 1) == 1 ? 0 : -EIO;
}
EXPORT_SYMBOL_GPL(ctr_i2c_write_reg);

'''
    s = s.replace(anchor, anchor + helper, 1)
    adapter = "\tadap->algo_data\t= i2c;\n"
    if adapter in s:
        s = s.replace(adapter, adapter + bus_lookup, 1)
    remove = ("static int ctr_i2c_remove(struct platform_device *pdev)\n"
              "{\n\tstruct ctr_i2c *i2c = platform_get_drvdata(pdev);\n")
    if remove in s:
        s = s.replace(remove, remove +
                      "\tif (ctr_i2c_bus2 == &i2c->adap)\n"
                      "\t\tctr_i2c_bus2 = NULL;\n", 1)
    return s
patch(p, "ctr_i2c_write_reg", i2c, "bus-2 panel I2C helper")

# Repair trees patched before the bus-2 lookup was fixed (the marker above
# makes patch() a no-op on them): the original code compared ->name against
# a DT name that never matched, and an earlier rewrite pointed at the wrong
# controller (0x10148000, the IR/gyro/extrapad bus).
s = p.read_text()
old_strcmp_bus = ("\t/* bus 2 (0x10144000) is the MCU/LCD I2C bus */\n"
                  "\tif (dev->of_node && !strcmp(dev->of_node->name, \"i2c@10144000\"))\n"
                  "\t\tctr_i2c_bus2 = adap;\n")
old_wrong_bus = ("\t/* The LCD panels are on I2C bus 2 = 0x10148000 (the\n"
                 "\t * IR/gyro controller), NOT the MCU bus at 0x10144000.\n"
                 "\t * Match the MMIO resource: on 5.11 the DT node's\n"
                 "\t * ->name is \"<NULL>\" (the node name lives in\n"
                 "\t * ->full_name), so strcmp(of_node->name, ...) never\n"
                 "\t * matched and ctr_i2c_write_reg() returned -ENODEV. */\n"
                 "\t{\n"
                 "\t\tstruct resource *res = platform_get_resource(pdev,\n"
                 "\t\t\t\t\t\t\tIORESOURCE_MEM, 0);\n"
                 "\t\tif (res && res->start == 0x10148000)\n"
                 "\t\t\tctr_i2c_bus2 = adap;\n"
                 "\t}\n")
for old_bus in (old_wrong_bus, old_strcmp_bus):
    if old_bus in s:
        s = s.replace(old_bus, bus_lookup, 1)
        p.write_text(s)
        print("    ctr_i2c.c: fixed panel I2C bus lookup to 0x10144000")
        break
else:
    if ("res->start == 0x10148000" in s or
            "strcmp(dev->of_node->name" in s):
        raise SystemExit("ctr_i2c.c: could not repair the old panel bus lookup")

# 7. PDN resets the on-SoC bus controllers too.  Re-apply the probe-time
#    sanity reset on resume; without this the panel I2C writes above would go
#    to a dead controller.  UNVERIFIED on real hardware.
p = kd / "drivers/platform/nintendo3ds/ctr_i2c.c"
def i2c_resume(s):
    if "#include <linux/pm.h>" not in s:
        s = s.replace("#include <linux/platform_device.h>\n",
                      "#include <linux/platform_device.h>\n#include <linux/pm.h>\n", 1)
    anchor = "static int ctr_i2c_remove(struct platform_device *pdev)\n"
    if anchor not in s:
        raise SystemExit("ctr_i2c.c: remove anchor not found")
    func = '''#ifdef CONFIG_PM_SLEEP
static int ctr_i2c_resume(struct device *dev)
{
	struct ctr_i2c *i2c = dev_get_drvdata(dev);

	ctr_i2c_write_cnt(i2c, 0);
	ctr_i2c_write_cntex(i2c, BIT(1));
	ctr_i2c_write_scl(i2c, 5 << 8);
	return 0;
}
#endif

/* resume_early runs after dpm_resume_noirq() re-enables IRQs and before the
 * normal resume callbacks, so ctr_lid's regmap/panel writes see a live bus. */
static const struct dev_pm_ops ctr_i2c_pm_ops = {
	.resume_early = ctr_i2c_resume,
};

'''
    s = s.replace(anchor, func + anchor, 1)
    name = "\t\t.name\t= DRIVER_NAME,\n"
    if name in s:
        s = s.replace(name, name + "\t\t.pm\t= &ctr_i2c_pm_ops,\n", 1)
    return s
patch(p, "ctr_i2c_resume", i2c_resume, "I2C controller resume after PDN")

# 7b. Retry a NAKed transfer.  The 3DS MCU transiently NACKs one transfer
#     (e.g. while servicing a pending interrupt).  libn3ds retries the address
#     phase up to 8 times for the same reason.  Retry
#     NACKs (-ENXIO/-EIO) as a whole message; timeouts are not retried.
p = kd / "drivers/platform/nintendo3ds/ctr_i2c.c"
def i2c_retry(s):
    old_head = ("static int ctr_i2c_master_xfer(struct i2c_adapter *adap, struct i2c_msg *msgs,\n"
                "\t\t\t       int num)\n{\n"
                "\tint i, plen, err;\n"
                "\tstruct i2c_msg *msg;\n"
                "\tstruct ctr_i2c *i2c = container_of(adap, struct ctr_i2c, adap);\n"
                "\n"
                "\tif (!num)\n"
                "\t\treturn 0;\n"
                "\n"
                "\tfor (i = 0; i < num; i++) {\n")
    new_head = ("static int ctr_i2c_master_xfer(struct i2c_adapter *adap, struct i2c_msg *msgs,\n"
                "\t\t\t       int num)\n{\n"
                "\tint i, plen, err;\n"
                "\tint tries = 8;\n"
                "\tstruct i2c_msg *msg;\n"
                "\tstruct ctr_i2c *i2c = container_of(adap, struct ctr_i2c, adap);\n"
                "\n"
                "\tif (!num)\n"
                "\t\treturn 0;\n"
                "\n"
                "\t/* cyano3ds: retry a NAKed I2C transfer (transient MCU NACK) */\n"
                "retry:\n"
                "\tfor (i = 0; i < num; i++) {\n")
    old_sel = ("\t\t\terr = ctr_i2c_select_device(i2c, msg, msg->len == 0);\n"
               "\t\t\tif (err)\n"
               "\t\t\t\treturn i ? i : err;\n")
    new_sel = ("\t\t\terr = ctr_i2c_select_device(i2c, msg, msg->len == 0);\n"
               "\t\t\tif (err) {\n"
               "\t\t\t\tif (--tries > 0 &&\n"
               "\t\t\t\t    (err == -ENXIO || err == -EIO)) {\n"
               "\t\t\t\t\tusleep_range(100, 200);\n"
               "\t\t\t\t\tgoto retry;\n"
               "\t\t\t\t}\n"
               "\t\t\t\treturn i ? i : err;\n"
               "\t\t\t}\n")
    old_done = ("\t\t\tif (plen != msg->len)\n"
                "\t\t\t\treturn i ? i : (plen < 0 ? plen : -EIO);\n")
    new_done = ("\t\t\tif (plen != msg->len) {\n"
                "\t\t\t\terr = plen < 0 ? plen : -EIO;\n"
                "\t\t\t\tif (--tries > 0 &&\n"
                "\t\t\t\t    (err == -ENXIO || err == -EIO)) {\n"
                "\t\t\t\t\tusleep_range(100, 200);\n"
                "\t\t\t\t\tgoto retry;\n"
                "\t\t\t\t}\n"
                "\t\t\t\treturn i ? i : err;\n"
                "\t\t\t}\n")
    old_nack = ("\t\tif (!(ctr_i2c_read_cnt(i2c) & I2C_CNT_ERRACK))\n"
                "\t\t\treturn i ? i : ctr_i2c_abort(i2c);\n")
    new_nack = ("\t\tif (!(ctr_i2c_read_cnt(i2c) & I2C_CNT_ERRACK)) {\n"
                "\t\t\tint ret = ctr_i2c_abort(i2c);\n"
                "\t\t\treturn i ? i : ret;\n"
                "\t\t}\n")
    for old in (old_head, old_sel, old_done):
        if old not in s:
            raise SystemExit("ctr_i2c.c: master_xfer anchor not found")
    if old_nack not in s:
        raise SystemExit("ctr_i2c.c: msg_write NACK anchor not found")
    s = s.replace(old_head, new_head, 1)
    s = s.replace(old_sel, new_sel, 1)
    s = s.replace(old_done, new_done, 1)
    s = s.replace(old_nack, new_nack, 1)
    return s
patch(p, "cyano3ds: retry a NAKed I2C transfer", i2c_retry,
      "I2C transfer retry on transient NACK")

# 7c. platform_get_irq() returns a negative errno on failure; checking
#     !i2c->irq misses that and passes the error to devm_request_irq().
p = kd / "drivers/platform/nintendo3ds/ctr_i2c.c"
i2c_irq_err = lambda s: s.replace(
    "\ti2c->irq = platform_get_irq(pdev, 0);\n"
    "\tif (!i2c->irq)\n"
    "\t\treturn -EINVAL;\n",
    '''\terr = platform_get_irq(pdev, 0);
\tif (err < 0)
\t\treturn err;
\ti2c->irq = err;
''', 1)
patch(p, "err = platform_get_irq(pdev, 0);", i2c_irq_err,
      "ctr_i2c platform_get_irq error check")

p = kd / "drivers/platform/nintendo3ds/ctr_spi.c"
def spi_resume(s):
    if "#include <linux/pm.h>" not in s:
        s = s.replace("#include <linux/platform_device.h>\n",
                      "#include <linux/platform_device.h>\n#include <linux/pm.h>\n", 1)
    anchor = "static int ctr_spi_remove(struct platform_device *pdev)\n"
    if anchor not in s:
        raise SystemExit("ctr_spi.c: remove anchor not found")
    func = '''#ifdef CONFIG_PM_SLEEP
static int ctr_spi_resume(struct device *dev)
{
	struct spi_master *master = dev_get_drvdata(dev);
	struct ctr_spi *spi = spi_master_get_devdata(master);

	ctr_spi_write_cnt(spi, 0);
	iowrite32(~BIT(0), spi->base + 0x18);
	iowrite32(~0, spi->base + 0x1C);
	return 0;
}
#endif

/* Same reasoning as the I2C controller: restore before ctr_lid/codec resume. */
static const struct dev_pm_ops ctr_spi_pm_ops = {
	.resume_early = ctr_spi_resume,
};

'''
    s = s.replace(anchor, func + anchor, 1)
    name = "\t\t.name\t= DRIVER_NAME,\n"
    if name in s:
        s = s.replace(name, name + "\t\t.pm\t= &ctr_spi_pm_ops,\n", 1)
    return s
patch(p, "ctr_spi_resume", spi_resume, "SPI controller resume after PDN")

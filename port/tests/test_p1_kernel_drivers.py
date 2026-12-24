#!/usr/bin/env python3
"""P1 kernel-drivers segment from the improvement audit.

SDHC: set_ios no longer mdelays under the host spinlock, probe failure
paths disable the clock they enabled, the driver has a .remove, and
the SDIO fallback timer signals unconditionally while SDIO IRQ is enabled
(the CARD_IRQ_STAT gate broke WMI scans on hardware).
Camera: remove() stops the streaming thread, read() checks the
buffer length before consuming the frame, the blocking wait keeps
going while FIFO data progresses, sensor restarts are logged, and
the no-data recovery ladder re-arms after data resumes.  LCD capture:
kernel_write/fsync failures abort setup instead of publishing
sector 0.  Sound codec: cdc_r publishes only on success,
cdc_wait_mask times out as an error, and the init sequence checks
every step.  Lid: screen off/on log and return regmap failures,
suspend/resume propagate them.  Extrapad: failed polls release any
reported ZL/ZR press.  Cpufreq: rollback completes the ack handshake,
the socinfo mapping cannot leak, the clk IRQ only claims handled
interrupts and is freed on exit.  ctr_time (dead clocksource probe)
is removed, with the apply script cleaning up older trees.
"""
import pathlib
import re
import subprocess
import tempfile

from t3ds import *

DRV = PORT / "kernel" / "drivers" / "platform" / "nintendo3ds"


def drv(name):
    return read(DRV / name)


def body(text, start_marker, end_marker):
    """Text between two markers (for ordering checks), '' if absent."""
    a = text.find(start_marker)
    if a < 0:
        return ""
    b = text.find(end_marker, a)
    return text[a:b if b >= 0 else len(text)]


# --- ctr_sdhc ---------------------------------------------------------------
sdhc = drv("ctr_sdhc.c")
delay = body(sdhc, "ctr_sdhc_ios_delay", "static void __ctr_sdhc_set_ios")
setios = body(sdhc, "__ctr_sdhc_set_ios", "ctr_sdhc_finish_request")
check("mdelay(ms)" in delay and "msleep(ms)" in delay and
      "if (atomic)" in delay,
      "ctr_sdhc_ios_delay has no atomic-safe busy-wait / sleep split")
check(not any(ln.strip().startswith(("mdelay(", "msleep("))
              for ln in setios.splitlines()),
      "ctr_sdhc set_ios still delays directly instead of via the helper")
check("ctr_sdhc_ios_delay(20, atomic)" in setios and
      "ctr_sdhc_ios_delay(5, atomic)" in setios,
      "ctr_sdhc set_ios power/clock waits do not use the atomic-aware delay")
for caller, end in (("ctr_sdhc_timeout", "ctr_sdhc_data_end_irq"),
                    ("ctr_sdhc_irq", "ctr_sdhc_sdio_irq")):
    call = body(sdhc, caller, end)
    check("__ctr_sdhc_set_ios(host->mmc, &host->mmc->ios, true)" in call,
          f"{caller} calls sleepable set_ios in atomic context")
wrapper = body(sdhc, "static void ctr_sdhc_set_ios", "ctr_sdhc_get_ro")
check("spin_lock" not in wrapper,
      "ctr_sdhc_set_ios wrapper still takes the spinlock (over msleeps)")
check("__ctr_sdhc_set_ios(mmc, ios, false)" in wrapper,
      "ctr_sdhc_set_ios wrapper does not use the sleepable path")
resume = body(sdhc, "ctr_sdhc_pm_resume", "ctr_sdhc_probe")
check("__ctr_sdhc_set_ios(host->mmc, &host->mmc->ios, false)" in resume,
      "ctr_sdhc_pm_resume does not use the sleepable path")

poll = body(sdhc, "ctr_sdhc_sdio_poll", "ctr_sdhc_start_cmd")
poll_code = re.sub(r"/\*.*?\*/", "", poll, flags=re.S)
check("if (!host->sdio_irq_on)" in poll_code and
      "mmc_signal_sdio_irq(host->mmc);" in poll_code and
      "mod_timer(&host->sdio_timer" in poll_code,
      "SDIO fallback timer has no sdio_irq_on guard / unconditional signal / reschedule")
check("SDHC_CARD_IRQ_STAT" not in poll_code and
      "SDHC_SDIO_STAT_IOIRQ" not in poll_code,
      "SDIO fallback timer still gates signalling on CARD_IRQ_STAT")

check(".remove = ctr_sdhc_remove" in sdhc, "ctr_sdhc has no .remove")
rem = body(sdhc, "ctr_sdhc_remove", "ctr_sdhc_pm_ops") if "ctr_sdhc_pm_ops" in sdhc else body(sdhc, "ctr_sdhc_remove", "static const struct of_device_id")
check("mmc_remove_host" in rem and "del_timer_sync" in rem and
      "clk_disable_unprepare" in rem and "mmc_free_host" in rem and
      "device_remove_file" in rem,
      "ctr_sdhc_remove does not tear down host/timers/clock/file")
check(sdhc.count("clk_disable_unprepare(sdclk)") >= 2,
      "ctr_sdhc probe failure paths do not all disable sdclk")

# --- ctr_cam ----------------------------------------------------------------
cam = drv("ctr_cam.c")
readfn = body(cam, "ctr_cam_read(struct file", "ctr_cam_ioctl")
len_at = readfn.find("if (len < cam->ready_len)")
swap_at = readfn.find("swap(cam->ready, cam->user)")
check(0 <= len_at < swap_at,
      "ctr_cam_read still consumes the frame before the length check")
check("last_data_ns) == progress" in readfn or "== progress" in readfn,
      "ctr_cam_read blocking wait has no progress check between chunks")

camrem = body(cam, "ctr_cam_remove", "ctr_cam_of_match")
stop_at = camrem.find("ctr_cam_stream_stop(cam)")
dereg_at = camrem.find("misc_deregister")
check(0 <= stop_at < dereg_at and "mutex_lock(&cam->lock)" in camrem[:stop_at + 30],
      "ctr_cam_remove does not stop the streaming thread under cam->lock")

check(cam.count("sensor restart") >= 2 and "failed: %d" in cam,
      "ctr_cam sensor-restart failures are not logged")
check("!seen_data && now > next_recovery" not in cam,
      "ctr_cam recovery ladder is still gated on !seen_data")
check("recovery = 0;" in cam and "next_recovery = cam->last_data_ns + CAM_NODATA_NS" in cam,
      "ctr_cam recovery ladder does not re-arm when data resumes")

# --- ctr_lcd_fb -------------------------------------------------------------
lcd = drv("ctr_lcd_fb.c")
setup = body(lcd, "ctr_cap_setup_file", "ctr_cap_ring")
check("written != ARM9CAP_SIZE" in setup,
      "ctr_cap_setup_file still ignores kernel_write results")
check("if (vfs_fsync(f, 0))" in setup,
      "ctr_cap_setup_file still ignores the fsync result")
check("no complete capture slot" in setup and
      setup.find("no complete capture slot") < setup.find("ctr_cap_page->magic"),
      "ctr_cap_setup_file can still publish a capture sector without a mapped slot")

# --- ctr_snd ----------------------------------------------------------------
snd = drv("ctr_snd.c")
check("return -ETIMEDOUT;" in body(snd, "cdc_wait_mask", "ctr_set_i2s_freq"),
      "cdc_wait_mask still returns success on timeout")
cr = body(snd, "static int cdc_r", "cdc_mask")
check("if (!err)" in cr and "*val = tmp" in cr.split("if (!err)")[-1],
      "cdc_r still copies the value out on a failed read")
initfn = body(snd, "ctr_snd_codec_init", "EXPORT_SYMBOL_GPL")
bare = [ln.strip() for ln in initfn.splitlines()
        if ln.strip().startswith(("cdc_w(map", "cdc_mask(map", "ctr_set_i2s_freq(map"))]
check(not bare, f"codec init still ignores step results: {bare[:3]}")
check("CDC_STEP(cdc_wait_mask" in initfn,
      "codec init does not check the DAC-up wait")

# --- ctr_lid: sensor + wake source, no direct pm_suspend ---------------------
lid = drv("ctr_lid.c")
check("static int ctr_lid_hw_suspend" in lid and
      "static int ctr_lid_hw_resume" in lid,
      "ctr_lid hardware sleep helpers are missing")
check("return first_err;" in lid,
      "ctr_lid helpers do not propagate the first regmap error")
susp = body(lid, "ctr_lid_suspend", "ctr_lid_resume")
check("ctr_lid_hw_suspend" in susp and
      "ctr_backlight_display_off" in susp,
      "ctr_lid_suspend does not mask IRQs and blank the display")
res = body(lid, "ctr_lid_resume", "#endif")
check("ctr_lid_hw_resume" in res and
      "ctr_backlight_display_on" in res,
      "ctr_lid_resume does not restore IRQs and the display")
check(lid.count("dev_warn(lid->dev") >= 4,
      "ctr_lid regmap failures are not all logged")
check("sleep_hook" not in lid,
      "ctr_lid still has the old sleep_hook attr")
check("sleep_on_close" in lid and "lid_enabled" in lid and
      "presuspend_hook" in lid,
      "ctr_lid is missing sleep_on_close/lid_enabled/presuspend_hook attrs")
check("EV_SW" in lid and "SW_LID" in lid and
      "input_register_device" in lid,
      "ctr_lid does not register an EV_SW/SW_LID input device")
check("ctr_lid_sleep_work" in lid and "ctr_pm_cancel_suspend_request" in lid,
      "ctr_lid is missing kernel-direct sleep_work or cancel_suspend_request")
check("ctr_backlight_display_off(false)" in lid and
      "ctr_backlight_display_on(false)" in lid,
      "ctr_lid sleep_work does not route panel power through ctr_backlight")
check("PM_SUSPEND_PREPARE" in lid and "register_pm_notifier" in lid,
      "ctr_lid has no PM_SUSPEND_PREPARE presuspend hook notifier")
check("UMH_WAIT_PROC" in lid and "pm_wakelocks_active()" in lid,
      "presuspend hook does not wait for the process / skips active wakelocks")
check("MCU_IRQ_POWER" in lid and "MCU_IRQ_POWER_HELD" in lid and
      "MCU_IRQ_HOME" in lid and "MCU_IRQ_HOME_REL" in lid and
      "MCU_IRQ_SHELL_OPEN" in lid and "MCU_IRQ_SHELL_CLOSE" in lid and
      "BIT(5)" in body(lid, "#define MCU_REG_IRQ_MASK", "#define MCU_REG_SYS_PWR"),
      "suspend mask does not include the required wake sources")
check("MCU_IRQ_RTC_ALARM" in lid and "BIT(10)" in lid and
      "MCU_IRQ_RTC_ALARM |" in lid.replace("\n", " ").replace("\t", ""),
      "RTC alarm IRQ line 10 is not unmasked for suspend")
check("MCU_IRQ_CHARGER_REMOVED" in lid and "MCU_IRQ_CHARGER_PLUGGED" in lid,
      "charger wake lines 8/9 are not unmasked for suspend")
check("ctr_pm_lcd_deinit" in susp and "ctr_backlight_display_off(false)" in susp
      and "ctr_backlight_display_off(true)" in susp,
      "lid suspend does not do backlight -> panel-I2C -> MCU-LCD-power order")
check("ctr_pm_lcd_init" in body(lid, "ctr_lid_resume", "#endif"),
      "lid resume does not re-init the LCD controllers")
resume_fn = body(lid, "ctr_lid_resume", "#endif")
check("was_closed = READ_ONCE(lid->closed)" in resume_fn and
      "ctr_lid_update(lid)" in resume_fn and
      resume_fn.find("ctr_lid_update(lid)") <
      resume_fn.find("ctr_pm_schedule_suspend_retry()"),
      "lid resume must schedule a retry after an open->closed wake")
check("ctr_lid_is_closed" in lid and "EXPORT_SYMBOL_GPL(ctr_lid_is_closed)" in lid,
      "ctr_lid does not export the current shell state for PDN wake arming")
check("if (closed)\n\t\t\tsleep_mask &= ~(u32)MCU_IRQ_SHELL_OPEN;" in lid and
      "else\n\t\t\tsleep_mask &= ~(u32)(MCU_IRQ_SHELL_CLOSE |" in lid and
      "MCU_IRQ_POWER | MCU_IRQ_POWER_HELD" in lid and
      "MCU_IRQ_HOME | MCU_IRQ_HOME_REL" in lid,
      "ctr_lid must only unmask shell-open while the lid is closed, and "
      "must arm shell-close plus buttons for open-lid suspend")
check("ctr_lid_hw_resume(lid)" in susp and
      susp.find("ctr_lid_hw_resume(lid)") < susp.find("ctr_backlight_display_off"),
      "failed lid suspend must roll back MCU state before blanking the display")
check("ctr_lid_sys_pwr_sleep(lid)" in susp and
      susp.find("ctr_backlight_display_off(true)") <
      susp.find("ctr_lid_sys_pwr_sleep(lid)"),
      "ctr_lid_suspend must send the SYS_PWR sleep notice after display off")
hw_susp = body(lid, "static int ctr_lid_hw_suspend",
               "static int ctr_lid_sys_pwr_sleep")
check("regmap_write(lid->map, MCU_REG_SYS_PWR" not in hw_susp,
      "ctr_lid_hw_suspend must not tell the MCU sleep before the display is off")
stat_at = hw_susp.find("regmap_read(lid->map, MCU_REG_IRQ_STAT")
mask_at = hw_susp.find("regmap_write(lid->map, MCU_REG_IRQ_MASK")
check(0 <= stat_at < mask_at,
      "ctr_lid_hw_suspend must clear pending MCU IRQ_STAT before writing IRQ_MASK")

# --- ctr_backlight: single owner of display power ---------------------------
bl = drv("ctr_backlight.c")
check("ctr_backlight_display_off" in bl and
      "ctr_backlight_display_on" in bl and
      "EXPORT_SYMBOL_GPL(ctr_backlight_display_on)" in bl,
      "ctr_backlight does not export its display-power helpers")
check("nintendo,mcu" in bl and "regmap_write(bl->mcu, MCU_REG_LCD_PWR" in bl,
      "ctr_backlight does not use the MCU regmap for display power")
check("of_find_i2c_device_by_node" in bl and
      "dev_get_regmap(&mcu_i2c->dev" in bl and
      "of_find_device_by_node(mcu_np)" not in bl,
      "ctr_backlight must resolve the MCU regmap through its I2C client")
check("MCU_LCD_TOP_BL_OFF" in bl and "MCU_LCD_BOT_BL_OFF" in bl and
      "MCU_LCD_TOP_BL_ON" in bl and "MCU_LCD_BOT_BL_ON" in bl,
      "ctr_backlight does not blank/unblank both panels")
check("bl->desired_on" in bl and "!bl->desired_on" in bl,
      "ctr_backlight does not track the desired display state")
check("ctr_bl_pwm_stop" in bl and
      bl.find("ctr_bl_pwm_stop") < bl.rfind("ctr_bl_power"),
      "ctr_backlight PWM stop ordering is unclear")
check("ctr-top" in bl and "ctr-bottom" in bl,
      "ctr_backlight lost a backlight class device name")
check("if (!bl->blanked || (deep && !bl->lcd_power_off))" in bl and
      "if (!bl->blanked && !bl->lcd_power_off)" in bl,
      "display off/on are not gated on their state flags")
off_fn = body(bl, "void ctr_backlight_display_off", "EXPORT_SYMBOL_GPL(ctr_backlight_display_off)")
on_fn = body(bl, "void ctr_backlight_display_on", "EXPORT_SYMBOL_GPL(ctr_backlight_display_on)")
check("mutex_lock(&bl->lock)" in off_fn and "mutex_lock(&bl->lock)" in on_fn and
      "mutex_unlock(&bl->lock)" in off_fn and "mutex_unlock(&bl->lock)" in on_fn,
      "display helpers do not take the lock around state reads/writes")
power_fn = body(bl, "static int ctr_bl_power", "ctr_bl_update_status")
check("ctr_bl_power_on_rails(bl)" in power_fn and
      "if (bl->blanked)" in power_fn and "if (!bl->blanked)" in power_fn,
      "ctr_bl_power writes rails/PWM unconditionally rather than per transition")
off_branch = power_fn[power_fn.find("} else {"):]
guard_at = off_branch.find("if (bl->blanked)")
stop_at = off_branch.find("ctr_bl_pwm_stop")
check(0 <= guard_at < stop_at and
      "if (deep && bl->blanked &&" in off_branch,
      "PWM must stop only after a successful MCU backlight-off, and panel "
      "rails only after blanking is confirmed")

# --- pm.c: deep default, wakelock retry, PDN/LCD sequence -------------------
pm = read(PORT / "kernel" / "arch" / "arm" / "mach-ctr" / "pm.c")
check("static bool ctr_deep_sleep = false;" in pm and
      "core_param(ctr_deep_sleep" in pm and
      "no FCRAM self-refresh" in pm,
      "pm.c must default to light sleep until PDN can put FCRAM in self-refresh")
check("ctr_suspend_retry" in pm and "schedule_delayed_work" in pm and
      "ctr_pm_cancel_suspend_request" in pm,
      "pm.c has no wakelock suspend request/retry")
check("ctr_pm_defer_if_wakelock" in pm and
      "EXPORT_SYMBOL_GPL(ctr_pm_defer_if_wakelock)" in pm and
      "PM_SUSPEND_PREPARE" in pm and "NOTIFY_BAD" in pm and
      "register_pm_notifier" in pm,
      "pm.c must defer wakelocked suspends before freeze and abort at prepare")
check("if (ctr_lid_is_closed())" in pm and
      "wake_src |= PDN_WAKE_SHELL_OPENED" in pm,
      "pm.c arms shell-open PDN wake even with the lid already open")
check("PDN_CNT_VRAM_OFF" in pm and "ctr_pm_lcd_deinit" in pm and
      "ctr_pm_lcd_init" in pm and "PDN wake reason" in pm,
      "pm.c deep PDN path lacks VRAM/LCD or wake-reason handling")
check("EXPORT_SYMBOL_GPL(ctr_pm_lcd_deinit)" in pm and
      "EXPORT_SYMBOL_GPL(ctr_pm_lcd_init)" in pm,
      "pm.c does not export the LCD helpers for ctr_lid")
enter = body(pm, "static int ctr_pm_enter(suspend_state_t", "static const struct platform_suspend_ops")
bad_calls = [x for x in ("ctr_backlight_display_", "ctr_pm_lcd_",
                         "ctr_i2c_write_reg(", "regmap_write(",
                         "regmap_read(", "msleep(") if x in enter]
check(not bad_calls,
      "pm.c .enter still does sleeping MCU/I2C/display work with IRQs off: %s" % bad_calls)
vram_chip = enter.find("if (!(readw(ctr_pdn + PDN_CNT) & PDN_CNT_VRAM_OFF))")
gfx_sleep = enter.find("ctr_gfx_sleep();")
check(0 <= gfx_sleep < vram_chip,
      "PDN_CNT_VRAM_OFF check must come after ctr_gfx_sleep()")
check("ctr_gfx_wake();" in enter[vram_chip:],
      "refusing deep sleep after GX sleep leaves graphics unrestored")
begin = body(pm, "static int ctr_pm_begin(suspend_state_t", "static int ctr_pm_enter(")
check(".begin\t= ctr_pm_begin" in pm and "static int ctr_pm_begin" in pm,
      "pm.c does not refuse bad suspends in .begin (before CPU hotplug)")
check("pm_wakelocks_active()" in begin and
      "ctr_pm_defer_if_wakelock" in begin,
      "ctr_pm_begin does not refuse/defer a held Android wakelock before hotplug")
check("MCU interrupt pending, not sleeping" in begin and
      "WRITE_ONCE(ctr_suspend_requested, false)" in begin,
      "ctr_pm_begin does not refuse a pending MCU interrupt before hotplug")
check("pm_wakelocks_active()" not in enter,
      "ctr_pm_enter still checks the wakelock after offlining non-boot CPUs")
check("MCU interrupt pending, not sleeping" in enter,
      "ctr_pm_enter lost the last-moment MCU-pending check")

# --- alarm-dev.c: wakeup alarms program the MCU RTC -------------------------
alarm = read(PORT / "kernel" / "drivers" / "staging" / "android" / "alarm-dev.c")
check("device_init_wakeup" in alarm and "pm_wakeup_event" in alarm,
      "alarm-dev does not register/use a wakeup source")
check("ctr_rtc_set_alarm" in alarm and "ANDROID_ALARM_WAKEUP_MASK" in alarm,
      "alarm-dev does not program the hardware alarm for WAKEUP types")
check("PM_POST_SUSPEND" in alarm and "ctr_rtc_alarm_clear" in alarm,
      "alarm-dev does not clear the hardware alarm on resume")

# --- ctr_extrapad -----------------------------------------------------------
pad = drv("ctr_extrapad.c")
check(pad.count("ctr_extrapad_clear_pressed(ep,") >= 3,
      "ctr_extrapad does not release stuck keys on all-ones/read failure/remove")

# --- ctr_cpufreq ------------------------------------------------------------
cpu = drv("ctr_cpufreq.c")
rb = body(cpu, "The switch did not complete", "write the ack bit back to clear it")
check(rb.count("ctr_cpuclk_wait_ack(c)") >= 1 and "rollback also timed out" in cpu,
      "cpufreq rollback does not complete the ack handshake")
check("if (socinfo)" in body(cpu, "err:", "CLK_OF_DECLARE"),
      "cpufreq err path can still leak the socinfo mapping")
check("return IRQ_NONE;" in body(cpu, "ctr_clk_irq", "ctr_cpufreq_init"),
      "cpufreq clk IRQ handler still returns IRQ_HANDLED unconditionally")
check("free_irq(ctr_clk_change_irq" in cpu,
      "cpufreq clk-change IRQ is never freed")

# --- ctr_time removal -------------------------------------------------------
check(not (DRV / "ctr_time.c").exists(), "ctr_time.c still exists")
apply = read(SCRIPTS / "apply-kernel-port.sh")
check('install -m 644 "$PORT/kernel/drivers/platform/nintendo3ds/ctr_time.c"' not in apply,
      "apply-kernel-port.sh still installs ctr_time.c")
defconfig = read(PORT / "kernel" / "configs" / "nintendo3ds_android_defconfig")
check("CTR_TIME" not in defconfig.split("# N3DS_HZ1000")[0].splitlines()[-1] or
      "CONFIG_CTR_TIME" not in defconfig,
      "defconfig still enables CTR_TIME")
selftest = read(USERLAND / "tests" / "selftest.sh")
check("clocksource NOT registered" not in selftest and
      'pass "clocksource jiffies (by design' in selftest,
      "selftest still requires the removed ctr_time log line")
check('woke up \\(screen-off sleep' in selftest and
      'woke up \\(PDN wake reason' in selftest,
      "selftest wake-reason greps leave ( unescaped under grep -E")

# Behavioural: the apply script's ctr_time cleanup snippet, run against
# a fake tree that still has the old entries, must remove all three.
sec = apply[apply.find("11/12"):apply.find("12/12")]
py = sec[sec.find("<<'PY'") + len("<<'PY'"):sec.find("\nPY")]
with tempfile.TemporaryDirectory() as td:
    root = pathlib.Path(td) / "drivers" / "platform" / "nintendo3ds"
    root.mkdir(parents=True)
    (root / "Kconfig").write_text(
        'config CTR_FOO\n\tbool "x"\n\nconfig CTR_TIME\n\ttristate "t"\n'
        '\tdefault y\n\thelp\n\t  body text\n\nendif\n')
    (root / "Makefile").write_text(
        "obj-$(CONFIG_CTR_TIME)\t+= ctr_time.o\nobj-y += ctr_cam.o\n")
    (root / "ctr_time.c").write_text("// dead\n")
    r = subprocess.run(["python3", "-", str(pathlib.Path(td))],
                       input=py, capture_output=True, text=True)
    check(r.returncode == 0, f"ctr_time cleanup snippet failed: {r.stderr[:300]}")
    check("CTR_TIME" not in (root / "Kconfig").read_text() and
          "CTR_FOO" in (root / "Kconfig").read_text() and
          (root / "Kconfig").read_text().rstrip().endswith("endif"),
          "ctr_time cleanup did not remove only the CTR_TIME block")
    check("ctr_time" not in (root / "Makefile").read_text(),
          "ctr_time cleanup did not remove the Makefile entry")
    check(not (root / "ctr_time.c").exists(),
          "ctr_time cleanup did not remove the installed file")

done()

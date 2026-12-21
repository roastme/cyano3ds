// SPDX-License-Identifier: GPL-2.0
/*
 * ctr_lid.c - Nintendo 3DS shell (lid) switch: sensor and sleep wake source
 *
 * Part of the Android port to the Nintendo 3DS.
 *
 * The MCU raises "shell closed" (bit 5) and "shell opened" (bit 6) interrupts
 * and reports the current state in bit 1 of register 0x0F (set while open).
 * Android, not this driver, owns screen-off/lock-screen: we register an EV_SW
 * / SW_LID input device so PhoneWindowManager can route a close/open through
 * PowerManagerService.  There is deliberately no pm_suspend() on the lid IRQ.
 *
 * What this driver still owns is the hardware side of a suspend:
 *   suspend: MCU interrupts masked to the wake sources (shell open only when
 *            the lid is shut; POWER/POWER_HELD/HOME/HOME_REL as well when it
 *            is open, since Android started the suspend), pending interrupts
 *            acknowledged, power LED "sleep" pattern, (deep only) the
 *            SYS_PWR "entering sleep" notice, and the display helpers that
 *            blank both panels;
 *   resume:  power LED automatic, (deep only) SYS_PWR notice cleared, MCU mask
 *            restored, and the display helpers called -- they only relight a
 *            screen the last brightness write asked to have on.
 *
 * The LCD/backlight acknowledgements (bits 24-29) must never be unmasked:
 * they fire milliseconds after our own writes and would wake the console
 * instantly.  Mask to handled events and clear pending interrupts last.
 *
 * sysfs:
 *   closed          (ro) 1 while the shell is closed
 *   lid_enabled     (rw) 0 at boot; when written 1 the current SW_LID state
 *                        is emitted immediately.  A console booted with the
 *                        lid shut can finish starting Android before the
 *                        framework starts listening.
 *   presuspend_hook (rw) absolute path run from the PM_SUSPEND_PREPARE
 *                        notifier (before tasks are frozen) unless a sysfs
 *                        wakelock is active; empty means none.
 */

#define DRIVER_NAME "3dsmcu-lid"
#define pr_fmt(fmt) DRIVER_NAME ": " fmt

#include <linux/delay.h>
#include <linux/input.h>
#include <linux/interrupt.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mod_devicetable.h>
#include <linux/mutex.h>
#include <linux/platform_device.h>
#include <linux/pm.h>
#include <linux/pm_wakeup.h>
#include <linux/regmap.h>
#include <linux/string.h>
#include <linux/suspend.h>
#include <linux/umh.h>

#define MCU_REG_POWER_STATE	0x0F
#define  MCU_POWER_SHELL_OPEN	BIT(1)
#define MCU_REG_IRQ_STAT	0x10	/* 4 bytes, cleared on read */
#define MCU_REG_IRQ_MASK	0x18	/* 4 bytes, 1 = masked */
#define  MCU_IRQ_SHELL_OPEN	BIT(6)
/* MCU interrupt lines the intc driver defines (mcu/intc.c) */
#define  MCU_IRQ_POWER		BIT(0)	/* power button press */
#define  MCU_IRQ_POWER_HELD	BIT(1)	/* power button held */
#define  MCU_IRQ_HOME		BIT(2)	/* home button press */
#define  MCU_IRQ_HOME_REL	BIT(3)	/* home button release */
#define  MCU_IRQ_CHARGER_REMOVED BIT(8)	/* AC adapter removed */
#define  MCU_IRQ_CHARGER_PLUGGED BIT(9)	/* AC adapter plugged in */
#define  MCU_IRQ_RTC_ALARM	BIT(10)	/* MCU RTC alarm (mcu/intc.c line 10) */
#define MCU_IRQ_REGS		4
#define MCU_REG_SYS_PWR		0x20
#define  MCU_SYS_PWR_SLEEP	BIT(4)
#define MCU_REG_PWR_LED		0x29
#define  MCU_PWR_LED_AUTO	0
#define  MCU_PWR_LED_SLEEP	2

/* ctr_backlight.c: single owner of MCU LCD/backlight power */
void ctr_backlight_display_off(bool deep);
void ctr_backlight_display_on(bool deep);
/* arch/arm/mach-ctr/pm.c: whole-system PDN sleep rather than screen-off sleep */
bool ctr_pm_sleep_is_deep(void);
/* LCD block/panel-controller reset; uses I2C, so only from these callbacks */
void ctr_pm_lcd_deinit(void);
void ctr_pm_lcd_init(void);

struct ctr_lid {
	struct device *dev;
	struct regmap *map;
	struct input_dev *input;
	struct mutex hook_lock;
	char presuspend_hook[128];
	int irq_close, irq_open;
	bool closed;
	bool lid_enabled;
	bool irq_mask_saved;
	u8 irq_mask[MCU_IRQ_REGS];
	struct notifier_block pm_nb;
};

static bool ctr_lid_read_closed(struct ctr_lid *lid)
{
	unsigned int v;

	if (regmap_read(lid->map, MCU_REG_POWER_STATE, &v))
		return READ_ONCE(lid->closed);
	return !(v & MCU_POWER_SHELL_OPEN);
}

static void ctr_lid_report(struct ctr_lid *lid)
{
	if (!lid->input)
		return;
	input_report_switch(lid->input, SW_LID, READ_ONCE(lid->closed) ? 1 : 0);
	input_sync(lid->input);
}

static void ctr_lid_update(struct ctr_lid *lid)
{
	bool closed = ctr_lid_read_closed(lid);

	if (closed != READ_ONCE(lid->closed)) {
		WRITE_ONCE(lid->closed, closed);
		dev_info(lid->dev, "shell %s\n", closed ? "closed" : "opened");
		sysfs_notify(&lid->dev->kobj, NULL, "closed");
		/* A wake event cancels any autosleep/retry in progress. */
		pm_wakeup_event(lid->dev, 0);
		if (READ_ONCE(lid->lid_enabled))
			ctr_lid_report(lid);
	}
}

static void ctr_lid_run_hook(struct ctr_lid *lid)
{
	static char *envp[] = {
		"HOME=/",
		"PATH=/sbin:/bin:/usr/sbin:/usr/bin:/system/bin",
		NULL
	};
	char path[sizeof(lid->presuspend_hook)];
	char *argv[] = { path, "presuspend", NULL };
	int ret;

	mutex_lock(&lid->hook_lock);
	strscpy(path, lid->presuspend_hook, sizeof(path));
	mutex_unlock(&lid->hook_lock);
	if (!path[0])
		return;

	ret = call_usermodehelper(path, argv, envp, UMH_WAIT_PROC);
	if (ret)
		dev_warn(lid->dev, "presuspend hook %s failed: %d\n", path, ret);
	else
		dev_info(lid->dev, "presuspend hook %s returned %d\n", path, ret);
}

static irqreturn_t ctr_lid_irq(int irq, void *data)
{
	struct ctr_lid *lid = data;

	ctr_lid_update(lid);
	return IRQ_HANDLED;
}

static ssize_t closed_show(struct device *dev, struct device_attribute *attr,
			   char *buf)
{
	struct ctr_lid *lid = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%d\n", READ_ONCE(lid->closed));
}
static DEVICE_ATTR_RO(closed);

static ssize_t lid_enabled_show(struct device *dev,
				struct device_attribute *attr, char *buf)
{
	struct ctr_lid *lid = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%d\n", READ_ONCE(lid->lid_enabled));
}

static ssize_t lid_enabled_store(struct device *dev,
				 struct device_attribute *attr,
				 const char *buf, size_t count)
{
	struct ctr_lid *lid = dev_get_drvdata(dev);
	bool on;
	int ret = kstrtobool(buf, &on);

	if (ret)
		return ret;
	WRITE_ONCE(lid->lid_enabled, on);
	if (on) {
		/* The framework may have attached while the lid was shut. */
		ctr_lid_update(lid);
		ctr_lid_report(lid);
	}
	return count;
}
static DEVICE_ATTR_RW(lid_enabled);

static ssize_t presuspend_hook_show(struct device *dev,
				    struct device_attribute *attr, char *buf)
{
	struct ctr_lid *lid = dev_get_drvdata(dev);
	ssize_t ret;

	mutex_lock(&lid->hook_lock);
	ret = sysfs_emit(buf, "%s\n", lid->presuspend_hook);
	mutex_unlock(&lid->hook_lock);
	return ret;
}

static ssize_t presuspend_hook_store(struct device *dev,
				     struct device_attribute *attr,
				     const char *buf, size_t count)
{
	struct ctr_lid *lid = dev_get_drvdata(dev);
	size_t len = count;

	while (len && (buf[len - 1] == '\n' || buf[len - 1] == ' '))
		len--;
	if (len >= sizeof(lid->presuspend_hook))
		return -ENAMETOOLONG;
	if (len && buf[0] != '/')
		return -EINVAL;

	mutex_lock(&lid->hook_lock);
	memcpy(lid->presuspend_hook, buf, len);
	lid->presuspend_hook[len] = '\0';
	mutex_unlock(&lid->hook_lock);
	return count;
}
static DEVICE_ATTR_RW(presuspend_hook);

static struct attribute *ctr_lid_attrs[] = {
	&dev_attr_closed.attr,
	&dev_attr_lid_enabled.attr,
	&dev_attr_presuspend_hook.attr,
	NULL
};
ATTRIBUTE_GROUPS(ctr_lid);

/*
 * Flush logs and sync /data before every real suspend.  PM_SUSPEND_PREPARE
 * runs with userspace still alive (before tasks are frozen); an autosleep
 * attempt that is about to be refused because of a wakelock must not repeat
 * the work, hence the pm_wakelocks_active() check.
 */
static int ctr_lid_pm_notify(struct notifier_block *nb, unsigned long event,
			     void *unused)
{
	struct ctr_lid *lid = container_of(nb, struct ctr_lid, pm_nb);

	if (event == PM_SUSPEND_PREPARE && !pm_wakelocks_active())
		ctr_lid_run_hook(lid);
	return NOTIFY_DONE;
}

static int ctr_lid_request_irq(struct ctr_lid *lid, struct platform_device *pdev,
			       const char *name, int *irq)
{
	int ret;

	*irq = platform_get_irq_byname(pdev, name);
	if (*irq < 0)
		return *irq;
	ret = devm_request_threaded_irq(&pdev->dev, *irq, NULL, ctr_lid_irq,
					IRQF_ONESHOT, name, lid);
	if (ret)
		dev_err(&pdev->dev, "cannot request the shell-%s IRQ: %d\n",
			name, ret);
	return ret;
}

static int ctr_lid_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct ctr_lid *lid;
	int ret;

	if (!dev->parent)
		return -ENODEV;

	lid = devm_kzalloc(dev, sizeof(*lid), GFP_KERNEL);
	if (!lid)
		return -ENOMEM;

	lid->dev = dev;
	lid->map = dev_get_regmap(dev->parent, NULL);
	if (!lid->map)
		return -ENODEV;
	/*
	 * Not enabled at boot: a console booted (or booting) with the lid shut
	 * must finish starting Android first.  Userspace writes lid_enabled
	 * once the framework is listening for SW_LID.
	 */
	WRITE_ONCE(lid->lid_enabled, false);
	mutex_init(&lid->hook_lock);
	platform_set_drvdata(pdev, lid);

	WRITE_ONCE(lid->closed, ctr_lid_read_closed(lid));

	/* Android's lid sensor: SW_LID = 1 while shut. */
	lid->input = devm_input_allocate_device(dev);
	if (!lid->input)
		return -ENOMEM;
	lid->input->name = "3DS lid switch";
	lid->input->phys = "3dsmcu-lid/input0";
	lid->input->id.bustype = BUS_I2C;
	set_bit(EV_SW, lid->input->evbit);
	set_bit(SW_LID, lid->input->swbit);
	input_set_capability(lid->input, EV_SW, SW_LID);
	ret = input_register_device(lid->input);
	if (ret) {
		dev_err(dev, "cannot register the lid switch input: %d\n", ret);
		return ret;
	}

	ret = ctr_lid_request_irq(lid, pdev, "close", &lid->irq_close);
	if (ret)
		return ret;
	ret = ctr_lid_request_irq(lid, pdev, "open", &lid->irq_open);
	if (ret)
		return ret;

	device_init_wakeup(dev, true);
	lid->pm_nb.notifier_call = ctr_lid_pm_notify;
	ret = register_pm_notifier(&lid->pm_nb);
	if (ret) {
		dev_warn(dev, "cannot register PM notifier: %d\n", ret);
		device_init_wakeup(dev, false);
		return ret;
	}

	dev_info(dev, "shell %s, SW_LID sensor ready (arm via lid_enabled)\n",
		 lid->closed ? "closed" : "open");
	return 0;
}

static int ctr_lid_remove(struct platform_device *pdev)
{
	struct ctr_lid *lid = platform_get_drvdata(pdev);

	unregister_pm_notifier(&lid->pm_nb);
	WRITE_ONCE(lid->lid_enabled, false);
	device_init_wakeup(&pdev->dev, false);
	return 0;
}

/*
 * The MCU half of open_agb_firm's GFX_sleep() + power_sleep().  Both halves
 * are best-effort (a failed LED write must not skip the backlight-off), but
 * no failure is silent and the first error is returned: suspend() propagates
 * it so the PM core aborts instead of entering a sleep whose IRQ-mask write
 * never landed -- the instant-wake loop.
 */
static int ctr_lid_hw_suspend(struct ctr_lid *lid)
{
	unsigned int v;
	int i, ret, first_err = 0;

#define LID_STEP(expr)							\
	do {								\
		ret = (expr);						\
		if (ret) {						\
			dev_warn(lid->dev, "%s failed: %d\n", #expr, ret); \
			if (!first_err)					\
				first_err = ret;			\
		}							\
	} while (0)

	/*
	 * Only the events that can wake this console stay unmasked.  When the
	 * shell is already open Android started the suspend (timeout/power),
	 * so leave the keys unmasked too or nothing could ever wake it.  LCD
	 * ack bits 24-29 stay masked in both cases.
	 */
	lid->irq_mask_saved = true;
	for (i = 0; i < MCU_IRQ_REGS; i++) {
		ret = regmap_read(lid->map, MCU_REG_IRQ_MASK + i, &v);
		if (ret) {
			dev_warn(lid->dev,
				 "cannot read MCU interrupt mask reg %d: %d\n",
				 i, ret);
			if (!first_err)
				first_err = ret;
			lid->irq_mask_saved = false;
			break;
		}
		lid->irq_mask[i] = v;
	}
	/*
	 * Drop whatever is already pending before touching the mask (read
	 * clears).  Writing the mask while an event is still pending lets the
	 * MCU assert its interrupt line in the middle of the sequence, and the
	 * MCU then NAKs the next I2C write (regmap_write returns -ENXIO, -6),
	 * aborting the whole suspend.
	 */
	for (i = 0; i < MCU_IRQ_REGS; i++)
		LID_STEP(regmap_read(lid->map, MCU_REG_IRQ_STAT + i, &v));

	if (lid->irq_mask_saved) {
		/* Always wake on shell-open, RTC alarm and charger events;
		 * bits 24-29 (LCD acks) stay masked.  Buttons only when the lid
		 * is open (Android started the suspend). */
		u32 always = MCU_IRQ_SHELL_OPEN | MCU_IRQ_RTC_ALARM |
			     MCU_IRQ_CHARGER_REMOVED | MCU_IRQ_CHARGER_PLUGGED;
		u32 sleep_mask = ~always;

		if (!READ_ONCE(lid->closed))
			sleep_mask &= ~(u32)(MCU_IRQ_POWER | MCU_IRQ_POWER_HELD |
					     MCU_IRQ_HOME | MCU_IRQ_HOME_REL);
		for (i = 0; i < MCU_IRQ_REGS; i++)
			LID_STEP(regmap_write(lid->map, MCU_REG_IRQ_MASK + i,
					      (sleep_mask >> (8 * i)) & 0xff));
	}

	LID_STEP(regmap_write(lid->map, MCU_REG_PWR_LED, MCU_PWR_LED_SLEEP));

	/* "the application processor enters sleep": only for PDN sleep */
	if (ctr_pm_sleep_is_deep())
		LID_STEP(regmap_write(lid->map, MCU_REG_SYS_PWR,
				      MCU_SYS_PWR_SLEEP));
	/*
	 * No enable_irq_wake(): PDN hardware owns the wake (pm.c), and the
	 * MCU interrupt controller's parent GPIO3 pin cannot be a wake IRQ.
	 */
#undef LID_STEP
	return first_err;
}

static int ctr_lid_hw_resume(struct ctr_lid *lid)
{
	int i, ret, first_err = 0;

#define LID_STEP(expr)							\
	do {								\
		ret = (expr);						\
		if (ret) {						\
			dev_warn(lid->dev, "%s failed: %d\n", #expr, ret); \
			if (!first_err)					\
				first_err = ret;			\
		}							\
	} while (0)

	/* best-effort: clear the sleep notice (bit 4 is self-clearing on MCU). */
	if (ctr_pm_sleep_is_deep())
		LID_STEP(regmap_write(lid->map, MCU_REG_SYS_PWR, 0));
	LID_STEP(regmap_write(lid->map, MCU_REG_PWR_LED, MCU_PWR_LED_AUTO));

	/*
	 * Restore the mask last, after the LCD acknowledgements are out.
	 * Byte 3 holds only the LCD/backlight acknowledgements (bits 24-29),
	 * which nothing in the kernel handles: clear them.  Bytes 0-2 stay
	 * pending for the MCU interrupt controller.
	 */
	msleep(10);
	if (lid->irq_mask_saved) {
		unsigned int v;

		LID_STEP(regmap_read(lid->map, MCU_REG_IRQ_STAT + 3, &v));
		for (i = 0; i < MCU_IRQ_REGS; i++)
			LID_STEP(regmap_write(lid->map,
					      MCU_REG_IRQ_MASK + i,
					      lid->irq_mask[i]));
		lid->irq_mask_saved = false;
	}
#undef LID_STEP
	return first_err;
}

#ifdef CONFIG_PM_SLEEP
static int ctr_lid_suspend(struct device *dev)
{
	struct ctr_lid *lid = dev_get_drvdata(dev);
	bool deep = ctr_pm_sleep_is_deep();
	int ret;

	ret = ctr_lid_hw_suspend(lid);
	if (ret) {
		/* The PM core does NOT call .resume() for a device whose .suspend()
		 * failed.  Undo the partial mask/LED/SYS_PWR writes here, before
		 * touching the display, or a failed mask write leaves an
		 * unwakeable console with no resume to restore it. */
		dev_warn(lid->dev, "sleep sequence failed (%d), rolling back\n", ret);
		ctr_lid_hw_resume(lid);
		return ret;
	}

	/* Order matters: backlights/PWM off -> panel I2C power-off -> MCU LCD
	 * rails off.  All of this runs with IRQs on, unlike pm.c's .enter(). */
	ctr_backlight_display_off(false);
	if (deep) {
		ctr_pm_lcd_deinit();
		ctr_backlight_display_off(true);
	}
	return 0;
}

static int ctr_lid_resume(struct device *dev)
{
	struct ctr_lid *lid = dev_get_drvdata(dev);
	bool deep = ctr_pm_sleep_is_deep();
	int ret;

	/* ctr_i2c/spi .resume_early has already restored the bus controllers.
	 * Panel controllers come up before the MCU LCD rails/PWM, and the
	 * display helper only relights when Android still wants the screen on.
	 */
	if (deep)
		ctr_pm_lcd_init();
	ctr_backlight_display_on(deep);
	ret = ctr_lid_hw_resume(lid);
	ctr_lid_update(lid);
	return ret;
}
#endif

static SIMPLE_DEV_PM_OPS(ctr_lid_pm_ops, ctr_lid_suspend, ctr_lid_resume);

static const struct of_device_id ctr_lid_of_match[] = {
	{ .compatible = "nintendo," DRIVER_NAME },
	{}
};
MODULE_DEVICE_TABLE(of, ctr_lid_of_match);

static struct platform_driver ctr_lid_driver = {
	.probe = ctr_lid_probe,
	.remove = ctr_lid_remove,
	.driver = {
		.name = DRIVER_NAME,
		.of_match_table = ctr_lid_of_match,
		.dev_groups = ctr_lid_groups,
		.pm = &ctr_lid_pm_ops,
	},
};
module_platform_driver(ctr_lid_driver);

MODULE_DESCRIPTION("Nintendo 3DS shell (lid) switch and sleep wake source");
MODULE_LICENSE("GPL");
MODULE_ALIAS("platform:" DRIVER_NAME);

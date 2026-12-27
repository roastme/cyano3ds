// SPDX-License-Identifier: GPL-2.0
/*
 * ctr_backlight.c - Nintendo 3DS LCD backlight (PWM) and display power
 *
 * Part of the Android port to the Nintendo 3DS.
 *
 *
 * Registers:
 * The 3DS backlights are not an MCU command: the LCD block at 0x10202000 has
 * one adaptive-backlight (ABL) bank per panel, and each bank contains a PWM
 * duty register and a PWM control register:
 *
 *   top    0x10202200  ABL0   duty 0x40 -> 0x10202240   ctl 0x44 -> 0x10202244
 *   bottom 0x10202A00  ABL1   duty 0x40 -> 0x10202A40   ctl 0x44 -> 0x10202A44
 *
 * The duty register (3dbrew "Backlight Level", bit 9-0) is the PWM on-time;
 * the control register (3dbrew "Backlight Interval") holds the period minus
 * one in bits 9-0, a prescaler in bits 12-15, and the PWM enable in bit 16.
 * The firmware leaves both panels at 0x0001023E, i.e. enabled, prescaler 0,
 * period 575.  Bit 0 of the bank at +0x00 ("ABL on") makes the block drive
 * the duty itself from the picture histogram; it must be off for the duty
 * register to be the brightness.
 *
 * The MCU owns the actual backlight power (MCU_REG_LCD_PWR, the TOP/BOT_BL
 * on/off bits).  This driver is the single owner of that register now: the
 * "nintendo,mcu" phandle gives us the same regmap the other MCU children use.
 * Brightness 0 blanks both panels (MCU backlights off, then PWM disabled);
 * brightness > 0 unblanks them (PWM and duty first, then the MCU backlight
 * rails on, so the PMIC's open-circuit protection never sees a powered
 * backlight with a stopped PWM).
 *
 * Power ordering (libn3ds/GodMode9 order):
 * libn3ds enables the backlight PWM *before* the MCU is told to switch the
 * backlights on, and disables it only after they are off again, because a
 * backlight that is powered while its PWM is not running trips the PMIC's
 * open-circuit protection.  For the same reason a 0% duty (a constant-low
 * PWM output) must not be used while the panel is powered: level 0 is mapped
 * to the smallest non-zero duty instead, and a real blank is done by the MCU
 * rails.  Android's lights HAL writes brightness 0 on screen off, so this is
 * now the normal path (it used to be the lid driver's job) and the lid/PM
 * suspend callbacks only *ensure* the panels are off through our helpers.
 *
 * The helpers are idempotent: ctr_lid.c and mach-ctr/pm.c may both call
 * ctr_backlight_display_off()/on() around a suspend without stacking writes.
 * "on" restores the display only when the last brightness write asked for a
 * lit screen, so a refused suspend never relights an Android-blanked screen.
 */

#include <linux/backlight.h>
#include <linux/i2c.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/pm.h>
#include <linux/regmap.h>
#include <linux/slab.h>

#define DRV_NAME	"ctr-backlight"

/* ---- LCD block (0x10202000), one ABL bank per panel ---- */
#define CTR_LCD_ABL_TOP		0x200
#define CTR_LCD_ABL_BOTTOM	0xa00
#define CTR_LCD_ABL_SIZE	0x600

#define ABL_CNT		0x00	/* ABL control, bit 0 = adaptive BL on */
#define ABL_DUTY	0x40	/* PWM on-time, bits 9-0               */
#define ABL_PWM		0x44	/* period-1, prescaler, enable         */

#define ABL_EN		BIT(0)

#define BL_PWM_DEN_MASK		0x3ff
#define BL_PWM_PRESCALER_MASK	(0xf << 12)
#define BL_PWM_EN		BIT(16)

/* What boot11/Luma/libn3ds programme: enable, prescaler 0, period 575 */
#define BL_PWM_DEFAULT		(BL_PWM_EN | 0x23e)
#define BL_PWM_DEFAULT_PERIOD	((BL_PWM_DEFAULT & BL_PWM_DEN_MASK) + 1)

/*
 * Smallest duty that is still a pulse train.  Duty 0 leaves the PWM output
 * constant low, which is what the PMIC protection reacts to while the MCU has
 * the backlight on; level 0 therefore becomes this instead of 0.
 */
#define BL_DUTY_MIN	1

#define BL_MAX_BRIGHTNESS	255

/* ---- MCU register 0x22 (the same regmap the lid/rtc/charger children use) ---- */
#define MCU_REG_LCD_PWR		0x22
#define  MCU_LCD_PWR_OFF	BIT(0)
#define  MCU_LCD_PWR_ON		BIT(1)
#define  MCU_LCD_BOT_BL_OFF	BIT(2)
#define  MCU_LCD_BOT_BL_ON	BIT(3)
#define  MCU_LCD_TOP_BL_OFF	BIT(4)
#define  MCU_LCD_TOP_BL_ON	BIT(5)
#define MCU_REG_POWER_STATE	0x0F
#define  MCU_POWER_TOP_BL_ON	BIT(5)
#define  MCU_POWER_BOT_BL_ON	BIT(6)

struct ctr_backlight;

struct ctr_bl_panel {
	struct ctr_backlight *bl;
	struct backlight_device *bd;
	const char *name;
	u32 off;		/* ABL bank offset inside the LCD block */
	unsigned int level;	/* last level (0..255) we applied        */
	u32 duty;		/* last duty we wrote                    */
	bool applied;		/* false until someone set a level       */
};

struct ctr_backlight {
	struct device *dev;
	void __iomem *regs;
	struct regmap *mcu;	/* NULL when the DT has no nintendo,mcu phandle */
	struct mutex lock;	/* serialises both banks' register writes */
	struct ctr_bl_panel panels[2];

	/* Desired state from userspace (Android) vs. current hardware state. */
	bool desired_on;	/* last brightness was > 0 */
	bool blanked;		/* MCU backlights off + PWM stopped */
	bool lcd_power_off;	/* deep-sleep panel power rails off */
};

static struct ctr_backlight *ctr_bl_dev;
static DEFINE_MUTEX(ctr_bl_dev_lock);

static const struct {
	const char *name;
	u32 off;
} ctr_bl_layout[] = {
	{ "ctr-top",    CTR_LCD_ABL_TOP },
	{ "ctr-bottom", CTR_LCD_ABL_BOTTOM },
};

/* Current PWM period from the control register (0 when it is not enabled). */
static u32 ctr_bl_period(u32 pwm)
{
	if (!(pwm & BL_PWM_EN))
		return 0;
	return (pwm & BL_PWM_DEN_MASK) + 1;
}

/* Duty -> Android level, for the value the firmware left behind at probe. */
static unsigned int ctr_bl_level_from_duty(u32 duty, u32 period)
{
	if (!period || duty == 0)
		return 0;
	if (duty >= period)
		return BL_MAX_BRIGHTNESS;
	return (duty * BL_MAX_BRIGHTNESS + period / 2) / period;
}

/*
 * Set one panel's duty.  Called with bl->lock held.
 *
 * Order follows libn3ds: enable the PWM first (if the firmware left it off),
 * make sure the ABL is not driving the duty itself, then write the duty.
 */
static void ctr_bl_apply(struct ctr_bl_panel *p, unsigned int level)
{
	struct ctr_backlight *bl = p->bl;
	void __iomem *bank = bl->regs + p->off;
	u32 pwm, period, duty, abl;

	if (level > BL_MAX_BRIGHTNESS)
		level = BL_MAX_BRIGHTNESS;

	pwm = readl(bank + ABL_PWM);
	if (!(pwm & BL_PWM_EN)) {
		pwm = BL_PWM_DEFAULT;
		writel(pwm, bank + ABL_PWM);
		dev_info(bl->dev,
			 "%s: backlight PWM was off, enabled (interval %u)\n",
			 p->name, (pwm & BL_PWM_DEN_MASK) + 1);
	}
	period = ctr_bl_period(pwm);
	if (!period)		/* cannot happen after the write above */
		period = BL_PWM_DEFAULT_PERIOD;

	abl = readl(bank + ABL_CNT);
	if (abl & ABL_EN) {
		writel(abl & ~ABL_EN, bank + ABL_CNT);
		dev_info(bl->dev, "%s: ABL was on, disabled so the duty applies\n",
			 p->name);
	}

	duty = DIV_ROUND_UP(level * period, BL_MAX_BRIGHTNESS);
	if (duty < BL_DUTY_MIN)
		duty = BL_DUTY_MIN;
	if (duty > period)
		duty = period;
	writel(duty, bank + ABL_DUTY);

	p->duty = duty;
	p->level = level;
	p->applied = true;
}

/* Stop the PWM only *after* the MCU has switched the rails off. */
static void ctr_bl_pwm_stop(struct ctr_bl_panel *p)
{
	struct ctr_backlight *bl = p->bl;
	void __iomem *bank = bl->regs + p->off;
	u32 pwm = readl(bank + ABL_PWM);

	if (pwm & BL_PWM_EN)
		writel(pwm & ~BL_PWM_EN, bank + ABL_PWM);
}

/*
 * Restore the panel rails only, without touching backlights or PWM.  Used
 * when Android wanted the screen off but deep sleep powered the panels down:
 * the rails must come back before the next brightness write can unblank.
 * Called with bl->lock held.
 */
static int ctr_bl_power_on_rails(struct ctr_backlight *bl)
{
	int ret;

	if (!bl->lcd_power_off || !bl->mcu)
		return 0;
	ret = regmap_write(bl->mcu, MCU_REG_LCD_PWR, MCU_LCD_PWR_ON);
	if (ret) {
		dev_warn(bl->dev, "MCU LCD power-on failed: %d\n", ret);
		return ret;
	}
	bl->lcd_power_off = false;
	msleep(20);
	return 0;
}

/*
 * State machine over (lcd_power_off, blanked): each transition writes its MCU
 * register at most once, so repeated calls from the lid callback, the power
 * HAL and the platform resume are truly idempotent.  Called with bl->lock
 * held.  first_err follows the lid driver's convention: do every step even
 * when one fails and report the first failure, so the PM core can abort a
 * suspend instead of sleeping with an unlanded write.
 */
static int ctr_bl_power(struct ctr_backlight *bl, bool on, bool deep)
{
	int i, ret, first_err = 0;
	u8 mcu_val;

	if (on) {
		/* panel rails first (only if deep sleep powered them down) */
		ret = ctr_bl_power_on_rails(bl);
		if (ret)
			first_err = ret;

		if (bl->blanked) {
			/* PWM + duty before the backlight rails: PMIC protection. */
			for (i = 0; i < ARRAY_SIZE(bl->panels); i++)
				if (bl->panels[i].applied)
					ctr_bl_apply(&bl->panels[i],
						     bl->panels[i].level);

			if (bl->mcu) {
				mcu_val = MCU_LCD_TOP_BL_ON | MCU_LCD_BOT_BL_ON;
				ret = regmap_write(bl->mcu, MCU_REG_LCD_PWR,
						   mcu_val);
				if (ret) {
					dev_warn(bl->dev,
						 "MCU backlight-on failed: %d\n", ret);
					if (!first_err)
						first_err = ret;
				} else {
					bl->blanked = false;
				}
			} else {
				bl->blanked = false;
			}
		}
	} else {
		if (!bl->blanked) {
			if (bl->mcu) {
				mcu_val = MCU_LCD_TOP_BL_OFF | MCU_LCD_BOT_BL_OFF;
				ret = regmap_write(bl->mcu, MCU_REG_LCD_PWR,
						   mcu_val);
				if (ret) {
					dev_warn(bl->dev,
						 "MCU backlight-off failed: %d\n", ret);
					first_err = ret;
				} else {
					bl->blanked = true;
					/* The MCU acknowledges the rail switch
					 * after ~20 ms; let it land before the
					 * PWM stops or PDN sleep starts. */
					msleep(20);
				}
			} else {
				/* PWM-only mode: no MCU rails to power down. */
				bl->blanked = true;
			}
			/*
			 * Stop the PWM only once the rails are really off.  If
			 * the MCU write failed, blanked stays false: leave the
			 * PWM running or the powered backlight trips the PMIC's
			 * open-circuit protection.  first_err is returned.
			 */
			if (bl->blanked)
				for (i = 0; i < ARRAY_SIZE(bl->panels); i++)
					ctr_bl_pwm_stop(&bl->panels[i]);
		}
		/* Never cut panel rails before the backlights are confirmed off. */
		if (deep && bl->blanked && !bl->lcd_power_off && bl->mcu) {
			ret = regmap_write(bl->mcu, MCU_REG_LCD_PWR,
					   MCU_LCD_PWR_OFF);
			if (ret) {
				dev_warn(bl->dev, "MCU LCD power-off failed: %d\n", ret);
				if (!first_err)
					first_err = ret;
			} else {
				bl->lcd_power_off = true;
				msleep(20);
			}
		}
	}
	return first_err;
}

/*
 * Exported display-power helpers, called by ctr_lid.c around suspend.  All
 * state is read and written under bl->lock, and ctr_bl_power() only performs
 * transitions, so repeated calls never duplicate MCU/PWM writes.
 */
void ctr_backlight_display_off(bool deep)
{
	struct ctr_backlight *bl;

	mutex_lock(&ctr_bl_dev_lock);
	bl = ctr_bl_dev;
	if (!bl)
		goto out;
	mutex_lock(&bl->lock);
	if (!bl->blanked || (deep && !bl->lcd_power_off))
		ctr_bl_power(bl, false, deep);
	mutex_unlock(&bl->lock);
out:
	mutex_unlock(&ctr_bl_dev_lock);
}
EXPORT_SYMBOL_GPL(ctr_backlight_display_off);

void ctr_backlight_display_on(bool deep)
{
	struct ctr_backlight *bl;

	mutex_lock(&ctr_bl_dev_lock);
	bl = ctr_bl_dev;
	if (!bl)
		goto out;
	mutex_lock(&bl->lock);
	/* Already restored: lid and platform resume both call this helper. */
	if (!bl->blanked && !bl->lcd_power_off)
		goto out_bl;
	/* A screen Android turned off stays off across a refused suspend: only
	 * bring the panel rails back so a later brightness write can unblank. */
	if (!bl->desired_on) {
		ctr_bl_power_on_rails(bl);
		goto out_bl;
	}
	ctr_bl_power(bl, true, bl->lcd_power_off || deep);
out_bl:
	mutex_unlock(&bl->lock);
out:
	mutex_unlock(&ctr_bl_dev_lock);
}
EXPORT_SYMBOL_GPL(ctr_backlight_display_on);

static int ctr_bl_update_status(struct backlight_device *bd)
{
	struct ctr_bl_panel *p = bl_get_data(bd);
	struct ctr_backlight *bl = p->bl;
	unsigned int level = bd->props.brightness;
	bool on = level > 0;
	int ret = 0;

	mutex_lock(&bl->lock);
	if (on) {
		if (bl->blanked || bl->lcd_power_off) {
			/* Re-apply every applied panel before the rails go on. */
			p->level = level;
			p->applied = true;
			ret = ctr_bl_power(bl, true, bl->lcd_power_off);
		} else {
			ctr_bl_apply(p, level);
		}
	} else {
		/* Android screen off: blank both panels, do not leave PWM running. */
		p->level = 0;
		p->applied = true;
		ret = ctr_bl_power(bl, false, false);
	}
	bl->desired_on = on;
	mutex_unlock(&bl->lock);
	return ret;
}

static const struct backlight_ops ctr_bl_ops = {
	.update_status = ctr_bl_update_status,
};

#ifdef CONFIG_PM_SLEEP
/*
 * A deep PDN sleep resets the graphics blocks, so put the PWM back exactly
 * as it was if anything lost it.  Never write unless a level was actually
 * applied, and never disturb the MCU/LCD power state (the lid helper owns it).
 */
static int ctr_bl_resume(struct device *dev)
{
	struct ctr_backlight *bl = dev_get_drvdata(dev);
	int i;

	mutex_lock(&bl->lock);
	if (bl->desired_on && !bl->blanked) {
		for (i = 0; i < ARRAY_SIZE(bl->panels); i++) {
			struct ctr_bl_panel *p = &bl->panels[i];
			u32 pwm, duty;

			if (!p->applied)
				continue;
			pwm = readl(bl->regs + p->off + ABL_PWM);
			duty = readl(bl->regs + p->off + ABL_DUTY) & BL_PWM_DEN_MASK;
			if (!(pwm & BL_PWM_EN) || duty != p->duty) {
				dev_info(dev, "%s: restoring level %u after resume\n",
					 p->name, p->level);
				ctr_bl_apply(p, p->level);
			}
		}
	}
	mutex_unlock(&bl->lock);
	return 0;
}
#endif

static SIMPLE_DEV_PM_OPS(ctr_bl_pm_ops, NULL, ctr_bl_resume);

static int ctr_bl_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct ctr_backlight *bl;
	struct device_node *mcu_np;
	struct i2c_client *mcu_i2c;
	struct resource *res;
	unsigned int power = 0;
	int i, ret;

	bl = devm_kzalloc(dev, sizeof(*bl), GFP_KERNEL);
	if (!bl)
		return -ENOMEM;

	bl->dev = dev;
	mutex_init(&bl->lock);

	/*
	 * The MCU is a simple-mfd I2C client (mcu@25 on i2c@10144000), not a
	 * platform device: its regmap hangs off the i2c client's device, which
	 * is what dev_get_regmap() on the other MCU children resolves through
	 * dev->parent.  of_find_device_by_node() only walks the platform bus
	 * and always missed it, leaving bl->mcu NULL (PWM-only, no LCD rails).
	 * A missing phandle/regmap is only a warning: the PWM still works and a
	 * boot without userspace keeps exactly what the firmware set up.
	 */
	mcu_np = of_parse_phandle(dev->of_node, "nintendo,mcu", 0);
	if (mcu_np) {
		mcu_i2c = of_find_i2c_device_by_node(mcu_np);
		if (mcu_i2c) {
			bl->mcu = dev_get_regmap(&mcu_i2c->dev, NULL);
			put_device(&mcu_i2c->dev);
		}
		of_node_put(mcu_np);
		/* The MFD/I2C client may not have probed yet: try again later. */
		if (!bl->mcu)
			return -EPROBE_DEFER;
	}
	if (!bl->mcu)
		dev_warn(dev, "no nintendo,mcu regmap: PWM-only mode (no panel blanking)\n");
	else if (!regmap_read(bl->mcu, MCU_REG_POWER_STATE, &power))
		bl->desired_on = !!(power & (MCU_POWER_TOP_BL_ON |
					     MCU_POWER_BOT_BL_ON));

	res = platform_get_resource(pdev, IORESOURCE_MEM, 0);
	if (!res)
		return -ENODEV;
	if (resource_size(res) < CTR_LCD_ABL_BOTTOM + ABL_PWM + 4) {
		dev_err(dev, "LCD resource %pR is too small for both ABL banks\n",
			res);
		return -ENODEV;
	}
	bl->regs = devm_ioremap_resource(dev, res);
	if (IS_ERR(bl->regs))
		return PTR_ERR(bl->regs);

	platform_set_drvdata(pdev, bl);

	dev_info(dev, "3DS LCD backlight at %pR (%u ABL banks, %s)\n",
		 res, (unsigned int)ARRAY_SIZE(ctr_bl_layout),
		 bl->mcu ? "MCU display power" : "PWM only");

	for (i = 0; i < ARRAY_SIZE(bl->panels); i++) {
		struct ctr_bl_panel *p = &bl->panels[i];
		struct backlight_properties props = {
			.type = BACKLIGHT_RAW,
			.max_brightness = BL_MAX_BRIGHTNESS,
			.power = FB_BLANK_UNBLANK,
		};
		u32 pwm, duty, period;
		bool known;

		p->bl = bl;
		p->name = ctr_bl_layout[i].name;
		p->off = ctr_bl_layout[i].off;

		pwm = readl(bl->regs + p->off + ABL_PWM);
		duty = readl(bl->regs + p->off + ABL_DUTY);
		known = pwm != 0xffffffff && duty != 0xffffffff;
		period = ctr_bl_period(pwm);
		if (!period)
			period = BL_PWM_DEFAULT_PERIOD;
		duty &= BL_PWM_DEN_MASK;
		p->level = known ? ctr_bl_level_from_duty(duty, period) : 0;
		props.brightness = p->level;
		p->applied = known;

		dev_info(dev,
			 "%s: duty@+%#x=%u pwm@+%#x=%#x (period %u, %s) -> level %u/%u\n",
			 p->name, p->off + ABL_DUTY, duty, p->off + ABL_PWM,
			 pwm, period,
			 (pwm & BL_PWM_EN) ? "PWM on" : "PWM off",
			 p->level, BL_MAX_BRIGHTNESS);

		if (!known)
			dev_warn(dev, "%s: LCD registers read back all ones, leaving them alone\n",
				 p->name);

		p->bd = devm_backlight_device_register(dev, p->name, dev, p,
						      &ctr_bl_ops, &props);
		if (IS_ERR(p->bd)) {
			ret = PTR_ERR(p->bd);
			dev_err(dev, "%s: cannot register backlight: %d\n",
				p->name, ret);
			return ret;
		}
	}

	mutex_lock(&ctr_bl_dev_lock);
	WRITE_ONCE(ctr_bl_dev, bl);
	mutex_unlock(&ctr_bl_dev_lock);
	return 0;
}

static int ctr_bl_remove(struct platform_device *pdev)
{
	mutex_lock(&ctr_bl_dev_lock);
	WRITE_ONCE(ctr_bl_dev, NULL);
	mutex_unlock(&ctr_bl_dev_lock);
	return 0;
}

static const struct of_device_id ctr_bl_of_match[] = {
	{ .compatible = "nintendo,3ds-backlight" },
	{ }
};
MODULE_DEVICE_TABLE(of, ctr_bl_of_match);

static struct platform_driver ctr_bl_driver = {
	.probe = ctr_bl_probe,
	.remove = ctr_bl_remove,
	.driver = {
		.name = DRV_NAME,
		.of_match_table = ctr_bl_of_match,
		.pm = &ctr_bl_pm_ops,
	},
};
module_platform_driver(ctr_bl_driver);

MODULE_DESCRIPTION("Nintendo 3DS LCD backlight (PWM) and display power");
MODULE_LICENSE("GPL");
MODULE_ALIAS("platform:" DRV_NAME);

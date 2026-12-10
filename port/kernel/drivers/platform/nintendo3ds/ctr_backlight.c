// SPDX-License-Identifier: GPL-2.0
/*
 * ctr_backlight.c - Nintendo 3DS LCD backlight (PWM) brightness
 *
 * Part of the Android port to the Nintendo 3DS.
 *
 *
 * WHAT THE HARDWARE LOOKS LIKE
 * ----------------------------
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
 * on/off bits used by ctr_lid.c).  This driver deliberately never touches
 * that register: it only scales the PWM that the MCU switches on.
 *
 *
 * SAFE ORDER (libn3ds LCD_setBacklightPower, GodMode9 GFX_init)
 * -------------------------------------------------------------
 * libn3ds enables the backlight PWM *before* the MCU is told to switch the
 * backlights on, and disables it only after they are off again, because a
 * backlight that is powered while its PWM is not running trips the PMIC's
 * open-circuit protection.  For the same reason a 0% duty (a constant-low
 * PWM output) must not be used while the panel is powered: level 0 is mapped
 * to the smallest non-zero duty instead.  Turning the screen off is the MCU /
 * lid path's job (ctr_lid.c, mach-ctr/pm.c), not this driver's.
 *
 * The driver is passive: probe only reads the two banks and registers the
 * backlight class devices, so a boot without userspace still shows exactly
 * what the firmware set up.  The first write to a brightness file (or the
 * initramfs applying CYANO3DS/brightness) enables the PWM if the firmware
 * left it off and then sets the duty.  An unknown or absent LCD block is only
 * a warning, never a boot failure.
 */

#include <linux/backlight.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/pm.h>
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
	struct mutex lock;	/* serialises both banks' register writes */
	struct ctr_bl_panel panels[2];
};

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

static int ctr_bl_update_status(struct backlight_device *bd)
{
	struct ctr_bl_panel *p = bl_get_data(bd);
	struct ctr_backlight *bl = p->bl;

	mutex_lock(&bl->lock);
	ctr_bl_apply(p, bd->props.brightness);
	mutex_unlock(&bl->lock);
	return 0;
}

static const struct backlight_ops ctr_bl_ops = {
	.update_status = ctr_bl_update_status,
};

#ifdef CONFIG_PM_SLEEP
/*
 * The screen-off sleep only switches the MCU backlights; the LCD block keeps
 * its registers.  A deep PDN sleep resets the graphics blocks, so put the
 * PWM back exactly as it was if anything lost it.  Never write unless a level
 * was actually applied, and never disturb the MCU/LCD power state.
 */
static int ctr_bl_resume(struct device *dev)
{
	struct ctr_backlight *bl = dev_get_drvdata(dev);
	int i;

	mutex_lock(&bl->lock);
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
	mutex_unlock(&bl->lock);
	return 0;
}
#endif

static SIMPLE_DEV_PM_OPS(ctr_bl_pm_ops, NULL, ctr_bl_resume);

static int ctr_bl_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct ctr_backlight *bl;
	struct resource *res;
	int i, ret;

	bl = devm_kzalloc(dev, sizeof(*bl), GFP_KERNEL);
	if (!bl)
		return -ENOMEM;

	bl->dev = dev;
	mutex_init(&bl->lock);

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

	dev_info(dev, "3DS LCD backlight at %pR (%u ABL banks)\n",
		 res, (unsigned int)ARRAY_SIZE(ctr_bl_layout));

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

	return 0;
}

static const struct of_device_id ctr_bl_of_match[] = {
	{ .compatible = "nintendo,3ds-backlight" },
	{ }
};
MODULE_DEVICE_TABLE(of, ctr_bl_of_match);

static struct platform_driver ctr_bl_driver = {
	.probe = ctr_bl_probe,
	.driver = {
		.name = DRV_NAME,
		.of_match_table = ctr_bl_of_match,
		.pm = &ctr_bl_pm_ops,
	},
};
module_platform_driver(ctr_bl_driver);

MODULE_DESCRIPTION("Nintendo 3DS LCD backlight (PWM) brightness");
MODULE_LICENSE("GPL");
MODULE_ALIAS("platform:" DRV_NAME);

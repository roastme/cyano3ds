// SPDX-License-Identifier: GPL-2.0
/*
 *  ctr_time.c - Nintendo 3DS clocksource (ARM11 MPCore watchdog timer)
 *
 *  This port had no clocksource driver at all: the TWD at 0x17E00600 is the
 *  clockevent and 5.11 has no TWD clocksource (upstream removed it because
 *  the same down-counter cannot serve both jobs), so the kernel ran on
 *  jiffies:
 *
 *    clocksource: jiffies: mask: 0xffffffff ...
 *    sched_clock: 32 bits at 100 Hz, resolution 10000000ns
 *
 *  jiffies is not CLOCK_SOURCE_VALID_FOR_HRES, so tick_check_oneshot_change()
 *  never let high-resolution timers start.  Every hrtimer in the system ran
 *  on the 10 ms tick: the MIC FIFO drain (1 ms soft hrtimer) sawed off 3200
 *  of the 8000 samples/s, and ctr_cam's 0.5-1 ms sleep became a 10 ms sleep
 *  that overran the camera FIFO before a single frame arrived.
 *
 *  The obvious time base, the four NDS/3DS timers at 0x10003000 that
 *  arm9linuxfw programs as one 64-bit free-running counter (67.027964 MHz),
 *  is *not* usable from here: those registers sit in the ARM9's IO aperture
 *  and an ARM11 read of them does not return data.  The first such read in
 *  arch_initcall froze the console with the loader's text still on screen
 *  and nothing in the logs (5 breadcrumb squares); 3dbrew lists
 *  the block as ARM9 IO, "used by Boot9, Kernel9".
 *
 *  So the time base is taken from the MPCore's own private peripheral block,
 *  which this kernel already drives for its tick: the per-CPU watchdog timer
 *  at 0x17E00620 (private timer + 0x20), which nothing else uses.  With
 *  RELOAD = 0xFFFFFFFF, auto-reload on and the interrupt off it is a
 *  free-running 32-bit down counter clocked at PERIPHCLK (CPU clock / 2 =
 *  134.055928 MHz, see twdclk in the DTS): 7.46 ns per tick, one wrap every
 *  32.0 s.
 *
 *  It counts down, so the value is inverted to give a monotonic count; the
 *  32-bit wrap is covered by CLOCKSOURCE_MASK(32).
 *
 *  Caveats, deliberate for now:
 *
 *   - the watchdog counter is per CPU.  With maxcpus=1, today's default,
 *     only CPU0's copy is ever read.  With both cores up, CPU1's copy runs
 *     on its own phase and this has to move to a counter that is global
 *     (the ARM9 timer through PXI, or the ARM11 cycle counter with a rule
 *     that it is only read on CPU0).
 *   - the rate follows PERIPHCLK, i.e. the CPU clock.  The port runs the
 *     performance governor at a fixed rate, so the rate is constant; a
 *     runtime clock change would need a rate notifier here (the TWD's own
 *     notifier only fixes the clockevent).
 *   - if the counter does not advance (different watchdog semantics on
 *     real hardware), the driver stops it and unregisters instead of
 *     registering a dead clock: the kernel then stays on jiffies, which
 *     costs high-resolution timers but keeps timekeeping correct.
 */

#define DRIVER_NAME "3ds-time"
#define pr_fmt(fmt) DRIVER_NAME ": " fmt

#include <linux/clocksource.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/init.h>
#include <linux/kernel.h>

/* MPCore private timer block, watchdog at +0x20 (the TWD is the +0x00 one) */
#define CTR_WDT_BASE		0x17E00620UL
#define CTR_WDT_SIZE		0x10

#define CTR_WDT_LOAD		0x00
#define CTR_WDT_COUNTER		0x04
#define CTR_WDT_CONTROL		0x08

#define CTR_WDT_ENABLE		(1 << 0)
#define CTR_WDT_PERIODIC	(1 << 1)
/* bit 2 is the interrupt enable: kept clear, PPI 14 stays unclaimed */

#define CTR_PERIPHCLK_HZ	134055928UL	/* CPU 268.111856 MHz / 2 */

/*
 * N3DS_TWD_PERIPHCLK (ported from Octoblimp's smp_twd patch): the loader
 * upclocks the ARM11 before Linux starts (804 MHz, SOCMODE 5, on a retail
 * New 3DS; 536 MHz, mode 3, on LGR1), and PERIPHCLK = CPU/2 follows it, so
 * this counter runs at 2x or 3x the 134 MHz above.  Registering the
 * clocksource at the unscaled rate made CLOCK_MONOTONIC run 3x fast
 * (Dec 11 boot: measured 404219900 Hz in the sanity check below, which
 * was the true rate, not mdelay overshoot) -- every sleep timed out 3x
 * early, which is the likely dominant cause of the "HRT saturates
 * Android" meltdown that got registration disabled.  The tick itself is
 * unaffected: the TWD clockevent gets its rate from the clk framework
 * (ctr_cpufreq samples the same register).  Scale by the mode the loader
 * left, exactly as Octoblimp does; do not register the mdelay-measured
 * value (its +0.5% error would drift monotonic ~18 s/hour).
 */
#define CTR_PDN_LGR_SOCMODE	0x10141300

static unsigned long ctr_time_periphclk_hz(void)
{
	void __iomem *reg;
	unsigned int mult;
	u16 mode;

	reg = ioremap(CTR_PDN_LGR_SOCMODE, 2);
	if (!reg) {
		pr_warn("cannot map PDN_LGR_SOCMODE, keeping %lu Hz\n",
			(unsigned long)CTR_PERIPHCLK_HZ);
		return CTR_PERIPHCLK_HZ;
	}
	mode = readw_relaxed(reg);
	iounmap(reg);

	switch (mode & 7) {
	case 3:			/* LGR1 upclocked: 536 MHz */
		mult = 2;
		break;
	case 4:
	case 5:			/* LGR2 upclocked: 804 MHz */
		mult = 3;
		break;
	default:		/* 268 MHz (incl. Old 3DS) */
		mult = 1;
		break;
	}

	pr_info("PDN_LGR_SOCMODE 0x%04x -> ARM11 at %u MHz, watchdog at %lu Hz"
		" rather than the %lu Hz refclk\n",
		mode, 268 * mult, CTR_PERIPHCLK_HZ * mult,
		(unsigned long)CTR_PERIPHCLK_HZ);
	return CTR_PERIPHCLK_HZ * mult;
}

static void __iomem *ctr_wdt;

static u64 ctr_wdt_read(struct clocksource *cs)
{
	u32 v = readl_relaxed(ctr_wdt + CTR_WDT_COUNTER);

	return (u64)(~v) & 0xffffffffULL;
}

static struct clocksource ctr_clocksource = {
	.name	= "ctr-mpcore-wdt",
	.rating	= 400,
	.read	= ctr_wdt_read,
	.mask	= CLOCKSOURCE_MASK(32),
	.flags	= CLOCK_SOURCE_IS_CONTINUOUS | CLOCK_SOURCE_VALID_FOR_HRES,
};

static int __init ctr_time_init(void)
{
	u64 first, second, delta, hz;
	unsigned long rate = ctr_time_periphclk_hz();

	ctr_wdt = ioremap(CTR_WDT_BASE, CTR_WDT_SIZE);
	if (!ctr_wdt) {
		pr_err("cannot map the MPCore watchdog timer\n");
		return -ENOMEM;
	}

	writel_relaxed(0, ctr_wdt + CTR_WDT_CONTROL);
	writel_relaxed(0xffffffff, ctr_wdt + CTR_WDT_LOAD);
	writel_relaxed(0xffffffff, ctr_wdt + CTR_WDT_COUNTER);
	writel_relaxed(CTR_WDT_ENABLE | CTR_WDT_PERIODIC,
		       ctr_wdt + CTR_WDT_CONTROL);

	first = ctr_wdt_read(&ctr_clocksource);
	mdelay(10);
	second = ctr_wdt_read(&ctr_clocksource);
	delta = second - first;
	hz = delta * 100;

	if (delta == 0 || hz < rate / 4 ||
	    hz > (u64)rate * 4) {
		pr_warn("watchdog counter not usable (%llu -> %llu, %llu Hz);"
			" staying on jiffies\n",
			first, second, hz);
		writel_relaxed(0, ctr_wdt + CTR_WDT_CONTROL);
		iounmap(ctr_wdt);
		ctr_wdt = NULL;
		return -ENODEV;
	}

	pr_info("clocksource: MPCore watchdog, %lu Hz (measured %llu Hz),"
		" 32-bit\n", rate, hz);

	/*
	 * NOT registering it: with real high-resolution timers
	 * every hardware boot of this kernel collapsed within minutes -
	 * load 12-16 on one core, 54-70% kernel CPU spread over every
	 * Android process, GC pauses >1 s, ANR storm (LatinIME/SystemUI),
	 * then the Android watchdog killed system_server and Settings
	 * died with "system server dead?". Reproduced in 3Beans (LatinIME
	 * ANR-killed ~1 min after launcher, logdump 12% kernel CPU). The
	 * pre-clocksource kernels (tick-based hrtimers on jiffies, same
	 * CONFIG_HIGH_RES_TIMERS=y) booted to a usable desktop with one
	 * ANR at load 3.79. Android's many 1 ms polls/sleeps are evidently
	 * throttled by the 10 ms tick on this port; making them precise
	 * saturates the single ARM11 core. Re-enable by restoring the
	 * registration below once the saturation source is identified.
	 *
	 * Correction (Octoblimp's N3DS_TWD_PERIPHCLK): that
	 * boot also ran with this clocksource registered at 1/3 of its
	 * true rate (see ctr_time_periphclk_hz), so monotonic time and
	 * every timeout ran 3x fast -- plausibly the dominant part of
	 * the meltdown.  HRT re-enable therefore still needs a hardware
	 * load test, but at the corrected rate.  Until then the MIC
	 * drain rides the tick: at CONFIG_HZ=1000 (Octoblimp's config)
	 * the tick-mode hrtimer expires every 1 ms, inside the MIC
	 * FIFO's 3.9 ms window; at HZ=100 it overran every tick and
	 * delivered exactly 3200 of 8000 frames/s.
	 */
	pr_warn("clocksource NOT registered (HRT saturates Android, see"
		" ctr_time.c); staying on jiffies\n");
	writel_relaxed(0, ctr_wdt + CTR_WDT_CONTROL);
	iounmap(ctr_wdt);
	ctr_wdt = NULL;
	/* clocksource_register_hz(&ctr_clocksource, rate); */

	return 0;
}
arch_initcall(ctr_time_init);

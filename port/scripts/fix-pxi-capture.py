#!/usr/bin/env python3
"""

fix-pxi-capture.py - export a manager-register write for the ARM9 capture

Adds ctr_pxi_mgr_write() and remembers the pxi_host in a global, so a
non-virtio driver (the LCD driver's ctr-diag kthread) can send the ARM9
capture-page address once over the unused manager register space.
Afterwards the ARM9 polls the page itself; no PXI traffic is involved.
ctr_cap_pxi_lock guards the global so remove() cannot free pxi_host under
an in-flight ctr_pxi_mgr_write().

Idempotent.
"""

import sys
import pathlib

MARK = "ctr_cap_pxi"

ANCHOR = "static int ctr_pxi_probe(struct platform_device *pdev)\n"

FUNC = '''/*
 * ARM9 capture: hand the ARM9 the physical address of a
 * shared capture page through a manager register.  This is the only PXI
 * message in the capture path; after it the ARM9 polls the page itself (see
 * ctr_lcd_fb.c and port/arm9linuxfw/capture.c).
 */
static struct pxi_host *ctr_cap_pxi;
static DEFINE_MUTEX(ctr_cap_pxi_lock);

int ctr_pxi_mgr_write(u32 reg, u32 val)
{
	struct pxi_host *pxi;
	int ret;

	mutex_lock(&ctr_cap_pxi_lock);
	pxi = ctr_cap_pxi;
	if (!pxi) {
		mutex_unlock(&ctr_cap_pxi_lock);
		return -ENODEV;
	}
	ret = vpxi_write_reg(pxi, 0, VPXI_REG_MANAGER(reg), val);
	mutex_unlock(&ctr_cap_pxi_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(ctr_pxi_mgr_write);

'''

OLD_PUBLISH = '''	err = pxi_init_virtio(pxi);
	if (err) {
		pr_err("failed to init virtio bridge (%d)", err);
		return err;
	}

	pr_info("discovered %d virtio devices", pxi->vpd_count);
	return 0;
}'''
NEW_PUBLISH = '''	err = pxi_init_virtio(pxi);
	if (err) {
		pr_err("failed to init virtio bridge (%d)", err);
		return err;
	}

	mutex_lock(&ctr_cap_pxi_lock);
	ctr_cap_pxi = pxi;
	mutex_unlock(&ctr_cap_pxi_lock);

	pr_info("discovered %d virtio devices", pxi->vpd_count);
	return 0;
}'''

# After fix-pxi-notify-defer.py (the normal apply-kernel-port.sh order),
# ctr_pxi_remove() already declares pxi; insert after that declaration so
# no statement precedes a declaration (-Wdeclaration-after-statement), and
# before disable_irq(sync_irq) while tx_irq/rx_irq are still enabled so an
# in-flight ctr_pxi_mgr_write() can drain.
OLD_REMOVE_DEFER = '''static int ctr_pxi_remove(struct platform_device *pdev)
{
	struct pxi_host *pxi = platform_get_drvdata(pdev);

'''
NEW_REMOVE_DEFER = '''static int ctr_pxi_remove(struct platform_device *pdev)
{
	struct pxi_host *pxi = platform_get_drvdata(pdev);

	mutex_lock(&ctr_cap_pxi_lock);
	ctr_cap_pxi = NULL;
	mutex_unlock(&ctr_cap_pxi_lock);

'''

OLD_REMOVE_PRISTINE = '''static int ctr_pxi_remove(struct platform_device *pdev)
{
	return -EINVAL;
}'''
NEW_REMOVE_PRISTINE = '''static int ctr_pxi_remove(struct platform_device *pdev)
{
	mutex_lock(&ctr_cap_pxi_lock);
	ctr_cap_pxi = NULL;
	mutex_unlock(&ctr_cap_pxi_lock);
	return -EINVAL;
}'''


def main():
    if len(sys.argv) < 2:
        print("usage: fix-pxi-capture.py <kernel-tree>", file=sys.stderr)
        return 2
    kd = pathlib.Path(sys.argv[1])
    p = kd / "drivers/platform/nintendo3ds/ctr_pxi.c"
    if not p.exists():
        print(f"error: {p} not found", file=sys.stderr)
        return 1

    with p.open("r", newline="") as f:
        s = f.read()

    if MARK in s:
        print("    ctr_pxi.c: manager-write capture hook already present")
        return 0

    old_remove, new_remove, what = ((OLD_REMOVE_DEFER, NEW_REMOVE_DEFER,
                                     "ctr_pxi_remove() (deferred-IRQ form)")
                                    if OLD_REMOVE_DEFER in s else
                                    (OLD_REMOVE_PRISTINE, NEW_REMOVE_PRISTINE,
                                     "ctr_pxi_remove() (pristine form)"))
    for old, what in ((ANCHOR, "ctr_pxi_probe() not found"),
                      (OLD_PUBLISH, "pxi_init_virtio() block not found"),
                      (old_remove, f"{what} not found")):
        if old not in s:
            print(f"error: ctr_pxi.c: {what}", file=sys.stderr)
            return 1

    # All anchors validated before writing.
    s = s.replace(ANCHOR, FUNC + ANCHOR, 1)
    s = s.replace(OLD_PUBLISH, NEW_PUBLISH, 1)
    s = s.replace(old_remove, new_remove, 1)

    p.write_text(s, newline="")
    assert "EXPORT_SYMBOL_GPL(ctr_pxi_mgr_write);" in s
    assert "static DEFINE_MUTEX(ctr_cap_pxi_lock);" in s
    assert "ctr_cap_pxi = pxi;" in s
    assert "ctr_cap_pxi = NULL;" in s
    print("    ctr_pxi.c: ctr_pxi_mgr_write() exported, host published after virtio init")
    return 0


if __name__ == "__main__":
    sys.exit(main())

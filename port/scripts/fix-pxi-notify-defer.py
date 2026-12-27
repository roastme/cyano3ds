#!/usr/bin/env python3
"""

fix-pxi-notify-defer.py - make the PXI virtio kick safe from atomic context

The virtio kick (blk_mq_run_work_fn -> virtqueue_notify -> vpxi_notify
-> pxi_txrx) can run under rcu_read_lock/atomic context, where pxi_txrx()
must not sleep. Busy-polling instead starves the system under load.

In atomic context, defer the kick to a workqueue; from process context,
do it directly. pxi_txrx() keeps its sleeping implementation.

Idempotent.
"""

import sys
import pathlib

MARK = "vpxi_notify_work"

OLD_NOTIFY = '''static bool vpxi_notify(struct virtqueue *vq)
{
	struct virtio_pxi_dev *vpd = to_vpxi_dev(vq->vdev);
	struct pxi_host *pxi = to_pxi_host(vpd);
	vpxi_write_reg(pxi, vpd->id, VPXI_REG_QUEUE_NOTIFY(vq->index), 1);
	return true;
}'''

NEW_NOTIFY = '''/*
 * The virtio kick path is reached from atomic context: the block layer calls
 * ->queue_rq under rcu_read_lock(), and virtio_queue_rq -> virtqueue_notify ->
 * vpxi_notify -> vpxi_write_reg -> pxi_txrx, which sleeps (mutex + wait_event
 * on the PXI FIFO).  Sleeping there is illegal.
 *
 * Busy-polling the FIFO instead is not a fix either: under heavy SD I/O the
 * ARM9 keeps the FIFO full and a long IRQ-off poll starves the whole system.
 *
 * So in atomic context the kick is deferred to a workqueue (process context,
 * where sleeping is allowed); otherwise it is done directly.
 */
static void vpxi_notify_work(struct work_struct *work)
{
	struct pxi_host *pxi = container_of(work, struct pxi_host, notify_work);
	struct virtio_pxi_dev *vpd = pxi->notify_vpd;

	if (vpd)
		vpxi_write_reg(pxi, vpd->id,
			       VPXI_REG_QUEUE_NOTIFY(pxi->notify_index), 1);
}

static bool vpxi_notify(struct virtqueue *vq)
{
	struct virtio_pxi_dev *vpd = to_vpxi_dev(vq->vdev);
	struct pxi_host *pxi = to_pxi_host(vpd);

	if (in_atomic() || irqs_disabled()) {
		pxi->notify_vpd = vpd;
		pxi->notify_index = vq->index;
		schedule_work(&pxi->notify_work);
		return true;
	}

	vpxi_write_reg(pxi, vpd->id, VPXI_REG_QUEUE_NOTIFY(vq->index), 1);
	return true;
}'''

OLD_STRUCT = "\tstruct work_struct irq_worker;\n"
NEW_STRUCT = ("\tstruct work_struct irq_worker;\n"
              "\t/* deferred virtio kick (see fix-pxi-notify-defer.py) */\n"
              "\tstruct work_struct notify_work;\n"
              "\tstruct virtio_pxi_dev *notify_vpd;\n"
              "\tunsigned notify_index;\n")

OLD_INIT = "\tmutex_init(&pxi->fifo_lock);\n"
NEW_INIT = ("\tmutex_init(&pxi->fifo_lock);\n"
            "\tINIT_WORK(&pxi->notify_work, vpxi_notify_work);\n")

# pxi_initialize_host() is defined *before* vpxi_notify_work(), so forward
# declare it (otherwise INIT_WORK() gets an implicit declaration).
OLD_FWD = "static void pxi_initialize_host(struct pxi_host *pxi)\n{\n"
NEW_FWD = ("static void vpxi_notify_work(struct work_struct *work);\n\n"
           + OLD_FWD)

OLD_REMOVE = '''static int ctr_pxi_remove(struct platform_device *pdev)
{
	return -EINVAL;
}'''
NEW_REMOVE = '''static int ctr_pxi_remove(struct platform_device *pdev)
{
	struct pxi_host *pxi = platform_get_drvdata(pdev);

	disable_irq(pxi->sync_irq);
	cancel_work_sync(&pxi->notify_work);
	cancel_work_sync(&pxi->irq_worker);
	disable_irq(pxi->tx_irq);
	disable_irq(pxi->rx_irq);
	return 0;
}'''


def fail(msg):
    print(f"error: {msg}", file=sys.stderr)
    return 1


def main():
    if len(sys.argv) < 2:
        print("usage: fix-pxi-notify-defer.py <kernel-tree>", file=sys.stderr)
        return 2
    kd = pathlib.Path(sys.argv[1])

    c = kd / "drivers/platform/nintendo3ds/ctr_pxi.c"
    h = kd / "drivers/platform/nintendo3ds/ctr_pxi.h"
    for p in (c, h):
        if not p.exists():
            return fail(f"{p} not found")

    src = c.read_text()
    hsrc = h.read_text()

    # Both files must be fully patched, or neither: a half-patched tree
    # fails to build and used to be reported as already done.
    if MARK in src or "notify_work" in hsrc:
        if MARK in src and "notify_work" in hsrc:
            print("    ctr_pxi.c: virtio kick already deferred from atomic context")
            return 0
        return fail("ctr_pxi.{c,h}: half-patched (notify_work present in only one file)")

    anchors_c = ((OLD_NOTIFY, "vpxi_notify() is not the pristine version"),
                 (OLD_INIT, "mutex_init(&pxi->fifo_lock) not found"),
                 (OLD_FWD, "pxi_initialize_host() not found"),
                 (OLD_REMOVE, "ctr_pxi_remove() is not the pristine version"))
    for old, what in anchors_c:
        if old not in src:
            return fail(f"ctr_pxi.c: {what}")
    if OLD_STRUCT not in hsrc:
        return fail("ctr_pxi.h: 'struct work_struct irq_worker;' not found")

    # All anchors validated in both files before writing either one.
    src = src.replace(OLD_NOTIFY, NEW_NOTIFY, 1)
    src = src.replace(OLD_INIT, NEW_INIT, 1)
    src = src.replace(OLD_FWD, NEW_FWD, 1)
    src = src.replace(OLD_REMOVE, NEW_REMOVE, 1)
    hsrc = hsrc.replace(OLD_STRUCT, NEW_STRUCT, 1)
    c.write_text(src)
    h.write_text(hsrc)

    print("    ctr_pxi.c: vpxi_notify() defers the kick when in atomic context")
    print("    ctr_pxi.h: notify_work / notify_vpd / notify_index added")
    print("    ctr_pxi.c: pxi_txrx() keeps its (sleeping) original version")
    return 0


if __name__ == "__main__":
    sys.exit(main())

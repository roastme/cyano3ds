#!/usr/bin/env python3
"""Behavioural check of the extracted ctr_time cleanup and oops-summary helpers.

Runs fix-ctr-time-cleanup.py against a synthetic kernel tree that still has
the old Kconfig/Makefile/file entries, and add-oops-summary.py against a
synthetic arch/arm/kernel/traps.c + arch/arm/mm/fault.c tree, checking both
the patch and idempotence of a second run.
"""
import pathlib
import subprocess
import tempfile

from t3ds import *

apply = read(SCRIPTS / "apply-kernel-port.sh")
check("fix-ctr-time-cleanup.py" in apply and "add-oops-summary.py" in apply,
      "apply-kernel-port.sh does not call the extracted helper scripts")


def run(script, root):
    r = subprocess.run(["python3", str(SCRIPTS / script), str(root)],
                       capture_output=True, text=True)
    check(r.returncode == 0, f"{script} failed: {r.stderr[:400]}")
    return r


# fix-ctr-time-cleanup.py: remove only the CTR_TIME entries, idempotently.
with tempfile.TemporaryDirectory() as td:
    root = pathlib.Path(td)
    rdir = root / "drivers" / "platform" / "nintendo3ds"
    rdir.mkdir(parents=True)
    kc = rdir / "Kconfig"
    kc.write_text(
        'config CTR_FOO\n\tbool "x"\n\nconfig CTR_TIME\n\ttristate "t"\n'
        '\tdefault y\n\thelp\n\t  body text\n\nendif\n')
    mk = rdir / "Makefile"
    mk.write_text("obj-$(CONFIG_CTR_TIME)\t+= ctr_time.o\nobj-y += ctr_cam.o\n")
    (rdir / "ctr_time.c").write_text("// dead\n")
    run("fix-ctr-time-cleanup.py", root)
    check("CTR_TIME" not in kc.read_text() and
          "CTR_FOO" in kc.read_text() and
          kc.read_text().rstrip().endswith("endif"),
          "ctr_time cleanup did not remove only the CTR_TIME block")
    check("ctr_time" not in mk.read_text(),
          "ctr_time cleanup did not remove the Makefile entry")
    check(not (rdir / "ctr_time.c").exists(),
          "ctr_time cleanup did not remove the installed file")
    snap = {p.relative_to(root): p.read_text()
            for p in root.rglob("*") if p.is_file()}
    run("fix-ctr-time-cleanup.py", root)
    check({p.relative_to(root): p.read_text()
           for p in root.rglob("*") if p.is_file()} == snap,
          "fix-ctr-time-cleanup.py is not idempotent")

# add-oops-summary.py: OOPS-SUM in traps.c + 3ds-far in fault.c, idempotently.
with tempfile.TemporaryDirectory() as td:
    root = pathlib.Path(td)
    tr = root / "arch" / "arm" / "kernel" / "traps.c"
    tr.parent.mkdir(parents=True)
    tr.write_text(
        "void oops_end(unsigned long flags, struct pt_regs *regs, int noprint)\n"
        "{\n"
        "\tif (in_interrupt())\n"
        "\t\tpanic(\"Fatal exception in interrupt\");\n"
        "\tif (noprint)\n"
        "\t\tpanic(\"Fatal exception\");\n"
        "}\n")
    fa = root / "arch" / "arm" / "mm" / "fault.c"
    fa.parent.mkdir(parents=True)
    fa.write_text(
        "static void __do_kernel_fault(struct mm_struct *mm,\n"
        "\t\t\t     unsigned long addr, unsigned int fsr,\n"
        "\t\t\t     struct pt_regs *regs)\n"
        "{\n"
        "\tif (fixup_exception(regs))\n"
        "\t\treturn;\n"
        "\tdie(\"Oops\", regs, fsr);\n"
        "}\n")
    run("add-oops-summary.py", root)
    check("OOPS-SUM" in tr.read_text() and
          tr.read_text().count('panic("Fatal exception in interrupt");') == 1,
          "add-oops-summary.py did not add OOPS-SUM once to traps.c")
    check("3ds-far" in fa.read_text() and
          "current->thread.address = addr;" in fa.read_text() and
          "current->thread.error_code = fsr;" in fa.read_text(),
          "add-oops-summary.py did not add 3ds-far to fault.c")
    snap = {p.relative_to(root): p.read_text()
            for p in root.rglob("*") if p.is_file()}
    run("add-oops-summary.py", root)
    check({p.relative_to(root): p.read_text()
           for p in root.rglob("*") if p.is_file()} == snap,
          "add-oops-summary.py is not idempotent")

done()

#!/usr/bin/env python3
"""Behavioural check of the apply script's ctr_time cleanup snippet.

Runs the embedded python cleanup block from apply-kernel-port.sh against a
throw-away kernel tree that still has the old Kconfig/Makefile/file entries,
and checks that only the CTR_TIME entries are removed.
"""
import pathlib
import subprocess
import tempfile

from t3ds import *

apply = read(SCRIPTS / "apply-kernel-port.sh")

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

#!/usr/bin/env python3
"""I2C: fix-i2c-ack.py patches the linux-3ds driver.

The test runs the patcher against a throwaway tree built from its own
pre-patch fragments and verifies the resulting ctr_i2c.c and idempotency.
"""
import importlib.util
import tempfile
from t3ds import *

fix = SCRIPTS / "fix-i2c-ack.py"
check(fix.is_file(), "scripts/fix-i2c-ack.py missing")

if fix.is_file():
    spec = importlib.util.spec_from_file_location("fix_i2c_ack", fix)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)

    # Pre-patch file, assembled from the script's own OLD_* fragments.
    original = (mod.OLD_SELECT + mod.OLD_WRITE + mod.OLD_FUNC +
                "\nstatic int unused;\n" + mod.OLD_XFER)
    with tempfile.TemporaryDirectory() as td:
        kd = pathlib.Path(td)
        (kd / "drivers/platform/nintendo3ds").mkdir(parents=True)
        src = kd / "drivers/platform/nintendo3ds/ctr_i2c.c"
        src.write_text(original)
        for _ in range(2):
            r = run(["python3", str(fix), str(kd)])
            check(r.returncode == 0, "fix-i2c-ack.py failed: " + r.stderr.strip())
        patched = read(src)
        for probe in ("ctr_i2c_abort", "I2C_CNT_ERRACK", "I2C_CNT_PAUSE",
                      "I2C_CNT_LAST", "I2C_FUNC_SMBUS_EMUL", "-ENXIO"):
            check(probe in patched, f"patched ctr_i2c.c does not mention {probe}")
        check(patched.count("static int ctr_i2c_abort") == 1,
              "ctr_i2c_abort was duplicated (not idempotent)")
        check(mod.OLD_SELECT not in patched and mod.OLD_FUNC not in patched,
              "the pre-patch code is still in ctr_i2c.c")

done()

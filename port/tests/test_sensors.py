#!/usr/bin/env python3
"""Idempotence of the kernel-tree gyro installer.

Runs add-ctr-gyro.py twice against a throw-away kernel tree and checks the
resulting driver, Kconfig, Makefile and DTS files.
"""
import pathlib
import tempfile
from t3ds import *

# --- idempotence of the kernel-tree installer ---
with tempfile.TemporaryDirectory() as td:
    kd = pathlib.Path(td)
    (kd / "drivers/platform/nintendo3ds").mkdir(parents=True)
    (kd / "arch/arm/boot/dts").mkdir(parents=True)
    (kd / "Makefile").write_text("# fake kernel\n")
    (kd / "drivers/platform/nintendo3ds/Kconfig").write_text(
        "if NINTENDO3DS\n\nendif\n")
    (kd / "drivers/platform/nintendo3ds/Makefile").write_text("")
    (kd / "arch/arm/boot/dts/nintendo3ds.dtsi").write_text(
        "&i2c3 {\n\textrapad@2a { };\n};\n")
    for dts in ("nintendo3ds_ktr.dts", "nintendo3ds_ctr.dts"):
        (kd / "arch/arm/boot/dts" / dts).write_text(
            "&i2c3 {\n\textrapad@2a { };\n};\n")
    for _ in range(2):
        r = run(["python3", str(SCRIPTS / "add-ctr-gyro.py"), str(kd)])
        check(r.returncode == 0, "add-ctr-gyro.py failed: " + r.stderr.strip())
    check((kd / "drivers/platform/nintendo3ds/ctr_gyro.c").is_file(),
          "add-ctr-gyro.py did not install ctr_gyro.c")
    kc = read(kd / "drivers/platform/nintendo3ds/Kconfig")
    check(kc.count("config CTR_GYRO") == 1, "CTR_GYRO Kconfig entry was duplicated")
    mk = read(kd / "drivers/platform/nintendo3ds/Makefile")
    check(mk.count("ctr_gyro.o") == 1, "ctr_gyro.o Makefile line was duplicated")
    dtsi = read(kd / "arch/arm/boot/dts/nintendo3ds.dtsi")
    check(dtsi.count("gyro@") == 0, "gyro node was left in the shared dtsi")
    ktr = read(kd / "arch/arm/boot/dts/nintendo3ds_ktr.dts")
    ctr = read(kd / "arch/arm/boot/dts/nintendo3ds_ctr.dts")
    check(ktr.count("gyro@69") == 1, "ktr.dts gyro@69 node was not added exactly once")
    check(ctr.count("gyro@68") == 1, "ctr.dts gyro@68 node was not added exactly once")

done()

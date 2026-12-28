#!/usr/bin/env python3
"""
add-ctr-gyro.py - install the 3DS gyroscope driver (all models).

The gyroscope is on I2C bus 2 (0x10148000, the IR/gyro bus).  The Old
3DS/2DS has an InvenSense ITG-3200/ITG-3270 at 0x68; the New 3DS XL has an
ITG-1010 at 0x69 or 0x68 (AD0 strap); the small New 3DS has an ST L3GD20H
at 0x6B.  The driver probes every address, so one DT node per board is
enough.  The mainline itg3200 driver is not used: it has no enable or
zero-rate-offset attributes, so this installs
drivers/platform/nintendo3ds/ctr_gyro.c, wires it into Kconfig/Makefile and
adds the DT nodes under &i2c3 (0x68 on CTR, 0x69 on KTR).

Idempotent: running it twice changes nothing.

Usage: add-ctr-gyro.py [kernel-tree]

Kernel tree: pass as arg 1, or set $KERNEL_TREE / $KD, or run from the tree root (CWD).
"""

import os
import pathlib
import sys

def kernel_tree() -> pathlib.Path:
    if len(sys.argv) > 1:
        return pathlib.Path(sys.argv[1])
    for var in ('KERNEL_TREE', 'KD'):
        if os.environ.get(var):
            return pathlib.Path(os.environ[var])
    return pathlib.Path.cwd()



PORT = pathlib.Path(__file__).resolve().parent.parent      # <repo>/port
DRV = PORT / "kernel/drivers/platform/nintendo3ds/ctr_gyro.c"
KD = kernel_tree()

KCONFIG_ENTRY = """
config CTR_GYRO
	tristate "Nintendo 3DS gyroscope (ITG-3200/ITG-1010/L3GD20H)"
	depends on CTR_I2C
	depends on IIO
	default y
	help
	  The gyroscope on I2C bus 2 (0x10148000, the IR/gyro bus): the
	  Old 3DS/2DS uses an InvenSense ITG-3200/ITG-3270 at 0x68, the
	  New 3DS XL an ITG-1010 at 0x69 or 0x68 (AD0 strap), and the
	  small New 3DS an ST L3GD20H at 0x6B.  The driver probes all
	  three addresses and identifies the part.  (The mainline itg3200
	  driver has no enable or calibbias attributes, so it is not used.)
	  Exposes the three axes as an IIO angular velocity device
	  (in_anglvel_{x,y,z}_raw, in_anglvel_scale, in_anglvel_en,
	  in_anglvel_{x,y,z}_calibbias), which the Android sensors HAL polls.

"""

DTS_NODE = """
/* New 3DS gyroscope: InvenSense ITG-1010 on I2C bus 2 (0x10148000).
 * 7-bit address 0x69 (GBATEK "2:D2h", AD0 high) or 0x68 ("2:D0h");
 * ctr_gyro.c probes the other one when this one does not answer.
 */
&i2c3 {
	gyro@69 {
		compatible = "nintendo,3ds-gyro";
		reg = <0x69>;
	};
};
"""

DTS_NODE_OLD = """
/* Old 3DS gyroscope: InvenSense ITG-3200/ITG-3270 on I2C bus 2
 * (0x10148000) at 7-bit address 0x68.  ctr_gyro.c identifies the part;
 * the mainline itg3200 driver is not used because the Android HAL needs
 * in_anglvel_en and in_anglvel_*_calibbias, which it does not provide.
 */
&i2c3 {
	gyro@68 {
		compatible = "nintendo,3ds-gyro";
		reg = <0x68>;
	};
};
"""

# What the tree carried before the Old 3DS node existed.  Replace it rather
# than leave two drivers claiming 0x68.
DTS_ITG3200 = """
&i2c3 {
	itg3200: gyroscope@68 {
		compatible = "invensense,itg3200";
		reg = <0x68>;
	};
};
"""


def main():
    if not (KD / "Makefile").is_file():
        sys.exit(f"add-ctr-gyro: no kernel tree at {KD}")
    if not DRV.is_file():
        sys.exit(f"add-ctr-gyro: {DRV} missing")

    dst = KD / "drivers/platform/nintendo3ds/ctr_gyro.c"
    dst.write_bytes(DRV.read_bytes())
    print("    drivers/platform/nintendo3ds/ctr_gyro.c installed")

    kc = KD / "drivers/platform/nintendo3ds/Kconfig"
    s = kc.read_text()
    if "CTR_GYRO" not in s:
        i = s.rindex("\nendif")
        kc.write_text(s[:i] + KCONFIG_ENTRY + s[i:])
        print("    drivers/platform/nintendo3ds/Kconfig: added CTR_GYRO")
    else:
        print("    drivers/platform/nintendo3ds/Kconfig: CTR_GYRO already present")

    mk = KD / "drivers/platform/nintendo3ds/Makefile"
    s = mk.read_text()
    if "CTR_GYRO" not in s:
        s += "obj-$(CONFIG_CTR_GYRO)\t+= ctr_gyro.o\n"
        mk.write_text(s)
        print("    drivers/platform/nintendo3ds/Makefile: added ctr_gyro.o")
    else:
        print("    drivers/platform/nintendo3ds/Makefile: ctr_gyro.o already listed")

    # The gyro node moved from the shared dtsi to each board's .dts: both
    # boards use the same address for different parts, and two nodes on one
    # bus would make the second driver probe fail with -EBUSY.
    dtsi = KD / "arch/arm/boot/dts/nintendo3ds.dtsi"
    s = dtsi.read_text()
    if DTS_NODE in s:
        dtsi.write_text(s.replace(DTS_NODE, "", 1))
        print("    dtsi: shared gyro@69 node removed (moved per board)")
    else:
        print("    dtsi: no shared gyro node")

    ktr = KD / "arch/arm/boot/dts/nintendo3ds_ktr.dts"
    s = ktr.read_text()
    if "gyro@69" not in s:
        ktr.write_text(s + DTS_NODE)
        print("    ktr.dts: &i2c3 gyro@69 (ITG-1010/L3GD20H) added")
    else:
        print("    ktr.dts: gyro@69 already present")

    ctr = KD / "arch/arm/boot/dts/nintendo3ds_ctr.dts"
    s = ctr.read_text()
    if "gyro@68" in s and "nintendo,3ds-gyro" in s:
        print("    ctr.dts: gyro@68 already present")
    elif DTS_ITG3200 in s:
        ctr.write_text(s.replace(DTS_ITG3200, DTS_NODE_OLD, 1))
        print("    ctr.dts: itg3200 node -> gyro@68 (ctr_gyro.c)")
    else:
        if "&i2c3" not in s:
            sys.exit("add-ctr-gyro: nintendo3ds_ctr.dts has no &i2c3 label")
        ctr.write_text(s + DTS_NODE_OLD)
        print("    ctr.dts: &i2c3 gyro@68 (ITG-3200) added")


if __name__ == "__main__":
    main()

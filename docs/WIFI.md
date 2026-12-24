# Wi-Fi on the Nintendo 3DS (Atheros AR6014G on SDIO)

Wi-Fi works in Android (CM7.2): the console joins open and WPA/WPA2-Personal
networks, gets a DHCP lease and hands it to Android. Long-term link
stability on real hardware is not yet fully verified (one hardware run lost
the link ~2 s after association, before DHCP finished — see §7 for the scan
behaviour that addresses this).

**TL;DR.** The chip is an Atheros **AR6014G** (AR6002/"hw2" family) on its
own SDIO host. No mainline or generic firmware works on it: the driver is
the resurrected pre-mainline staging AR6K, and at every power-up it uploads
**Nintendo's own NWM firmware blocks** (carved from your console — see
[BUILD.md](BUILD.md#4-firmware-blobs-for-wi-fi-required-by-step-6)) into the
chip's RAM over BMI. Almost everything about the chip is undocumented
upstream, so the rest of this document is the record of how it is powered,
driven and fed its firmware, and how to debug it when it does not come up.

## 1. The hardware

* The 3DS Wi-Fi is an **Atheros AR6014G** (DWM-W028 daughterboard on the
  Old3DS; soldered to the mainboard on the New3DS/New2DS).  It is **not** a
  Broadcom part, and it is **not** the ARM9/ARM11 "DS-mode" Wi-Fi.
* It is an **SDIO** card on its own SD host controller at **0x10122000**
  (the `nwm:` node in `nintendo3ds.dtsi`, driven by
  `drivers/platform/nintendo3ds/ctr_sdhc.c`).
* GBATEK (*DSi Atheros Wifi*) classifies AR6014 with the AR6002/AR6013 as the
  **"hw2" family** (the AR6003 is "hw4"):

  | | AR6002 | AR6003 | AR6004 | AR6013 | **AR6014** |
  |---|---|---|---|---|---|
  | hw name | hw2 | hw4 | hw6 | hw2 | **hw2** |
  | ROM ID hex | 20000188 | ? | ? | 23000024 | **2300006f** |
  | RAM base | 100000 | 140000 | – | 120000 | **120000** |
  | RAM host-interest | 500400 | 540600 | 400600 | 520000 | **520000** |
  | RAM start of free | 502400 | – | – | 524c00 | **524c00** |
  | BMI_DONE entry | 915000 | – | – | 927000 | **927000** |
  | module crystal | – | 26 MHz | 40 MHz | – | **40 MHz** |

* On the SDIO bus the chip reports **`vendor=0x0271 device=0x0201`**
  (GBATEK's AR6013/AR6014 MANFID `0x02010271`), and BMI identifies the target
  as **`ver=0x2300006f type=0x2`** — the AR6002/"hw2" family.
* **Power/reset**: **GPIO4 bit 0 at 0x10147028** is "WiFi enable" (GBATEK:
  `0 = Reset, need re-upload wifi firmware, 1 = On`).  The bootloader leaves
  it low, so the chip is dark and the SDIO bus enumerates nothing until the
  driver asserts it.  GPIO4 is a direction-less output-only port; `bgpio`'s
  `bgpio_simple_dir_out` handles it, so the ordinary gpiolib consumer API
  works.

## 2. The driver: the pre-mainline staging AR6K ("ath6k_legacy")

Mainline `ath6kl` knows AR6003/AR6004 only; the AR6002 "hw2" family — which
is what the AR6014 *is* — was supported solely by the old **staging** ath6kl
("AR6K") codebase that was removed from the kernel around 3.2.

This port uses the staging driver as resurrected and cfg80211/WEXT-ported by
the Octoblimp/Android3DS project.  `port/scripts/fix-wifi-octoblimp.py`
(called by `apply-kernel-port.sh`) installs it:

* `drivers/staging/ath6k_legacy/` — the driver (`CONFIG_ATH6K_LEGACY`, built
  into `zImage`). It is **not** vendored in this repository. The script
  fetches Octoblimp's `patches/linux.diff` at the commit pinned as `OCTO_SHA`,
  extracts the `ath6k_legacy` files from it, and applies
  `port/kernel/patches/ath6k_legacy-cyano3ds.patch` (Cyano3DS's changes:
  cfg80211 and HIF fixes, keep-power suspend, calibration). Needs network
  access to github.com during `apply-kernel-port.sh`. To change the driver,
  edit the patch: extract the base the same way, edit a copy, and regenerate
  the patch with `diff -ruN a b` so the paths are `a/...` and `b/...`;
* `port/kernel/drivers/platform/nintendo3ds/ctr_sdhc.{c,h}` — Octoblimp's SDIO
  host changes (AR6002 PIO edge fix, unconditional 3 ms SDIO IRQ timer
  fallback, `wifi_recover` sysfs) *plus* the Wi-Fi power handling: it requests
  the `wifi-enable` GPIO,
  toggles reset (100 ms low, 50 ms settle before SDIO) and powers the chip
  back up for a recovery;
* the canonical `nwm` node in `nintendo3ds.dtsi`, including
  `wifi-enable-gpios = <&gpio4 0 GPIO_ACTIVE_HIGH>`.

Two build gotchas that this script enforces:

* **Mainline `ath6kl` must stay disabled** (`build-kernel.sh`): both drivers
  claim the same SDIO ids and the `wlan%d` interface.
* The `nwm` node must keep its **`reg`** property.  Without it
  `devm_platform_ioremap_resource()` fails and the probe never reaches the
  GPIO — the symptom is a dead bus, not an obvious error.

The driver is built in (it probes before any rootfs exists, so
`FW_LOADER_USER_HELPER` is off and the firmware must be inside the
initramfs) and boots the AR6014 directly from **Nintendo's own NWM blobs** at
`ath6k/AR6002/nwm/` instead of SDK `.z77` images.  Defaults: `fwmode = 1`
(STA), `wlaninitmode = WLAN_INIT_MODE_DRV`.

## 3. The firmware: Nintendo's NWM module

The AR6014 (like every AR60xx) runs **Xtensa firmware that must be uploaded
into its RAM at every power-up**; the on-chip ROM is only a BMI loader.  That
firmware is **Nintendo's**, shipped inside the console's **NWM** module
(`3ds:\title\00040130\00002d02\content\000000vv.app` in normal mode; safe-mode
variants `00002d03`/`20002d03` exist as well).  GBATEK (*3DS Files - Module
NWM*) describes its layout: a database, a `Stub` block, and three "Main"
Xtensa images (Type1 = internet, Type4 = AP mode, Type5 =
MacFilter/GameId), plus ARM11 code that uploads them.

The **generic AR6002** firmware in old `linux-firmware`
(`ath6k/AR6002/{athwlan.bin.z77,data.patch.hw2_0.bin,eeprom.bin}`) is **not**
a substitute: the AR6014 ROM has a different function table / litbase, so the
generic image cannot run on it.

**Use the Type4 Main image.**  GBATEK warns that newer *Type1* firmware
revisions hang, and Type4 is what serves normal internet access; the block
sizes it lists (`1B1Bh`) match the newest Type1 in current NWM titles.
`mkinitramfs.sh` therefore installs `main_type4.bin` as the driver's Main
image (and keeps `main_type1.bin` alongside for A/B runs when present).

### Getting it

The port has no NAND driver, so the console itself cannot read the module.
The step-by-step dump/carve/copy procedure lives in
[BUILD.md step 4](BUILD.md#4-firmware-blobs-for-wi-fi-required-by-step-6)
(and [port/gm9/README.md](../port/gm9/README.md) for the GodMode9 side).
In short: dump the NWM `.code` with GodMode9, carve the six Xtensa blocks
with `port/scripts/nwm-extract.py`, and install `stub_data.bin`,
`stub_code.bin`, `main_type4.bin` (not Type1 — newer revisions hang,
above) and `database.bin` under `firmware/ath6k/AR6002/nwm/` (or point
`NWM_DIR` there). Cyano3DS ships none of this: it is Nintendo firmware,
dumped from your own console.

## 4. How the AR6014 boots: memory map and upload order

The four NWM blocks correspond to the AR6002 SDK's own files, confirmed by
byte comparison with the generic AR6002 set in `linux-firmware`, and the
upload sequence/addresses were recovered from Nintendo's ARM11 downloader
(Thumb-2 disassembly of the literal pool at `.code` offset 0x2b9d0):

| NWM block | AR6002 SDK file | AR6014 destination | transfer |
|---|---|---|---|
| `stub_data`  | `eeprom.data` | 0x00524c00 | raw `BMI_WRITE_MEMORY` |
| `stub_code`  | `eeprom.bin`  | 0x00527000 | raw, then `BMI_EXECUTE` 0x00927000 |
| `main_type4` | `athwlan.bin.z77` | 0x00524c00 | `BMI_LZ_DATA` (compressed) |
| `database`   | `data.patch.hw2_0.bin` | 0x0053fe18 | raw, `hi_dset_list_head = 0x0053fe18` |

Only the Main descriptor is flagged compressed; the ROM's own LZ
decompressor handles Nintendo's bytes, so the host streams them unchanged.
The execute address `0x00927000` is `stub.code.dst + 0x400000`, which is
GBATEK's AR6014 "BMI_DONE entry".

The **host-interest struct is at `0x00520000`**.  `host_interest_s` is only
`0x100` bytes, and three independent sources agree:

* **GBATEK** (*Host Interest Area in RAM* + the AR60xx chip table): AR6013/AR6014
  RAM Host Interest = `520000h` (AR6002 = `500400h`, AR6003 = `540600h`).
* **3dbrew FIRM**: the Atheros config struct copied to ARM11 memory has
  "Atheros RAM Vars/Host Interest address" = **0x520000 on 3DS** (RAM base
  0x520000, size 0x20000).
* **DSi AR6013 firmware header**: `Part 2 RAM vars/base/size = (00520000h,
  00520000h, 00020000h)`.

(Values near `0x520400` found by scanning the NWM blocks are coincidences:
the Main blocks are LZ-compressed payloads, not raw Xtensa images.)

The AR6002-family bring-up differs from AR6003 in ways that matter:
sleep-clocks disabled, `CPU_CLOCK_STANDARD` at **40/44 MHz** (not 80/88),
`LPO_CAL_ENABLE` gated on `hi_ext_clk_detected`, **no** analog-PLL write, and
the AR6002 SDK leaves board data to the eeprom stub (the host must **not**
claim `hi_board_data`).

## 5. Board data and MAC

The Wi-Fi **calibration and MAC are not in NWM** and not in the config
savegame (that only holds the three saved AP profiles,
`BlkID 0x00080000..2`).  They live in the Wi-Fi module's **I2C EEPROM**
(`300h` bytes used, DSi board-data format), which the boot stub reads itself
before the Main image runs.  Consequences when bring-up fails:

* a non-zero return from the stub's `BMI_EXECUTE`, or `hi_board_data = 0x0`
  in the pre-upload dump, means the target really cannot read its EEPROM;
* the fallback is to supply a board-data blob built from a dumped module
  EEPROM (or a synthetic MAC, for association tests only).

## 6. Android side

The driver is built into the kernel, so CM7's stock
`libhardware_legacy` Wi-Fi HAL would fail its `insmod wlan.ko` and show
"Failed to load Wi-Fi driver".  `port/scripts/fix-cm7-wifi.py` teaches the
HAL to treat an existing `wlan0` as "driver loaded" (no insmod/rmmod), and
`CFG80211_WEXT` gives the CM7 `wpa_supplicant_6` "wext" backend its API.
The supplicant and `dhcpcd` configs ship with the device tree
(`port/userland/device/nintendo3ds/wifi/`).

## 7. Behaviour worth knowing

* **SDIO IRQ fallback timer.**  The 3 ms `ctr_sdhc_sdio_poll()` timer calls
  `mmc_signal_sdio_irq(host->mmc)` unconditionally on every tick while
  `host->sdio_irq_on` is set (and reschedules itself); this is the
  hardware-proven path from the original AR6014 bring-up.  Gating that call on
  `SDHC_CARD_IRQ_STAT & SDHC_SDIO_STAT_IOIRQ` (commit `c8e6715`) was tried and
  reverted: on 3DS hardware the bit did not latch for WMI scan-complete
  events, so AR6K never drained them, scans hit the 20 s watchdog and the WMI
  Control Endpoint filled up (`WMI Control Endpoint is FULL!!!`, dropped
  control packets, `wpa_supplicant: Scan timeout`).  The card-IRQ handler
  `ctr_sdhc_sdio_irq()` and the `enable_sdio_irq()` re-arm check are unchanged.
* **Key format.**  The AR6014 firmware accepts several `WMI_ADD_CIPHER_KEY`
  layouts but only one keeps the link: the 45-byte form with PTK usage 0 and
  GTK usage 1, which is what the DSi library dsiwifi sends.  The others
  associate and then lose the AP about 1.5 s after the keys go in.  The driver
  uses the working form (`n3ds_keyvar=2`); `n3ds_keyvar=-1` cycles through
  the formats, one per association, for debugging.
* **DHCP hand-off.**  `/bin/dhcpcd_wlan0.sh` publishes the lease to Android
  (`dhcp.wlan0.*`) from dhcpcd's own DHCPACK file
  (`/data/misc/dhcp/dhcpcd-wlan0.lease`), not from the interface: the default
  route appears a second before dhcpcd writes the lease, so the interface
  alone gives `mask=0.0.0.0` and no DNS.  A stale lease restored with `/data`
  is deleted before dhcpcd starts, and the script falls back to the interface
  (netmask from the subnet route) after 10 s.  After the hand-off it pings the
  gateway and logs `N3DS-DHCP: traffic check: ...`.  `port/tests/test_wifi.py`
  runs it against a stub dhcpcd.
* **Sleep.**  The chip stays powered through lid sleep (`MMC_PM_KEEP_POWER`;
  the HIF suspend/resume do nothing, and 3ds-sdhc restores its clock, bus
  width and SDIO poll on resume).  Cutting its power makes the SDIO reset time
  out (`AR6002 SDHC request timeout`, `Failed to reset target`), and every
  later scan fails with `Wmi not ready`.
* **Scans while associated are skipped.**  The firmware leaves the AP's
  channel to walk a scan list; with CM7 the framework asks for a scan in the
  same second the 4-way handshake completes, and the target tears the link
  down (`NWM disconnect reason=3`) about 2 s after the keys.  The WEXT
  `SIOCSIWSCAN` handler returns success without touching the radio while
  `arConnected`, so the firmware's BSS table (what `SIOCGIWSCAN` serves)
  keeps the AP and DHCP completes.  `ar6014_scan_connected=1` on the kernel
  command line (or in `/sys/module/*/parameters/`) restores the old
  scan-anywhere behaviour for an A/B run.
* **Scan results** are reported with `GFP_ATOMIC`, because they are delivered
  under the node-table lock.

## 8. Debugging

The initramfs boot log contains a `--- wifi (SDIO Atheros AR6014G) ---` block
(`/sys/class/mmc_host`, `/sys/bus/sdio/devices/*` vendor/device/class, the
matching dmesg lines, and which NWM files were found).  On a failed bring-up
the useful evidence is:

* `request firmware failed ath6k/AR6002/nwm/stub_data.bin` — the initramfs has
  no NWM firmware; the four blobs must be in `firmware/ath6k/AR6002/nwm/` (or
  `NWM_DIR`) when `mkinitramfs.sh` runs;
* `wifi-enable` GPIO / reset lines from `3ds-sdhc` — did the chip power up at
  all;
* `new SDIO card` + target info — did BMI answer;
* how far the upload sequence gets (`BMI_EXECUTE` return, `BMI_LZ_DATA`,
  `BMI_DONE`) and whether HTC/WMI ever becomes ready;
* the `hi_*` fields (host-interest base, `hi_app_host_interest`,
  `hi_board_data`, `hi_refclk_hz`) — the struct must be written at
  `0x00520000`; writes at any 0x400-shifted address land in the firmware's
  data area and break exactly the steps between "upload finished" and "HTC
  ready";
* `cfg80211: regulatory.db` load errors — harmless here (no userhelper), the
  chip is single-domain 2.4 GHz anyway.

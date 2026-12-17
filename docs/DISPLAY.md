# The Nintendo 3DS display

**TL;DR.** The 3DS panels are wired portrait: the framebuffer the LCD scans
is 240 px per scanline even though the visible bottom screen is 320×240
landscape. So `ctr_lcd_fb` shows Android a normal 320×240 RGB565 fbdev and
rotates each finished frame 90° on the way to the panel. The driver keeps
the bootloader's panel timing and scanout format (24bpp BGR, stride 720)
and writes only the two framebuffer addresses and the flip bit — rewriting
the format or timing registers garbles the panel.

First-read path: this summary, then §1 Orientation, §3 The mapping, §4
(trust the table) and §5. §2 is the evidence trail and can be skipped until
something looks wrong; §6 is the hardware test; §7 covers backlight.

Sources: 3dbrew/libctru, and the readable drivers (`firm_linux_loader`, `libctru`).

## 1. Orientation

**The 3DS LCD panels are wired portrait, so the framebuffer the LCD controller
scans is portrait even though the visible screen is landscape. Any image written
row-major by the CPU must be rotated 90° in memory to appear upright.**

Bottom screen: panel 320x240 (landscape, normal holding),
framebuffer **240x320**.
Top screen: panel 400x240 per eye, framebuffer **240x400**.

## 2. Reference: the evidence for the portrait layout

Five independent sources agree that the scanout buffer is portrait
(240 px/line). This section records them so the conclusion in §1 does not
have to be re-derived.

### 2.1 libctru (the canonical 3DS homebrew library)

`libctru/include/3ds/services/gspgpu.h`:

```c
#define GSP_SCREEN_WIDTH         240 ///< Width of the top/bottom screens.
#define GSP_SCREEN_HEIGHT_TOP    400 ///< Height of the top screen.
#define GSP_SCREEN_HEIGHT_TOP_2X 800 ///< Height of the top screen (2x).
#define GSP_SCREEN_HEIGHT_BOTTOM 320 ///< Height of the bottom screen.
```

and `gfxGetFramebuffer()` returns exactly those pairs. So the *framebuffer* for
the bottom screen is 240 wide and 320 tall — a portrait buffer for a landscape
panel. (`gspGetBytesPerPixel()` / `gfxFlushBuffers()` size their cache flushes
with the same numbers.)

### 2.2 3dbrew, "GPU/External Registers" → "LCD Source Framebuffer Setup"

> "The naming of these parameters reflects the physical characteristics of the
> displays, and not the way the 3DS is normally held.
>
> To make sense of these values, the 3DS must be held in a way, so that the
> bottom screen is in the left hand, and the top screen is in the right hand,
> and that way the first pixel will be in the top-left corner, as it should be.
> **If the 3DS is held normally, the first pixel is in the bottom-left
> corner.**"

That single sentence pins the geometry: the framebuffer's origin is the panel's
bottom-left when held normally, i.e. the framebuffer rows run *up the left
column* of the visible image.

The same page documents the registers we need:

| Offset | Name | Notes |
|---|---|---|
| 0x64 | `??` / framebuffer total height | "high u16: framebuffer total height (amount of scanlines blitted regardless of framebuffer height)" |
| 0x68 | Framebuffer A first address | (double-buffer pair with 0x6C) |
| 0x6C | Framebuffer A second address | |
| 0x70 | Format | bits 2-0 colour format, 5-4 interlace, 9-8 DMA size |
| 0x74 | Control | bit 0 = enable display controller |
| 0x78 | Select | "Bit 0: Next framebuffer to display (after VBlank). Bit 4: Currently displaying framebuffer?" |
| 0x90 | Stride | "Distance in bytes between the start of two framebuffer rows (must be a multiple of 8)" |
| 0x94/0x98 | Framebuffer B | right eye / unused on the bottom screen |

Colour formats: `0 = RGBA8, 1 = RGB8, 2 = RGB565, 3 = RGB5A1, 4 = RGBA4`, with
the note *"Color components are laid out in reverse byte order"* — so format 1
is stored BGR (libctru calls it `GSP_BGR8_OES`) and **format 2 is plain
little-endian RGB565**, bit-for-bit identical to Android's
`HAL_PIXEL_FORMAT_RGB_565`.

### 2.3 `firm_linux_loader` (the FIRM payload that boots Linux)

`arm11/source/start.S` + `common/linux_config.h`:

```c
#define FB_TOP_SIZE           (400 * 240 * 3)
#define FB_BOT_SIZE           (320 * 240 * 3)
#define FB_BASE_PA            (VRAM_BASE)          /* 0x18000000 */
#define FB_TOP_LEFT1          (FB_BASE_PA)
#define FB_TOP_LEFT2          (FB_TOP_LEFT1  + FB_TOP_SIZE)
#define FB_TOP_RIGHT1         (FB_TOP_LEFT2  + FB_TOP_SIZE)
#define FB_TOP_RIGHT2         (FB_TOP_RIGHT1 + FB_TOP_SIZE)
#define FB_BOT_1              (FB_TOP_RIGHT2 + FB_TOP_SIZE)   /* 0x18119400 */
#define FB_BOT_2              (FB_BOT_1      + FB_BOT_SIZE)   /* 0x18151800 */
...
#define LCD_FB_PDC0_FORMAT    (0x80341)
#define LCD_FB_PDC0_STRIDE    (0x2D0)      /* 720 = 240 * 3 ! */
```

`0x2D0 = 720 = 240 px x 3 bytes`: the LCD's stride is 240 pixels, not 400 — even
though the buffer holds 400x240 pixels of data. 400 scanlines x 720 bytes =
288000 = `FB_TOP_SIZE` exactly. **The panel's "row" is 240 pixels long.**

`0x80341` decodes with the table above: colour format 1 (RGB8, stored BGR),
interlace bits 5-4 = 0 (A mode, no interlacing), bit 6 = 1 (the top screen's
"alternative pixel output mode", i.e. 2D mode), DMA size (bits 9-8) = 3.

### 2.4 linux-3ds' own device tree

`arch/arm/boot/dts/nintendo3ds.dtsi`:

```dts
display: framebuffer@18000000 {
        compatible = "simple-framebuffer";
        reg = <0x18000000 (400*240*3)>;
        width = <240>;      /* ! */
        height = <400>;     /* ! */
        stride = <(240*3)>;
        format = "r8g8b8";
};
```

…and `nintendo3ds_ktr.dts` boots with **`fbcon=rotate:1`**, i.e. the console
rendering is rotated to compensate for the transposed buffer. Two independent
confirmations in the upstream port itself.

### 2.5 Luma3DS - the authoritative "what works on real hardware"

Luma3DS is the CFW that boots and displays correctly on every 3DS, so its
screen init is the reference to mirror.  `arm11/source/main.c`,
`initScreens()`, for the **bottom** screen (PDC1 at `0x10400500`):

```
0x10400500 = 0x000001C2   HTotal  = 450
0x10400510 = 0x000000CD   HSync
0x10400560 = 0x01C100D1   HDisp: image 209..449  =>  240 px per scanline
0x10400568 = fbs[0].bottom      <- framebuffer A, first buffer
0x1040056C = fbs[1].bottom      <- framebuffer A, second buffer
0x10400570 = 0x00080301   Format: colour format 1 = 24bpp *stored BGR*,
                                 no interlacing, no alternate pixel mode,
                                 128-byte DMA bursts
0x10400574 = 0x00010501   Control (bit 0 = enable)
0x10400578 = 0             Select (bit 0 = next buffer after VBlank)
0x10400590 = 0x000002D0   Stride = 720 = 240 px * 3 bytes
```

and `arm11/source/types.h`: `SCREEN_BOTTOM_FBSIZE = 3 * 320 * 240` = 230400
bytes, i.e. **320 scanlines of 720 bytes** - a 240x320 portrait buffer for a
320x240 screen.

Three consequences for this port:

1. The portrait/transposed conclusion above is confirmed for the *bottom*
screen specifically (px/line = 240), not just inferred from the top screen.
2. The default scanout format on real hardware is **24bpp BGR**, not RGB565.
Both are self-consistent (stride = px/line x bytes/px), but a driver that
changes the format mid-flight is changing something the bootloader owns; the
port's driver therefore reads the format/stride/timing and adapts to *them*.
3. A driver that writes a 16bpp format and a 320-scanline value into
registers the bootloader set up as 24bpp/402 re-times a live panel, and the
bottom screen shows garbage.

## 3. The mapping, derived

Hold the console normally and look at the bottom screen. Name the visible
coordinates `(X, Y)`: `X = 0..319` left→right, `Y = 0..239` top→bottom.

Rotate the console 90° clockwise so that (per 3dbrew) the bottom screen is in
the left hand. In that orientation the visible image is upright and the
framebuffer is a plain row-major 240x320 image: framebuffer `x` runs along the
rotated view's "right", framebuffer `y` down the rotated view's "down".

The rotated view's "right" direction is the normal view's *up*, and its "down"
is the normal view's *right*. Therefore

```
fb(x, y)  is displayed at   X = y,  Y = 239 - x
        =>  fb(x = 239 - Y, y = X)  =  visible(X, Y)
```

so the framebuffer is the visible image **rotated 90° counter-clockwise**, and
conversely, to draw a landscape 320x240 image you must store it rotated 90°
clockwise. Check the corners: `fb(0,0)` → `(X,Y) = (0,239)` = bottom-left ✔
(exactly what 3dbrew says).

## 4. Hiding the rotation in the driver

Android's software-GLES path mmaps the framebuffer and draws straight into it.
The generic renderer (`libGLES_android` / `framebuffer.cpp`) does this:

```c
    info.yres_virtual = info.yres * 2;
    info.bits_per_pixel = 16;
    info.red.offset = 11; ... /* RGB565 */
    if (ioctl(fd, FBIOPUT_VSCREENINFO, &info) == -1) { /* no PAGE_FLIP */ }
    ...
    void* buffer = mmap(0, finfo.smem_len, PROT_READ|PROT_WRITE, MAP_SHARED, fd, 0);
    offscreen[0] = buffer;
    offscreen[1] = buffer + finfo.line_length * info.yres;   /* the second buffer */
    ...
    mFb[i].width = info.xres; mFb[i].height = info.yres;
    mFb[i].stride = finfo.line_length / 2;
    mFb[i].format = GGL_PIXEL_FORMAT_RGB_565;
```

* The software GLES renderer draws straight into the mmap'ed framebuffer
  (`mFb[1 - mIndex]`), i.e. `buffer + line_length*yres`.
* `swapBuffers()` then writes `FBIOPUT_VSCREENINFO` with `yoffset = yres` to
  flip. There is no HAL call in that path — so a `copybit` HAL alone cannot
  rotate the finished frame.
* It also computes the refresh rate as
  `1e15 / ((upper+lower+yres) * (left+right+xres) * pixclock)` and divides by
  `pixclock`, so `pixclock` **must not be zero** (that would be a SIGFPE in the
  compositor).

Given that, there are only three ways to get an upright landscape UI:

1. **Patch libagl to rotate** — rotates every composited layer, 3-4x the
   software-rendering cost, and requires building the framework from source.
2. **Run Android in portrait and hold the console sideways** — zero cost, but
   bad UX and it forces a rotated touch mapping.
3. **Transpose once per flip inside the framebuffer driver** ← what we do.

`ctr_lcd_fb` therefore presents:

| `/dev/fb0` says | reality |
|---|---|
| `xres = 320`, `yres = 240`, bpp 16, RGB565 | the Android side of the story |
| `xres_virtual = 320`, `yres_virtual = 480` | two buffers of 153600 bytes |
| `line_length = 640` | so `offscreen[1] = buffer + 640*240` = exactly the second buffer |
| `fix.smem_len = 307200` | both render buffers, in **cached FCRAM** |
| `fb_pan_display(yoffset = 0 | 240)` | transposes the finished frame into the inactive **VRAM** buffer and flips the PDC select bit |

Consequences:

* Android needs **no source patches** to be correct — it can run from a
  prebuilt system image.
* Rendering happens in cached DRAM at full speed; the LCD never scans those
  buffers, so no cache maintenance is needed on the render side.
* The transpose is one pass over 76800 pixels per frame, tiled 16x16 to keep
  destination writes in 32-byte write-combining bursts: ~1 ms per flip on an
  804 MHz ARM11, versus 3-4 full-screen rotated blends if the framework did it.
* Double buffering is real: 3dbrew says bit 0 of the select register takes
  effect *after VBlank*, so the flip is tear-free.

## 5. Register values the driver programs

The driver does not *write* a format or stride of its own.  Luma3DS - the
reference implementation that works on every 3DS - configures the bottom
screen as **24bpp stored BGR, stride 720 (240 px/line), 320 scanlines**
(`arm11/source/main.c`, `initScreens()`: `0x10400570 = 0x80301`,
`0x10400590 = 0x2D0`, and `SCREEN_BOTTOM_FBSIZE = 3 * 320 * 240`), so the
port's driver *reads* those registers, derives the scanout geometry from
them (`px/line` from HDisp, bytes/pixel from stride/px-per-line) and writes
**only** the two buffer addresses and the select bit.  The panel timing is
owned by the bootloader and must never be touched - rewriting the pixel
format (e.g. to 16bpp) or the scanline-count fields instead garbles the
panel into a strip of colour noise.

What the driver writes on every flip:

| Register | Value | Meaning |
|---|---|---|
| 0x68 | `vram + 0` | framebuffer A, first buffer |
| 0x6C | `vram + scanout_size` | framebuffer A, second buffer |
| 0x74 | read/modify/write, bit 0 set | keep the controller enabled |
| 0x78 | `0` / `1` | which buffer the LCD takes at the next VBlank |

Read-only (logged at probe, never written unless the DT sets
`nintendo,lcd-bpp`): 0x60 HDisp, 0x64, 0x70 format, 0x90 stride.

The advertised fbdev geometry stays 320x240/16bpp/RGB565 in all cases; only
the internal conversion changes (BGR888 or RGB565 scanout, transposed or
direct).

## 6. Hardware verification checklist

The display was verified on a real New 3DS.  A normal boot leaves the panel
black until Android's first frame: the driver zero-fills both render buffers at
allocation and both scanout buffers at probe.  Booting with
`ctr_lcd_fb.debug=1` paints a self-test card instead, **through the userspace
path** - drawn into the OS-visible buffer, then through the same
transposition/copy every Android frame goes through - so a broken transpose or a
wrong colour order shows up without waiting for the launcher.  In the transposed
(real hardware) layout it must look like:

```
+--------+--------+--------+--------+
|  red   | green  |  blue  | white  |   <- four FULL-height vertical bands
|        |        |        |        |
| yellow | stair  |  blue  |magenta |   <- corner markers, staircase, arrow
|        | case   | arrow  |        |
|  cyan  |        |        |  red   |
+--------+--------+--------+--------+
```

* four **vertical** bands, red leftmost, white rightmost;
* 32x32 corner markers: **yellow** top-left, **magenta** top-right, **cyan**
  bottom-left, **red** bottom-right - orientation and mirroring in one glance;
* a white staircase growing down-right under the yellow marker, and a blue
  triangle pointing right in the middle - chirality and column order;
* the source image is 320x240 landscape, so an upright panel means the
  transposition is right.

On diagnostic boots (a `diag` file in `CYANO3DS/`), `fbtest` (see
`port/userland/tests/fbtest.c`) additionally replaces it with 8 colour bars, a
staircase, an arrow and an animated bar, which check the fbdev ABI and double
buffering.

Register-level checks, all logged by the driver at probe:

1. `px/line` should be 240 (portrait) - if it is 320 the driver picks the
   direct path and says so.
2. `stride / px/line` (bytes per pixel) should be 3 on a stock console.
3. The flip pair (`fbA`) should be our own VRAM addresses, not the bootloader's
   old ones, after `ctr_fb_set_par()` runs.
4. `select` bit 4 tells which buffer the panel is currently scanning; the
   driver waits for that bit to clear before writing the other buffer.

## 7. Backlight brightness

The panels' backlights are not an MCU command: each one is a PWM in the LCD
block at `0x10202000`.  There is one ABL ("adaptive backlight") bank per panel
and, inside it, the two registers that matter:

| | top (kernel console) | bottom (Android) |
|---|---|---|
| duty (PWM on-time, bits 9-0) | `0x10202240` | `0x10202A40` |
| control: period-1 (9-0), prescaler (12-15), **enable** (16) | `0x10202244` | `0x10202A44` |
| ABL enable (bit 0, must be 0 for the duty to apply) | `0x10202200` | `0x10202A00` |

The firmware leaves both at `0x0001023E` (enabled, period 575).  The **MCU**
owns the backlight power (`MCU_REG_LCD_PWR` bits 2-5), which is what
`ctr_lid.c` switches on lid close/open; the PWM is only the dimmer.

`port/kernel/drivers/platform/nintendo3ds/ctr_backlight.c` registers both as
backlight class devices, `max_brightness` 255 (what CM7's
`LightsService.setBrightness` sends):

```text
/sys/class/backlight/ctr-bottom/brightness     Android (bottom) screen
/sys/class/backlight/ctr-top/brightness        top/console screen
/sys/class/backlight/ctr-*/max_brightness      255
```

The driver is passive at probe: it reads the duty and the PWM control register
and reports the level the firmware set, so a boot does not change the picture
on either screen.  The first write enables the PWM if it was off and then sets
the duty.

**Why level 0 is not duty 0.**  libn3ds (`LCD_setBacklightPower`) enables the
PWM *before* the MCU switches the backlights on and disables it only after
they are off: a powered backlight without a running PWM trips the PMIC's
open-circuit protection.  A 0% duty is a constant-low output, so level 0 is
mapped to the smallest non-zero duty (1/575) instead of 0.  Consequently
Android's screen timeout, which asks for brightness 0, leaves a very faint
backlight rather than a black screen; turning the screen fully off remains the
MCU/lid path's job.  Screen-off sleep and resume do not disturb the level, and
a resume after a deep PDN sleep re-applies it if the register was lost.

Card flags (both optional, read by the initramfs before Android starts, so no
Settings UI is needed and they work even with a dead touch screen):

```text
CYANO3DS/brightness       0..255   both panels
CYANO3DS/brightness_top   0..255   top panel only, wins over the line above
```

The lights HAL (`port/userland/device/nintendo3ds/lights/`) forwards
`LIGHT_ID_BACKLIGHT` to **both** `/sys/class/backlight/ctr-bottom/brightness`
and `/sys/class/backlight/ctr-top/brightness`, so the Settings brightness
slider dims the top console and the bottom Android screen together (the init
opens both class files to system_server).  The other light ids are no-ops
(the 3DS has no keyboard/button/notification LEDs).  The card flags above are
still applied before Android starts, then Android's stored brightness sets
both panels.

Building and installing the HAL without a full CM7 build:

```bash
bash port/scripts/build-lights-hal.sh              # -> out/lights-hal/
cp system.img system.work.img                      # never edit out/android/system.img
debugfs -w -R "write out/lights-hal/lights.nintendo3ds.so /lib/hw/lights.nintendo3ds.so" system.work.img
debugfs -w -R "sif /lib/hw/lights.nintendo3ds.so mode 0100775" system.work.img
e2fsck -fn system.work.img
```

A full build picks it up through `PRODUCT_PACKAGES += lights.nintendo3ds`
(`device_nintendo3ds.mk`), exactly like the sensors HAL.

Hardware test: boot, Settings > Display > Brightness, move the slider; both
the top and bottom panels must get brighter/darker together and both
`/sys/class/backlight/ctr-bottom/brightness` and
`/sys/class/backlight/ctr-top/brightness` must read the chosen value.  The
top panel can still be changed alone with `echo 64 >
/sys/class/backlight/ctr-top/brightness` from a root shell (or the card flag
before Android starts).

### Automatic brightness (time-of-day policy)

**Off in the released builds.**  The feature works, but its five
steps were worse than the manual slider, so `framework-res.apk` now ships
`config_automatic_brightness_available=false`: CM7 does not register the
HAL's light device, Settings shows no checkbox, and the initramfs no longer
seeds `light_decrease`.  The HAL and its `CYANO3DS/auto_brightness` flag are
still there for experiments; the rest of this section describes what they do
and how to turn it back on.

To re-enable without a source rebuild:

```bash
debugfs -R "dump /framework/framework-res.apk fr.apk" system.img
python3 port/scripts/patch-framework-res.py fr.apk fr-auto.apk   # sets the bool + arrays
# sign if the image's platform key is available, then put it back with fuse2fs
```

`patch-framework-res.py --disable` is the inverse.  A source build follows
`config.xml` in the resource overlay, where the same bool is `false` and the
arrays are kept.

**There is no ambient-light sensor this kernel can read**, so automatic
brightness here is a **time-of-day policy**, not a light loop:

* No light sensor appears on either I2C bus (MCU: fuel gauge,
  accelerometer, PMIC; SoC: MCU, LCD, cameras, QTM), and the MCU command
  set has no ambient-light read (3dbrew, *Hardware* / *MCU Services*).
* The New 3DS/XL "Auto-Brightness" feature reuses the inner face-tracking
  camera as its light sensor — which is why it does not exist on the New
  2DS XL, which has no inner camera.
* This port does not run a camera as a lux meter, so there is no hardware
  lux value to expose.  The Android side is still the real path: the
  sensors HAL exposes a `SENSOR_TYPE_LIGHT` device, and CM7's
  `PowerManagerService` performs the lux -> backlight mapping and hysteresis
  exactly as it does for a phone.  The HAL's sensor is named
  "Time-of-day light policy" and its "lux" values are synthetic; do not read
  them as measurements.

How it fits together:

| layer | what it does |
|---|---|
| guest clock | `time()` + `persist.sys.timezone` (falling back to UTC); the kernel gets the clock from the MCU RTC driver |
| `sensors.nintendo3ds.so` | virtual light sensor: smooth night/day curve, quantized to 5 zones with a 10% deadband, one event every 5 s |
| `framework-res.apk` | `config_automatic_brightness_available` (`false` in the releases; `true` + the zone/level arrays re-enables it) |
| `PowerManagerService` | picks the zone, applies CM7's own decreasing hysteresis and animates the backlight |
| `lights.nintendo3ds.so` + `ctr_backlight` | writes the resulting level to `/sys/class/backlight/ctr-{bottom,top}/brightness` |

Defaults (all times local to the guest clock):

```
06:00  dawn       2 lux  -> 32/255     (night plateau until 06:00)
08:00  sunrise 1500 lux  -> 230/255    (cosine ramp 06:00-08:00)
18:00  dusk    1500 lux  -> 230/255    (day plateau)
21:00  nightfall  2 lux  -> 32/255     (cosine ramp 18:00-21:00)
```

The five zones are `[0,10) [10,50) [50,200) [200,1000) [1000,inf)` lux with
backlight values `32 56 90 150 230`.  The HAL reports a value in the middle of
each zone (`2 22 100 450 1500`) and only steps when the continuous curve
crosses a boundary by 10%, so the panel cannot flap at dusk.  CM7's
`LIGHT_DECREASE` setting (default 0, i.e. "only go up until the screen turns
off") would defeat a curve that goes down in the evening; a build that turns
the feature back on should seed it to 1 **once** with `INSERT OR IGNORE`.
CMParts' own backlight screen remains
authoritative once the user touches it.

Manual mode is untouched: the slider writes `LIGHT_ID_BACKLIGHT` exactly as
before.  Switching from automatic to manual writes the slider's current value
(`BrightnessPreference.onCheckedChanged`), so the panel is never left at an
auto level with the checkbox off.  The top/console panel is not involved in
any of this.

#### Card flag

`CYANO3DS/auto_brightness` is optional.  It is read at boot and re-read when
the file's mtime changes, so it can be edited from a root shell:

```text
off                  freeze at `fixed` (automatic brightness becomes a steady level)
night=2              night plateau, lux (default 2; zone 0 is < 10)
day=1500             day plateau, lux (default 1500; zone 4 is >= 1000)
scale=100            percent applied to night and day (default 100)
fixed=100            value used by `off` (default 100 -> level 90)
dawn=06:00           start of the morning ramp
sunrise=08:00        end of the morning ramp
dusk=18:00           start of the evening ramp
nightfall=21:00      end of the evening ramp
tz=Europe/Berlin     override persist.sys.timezone
hour=13.5            test-only: ignore the guest clock and use this hour
```

With no file the defaults above apply.  `off` keeps the light device in the
sensor list (the framework reads the list once, and a missing light sensor
would make the Settings checkbox do nothing).  Invalid values are ignored or
clamped; a malformed dawn/sunrise/dusk/nightfall set falls back to the
defaults.  The framework arrays are compiled in; CM7's own
**CyanogenMod settings > Display > Automatic backlight > Edit other levels**
can also change the lux -> level table at runtime (`LIGHT_SENSOR_CUSTOM`),
which the framework prefers over the resources when enabled.

#### Building and installing

The prebuilt card image's `framework-res.apk` came from a different CM7 tree
than this repository (its drawable set differs), so it must be patched rather
than rebuilt from source.  `patch-framework-res.py` edits only the four
resource entries in `resources.arsc`, keeps every resource ID and string pool
intact, and signs the result with the platform key:

```bash
# get the image's framework-res.apk, then patch it
debugfs -R "dump /system/framework/framework-res.apk framework-res.apk" system.img
python3 port/scripts/patch-framework-res.py framework-res.apk framework-res-patched.apk

# edit the ext4 /system.  fuse2fs handles ext4's directory checksums; debugfs'
# "rm" + "write" can leave a zero-inode dirent on an htree image (the kernel
# then reports the file as missing), so use the filesystem, not debugfs.
fuse2fs -o fakeroot system.img mnt
cp framework-res-patched.apk mnt/system/framework/framework-res.apk
cp out/sensors-hal/sensors.nintendo3ds.so mnt/system/lib/hw/sensors.nintendo3ds.so
chmod 0644 mnt/system/framework/framework-res.apk
chmod 0755 mnt/system/lib/hw/sensors.nintendo3ds.so
chown 1001:1001 mnt/system/framework/framework-res.apk mnt/system/lib/hw/sensors.nintendo3ds.so
sync
fusermount -u mnt
e2fsck -fy system.img
```

(On the release card the ext4 `/system` is a partition; extract it, or mount
the partition directly rather than a `system.img`.  The card installer's
layout is described in INSTALL.md.)

A full CM7 build gets the same values from the resource overlay in
`port/userland/device/nintendo3ds/overlay/` (`DEVICE_PACKAGE_OVERLAYS` in
`device_nintendo3ds.mk`).  Rebuild the sensors HAL with
`build-sensors-hal.sh` and install it at
`/system/lib/hw/sensors.nintendo3ds.so` the same way as the lights HAL.  The
initramfs change is automatic in `mkinitramfs.sh`; no new kernel code is
needed (`ctr_backlight` already exists).

#### Hardware test

1. Boot a released card.  Settings > Display > Brightness must show **only the
   slider** — no "Automatic brightness" checkbox (the HAL's light device is
   not registered by `PowerManagerService`).  A card with
   `config_automatic_brightness_available=true` (see the top of this section)
   shows it again and the steps below apply.
2. Tick it; at a night clock the panel must step to 32, and at 13:00 to 230
   (via 56/90/150).  `logcat -s Sensors3DS Lights3DS` (or
   `CYANO3DS/android-log.txt`) must show
   `Sensors3DS: auto-brightness: ... zone N` and `Lights3DS: backlight N`, and
   `/sys/class/backlight/ctr-bottom/brightness` must follow.  It must not
   oscillate while the clock stays inside one zone.
3. Uncheck Automatic brightness and move the slider: the panel must follow the
   slider exactly, including the minimum.
4. Close and open the lid: the panel must come back at the same auto level
   (kernel log `restoring level N after resume`; no PMIC error).
5. Put `night=2` + `day=800` (or `scale=60`) in
   `CYANO3DS/auto_brightness`, reboot, and confirm the day level is lower;
   then `off` and confirm the level is steady across a clock change.
6. Reboot with automatic brightness enabled: the setting must persist in
   `/data` (Settings still checked).  With the RAM-only `/data`, it persists
   in the `data-cm7.tar` snapshot as any other setting.

**What cannot be proven in 3Beans:** the emulator does not model the PWM
registers or emit light, so only the sysfs values, the HAL log and the
framework's requests are observable.  The actual luminance step and the
absence of flicker are hardware-only.

## 8. Sources

* 3dbrew, *GPU/External Registers* — "LCD Source Framebuffer Setup",
  "Framebuffer format", "Framebuffer color formats"
  <https://www.3dbrew.org/wiki/GPU/External_Registers>
* 3dbrew, *Hardware* (screen resolutions, the gyroscope/accelerometer table,
  and the MCU/SoC I2C device lists — no ambient-light sensor)
  <https://www.3dbrew.org/wiki/Hardware>
* 3dbrew, *MCU Services* and *I2C Services* (command sets; no light read)
  <https://www.3dbrew.org/wiki/MCU_Services>
  <https://www.3dbrew.org/wiki/I2C_Services>
* Nintendo Support, "Brightness Levels on the New Nintendo 3DS System Change
  Automatically" — Auto-Brightness exists on New 3DS/XL and is unavailable on
  New 2DS XL
  <https://en-americas-support.nintendo.com/app/answers/detail/a_id/14246>
* Wikipedia, *New Nintendo 3DS* — the face-tracking sensor "is also used as
  an ambient light sensor for automatic brightness adjustment"
  <https://en.wikipedia.org/wiki/New_Nintendo_3DS>
* AOSP/CM7 `frameworks/base/services/java/com/android/server/PowerManagerService.java`
  (`config_automatic_brightness_available`, `getAutoBrightnessValue`,
  `LIGHT_DECREASE`) and `packages/apps/Settings/.../BrightnessPreference.java`
* libctru `include/3ds/services/gspgpu.h`, `source/gfx.c`
  <https://github.com/devkitPro/libctru>
* linux-3ds `firm_linux_loader` — `arm11/source/start.S`,
  `common/linux_config.h`
  <https://github.com/linux-3ds/firm_linux_loader>
* linux-3ds kernel — `arch/arm/boot/dts/nintendo3ds.dtsi`,
  `arch/arm/boot/dts/nintendo3ds_ktr.dts`
  <https://github.com/linux-3ds/linux>
* AOSP — the libagl software renderer (`frameworks/base/libs/ui/`)
  <https://android.googlesource.com/platform/frameworks/base/+/gingerbread>

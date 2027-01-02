# Phase 5 Android EGL layer — `libGLES_pica.so` rework (2027-01-02)

Supersedes the Phase 0 NovaGL/citro3d shim import (`egl_pica.c`,
gpu-overnight paths). Same 2-config surface (ids 1/2: RGB565 16+16,
RGBA8888 24+8) and the same inert-process policy, now over the
CitroGX `gles1::GpuBackend` + `citrogx::linuxDevice` (`/dev/pica`).

## Files

- `egl_pica.cpp` — EGL 1.4 entry points (`extern "C"`). Inert for
  `surfaceflinger`, `system_server`, `zygote`, `app_process`,
  `/system/bin/*`, `logwrapper`, `installd`, `debuggerd`, `dumpstate`,
  `netd`, `vold`, `servicemanager` and when
  `/sdcard/CYANO3DS/gpu-disable` exists: `eglInitialize` →
  `EGL_FALSE`/`EGL_NOT_INITIALIZED` and zero configs, so Android
  falls back to `libagl` without reflashing. `/sdcard/CYANO3DS/
  gpu-debug` enables telemetry + stall dumps to
  `/sdcard/CYANO3DS/pica-stall.bin`. Window present:
  `glFinish()` → PPF untile RGBA8→RGB565 into a linear staging
  buffer (`LinuxGlesBackend::presentToWindow`) → word-packed copy
  into the `ANativeWindow_Buffer` (no scalar pixel loops on the hot
  path; direct 565→8888 expansion for RGBA windows).
  `eglTerminate`/atexit releases the exclusive `/dev/pica` claim.
- `linux_gles_backend.{hpp,cpp}` — `gles1::GpuBackend` over
  `citrogx::device`/`linuxDevice`. Name map: `allocLinear`→
  `device::linear`, `allocVram`→`ldev::vramAlloc`, `submitList`→
  sync-by-arena-copy over `device::submit` (the words pointer must
  outlive the async ring job; `waitList` unblocks at the last list),
  `flushToScreen`→PPF untile, `readColorBuffer`→`Emitter::readPixels`
  via `hostPtr()`. Arena phys→ptr reverse maps (`amap_`/`vmap_`,
  the device has no reverse API) are load-bearing for
  `freeGpuMemory`/`hostPtr`. Default target = `device::screen()`
  (rotated 240×320 hardware, RGBA8) — never freed.
- `android_compat.c` — bionic shims. Refreshed: `__errno_location`
  returns a TLS int (glibc's `__errno()` is not a public dynamic
  symbol on modern glibc — host dlopen failed with
  `undefined symbol: __errno`); `<stdio.h>` dropped (glibc fortified
  header conflicts with the FILE shims), `fileno`/`vsnprintf`/
  `snprintf` forward-declared.
- `libGLES_pica.map` — version script: export only `egl*`/`gl*`,
  `local: *`. `build.sh` compiles every TU `-fvisibility=hidden`
  except `gles1_api.cpp` (`-fvisibility=default`): its `gl*`
  definitions carry no annotations and a version script cannot
  override hidden visibility.
- `egl.cfg` — `0 0 android` + `0 1 pica`.
- `build.sh` — rewritten, no gpu-overnight/NovaGL/citro3d paths.
  ARM mode `arm-linux-gnueabi-g++` GCC 13 (`-march=armv6k
  -mtune=mpcore -mfloat-abi=softfp -mfpu=vfp -std=c++20
  -fno-rtti -fno-exceptions -Wl,-Bsymbolic-functions
  --hash-style=sysv --version-script=libGLES_pica.map`, output
  `port/gpu/out/libGLES_pica.so`); `--host-check` mode builds on
  x86_64 `g++` (`-static-libstdc++ -static-libgcc`). Both run the
  ABI audit: no `libstdc++`/`libgcc_s` DT_NEEDED (ARM enforced),
  no DEFINED C++ symbols, egl*/gl* counts > 0.
  `ANDLIBS` default is still `/tmp/andlibs` for compat.

## Host verification (2027-01-02)

- `./port/gpu/android/build.sh --host-check` → clean,
  `audit ok: 40 egl* + 144 gl* exports, no C++ leak`.
- Inert smoke (`port/gpu/out/host/pica_smoke.py`, host-only liblog
  stub supplied at load): `eglInitialize` → `EGL_FALSE`,
  `eglGetError` → `0x3001`, no crash without `/dev/pica`.
  The smoke found and fixed a real bug: `logLine()` in
  `linux_gles_backend.cpp` called glibc fortified
  `fprintf(stderr)` with the shimmed fake `(FILE*)2` → SIGSEGV at
  address 2 (`__vfprintf_internal`). Now `snprintf` + raw
  `write(2)`, safe under bionic and glibc.
- `port/scripts/verify-system-img.py` gained optional PICA checks:
  `/lib/egl/libGLES_pica.so` + `egl.cfg` `0 1 pica` accepted when
  present (CitroGX/`/dev/pica`/`PICA200` markers required,
  Adreno/cooper/q3dtools rejected), cfg-without-lib rejected,
  software-only images unchanged. Fabricated 6 synthetic cm7
  images (base, good, badmarker, badcfg, cfgonly, libonly): base &
  good pass, badmarker/badcfg/cfgonly/libonly fail as expected,
  images byte-identical after verification.

## Not yet verified

- ARM cross build: no `arm-linux-gnueabi-g++` on this host and
  `/tmp/andlibs` (bionic `-landroid -llog` stubs) absent — the ARM
  link is unproven locally; build via GitHub Actions
  (`.github/workflows/gpu.yml`).
- On-device / 3Beans: no window-present or draw test run yet
  (emulator ≠ hardware; verify on console). Next step: ARM build
  via CI, install `.so`+`egl.cfg` on card, boot an app and check
  `CYANO3DS/{pica-stall.bin,android-log.txt}` + `gpu-debug` telemetry.

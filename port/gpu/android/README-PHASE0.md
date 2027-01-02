# Phase 0 import notes (2027-01-02)

Files here are verbatim imports from `../work/gpu-overnight/android/`
unless noted. They are the proven NovaGL/citro3d-shim Android GLES stack,
kept for the CitroGX phases; Phase 5 is expected to rework them.

## Hardcoded-path changes made in Phase 0

- `egl_pica.c`: the `#ifndef NOVA_TEXLOG_PATH` default was
  `/data/data/com.rovio.angrybirds/files/nova-tex.log` (the Angry Birds
  debug dir). Changed to the neutral `/sdcard/nova-tex.log`, which every
  app that can write `/sdcard/gltest.log` can write. Override per build
  with `TEXLOG_PATH=... ./build.sh` (adds `-DNOVA_TEXLOG_PATH=...`).
  Reconsider in Phase 5 if the Angry-Birds-specific location is wanted.
- `testapp/tools/gltest_run.py`: replaced the hardcoded personal mount
  root `/media/adminn/4c94fb88-...` with a repo root derived from
  `__file__` (tool is at `port/gpu/android/testapp/tools/`, so `R` is
  four levels up). The `push` helper path is now overridable with the
  `PAYLOAD_PUSH` env var (default: the old gpu-overnight scratch path
  under the derived root).

## Still to do (Phase 5 and later)

- `build.sh` (this directory) still references the gpu-overnight tree
  layout (`$ROOT/shim`, `$ROOT/vendor/citro3d`, `$ROOT/vendor/nova-src`,
  `$ROOT/include`, `${ANDLIBS:-/tmp/andlibs}`); those trees were NOT
  imported in Phase 0. Point it at the CitroGX layout or vendor the
  NovaGL/citro3d trees during Phase 5.
- `testapp/build.sh` looks for `android-arm/cmdline-tools.zip` relative
  to `../work/`; harmless, but note it searches machine-specific paths.
- `testapp/tools/pminstall.py` imports `push` from
  `work/gpu-overnight/tmp/cy/push.py` (scratch-only, not imported).
- `egl_pica.c` / `android_compat.c` compile against the gpu-overnight
  `include/` + `vendor/nova-include` headers; not imported in Phase 0.

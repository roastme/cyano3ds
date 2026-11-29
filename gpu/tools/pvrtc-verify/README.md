# PVRTC / ETC1 verification harness

The host-side tools that proved the two texture paths in `shim/pvrtc.c` and the
ETC1 retile in NovaGL's `texture.c`. They were run from `../tmp/` during
2026-11-14/15 and would have gone with it; copied here as sources only (the
`.pvr` blobs, raw dumps and PPMs stay in `../tmp/pvrtc`, `../tmp/pvr-test`).

| file | what it is | origin |
| --- | --- | --- |
| `PVRTDecompress.cpp`, `PVRTDecompress.h` | Imagination's reference PVRTC decoder, **verbatim** (the file the C port in `shim/pvrtc.c` was translated from) | PowerVR Native SDK, `Copyright (c) Imagination Technologies Limited`, MIT |
| `pvrdec.c` | decodes an Angry Birds `.pvr` with our own `nova_pvrtc_decompress()` and dumps PPM/raw, for byte-comparison against the reference | ours |
| `enc.py` | PVRTC1 encoder that generates the etctest case-1 pattern (thirds + top quarter + corner markers) as real PVRTC4/2 blobs, using the encoder rules reverse-engineered from the driver | ours |
| `enc_check.c` | standalone check of `enc.py`'s word layout against the shim's `pvrtc_twiddle()` order | ours |
| `cmp.py` | walks a `.pvr` and compares our decode vs the reference decode word by word | ours |
| `etc1exp.c`, `etc1src.c` | decode the dumped PICA texture storage under the competing ETC1 block orders, one PPM per hypothesis (this is how "the ETC1 block order was the test's bug" was settled) | ours |
| `g15-pixels.py` | pull channel values out of the emulator framebuffer dumps | ours |

Result they established: `shim/pvrtc.c` is byte-identical to the reference
decoder for every asset in `../tmp/pvrtc/` (4bpp and 2bpp), with the two
documented 2bpp boundary-blend exceptions at `0fa338e`.

## Licensing

`PVRTDecompress.*` keeps Imagination's MIT terms; nothing in this directory
grants a PVRTC patent licence beyond whatever the PowerVR SDK does — same caveat
as `shim/pvrtc.c`. Everything else here is the project's own code.

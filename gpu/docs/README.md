# `gpu/docs/` — design documents from the PICA200 work

Three documents, kept because their content is not a session log:

| file | what |
| --- | --- |
| `gpu-accel-plan.md` (48 KB) | the acceleration plan written before any code: how `libEGL`/`libGLESv1` load vendor libraries on this Android, why NovaGL is the right front end, the `/dev/pica` ioctl design, the arena/VRAM layout, the bring-up order, and the PICA limits it had to respect. Read this first. |
| `source-3ds-plan.md` | the plan for a Source-engine game port on top of the same stack (which GL paths such a port needs). It cites upstream engine reference material that is **not** part of this repository and must not be shipped with it. |
| `PICA-GLES-README.txt` | the README that was copied onto the SD card with the working card image: which files on the card are which, what was fixed in `libGLES_pica.so`, and what to expect on screen. |

Not included: the session notes from the work itself (the `2026-11-*` files
that were briefly staged in a recovery directory). They are development logs,
the repository's `.gitignore` excludes `../work/` on principle, and the parts
that matter are summarized in `../README.md` and `../kernel/README.md`.

Caveat that applies to all three: they were written during the work, partly
with AI assistance, and some numbers in them were later superseded. Where a
plan and `../README.md` disagree, `../README.md` and the driver source are the
ones that describe what was actually built.

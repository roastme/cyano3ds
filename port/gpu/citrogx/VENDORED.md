# CitroGX vendoring provenance

Vendored (not fetched at build time) from EstebanPdN/CitroGX.

- Repo: https://github.com/EstebanPdN/CitroGX.git
- Tag: v1.0 (annotated tag object bececb4118d83fa33b1c2b4c9030b3d638601664)
- Commit: 7fe604e20014d342bad83ae118968ac162aaa2c0 (`v1.0^{commit}`)
- Pinned in: `port/pins.sh` (`CITROGX_REPO`, `CITROGX_REF`, `CITROGX_COMMIT`)

This directory is a verbatim copy of that commit's `LICENSE`,
`THIRD_PARTY.md`, `CMakeLists.txt`, `include/`, `src/`, `host/`, `tests/`,
`tools/` and `examples/` trees, plus this file. The upstream `docs/book/`
tree (31 MiB of game screenshots under `docs/book/img/`; the cited Nintendo
game pictures are excluded from the MIT licence - see `THIRD_PARTY.md`) and
`.git/` are intentionally not vendored. `examples/` is included because
`host/CMakeLists.txt` globs `examples/scenes/*.cpp` and builds the four
example programs from `examples/*/main.cpp`; `src/shaders/*.v.pica` are
included as part of `src/`.

Do not edit files here in place for Cyano3DS work without recording the
change: either carry CitroGX patches separately under `port/gpu/patches/`
or keep the edit minimal, deliberate and noted here in a follow-up commit.
Updates: re-vendor from the pinned ref in `port/pins.sh` and review the
diff against this provenance note.

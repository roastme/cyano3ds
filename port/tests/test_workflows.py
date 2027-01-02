#!/usr/bin/env python3
"""GitHub Actions structure: reusable CM6/CM7 builds, canary owns triggers.

The workflows are the standard build path, so their shape is part of the
contract: cm6.yml/cm7.yml are workflow_call + workflow_dispatch only (no
push/schedule, so a push never starts duplicate standalone builds), while
canary.yml owns the nightly schedule + path-filtered push on main/patch and
calls kernel.yml/cm6.yml/cm7.yml plus a release job.  Each flavor workflow
has per-flavor per-ref concurrency with cancel-in-progress, a build job
(sync -> port -> fail-fast scan-cm-source.py -> compile, product tree +
logs uploaded with if: always()) and a package job (needs: build; fresh
checkout, product tree reconstructed, verify-only build-cm*-source.sh,
explicit read-only verify-system-img.py, verification log + SHA256SUMS).
Chroot cache keys stay keyed only on the cm*-rootless.sh driver, no source
or out/ caching, >=25 GB free disk asserted in both jobs, timeouts within
the 6 h hosted limit, and no deleted image fixer or local-only path anywhere.
"""
import re
from t3ds import *

WORKFLOWS = REPO / ".github/workflows"

DELETED_REFS = (
    "fix-su.sh", "fix-installd.sh", "fix-throttle-services.py",
    "fix-platform-xml-gid.py", "fix-cm6-ime-fullscreen.py",
    "fix-cm7-ime-fullscreen.py", "patch-framework-res.py",
    "install-system-hals.sh", "build-cm6-hals.sh", "build-sensors-hal.sh",
    "build-lights-hal.sh", "build-camera-hal.sh", "--bake", "--from-image",
    "/mnt/", "CM7_IMAGE", "sd-staging",
)

FLAVORS = {
    "cm7": {
        "file": "cm7.yml", "rootless": "cm7-rootless.sh",
        "build_src": "build-cm7-source.sh",
        "product": "out/target/product/nintendo3ds",
        "android_out": "out/android/", "init_out": "out/cm7-init/",
        "system_img": "out/android/system.img",
        "verify_log": "verification.log", "tar": "product-trees.tar",
    },
    "cm6": {
        "file": "cm6.yml", "rootless": "cm6-rootless.sh",
        "build_src": "build-cm6-source.sh",
        "product": "out/target/product/ctr",
        "android_out": "out/cm6/android/", "init_out": "out/cm6-init/",
        "system_img": "out/cm6/android/system.img",
        "verify_log": "verification.log", "tar": "product-trees.tar",
    },
}

# YAML validity when PyYAML is available (ci.yml installs python3-yaml; the
# text checks below do not depend on it).
try:
    import yaml
except ImportError:  # pragma: no cover - depends on host packages
    yaml = None

for flavor, cfg in FLAVORS.items():
    wf = WORKFLOWS / cfg["file"]
    check(wf.is_file(), f".github/workflows/{cfg['file']} is missing")
    if not wf.is_file():
        continue
    text = read(wf)
    if yaml is not None:
        try:
            doc = yaml.safe_load(text)
            jobs = doc.get("jobs", {}) if isinstance(doc, dict) else {}
            check("build" in jobs and "package" in jobs,
                  f"{cfg['file']}: YAML jobs are not split into build/package")
            on = doc.get("on", doc.get(True, {})) if isinstance(doc, dict) else {}
            check(isinstance(on, dict) and
                  set(on) == {"workflow_call", "workflow_dispatch"},
                  f"{cfg['file']}: triggers must be workflow_call + workflow_dispatch only")
        except Exception as e:  # noqa: BLE001 - report as a test failure
            check(False, f"{cfg['file']}: invalid YAML: {e}")

    # Triggers: reusable + manual dispatch only.  canary.yml owns the nightly
    # schedule and path-filtered push, so a push never starts duplicate runs.
    check("workflow_call:" in text, f"{cfg['file']}: no workflow_call trigger")
    check("workflow_dispatch:" in text, f"{cfg['file']}: no workflow_dispatch trigger")
    check("schedule:" not in text and "push:" not in text,
          f"{cfg['file']}: push/schedule triggers must live in canary.yml only")

    # Per-flavor, per-ref concurrency; a newer run cancels the stale one.
    check(f"group: {flavor}-${{{{ github.ref }}}}" in text,
          f"{cfg['file']}: concurrency group is not {flavor}-<ref>")
    check("cancel-in-progress: true" in text,
          f"{cfg['file']}: cancel-in-progress is not true")

    # Split jobs.
    check("\n  build:" in text and "\n  package:" in text,
          f"{cfg['file']}: jobs are not split into build/package")
    b_at, p_at = text.index("\n  build:"), text.index("\n  package:")
    build_sec, package_sec = text[b_at:p_at], text[p_at:]
    check("needs: build" in package_sec,
          f"{cfg['file']}: package job does not need the build job")

    # Disk + timeouts: >=25 GB free asserted in both jobs, every timeout
    # within GitHub's 6 h hard limit.
    check('test "$avail" -ge 25' in build_sec and 'test "$avail" -ge 25' in package_sec,
          f"{cfg['file']}: free-disk >=25G assertion missing from a job")
    timeouts = [int(m) for m in re.findall(r"timeout-minutes:\s*(\d+)", text)]
    check(bool(timeouts) and all(t <= 360 for t in timeouts),
          f"{cfg['file']}: a timeout exceeds 360 minutes: {timeouts}")

    # Chroot cache keys hash only the flavor's rootless driver; the source
    # tree and out/ are never cached (every run is a clean full build).
    for key in re.findall(r"hashFiles\('([^']+)'\)", text):
        check(key == f"port/scripts/{cfg['rootless']}",
              f"{cfg['file']}: cache key hashes {key}, not only {cfg['rootless']}")
    check(f"hashFiles('port/scripts/{cfg['rootless']}')" in text,
          f"{cfg['file']}: chroot cache key missing")
    check(".ci-cache" in build_sec and "actions/cache/restore" in build_sec,
          f"{cfg['file']}: build job does not restore the .ci-cache chroot")

    # Build job: port stage, then the explicit fail-fast marker scan, then
    # compile. Product tree + raw images + logs are uploaded always.
    check(f"cm{flavor[2]}-rootless.sh port" in build_sec or
          f"{cfg['rootless']} port" in build_sec,
          f"{cfg['file']}: build job never runs the port stage")
    check(f"{cfg['rootless']} build" in build_sec,
          f"{cfg['file']}: build job never runs the build stage")
    check("scan-cm-source.py" in build_sec and f" {flavor}\n" in build_sec,
          f"{cfg['file']}: no explicit scan-cm-source.py fail-fast check")
    _port_at = build_sec.index(f"{cfg['rootless']} port")
    _scan_at = build_sec.index("scan-cm-source.py")
    _build_at = build_sec.index(f"{cfg['rootless']} build")
    check(_port_at < _scan_at < _build_at,
          f"{cfg['file']}: marker scan is not between the port and build stages")
    check(cfg["tar"] in build_sec,
          f"{cfg['file']}: build job does not ship a {cfg['tar']}")
    # Collect and upload steps in the build job must both be if: always().
    steps = build_sec.split("\n      - ")
    collect = [s for s in steps if s.startswith("name: Collect build artifact\n")]
    upload = [s for s in steps
              if s.startswith("uses: actions/upload-artifact@v4\n")]
    check(len(collect) == 1 and "        if: always()\n" in collect[0],
          f"{cfg['file']}: Collect build artifact step is not if: always()")
    check(len(upload) == 1 and "        if: always()\n" in upload[0],
          f"{cfg['file']}: build artifact upload step is not if: always()")
    check(build_sec.count("if: always()") >= 2,
          f"{cfg['file']}: collect/upload steps are not if: always() in build job")
    check("actions/upload-artifact@v4" in build_sec,
          f"{cfg['file']}: build job uploads no artifact")
    _bname = re.search(r"name:\s*(.+)\n\s*path: artifacts/", build_sec)
    check(bool(_bname) and "github.run_number" in _bname.group(0)
          and "github.sha" in _bname.group(0) and flavor in _bname.group(1),
          f"{cfg['file']}: build artifact name lacks flavor/run_number/sha")
    _bret = re.search(r"retention-days:\s*(\d+)", build_sec)
    check(bool(_bret) and int(_bret.group(1)) <= 14,
          f"{cfg['file']}: build artifact retention missing or >14 days")
    if flavor == "cm6":
        # repo init must use the pinned repo tool revision from port/pins.sh.
        sync_steps = [s for s in steps
                      if s.startswith("name: Sync froyo-stable (manifest)\n")]
        check(len(sync_steps) == 1,
              "cm6.yml: Sync froyo-stable (manifest) step is missing")
        if sync_steps:
            sync_run = sync_steps[0].split("        run: |\n", 1)[-1]
            check(". port/pins.sh" in sync_run or "source port/pins.sh" in sync_run,
                  "cm6.yml: Sync froyo-stable step must source port/pins.sh")
            check("--repo-rev \"$REPO_TOOL_REV\"" in sync_run and
                  "python3 \"$HOME/repo\" init" in sync_run,
                  "cm6.yml: repo init must pass --repo-rev \"$REPO_TOOL_REV\"")

    # Package job: download the product tree, reconstruct it at the product
    # path, run the verify-only packager + explicit read-only verification,
    # and upload images + boot stage + verification log + SHA256SUMS.
    check("actions/download-artifact@v4" in package_sec,
          f"{cfg['file']}: package job does not download the product tree")
    _dl = re.search(r"download-artifact.*?name:\s*([^\n]+)", package_sec, re.S)
    check(bool(_dl) and flavor in _dl.group(1)
          and "github.run_number" in _dl.group(1) and "github.sha" in _dl.group(1)
          and _dl.group(1).strip() in build_sec,
          f"{cfg['file']}: package download name does not match the build artifact")
    check(cfg["product"] in package_sec and cfg["tar"] in package_sec,
          f"{cfg['file']}: package job does not reconstruct {cfg['product']}")
    check(cfg["build_src"] in package_sec,
          f"{cfg['file']}: package job does not run {cfg['build_src']}")
    check("verify-system-img.py" in package_sec and f" {flavor}" in package_sec,
          f"{cfg['file']}: package job does not run verify-system-img.py for {flavor}")
    check(cfg["system_img"] in package_sec,
          f"{cfg['file']}: package job does not verify {cfg['system_img']}")
    check(cfg["verify_log"] in package_sec,
          f"{cfg['file']}: package job writes no {cfg['verify_log']}")
    check("SHA256SUMS" in package_sec and "sha256sum" in package_sec,
          f"{cfg['file']}: package job writes no SHA256SUMS manifest")
    check(cfg["android_out"] in package_sec and cfg["init_out"] in package_sec,
          f"{cfg['file']}: package uploads do not cover {cfg['android_out']} + {cfg['init_out']}")
    check("actions/upload-artifact@v4" in package_sec
          and "if: always()" in package_sec,
          f"{cfg['file']}: package artifact upload is not if: always()")
    _pname = re.search(r"upload-artifact.*?name:\s*([^\n]+)", package_sec, re.S)
    check(bool(_pname) and "github.run_number" in _pname.group(0)
          and "github.sha" in _pname.group(0),
          f"{cfg['file']}: package artifact name lacks run_number/sha")
    _pret = re.search(r"retention-days:\s*(\d+)", package_sec)
    check(bool(_pret) and int(_pret.group(1)) <= 30,
          f"{cfg['file']}: package artifact retention missing or >30 days")

    # No deleted image fixer, bake mode, or local-only input anywhere.
    for bad in DELETED_REFS:
        check(bad not in text, f"{cfg['file']} still references {bad}")

# ci.yml: fast host checks on every push/PR stay the gate; CM package paths
# and the host tools the new tests need are installed there.
ci = WORKFLOWS / "ci.yml"
check(ci.is_file(), ".github/workflows/ci.yml is missing")
if ci.is_file():
    text = read(ci)
    check("pull_request:" in text and "push:" in text,
          "ci.yml does not run on every push/PR")
    for tool in ("busybox-static", "dosfstools", "mtools", "e2fsprogs", "fakeroot"):
        check(tool in text, f"ci.yml host-checks job does not install {tool}")
    check("bash -n" in text and "py_compile" in text,
          "ci.yml lost its shell/python syntax checks")
    check("bash port/tests/run-tests.sh" in text,
          "ci.yml does not run the host tests")
    check("INITRAMFS=" in text and "out/cm7-init" in text,
          "ci.yml initramfs job lost its minimal cm7-init fixture")
    for bad in DELETED_REFS:
        check(bad not in text, f"ci.yml still references {bad}")

# canary.yml: sole push/nightly entry point; calls the reusable workflows and
# assembles the release zips (artifacts only, no publishing).
canary = WORKFLOWS / "canary.yml"
check(canary.is_file(), ".github/workflows/canary.yml is missing")
if canary.is_file():
    text = read(canary)
    if yaml is not None:
        try:
            doc = yaml.safe_load(text)
            on = doc.get("on", doc.get(True, {})) if isinstance(doc, dict) else {}
            check(isinstance(on, dict) and
                  set(on) == {"workflow_dispatch", "schedule", "push"},
                  "canary.yml: must own workflow_dispatch + schedule + push")
        except Exception as e:  # noqa: BLE001 - report as a test failure
            check(False, f"canary.yml: invalid YAML: {e}")
    check("workflow_dispatch:" in text and "schedule:" in text and "push:" in text,
          "canary.yml: lost manual/nightly/push triggers")
    check("push:" in text and "- main" in text and "- patch" in text,
          "canary.yml: push trigger does not cover main and patch")
    check("port/**" in text and ".github/workflows/**" in text,
          "canary.yml: push paths do not cover port/** + .github/workflows/**")
    check("group: canary-${{ github.ref }}" in text,
          "canary.yml: concurrency group must not collide with the called workflows")
    for called in ("kernel.yml", "cm7.yml", "cm6.yml"):
        check(f"uses: ./.github/workflows/{called}" in text,
              f"canary.yml: does not call {called}")
    check("build-release-zips.sh" in text and "retention-days: 14" in text,
          "canary.yml: release job or 14-day artifact retention missing")
    # download-artifact@v4 drops execute bits; both the workflow and the
    # packager must restore +x on the Android init binaries or mkinitramfs fails.
    check("chmod 0755 ci-artifacts/cm7/cm7-init/init "
          "ci-artifacts/cm7/cm7-init/adbd "
          "ci-artifacts/cm6/cm6-init/init" in text,
          "canary.yml: does not restore +x on downloaded init binaries")
    packager = REPO / "port/scripts/build-release-zips.sh"
    check('chmod 0755 "$OUT_BUILD/cm7-init/init" "$OUT_BUILD/cm7-init/adbd" "$OUT_BUILD/cm6-init/init"'
          in read(packager),
          "build-release-zips.sh: does not restore +x on staged init binaries")
    for bad in DELETED_REFS:
        check(bad not in text, f"canary.yml still references {bad}")

# CM9 is parked: no CM9 workflow may appear (host tests only).
check(not (WORKFLOWS / "cm9.yml").exists(),
      ".github/workflows/cm9.yml exists (CM9 is parked; no CM9 workflow)")

# boot-smoke.yml: headless 3Beans boot of canary CM7/CM6 zips with a synthetic
# boot-ROM rig, artifacts only. Must never embed Nintendo boot ROM blobs or
# local paths, and must pin the 3Beans commit in port/pins.sh.
smoke = WORKFLOWS / "boot-smoke.yml"
check(smoke.is_file(), ".github/workflows/boot-smoke.yml is missing")
CI_DIR = PORT / "ci"
for rel in ("boot-smoke-rig.sh", "make-smoke-card.sh", "make-smoke-sd.sh",
            "boot-smoke.lua", "check_shot.py", "ocr_top.py", "verify-smoke.py"):
    check((CI_DIR / rel).is_file(), f"port/ci/{rel} is missing")
if smoke.is_file():
    text = read(smoke)
    if yaml is not None:
        try:
            doc = yaml.safe_load(text)
            on = doc.get("on", doc.get(True, {})) if isinstance(doc, dict) else {}
            check(isinstance(on, dict) and
                  set(on) == {"workflow_run", "workflow_dispatch"},
                  "boot-smoke.yml: triggers must be workflow_run + workflow_dispatch")
        except Exception as e:  # noqa: BLE001 - report as a test failure
            check(False, f"boot-smoke.yml: invalid YAML: {e}")
    check('workflows: ["Canary zips"]' in text,
          "boot-smoke.yml: workflow_run must watch 'Canary zips'")
    check("run-id:" in text and "canary-zips-*" in text,
          "boot-smoke.yml: must download the canary artifact by run id")
    check("if: github.event_name != 'workflow_run' || "
          "github.event.workflow_run.conclusion != 'cancelled'" in text,
          "boot-smoke.yml: resolve job must fail on non-success workflow_run")
    for helper in ("boot-smoke-rig.sh", "make-smoke-card.sh", "make-smoke-sd.sh",
                   "boot-smoke.lua", "verify-smoke.py", "check_shot.py"):
        check(f"port/ci/{helper}" in text,
              f"boot-smoke.yml does not use port/ci/{helper}")
    resolve_sec = text[text.index("  resolve:"):text.index("\n  boot:")]
    pick_sec = resolve_sec[resolve_sec.index("        id: pick"):]
    pick_env, pick_run = pick_sec.split("        run: |\n", 1)
    check("${{ inputs." not in pick_run and "${{" not in pick_run
          and all(k in pick_env for k in ("WORKFLOW_RUN_CONCLUSION: ${{ github.event.workflow_run.conclusion }}",
                                          "CANARY_RUN_ID: ${{ inputs.canary_run_id }}",
                                          "FLAVOR: ${{ inputs.flavor }}",
                                          "MAX_FRAMES: ${{ inputs.max_frames }}"))
          and '[ "$EVENT_NAME" = workflow_run ] && [ "$WORKFLOW_RUN_CONCLUSION" != success ]' in pick_run,
          "boot-smoke.yml resolve step must pass inputs via env:, not interpolate into run:")
    check("--sd \"$SD_IMG\"" in text and "--sd-commit" not in text,
          "boot-smoke.yml must boot a FAT32 --sd image (not --sd-folder/--sd-commit)")
    check("dosfstools" in text and "mtools" in text,
          "boot-smoke.yml must install dosfstools and mtools")
    check("actions/upload-artifact@v4" in text and "retention-days: 14" in text,
          "boot-smoke.yml: evidence upload or retention missing")
    for bad in ("/mnt/", "/media/", "../3Beans", "boot9.bin.bak"):
        check(bad not in text, f"boot-smoke.yml references local/private path {bad}")
    for bad in DELETED_REFS:
        check(bad not in text, f"boot-smoke.yml still references {bad}")

pins = read(PORT / "pins.sh")
check(re.search(r'^THREE_BEANS_COMMIT="[0-9a-f]{40}"$', pins, re.M) is not None,
      "port/pins.sh: THREE_BEANS_COMMIT must be a pinned 40-hex commit")
check('THREE_BEANS_REPO_URL="https://github.com/roastme/3Beans.git"' in pins,
      "port/pins.sh: THREE_BEANS_REPO_URL must point to roastme/3Beans")
check("port/ci/*.sh" in read(ci) and "port/ci/*.py" in read(ci),
      "ci.yml: port/ci scripts must be in the syntax check")

# Owned docs must not advertise the deleted image patchers/helpers or
# image-writing debugfs as a supported route.  (Prose saying a mode is gone,
# e.g. the terminal README's "no --bake mode", is fine and not checked here.)
DOC_DELETED_REFS = (
    "fix-su.sh", "fix-installd.sh", "fix-throttle-services.py",
    "fix-platform-xml-gid.py", "fix-cm6-ime-fullscreen.py",
    "fix-cm7-ime-fullscreen.py", "patch-framework-res.py",
    "install-system-hals.sh", "build-cm6-hals.sh", "build-sensors-hal.sh",
    "build-lights-hal.sh", "build-camera-hal.sh", "debugfs -w",
)
for rel in ("docs/CM6.md", "docs/CM7.md", "docs/DISPLAY.md", "docs/BUILD.md",
            "docs/INSTALL.md", "README.md", "port/userland/terminal/README.md",
            "port/scripts/PATCHES.md"):
    doc = REPO / rel
    check(doc.is_file(), f"{rel} is missing")
    if doc.is_file():
        doc_text = read(doc)
        for bad in DOC_DELETED_REFS:
            check(bad not in doc_text, f"{rel} still references {bad}")

done()

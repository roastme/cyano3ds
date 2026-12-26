#!/usr/bin/env python3
"""GitHub Actions kernel/loader workflow contract.

.github/workflows/kernel.yml is a reusable + manual-dispatch kernel build: it
fetches the pinned Linux 5.11.22 tarball, applies the linux-3ds delta +
Cyano3DS overlay, builds the FIRM loader, kernel and DTBs, and asserts the
built kernel is 5.11.22 (never the old 5.11.0-rc1 base) before uploading the
artifact.  canary.yml owns the push/nightly triggers and calls kernel.yml via
workflow_call, with push paths covering kernel/port script/test/workflow
changes so CI catches them.
"""
import re
from t3ds import *

try:
    import yaml
except ImportError:  # pragma: no cover - depends on host packages
    yaml = None

WF = REPO / ".github/workflows/kernel.yml"
check(WF.is_file(), ".github/workflows/kernel.yml is missing")
if WF.is_file():
    text = read(WF)
    doc = None
    if yaml is not None:
        try:
            doc = yaml.safe_load(text)
            check(isinstance(doc, dict), "kernel.yml: top level is not a mapping")
        except Exception as e:  # noqa: BLE001 - report as a test failure
            check(False, f"kernel.yml: invalid YAML: {e}")
        else:
            # PyYAML 1.1 parses the bare YAML key `on` as boolean True.
            on = doc.get("on", doc.get(True, {})) if isinstance(doc, dict) else {}
            check(isinstance(on, dict), "kernel.yml: `on` trigger is not a mapping")
            check(doc.get("permissions") == {"contents": "read"},
                  "kernel.yml: permissions must be contents: read")
            check("group: kernel" in text and "cancel-in-progress: false" in text,
                  "kernel.yml: concurrency group/cancel settings changed")
            env = doc.get("env", {}) if isinstance(doc, dict) else {}
            check("linux-5.11.22" in env.get("KD", ""),
                  "kernel.yml: KD must point at a linux-5.11.22 tree")
            check("SRC" in env, "kernel.yml: SRC env var is missing")
            jobs = doc.get("jobs", {}) if isinstance(doc, dict) else {}
            check("build" in jobs, "kernel.yml: build job is missing")
            timeouts = [int(m) for m in re.findall(r"timeout-minutes:\s*(\d+)", text)]
            check(bool(timeouts) and all(0 < t <= 120 for t in timeouts),
                  f"kernel.yml: unexpected build timeout(s): {timeouts}")

            # Triggers: reusable via workflow_call + manual dispatch only;
            # canary.yml owns push/nightly so a push never starts duplicate runs.
            check(isinstance(on, dict) and
                  set(on) == {"workflow_call", "workflow_dispatch"},
                  "kernel.yml: triggers must be workflow_call + workflow_dispatch only")
            canary = WF.parent / "canary.yml"
            check(canary.is_file(), "canary.yml is missing (owns push/nightly triggers)")
            if canary.is_file():
                cdoc = yaml.safe_load(read(canary))
                con = cdoc.get("on", cdoc.get(True, {})) if isinstance(cdoc, dict) else {}
                push = con.get("push", {}) if isinstance(con, dict) else {}
                check(isinstance(push, dict), "canary.yml: push trigger is not a mapping")
                check({"main", "patch"}.issubset(set(push.get("branches", []))),
                      "canary.yml: push branches must cover main and patch")
                paths = push.get("paths", [])
                for p in ("port/**", ".github/workflows/**"):
                    check(p in paths, f"canary.yml: push paths omit {p}")
                check("uses: ./.github/workflows/kernel.yml" in read(canary),
                      "canary.yml: does not call kernel.yml")

            # Step order: checkout -> check-deps -> tarball -> delta -> port ->
            # loader -> kernel -> 5.11.22 assert -> upload.
            steps = jobs.get("build", {}).get("steps", []) if "build" in jobs else []
            corpus = "\n".join(
                f"{s.get('name', '')} {s.get('uses', '')} {s.get('run', '')}"
                for s in steps)
            ORDER = (
                "actions/checkout@",
                "check-deps.sh kernel loader",
                "Fetch pinned kernel tarball",
                "apply-linux3ds-delta.sh",
                "apply-kernel-port.sh",
                "build-loader.sh",
                "build-kernel.sh",
                "kernelrelease",
                "actions/upload-artifact@",
            )
            pos = []
            for needle in ORDER:
                i = corpus.find(needle)
                check(i >= 0, f"kernel.yml: step/command missing: {needle}")
                pos.append(i)
            check(all(a < b for a, b in zip(pos, pos[1:])),
                  f"kernel.yml: build step order is wrong (positions {pos})")
            check("LINUX_TARBALL_SHA256" in corpus and "verify_sha256" in corpus,
                  "kernel.yml: pinned kernel tarball is not SHA-256 verified")

            # Version assertion step (5.11.22, never 5.11.0-rc1).
            ver_steps = [s for s in steps
                         if "kernelrelease" in s.get("run", "")]
            check(len(ver_steps) == 1,
                  "kernel.yml: expected one kernel-version assertion step")
            if ver_steps:
                vrun = ver_steps[0]["run"]
                for needle in ("set -euo pipefail",
                               'make -s -C "$KD" kernelrelease',
                               'strings "$KD/vmlinux"',
                               "Linux version 5.11.22",
                               "5.11.0-rc1"):
                    check(needle in vrun,
                          f"kernel.yml: version assertion lacks {needle!r}")
                check("5.11.22*)" in vrun,
                      "kernel.yml: kernelrelease check does not enforce 5.11.22")
                check(vrun.index("Linux version 5.11.22") < vrun.index("5.11.0-rc1"),
                      "kernel.yml: rc1 rejection must follow the 5.11.22 check")

            # SMP/DTB assertion and artifact upload.
            check("CONFIG_NR_CPUS=4" in corpus and "CONFIG_HOTPLUG_CPU=y" in corpus,
                  "kernel.yml: SMP configuration assertion is missing")
            check("fdtget" in corpus and "maxcpus" in corpus,
                  "kernel.yml: DTB bootargs assertion is missing")
            uploads = [s for s in steps
                       if "actions/upload-artifact@" in s.get("uses", "")]
            check(len(uploads) == 1, "kernel.yml: expected one artifact upload step")
            if uploads:
                up = uploads[0].get("with", {})
                check("kernel-loader-" in str(up.get("name", "")),
                      "kernel.yml: upload artifact name lacks kernel-loader-")
                path = str(up.get("path", ""))
                for art in ("out/zImage", "out/*.dtb", "out/*.firm",
                            "out/arm9linuxfw.bin"):
                    check(art in path, f"kernel.yml: artifact path omits {art}")
                ret = up.get("retention-days")
                check(isinstance(ret, int) and 0 < ret <= 14,
                      f"kernel.yml: artifact retention missing or >14 days: {ret}")
                check(up.get("if-no-files-found") == "error",
                      "kernel.yml: upload must fail when no files are found")

            # No local-only paths or stale branch/base references.
            BAD_REFS = ("/mnt/", "sd-staging", "CM7_IMAGE", "--ref patch")
            for bad in BAD_REFS:
                check(bad not in text, f"kernel.yml still references {bad}")

    # Text checks that run even without PyYAML.
    for needle in ("workflow_dispatch:", "workflow_call:", "permissions:",
                   "contents: read", "Linux version 5.11.22", "5.11.0-rc1",
                   "kernelrelease"):
        check(needle in text, f"kernel.yml text lacks {needle!r}")
    check("schedule:" not in text and "push:" not in text,
          "kernel.yml: push/schedule triggers must live in canary.yml only")

done()

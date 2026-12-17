#!/usr/bin/env python3
# fix-throttle-services.py - make an already-built services.jar's
#                            ThrottleService SecurityException-proof
#
# Image-side companion of fix-cm7-throttle.py (see that script for the
# why): ThrottleService.DataRecorder calls
# TelephonyManager.getSubscriberId() during system_server init; on this
# port that throws SecurityException while the phone process is still
# starting, and the uncaught throw crash-loops system_server after any
# watchdog kill.
#
# Transform (baksmali -> smali edit -> smali assemble, tools/*.jar):
# wrap each of the two getSubscriberId() invokes in
# ThrottleService$DataRecorder with a catchall that zeroes the result
# register -- i.e. treat "denied" exactly like a null IMSI, which is
# what the surrounding code already handles (MRU data file in
# getDataFile(), early return in checkForSubscriberId()).  Everything
# else in the jar is reassembled unchanged; the result is verified by
# re-disassembling and requiring the catchalls to be present.
#
# Recognised input: the stock CM7.2 services.jar (the two invoke sites
# present, no catchall yet) or an already-patched jar (idempotent
# no-op).  Anything else is refused, mirroring fix-installd.sh.
#
# Usage:
#   python3 port/scripts/fix-throttle-services.py <image> [<image> ...]
#   <image> may be a bare /system image (/framework/services.jar) or an
#   ext4 partition with the full layout (/system/framework/services.jar).
#   Do NOT run this against a mounted filesystem; unmount first.
#   Requires java and tools/baksmali.jar + tools/smali.jar in the repo.

import os
import re
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent.parent
BAKSMALI = REPO / "tools" / "baksmali.jar"
SMALI = REPO / "tools" / "smali.jar"

DATARECORDER = "com/android/server/ThrottleService$DataRecorder.smali"
INVOKE = "Landroid/telephony/TelephonyManager;->getSubscriberId()Ljava/lang/String;"

# (method, move-result register, exception register, goto label) as
# patched by hand; the
# registers are verified against the disassembly below before use.
SITES = [
    ("checkForSubscriberId", "v0", "v0", "goto_5"),
    ("getDataFile", "v3", "v5", "goto_1b"),
]


def run(*args, **kw):
    return subprocess.run(args, check=True, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, **kw).stdout


def debugfs(image, *cmds, write=False):
    for cmd in cmds:
        run("debugfs", *(["-w"] if write else []), image, "-R", cmd)


def find_path(image):
    for path in ("/framework/services.jar", "/system/framework/services.jar"):
        try:
            out = run("debugfs", image, "-R", "stat %s" % path)
        except subprocess.CalledProcessError:
            continue
        if b"Inode:" in out:
            return path
    raise RuntimeError("no services.jar in image")


def dump(image, path, dest):
    debugfs(image, "dump %s %s" % (path, dest))
    if not os.path.isfile(dest):
        raise RuntimeError("debugfs did not dump %s" % path)


def stat(image, path):
    text = run("debugfs", image, "-R", "stat %s" % path).decode("utf-8", "replace")

    def field(name, base=10):
        m = re.search(r"%s:\s+(\d+)" % name, text)
        if not m:
            raise RuntimeError("cannot read %s of %s from debugfs" % (name, path))
        return int(m.group(1), base)

    return field("Mode", 8), field("User"), field("Group")


def disassemble(dex, outdir):
    run("java", "-jar", str(BAKSMALI), "disassemble", str(dex), "-o", str(outdir))


def method_segment(text, method):
    for part in text.split(".method")[1:]:
        if (" %s(" % method) in part.split("\n", 1)[0]:
            return part.split(".end method", 1)[0]
    return ""


def patch_smali(text):
    """Wrap both getSubscriberId invokes; return (new_text, changed)."""
    # already patched? (labels get renumbered by baksmali, so look for
    # a .catchall in each target method rather than exact label names)
    states = []
    for method, _, _, _ in SITES:
        seg = method_segment(text, method)
        states.append(INVOKE in seg and ".catchall" in seg)
    if all(states):
        return text, False
    if any(states):
        raise RuntimeError("only one getSubscriberId site is wrapped; "
                           "refusing a half-patched jar")
    lines = text.splitlines(keepends=True)
    out = []
    idx = 0
    patched = 0
    current_method = None
    while idx < len(lines):
        line = lines[idx]
        m = re.match(r"\.method .*? (\w+)\(", line)
        if m:
            current_method = m.group(1)
        out.append(line)
        idx += 1
        if INVOKE not in line or current_method is None:
            continue
        site = [s for s in SITES if s[0] == current_method]
        if not site:
            raise RuntimeError("getSubscriberId invoke in unexpected "
                               "method %s; refusing" % current_method)
        _, result_reg, exc_reg, goto_label = site[0]
        # the move-result into result_reg follows the invoke, possibly
        # after a blank line (baksmali emits one)
        blanks = []
        while idx < len(lines) and lines[idx].strip() == "":
            blanks.append(lines[idx])
            idx += 1
        nxt = lines[idx] if idx < len(lines) else ""
        if nxt.strip() != "move-result-object %s" % result_reg:
            raise RuntimeError("%s: expected move-result-object %s after "
                               "invoke, got %r; refusing" %
                               (current_method, result_reg, nxt.strip()))
        # labels are method-scoped (baksmali reuses names across methods)
        method_text = method_segment(text, current_method)
        if (":%s" % goto_label) in method_text or ":catch_0" in method_text \
                or ":try_start_0" in method_text:
            raise RuntimeError("%s: label %s already used; refusing" %
                               (current_method, goto_label))
        # insert try_start before the invoke we just emitted
        out[-1:] = ["    :try_start_0\n", line]
        out.extend(blanks)
        out.append(nxt)
        idx += 1
        out.append("\n")
        out.append("    :try_end_0\n")
        out.append("    goto :%s\n" % goto_label)
        out.append("\n")
        out.append("    :catch_0\n")
        out.append("    move-exception %s\n" % exc_reg)
        out.append("\n")
        out.append("    const/4 %s, 0x0\n" % result_reg)
        out.append("\n")
        out.append("    :%s\n" % goto_label)
        patched += 1

    if patched == 0:
        # already patched? the catchall directive is the marker
        if ".catchall {:try_start_0 .. :try_end_0} :catch_0" in text:
            return text, False
        raise RuntimeError("no getSubscriberId invoke found; refusing")

    # add the .catchall directive at the end of each patched method
    text2 = "".join(out)
    for method, _, _, _ in SITES:
        text2 = text2.replace(
            "    goto :goto_4\n.end method\n" if method == "checkForSubscriberId"
            else "    goto :goto_1a\n.end method\n",
            ("    goto :goto_4\n" if method == "checkForSubscriberId"
             else "    goto :goto_1a\n") +
            "\n    .catchall {:try_start_0 .. :try_end_0} :catch_0\n.end method\n",
            1)
    if ".catchall {:try_start_0 .. :try_end_0} :catch_0" not in text2:
        raise RuntimeError("could not place .catchall directives; refusing")
    return text2, True


def patch_jar(jar_in, jar_out, work):
    with zipfile.ZipFile(jar_in) as z:
        names = z.namelist()
        dex_bytes = z.read("classes.dex")
    dex = work / "classes.dex"
    dex.write_bytes(dex_bytes)

    smali_dir = work / "smali"
    disassemble(dex, smali_dir)
    target = smali_dir / DATARECORDER
    if not target.is_file():
        raise RuntimeError("ThrottleService DataRecorder not in jar; refusing")
    text = target.read_text()
    new_text, changed = patch_smali(text)
    if not changed:
        return False
    target.write_text(new_text)

    new_dex = work / "classes-new.dex"
    run("java", "-jar", str(SMALI), "assemble", "-a", "10", "-o",
        str(new_dex), str(smali_dir))

    # verify: reassemble disassembles with a catchall over each
    # getSubscriberId invoke (labels are renumbered by baksmali, so
    # match per-method, not by label name)
    verify_dir = work / "verify"
    disassemble(new_dex, verify_dir)
    vtext = (verify_dir / DATARECORDER).read_text()
    for method, _, _, _ in SITES:
        seg = ""
        for part in vtext.split(".method")[1:]:
            if (" %s(" % method) in part.split("\n", 1)[0]:
                seg = part.split(".end method", 1)[0]
                break
        if INVOKE not in seg or ".catchall" not in seg:
            raise RuntimeError("verification failed: %s has no catchall "
                               "over getSubscriberId after reassembly"
                               % method)

    with zipfile.ZipFile(jar_in) as zin, \
            zipfile.ZipFile(jar_out, "w", zipfile.ZIP_DEFLATED) as zout:
        for item in zin.infolist():
            data = new_dex.read_bytes() if item.filename == "classes.dex" \
                else zin.read(item.filename)
            zout.writestr(item, data)
    _ = names
    return True


def patch_image(image, work):
    path = find_path(image)
    jar = work / "services.jar"
    dump(image, path, jar)
    mode, uid, gid = stat(image, path)

    jar_new = work / "services-new.jar"
    changed = patch_jar(jar, jar_new, work / "jar")
    if not changed:
        print("fix-throttle-services: %s: already patched [%s]" %
              (image, path), flush=True)
        return

    debugfs(image, "rm %s" % path, "write %s %s" % (jar_new, path), write=True)
    debugfs(image, "sif %s mode 0100%03o" % (path, mode & 0o7777),
            "sif %s uid %d" % (path, uid),
            "sif %s gid %d" % (path, gid), write=True)

    check = work / "services-check.jar"
    dump(image, path, check)
    if check.read_bytes() != jar_new.read_bytes():
        raise RuntimeError("verification failed: jar bytes differ")
    print("fix-throttle-services: %s: ThrottleService getSubscriberId "
          "calls wrapped [%s]" % (image, path), flush=True)


def main() -> int:
    if len(sys.argv) < 2:
        print("usage: fix-throttle-services.py <image> [<image> ...]",
              file=sys.stderr)
        return 2
    for tool in (BAKSMALI, SMALI):
        if not tool.is_file():
            print("missing %s (run port/scripts/build-baksmali-jar.sh / "
                  "build-smali-jar.sh)" % tool, file=sys.stderr)
            return 2
    failed = 0
    with tempfile.TemporaryDirectory(prefix="fix-throttle-") as td:
        base = Path(td)
        for i, image in enumerate(sys.argv[1:]):
            work = base / ("img%d" % i)
            work.mkdir()
            (work / "jar").mkdir()
            try:
                patch_image(image, work)
            except Exception as exc:
                failed += 1
                print("fix-throttle-services: %s: FAILED: %s" %
                      (image, exc), file=sys.stderr, flush=True)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())

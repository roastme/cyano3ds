"""Shared helpers for the port's tests (after Android3DS/Octoblimp's
scripts/test_*.py): every test is a plain script that collects failures and
exits non-zero with a list of them, so run-tests.sh can run them all.

Environment:
  KERNEL_TREE  the linux-5.11.22 tree the port is applied to
               (default: <repo>/../scratch/p3ds/src/linux-5.11.22 if present,
               else CWD; tests that need it skip without it).
  INITRAMFS    a built initramfs.cpio.gz to inspect (optional).
"""
import os
import pathlib
import shutil
import subprocess
import sys

PORT = pathlib.Path(__file__).resolve().parent.parent
REPO = PORT.parent
SCRIPTS = PORT / "scripts"
USERLAND = PORT / "userland"
INITRAMFS_SRC = PORT / "initramfs"
_local_kernel = REPO.parent / "scratch/p3ds/src/linux-5.11.22"
KERNEL_TREE = pathlib.Path(os.environ.get("KERNEL_TREE") or
                           (_local_kernel if (_local_kernel / "Makefile").is_file()
                            else pathlib.Path("")))

_failures = []
_name = pathlib.Path(sys.argv[0]).stem


def check(cond, message):
    if not cond:
        _failures.append(message)
    return cond


def read(path):
    return pathlib.Path(path).read_text(encoding="utf-8", errors="replace")


def norm(text):
    """Collapse whitespace, so artifact checks ignore an init script's wrapping."""
    return " ".join(text.split())


def heredoc(text, name, contains=None):
    """Body of the  cat > /bin/NAME <<'TAG' ... TAG  block in an init script.

    With ``contains``, return the first matching block whose body contains
    that text (init scripts may emit the same helper more than once).
    """
    marker = f"cat > /bin/{name} <<'"
    pos = 0
    while True:
        try:
            i = text.index(marker, pos) + len(marker)
        except ValueError:
            if contains is None:
                raise
            return None
        tag = text[i:text.index("'", i)]
        start = text.index("\n", i) + 1
        end = text.index("\n" + tag + "\n", start)
        body = text[start:end + 1]
        if contains is None or contains in body:
            return body
        pos = end + len(tag) + 2


def skip(reason):
    print(f"{_name}: SKIP ({reason})")
    sys.exit(0)


def have(tool):
    return shutil.which(tool) is not None


def run(cmd, **kw):
    if "input" not in kw:
        kw.setdefault("stdin", subprocess.DEVNULL)
    return subprocess.run(cmd, capture_output=True, text=True, **kw)


def done():
    if _failures:
        print(f"{_name}: FAIL")
        for f in _failures:
            print(f"  - {f}")
        sys.exit(1)
    print(f"{_name}: OK")
    sys.exit(0)

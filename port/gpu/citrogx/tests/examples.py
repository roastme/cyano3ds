"""Run the four host examples and check the output and error paths."""

import struct
import subprocess
import sys
import tempfile
from pathlib import Path


def run(name, *args, expected=0):
    result = subprocess.run(
        [Path(sys.argv[1]) / name, *args], capture_output=True, text=True, timeout=30
    )
    if result.returncode != expected or (not expected and result.stderr):
        sys.exit(f"{name} {args}: exit {result.returncode}, expected {expected}\n{result.stderr}")


with tempfile.TemporaryDirectory() as folder:
    picture = Path(folder) / "example.png"
    for steps, scale in [("-1", "1"), ("1x", "1"), ("0", "1"), ("1", "0"), ("1", "65536")]:
        run("triangle", steps, picture, scale, expected=2)
    if picture.exists():
        sys.exit("Invalid arguments produced a picture.")
    run("triangle", "1", folder, expected=1)
    for example in ["triangle", "cube", "materials", "effects"]:
        scale = 2 if example == "effects" else 1
        run(example, "2", picture, str(scale), "R")
        with picture.open("rb") as f:
            header = f.read(24)
        if header[:8] != b"\x89PNG\r\n\x1a\n" or struct.unpack(">II", header[16:24]) != (
            400 * scale, 240 * scale
        ):
            sys.exit(f"{example}: invalid PNG or dimensions")
        picture.unlink()
        print(f"PASS {example}")

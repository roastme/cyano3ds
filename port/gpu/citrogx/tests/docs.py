"""Check that the images work as separate files on GitHub."""

import re
import sys
from pathlib import Path
from xml.etree import ElementTree

root = Path(__file__).resolve().parents[1]
errors = []
for image in (root / "docs").rglob("*.svg"):
    try:
        ElementTree.parse(image)
    except ElementTree.ParseError as error:
        errors.append(f"{image.relative_to(root)}: {error}")

for page in [*root.glob("*.md"), *(root / "docs/book").glob("*.md")]:
    for link in re.finditer(r'!\[[^\]]*\]\(([^)]+)\)|\b(?:src|srcset)="([^"]+)"', page.read_text()):
        path = link[1] or link[2]
        if not path.startswith(("http:", "https:")) and not (page.parent / path).is_file():
            errors.append(f"{page.relative_to(root)}: missing {path}")

if errors:
    sys.exit("\n".join(errors))

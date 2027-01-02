#!/usr/bin/env python3
"""Fail when the UI uses a character the pen font cannot draw.

The device draws app text with HarmonyOS Sans SC. A character outside the
font's cmap renders as a blank box, so every non-ASCII character in app/src
must appear in tools/pen-font-codepoints.txt (measured on the device).
"""
import pathlib
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
RANGES = ROOT / "tools" / "pen-font-codepoints.txt"


def load():
    ok = set()
    for line in RANGES.read_text(encoding="utf-8").splitlines():
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        if "-" in line:
            a, b = line.split("-", 1)
            ok.update(range(int(a, 16), int(b, 16) + 1))
        else:
            ok.add(int(line, 16))
    return ok


def main():
    supported = load()
    bad = {}
    for path in sorted((ROOT / "app" / "src").rglob("*")):
        if path.suffix not in {".vue", ".ts"} or not path.is_file():
            continue
        for number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
            for ch in line:
                code = ord(ch)
                if code > 0x7F and code not in supported:
                    bad.setdefault((path.relative_to(ROOT).as_posix(), number), set()).add(ch)
    if not bad:
        print(f"Glyph check passed: every UI character is in the pen font ({len(supported)} codepoints).")
        return 0
    print("Unsupported characters for the pen font:")
    for (name, number), chars in sorted(bad.items()):
        listed = " ".join(f"U+{ord(c):04X} {c!r}" for c in sorted(chars))
        print(f"  {name}:{number}: {listed}")
    return 1


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
"""Increment the ZAAGBAKER version (patch by default)."""

import argparse
from pathlib import Path
import re


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("part", nargs="?", choices=("major", "minor", "patch"), default="patch")
    args = parser.parse_args()
    path = Path(__file__).resolve().parents[1] / "src/version.h"
    text = path.read_text(encoding="utf-8")
    pattern = r'(inline constexpr char kVersion\[\] = ")(0|[1-9]\d*)\.(0|[1-9]\d*)\.(0|[1-9]\d*)(";)'
    matches = list(re.finditer(pattern, text))
    if len(matches) != 1:
        parser.error("expected exactly one semantic version in " + str(path))
    match = matches[0]
    version = [int(match.group(i)) for i in range(2, 5)]
    index = {"major": 0, "minor": 1, "patch": 2}[args.part]
    version[index] += 1
    version[index + 1:] = [0] * (2 - index)
    updated = ".".join(map(str, version))
    path.write_text(text[:match.start(2)] + updated + text[match.end(4):], encoding="utf-8")
    print(updated)


if __name__ == "__main__":
    main()

#!/usr/bin/env python3
"""Writes a new random build identifier (six hex digits) as a C++ header. Run on every build."""

import argparse
from pathlib import Path
import secrets


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output")
    args = parser.parse_args()
    build_id = secrets.token_hex(3).upper()
    Path(args.output).parent.mkdir(parents=True, exist_ok=True)
    Path(args.output).write_text(
        "// Generated on every build by cmake/build_id.py. Do not edit.\n"
        "#pragma once\n"
        "namespace zaagbaker {\n"
        f'inline constexpr char kBuildId[] = "{build_id}";\n'
        "}  // namespace zaagbaker\n",
        encoding="utf-8",
    )


if __name__ == "__main__":
    main()

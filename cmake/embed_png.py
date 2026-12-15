#!/usr/bin/env python3
"""Embed the PNG assets in portable C++, so the plugin can decode them at runtime."""
import pathlib
import sys

output = pathlib.Path(sys.argv[1])
root = pathlib.Path(sys.argv[2]) if len(sys.argv) > 2 else None
files = sorted(root.glob('*.png'), key=lambda p: p.name) if root else []
output.parent.mkdir(parents=True, exist_ok=True)
with output.open('w', encoding='ascii', newline='\n') as out:
    out.write('// Generated from src/ui/assets/*.png by cmake/embed_png.py. Do not edit.\n')
    out.write('#pragma once\n\n#include <cstddef>\n\n')
    out.write('namespace zaagbaker::ui {\n\n')
    out.write('struct EmbeddedPng {\n  const char* name;\n  const unsigned char* data;\n  std::size_t size;\n};\n\n')
    for index, path in enumerate(files):
        data = path.read_bytes()
        out.write('inline constexpr unsigned char kPng%d[] = {' % index)
        for start in range(0, len(data), 32):
            out.write('\n' + ','.join(str(b) for b in data[start:start + 32]) + ',')
        if not data:
            out.write('0')
        out.write('\n};\n')
    out.write('\ninline constexpr EmbeddedPng kEmbeddedPngs[] = {\n')
    for index, path in enumerate(files):
        out.write('    {"%s", kPng%d, sizeof(kPng%d)},\n' % (path.stem, index, index))
    if not files:
        out.write('    {nullptr, nullptr, 0},\n')
    out.write('};\n\n}  // namespace zaagbaker::ui\n')

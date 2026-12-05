#!/usr/bin/env python3
"""Embed the wavetable file in portable C++. Without an input file the build carries no data."""
import pathlib
import sys

output = pathlib.Path(sys.argv[1])
data = pathlib.Path(sys.argv[2]).read_bytes() if len(sys.argv) > 2 else b''
if data and not data.startswith(b'ZGWT'):
    raise SystemExit('Not a wavetable file: %s' % sys.argv[2])
output.parent.mkdir(parents=True, exist_ok=True)
with output.open('w', encoding='ascii', newline='\n') as out:
    out.write('#include <cstddef>\nnamespace zaagbaker {\nnamespace {\nconst unsigned char kData[] = {')
    for start in range(0, len(data), 32):
        out.write('\n' + ','.join(str(b) for b in data[start:start + 32]) + ',')
    if not data:
        out.write('0')
    out.write('\n};\n}\nconst unsigned char* embedded_wavetables(std::size_t& size) { size = %d; return kData; }\n}\n'
              % len(data))

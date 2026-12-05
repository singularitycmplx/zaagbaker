#!/usr/bin/env python3
"""Embed the distributable factory library in portable C++ without a runtime archive dependency."""
import pathlib
import sys

output = pathlib.Path(sys.argv[1])
root = pathlib.Path(sys.argv[2]) if len(sys.argv) > 2 else None
files = sorted((p for p in root.rglob('*') if p.is_file()), key=lambda p: p.relative_to(root).as_posix()) if root else []
if root and not any(p.suffix == '.zgbkr' for p in files):
    raise SystemExit('Factory library has no presets: %s' % root)
output.parent.mkdir(parents=True, exist_ok=True)
with output.open('w', encoding='ascii', newline='\n') as out:
    out.write('#include "ui/factory_assets.h"\nnamespace zaagbaker::ui {\nnamespace {\n')
    for index, path in enumerate(files):
        data = path.read_bytes()
        chunks = [data[i:i + 8192] for i in range(0, len(data), 8192)] or [b'']
        for part, chunk in enumerate(chunks):
            out.write('static const uint8_t d%d_%d[] = {' % (index, part))
            for start in range(0, len(chunk), 32):
                out.write('\n' + ','.join(str(b) for b in chunk[start:start + 32]) + ',')
            if not chunk:
                out.write('0')
            out.write('\n};\n')
        out.write('static const FactoryAssetPart p%d[] = {' % index)
        for part, chunk in enumerate(chunks):
            out.write('{d%d_%d,%d},' % (index, part, len(chunk)))
        out.write('};\n')
    if not files:
        out.write('}\nconst FactoryAsset* factory_assets(std::size_t& count) { count = 0; return nullptr; }\n}\n')
        sys.exit(0)
    out.write('static const FactoryAsset assets[] = {\n')
    for index, path in enumerate(files):
        # UTF-8 encoded path as portable ASCII hex escapes; each escape terminates explicitly.
        path_bytes = path.relative_to(root).as_posix().encode('utf-8')
        name = ''.join('\\%03o' % b for b in path_bytes)
        out.write('{"%s",p%d,sizeof(p%d)/sizeof(p%d[0])},\n' % (name, index, index, index))
    out.write('};\n}\nconst FactoryAsset* factory_assets(std::size_t& count) { count = sizeof(assets)/sizeof(assets[0]); return assets; }\n}\n')

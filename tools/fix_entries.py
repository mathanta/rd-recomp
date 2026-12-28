#!/usr/bin/env python3
"""Run after every recompile: add dispatch cases for function start addresses
the recompiler emitted but left out of main_output.cpp's switch."""
import glob, re, sys
root = sys.argv[1]
main = root + '/main_output.cpp'
text = open(main).read()
cases = {int(x, 16) for x in re.findall(r'case 0x([0-9A-F]{8}):', text)}
add = {}
for f in sorted(glob.glob(root + '/output_*.cpp')):
    name = None
    for line in open(f):
        m = re.match(r'void (\w+)\(CPUContext& ctx\) \{', line)
        if m:
            name = m[1]
            continue
        m = re.search(r'if \(ctx\.pc != 0x([0-9A-F]{8})\) \{', line)
        if m and name:
            if int(m[1], 16) not in cases:
                add.setdefault(int(m[1], 16), name)
            name = None
marker = '        switch (target) {\n'
assert text.count(marker) == 1
lines = ''.join(f'            case 0x{a:08X}: {n}(ctx); break;\n' for a, n in sorted(add.items()))
open(main, 'w').write(text.replace(marker, marker + lines))
print('added', len(add))

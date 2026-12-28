#!/usr/bin/env python3
"""Run after every recompile: postgen.py <port folder>.
Applies our fixes to export-aurora (contains no game data itself)."""
import glob, os, re, subprocess, sys
root = sys.argv[1]
out = root + '/export-aurora'

# Game functions replaced outright: address -> (return value or None, why).
STUBS = {
    0x803257F0: (1, 'SCGetAspectRatio: the screen is 16:9'),
    0x80318878: (None, 'DCInvalidateRange: no data cache to flush on PC'),
    0x803188A4: (None, 'DCFlushRange: no data cache to flush on PC'),
    0x803188D4: (None, 'DCStoreRange: no data cache to flush on PC'),
    0x80318904: (None, 'DCFlushRangeNoSync: no data cache to flush on PC'),
    0x802C963C: (1, 'BTA_DmIsDeviceUp: no Bluetooth adapter is emulated; do not wait for it'),
    0x80342950: (3, 'WUDGetStatus: report the Wii Remote system as ready (none connected)'),
}

done = set()
for f in glob.glob(out + '/output_*.cpp'):
    text = open(f).read()
    text = re.sub(r'(?m)^[ \t]*(\+\+ctx\.inst_count;|if \(\(ctx\.inst_count % 10000000\) == 0\).*)\n', '', text)
    # The recompiler leaves CR0 unset after andis. (it does set it for andi.).
    text = re.sub(r'(?m)^(    ctx\.gpr\[(\d+)\] = [^\n]*; // andis\.\n)(?!    ctx\.cr\[0\])',
                  lambda m: m[1] + ''.join('    ctx.cr[0].%s = ((int32_t)ctx.gpr[%s] %s 0);\n' % (k, m[2], o)
                                           for k, o in (('lt', '<'), ('gt', '>'), ('eq', '=='))), text)
    for addr, (value, why) in STUBS.items():
        # The recompiler can emit the same code in several functions, so patch
        # at the first instruction wherever it appears.
        result = '' if value is None else f'ctx.gpr[3] = {value}; '
        line = f'    {result}ctx.pc = ctx.lr; return;  // stub: {why}\n'
        text, n = re.subn(r'(?m)^    // 0x%08X: [0-9A-F]{8}\n(?!    .*// stub: )' % addr,
                          lambda m: m[0] + line, text)
        if n:
            done.add(addr)
    # End of frame (802355D4): report the retrace count around its wait, so a
    # late frame does not sit out another retrace (main_aurora.cpp).
    if '\nloc_80235658: ;\n' in text and 'por_frame_wait' not in text:
        for label, after in (('80235658', 0), ('80235684', 1)):
            text, n = re.subn(r'(?m)^loc_%s: ;\n' % label, lambda m: m[0] +
                              '    por_frame_wait(ctx.mmu.read32(ctx.gpr[13] + -22140), %d);\n' % after, text)
            assert n == 1, (label, n)
        text = re.sub(r'(?m)^void ', 'extern "C" void por_frame_wait(uint32_t, int);\n\nvoid ', text, count=1)
    if 'por_frame_wait(ctx' in text:
        done.add('frame')
    open(f, 'w').write(text)
missing = set(STUBS) - done
assert 'frame' in done, 'end-of-frame hook not applied'
assert not missing, [hex(a) for a in missing]
subprocess.run([sys.executable, '-I', '-X', 'utf8', root + '/tools/fix_entries.py', out], check=True)
print('stubs applied:', len(done))

#!/usr/bin/env python3
"""Turn dispatch_pc's 93,000-case switch into a lookup table. MSVC leaves a function
that big unoptimized and compiles the switch into a chain of comparisons. Run after
fastdispatch.py; safe to run twice. Undo: restore main_output.cpp."""
import re, sys
path = sys.argv[1] + '/export-aurora/main_output.cpp'
s = open(path).read()
if 'g_dispatch[]' in s:
    sys.exit(0)
a = s.index('#pragma inline_depth(0)\nstatic void dispatch_pc(')
b = s.index('#pragma inline_depth()\n', a) + len('#pragma inline_depth()\n')
body = s[a:b]
case = re.compile(r'[ \t]*case (0x[0-9A-F]{8}): ([A-Za-z_]\w*)\(ctx\); (ctx\.pc = ctx\.lr; )?break;\n')
# the replaced system calls also return to their caller
entries = [(p, f if not ret else '[](nwii::runtime::CPUContext& c) { %s(c); c.pc = c.lr; }' % f)
           for p, f, ret in case.findall(body)]
assert len(entries) == len(re.findall(r'^[ \t]*case ', body, re.M)), 'a case has another shape'
pcs = [int(p, 16) for p, _ in entries]
assert all(p % 4 == 0 for p in pcs) and len(set(pcs)) == len(pcs)
# What the default label did, unchanged.
d = body.index('default: {') + len('default: {')
depth, i = 1, d
while depth:
    depth += {'{': 1, '}': -1}.get(body[i], 0)
    i += 1
fallback = body[d:i - 1]
assert 'find_func' in fallback and 'interpret_step' in fallback
table = ''.join('    {%s, %s},\n' % e for e in entries)
new = '''struct DispatchEntry { uint32_t pc; void (*fn)(nwii::runtime::CPUContext&); };
static const DispatchEntry g_dispatch[] = {
''' + table + '''};

static void dispatch_pc(nwii::runtime::CPUContext& ctx, uint32_t target) {
    static const std::vector<void (*)(nwii::runtime::CPUContext&)> flat = [] {
        uint32_t top = 0;
        for (const auto& e : g_dispatch) top = std::max(top, e.pc);
        std::vector<void (*)(nwii::runtime::CPUContext&)> v((top - 0x80000000u) / 4 + 1, nullptr);
        for (const auto& e : g_dispatch) v[(e.pc - 0x80000000u) / 4] = e.fn;
        return v;
    }();
    const uint32_t at = (target - 0x80000000u) / 4;
    if ((target & 3) == 0 && at < flat.size() && flat[at]) {
        flat[at](ctx);
        return;
    }''' + fallback.rstrip() + '''
}
'''
open(path, 'w').write(s[:a] + new + s[b:])
print('patched', len(entries), 'entries')

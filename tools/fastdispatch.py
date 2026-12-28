#!/usr/bin/env python3
"""Replace run_game's one-by-one function search (15,038 entries, in a function MSVC
leaves unoptimized because of setjmp) with a binary search. Same answer as before:
the first entry in table order that contains the address. Safe to run twice."""
import re, sys
path = sys.argv[1] + '/export-aurora/main_output.cpp'
s = open(path).read()
def outline(s):
    # The big switch moves out of run_game: setjmp there keeps MSVC from optimizing
    # it. No inlining inside, or 15,000 functions get pulled into one.
    if 'static void dispatch_pc(' in s:
        return s
    a = s.index('        switch (target) {', s.index('extern "C" void run_game('))
    b = s.index('      } else {\n          continue;', a)
    body = s[a:b].rstrip()
    s = s[:a] + '        dispatch_pc(ctx, target);\n' + s[b:]
    at = s.index('extern "C" void run_game(')
    fn = ('#pragma inline_depth(0)\n'
          'static void dispatch_pc(nwii::runtime::CPUContext& ctx, uint32_t target) {\n'
          + body + '\n}\n#pragma inline_depth()\n\n')
    return s[:at] + fn + s[at:]

if 'find_func' in s:
    open(path, 'w').write(outline(s))
    sys.exit(0)
loop = re.search(r'[ \t]*for \(const auto& fb : g_func_bounds\) \{.*?\n[ \t]*break;\n[ \t]*\}\n[ \t]*\}\n', s, re.S)
assert loop, 'search loop not found'
s = s[:loop.start()] + '''                if (const FuncBound* fb = find_func(target)) {
                    ctx.pc = target;
                    fb->func(ctx);
                    found = true;
                }
''' + s[loop.end():]
helper = '''// Entries are sorted by start and some overlap, so search the running maximum of
// the ends: the first entry that ends past the address is the first that can hold it.
static const FuncBound* find_func(uint32_t target) {
    static const std::vector<uint32_t> reach = [] {
        std::vector<uint32_t> v;
        uint32_t top = 0;
        for (const auto& fb : g_func_bounds) {
            if (fb.start == 0) break;
            if (fb.end > top) top = fb.end;
            v.push_back(top);
        }
        return v;
    }();
    const auto it = std::upper_bound(reach.begin(), reach.end(), target);
    if (it == reach.end()) return nullptr;
    const FuncBound& fb = g_func_bounds[it - reach.begin()];
    return fb.start <= target ? &fb : nullptr;
}

'''
at = s.index('extern "C" void run_game(')
s = s[:at] + '#include <algorithm>\n#include <vector>\n' + helper + s[at:]
open(path, 'w').write(outline(s))
print('patched', path)

#!/usr/bin/env python3
# Turn sampler output into a flat profile: python3 report.py <unstripped kek> <prof.bin> [toolchain bin dir]
import struct, subprocess, sys, bisect, collections, os

REPO = os.path.join(os.path.realpath(os.path.join(os.path.dirname(__file__), '..', '..')), '')  # stripped from source paths
elf, data = sys.argv[1], sys.argv[2]
tc = sys.argv[3] if len(sys.argv) > 3 else ''
nm = os.path.join(tc, 'arm-linux-nm'); a2l = os.path.join(tc, 'arm-linux-addr2line')
syms = []
for line in subprocess.run([nm, '-C', '--defined-only', '-n', elf], capture_output=True, text=True).stdout.splitlines():
    p = line.split(' ', 2)
    if len(p) == 3 and p[1] in 'tTwW':
        syms.append((int(p[0], 16) & ~1, p[2]))
addrs = [s[0] for s in syms]
raw = open(data, 'rb').read()
pcs = [struct.unpack_from('<II', raw, i)[0] for i in range(0, len(raw) - 7, 8)]
total = len(pcs)
def fn(a):
    i = bisect.bisect_right(addrs, a) - 1
    return syms[i][1] if i >= 0 else '?'
by_fn = collections.Counter(fn(a) for a in pcs)
print(f'{total} samples\n\n== by function (after LTO inlining)')
for f, c in by_fn.most_common(30):
    print(f'{100*c/total:6.2f}%  {c:6d}  {f[:110]}')
# source lines: innermost inlined location of each hot address (addr2line -a -f -i: addr, then func/loc pairs)
top = collections.Counter(pcs).most_common(600)
cnt = dict(top)
out = subprocess.run([a2l, '-e', elf, '-C', '-f', '-i', '-a'] + [hex(a) for a, _ in top], capture_output=True, text=True).stdout.splitlines()
lines = collections.Counter(); k = 0
while k < len(out):
    if out[k].startswith('0x'):
        a = int(out[k], 16)
        if k + 2 < len(out):
            lines[f"{out[k+2].split(' (')[0].replace(REPO, '')}  [{out[k+1][:60]}]"] += cnt[a]
        k += 1
        while k < len(out) and not out[k].startswith('0x'): k += 1
    else: k += 1
print('\n== hottest source lines (innermost inlined location)')
for l, c in lines.most_common(45):
    print(f'{100*c/total:6.2f}%  {l}')
# callers (from LR) of selected functions
lrs = [struct.unpack_from('<II', raw, i)[1] for i in range(0, len(raw) - 7, 8)]
for want in sys.argv[4:]:
    callers = collections.Counter(fn(lr & ~1) for pc, lr in zip(pcs, lrs) if want in fn(pc))
    print(f'\n== callers of {want}')
    for f, c in callers.most_common(6): print(f'{c:6d}  {f[:100]}')

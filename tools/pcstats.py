# Counts what the exported p-code uses: opcodes, CALLOTHER userops (by name), register
# (offset,size) pairs, and the x86 mnemonics behind each CALLOTHER.
# usage: python -I pcstats.py <pcode dir>
import sys, collections, os
d = sys.argv[1]
users = {}
for l in open(os.path.join(d, 'userops.tsv')):
    i, n = l.rstrip('\n').split('\t')
    users[i] = n
regnames = {}
for l in open(os.path.join(d, 'regs.tsv')):
    p = l.rstrip('\n').split('\t')
    if len(p) >= 3:
        regnames[(p[1].lower().lstrip('0x') or '0', p[2])] = p[0]
ops = collections.Counter(); uo = collections.Counter(); regs = collections.Counter()
uomn = collections.defaultdict(collections.Counter); mn = ''
for line in open(os.path.join(d, 'pcode.txt'), encoding='utf-8', errors='replace'):
    # "F " = function header, "I " = instruction header (INT_*/FLOAT_* ops also start with I/F)
    if line.startswith('F '):
        continue
    if line.startswith('I '):
        parts = line.split(' ', 4)
        mn = parts[3].split(' ')[0].rstrip('\n') if len(parts) > 3 else ''
        continue
    t = line.split()
    if not t:
        continue
    ops[t[0]] += 1
    for a in t[1:]:
        if a.startswith('r:'):
            regs[a] += 1
    if t[0] == 'CALLOTHER':
        # first input after the output (if any) is the userop constant
        for a in t[1:]:
            if a.startswith('c:'):
                k = str(int(a.split(':')[1], 16))
                uo[users.get(k, k)] += 1
                uomn[users.get(k, k)][mn] += 1
                break
print('== opcodes'); [print(f'{n:>10} {k}') for k, n in ops.most_common()]
print('== userops'); [print(f'{n:>10} {k}  <- {dict(uomn[k].most_common(4))}') for k, n in uo.most_common()]
print('== registers'); [print(f'{n:>10} {k}') for k, n in regs.most_common()]

#!/usr/bin/env python3
"""Makes C of palettes.py's output: packpal.py palettes.bin > palettes.c

A set's foreground rows are its usual pens but for the last, so only that is kept. Its background rows that are
as good as equal are there only once."""
import sys
with open(sys.argv[1], 'rb') as f:
    b = f.read()
w = [b[i] << 8 | b[i + 1] for i in range(0, len(b), 2)]
SETS, SET = 30, 7 + 16 * 7 + 16 * 8
def apart(a, b): return sum(abs((x >> i & 15) - (y >> i & 15)) for x, y in zip(a, b) for i in (0, 4, 8))


rows, index, bobs, last = [], [], [], []
for n in range(SETS):
    s = w[n * SET:][:SET]
    bobs += s[:7]
    own = []                            # the set's rows. An index with bit 7 is the row's first use
    for k in range(16):
        assert s[7 + k * 7:][:6] == s[:6], 'a foreground row with steady pens of its own'
        last.append(s[7 + k * 7 + 6])
    for k in range(16):
        r = s[7 + 16 * 7 + k * 8:][1:8]  # without its black
        same = [i for i, q in enumerate(own) if apart(q, r) <= (0 if n in w[SETS * SET + 16:-1] else 1)]  # a graded sky is exact
        index.append(same[0] if same else len(own) | 0x80)
        if not same: own.append(r)
    rows += own
put = lambda name, v: print('const unsigned short %s[] = {%s};' % (name, ','.join(map(str, v))))
put('set_bob', bobs)
put('fg_last', last)
print('const unsigned char set_rows[] = {%s};' % ','.join(map(str, index)))
put('bg_rows', sum(rows, []))
put('hud_pens', w[SETS * SET:][:16])
print('const unsigned long sky_sets = %d;' % sum(1 << n for n in w[SETS * SET + 16:-1]))

#!/usr/bin/env python3
"""Makes C of palettes.py's output, with equal rows only once: packpal.py palettes.bin > palettes.c"""
import sys
b = open(sys.argv[1], 'rb').read()
w = [b[i] << 8 | b[i + 1] for i in range(0, len(b), 2)]
SETS, SET = 30, 7 + 16 * 7 + 16 * 8
rows, index, bobs = {7: [], 8: []}, [], []
for n in range(SETS):
    s = w[n * SET:][:SET]
    bobs += s[:7]
    for size, first in ((7, 7), (8, 7 + 16 * 7)):
        for k in range(16):
            r = s[first + k * size:][:size]
            if r not in rows[size]: rows[size].append(r)
            index.append(rows[size].index(r))
put = lambda name, v: print('const unsigned short %s[] = {%s};' % (name, ','.join(map(str, v))))
put('set_bob', bobs)
put('set_rows', index)
put('rows_fg', sum(rows[7], []))
put('rows_bg', sum(rows[8], []))
put('hud_pens', w[SETS * SET:])

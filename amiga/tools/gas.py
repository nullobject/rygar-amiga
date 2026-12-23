#!/usr/bin/env python3
"""Turns the project's vasm (Motorola syntax) sources into what GNU as --mri takes.

usage: gas.py out.s in.s...

Several files become one, so what they export to each other needs no names.
"""
import re, sys


def convert(texts, keep_exports=False):
    out = []
    for t in texts:
        for l in t.split('\n'):
            w = l.split()
            if w[:1] == ['section']: l = '\tsection .bss' if 'bss' in l else '\tsection .text'
            elif w[:1] in (['xdef'], ['xref']) and not keep_exports: l = ''
            out.append(l)
    scope, res = 0, []                          # .x labels belong to the last global one
    for l in out:
        if re.match(r'[A-Za-z_]\w*:', l): scope += 1
        if 'section' not in l:
            l = re.sub(r'(?<![\w$)])\.(\w+)(?=[:,\s]|$)', lambda m: 'z%d_%s' % (scope, m.group(1)), l)
        res.append(l)
    return '\n'.join(res) + '\n'


if __name__ == '__main__':
    open(sys.argv[1], 'w').write(convert([open(f).read() for f in sys.argv[2:]], True))

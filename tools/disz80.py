#!/usr/bin/env python3
"""Z80 disassembler for the Rygar program, one structured instruction at a time.

decode(mem, addr) -> Ins(addr, n, op, args, flow, target)
  op, args  mnemonic and operand strings: 'ld', ('a', '(hl)')
  flow      next | cond (falls through or goes to target) | jump | call | ccall |
            ret | cret | ijump (jp (hl)) | halt | rst
"""
import collections

Ins = collections.namedtuple('Ins', 'addr n op args flow target')
R = ['b', 'c', 'd', 'e', 'h', 'l', '(hl)', 'a']
RP = ['bc', 'de', 'hl', 'sp']
RP2 = ['bc', 'de', 'hl', 'af']
CC = ['nz', 'z', 'nc', 'c', 'po', 'pe', 'p', 'm']
ALU = ['add', 'adc', 'sub', 'sbc', 'and', 'xor', 'or', 'cp']
ROT = ['rlc', 'rrc', 'rl', 'rr', 'sla', 'sra', 'sll', 'srl']


def decode(mem, a):
    start = a
    def b():
        nonlocal a
        v = mem[a & 0xffff]; a += 1
        return v
    def w():
        lo = b(); return lo | b() << 8
    op = b()
    ix = None
    while op in (0xdd, 0xfd):
        ix = 'ix' if op == 0xdd else 'iy'
        op = b()
    disp = None
    def sub(r, other_mem=False):
        """register name with the ix/iy prefix applied"""
        nonlocal disp
        if ix is None: return r
        if r == '(hl)':
            if disp is None:
                disp = b()
                if disp > 127: disp -= 256
            return '(%s%+d)' % (ix, disp)
        if r == 'hl': return ix
        if r in 'hl' and len(r) == 1 and not other_mem: return ix + r
        return r
    def I(op, *args, flow='next', target=None):
        return Ins(start, a - start, op, args, flow, target)
    x, y, z = op >> 6, op >> 3 & 7, op & 7
    if op == 0xcb:
        m = None
        if ix: m = sub('(hl)')
        op = b(); x, y, z = op >> 6, op >> 3 & 7, op & 7
        r = m or R[z]
        extra = (R[z],) if m and z != 6 and x != 1 else ()
        if x == 0: return I(ROT[y], r, *extra)
        return I(['', 'bit', 'res', 'set'][x], y, r, *extra)
    if op == 0xed:
        op = b(); x, y, z = op >> 6, op >> 3 & 7, op & 7
        if x == 1:
            if z == 0: return I('in', R[y] if y != 6 else 'f', '(c)')
            if z == 1: return I('out', '(c)', R[y] if y != 6 else '0')
            if z == 2: return I('adc' if y & 1 else 'sbc', 'hl', RP[y >> 1])
            if z == 3:
                nn = w()
                return I('ld', RP[y >> 1], (nn,)) if y & 1 else I('ld', (nn,), RP[y >> 1])
            if z == 4: return I('neg')
            if z == 5: return I('reti' if y == 1 else 'retn', flow='ret')
            if z == 6: return I('im', [0, 0, 1, 2][y & 3])
            return I(*[('ld', 'i', 'a'), ('ld', 'r', 'a'), ('ld', 'a', 'i'), ('ld', 'a', 'r'), ('rrd',), ('rld',), ('nop',), ('nop',)][y])
        if x == 2 and z <= 3 and y >= 4:
            return I([['ldi', 'cpi', 'ini', 'outi'], ['ldd', 'cpd', 'ind', 'outd'], ['ldir', 'cpir', 'inir', 'otir'],
                      ['lddr', 'cpdr', 'indr', 'otdr']][y - 4][z])
        return I('db', 0xed, op, flow='bad')
    if x == 0:
        if z == 0:
            if y == 0: return I('nop')
            if y == 1: return I('ex', 'af', "af'")
            e = b(); t = (a + (e - 256 if e > 127 else e)) & 0xffff
            if y == 2: return I('djnz', t, flow='cond', target=t)
            if y == 3: return I('jr', t, flow='jump', target=t)
            return I('jr', CC[y - 4], t, flow='cond', target=t)
        if z == 1:
            if y & 1: return I('add', sub('hl'), sub(RP[y >> 1]))
            return I('ld', sub(RP[y >> 1]), w())
        if z == 2:
            if y == 0: return I('ld', '(bc)', 'a')
            if y == 1: return I('ld', 'a', '(bc)')
            if y == 2: return I('ld', '(de)', 'a')
            if y == 3: return I('ld', 'a', '(de)')
            nn = w()
            return I(*[('ld', (nn,), sub('hl')), ('ld', sub('hl'), (nn,)), ('ld', (nn,), 'a'), ('ld', 'a', (nn,))][y - 4])
        if z == 3: return I('dec' if y & 1 else 'inc', sub(RP[y >> 1]))
        if z in (4, 5): return I('inc' if z == 4 else 'dec', sub(R[y]))
        if z == 6:
            r = sub(R[y]); return I('ld', r, b())
        return I(['rlca', 'rrca', 'rla', 'rra', 'daa', 'cpl', 'scf', 'ccf'][y])
    if x == 1:
        if op == 0x76: return I('halt', flow='halt')
        mem_op = 6 in (y, z)
        d, s = R[y], R[z]
        if mem_op: return I('ld', sub(d) if y == 6 else d, sub(s) if z == 6 else s)
        return I('ld', sub(d), sub(s))
    if x == 2: return I(ALU[y], 'a', sub(R[z]))
    if z == 0: return I('ret', CC[y], flow='cret')
    if z == 1:
        if not y & 1: return I('pop', sub(RP2[y >> 1]))
        return [lambda: I('ret', flow='ret'), lambda: I('exx'), lambda: I('jp', '(%s)' % (ix or 'hl'), flow='ijump'),
                lambda: I('ld', 'sp', sub('hl'))][y >> 1]()
    if z == 2: t = w(); return I('jp', CC[y], t, flow='cond', target=t)
    if z == 3:
        if y == 0: t = w(); return I('jp', t, flow='jump', target=t)
        if y == 2: return I('out', '(n)', b())
        if y == 3: return I('in', 'a', b())
        if y == 4: return I('ex', '(sp)', sub('hl'))
        if y == 5: return I('ex', 'de', 'hl')
        return I('di' if y == 6 else 'ei')
    if z == 4: t = w(); return I('call', CC[y], t, flow='ccall', target=t)
    if z == 5:
        if not y & 1: return I('push', sub(RP2[y >> 1]))
        t = w(); return I('call', t, flow='call', target=t)
    if z == 6: return I(ALU[y], 'a', b())
    return I('rst', y * 8, flow='call', target=y * 8)


def text(i, name=lambda a: None):
    def f(x):
        if isinstance(x, tuple): return '(%s)' % (name(x[0]) or '%04Xh' % x[0])
        if isinstance(x, int):
            if i.op in ('bit', 'set', 'res', 'im') and x < 8: return str(x)
            if x > 255 or i.target == x: return name(x) or '%04Xh' % x
            return '%02Xh' % x
        return x
    return (i.op + ' ' + ','.join(f(x) for x in i.args)).strip()

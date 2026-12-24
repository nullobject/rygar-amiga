#!/usr/bin/env python3
"""Runs the translated game code next to the arcade emulator and compares them.

usage: verify68k.py romdir [frames] [key=frame[:len] ...]

Both sides get the interrupt when the main program waits for it (see
emu_lockstep in rygar_core.c). After each step all of the Z80's RAM (without its
stack), the scroll registers and the sounds sent have to be the same. Two of three steps leave the
sprite list out (_no_sprites), which is then not compared. Needs
build/game68k.s (transz80.py) and m68k-linux-gnu-as/ld.
"""
import os, subprocess, sys
import numpy as np
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import rygar_emu

CROSS = os.environ.get('CROSS', 'm68k-linux-gnu-')
ROOT = rygar_emu.ROOT
IMAGE, BANKED, CODE, RLIST, SLIST = 0x18000, 0x28000, 0x100000, 0xa0000, 0xb0000
STACK = 0xcf00          # C000-CFFF: from here up the Z80's stack


def link():
    b = os.path.join(ROOT, 'build')
    run = lambda *a: subprocess.check_call(a, cwd=b)
    srcs = [os.path.join(b, f) for f in ('../amiga/src/verify_rt.s', '../amiga/src/rt.s', 'game68k.s')]
    if not os.path.exists(b + '/verify.bin') or os.path.getmtime(b + '/verify.bin') < max(map(os.path.getmtime, srcs)): assemble(srcs, run)
    sym = {}
    for l in subprocess.check_output([CROSS + 'nm', 'verify.elf'], cwd=b, text=True).splitlines():
        if len(l.split()) < 3: continue
        v, _, n = l.split()
        sym[n] = int(v, 16)
    return open(os.path.join(b, 'verify.bin'), 'rb').read(), sym


def assemble(srcs, run):
    # one source: gas in its Motorola mode, without vasm's section names and exports
    src = ''
    for f in srcs: src += open(f).read()
    out = []
    n = 0
    for l in src.split('\n'):
        t = l.split()
        if t[:1] == ['section']: l = '\tsection .data' if 'bss' in l else '\tsection .text'
        elif t[:1] == ['xdef']: l = ''
        out.append(l)
    # local labels (.x) belong to the last global one
    scope, res = 0, []
    import re
    for l in out:
        m = re.match(r'([A-Za-z_]\w*):', l)
        if m: scope += 1
        res.append(re.sub(r'(?<![\w$)])\.(\w+)(?=[:,\s]|$)', lambda m: m.group(0) if l.startswith('\t.') else 'z%d_%s' % (scope, m.group(1)), l) if 'section' not in l else l)
    open(os.path.join(ROOT, 'build', 'verify.s'), 'w').write('\n'.join(res) + '\n')
    run(CROSS + 'as', '-m68000', '--mri', '-o', 'verify.o', 'verify.s')
    run(CROSS + 'ld', '-Ttext=0x%x' % CODE, '-Tdata=0x80000', '-e', '0', '-o', 'verify.elf', 'verify.o')
    run(CROSS + 'objcopy', '-O', 'binary', '-j', '.text', 'verify.elf', 'verify.bin')


class Port:
    def __init__(self, romdir):
        import machine68k as M
        self.code, self.sym = link()
        r = rygar_emu.load_roms(romdir)
        self.m = M.Machine(M.CPUType.M68000, 2048)
        self.mem, self.cpu = self.m.mem, self.m.cpu
        self.mem.w_block(CODE, self.code)
        self.mem.w_block(IMAGE, r['fixed'][0x8000:] + bytes(0x3000) + b'\xe5' * 0x800 + bytes(0x800) + r['fixed'][:0x8000])
        self.mem.w_block(BANKED, r['banked'])
        self.cycles = self.steps = 0
        self.no_sprites = False

    def set_inputs(self, inp): self.mem.w_block(IMAGE + 0x7800, bytes(inp))

    def run(self, name, rlist=b'', limit=40000000):
        s, M = self.sym, self.mem
        M.w_block(RLIST, rlist + bytes(16))
        if name == 'v_tick': self.steps += 1; self.no_sprites = self.steps % 3 > 0
        M.w16(s['_no_sprites'], self.no_sprites)
        M.w32(s['r_next'], RLIST)
        M.w32(s['snd_next'], SLIST)
        self.cpu.w_pc(s[name])
        self.cpu.w_sr(0x2700)
        self.cpu.w_sp(0xfff00)
        n = 0
        while self.cpu.r_pc() != s['v_end']:
            r = self.exec(200)
            n += r.cycles if r else 0
            pc = self.cpu.r_pc()
            if n > limit or not CODE <= pc < CODE + len(self.code):
                raise RuntimeError('68000 lost at %06X after %d cycles: %s' % (pc, n, self.where(pc)))
        self.cycles = n
        return bytes(M.r_block(SLIST, M.r32(s['snd_next']) - SLIST))

    def exec(self, n): return self.cpu.execute(n)

    def where(self, pc):
        l = [(v, n) for n, v in self.sym.items() if v <= pc and n[0] in 'Lzgyvx']
        return max(l) if l else '?'

    def ram(self): return np.frombuffer(bytes(self.mem.r_block(IMAGE + 0x4000, 0x3000)), np.uint8)
    def scroll(self): return np.frombuffer(bytes(self.mem.r_block(IMAGE + 0x7810, 6)), np.uint8)


def compare(e, p, snd, snd68):
    a, b = e.ram, p.ram()
    bad = np.nonzero(a != b)[0]
    bad = [int(x) + 0xc000 for x in bad if not STACK - 0xc000 <= x < 0x1000 and not (p.no_sprites and 0x2000 <= x < 0x2400)]
    r = ['%04X: %02X, 68000 %02X' % (x, a[x - 0xc000], b[x - 0xc000]) for x in bad[:12]]
    if len(bad) > 12: r.append('... %d bytes' % len(bad))
    if (e.scroll != p.scroll()).any(): r.append('scroll %s %s' % (bytes(e.scroll).hex(), bytes(p.scroll()).hex()))
    if snd != snd68: r.append('sound %s %s' % (snd.hex(), snd68.hex()))
    return r


def sounds(e, n0):
    n = e.var('sound_count').value
    import ctypes as C
    log = np.ctypeslib.as_array((C.c_uint8 * (4096 * 4)).in_dll(e.lib, 'sound_log')).reshape(-1, 4)
    return bytes(log[i & 4095][2] for i in range(n0, n)), n


def trace(e, p, f, state, mem, r):
    """runs the step again and shows where the two sides part"""
    e.restore(state)
    p.mem.w_block(0, mem)
    path, back = [], {v: int(n[2:], 16) for n, v in p.sym.items() if n.startswith('L_')}
    run = p.exec
    def one(n):
        r = run(1)
        if p.cpu.r_pc() in back: path.append(back[p.cpu.r_pc()])
        return r
    p.exec = one
    e.lockstep(irq=f > 0)
    try: p.run('v_tick' if f else 'v_start', r)
    except RuntimeError: pass
    n = e.var('pc_count').value
    import ctypes as C
    pcs = list(np.ctypeslib.as_array((C.c_uint32 * (1 << 22)).in_dll(e.lib, "pc_log"))[:n])
    units = set(back.values())
    pcs = [int(x) for x in pcs if x in units]
    loop = lambda l: [x for x in l if x not in (0xf6b, 0xf6d, 0x6268, 0x626b, 0x626c, 0x627f, 0x6282, 0x6283)]
    once = lambda l: [x for k, x in enumerate(l) if not k or l[k - 1] != x]        # a delay loop is one step here
    a, b = once(loop(pcs)), once(loop(path))
    for k in range(min(len(a), len(b))):
        if a[k] != b[k]:
            print('paths part after', ' '.join('%04X' % x for x in a[max(0, k - 12):k]))
            print('  arcade', ' '.join('%04X' % x for x in a[k:k + 8]), '| 68000', ' '.join('%04X' % x for x in b[k:k + 8]))
            return
    print('same path, %d and %d instructions' % (len(a), len(b)), ' '.join('%04X' % x for x in max(a, b, key=len)[k - 5:][:80]))


def main():
    romdir, rest = sys.argv[1], sys.argv[2:]
    frames = int(rest.pop(0)) if rest and rest[0].isdigit() else 2000
    keys = []
    for k in rest:
        n, t = k.split('=')
        t = [int(x) for x in t.split(':')] + [4]
        keys.append((n, t[0], t[0] + t[1]))
    e, p = rygar_emu.Rygar(romdir), Port(romdir)
    e.lib.emu_reset()
    ns = 0
    for f in range(frames):
        e.keys(*[n for n, a, b in keys if a <= f < b])
        p.set_inputs(e.inp)
        state, mem = e.save(), bytes(p.mem.r_block(0, 0x100000))
        r = e.lockstep(irq=f > 0)
        s, ns = sounds(e, ns)
        try: s68 = p.run('v_tick' if f else 'v_start', r)
        except RuntimeError as x: print('step', f, x); trace(e, p, f, state, mem, r); return 1
        d = compare(e, p, s, s68)
        if d:
            print('step %d differs:' % f)
            for x in d: print('  ', x, '' if x[4] != ':' else 'written by %04X' % e.last_writer[int(x[:4], 16)])
            trace(e, p, f, state, mem, r)
            return 1
    print('%d steps the same' % frames)


if __name__ == '__main__':
    sys.exit(main())

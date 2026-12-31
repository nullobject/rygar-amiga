#!/usr/bin/env python3
"""Runs build/rygar.bin on a bare 68000 with just enough of an Amiga around it: a blitter
that is done at once but looks busy for about as long as it takes, the copper, dual playfield and sprites as the engine uses them.
For looking at pictures next to the arcade's, and for finding out where the time goes.

usage: sim.py romdir pictures out.png [first [every]] [--demo N] [--profile]
"""
import bisect, collections, os, re, subprocess, sys, tempfile
import numpy as np
import machine68k as M
sys.path[:0] = [os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../tools')]
import rygar_emu
HERE = os.path.dirname(os.path.abspath(__file__))
BUILD = os.path.join(HERE, '..', 'build')
FRAME = 141867                                  # cycles in a 50 Hz frame

LINE = 454
SLICE = 256                                     # cycles between looks at the blitter


class Sim:
    def __init__(self, romdir):
        R = rygar_emu.load_roms(romdir)
        with open(BUILD + '/rygar.sym') as f:
            self.sym = {n: int(a, 16) for a, n in (l.split(':') for l in f.read().split())}
        self.m = M.Machine(M.CPUType.M68000, 2048)
        self.mem, self.cpu = self.m.mem, self.m.cpu
        self.reg = collections.defaultdict(int)
        self.dmacon = self.intena = self.intreq = 0
        self.cycles, self.pictures, self.on_picture, self.blits = 0, 0, None, []
        self.zero = False                       # the last blit wrote only zeros
        self.at, self.busy = 0, 0              # cycles into the frame, memory cycles the blitter still needs
        self.joy, self.fire, self.button2 = 0, False, False
        self.key_queue, self.key_pending, self.key_sdr, self.key_cra, self.key_handshakes = collections.deque(), False, 0xff, 0, 0
        r = lambda a: self.read(a & 0x1fe)
        self.mem.set_special_range_read_funcs(0xdf0000, 1, lambda a: self.read(a & 0x1fe) >> (0 if a & 1 else 8) & 255, r,
                                              lambda a: r(a) << 16 | r(a + 2))
        self.mem.set_special_range_write_funcs(0xdf0000, 1, lambda a, v: None, lambda a, v: self.write(a & 0x1fe, v),
                                               lambda a, v: (self.write(a & 0x1fe, v >> 16), self.write((a & 0x1fe) + 2, v & 65535)))
        self.mem.set_special_range_read_funcs(0xbf0000, 1, self.cia_read, self.cia_read, self.cia_read)
        self.mem.set_special_range_write_funcs(0xbf0000, 1, self.cia_write, self.cia_write, self.cia_write)
        with open(BUILD + '/rygar.bin', 'rb') as f: prog = f.read()
        for a, b in ((0x1000, prog), (0x20000, R['banked']), (0x28000, R['fixed'][0x8000:]),
                     (0x30000, R['fixed'][:0x8000]), (0x38000, R['char']), (0x40000, R['fg']), (0x60000, R['bg']), (0x80000, R['spr'])):
            self.mem.w_block(a, bytes(b))
        with open(BUILD + '/sound_chip.bin', 'rb') as f: s, p = f.read(), 0
        while p < len(s):
            a, n = int.from_bytes(s[p:p + 4], 'big'), int.from_bytes(s[p + 4:p + 8], 'big')
            self.mem.w_block(a, s[p + 8:p + 8 + n]); p += 8 + n
        self.cpu.w_sr(0x2700); self.cpu.w_sp(0xfe000); self.cpu.w_pc(0x1000)

    def send_key(self, code, down=True):
        """queue an Amiga raw key event for delivery through CIA-A SDR/ICR in level3"""
        raw = (~((code << 1) | (0 if down else 1))) & 0xff
        self.key_queue.append(raw)
        if not self.key_pending:
            self.key_sdr = self.key_queue.popleft()
            self.key_pending = True

    def cia_read(self, a):
        o = a & 0xfff
        if o == 0x001: return 0x7f if self.fire else 0xff
        if o == 0xc01: return self.key_sdr
        if o == 0xd01:
            v = 0x08 if self.key_pending else 0
            self.key_pending = False
            return v
        if o == 0xe01: return self.key_cra
        return 0xff

    def cia_write(self, a, v):
        if (a & 0xfff) == 0xe01:
            was = bool(self.key_cra & 0x40)
            self.key_cra = v & 0xff
            if was and not (self.key_cra & 0x40):
                self.key_handshakes += 1
                if self.key_queue and not self.key_pending:
                    self.key_sdr = self.key_queue.popleft()
                    self.key_pending = True

    def read(self, r):
        if r == 0x0c: return self.joy
        if r == 0x16: return 0xbfff if self.button2 else 0xffff
        if r == 2: return (0x4000 if self.busy > 0 else 0) | (0x2000 if self.zero else 0) | (self.dmacon & 0x1fff)
        if r == 0x1c: return self.intena
        if r == 0x1e: return self.intreq
        line = int(self.at) // LINE
        if r == 4: return line >> 8
        if r == 6: return (line & 255) << 8
        if r == 0x18: return 0x3000             # the serial port has sent everything
        return 0

    def ptr(self, r): return (self.reg[r] << 16 | self.reg[r + 2]) & 0xffffe

    def write(self, r, v):
        self.reg[r] = v
        if r == 0x96:
            if v & 0x8000: self.dmacon |= v & 0x7fff
            else: self.dmacon &= ~(v & 0x7fff)
        elif r == 0x9a:
            if v & 0x8000: self.intena |= v & 0x7fff
            else: self.intena &= ~(v & 0x7fff)
        elif r == 0x9c:
            if v & 0x8000: self.intreq |= v & 0x7fff
            else: self.intreq &= ~(v & 0x7fff)
        elif r == 0x58: self.blit()
        elif r == 0x180 and v == 0xf00: raise SystemExit('crash')
        elif r == 0x82:
            self.pictures += 1
            if self.on_picture: self.on_picture(self)

    def blit(self):
        g = self.reg
        h, w = g[0x58] >> 6 or 1024, g[0x58] & 63 or 64
        self.blits.append((h, w, bin(g[0x40] >> 8 & 15).count('1')))
        self.busy += h * w * self.blits[-1][2]
        def rows(p, mod): return p + np.arange(h)[:, None] * (2 * w + (mod ^ 0x8000) - 0x8000) + np.arange(w)[None, :] * 2
        def fetch(p, mod):
            a = rows(p, mod); lo = int(a.min()); hi = int(a.max()) + 2
            d = np.frombuffer(self.mem.r_block(lo, hi - lo), '>u2')
            return d[(a - lo) >> 1].astype(np.uint32)
        def shift(d, s):
            f = d.reshape(-1); return ((np.concatenate((f[:1] * 0, f[:-1])) << 16 | f) >> s & 0xffff).reshape(h, w)
        con = g[0x40]; A = B = C = np.zeros((h, w), np.uint32)
        if con & 0x800:
            A = fetch(self.ptr(0x50), g[0x64]).copy(); A[:, 0] &= g[0x44]; A[:, -1] &= g[0x46]; A = shift(A, con >> 12)
        if con & 0x400: B = shift(fetch(self.ptr(0x4c), g[0x62]), g[0x42] >> 12)
        if con & 0x200: C = fetch(self.ptr(0x48), g[0x60])
        D = np.zeros((h, w), np.uint32)
        for i in range(8):
            if con >> i & 1: D |= (A if i & 4 else ~A) & (B if i & 2 else ~B) & (C if i & 1 else ~C)
        a = rows(self.ptr(0x54), g[0x66]); D = (D & 0xffff).astype('>u2')
        self.zero = not D.any()
        for y in range(h): self.mem.w_block(int(a[y, 0]), D[y].tobytes())

    def picture(self, cop=None):
        """the display as the copper list makes it, 256 x 230 from raster line 42"""
        mem = np.frombuffer(self.mem.r_block(0, 0x100000), np.uint8)
        w16 = lambda a: int(mem[a]) << 8 | int(mem[a + 1])
        g = dict(self.reg); p = cop or self.ptr(0x80); out = np.zeros((230, 256, 3), np.uint8); late = 0; spr = None
        for line in range(42, 272):
            while True:
                a, b = w16(p), w16(p + 2)
                if a & 1:
                    if a == 0xffff: break
                    if a == 0xffdf: late = 256; p += 4; continue
                    at = (a >> 8) + late + ((a & 0xfe) > 0x80)
                    if at > line: break
                    p += 4
                else:
                    g[a] = b; p += 4
                    if a == 0x8a: p = (g[0x84] << 16 | g[0x86]) & 0xffffe
            get = lambda r: (g.get(r, 0) << 16 | g.get(r + 2, 0)) & 0xffffe
            if spr is None:
                spr = [get(0x120 + 4 * i) for i in range(8)]
            col = [g.get(0x180 + 2 * i, 0) for i in range(32)]
            n = g.get(0x100, 0) >> 12 & 7
            pix = np.zeros((6, 256), np.uint8)
            words = (g.get(0x94, 0) - g.get(0x92, 0) >> 3) + 1
            for k in range(n):
                q = get(0xe0 + 4 * k)
                bits = np.unpackbits(mem[q:q + 2 * words])
                mod = g[0x108 + 2 * (k & 1)]
                mod = mod - 65536 if mod > 32767 else mod
                q += 2 * words + mod; g[0xe0 + 4 * k] = q >> 16; g[0xe2 + 4 * k] = q & 65535
                d = g.get(0x102, 0) >> (4 * (k & 1)) & 15
                x0 = (0x48 - g[0x92]) * 2           # pixels fetched before the window
                s = np.concatenate((np.zeros(16, np.uint8), bits, np.zeros(64, np.uint8)))[16 + x0 - d:][:256]
                pix[k] = s
            if g.get(0x100, 0) & 0x400:
                f = pix[0] | pix[2] << 1 | pix[4] << 2; b = pix[1] | pix[3] << 1 | pix[5] << 2
                idx = np.where(f > 0, f, np.where(b > 0, b + 8, 0))
            else: idx = pix[0] | pix[1] << 1 | pix[2] << 2 | pix[3] << 3
            if n and (self.dmacon & 0x220) == 0x220:
                for i in range(6, -1, -2):
                    q = spr[i]; pos, ctl = w16(q), w16(q + 2)
                    v0, v1 = pos >> 8 | (ctl & 4) << 6, ctl >> 8 | (ctl & 2) << 7
                    if v0 <= line < v1:
                        r0, r1 = q + 4 + 4 * (line - v0), spr[i + 1] + 4 + 4 * (line - v0)
                        px = sum(np.unpackbits(mem[a:a + 2]) << k for k, a in enumerate((r0, r0 + 2, r1, r1 + 2)))
                        x = ((pos & 255) << 1 | ctl & 1) - 0xa0
                        for k in range(16):
                            if px[k] and 0 <= x + k < 256: idx[x + k] = 16 + px[k]
            c = np.array(col)[idx] if n else np.full(256, col[0])
            out[line - 42] = np.stack((c >> 8 & 15, c >> 4 & 15, c & 15), -1) * 17
        return out

    def run(self, frames, prof=None):
        for _ in range(frames):
            self.at = 0
            while self.at < FRAME:
                c = self.cpu.execute(SLICE).cycles
                if prof is not None: prof[self.cpu.r_pc()] += c
                # six bitplanes take half of the memory cycles, the blitter most of the others
                shown = 58 <= self.at // LINE < 242
                t = c * (1.25 if shown else 1) * (1.4 if self.busy > 0 else 1)
                self.busy = max(0, self.busy - t / 2 * (.4 if shown else .7))
                self.at += t
            self.cycles += FRAME
            self.vblank()

    def vblank(self):
        """the level 3 interrupt, if the program has set its vector"""
        c = self.cpu; sr = c.r_sr(); handler = self.mem.r32(0x6c)
        if (self.intena & 0x4020) != 0x4020: return
        sp = c.r_sp() - 6
        self.mem.w16(sp, sr); self.mem.w32(sp + 2, c.r_pc()); c.w_sp(sp); c.w_pc(handler)

    def z80(self, a, n=1): return self.mem.r_block(0x30000 + ((a ^ 0x8000) - 0x8000), n)


def c_labels(src):
    """vbcc's labels in a C file -> the function they are in: static functions have no name but l123. Compiles it
    again, as make does but to assembly with line numbers"""
    top, o = os.path.join(HERE, '..'), 'build/' + os.path.basename(src)[:-1] + 'o'
    cmd = next(l for l in subprocess.check_output(['make', '-s', '-n', '-W', src, o] + defs(), cwd=top, text=True).split('\n') if l[:3] == 'vc ')
    text = re.sub(r'#include "(draw/\w+\.c)"\n', lambda m: open(os.path.join(top, 'src', m[1])).read(), open(os.path.join(top, src)).read())
    with tempfile.TemporaryDirectory() as d:       # as one file, or a line's number would not say which it is in
        flat = d + '/' + os.path.basename(src)
        with open(flat, 'w') as f: f.write(text)
        a = [flat if x == src else x for x in cmd.split()]; a[a.index('-c')] = '-S'; a[a.index('-o') + 1] = d + '/a.s'
        subprocess.check_call(a + ['-g'], cwd=top)
        asm = open(d + '/a.s').read().split('\n')
    starts = []
    for i, l in enumerate(text.split('\n'), 1):
        m = re.match(r'(?!return|else)[a-z_][\w *]*?(\w+)\([^;]*\{', l)
        if m: starts.append((i, m[1]))
    out, wait = {}, []
    for l in asm:
        m = re.match(r'(\w+)\s*$', l)
        if m: wait.append(m[1])
        m = re.match(r'\s+debug\s+(\d+)', l)
        if m:
            k = bisect.bisect(starts, (int(m[1]) + 1,)) - 1
            for w in wait: out[w] = '_' + starts[k][1] if k >= 0 else '_?'
            wait = []
    return out


def defs():
    """GCC, OPT_main and DEFS of the last build, so that make sees no change"""
    text = open(BUILD + '/defs.stamp').read().split()
    return [text[0], 'OPT_main=' + ' '.join(x for x in text[1:] if x[:2] != '-D'), 'DEFS=' + ' '.join(x for x in text if x[:2] == '-D')]


def names_of(sym):
    """sorted (address, name) of the program: C functions start with _, all else is the game or start.s"""
    out = [(v, k) for k, v in sym.items() if v < sym['__bss_start'] and not re.match(r'l\d+$', k)]
    if defs()[0] != 'GCC=': return sorted(out)              # GCC names its static functions
    for l in open(BUILD + '/rygar.map'):                    # a label's number can be in both files
        m = re.match(r'\s+(\w{8}) - (\w{8}) (src/\w+\.c)\(CODE\)', l)
        if m: lo, hi, names = int(m[1], 16), int(m[2], 16), c_labels(m[3])
        else: continue
        for l in open(BUILD + '/rygar.sym'):
            a, n = l.split(':'); a = int(a, 16)
            if lo <= a < hi and n.strip() in names: out.append((a, names[n.strip()]))
    return sorted(out)


def main():
    from PIL import Image
    args = list(sys.argv[1:])
    demo = None
    if '--demo' in args:
        i = args.index('--demo')
        if i + 1 >= len(args): raise SystemExit('--demo requires a number')
        demo = int(args[i + 1]); del args[i:i + 2]
    prof = collections.Counter() if '--profile' in args else None
    if '--profile' in args: args.remove('--profile')
    a = [x for x in args if x[:2] != '--']
    n, first, every = int(a[1]), int(a[3]) if len(a) > 3 else 0, int(a[4]) if len(a) > 4 else 25
    s = Sim(a[0]); pics = []; emu = rygar_emu.Rygar(a[0])
    names = names_of(s.sym) if prof is not None else []; keys = [x[0] for x in names]
    log = []
    if demo is not None:
        seen, in_demo = 0, False
        while seen < demo and s.cycles < 12000 * FRAME:
            s.run(1)
            now = bool((s.z80(0xc029)[0] & 1) and (s.z80(0xc02e)[0] & 0x20))
            if now and not in_demo: seen += 1
            in_demo = now
        first += s.pictures
    p0 = s.pictures
    def got(sim):
        log.append((sim.cycles, list(sim.blits))); sim.blits.clear()
        k = sim.pictures - first
        if k >= 0 and k % every == 0:
            emu.ram[:] = np.frombuffer(sim.z80(0xc000, len(emu.ram)), np.uint8)
            emu.scroll[:] = np.frombuffer(sim.z80(0xf810, 6), np.uint8)
            pics.append((sim.picture(), np.array(Image.fromarray(emu.picture()).convert('RGB'))))
    s.on_picture = got
    max_cycles = s.cycles + 6000 * FRAME
    while s.pictures < first + n * every and s.cycles < max_cycles: s.run(1, prof if s.pictures >= first else None)
    print('pictures', s.pictures, 'after', s.cycles // FRAME, 'frames')
    late = [(y[0] - x[0]) // FRAME for x, y in zip(log[first - p0:], log[first - p0 + 1:])]
    print('frames per picture:', dict(collections.Counter(late)))
    W = 6                                       # ours, and below it the arcade's
    im = Image.new('RGB', (W * 260, (len(pics) + W - 1) // W * 450))
    for i, (p, q) in enumerate(pics):
        im.paste(Image.fromarray(p), (i % W * 260, i // W * 450)); im.paste(Image.fromarray(q), (i % W * 260, i // W * 450 + 228))
    im.save(a[2])
    if prof:
        t, game = collections.Counter(), collections.Counter()
        for pc, c in prof.items():
            i = bisect.bisect_right(keys, pc) - 1
            nm = names[i][1] if i >= 0 else '?'
            if nm[0] != '_': game[nm] += c
            t['game' if nm[0] != '_' or nm[:5] == '_game' else nm] += c
        tot = sum(t.values()); np_ = max(1, s.pictures - first)
        for k, c in t.most_common(25): print('%-16s %5.1f%% %8d cycles a picture' % (k, 100 * c / tot, c // np_))
        print('the game:', ' '.join('%s:%d' % (k, c // np_) for k, c in game.most_common(40)))


if __name__ == '__main__': main()

#!/usr/bin/env python3
"""Rygar arcade board for the analysis tools: a thin wrapper around rygar_core.c.

usage: rygar_emu.py romdir outdir frames [every] [key=frame[:len] ...]

Runs from reset and saves a picture every `every` frames and the final machine
state (outdir/end.state). Keys: coin start left right up down fire jump.
The C core is compiled on first use to out/librygar.so.
"""
import ctypes as C, os, subprocess, sys
import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
KEYS = dict(left=(0, 1), right=(0, 2), down=(0, 4), up=(0, 8), fire=(1, 1), jump=(1, 2),
            start2=(4, 1), start=(4, 2), coin2=(4, 4), coin=(4, 8))


def build():
    src, lib = os.path.join(HERE, 'rygar_core.c'), os.path.join(ROOT, 'out', 'librygar.so')
    os.makedirs(os.path.dirname(lib), exist_ok=True)
    if not os.path.exists(lib) or os.path.getmtime(lib) < os.path.getmtime(src):
        subprocess.check_call(['cc', '-O2', '-shared', '-fPIC', '-o', lib + '.tmp', src])
        os.replace(lib + '.tmp', lib)
    return lib


def load_roms(d):
    r = lambda *n: b''.join(open(os.path.join(d, x), 'rb').read() for x in n)
    return dict(fixed=r('5.5p', 'cpu_5m.bin'), banked=r('cpu_5j.bin'), char=r('cpu_8k.bin'),
                fg=r('vid_6p.bin', 'vid_6o.bin', 'vid_6n.bin', 'vid_6l.bin'),
                bg=r('vid_6f.bin', 'vid_6e.bin', 'vid_6c.bin', 'vid_6b.bin'),
                spr=r('vid_6k.bin', 'vid_6j.bin', 'vid_6h.bin', 'vid_6g.bin'),
                snd=r('cpu_4h.bin'), adpcm=r('cpu_1f.bin'))


class Rygar:
    def __init__(self, romdir, dswa=0x40, dswb=0x80):
        self.lib = L = C.CDLL(build())
        self.roms = R = load_roms(romdir)
        self.rom = R['fixed']
        L.emu_init(R['fixed'], R['banked'], R['char'], R['fg'], R['bg'], R['spr'])
        def arr(f, n, *a):
            f.restype = C.POINTER(C.c_uint8)
            return np.ctypeslib.as_array(f(*a), (n,))
        self.ram = arr(L.emu_ram, 0x3000)
        self.inp = arr(L.emu_in, 16)
        self.scroll = arr(L.emu_scroll, 6)
        self.gfx = {k: arr(L.emu_gfx, n, i) for i, (k, n) in enumerate(
            [('char', 0x10000), ('fg', 0x40000), ('bg', 0x40000), ('spr', 0x40000)])}
        self.state_mem = arr(L.emu_state, L.emu_state_size())
        self.access = np.ctypeslib.as_array((C.c_uint8 * 0x20000).in_dll(L, 'access_map'))
        self.last_reader = np.ctypeslib.as_array((C.c_uint16 * 0x20000).in_dll(L, 'last_reader'))
        self.last_writer = np.ctypeslib.as_array((C.c_uint16 * 0x20000).in_dll(L, 'last_writer'))
        self.watch_buf = np.ctypeslib.as_array((C.c_uint32 * (65536 * 4)).in_dll(L, 'watch_log')).reshape(-1, 4)
        self.pc_ticks = np.ctypeslib.as_array((C.c_uint32 * 0x10000).in_dll(L, 'pc_ticks'))
        self.set_dsw(dswa, dswb)

    def lockstep(self, waits=(0x0f6d, 0x626c, 0x6283), irq=True, max_ticks=20000000):
        """one step of lockstep mode (see rygar_core.c); returns the values `ld a,r` gave"""
        w = np.ctypeslib.as_array((C.c_uint8 * 0x10000).in_dll(self.lib, 'wait_at'))
        w[list(waits)] = 1
        if not self.lib.emu_lockstep(int(irq), max_ticks): raise RuntimeError('main program does not wait')
        n = self.var('r_count').value
        return bytes((C.c_uint8 * n).in_dll(self.lib, 'r_log'))

    @property
    def access_class(self):
        return np.ctypeslib.as_array((C.c_uint8 * 0x20000).in_dll(self.lib, 'access_class'))

    def var(self, name):
        return C.c_uint32.in_dll(self.lib, name)

    def set_dsw(self, a, b):
        self.inp[6], self.inp[7], self.inp[8], self.inp[9] = a & 15, a >> 4, b & 15, b >> 4

    def keys(self, *held):
        self.inp[0] = self.inp[1] = self.inp[4] = 0
        for k in held:
            p, b = KEYS[k]
            self.inp[p] |= b

    def frame(self, *held):
        self.keys(*held)
        return self.lib.emu_frame()

    def save(self): return self.state_mem.tobytes()
    def restore(self, s): self.state_mem[:] = np.frombuffer(s, np.uint8)
    def peek(self, a): return int(self.ram[a - 0xC000])
    def peek16(self, a): return self.peek(a) | self.peek(a + 1) << 8

    def watch(self, lo, hi):
        self.var('watch_lo').value, self.var('watch_hi').value, self.var('watch_count').value = lo, hi, 0

    def watched(self):
        return self.watch_buf[:min(self.var('watch_count').value, 65536)].copy()

    def sounds(self):
        n = self.var('sound_count').value
        b = np.ctypeslib.as_array((C.c_uint8 * (4096 * 4)).in_dll(self.lib, 'sound_log')).reshape(-1, 4)
        return [(int(x[0]) | int(x[1]) << 8, int(x[2])) for x in b[:min(n, 4096)]]

    def palette(self):
        """1024 x 3, four bits a gun (R, G, B)."""
        p = self.ram[0x2800:0x3000].reshape(-1, 2)
        return np.stack([p[:, 1] >> 4, p[:, 1] & 15, p[:, 0] & 15], 1)

    def indices(self, layers=15):
        out = np.zeros(256 * 224, np.uint16)
        self.lib.emu_render(out.ctypes.data_as(C.POINTER(C.c_uint16)), layers)
        return out.reshape(224, 256)

    def picture(self, layers=15):
        return (self.palette() * 17).astype(np.uint8)[self.indices(layers)]


def main():
    from PIL import Image
    romdir, out, frames = sys.argv[1], sys.argv[2], int(sys.argv[3])
    rest = sys.argv[4:]
    every = int(rest.pop(0)) if rest and rest[0].isdigit() else 60
    script = []
    for a in rest:
        k, v = a.split('=')
        f, _, n = v.partition(':')
        script.append((k, int(f), int(n or 4)))
    os.makedirs(out, exist_ok=True)
    e = Rygar(romdir)
    for f in range(frames):
        e.frame(*[k for k, s, n in script if s <= f < s + n])
        if f % every == 0:
            Image.fromarray(e.picture()).save(f'{out}/f{f:05d}.png')
    open(f'{out}/end.state', 'wb').write(e.save())


if __name__ == '__main__':
    main()

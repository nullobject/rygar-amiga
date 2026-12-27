#!/usr/bin/env python3
"""Plays the game with random inputs on both sides of verify68k.py, in every round.

usage: fuzz68k.py romdir steps seed [round ...]
       fuzz68k.py romdir steps seed whole
       fuzz68k.py romdir steps seed types from to

With `whole` it plays whole games instead, one or two players: nothing keeps the
lives up, rounds are cleared at random, and the continue and name entry screens get
random keys. With `types` every enemy that appears is of one type (the table of update
routines at AB00 is changed on both sides), to run the code of the rare ones.

For each round it starts a game, sets the round number (in both machines' memory),
keeps the lives up, and plays. Prints which translated code never ran in the end.
"""
import os, pickle, random, sys
import numpy as np
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import rygar_emu, verify68k as V


class Pair:
    def __init__(self, romdir):
        self.e, self.p, self.ns, self.f = rygar_emu.Rygar(romdir), V.Port(romdir), 0, 0
        self.e.lib.emu_reset()

    def step(self, *keys):
        e, p, f = self.e, self.p, self.f
        e.keys(*keys)
        p.set_inputs(e.inp)
        self.state, self.mem = e.save(), bytes(p.mem.r_block(0, 0x100000))
        r = e.lockstep(irq=f > 0)
        s, self.ns = V.sounds(e, self.ns)
        try:
            d = V.compare(e, p, s, p.run('v_tick' if f else 'v_start', r))
        except RuntimeError as x: d = [str(x)]
        if d:
            print('step %d differs (%s):' % (f, ' '.join(keys)))
            for x in d: print('  ', x, 'written by %04X' % e.last_writer[int(x[:4], 16)] if len(x) > 4 and x[4] == ':' else '')
            V.trace(e, p, f, self.state, self.mem, r)
            raise SystemExit(1)
        self.f += 1

    def poke(self, a, v):
        self.e.ram[a - 0xc000] = v
        self.p.mem.w8(V.IMAGE + 0x4000 + a - 0xc000, v)

    def save(self): return self.e.save(), bytes(self.p.mem.r_block(0, 0x100000)), self.f
    def restore(self, s): self.e.restore(s[0]); self.p.mem.w_block(0, s[1]); self.f = s[2]; self.ns = self.e.var('sound_count').value


def playing(e): return e.peek(0xc09e) & 0xc5 == 1 and not e.peek(0xc02e) & 0x20 and not e.peek(0xc03a)


def play(q, rnd, steps, rng):
    """round rnd (0 is the first) for a number of steps"""
    e, hold, left = q.e, ['right'], 0
    for n in range(steps):
        if left <= 0:
            left = rng.choice((8, 16, 30, 60, 90))
            hold = [rng.choice(('right', 'right', 'right', 'right', 'left', 'up', 'down', ''))]
            if rng.random() < .1: hold.append(rng.choice(('up', 'down')))
        left -= 1
        k = [x for x in hold if x]
        if rng.random() < .15: k.append('fire')
        if rng.random() < .06: k.append('jump')
        if n % 64 == 0:
            q.poke(0xc0a0, 5)                              # lives
        if n % 200 == 0: power = rng.randrange(32) | rng.choice((0, 4, 4, 4))
        # the five powers; 4: nothing can hurt. Not in the last round: that kills the boss at once, and then
        # the arcade program itself runs past the end of the level and crashes
        q.poke(0xc0ee, e.peek(0xc0ee) & 0xe0 | power & (27 if e.peek(0xc104) == 26 else 31))
        q.step(*k)
    return e.peek(0xc104)


def streams(b):
    """for each round, where the page before it is in the level data's two streams (see maps.py)"""
    out, p, pages = [None], b[0] | b[1] << 8, 0
    end = b[6] | b[7] << 8
    bg, k = [], end
    while k < 0x36e:
        if b[k] >= 0xfe: k += 4 if b[k] == 0xff else 6
        else: bg.append(k); k += 1
    while p < end and len(out) < 27:
        v = b[p]
        if v in (0xfb, 0xfc): p += 3 + b[p + 1]; pages += 1
        elif v == 0xfa: out.append((p - 1, bg[min(pages // 2, len(bg) - 1)]))
        elif v < 0xf8: pages += 1
        p += 1
    return out


def whole(q, steps, rng):
    e, k = q.e, []
    for n in range(steps):
        if n % 97 == 0 and rng.random() < .5: k = ['coin']
        elif n % 97 == 50 and rng.random() < .5: k = [rng.choice(('start', 'start2'))]
        elif n % 97 not in range(6) and n % 97 not in range(50, 56):
            if n % 23 == 0: k = [rng.choice(('right', 'right', 'right', 'left', 'up', 'down'))]
            k = [x for x in k if x not in ('fire', 'jump', 'coin', 'start', 'start2')]
            if rng.random() < .2: k.append(rng.choice(('fire', 'fire', 'jump')))
        a = 0xc09e if e.peek16(0xc030) != 0xc18e else 0xc18e
        if playing(e) and rng.random() < .0007: q.poke(a, e.peek(a) | 0x40)         # round cleared
        if playing(e) and rng.random() < .001: q.poke(a + 2, 1)                     # the last life
        if playing(e) and rng.random() < .0004: q.poke(0xc104, rng.randrange(27))
        q.step(*k)


def main():
    romdir, steps, seed = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
    if sys.argv[4:] == ['whole']:
        q = Pair(romdir)
        whole(q, steps, random.Random(seed))
        print('%d steps of whole games (seed %d) the same' % (steps, seed))
        return coverage(q)
    types = sys.argv[4:5] == ['types'] and range(int(sys.argv[5]), int(sys.argv[6]) + 1)
    rounds = [int(x) for x in sys.argv[4:] if x.isdigit()] or range(27)
    q = Pair(romdir)
    for f in range(500): q.step()
    for k in ('coin', None, 'start'):
        for f in range(8 if k else 100): q.step(*([k] if k else []))
    for f in range(600): q.step('right')
    assert q.e.peek(0xc104) == 0 and playing(q.e), 'no game'
    start = q.save()
    print('game started at step', q.f)
    if types: return try_types(q, start, types, steps, seed)
    for r in rounds:
        q.restore(start)
        if r:
            fg, bg = streams(q.e.roms['banked'])[r]
            for a, v in ((0xc104, r - 1), (0xc107, fg & 255), (0xc108, fg >> 8), (0xc137, bg & 255), (0xc138, bg >> 8)): q.poke(a, v)
            n = 0
            while q.e.peek(0xc104) == r - 1 or not playing(q.e):
                q.poke(0xc0ee, 4)
                q.step('right', *(['jump'] if n % 50 < 3 else []))
                n += 1
                assert n < 3000, 'round %d does not start' % r
        a = q.e.peek(0xc104)
        b = play(q, r, steps, random.Random(seed * 100 + r))
        print('round index %d: %d at the start, %d at the end, same' % (r, a, b), flush=True)
        if '-p' in os.environ.get('FUZZ', ''):
            from PIL import Image
            Image.fromarray(q.e.picture()).save(os.path.join(rygar_emu.ROOT, 'out', 'fuzz%02d.png' % r))
    coverage(q)


def try_types(q, start, types, steps, seed):
    import ctypes as C
    q.e.lib.emu_rom.restype = C.POINTER(C.c_uint8)
    rom = np.ctypeslib.as_array(q.e.lib.emu_rom(), (0x18000,))
    table = bytes(rom[0xab00:0xab50])
    for t in types:
        q.restore(start)
        rng = random.Random(seed * 100 + t)
        new = table[t * 2:t * 2 + 2]
        for k in range(40):
            for j in (0, 1):
                rom[0xab00 + k * 2 + j] = new[j]
                q.p.mem.w8(V.IMAGE + 0x2b00 + k * 2 + j, new[j])
        n = q.f
        try: play(q, 0, steps, rng)
        except RuntimeError as x: print('type %d: the arcade code hangs after %d steps' % (t, q.f - n)); continue
        except SystemExit: print('type %d' % t); continue
        print('type %d: same' % t, flush=True)
    coverage(q)


def coverage(q):
    fn = os.path.join(rygar_emu.ROOT, 'out', 'access', '%s.pkl' % '_'.join(sys.argv[2:]))
    os.makedirs(os.path.dirname(fn), exist_ok=True)
    pickle.dump((q.e.access_class.copy(), q.e.access.copy()), open(fn, 'wb'))


if __name__ == '__main__':
    main()

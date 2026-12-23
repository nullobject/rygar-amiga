#!/usr/bin/env python3
"""Plays the game with random inputs on both sides of verify68k.py, in every round.

usage: fuzz68k.py romdir steps seed [round ...]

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
            for x in d: print('  ', x, 'written by %04X' % e.last_writer[int(x[:4], 16)] if x[4] == ':' else '')
            V.trace(e, p, f, self.state, self.mem, r)
            raise SystemExit(1)
        self.f += 1

    def poke(self, a, v):
        self.e.ram[a - 0xc000] = v
        self.p.mem.w8(V.IMAGE + 0x4000 + a - 0xc000, v)

    def save(self): return self.e.save(), bytes(self.p.mem.r_block(0, 0x100000)), self.f
    def restore(self, s): self.e.restore(s[0]); self.p.mem.w_block(0, s[1]); self.f = s[2]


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
        q.step(*k)
    return e.peek(0xc104)


def main():
    romdir, steps, seed = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
    rounds = [int(x) for x in sys.argv[4:]] or range(27)
    q = Pair(romdir)
    for f in range(500): q.step()
    for k in ('coin', None, 'start'):
        for f in range(8 if k else 100): q.step(*([k] if k else []))
    for f in range(600): q.step('right')
    assert q.e.peek(0xc104) == 0 and playing(q.e), 'no game'
    start = q.save()
    print('game started at step', q.f)
    for r in rounds:
        q.restore(start)
        if r:
            q.poke(0xc104, r - 1)
            q.poke(0xc09e, q.e.peek(0xc09e) | 0x40)
            while q.e.peek(0xc104) == r - 1 or not playing(q.e): q.step()
        a = q.e.peek(0xc104)
        b = play(q, r, steps, random.Random(seed * 100 + r))
        print('round index %d: %d at the start, %d at the end, same' % (r, a, b), flush=True)
        if '-p' in os.environ.get('FUZZ', ''):
            from PIL import Image
            Image.fromarray(q.e.picture()).save(os.path.join(rygar_emu.ROOT, 'out', 'fuzz%02d.png' % r))
    fn = os.path.join(rygar_emu.ROOT, 'out', 'access', '%s.pkl' % '_'.join(sys.argv[2:]))
    os.makedirs(os.path.dirname(fn), exist_ok=True)
    pickle.dump(q.e.access_class.copy(), open(fn, 'wb'))


if __name__ == '__main__':
    main()

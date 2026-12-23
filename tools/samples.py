#!/usr/bin/env python3
"""Machine states from every round, and from the title and other screens, for the palettes.

usage: samples.py romdir [first [step]]      -> out/samples/rNN.pkl, NN 0-26, 27 for the screens
28 for the demo, which plays round 1 at sunset, and 29 for the story after the start button

Walks right through each round, invincible, with some fire and jumping.
"""
import os, pickle, random, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import fuzz68k as F, rygar_emu


class Player:
    def __init__(self, romdir):
        self.e, self.f, self.each = rygar_emu.Rygar(romdir), 0, lambda: None

    def step(self, *keys):
        self.e.keys(*keys)
        self.e.lockstep(irq=self.f > 0)
        self.f += 1
        self.each()

    def poke(self, a, v): self.e.ram[a - 0xc000] = v

    def start_game(self):
        for _ in range(500): self.step()
        for k in ('coin', None, 'start'):
            for _ in range(8 if k else 100): self.step(*([k] if k else []))
        for _ in range(600): self.step('right')

    def go_to(self, r):
        """the entrance's states, after the bonus points and the round's colours, go to self.entrance"""
        e, self.entrance = self.e, []
        fg, bg = F.streams(e.roms['banked'])[r]
        for a, v in ((0xc104, r - 1), (0xc107, fg & 255), (0xc108, fg >> 8), (0xc137, bg & 255), (0xc138, bg >> 8)): self.poke(a, v)
        n = since = 0
        while e.peek(0xc104) == r - 1 or not F.playing(e):
            self.poke(0xc0ee, 4)
            self.step('right', *(['jump'] if n % 50 < 3 else []))
            n += 1
            since += e.peek(0xc104) == r
            if since > 640 and since % 11 == 0: self.entrance.append(e.save())


def sunset(e):
    return not e.ram[0x2e00:0x2e20].any() and (e.ram[0x1800:0x1c00] != 0).sum() > 50


def screen(e):
    """the title or the scores: text and no scenery"""
    return e.ram[0x2800:].any() and not e.ram[0x1800:0x1a00].any() and (e.ram[0x10a0:0x1380] != 0).sum() > 20


def story(e):
    """the landscape behind the story: background, no foreground, no game"""
    return not e.peek(0xc029) & 1 and e.ram[0x1c00:0x1e00].any() and not e.ram[0x1800:0x1a00].any()


def main():
    first, step = (int(x) for x in (sys.argv[2:] + ['0', '1'])[:2]) if len(sys.argv) != 3 else (int(sys.argv[2]), 1)
    out = os.path.join(rygar_emu.ROOT, 'out', 'samples')
    os.makedirs(out, exist_ok=True)
    q = Player(sys.argv[1])
    e, s = q.e, []
    if first == 0:
        q.each = lambda: s.append(e.save()) if q.f > 380 and q.f % 31 == 0 and screen(e) else None
        for _ in range(9000): q.step()
        pickle.dump(s, open(out + '/r27.pkl', 'wb'))
        s = []
        q.each = lambda: s.append(e.save()) if q.f % 31 == 0 and e.peek(0xc029) & 1 and sunset(e) else None
        for _ in range(4000): q.step()
        pickle.dump(s, open(out + '/r28.pkl', 'wb'))
        q = Player(sys.argv[1]); e = q.e; e.lib.emu_reset()
        s = []
        q.each = lambda: s.append(e.save()) if q.f % 17 == 0 and story(e) else None
    q.start_game()
    if first == 0: pickle.dump(s, open(out + '/r29.pkl', 'wb'))
    q.each = lambda: None
    start, f0 = e.save(), q.f
    for r in range(first, 27, step):
        q.each = lambda: None
        e.restore(start); q.f = f0
        if r: q.go_to(r)
        s, t0, n, rng = q.entrance if r else [], q.f, 0, random.Random(r)
        q.each = lambda: s.append(e.save()) if (q.f - t0) % 53 == 0 and e.peek(0xc104) == r and F.playing(e) else None
        while e.peek(0xc104) == r and n < 5200:
            q.poke(0xc0a0, 5)
            if n % 700 > 500: q.poke(0xc0ee, 0)
            elif r < 26: q.poke(0xc0ee, 4)
            k = ['right'] + [x for x, p in (('fire', .2), ('jump', .05), ('down' if r in (8, 22) else 'up', .1)) if rng.random() < p]
            q.step(*k)
            n += 1
        pickle.dump(s, open(out + '/r%02d.pkl' % r, 'wb'))
        print('round index %d: %d states' % (r, len(s)), flush=True)


if __name__ == '__main__':
    main()

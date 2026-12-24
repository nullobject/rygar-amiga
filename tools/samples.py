#!/usr/bin/env python3
"""Machine states from every round, and from the title and other screens, for the palettes.

usage: samples.py romdir [first [step]]      -> out/samples/rNN.pkl, NN 0-26, 27 for the screens
28 for the demo, which plays round 1 at sunset, and 29 for the story after the start button

       samples.py romdir temples [round...]    -> out/samples/tNN.pkl, the temple after
round NN: the states until it fills the screen, and those after that, in the next round's colours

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


def near_end(b, n):
    """for each round, where the page n pages before its end is in the level data's two streams"""
    out, p, end = [], b[0] | b[1] << 8, b[6] | b[7] << 8
    bg, k, pages = [], end, []
    while k < 0x36e:
        if b[k] >= 0xfe: k += 4 if b[k] == 0xff else 6
        else: bg.append(k); k += 1
    while p < end and len(out) < 26:
        v = b[p]
        if v in (0xfb, 0xfc): pages.append(p); p += 3 + b[p + 1]
        elif v == 0xfa:
            i = max(len(pages) - n & ~1, 0)
            out.append((pages[i], bg[min(i // 2, len(bg) - 1)]))
        elif v < 0xf8: pages.append(p)
        p += 1
    return out


FULL, GONE = 300, 900               # steps after the round's number goes up: the temple fills the
                                    # screen and the scroll position starts again; it is behind


def temple(q, start, r):
    """plays round r's end: states before and after the temple fills the screen"""
    e = q.e
    for n in (6, 4, 8, 2, 10):
        e.restore(start[0]); q.f = start[1]
        fg, bg = near_end(e.roms['banked'], n)[r]
        for a, v in ((0xc104, r), (0xc107, fg & 255), (0xc108, fg >> 8), (0xc137, bg & 255), (0xc138, bg >> 8)): q.poke(a, v)
        stuck = last = 0
        up, before, after = None, [], []
        for t in range(6000):
            q.poke(0xc0ee, 4); q.poke(0xc0a0, 5)
            x = e.scroll[0]
            stuck, last = (0 if x != last else stuck + 1), x
            k = ['left' if stuck > 240 and stuck % 240 < 50 else 'right']
            if t % 70 < (28 if stuck < 60 else 34): k.append('jump')
            if t % 16 < 6: k.append('fire')
            try: q.step(*k)
            except RuntimeError: break  # that place in the streams leads nowhere
            if up is None and e.peek(0xc104) == r + 1: up = t
            if up is None: continue
            if t - up > GONE: return before, after
            if (t - up) % 45 == 30: (before if t - up < FULL else after).append(e.save())
    return [], []


def temples(rom, rounds):
    q = Player(rom)
    q.start_game()
    start, out = (q.e.save(), q.f), os.path.join(rygar_emu.ROOT, 'out', 'samples')
    for r in rounds:
        before, after = temple(q, start, r)
        pickle.dump((before, after), open(out + '/t%02d.pkl' % r, 'wb'))
        print('temple after round index %d: %d + %d states' % (r, len(before), len(after)), flush=True)


def main():
    if sys.argv[2:3] == ['temples']: return temples(sys.argv[1], [int(x) for x in sys.argv[3:]] or range(26))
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

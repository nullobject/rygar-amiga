#!/usr/bin/env python3
"""Machine states from every round, and from the title and other screens, for the palettes.

usage: samples.py romdir [seed]     -> out/samples/rNN.pkl, NN 0-26, 27 for the screens
28 for the demo, which plays round 1 at sunset, and 29 for the story after the start button;
tNN.pkl, the temple after round NN: the states until it fills the screen, and those after that,
in the next round's colours; starts.pkl, the states at which each round's number came up;
images.pkl, for each round the sprites it showed, in the order they came up: (code, size, colour,
flips) and how many screens along the round that was, without Rygar's own, which the Amiga has as
hardware sprites

Plays from round 1 to the end, invincible. It takes some minutes; if it gets stuck in a round,
try another seed.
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
        while not F.playing(self.e): self.step()


def sunset(e):
    return not e.ram[0x2e00:0x2e20].any() and (e.ram[0x1800:0x1c00] != 0).sum() > 50


def screen(e):
    """the title or the scores: text and no scenery"""
    return e.ram[0x2800:].any() and not e.ram[0x1800:0x1a00].any() and (e.ram[0x10a0:0x1380] != 0).sum() > 20


def story(e):
    """the landscape behind the story: background, no foreground, no game"""
    return not e.peek(0xc029) & 1 and e.ram[0x1c00:0x1e00].any() and not e.ram[0x1800:0x1a00].any()


FULL, GONE = 300, 900               # steps after the round's number goes up: the temple fills the
                                    # screen and the scroll position starts again; it is behind
PATIENCE = 5000                     # steps with nothing new, and the round starts again


def play(q, out, seed=2):
    """plays from round 1 to the last one, which is the only way to have each round's right
    background. Goes on to the right, throwing and jumping; where that leads nowhere for a while
    it tries things at random. Keeps a state for each new part of a round, and the temples'"""
    e, rng = q.e, random.Random(seed)
    s, seen, before, after, starts = [], set(), [], [], [e.save()]
    x = best = since = until = plan = r = tries = 0
    up, per, last = -9999, 70, int(e.scroll[0]) | int(e.scroll[1]) << 8
    t = 0
    images, far, was = [{} for _ in range(27)], [0], [0]
    def look():
        # how many screens along the round a sprite first came up; 0 while the last round's temple is there
        r, now = e.peek(0xc104), int(e.scroll[0]) | int(e.scroll[1]) << 8
        if not images[r]: far[0] = -1 if r else 0
        if far[0] < 0 and abs(now - was[0]) > 100: far[0] = 0
        was[0] = now
        if far[0] >= 0: far[0] = max(far[0], now >> 8)
        for i, a in enumerate(e.ram[0x2000:0x2800].reshape(-1, 8).tolist()):
            if not a[0] & 4 or a[4] - ((a[3] & 0x20) << 3) >= 224: continue
            if i in (48, 49, 50, 56) and not a[3] & 15: continue
            size = a[2] & 3
            images[r].setdefault((((a[0] & 0xf0) << 4 | a[1]) & ~((1 << size * 2) - 1), size, a[3] & 15, a[0] & 3), max(far[0], 0))
    q.each = look
    while True:
        t += 1
        q.poke(0xc0a0, 5)
        q.poke(0xc0ee, 4)
        now = int(e.scroll[0]) | int(e.scroll[1]) << 8
        d, last = now - last, now
        if abs(d) < 100: x += d
        if x > best + 8: best, since = x, t
        if t - up <= GONE and (t - up) % 45 == 30: (before if t - up < FULL else after).append(e.save())
        if t - up == GONE:
            pickle.dump((before, after), open(out + '/t%02d.pkl' % (r - 1), 'wb'))
            s, seen = [], set()
        if t - up > 640 and F.playing(e) and (x // 80, e.scroll[2] // 48) not in seen:
            seen.add((x // 80, e.scroll[2] // 48))
            s.append(e.save())
        if e.peek(0xc104) != r or (r == 26 and t - since > PATIENCE):
            pickle.dump(s, open(out + '/r%02d.pkl' % r, 'wb'))
            print('round index %d: %d states, %d steps' % (r, len(s), t), flush=True)
            if r == 26: break
            r += 1
            starts.append(e.save())
            up, before, after, x, best, since, tries = t, [], [], 0, 0, t, 0
        if t - since > PATIENCE:
            tries += 1
            if tries > 40: raise SystemExit('stuck in round index %d' % r)
            e.restore(starts[r])
            x = best = until = 0
            up, before, after, since, last = t, [], [], t, int(e.scroll[0]) | int(e.scroll[1]) << 8
        if t >= until:
            plan = rng.randrange(8) if t - since > 400 else 0
            per, until = rng.choice((40, 55, 70, 70, 90)), t + (60 if plan == 1 else 250 if plan in (0, 6, 7) else 500)
        k = {1: ['left'], 2: ['down'], 3: ['up'], 4: ['down', 'right'], 5: ['up', 'right']}.get(plan, ['right'])
        if plan in (2, 3) and until - t < 100: k = ['right']
        if plan in (0, 1, 6, 7) and t % per < (8 if plan == 7 else per // 2): k = k + ['jump']
        if plan in (0, 1, 6) and t % 16 < 6: k = k + ['fire']
        q.step(*k)
    pickle.dump([list(d.items()) for d in images], open(out + '/images.pkl', 'wb'))
    pickle.dump(starts, open(out + '/starts.pkl', 'wb'))


def main():
    out = os.path.join(rygar_emu.ROOT, 'out', 'samples')
    os.makedirs(out, exist_ok=True)
    q = Player(sys.argv[1])
    e, s = q.e, []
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
    pickle.dump(s, open(out + '/r29.pkl', 'wb'))
    q.each = lambda: None
    play(q, out, *[int(x) for x in sys.argv[2:]])


if __name__ == '__main__':
    main()

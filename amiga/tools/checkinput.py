#!/usr/bin/env python3
"""Taps fire and jump on the simulated Amiga (sim.py) and counts the pushes that the game itself sees: the arcade
program keeps the buttons of its last step in C038 and acts on a button that was up there and is down now.

usage: checkinput.py romdir [slow]

Taps in several rhythms, each given as frames down and frames up. `slow` stretches the time the program takes
(default 1.5), for pictures of 3 frames and more as in a crowded fight. Every push has to be seen.
"""
import os, sys
sys.path[:0] = [os.path.dirname(os.path.abspath(__file__))]
import sim

TAPS = 40
RHYTHMS = ((3, 3), (3, 2), (2, 2), (4, 1), (1, 3), (2, 1))


class Pad(sim.Sim):
    slow = 1.5

    def frame(self):
        """one frame, with a look at the game's buttons after every slice: (fire pushes, jump pushes) seen"""
        seen = [0, 0]
        self.at = 0
        while self.at < sim.FRAME:
            c = self.cpu.execute(sim.SLICE).cycles
            self.busy = max(0, self.busy - c / 4)
            self.at += c * self.slow
            b = self.z80(0xc038)[0]
            for i in (0, 1):
                if b >> i & 1 and not self.last >> i & 1: seen[i] += 1
            self.last = b
        self.cycles += sim.FRAME
        self.vblank()
        return seen

    def in_game(self): return self.z80(0xc029)[0] & 1 and not self.z80(0xc02e)[0] & 0x20


def main():
    s = Pad(sys.argv[1]); s.last = 0
    if len(sys.argv) > 2: s.slow = float(sys.argv[2])
    while s.pictures < 40: s.frame()                # the title screen
    s.fire = True
    for _ in range(4): s.frame()
    s.fire = False
    for _ in range(600):
        s.frame()
        if s.in_game(): break
    else: raise SystemExit('the game did not start')
    for _ in range(400): s.frame()                  # the round is up
    bad = 0
    for down, up in RHYTHMS:
        for button in (0, 1):
            seen, p0, f0 = 0, s.pictures, s.cycles
            for _ in range(TAPS):
                for held in (True,) * down + (False,) * up:
                    if button: s.button2 = held
                    else: s.fire = held
                    seen += s.frame()[button]
            for _ in range(8): seen += s.frame()[button]
            rate = (s.cycles - f0) / sim.FRAME / max(1, s.pictures - p0)
            print('%s: %d frames down, %d up, %.1f frames a picture: %d of %d pushes seen' % (
                ('fire', 'jump')[button], down, up, rate, seen, TAPS))
            bad += seen != TAPS
    if bad: raise SystemExit('%d rhythms lost pushes' % bad)


if __name__ == '__main__': main()

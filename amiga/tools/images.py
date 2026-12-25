#!/usr/bin/env python3
"""The sprites each round shows, for the Amiga to make their images before they are needed: main.c's
make_ahead() reads them.

usage: images.py romdir out.bin

Needs out/samples/images.pkl (tools/samples.py). out.bin is in pieces like sound_chip.bin: address,
length (4 bytes each), data. The lists go where the background's graphics have tiles that are empty
and that no round shows: at LISTS the addresses of the 30 sets' lists (the last three are empty),
then the lists. An entry is 3 bytes: the code's upper 8 bits; its lower 4 and the colour; the size
and the flips. A third byte of fe is not a sprite: what follows came up when the round had scrolled
as many screens as the first byte says, and is not made much before that. A third byte of ff ends a
list.
"""
import os, pickle, struct, sys
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'tools'))
import rygar_emu

GFX_BG = 0x60000
HOLES = [(0x18280, 0x1a500), (0x1ce80, 0x1e100)]    # whole tiles of 128 bytes; LISTS is the first one's start


def main():
    R = rygar_emu.load_roms(sys.argv[1])
    for a, b in HOLES: assert not any(R['bg'][a & ~127:b]) and not b & 127, 'not empty'
    rounds = pickle.load(open(os.path.join(rygar_emu.ROOT, 'out', 'samples', 'images.pkl'), 'rb'))
    data = [bytearray(120), bytearray()]
    for r, keys in enumerate(rounds + [[]] * 3):
        d, far = b'', 0
        for (code, size, colour, flip), at in keys:
            if at > far: far = at; d += bytes([min(at, 255), 0, 0xfe])
            d += bytes([code >> 4, (code & 15) << 4 | colour, size << 2 | flip])
        d += b'\0\0\xff'
        i = 0 if len(data[0]) + len(d) <= HOLES[0][1] - HOLES[0][0] else 1
        data[0][r * 4:r * 4 + 4] = struct.pack('>I', GFX_BG + HOLES[i][0] + len(data[i]))
        data[i] += d
    for (a, b), d in zip(HOLES, data): assert len(d) <= b - a, 'no room'
    open(sys.argv[2], 'wb').write(b''.join(struct.pack('>II', GFX_BG + a, len(d)) + d for (a, b), d in zip(HOLES, data)))
    print('%d images in %d + %d bytes of %d + %d' % (sum(map(len, rounds)), len(data[0]), len(data[1]), *[b - a for a, b in HOLES]))


if __name__ == '__main__':
    main()

#!/usr/bin/env python3
"""Rygar's level data, decoded from the banked ROM (cpu_5j).

usage: maps.py romdir outdir [palette.npy]     draws each round's two layers, reports counts

The whole game is one long strip. Two streams at the start of the banked ROM,
one per layer, list pages of 16 x 16 tiles; markers in the foreground stream
switch rounds and start the vertical shafts:

  header (6 words): fg stream, fg page table, fg strip pointers, then the same for bg
  page table        32 bytes a page: for each of 16 columns, the strip numbers of
                    its upper and lower half
  strip             8 pairs: tile code, attribute (colour << 4 | code bits 8-9 << 2)
  strip pointers    word 0: strips of pages 00-4F, word 1: pages 50 and up,
                    word 2: 512-byte whole pages used by the shafts
  fg markers        FF, FE player state; FD no scrolling back; FC shaft down;
                    FB shaft up (count, count pages, count, marker); FA next round
"""
import os, sys
import numpy as np
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import rygar_emu


def w(b, a): return b[a] | b[a + 1] << 8


def strips(b, ptr, page, base):
    """a page as 16 x 16 words, attr << 8 | code"""
    out = np.zeros((16, 16), np.uint16)
    for c in range(16):
        for half in range(2):
            s = ptr + b[base + page * 32 + c * 2 + half] * 16
            for r in range(8):
                out[half * 8 + r, c] = b[s + r * 2] | b[s + r * 2 + 1] << 8
    return out


def full_page(b, ptr, page):
    s = ptr + page * 512
    return (np.frombuffer(b[s:s + 256], np.uint8).astype(np.uint16) |
            np.frombuffer(b[s + 256:s + 512], np.uint8).astype(np.uint16) << 8).reshape(16, 16)


def foreground(b):
    """[round][section]: ('h', page ids, tiles) or ('down'|'up', page ids, tiles)"""
    p, pages, ptrs = w(b, 0), w(b, 2), w(b, 4)
    lo, hi, whole = w(b, ptrs), w(b, ptrs + 2), w(b, ptrs + 4)
    rounds, sec, notes = [[]], [], []
    def flush():
        nonlocal sec
        if sec:
            rounds[-1].append(('h', sec, np.hstack([strips(b, lo if i < 0x50 else hi, i, pages) for i in sec])))
            sec = []
    while len(rounds) < 40:
        v = b[p]; p += 1
        if v < 0xf8: sec.append(v)
        elif v == 0xfa:
            flush(); rounds.append([])
        elif v in (0xfb, 0xfc):
            n = b[p]; ids = list(b[p + 1:p + 1 + n]); p += 3 + n  # count and marker again, for scrolling back
            flush()
            rounds[-1].append(('down' if v == 0xfc else 'up', ids, np.vstack([full_page(b, whole, i) for i in ids])))
        else:
            notes.append((len(rounds), len(sec), v))
            if v in (0xf8, 0xf9): break
        if p >= w(b, 6): break
    flush()
    return rounds, notes


def background(b):
    p, pages, ptrs = w(b, 6), w(b, 8), w(b, 10)
    base = w(b, ptrs)
    ids, notes = [], []
    while b[p] != 0 or len(ids) < 200:
        v = b[p]
        if v == 0xff:
            notes.append((len(ids), 'ff', b[p + 1], b[p + 2])); p += 4
        elif v == 0xfe:
            notes.append((len(ids), 'fe') + tuple(b[p + 1:p + 5])); p += 6
        else:
            ids.append(v); p += 1
        if p > 0x36e: break
    return ids, base, pages, notes


def main():
    from PIL import Image
    romdir, out = sys.argv[1:3]
    R = rygar_emu.load_roms(romdir)
    b = R['banked']
    print('header', ['%04X' % w(b, i * 2) for i in range(6)])
    rounds, notes = foreground(b)
    print(len(rounds), 'rounds; markers', notes)
    for i, r in enumerate(rounds):
        print(i + 1, [(k, ' '.join('%02X' % x for x in ids)) for k, ids, _ in r])
    ids, base, pages, bn = background(b)
    print('bg', ' '.join('%02X' % x for x in ids))
    print('bg markers', bn)
    bg = np.hstack([strips(b, base, i, pages) for i in ids])
    # the palette the program copies at boot
    p = np.frombuffer(b[0x6800:0x7000], np.uint8).reshape(-1, 2)
    pal = np.stack([p[:, 1] >> 4, p[:, 1] & 15, p[:, 0] & 15], 1) * 17
    e = rygar_emu.Rygar(romdir)
    os.makedirs(out, exist_ok=True)
    for i, r in enumerate(rounds):
        for j, (k, _, t) in enumerate(r):
            Image.fromarray(draw(t, e.gfx['fg'], pal, 0x200)[0]).save('%s/fg%02d%s.png' % (out, i + 1, '_%d%s' % (j, k) if len(r) > 1 else ''))
    Image.fromarray(draw(bg, e.gfx['bg'], pal, 0x300)[0]).save(out + '/bg.png')


def draw(t, gfx, pal, base, clear=(255, 0, 255)):
    """RGB picture and palette indices (0 = transparent) of a map of attr << 8 | code"""
    gfx = gfx.reshape(-1, 16, 16)
    at = t >> 8
    px = gfx[(t & 255) | (at >> 2 & 3) << 8]            # rows, cols, 16, 16
    ix = np.where(px, base + (at >> 4)[..., None, None] * 16 + px, 0).astype(np.uint16)
    ix = ix.transpose(0, 2, 1, 3).reshape(t.shape[0] * 16, -1)
    rgb = pal.astype(np.uint8)[ix]
    rgb[ix == 0] = clear
    return rgb, ix


if __name__ == '__main__':
    main()

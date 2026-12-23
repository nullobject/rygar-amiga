#!/usr/bin/env python3
"""The Amiga palettes: for each round 7 colours for the front playfield and 8 for each
16-line row of the background's tilemap; and the 16 of the HUD.

usage: palettes.py romdir out.bin [preview.png]

Needs out/samples (tools/samples.py). out.bin, big-endian 12-bit colours: 29 sets (27
rounds, the title and other screens, the demo) of 7 + 16 x 8 words, then the 16 HUD colours.
The first of each row's 8 is black: the display's border shows it. In the rounds with
the sun the last is the colour where the background is empty.
"""
import os, pickle, sys
import numpy as np
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'tools'))
import rygar_emu

W = np.array([3., 4., 2.])          # weight of R, G, B in a colour difference: main.c uses the same


def dist(a, b): return (((a[:, None] - b[None]) * W) ** 2).sum(2)


def fit(col, cnt, k, fixed=()):
    """k colours for the colours col, used cnt times"""
    col = np.asarray(col, float)
    wt = cnt ** .75                 # small but distinct colours should survive
    fixed = [np.array(x, float) for x in fixed]
    if len(col) == 0: return np.zeros((k, 3), int)
    cen = fixed + ([] if fixed else [col[cnt.argmax()]])
    while len(cen) < k: cen.append(col[(dist(col, np.array(cen)).min(1) * wt).argmax()])
    cen = np.array(cen)
    for _ in range(30):
        a = dist(col, cen).argmin(1)
        for j in range(len(fixed), k):
            m = a == j
            if m.any(): cen[j] = (col[m] * wt[m, None]).sum(0) / wt[m].sum()
    return np.round(cen).astype(int)


def count(px):
    u, n = np.unique(px.reshape(-1, 3).astype(int) @ [256, 16, 1], return_counts=True)
    return np.stack([u >> 8, u >> 4 & 15, u & 15], 1), n.astype(float)


SUN = [3, 7, 11, 15, 19, 23, 28]    # rounds with a big sun behind the background, sprites 0-8


def layers(e, sun=False):
    """for a state: colours, and which pixels show the foreground, bobs and the background"""
    pal = e.palette().astype(int)
    bg = e.indices(8)
    if sun:                             # the sun belongs to the background
        spr = e.ram[0x2000:0x2800].copy()
        e.ram[0x2048:0x2800] = 0
        bg = e.indices(9)
        e.ram[0x2000:0x2800] = spr
        e.ram[0x2000:0x2048] = 0
    full, tiles, nosprite = e.indices(15), e.indices(12), e.indices(14)
    tiles_bg = e.indices(8)
    spr = full != nosprite
    player = spr & (full < 16)
    return pal, full, bg, (tiles != tiles_bg) & ~spr, spr & ~player, (nosprite != tiles) & ~spr


def main():
    e = rygar_emu.Rygar(sys.argv[1])
    out, hud, prev = [], [], []
    top, bot = 24, 208
    yy = np.arange(224)
    for r in range(29):
        S = pickle.load(open(os.path.join(rygar_emu.ROOT, 'out', 'samples', 'r%02d.pkl' % r), 'rb'))
        S = S[::max(1, len(S) // 30)]
        fg, bob, txt, rows = [], [], [], [[] for _ in range(16)]
        for s in S:
            e.restore(s)
            pal, full, bg, f, b, t = layers(e, r in SUN)
            if not pal.any(): continue
            f[:top] = f[bot:] = b[:top] = b[bot:] = t[:top] = t[bot:] = False
            fg.append(pal[full[f]]); bob.append(pal[full[b]]); txt.append(pal[full[t]])
            row = (yy + 16 + int(e.scroll[5])) >> 4 & 15
            for k in range(16):
                m = (row == k) & (yy >= top) & (yy < bot)
                if m.any(): rows[k].append(pal[bg[m]].reshape(-1, 3))
            if r < 27: hud.append(np.vstack([pal[full[:top]].reshape(-1, 3), pal[full[bot:]].reshape(-1, 3)]))
        cs = [count(np.concatenate(x)) for x in (fg, bob, txt) if sum(map(len, x))]
        big = max(n.sum() for _, n in cs)
        front = fit(np.vstack([c for c, _ in cs]), np.concatenate([n * max(1, big / n.sum()) for _, n in cs]), 7)
        if r in SUN:                    # pen 7 is the empty background's alone
            sky = pal[256]
            rows = [[np.concatenate(x)] if x else x for x in rows]
            rows = [[x[0][(x[0] != sky).any(1)]] if x else x for x in rows]
        back = [fit(*count(np.concatenate(x)), 7 if r in SUN else 8, [(0, 0, 0)]) if x and len(x[0]) else None for x in rows]
        if r in SUN: back = [np.vstack([x, sky]) if x is not None else None for x in back]
        for k in range(16):             # rows that never showed: like the nearest one
            if back[k] is None: back[k] = next(back[j] for d in range(16) for j in (k - d, k + d) if 0 <= j < 16 and back[j] is not None)
        out.append(np.vstack([front] + back))
        if len(sys.argv) > 3 and len(S) > 3:
            e.restore(S[len(S) * 2 // 3])
            pal, full, bg, f, b, t = layers(e, r in SUN)
            a = pal[full]
            if r in SUN: m = ~(f | b | t) & ~((full != e.indices(14)) & (full < 16)); a[m] = pal[bg[m]]
            o = a.copy()
            near = lambda q, c: c[dist(q, c).argmin(1)]
            row = (yy + 16 + int(e.scroll[5])) >> 4 & 15
            for y in range(top, bot):
                o[y] = near(pal[bg[y]], back[row[y]])
                m = (f | b | t)[y]
                if m.any(): o[y][m] = near(a[y][m], front)
                m = (full[y] < 16) & (full[y] != e.indices(14)[y]) if False else np.zeros(256, bool)
            pl = (full != e.indices(14)) & (full < 16)
            o[pl] = a[pl]
            prev.append(np.hstack([a, o]))
    h = fit(*count(np.concatenate(hud)), 16, [(0, 0, 0)])
    w = lambda c: b''.join(int(x[0] << 8 | x[1] << 4 | x[2]).to_bytes(2, 'big') for x in np.clip(c, 0, 15))
    open(sys.argv[2], 'wb').write(b''.join(w(x) for x in out) + w(h))
    if prev:
        from PIL import Image
        while len(prev) % 4: prev.append(prev[-1] * 0)
        Image.fromarray((np.vstack([np.hstack(prev[i:i + 4]) for i in range(0, len(prev), 4)]) * 17).astype(np.uint8)).save(sys.argv[3])


if __name__ == '__main__':
    main()

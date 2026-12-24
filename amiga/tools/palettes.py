#!/usr/bin/env python3
"""The Amiga palettes: for each 16-line row of a round's tilemaps 7 colours for the
foreground and 8 for the background; and the 16 of the HUD.

Bobs and text cross the rows and keep their pens, so all rows' palettes for the front are
made together: a pen has much the same colour everywhere if bobs use it, and otherwise what
the row's tiles need.

usage: palettes.py romdir out.bin [preview.png]

Needs out/samples (tools/samples.py, with temples too). out.bin, big-endian 12-bit colours: 30 sets (27
rounds, the title and other screens, the demo) of 7 + 16 x 7 + 16 x 8 words, then the 16 HUD
colours. A set's first 7 are the pens' usual colours, for choosing a bob's pens. The first of
each background row's 8 is black: the display's border shows it. In the rounds with
the sun the last is the colour where the background is empty.
"""
import os, pickle, sys
import numpy as np
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'tools'))
import rygar_emu

# lightness and two hues, as main.c's nearest() has them
M = np.array([[2., 4, 1], [3, -3, 0], [-1, -2, 3]]).T


def dist(a, b): return (((a[:, None] - b[None]) @ M) ** 2).sum(2)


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


WALLS = [4, 10]                     # rounds between large plain walls, where rows with
                                    # colours of their own show as stripes


def fit_front(rows, others, pull):
    """7 colours for each row. rows: a histogram of 4096 colours for each; others, the same
    for bobs and for text, with their weights; pull, how much rows keep to a pen's mean. Returns the pens' usual colours, the rows'"""
    col, use = [], []                   # things that need a pen, and how much in each row
    big = rows.sum()
    for h, weight in [(rows, 1)] + others:
        if not h.sum(): continue
        h = h * (weight if h is rows else weight * big / h.sum()) if big else h
        t = h.sum(0)
        i = np.nonzero(t)[0]
        c = np.stack([i >> 8, i >> 4 & 15, i & 15], 1).astype(float)
        w = (h[:, i] / t[i] ** .5).T    # small but distinct colours should survive
        if h.shape == rows.shape and len(col) == 0 and big:
            k, r = np.nonzero(w)
            z = np.zeros((len(k), 16))
            z[np.arange(len(k)), r] = w[k, r]
            col.append(c[k]); use.append(z)
        else:                           # they can turn up in any row
            col.append(c); use.append(w + t[i, None] ** .5 * .004)
    ntiles = len(col[0]) if big else 0
    col, use = np.vstack(col), np.vstack(use)
    tot = use.sum(1)
    cost = lambda cen: sum(dist(col, cen[r]) * use[:, r:r + 1] for r in range(16))
    best, rng = None, np.random.default_rng(1)
    for t in range(24):
        cen, far = [], np.full(len(col), 1e9)
        for _ in range(7):
            p = far * tot
            if not p.sum(): p = tot
            k = p.argmax() if t == 0 else rng.choice(len(col), p=p / p.sum())
            cen.append(col[k]); far = np.minimum(far, dist(col, col[k:k + 1])[:, 0])
        cen = np.repeat(np.array(cen)[None], 16, 0)
        last = 1e99
        for _ in range(40):
            d = cost(cen)
            pen, c = d.argmin(1), d.min(1).sum()
            if c > last * .9999: break
            last = c
            for j in range(7):
                q = use * (pen == j)[:, None]
                n, a = q.sum(0), q.T @ col
                if n.sum():
                    k = n.sum() * pull
                    cen[:, j] = (a + k * a.sum(0) / n.sum()) / (n + k)[:, None]
        cen = np.round(cen)
        d = cost(cen)
        if best is None or d.min(1).sum() < best[0]: best = d.min(1).sum(), cen, d.argmin(1)
    _, cen, pen = best
    usual = cen.mean(0)
    for j in range(7):
        m = pen == j
        m[:ntiles] = False
        if m.any(): usual[j] = (col[m] * tot[m, None]).sum(0) / tot[m].sum()
    return np.round(usual).astype(int), cen.astype(int)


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


OWN = [4, 22]                       # rounds whose colours suit the temples better without them


def samples(r):
    """a round's states: the temples at its two ends, then its scenery"""
    load = lambda n: pickle.load(open(os.path.join(rygar_emu.ROOT, 'out', 'samples', n), 'rb'))
    S = load('r%02d.pkl' % r)
    S = S[::max(1, len(S) // 30)]
    if r in OWN: return S
    ends = (load('t%02d.pkl' % (r - 1))[1][::3] if 0 < r < 27 else []) + (load('t%02d.pkl' % r)[0][1::2] if r < 26 else [])
    return ends + S


def main():
    e = rygar_emu.Rygar(sys.argv[1])
    out, hud, prev = [], [], []
    top, bot = 24, 208
    yy = np.arange(224)
    for r in range(30):
        S = samples(r)
        front, rows = np.zeros((3, 16, 4096)), [[] for _ in range(16)]
        for s in S:
            e.restore(s)
            pal, full, bg, f, b, t = layers(e, r in SUN)
            if not pal.any(): continue
            f[:top] = f[bot:] = b[:top] = b[bot:] = t[:top] = t[bot:] = False
            code, frow = pal[full] @ [256, 16, 1], (yy + 16 + int(e.scroll[2])) >> 4 & 15
            for h, m in zip(front, (f, b, t)):
                for k in range(16):
                    m1 = m[frow == k]
                    h[k] += np.bincount(code[frow == k][m1], minlength=4096)
            row = (yy + 16 + int(e.scroll[5])) >> 4 & 15
            for k in range(16):
                m = (row == k) & (yy >= top) & (yy < bot)
                if m.any(): rows[k].append(pal[bg[m]].reshape(-1, 3))
            if r < 27: hud.append(np.vstack([pal[full[:top]].reshape(-1, 3), pal[full[bot:]].reshape(-1, 3)]))
        usual, front = fit_front(front[0], [(front[1], .5), (front[2], .15)], .4 if r in WALLS else .15 if r == 28 else .04)
        if r in WALLS: rows = [sum(rows, [])] * 16
        if r in SUN:                    # pen 7 is the empty background's alone
            sky = pal[256]
            rows = [[np.concatenate(x)] if x else x for x in rows]
            rows = [[x[0][(x[0] != sky).any(1)]] if x else x for x in rows]
        back = [fit(*count(np.concatenate(x)), 7 if r in SUN else 8, [(0, 0, 0)]) if x and len(x[0]) else None for x in rows]
        if r in SUN: back = [np.vstack([x, sky]) if x is not None else None for x in back]
        for k in range(16):             # rows that never showed: like the nearest one
            if back[k] is None: back[k] = next(back[j] for d in range(16) for j in (k - d, k + d) if 0 <= j < 16 and back[j] is not None)
        out.append(np.vstack([usual, front.reshape(-1, 3)] + back))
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
                c = front[(y + 16 + int(e.scroll[2])) >> 4 & 15]
                m = f[y]
                if m.any(): o[y][m] = near(a[y][m], c)
                m = (b | t)[y]
                if m.any(): o[y][m] = c[dist(a[y][m], usual).argmin(1)]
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

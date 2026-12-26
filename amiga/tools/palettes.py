#!/usr/bin/env python3
"""The Amiga palettes: for each 16-line row of a round's tilemaps 7 colours for the
foreground and 8 for the background; and the 16 of the HUD.

Bobs and text cross the rows and keep their pens, so all rows' palettes for the front are
made together: a pen has much the same colour everywhere if bobs use it, and otherwise what
the row's tiles need.

usage: palettes.py romdir out.bin [preview.png]

Needs out/samples (tools/samples.py). out.bin, big-endian 12-bit colours: 30 sets (27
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


WALLS = [1, 4, 8, 10, 22]           # rounds between large plain walls, where rows with colours of
                                    # their own show as stripes: all rows get the same


TIE = 150                             # how much such rows matter against their own colours
BOBS = .5, .2                       # how much the bobs matter against the tiles: the better of these


def fit_front(rows, others, pull, seed=1):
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
            # the same colour in two neighbouring rows, as in a tree's trunk: [item, item, weight]
            at = {(a, b): i for i, (a, b) in enumerate(zip(k, r))}
            ties = np.array([(i, at[a, b + 1 & 15], min(w[a, b], w[a, b + 1 & 15])) for (a, b), i in at.items() if (a, b + 1 & 15) in at] or np.zeros((0, 3)))
        else:                           # they can turn up in any row
            col.append(c); use.append(w + t[i, None] ** .5 * .004)
    ntiles = len(col[0]) if big else 0
    col, use = np.vstack(col), np.vstack(use)
    rowof = use[:ntiles].argmax(1)
    if not ntiles: ties = np.zeros((0, 3))
    tot = use.sum(1)
    cost = lambda cen: sum(dist(col, cen[r]) * use[:, r:r + 1] for r in range(16))
    if pull > 100: ties = ties[:0]      # all rows are the same there
    tx, ty, tw = ties[:, 0].astype(int), ties[:, 1].astype(int), ties[:, 2] * TIE
    apart = lambda a, b: (((a - b) @ M) ** 2).sum(-1)
    def tied(cen, d, pen):              # d and what it costs a colour not to look as it does next door
        d, shown = d.copy(), cen[rowof, pen[:ntiles]]
        for x, y in (tx, ty), (ty, tx): np.add.at(d, x, apart(cen[rowof[x]], shown[y][:, None]) * tw[:, None])
        return d
    best, rng = None, np.random.default_rng(seed)
    for t in range(24):
        cen, far = [], np.full(len(col), 1e9)
        for _ in range(7):
            p = far * tot
            if not p.sum(): p = tot
            k = p.argmax() if t == 0 else rng.choice(len(col), p=p / p.sum())
            cen.append(col[k]); far = np.minimum(far, dist(col, col[k:k + 1])[:, 0])
        cen = np.repeat(np.array(cen)[None], 16, 0)
        last, pen = 1e99, None
        for _ in range(40):
            d = cost(cen)
            if pen is not None: d = tied(cen, d, pen)
            pen, c = d.argmin(1), d.min(1).sum()
            if c > last * .9999: break
            last = c
            for j in range(7):
                q = use * (pen == j)[:, None]
                n, a = q.sum(0), q.T @ col
                if n.sum():
                    k = n.sum() * pull
                    # rows that share colours pull at each other's pen, so that those look the same in both
                    L = np.diag(n + k)
                    for i in np.nonzero((pen[tx] == j) & (pen[ty] == j))[0]:
                        x, y, w = rowof[tx[i]], rowof[ty[i]], tw[i]
                        L[x, x] += w; L[y, y] += w; L[x, y] -= w; L[y, x] -= w
                    cen[:, j] = np.linalg.solve(L, a + k * a.sum(0) / n.sum())
        cen = np.round(cen)
        d = cost(cen)
        pen = d.argmin(1)
        c = d.min(1).sum() + (apart(cen[rowof[tx], pen[tx]], cen[rowof[ty], pen[ty]]) * tw).sum()
        if best is None or c < best[0]: best = c, cen, pen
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


def samples(r):
    """a round's states: its scenery's, and those of the temples at its two ends"""
    load = lambda n: pickle.load(open(os.path.join(rygar_emu.ROOT, 'out', 'samples', n), 'rb'))
    S = load('r%02d.pkl' % r)
    S = S[::max(1, len(S) // 30)]
    ends = (load('t%02d.pkl' % (r - 1))[1][::3] if 0 < r < 27 else []) + (load('t%02d.pkl' % r)[0][1::2] if r < 26 else [])
    return S, ends


TOP, BOT = 24, 208                  # the lines between the HUD's


def colours(e, r, S, hud, bobs=BOBS[0], seed=1):
    """a set for the states S; the HUD's colours go to hud"""
    front, rows, yy = np.zeros((3, 16, 4096)), [[] for _ in range(16)], np.arange(224)
    for s in S:
        e.restore(s)
        pal, full, bg, f, b, t = layers(e, r in SUN)
        if not pal.any(): continue
        f[:TOP] = f[BOT:] = b[:TOP] = b[BOT:] = t[:TOP] = t[BOT:] = False
        code, frow = pal[full] @ [256, 16, 1], (yy + 16 + int(e.scroll[2])) >> 4 & 15
        for h, m in zip(front, (f, b, t)):
            for k in range(16):
                m1 = m[frow == k]
                h[k] += np.bincount(code[frow == k][m1], minlength=4096)
        row = (yy + 16 + int(e.scroll[5])) >> 4 & 15
        for k in range(16):
            m = (row == k) & (yy >= TOP) & (yy < BOT)
            if m.any(): rows[k].append(pal[bg[m]].reshape(-1, 3))
        if r < 27: hud.append(np.vstack([pal[full[:TOP]].reshape(-1, 3), pal[full[BOT:]].reshape(-1, 3)]))
    if r in WALLS: usual, front = fit_front(front[0], [(front[1], .2), (front[2], .06)], 1e4, seed)
    else: usual, front = fit_front(front[0], [(front[1], bobs), (front[2], .15)], .15 if r == 28 else .04, seed)
    if r in WALLS: rows = [sum(rows, [])] * 16
    if r in SUN:                        # pen 7 is the empty background's alone
        sky = pal[256]
        rows = [[np.concatenate(x)] if x else x for x in rows]
        rows = [[x[0][(x[0] != sky).any(1)]] if x else x for x in rows]
    back = [fit(*count(np.concatenate(x)), 7 if r in SUN else 8, [(0, 0, 0)]) if x and len(x[0]) else None for x in rows]
    if r in SUN: back = [np.vstack([x, sky]) if x is not None else None for x in back]
    for k in range(16):                 # rows that never showed: like the nearest one
        if back[k] is None: back[k] = next(back[j] for d in range(16) for j in (k - d, k + d) if 0 <= j < 16 and back[j] is not None)
    return usual, front, back


FLAT = 1                            # two shades side by side that come out as one, as in a bush without its shading
SEAM = 16                           # a colour that changes from one row to the next, against one that is only wrong


def error(e, r, S, front, back, usual=None):
    """how far the states' scenery is from the arcade's in these colours; with usual, the bobs too"""
    total = n = 0
    for s in S:
        e.restore(s)
        pal, full, bg, f, b, t = layers(e, r in SUN)
        if not pal.any(): continue
        n += 1
        for y in range(TOP, BOT):
            m, rest = f[y], ~(f | b | t)[y]
            k = (y + 16 + int(e.scroll[2])) >> 4 & 15
            for px, c in ((full[y][m], front[k]), (bg[y][rest], back[(y + 16 + int(e.scroll[5])) >> 4 & 15])):
                if len(px): total += dist(pal[px], c).min(1).sum()
            if FLAT and m.any():
                q = pal[full[y]]
                pen = dist(q, front[k]).argmin(1)
                same = m[1:] & m[:-1] & (pen[1:] == pen[:-1]) & (full[y][1:] != full[y][:-1])
                total += (((q[1:][same] - q[:-1][same]) @ M) ** 2).sum() * FLAT
            if usual is not None and b[y].any():
                q = pal[full[y][b[y]]]
                total += (((q - front[k][dist(q, usual).argmin(1)]) @ M) ** 2).sum()
            if y > TOP and k != (y + 15 + int(e.scroll[2])) >> 4 & 15:
                m = m & f[y - 1] & (full[y] == full[y - 1])     # as a tree's trunk goes on
                if m.any():
                    q = pal[full[y][m]]
                    a, b2 = front[k][dist(q, front[k]).argmin(1)], front[k - 1 & 15][dist(q, front[k - 1 & 15]).argmin(1)]
                    total += (((a - b2) @ M) ** 2).sum() * SEAM
    return total / max(n, 1)


def main():
    e = rygar_emu.Rygar(sys.argv[1])
    out, hud, prev = [], [], []
    top, bot = TOP, BOT
    yy = np.arange(224)
    for r in range(30):
        S, ends = samples(r)
        best = None
        # Fitted a few ways, and the one kept whose scenery is nearest the arcade's and keeps most of its shading.
        # The temples are on show for seconds only and the bobs are not counted: chosen by eye from candidates
        # of rounds 1 to 3, this is the measure that agreed.
        for more in ([], ends * 3) if ends else ([],):  # last the scenery: the sky is its
            for bobs in BOBS if r not in WALLS else BOBS[:1]:
                for seed in (1, 2) if r < 27 else (1,):
                    h = []
                    c = colours(e, r, more + S, h, bobs, seed)
                    bad = error(e, r, S[::2], *c[1:]) * .9 + error(e, r, ends[::2], *c[1:]) * .1
                    if best is None or bad < best[0]: best = bad, c, h, len(more), bobs
        usual, front, back = best[1]
        hud += best[2]
        print('set %d: error %.0f with %d of the temples, bobs %s' % (r, best[0] / 1000, best[3], best[4] if ends else ''), flush=True)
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

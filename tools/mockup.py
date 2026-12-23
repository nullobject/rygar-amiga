#!/usr/bin/env python3
"""Mock-ups of the arcade picture within OCS limits, from saved machine states.

usage: mockup.py romdir out.png state...

Columns: the arcade picture; one 32-colour playfield (background, foreground
and sprites share 32 colours); dual playfield (8 + 7 colours, new ones from
the copper every 16 lines; sprites are drawn into the front playfield).
The HUD rows are left as they are: the copper gives them their own colours.
"""
import os, sys
import numpy as np
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import rygar_emu

W = np.array([3., 4., 2.])  # weight of R, G, B in a colour difference


def reduce(px, k):
    """px (n, 3) in 0-15 -> the same pixels in at most k 12-bit colours"""
    col, inv, cnt = np.unique(px, axis=0, return_inverse=True, return_counts=True)
    inv = inv.ravel()
    if len(col) <= k: return px
    d = lambda a, b: (((a[:, None] - b[None]) * W) ** 2).sum(2)
    wt = cnt ** 0.6                       # small but distinct colours should survive
    cen = [col[cnt.argmax()].astype(float)]
    while len(cen) < k:
        cen.append(col[(d(col, np.array(cen)).min(1) * wt).argmax()].astype(float))
    cen = np.array(cen)
    for _ in range(20):
        a = d(col, cen).argmin(1)
        for j in range(k):
            m = a == j
            if m.any(): cen[j] = (col[m] * wt[m, None]).sum(0) / wt[m].sum()
    cen = np.round(cen)
    return cen[d(col, cen).argmin(1)].astype(int)[inv]


def main():
    from PIL import Image
    e = rygar_emu.Rygar(sys.argv[1])
    rows = []
    for st in sys.argv[3:]:
        e.restore(open(st, 'rb').read())
        pal = e.palette().astype(int)
        full, bg = e.indices(15), e.indices(8)
        front = full != bg                                  # pixel comes from the front layers
        top, bot = 24, 208
        area = slice(top, bot)
        a = pal[full]
        one, dual = a.copy(), a.copy()
        px = a[area].reshape(-1, 3)
        one[area] = reduce(px, 32).reshape(a[area].shape)
        for y in range(top, bot, 16):
            s = slice(y, min(y + 16, bot))
            f = front[s]
            t = a[s].copy()
            if (~f).any(): t[~f] = reduce(t[~f], 8)
            if f.any(): t[f] = reduce(t[f], 7)
            dual[s] = t
        n = lambda q: len(np.unique(q.reshape(-1, 3), axis=0))
        err = lambda q: np.sqrt((((q[area] - a[area]) * W) ** 2).sum(2).mean())
        print(os.path.basename(st), 'colours: picture', n(a[area]), 'background', n(pal[bg][area]),
              'front', n(a[area][front[area]]), '| error 32-colour %.2f dual %.2f' % (err(one), err(dual)))
        rows.append(np.hstack([np.pad(x, ((2, 2), (2, 2), (0, 0))) for x in (a, one, dual)]))
    im = Image.fromarray((np.vstack(rows) * 17).astype(np.uint8))
    im.save(sys.argv[2])


if __name__ == '__main__':
    main()

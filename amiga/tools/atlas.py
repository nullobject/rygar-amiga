#!/usr/bin/env python3
"""Regenerates Arcade-vs-Amiga visual comparison atlases from build/palettes.bin:
  - atlas-enemies.png: 2x side-by-side atlas of distinct enemy sprites across all palettes
  - atlas-temples.png: stage transition temples (Arcade | Amiga before jump | Amiga after jump)
  - atlas-stages.png:  all 27 rounds in-context gameplay (Arcade | Amiga)

usage: atlas.py romdir palettes.bin outdir
"""
import os, pickle, sys
import numpy as np
from PIL import Image, ImageDraw

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [HERE, os.path.join(HERE, '..', '..', 'tools')]
import palettes as P, rygar_emu

SET = 7 + 16 * 7 + 16 * 8
SPACED = [0, 1, 4, 5, 16, 17, 20, 21]


def load_sets(path):
    with open(path, 'rb') as f:
        w = np.frombuffer(f.read(), '>u2')
    rgb = lambda a: np.stack([(a >> 8) & 15, (a >> 4) & 15, a & 15], -1)
    sets = []
    for r in range(30):
        s = w[r * SET:(r + 1) * SET]
        sets.append((rgb(s[:7]), rgb(s[7:7 + 16 * 7]).reshape(16, 7, 3), rgb(s[7 + 16 * 7:]).reshape(16, 8, 3)))
    return sets


def render_frame(e, st, set_idx, sets):
    """Render arcade and Amiga playfield (TOP..BOT) for a saved machine state."""
    e.restore(st)
    sun = set_idx in P.SUN
    pal, full, bg, f, b, t = P.layers(e, sun)
    a = pal[full]
    if sun:
        m = ~(f | b | t) & ~((full != e.indices(14)) & (full < 16))
        a[m] = pal[bg[m]]
    o = a.copy()
    usual, front, back = sets[set_idx]
    yy = np.arange(224)
    brow = (yy + 16 + int(e.scroll[5])) >> 4 & 15
    sx, sy = int(e.scroll[0]), int(e.scroll[2])
    for y in range(P.TOP, P.BOT):
        o[y] = back[brow[y]][P.dist(pal[bg[y]], back[brow[y]]).argmin(1)]
        c = front[(y + 16 + sy) >> 4 & 15]
        m = f[y]
        if m.any():
            xs = np.nonzero(m)[0]
            o[y][m] = P.dither_fg_row(a[y][m], c, y + sy, xs + sx)
        m = t[y]
        if m.any():
            o[y][m] = c[P.dist(a[y][m], usual).argmin(1)]
        m = b[y]
        if m.any():
            xs = np.nonzero(m)[0]
            fi = full[y, xs]
            pens = np.empty(len(xs), int)
            for sp in np.unique(fi >> 4):
                pa, pb = P.dither_bob_pal(pal[sp * 16:sp * 16 + 16], usual)
                sm = (fi >> 4) == sp
                ci = fi[sm] & 15
                pens[sm] = np.where(((xs[sm] ^ y) & 1) == 1, pb[ci], pa[ci])
            o[y][m] = c[pens]
    pl = (full != e.indices(14)) & (full < 16)
    o[pl] = a[pl]
    return a[P.TOP:P.BOT], o[P.TOP:P.BOT]


def decode_sprite(spr_gfx, code, size, fx, fy):
    tiles = 1 << size
    base = code & ~((1 << (size << 1)) - 1)
    h = 8 * tiles
    out = np.zeros((h, h), np.uint8)
    for ty in range(tiles):
        for tx in range(tiles):
            sx = tiles - 1 - tx if fx else tx
            sy = tiles - 1 - ty if fy else ty
            tile = spr_gfx[(base + (SPACED[sx] | (SPACED[sy] << 1))) & 4095]
            if fx: tile = tile[:, ::-1]
            if fy: tile = tile[::-1, :]
            out[ty * 8:(ty + 1) * 8, tx * 8:(tx + 1) * 8] = tile
    return out


def make_enemies(e, sets, out_path):
    spr_gfx = e.gfx['spr'].reshape(4096, 8, 8)
    entries = {}
    stats = {p: [0, 0.0, 0.0, 0.0] for p in range(1, 16)}  # px, err, arc_sat, ami_sat
    for r in range(27):
        S, _ = P.samples(r)
        usual = sets[r][0]
        for st in S:
            e.restore(st)
            pal = e.palette().astype(int)
            spr = e.ram[0x2000:0x2400].reshape(128, 8)
            for idx in range(128):
                s = spr[idx]
                if not (s[0] & 4): continue
                if r in P.SUN and idx < 9 and (s[3] >> 6) == 3: continue
                p = int(s[3] & 15)
                if p == 0: continue
                y = int(s[4]) - ((int(s[3]) & 0x20) << 3)
                x = int(s[5]) - ((int(s[3]) & 0x10) << 4)
                sz = int(s[2] & 3)
                h = 8 << sz
                if y >= P.BOT or y + h <= P.TOP or x >= 256 or x + h <= 0: continue
                code = (int(s[0] & 0xf0) << 4) | int(s[1])
                pix = decode_sprite(spr_gfx, code, sz, int(s[0] & 1), int(s[0] & 2))
                m = pix != 0
                npx = int(m.sum())
                if npx < 40: continue
                spal = pal[p * 16:p * 16 + 16]
                pa, pb = P.dither_bob_pal(spal, usual)
                arc = spal[pix[m]]
                ami_eff = 0.5 * (usual[pa[pix[m]]] + usual[pb[pix[m]]])
                st_p = stats[p]
                st_p[0] += npx
                st_p[1] += float(np.sqrt(((arc - ami_eff) ** 2).sum(1)).sum())
                st_p[2] += float((arc.max(1) - arc.min(1)).sum())
                st_p[3] += float((ami_eff.max(1) - ami_eff.min(1)).sum())
                if sz >= 1:
                    key = (p, code >> 5, sz)
                    if key not in entries or npx > entries[key][0]:
                        entries[key] = (npx, r, p, code, sz, spal.copy(), pix)

    by_pal = {}
    for v in entries.values(): by_pal.setdefault(v[2], []).append(v)
    selected = []
    for p in sorted(by_pal):
        selected.extend(sorted(by_pal[p], key=lambda x: (x[1], x[3])))

    cw, ch, cols = 160, 104, 8
    rows = (len(selected) + cols - 1) // cols
    im = Image.new('RGB', (cols * cw + 16, rows * ch + 36), (26, 28, 34))
    dr = ImageDraw.Draw(im)
    dr.text((12, 10), 'RYGAR ENEMY ATLAS (2x):  LEFT = ARCADE  |  RIGHT = AMIGA', fill=(235, 235, 235))
    bg_col = np.array([3, 4, 6], int)
    for i, (npx, r, p, code, sz, spal, pix) in enumerate(selected):
        cx, cy = 8 + (i % cols) * cw, 32 + (i // cols) * ch
        usual = sets[r][0]
        nfix = 7 if r in P.WALLS else 6
        h, m = pix.shape[0], pix != 0
        yy, xx = np.indices((h, h))
        chk = ((xx ^ yy) & 1) == 1
        pa, pb = P.dither_bob_pal(spal, usual)
        arc_px = spal[pix[m]]
        ami_px = np.where(chk[m, None], usual[pb[pix]][m], usual[pa[pix]][m])
        ami_eff = 0.5 * (usual[pa[pix[m]]] + usual[pb[pix[m]]])
        err = float(np.sqrt(((arc_px - ami_eff) ** 2).sum(1)).mean())
        dr.rectangle([cx + 2, cy + 2, cx + cw - 4, cy + ch - 4], fill=(38, 42, 52), outline=(65, 70, 82))
        dr.text((cx + 6, cy + 5), 'P%02d R%02d #%03x err=%.1f' % (p, r + 1, code, err), fill=(215, 220, 230))
        sc = 1 if h >= 64 else 2
        for slot, px_arr in enumerate((arc_px, ami_px)):
            buf = np.broadcast_to(bg_col, (h, h, 3)).copy()
            buf[m] = px_arr
            tile = Image.fromarray((buf * 17).astype(np.uint8)).resize((h * sc, h * sc), Image.NEAREST)
            im.paste(tile, (cx + 10 + slot * 72 + (64 - h * sc) // 2, cy + 19 + (64 - h * sc) // 2))
        for j in range(nfix):
            dr.rectangle([cx + 8 + j * 20, cy + 87, cx + 25 + j * 20, cy + 96],
                         fill=tuple(int(v * 17) for v in usual[j]), outline=(15, 15, 18))
    im.save(out_path)
    tot_px = sum(v[0] for v in stats.values()) or 1
    tot_err = sum(v[1] for v in stats.values()) / tot_px
    tot_as = sum(v[2] for v in stats.values()) or 1.0
    tot_ms = sum(v[3] for v in stats.values())
    print('enemies: %d sprites -> %s (mean RGB err=%.2f, sat=%.0f%%)' % (
        len(selected), out_path, tot_err, 100.0 * tot_ms / tot_as))


def make_temples(e, sets, out_path):
    tiles, snaps, errs = [], [], []
    for t_idx in range(26):
        path = os.path.join(rygar_emu.ROOT, 'out', 'samples', 't%02d.pkl' % t_idx)
        if not os.path.exists(path): continue
        with open(path, 'rb') as f: before, after = pickle.load(f)
        if not before or not after: continue
        aa, oa = render_frame(e, after[0], t_idx + 1, sets)
        _, ob = render_frame(e, before[-1], t_idx, sets)
        _, oa_old = render_frame(e, after[0], t_idx, sets)
        snap = float(np.sqrt(((oa - oa_old).astype(float) ** 2).sum(2)).mean())
        err = float(np.sqrt(((aa - oa).astype(float) ** 2).sum(2)).mean())
        snaps.append(snap); errs.append(err)
        strip = (np.hstack([aa, ob, oa]) * 17).astype(np.uint8)
        card = Image.new('RGB', (strip.shape[1], strip.shape[0] + 18), (26, 28, 34))
        card.paste(Image.fromarray(strip), (0, 18))
        dr = ImageDraw.Draw(card)
        dr.text((6, 3), 'T%02d (R%02d->R%02d)  ARCADE | AMIGA BEFORE | AMIGA AFTER   snap=%.2f  err=%.2f' % (
            t_idx + 1, t_idx + 1, t_idx + 2, snap, err), fill=(225, 230, 235))
        tiles.append(card)
    if not tiles: return
    cols = 2
    cw, ch = tiles[0].size
    rows = (len(tiles) + cols - 1) // cols
    im = Image.new('RGB', (cols * cw + 8, rows * ch), (18, 20, 24))
    for i, card in enumerate(tiles):
        im.paste(card, ((i % cols) * (cw + 8), (i // cols) * ch))
    im.save(out_path)
    print('temples: %d transitions -> %s (mean snap=%.2f, max=%.2f, mean err=%.2f)' % (
        len(tiles), out_path, np.mean(snaps), np.max(snaps), np.mean(errs)))


def make_stages(e, sets, out_path):
    cards = []
    for r in range(27):
        S, _ = P.samples(r)
        best_st, best_cnt = S[0], -1
        for st in S:
            e.restore(st)
            _, _, _, _, b, _ = P.layers(e, r in P.SUN)
            b[:P.TOP] = b[P.BOT:] = False
            cnt = int(b.sum())
            if cnt > best_cnt: best_cnt, best_st = cnt, st
        a, o = render_frame(e, best_st, r, sets)
        err = float(np.sqrt(((a - o).astype(float) ** 2).sum(2)).mean())
        strip = (np.hstack([a, o]) * 17).astype(np.uint8)
        card = Image.new('RGB', (strip.shape[1], strip.shape[0] + 18), (26, 28, 34))
        card.paste(Image.fromarray(strip), (0, 18))
        dr = ImageDraw.Draw(card)
        dr.text((6, 3), 'Round %02d   LEFT = ARCADE  |  RIGHT = AMIGA   err=%.2f' % (r + 1, err), fill=(225, 230, 235))
        cards.append(card)
    cols = 3
    cw, ch = cards[0].size
    rows = (len(cards) + cols - 1) // cols
    im = Image.new('RGB', (cols * cw + 12, rows * ch), (18, 20, 24))
    for i, card in enumerate(cards):
        im.paste(card, ((i % cols) * (cw + 6), (i // cols) * ch))
    im.save(out_path)
    print('stages:  %d rounds -> %s' % (len(cards), out_path))


def main():
    if len(sys.argv) < 4:
        sys.exit('usage: atlas.py romdir palettes.bin outdir')
    romdir, pal_bin, outdir = sys.argv[1:4]
    os.makedirs(outdir, exist_ok=True)
    sets = load_sets(pal_bin)
    e = rygar_emu.Rygar(romdir)
    make_enemies(e, sets, os.path.join(outdir, 'atlas-enemies.png'))
    make_temples(e, sets, os.path.join(outdir, 'atlas-temples.png'))
    make_stages(e, sets, os.path.join(outdir, 'atlas-stages.png'))


if __name__ == '__main__':
    main()

#!/usr/bin/env python3
"""Generate Arcade-vs-Amiga visual inspection atlases for Rygar Amiga rounds.

usage: atlas.py <romdir> <palettes.bin> <outdir> [rounds...]

Reads build/palettes.bin and out/samples/*.pkl and writes PNG atlases into
<outdir> (typically ../out/atlas, which is gitignored):
  - atlas-sprites-r<NN>.png : 2x side-by-side (LEFT = ARCADE | RIGHT = AMIGA)
                              player (hardware sprites), enemies/bosses (2x2
                              dithered bobs), and shots/pickups/effects with
                              mean RGB error (/255) and palette swatches.
  - atlas-tiles-r<NN>.png   : 16-row Copper palette table (FG 7 pens | BG 8 pens)
                              plus 2x side-by-side unique FG and BG tiles for
                              the round.
  - atlas-stages.png        : All 27 rounds in-context gameplay (ARCADE | AMIGA)
                              with palette swatches and mean RGB error (/255).
  - atlas-enemies.png       : Global distinct enemy atlas across all 15 palettes
                              and 27 rounds.
  - atlas-temples.png       : All 26 round-transition temples (ARCADE | AMIGA
                              BEFORE | AMIGA AFTER) with snap and RGB error.
"""
import os
import pickle
import sys

import numpy as np
from PIL import Image, ImageDraw

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [HERE, os.path.join(HERE, '..', '..', 'tools')]
import palettes as P
import rygar_emu

SET = 7 + 16 * 7 + 16 * 8
SPACED = [0, 1, 4, 5, 16, 17, 20, 21]

BG_CARD = (26, 28, 36)
BG_PAGE = (18, 20, 26)
HDR_BG = (38, 44, 58)
TOP_BG = (28, 32, 44)
BORDER = (58, 64, 80)
WARN_BORDER = (200, 90, 90)
WARN_ERR = 28.0  # /255 mean RGB error highlight threshold


def load_sets(path):
    with open(path, 'rb') as f:
        w = np.frombuffer(f.read(), '>u2')
    rgb = lambda a: np.stack([(a >> 8) & 15, (a >> 4) & 15, a & 15], -1)
    sets = []
    for r in range(30):
        s = w[r * SET:(r + 1) * SET]
        sets.append((
            rgb(s[:7]),
            rgb(s[7:7 + 16 * 7]).reshape(16, 7, 3),
            rgb(s[7 + 16 * 7:]).reshape(16, 8, 3),
        ))
    return sets


def draw_palette_strip(dr, rgb255, x0, y0, sw=12, sh=12, mark_last=None):
    for i, c in enumerate(rgb255):
        x = x0 + i * (sw + 1)
        outline = mark_last if (mark_last is not None and i == len(rgb255) - 1) else (12, 14, 18)
        dr.rectangle([x, y0, x + sw - 1, y0 + sh - 1],
                     fill=(int(c[0]), int(c[1]), int(c[2])), outline=outline)


def strip_invincibility(e):
    """Remove samples.py invincibility aura sprite and '* NN *' row-8 timer text."""
    spr = e.ram[0x2000:0x2400]
    for idx in range(128):
        off = idx * 8
        if (spr[off] & 4) and (spr[off + 3] & 15) == 0 and (spr[off + 2] & 3) == 2:
            code = ((int(spr[off]) & 0xf0) << 4) | int(spr[off + 1])
            if 0xe80 <= code <= 0xeff:
                spr[off] &= 0xfb
    e.ram[0x1000 + 8 * 32 + 1:0x1000 + 8 * 32 + 31] = 0x20


def render_frame(e, st, set_idx, sets, clean=False):
    """Render arcade and Amiga playfield (TOP..BOT) as 0..15 RGB arrays."""
    e.restore(st)
    if clean:
        strip_invincibility(e)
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
            if fx:
                tile = tile[:, ::-1]
            if fy:
                tile = tile[::-1, :]
            out[ty * 8:(ty + 1) * 8, tx * 8:(tx + 1) * 8] = tile
    return out


def render_bob_pair(pix, spal, usual, is_player=False):
    """Return (arc_rgb255, ami_rgb255, mean_abs_err_255) cropped tightly around non-zero pixels."""
    m = pix != 0
    ys, xs = np.nonzero(m)
    if len(ys) == 0:
        z = np.full((16, 16, 3), BG_CARD, np.uint8)
        return z, z, 0.0
    h = pix.shape[0]
    y0, y1 = max(0, int(ys.min()) - 1), min(h, int(ys.max()) + 2)
    x0, x1 = max(0, int(xs.min()) - 1), min(h, int(xs.max()) + 2)
    sub = pix[y0:y1, x0:x1]
    sm = sub != 0
    arc = np.full((y1 - y0, x1 - x0, 3), BG_CARD, np.uint8)
    ami = np.full((y1 - y0, x1 - x0, 3), BG_CARD, np.uint8)
    arc_px = spal[sub[sm]]
    arc[sm] = (arc_px * 17).astype(np.uint8)
    if is_player:
        ami[sm] = (arc_px * 17).astype(np.uint8)
        return arc, ami, 0.0
    pa, pb = P.dither_bob_pal(spal, usual)
    yy, xx = np.indices(sub.shape)
    chk = (((xx + x0) ^ (yy + y0)) & 1) == 1
    ami_px = np.where(chk[sm, None], usual[pb[sub]][sm], usual[pa[sub]][sm])
    ami[sm] = (ami_px * 17).astype(np.uint8)
    ami_eff = 0.5 * (usual[pa[sub[sm]]] + usual[pb[sub[sm]]])
    err = float(np.abs((arc_px - ami_eff) * 17.0).mean())
    return arc, ami, err


def render_card_section(group, cell_w, cell_h, cols, title):
    """Render a titled oscar-amiga-style section of side-by-side (ARCADE | AMIGA) cards."""
    if not group:
        return None
    rows = (len(group) + cols - 1) // cols
    hdr, lbl_h = 26, 20
    W = cols * cell_w
    H = hdr + rows * (cell_h + lbl_h)
    im = Image.new('RGB', (W, H), BG_PAGE)
    dr = ImageDraw.Draw(im)
    dr.rectangle([0, 0, W, hdr - 1], fill=HDR_BG)
    dr.text((10, 7), title, fill=(238, 242, 255))
    half_w = (cell_w - 14) // 2
    for i, (lbl, a_im, o_im, err) in enumerate(group):
        r, c = divmod(i, cols)
        x0, y0 = c * cell_w, hdr + r * (cell_h + lbl_h)
        outline = WARN_BORDER if err >= WARN_ERR else BORDER
        dr.rectangle([x0 + 2, y0 + 2, x0 + cell_w - 3, y0 + cell_h + lbl_h - 3],
                     fill=BG_CARD, outline=outline)
        mid_x = x0 + cell_w // 2
        dr.line([(mid_x, y0 + 6), (mid_x, y0 + cell_h - 4)], fill=(44, 48, 60))
        s = 2
        while (a_im.shape[1] * s > half_w - 4 or a_im.shape[0] * s > cell_h - 10) and s > 1:
            s -= 1
        for slot, arr in enumerate((a_im, o_im)):
            sp = Image.fromarray(arr).resize((arr.shape[1] * s, arr.shape[0] * s), Image.NEAREST)
            sx = x0 + 5 + slot * (half_w + 4) + (half_w - sp.width) // 2
            sy = y0 + (cell_h - sp.height) // 2
            im.paste(sp, (sx, sy))
        txt_col = (255, 160, 140) if err >= WARN_ERR else (220, 228, 240)
        dr.text((x0 + 8, y0 + cell_h + 2), lbl, fill=txt_col)
    return im


def make_round_sprites(e, r, sets, out_path):
    """Build per-round 2x side-by-side (ARCADE | AMIGA) sprite atlas."""
    spr_gfx = e.gfx['spr'].reshape(4096, 8, 8)
    S, _ = P.samples(r)
    usual = sets[r][0]
    nfix = 7 if r in P.WALLS else 6
    player_pal = None
    players, enemies, smalls = {}, {}, {}

    for st in S:
        e.restore(st)
        pal = e.palette().astype(int)
        if player_pal is None:
            player_pal = pal[:16].copy()
        spr = e.ram[0x2000:0x2400].reshape(128, 8)
        for idx in range(128):
            s = spr[idx]
            if not (s[0] & 4):
                continue
            if r in P.SUN and idx < 9 and (s[3] >> 6) == 3:
                continue
            p = int(s[3] & 15)
            y = int(s[4]) - ((int(s[3]) & 0x20) << 3)
            x = int(s[5]) - ((int(s[3]) & 0x10) << 4)
            sz = int(s[2] & 3)
            h = 8 << sz
            if y >= P.BOT or y + h <= P.TOP or x >= 256 or x + h <= 0:
                continue
            code = (int(s[0] & 0xf0) << 4) | int(s[1])
            if p == 0 and sz == 2 and 0xe80 <= code <= 0xeff:
                continue  # invincibility aura from samples.py
            pix = decode_sprite(spr_gfx, code, sz, int(s[0] & 1), int(s[0] & 2))
            npx = int((pix != 0).sum())
            if npx < 12:
                continue
            spal = pal[p * 16:p * 16 + 16].copy()
            if p == 0:
                key = (sz, code >> 5)
                if key not in players or npx > players[key][0]:
                    players[key] = (npx, p, code, sz, spal, pix)
            elif sz >= 1 and npx >= 40:
                key = (p, code >> 5, sz)
                if key not in enemies or npx > enemies[key][0]:
                    enemies[key] = (npx, p, code, sz, spal, pix)
            else:
                key = (p, code >> 3, sz)
                if key not in smalls or npx > smalls[key][0]:
                    smalls[key] = (npx, p, code, sz, spal, pix)

    player_cards = []
    for _, p, code, sz, spal, pix in sorted(players.values(), key=lambda x: (-x[3], x[2])):
        a_im, o_im, err = render_bob_pair(pix, spal, usual, is_player=True)
        player_cards.append((f'RYGAR #{code:03x} ({8 << sz}px)  0.0', a_im, o_im, err))

    enemy_cards = []
    for _, p, code, sz, spal, pix in sorted(enemies.values(), key=lambda x: (x[1], -x[3], x[2])):
        a_im, o_im, err = render_bob_pair(pix, spal, usual, is_player=False)
        enemy_cards.append((f'P{p:02d} #{code:03x}  err={err:.1f}', a_im, o_im, err))

    small_cards = []
    for _, p, code, sz, spal, pix in sorted(smalls.values(), key=lambda x: (x[1], x[2]))[:24]:
        a_im, o_im, err = render_bob_pair(pix, spal, usual, is_player=False)
        small_cards.append((f'P{p:02d} #{code:03x}  err={err:.1f}', a_im, o_im, err))

    page_w = 1280
    secs = []
    if player_cards:
        secs.append(render_card_section(
            player_cards, page_w // 6, 86, 6,
            f'PLAYER & DISKARMOR  (HARDWARE SPRITES, 15 COLOURS, LEFT = ARCADE  |  RIGHT = AMIGA)',
        ))
    if enemy_cards:
        secs.append(render_card_section(
            enemy_cards, page_w // 6, 98, 6,
            f'ENEMIES & BOSSES  ({len(enemy_cards)} sprites, 2x2 DITHERED BOBS, LEFT = ARCADE  |  RIGHT = AMIGA)',
        ))
    if small_cards:
        secs.append(render_card_section(
            small_cards, page_w // 6, 70, 6,
            f'SHOTS, PICKUPS & EFFECTS  ({len(small_cards)} sprites, LEFT = ARCADE  |  RIGHT = AMIGA)',
        ))

    top_h = 44
    total_h = top_h + sum(s.height for s in secs)
    page = Image.new('RGB', (page_w, max(top_h + 40, total_h)), BG_PAGE)
    dr = ImageDraw.Draw(page)
    dr.rectangle([0, 0, page_w, top_h - 1], fill=TOP_BG)
    mode = '7 steady (WALLS)' if r in P.WALLS else '6 steady + 1 copper'
    dr.text((10, 6),
            f'RYGAR ROUND {r + 1:02d} SPRITE ATLAS  ({len(enemy_cards)} enemies, '
            f'{len(small_cards)} small, {mode}, err in /255)',
            fill=(245, 248, 255))
    dr.text((10, 24), 'BOB PENS:', fill=(175, 185, 205))
    draw_palette_strip(dr, usual[:nfix] * 17, 74, 23, sw=13, sh=12)
    if player_pal is not None:
        dr.text((186, 24), 'HW SPRITE:', fill=(175, 185, 205))
        draw_palette_strip(dr, player_pal[1:] * 17, 258, 23, sw=12, sh=12)
    y = top_h
    for s in secs:
        page.paste(s, (0, y))
        y += s.height
    page.save(out_path)


def make_round_tiles(e, r, sets, out_path):
    """Build per-round Copper palette table + 2x side-by-side unique FG & BG tile atlas."""
    fg_gfx = e.gfx['fg'].reshape(1024, 16, 16)
    bg_gfx = e.gfx['bg'].reshape(1024, 16, 16)
    S, _ = P.samples(r)
    usual, front, back = sets[r]
    sun = r in P.SUN
    walls = r in P.WALLS

    fg_tiles, bg_tiles = {}, {}
    for st in S:
        e.restore(st)
        pal = e.palette().astype(int)
        sky = pal[0x100]
        sy, by = int(e.scroll[2]), int(e.scroll[5])
        for ty in range(16):
            fg_row = ((ty * 16 + sy) >> 4) & 15
            bg_row = ((ty * 16 + by) >> 4) & 15
            for tx in range(32):
                idx = ty * 32 + tx
                # FG tile
                fc = int(e.ram[0x1800 + idx]) | ((int(e.ram[0x1a00 + idx]) & 3) << 8)
                fp = (int(e.ram[0x1a00 + idx]) >> 4) & 15
                if fc and (fc, fp) not in fg_tiles:
                    t = fg_gfx[fc]
                    if (t != 0).any():
                        fg_tiles[(fc, fp)] = (t, pal[0x200 + fp * 16:0x200 + fp * 16 + 16].copy(), fg_row)
                # BG tile
                bc = int(e.ram[0x1c00 + idx]) | ((int(e.ram[0x1e00 + idx]) & 3) << 8)
                bp = (int(e.ram[0x1e00 + idx]) >> 4) & 15
                if bc and (bc, bp) not in bg_tiles:
                    t = bg_gfx[bc]
                    if (t != 0).any():
                        bg_tiles[(bc, bp)] = (t, pal[0x300 + bp * 16:0x300 + bp * 16 + 16].copy(), sky.copy(), bg_row)

    fg_cards = []
    for (code, p), (t, tpal, row) in sorted(fg_tiles.items()):
        arc = np.full((16, 16, 3), BG_CARD, np.uint8)
        ami = np.full((16, 16, 3), BG_CARD, np.uint8)
        m = t != 0
        arc_px = tpal[t[m]]
        arc[m] = (arc_px * 17).astype(np.uint8)
        c = front[row]
        yy, xx = np.nonzero(m)
        ami_px = P.dither_fg_row(arc_px, c, yy, xx)
        ami[m] = (ami_px * 17).astype(np.uint8)
        err = float(np.abs((arc_px - ami_px) * 17.0).mean())
        fg_cards.append((f'#{code:03x} P{p:X} {err:.0f}', arc, ami, err))

    bg_cards = []
    for (code, p), (t, tpal, sky, row) in sorted(bg_tiles.items()):
        m = t != 0
        arc_raw = np.where(m[:, :, None], tpal[t], sky)
        arc = (arc_raw * 17).astype(np.uint8)
        c = back[row]
        bpal = c[:7] if sun else c
        mapped = bpal[P.dist(arc_raw.reshape(-1, 3), bpal).argmin(1)].reshape(16, 16, 3)
        if sun:
            mapped[~m] = c[7]
        ami = (mapped * 17).astype(np.uint8)
        err = float(np.abs((arc_raw[m] - mapped[m]) * 17.0).mean())
        bg_cards.append((f'#{code:03x} P{p:X} {err:.0f}', arc, ami, err))

    # Build Copper palette table section (2 columns of 8 rows)
    page_w = 1152
    cop_h = 26 + 8 * 20 + 10
    cop = Image.new('RGB', (page_w, cop_h), BG_PAGE)
    cdr = ImageDraw.Draw(cop)
    cdr.rectangle([0, 0, page_w, 25], fill=HDR_BG)
    fg_note = '7 steady (WALLS)' if walls else '6 steady + 1 scenery-only (amber box)'
    bg_note = '7 BG + sky/sun pen 7 (cyan box)' if sun else '8 BG pens'
    cdr.text((10, 7), f'COPPER ROW PALETTES (ROWS 00..15)   FG: {fg_note}  |  BG: {bg_note}',
             fill=(238, 242, 255))
    for row in range(16):
        col = row // 8
        r8 = row % 8
        bx = 12 + col * 570
        by = 32 + r8 * 20
        cdr.text((bx, by + 2), f'R{row:02d}', fill=(175, 185, 205))
        cdr.text((bx + 32, by + 2), 'FG', fill=(140, 150, 170))
        draw_palette_strip(cdr, front[row] * 17, bx + 52, by, sw=16, sh=14,
                           mark_last=None if walls else (235, 185, 70))
        cdr.text((bx + 188, by + 2), 'BG', fill=(140, 150, 170))
        draw_palette_strip(cdr, back[row] * 17, bx + 208, by, sw=16, sh=14,
                           mark_last=(90, 200, 235) if sun else None)

    # Tile grids (12 cards per row -> 96 px wide each = 1152 px)
    secs = [cop]
    if fg_cards:
        secs.append(render_card_section(
            fg_cards, page_w // 12, 46, 12,
            f'FOREGROUND TILES ({len(fg_cards)} unique, 2x, LEFT = ARCADE  |  RIGHT = AMIGA 2x2 DITHER)',
        ))
    if bg_cards:
        secs.append(render_card_section(
            bg_cards, page_w // 12, 46, 12,
            f'BACKGROUND TILES ({len(bg_cards)} unique, 2x, LEFT = ARCADE  |  RIGHT = AMIGA)',
        ))

    top_h = 44
    total_h = top_h + sum(s.height for s in secs)
    page = Image.new('RGB', (page_w, total_h), BG_PAGE)
    dr = ImageDraw.Draw(page)
    dr.rectangle([0, 0, page_w, top_h - 1], fill=TOP_BG)
    flags = [f for f, on in (('WALLS', walls), ('SUN', sun)) if on]
    tag = ', '.join(flags) if flags else 'STANDARD'
    dr.text((10, 6),
            f'RYGAR ROUND {r + 1:02d} TILE & COPPER PALETTE ATLAS  '
            f'({len(fg_cards)} FG tiles, {len(bg_cards)} BG tiles, {tag})',
            fill=(245, 248, 255))
    dr.text((10, 24), 'STEADY FG:', fill=(175, 185, 205))
    draw_palette_strip(dr, usual[:7 if walls else 6] * 17, 82, 23, sw=13, sh=12)
    y = top_h
    for s in secs:
        page.paste(s, (0, y))
        y += s.height
    page.save(out_path)


def make_enemies_global(e, sets, out_path):
    """Global 2x side-by-side enemy atlas across all 15 palettes and 27 rounds."""
    spr_gfx = e.gfx['spr'].reshape(4096, 8, 8)
    entries = {}
    stats = {p: [0, 0.0, 0.0, 0.0] for p in range(1, 16)}
    for r in range(27):
        S, _ = P.samples(r)
        usual = sets[r][0]
        for st in S:
            e.restore(st)
            pal = e.palette().astype(int)
            spr = e.ram[0x2000:0x2400].reshape(128, 8)
            for idx in range(128):
                s = spr[idx]
                if not (s[0] & 4):
                    continue
                if r in P.SUN and idx < 9 and (s[3] >> 6) == 3:
                    continue
                p = int(s[3] & 15)
                if p == 0:
                    continue
                y = int(s[4]) - ((int(s[3]) & 0x20) << 3)
                x = int(s[5]) - ((int(s[3]) & 0x10) << 4)
                sz = int(s[2] & 3)
                h = 8 << sz
                if y >= P.BOT or y + h <= P.TOP or x >= 256 or x + h <= 0:
                    continue
                code = (int(s[0] & 0xf0) << 4) | int(s[1])
                pix = decode_sprite(spr_gfx, code, sz, int(s[0] & 1), int(s[0] & 2))
                m = pix != 0
                npx = int(m.sum())
                if npx < 40:
                    continue
                spal = pal[p * 16:p * 16 + 16]
                pa, pb = P.dither_bob_pal(spal, usual)
                arc = spal[pix[m]]
                ami_eff = 0.5 * (usual[pa[pix[m]]] + usual[pb[pix[m]]])
                st_p = stats[p]
                st_p[0] += npx
                st_p[1] += float(np.abs((arc - ami_eff) * 17.0).mean(1).sum())
                st_p[2] += float((arc.max(1) - arc.min(1)).sum())
                st_p[3] += float((ami_eff.max(1) - ami_eff.min(1)).sum())
                if sz >= 1:
                    key = (p, code >> 5, sz)
                    if key not in entries or npx > entries[key][0]:
                        entries[key] = (npx, r, p, code, sz, spal.copy(), pix)

    by_pal = {}
    for v in entries.values():
        by_pal.setdefault(v[2], []).append(v)
    selected = []
    for p in sorted(by_pal):
        selected.extend(sorted(by_pal[p], key=lambda x: (x[1], x[3])))

    cards = []
    for _, r, p, code, sz, spal, pix in selected:
        a_im, o_im, err = render_bob_pair(pix, spal, sets[r][0], is_player=False)
        cards.append((f'P{p:02d} R{r + 1:02d} #{code:03x} {err:.1f}', a_im, o_im, err))

    tot_px = sum(v[0] for v in stats.values()) or 1
    tot_err = sum(v[1] for v in stats.values()) / tot_px
    tot_as = sum(v[2] for v in stats.values()) or 1.0
    tot_ms = sum(v[3] for v in stats.values())
    sat_pct = 100.0 * tot_ms / tot_as

    page_w = 1280
    sec = render_card_section(
        cards, page_w // 8, 86, 8,
        f'RYGAR GLOBAL ENEMY ATLAS ({len(selected)} sprites, 2x, LEFT = ARCADE  |  RIGHT = AMIGA)   '
        f'mean RGB err = {tot_err:.2f}/255   sat = {sat_pct:.0f}%',
    )
    sec.save(out_path)
    print(f'enemies: {len(selected)} sprites -> {out_path} (mean RGB err={tot_err:.2f}/255, sat={sat_pct:.0f}%)')


def make_temples(e, sets, out_path):
    """All 26 stage-transition temples (ARCADE | AMIGA BEFORE | AMIGA AFTER)."""
    tiles, snaps, errs = [], [], []
    for t_idx in range(26):
        path = os.path.join(rygar_emu.ROOT, 'out', 'samples', f't{t_idx:02d}.pkl')
        if not os.path.exists(path):
            continue
        with open(path, 'rb') as f:
            before, after = pickle.load(f)
        if not before or not after:
            continue
        aa, oa = render_frame(e, after[0], t_idx + 1, sets, clean=True)
        _, ob = render_frame(e, before[-1], t_idx, sets, clean=True)
        _, oa_old = render_frame(e, after[0], t_idx, sets, clean=True)
        snap = float(np.abs((oa - oa_old) * 17.0).mean())
        err = float(np.abs((aa - oa) * 17.0).mean())
        snaps.append(snap)
        errs.append(err)
        strip = (np.hstack([aa, ob, oa]) * 17).astype(np.uint8)
        card = Image.new('RGB', (strip.shape[1], strip.shape[0] + 24), BG_CARD)
        card.paste(Image.fromarray(strip), (0, 24))
        dr = ImageDraw.Draw(card)
        dr.rectangle([0, 0, card.width, 23], fill=HDR_BG)
        dr.text((8, 6),
                f'T{t_idx + 1:02d} (R{t_idx + 1:02d}->R{t_idx + 2:02d})  ARCADE | AMIGA BEFORE | AMIGA AFTER   '
                f'snap={snap:.2f}/255  err={err:.2f}/255',
                fill=(235, 240, 250))
        tiles.append(card)
    if not tiles:
        return
    cols = 2
    cw, ch = tiles[0].size
    rows = (len(tiles) + cols - 1) // cols
    im = Image.new('RGB', (cols * cw + 12, rows * (ch + 6) + 6), BG_PAGE)
    for i, card in enumerate(tiles):
        im.paste(card, (4 + (i % cols) * (cw + 4), 4 + (i // cols) * (ch + 6)))
    im.save(out_path)
    print(f'temples: {len(tiles)} transitions -> {out_path} '
          f'(mean snap={np.mean(snaps):.2f}/255, max={np.max(snaps):.2f}/255, mean err={np.mean(errs):.2f}/255)')


def make_stages_overview(e, sets, out_path):
    """Render all 27 rounds side-by-side (LEFT = ARCADE | RIGHT = AMIGA) with palette strip."""
    cards, errs = [], []
    for r in range(27):
        S, _ = P.samples(r)
        best_st, best_cnt = S[0], -1
        for st in S:
            e.restore(st)
            _, _, _, _, b, _ = P.layers(e, r in P.SUN)
            b[:P.TOP] = b[P.BOT:] = False
            cnt = int(b.sum())
            if cnt > best_cnt:
                best_cnt, best_st = cnt, st
        a, o = render_frame(e, best_st, r, sets, clean=True)
        err = float(np.abs((a - o) * 17.0).mean())
        errs.append(err)
        strip = (np.hstack([a, o]) * 17).astype(np.uint8)
        card = Image.new('RGB', (strip.shape[1], strip.shape[0] + 34), BG_CARD)
        card.paste(Image.fromarray(strip), (0, 34))
        dr = ImageDraw.Draw(card)
        dr.rectangle([0, 0, card.width, 33], fill=HDR_BG)
        dr.text((8, 4),
                f'Round {r + 1:02d}   LEFT = ARCADE  |  RIGHT = AMIGA   mean RGB err = {err:.2f}/255',
                fill=(235, 240, 250))
        usual, front, back = sets[r]
        nfix = 7 if r in P.WALLS else 6
        # Show steady FG pens + representative mid-screen BG copper row pens
        draw_palette_strip(dr, usual[:nfix] * 17, 8, 18, sw=11, sh=11)
        draw_palette_strip(dr, back[6] * 17, 8 + (nfix + 1) * 12, 18, sw=11, sh=11)
        cards.append(card)
    cols = 3
    cw, ch = cards[0].size
    rows = (len(cards) + cols - 1) // cols
    im = Image.new('RGB', (cols * cw + 16, rows * (ch + 6) + 6), BG_PAGE)
    for i, card in enumerate(cards):
        im.paste(card, (4 + (i % cols) * (cw + 4), 4 + (i // cols) * (ch + 6)))
    im.save(out_path)
    print(f'stages:  {len(cards)} rounds -> {out_path} (mean RGB err={np.mean(errs):.2f}/255)')


def main():
    if len(sys.argv) < 4:
        sys.exit('usage: atlas.py <romdir> <palettes.bin> <outdir> [rounds...]')
    romdir, pal_bin, outdir = sys.argv[1:4]
    rounds = [int(x) - 1 for x in sys.argv[4:]] if len(sys.argv) > 4 else list(range(27))
    for r in rounds:
        if not (0 <= r < 27):
            sys.exit(f'round out of range (1..27): {r + 1}')
    os.makedirs(outdir, exist_ok=True)
    sets = load_sets(pal_bin)
    e = rygar_emu.Rygar(romdir)

    for r in rounds:
        spr_png = os.path.join(outdir, f'atlas-sprites-r{r + 1:02d}.png')
        tile_png = os.path.join(outdir, f'atlas-tiles-r{r + 1:02d}.png')
        make_round_sprites(e, r, sets, spr_png)
        make_round_tiles(e, r, sets, tile_png)
        print(f'round {r + 1:02d}: {spr_png}, {tile_png}')

    if len(rounds) == 27:
        make_enemies_global(e, sets, os.path.join(outdir, 'atlas-enemies.png'))
        make_temples(e, sets, os.path.join(outdir, 'atlas-temples.png'))
        make_stages_overview(e, sets, os.path.join(outdir, 'atlas-stages.png'))


if __name__ == '__main__':
    main()

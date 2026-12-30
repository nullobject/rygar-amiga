#!/usr/bin/env python3
"""The Amiga palettes: for each 16-line row of a round's tilemaps 7 colours for the
foreground and 8 for the background; and the 16 of the HUD.

Bobs and text cross the rows and keep their pens, while tall scenery (tree trunks,
waterfalls, temples) crosses row boundaries too. Foreground pens are therefore split by
role: 6 steady pens shared by bobs, text and vertical structures (identical in every row,
so trunks and temples stay seam-free and bobs never shift colour across rows), plus 1
scenery-only copper pen per row (for canopy, bushes, water and ground accents).

The scenery-only slot in `usual` duplicates pen 0 so main.c's strict-< nearest() never
assigns a bob or text pixel to it. Rounds in WALLS and text-only screens use all 7 pens
as steady pens.

usage: palettes.py romdir out.bin [preview.png]

Needs out/samples (tools/samples.py). out.bin, big-endian 12-bit colours: 30 sets (27
rounds, the title and other screens, the demo) of 7 + 16 x 7 + 16 x 8 words, then the 16 HUD
colours, then the sets with a graded sky; and FFFF. A set's first 7 are the pens' usual colours, for choosing a bob's pens. The first of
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
                                    # their own show as stripes: all 7 pens stay steady
SUN = [3, 7, 11, 15, 19, 23, 28]    # rounds with a big sun behind the background, sprites 0-8
TOP, BOT = 24, 208                  # the lines between the HUD's
# rounds whose sky is graded: how, and over how many lines from the top
SKY = {0: ('day', 96), 1: ('day', 112), 2: ('day', 64), 5: ('day', 112), 6: ('day', 112), 9: ('night', 128), 12: ('day', 96),
       13: ('day', 160), 14: ('day', 96), 17: ('day', 80), 18: ('night', 112), 24: ('night', 64), 25: ('night', 64)}
SKY_MIX = np.array([[0, 4], [6, 2], [1, 5], [7, 3]])    # the sky's pattern: 2 pixels wide, so that it stands still


def sky_rows(r, sky, sy):
    """a graded sky's two pens, 6 and 7, in each of the background's 16 rows. A row starts in one colour and ends
    in the next, mixed in a pattern 2 pixels wide with more of the second every 4 lines (main.c's new_tile();
    the background scrolls 2 pixels at a time there, so the pattern stands still), and the row after it starts with that in the same pen: so the pens take turns"""
    how, n = SKY[r]
    s = np.array(sky, float)
    top, low = {'day': (s * [.45, .45, .85], s + ([13, 14, 15] - s) * .55), 'night': (s * [.1, .1, .4], s + ([6, 5, 12] - s) * .6)}[how]
    def at(y): return np.clip(np.round(top + (low - top) * min(max(y / n, 0), 1) ** 1.6), 0, 15).astype(int)
    out = []
    for k in range(16):
        y = (k * 16 - 40 - sy + 16) % 256 - 16      # the row's first line, from the playfield's top: the top one starts above it
        out.append((at(y), at(y + 16))[::1 if k % 2 == 0 else -1])
    return out


def sky_line(pens, line, xs):
    """the sky's colours on a line of the background's map, at the map's columns xs: of its row's 8 pens"""
    return pens[6 + ((SKY_MIX[line & 3, np.asarray(xs) & 1] < (line & 12) // 2 + 1) ^ (line >> 4 & 1))]


BOB_WT = 1.5                        # weight of enemies against foreground tiles
PAL_MEAN_WT, PAL_MAX_WT = .22, .18  # and of each sprite palette by itself: their mean, and the worst-served one
TINT_WT = 1.0                       # penalty for a sprite palette as a whole changing hue: grey enemies stay grey
SEAM_WT = 14.0                      # penalty for a foreground colour changing across a row boundary
FLAT_WT = 1.6                       # penalty for adjacent foreground shades collapsing to one pen
TEMPLE_FLEX_WT = .03                # keep per-row flex pen from striping temple walls


def flat_pens(cols, pens, bob):
    """pens (from 0) for the 16 colours of an arcade palette, as main.c's flat_pens() has them: the
    nearest one or, about halfway to another, whichever keeps successive shades on different pens
    (scenery's greens and blues among themselves, and its browns: a bush's shadow is not the trunk's neighbour). Scenery keeps
    off a red pen much redder than the colour is, or brown rock and brick come out red"""
    cols, pens = np.asarray(cols).astype(int), np.asarray(pens).astype(int)
    m = M.astype(int)
    c, p = cols @ m, pens @ m
    d = ((c[:, None] - p[None]) ** 2).sum(2)
    red = np.maximum(p[None, :, 1] - np.maximum(c[:, None, 1] + 6, 6), 0) * (not bob) * cols.any(1)[:, None]
    d = d + np.minimum(6 * red * red, 30000)
    out = d.argmin(1)
    cools = (not bob) & ((cols[:, 1] > cols[:, 0] + 1) | (cols[:, 2] > cols[:, 0] + 1))
    order = [i for i in np.argsort(-c[:, 0] - 256 * cools, kind='stable') if i and cols[i].any()]
    shades = []                         # lightest first: colour, [(pen, what it costs)]
    for i in order:
        a = out[i]
        cool = cools[i]
        far_l, far_hue = (44, 42) if bob else (38, 1e9) if cool else (26, 36)
        dl, hue = np.abs(p[a, 0] - p[:, 0]), np.abs(p[a, 1:] - p[:, 1:]).sum(1)
        dm = ((c[i] - ((p[a] + p) >> 1)) ** 2).sum(1)
        dm[(dl == 0) | (dl > far_l) | (hue > far_hue) | (dm * 2 >= d[i, a]) | (red[i] > 0)] = 1 << 20
        b = dm.argmin()
        shades.append((i, [(a, 0)] + ([(b, d[i, b] - d[i, a])] if dm[b] < 1 << 20 else [])))
    if not shades: return out
    cost, came = [x for _, x in shades[0][1]], []
    for (h, was), (i, now) in zip(shades, shades[1:]):
        gap = 6 * min(((c[h] - c[i]) ** 2).sum(), 300) * (cools[h] == cools[i])
        v = np.array([[x + (gap if q == o else 2 * gap if p[q, 0] > p[o, 0] + 2 else 0) for x, (o, _) in zip(cost, was)]
                      for q, _ in now])
        came.append(v.argmin(1))
        cost = [x + y for x, (_, y) in zip(v.min(1), now)]
    z = int(np.argmin(cost))
    for n in range(len(shades) - 1, -1, -1):
        out[shades[n][0]] = shades[n][1][z][0]
        if n: z = came[n - 1][z]
    return out


def flat_row(px, pal, pens, bob):
    """a line's pixels, numbers of arcade colours, in the pens' colours"""
    o = np.empty((len(px), 3), int)
    for sp in np.unique(px >> 4):
        m = px >> 4 == sp
        o[m] = pens[flat_pens(pal[sp * 16:sp * 16 + 16], pens, bob)[px[m] & 15]]
    return o


MIX_L, MIX_HUE = 30, 36             # how far apart two pens of a mix may be: lightness, and the hues together
MIX_L_SAME, MIX_HUE_SAME = 46, 14   # and two of nearly one hue, a dark and a light grey: those blend better


def bob_pens(spal, usual):
    """for the 16 colours of a sprite palette the two pens (from 0) that main.c's spr_pairs() checkers: the
    same one twice, flat_pens()'s, unless soft_mix() there finds two close pens whose mean is clearly nearer"""
    spal, usual = np.asarray(spal).astype(int), np.asarray(usual).astype(int)
    m = M.astype(int)
    pa = flat_pens(spal, usual, True)
    pb = pa.copy()
    n = 6 if np.array_equal(usual[6], usual[0]) else 7
    c, p = spal @ m, usual[:n] @ m
    for h in range(1, 16):
        d0 = ((c[h] - usual @ m) ** 2).sum(1).min()
        if not spal[h].any() or not d0: continue
        best = d0
        for i in range(n):
            for j in range(i + 1, n):
                dl, hue = abs(p[i, 0] - p[j, 0]), np.abs(p[i, 1:] - p[j, 1:]).sum()
                if (dl > MIX_L or hue > MIX_HUE) and (dl > MIX_L_SAME or hue > MIX_HUE_SAME): continue
                dm = ((c[h] - ((p[i] + p[j]) >> 1)) ** 2).sum()
                if dm * 2 < d0 and dm < best: best, pa[h], pb[h] = dm, i, j
    return pa, pb


def bob_row(px, pal, usual, y, xs):
    """a line's sprite pixels, numbers of arcade colours at columns xs, in the pens' colours"""
    o = np.empty((len(px), 3), int)
    for sp in np.unique(px >> 4):
        m = px >> 4 == sp
        pa, pb = bob_pens(pal[sp * 16:sp * 16 + 16], usual)
        o[m] = usual[np.where(((xs[m] ^ y) & 1) == 1, pb[px[m] & 15], pa[px[m] & 15])]
    return o


def count(px):
    u, n = np.unique(px.reshape(-1, 3).astype(int) @ [256, 16, 1], return_counts=True)
    return np.stack([u >> 8, u >> 4 & 15, u & 15], 1), n.astype(float)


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
    def load(n):
        with open(os.path.join(rygar_emu.ROOT, 'out', 'samples', n), 'rb') as f:
            return pickle.load(f)
    S = load('r%02d.pkl' % r)
    S = S[::max(1, len(S) // 30)]
    ends = (load('t%02d.pkl' % (r - 1))[1][::3] if 0 < r < 27 else []) + (load('t%02d.pkl' % r)[0][1::2] if r < 26 else [])
    return S, ends


def global_bobs(e):
    """game-wide colour histograms per sprite palette (1..15) for cross-round consistency"""
    gpal = np.zeros((16, 4096))
    for r in range(27):
        S, _ = samples(r)
        for st in S[::4]:
            e.restore(st)
            pal, full, _, _, b, _ = layers(e, r in SUN)
            if not pal.any(): continue
            b[:TOP] = b[BOT:] = False
            if b.any():
                code = pal[full[b]] @ [256, 16, 1]
                sp = full[b] >> 4
                for p in np.unique(sp):
                    if p < 16: gpal[p] += np.bincount(code[sp == p], minlength=4096)
    return gpal


def collect(e, r, S, ends, hud):
    """gather per-row foreground histograms, per-sprite-palette enemy histograms, text,
    vertical boundary seam counts, adjacent foreground colour pairs, and background rows"""
    fg_row = np.zeros((16, 4096))
    bob_pal = np.zeros((16, 4096))
    txt_all = np.zeros(4096)
    seam_adj = np.zeros((16, 4096))
    flat_d = [{} for _ in range(16)]
    bg_rows = [[] for _ in range(16)]
    yy = np.arange(224)
    sky = np.zeros(3, int)

    def add_states(states, do_fg=True, do_bg=False, do_flat=False, seam_scale=1.0):
        nonlocal sky
        for st in states:
            e.restore(st)
            pal, full, bg, f, b, t = layers(e, r in SUN)
            if not pal.any(): continue
            sky = pal[256]
            f[:TOP] = f[BOT:] = b[:TOP] = b[BOT:] = t[:TOP] = t[BOT:] = False
            code = pal[full] @ [256, 16, 1]
            frow = (yy + 16 + int(e.scroll[2])) >> 4 & 15
            if do_fg:
                for k in range(16):
                    mk = frow == k
                    fg_row[k] += np.bincount(code[mk][f[mk]], minlength=4096)
                if b.any():
                    b_idx, b_code = full[b], code[b]
                    sp = b_idx >> 4
                    for p in np.unique(sp):
                        if p < 16: bob_pal[p] += np.bincount(b_code[sp == p], minlength=4096)
                if t.any():
                    txt_all[:] += np.bincount(code[t], minlength=4096)
            if seam_scale:
                for y in range(TOP + 1, BOT):
                    k = int(frow[y])
                    if k != int(frow[y - 1]):
                        sm = f[y] & f[y - 1] & (full[y] == full[y - 1])
                        if sm.any(): seam_adj[k] += np.bincount(code[y][sm], minlength=4096) * seam_scale
            if do_flat:
                for y in range(TOP, BOT):
                    k = int(frow[y])
                    m = f[y, 1:] & f[y, :-1] & (code[y, 1:] != code[y, :-1])
                    if m.any():
                        a, b2 = code[y, :-1][m], code[y, 1:][m]
                        keys = np.minimum(a, b2) * 4096 + np.maximum(a, b2)
                        u, cnt = np.unique(keys, return_counts=True)
                        d = flat_d[k]
                        for kv, cv in zip(u, cnt): d[int(kv)] = d.get(int(kv), 0) + int(cv)
            if do_bg:
                brow = (yy + 16 + int(e.scroll[5])) >> 4 & 15
                for k in range(16):
                    m = (brow == k) & (yy >= TOP) & (yy < BOT)
                    if m.any(): bg_rows[k].append(pal[bg[m]].reshape(-1, 3))
                if r < 27: hud.append(np.vstack([pal[full[:TOP]].reshape(-1, 3), pal[full[BOT:]].reshape(-1, 3)]))

    add_states(S, do_fg=True, do_bg=True, do_flat=True, seam_scale=1.0)
    if ends:
        # Temples contribute lightly to fg colours so they don't drown out round scenery (e.g. waterfalls),
        # but heavily to vertical seam adjacency so temples come out free of horizontal bands.
        add_states(ends[::2], do_fg=True, do_bg=False, do_flat=False, seam_scale=1.0)
        add_states(ends, do_fg=False, do_bg=False, do_flat=False, seam_scale=2.0)

    flat_pairs = []
    for k in range(16):
        if flat_d[k]:
            keys = np.array(list(flat_d[k].keys()), dtype=np.int64)
            cnts = np.array(list(flat_d[k].values()), dtype=float)
            a, b2 = keys // 4096, keys % 4096
            ca = np.stack([a >> 8, a >> 4 & 15, a & 15], 1).astype(float)
            cb = np.stack([b2 >> 8, b2 >> 4 & 15, b2 & 15], 1).astype(float)
            d2 = (((ca - cb) @ M) ** 2).sum(1)
            flat_pairs.append((ca, cb, cnts, d2))
        else:
            flat_pairs.append((np.zeros((0, 3)), np.zeros((0, 3)), np.zeros(0), np.zeros(0)))
    return fg_row, bob_pal, txt_all, seam_adj, flat_pairs, bg_rows, sky


def temple_colours(e):
    """canonical foreground colours of the full-screen stage transition temple"""
    p = os.path.join(rygar_emu.ROOT, 'out', 'samples', 't00.pkl')
    if not os.path.exists(p): return None
    with open(p, 'rb') as f: _, after = pickle.load(f)
    if not after: return None
    e.restore(after[0])
    pal, full, _, f, _, _ = layers(e, False)
    f[:TOP] = f[BOT:] = False
    if not f.any(): return None
    cols, cnts = count(pal[full[f]])
    return cols.astype(float), cnts / cnts.sum()


def fit_front(fg_row, bob_pal, txt_all, seam_adj, flat_pairs, gpal, n_fixed, temple=None, seed=1):
    """Jointly fit n_fixed steady pens (enemies, text, vertical structures) and n_flex = 7 - n_fixed
    scenery-only per-row copper pens via alternating optimization with exact Viterbi DP for flex."""
    n_flex = 7 - n_fixed

    # Enemy weights: equalize active sprite palettes, anchor 20% to game-wide palette,
    # and mix per-colour compressed weights with direct per-palette weights so small
    # high-contrast palettes (like red bosses in brown caves) hold their hue in the M-step.
    bob_raw, bob_pal_eq, active_pals = np.zeros(4096), np.zeros(4096), []
    for p in range(1, 16):
        ptot = bob_pal[p].sum()
        if ptot < 50: continue
        loc = bob_pal[p] / ptot
        glob = gpal[p] / max(gpal[p].sum(), 1.0)
        mix = .8 * loc + .2 * glob if gpal[p].sum() > 0 else loc
        bob_raw += mix * (ptot ** .25)
        if ptot >= 250: bob_pal_eq += mix
        pi = np.nonzero(bob_pal[p] > 0)[0]
        active_pals.append((np.stack([pi >> 8, pi >> 4 & 15, pi & 15], 1).astype(float), bob_pal[p, pi] / ptot))

    bob_w = np.zeros(4096)
    nz_b = bob_raw > 0
    if nz_b.any():
        bob_w[nz_b] = bob_raw[nz_b] ** .4
        bob_w /= bob_w.sum()
        if bob_pal_eq.sum() > 0:
            bob_w = .55 * bob_w + .45 * (bob_pal_eq / bob_pal_eq.sum())

    txt_w = np.zeros(4096)
    if txt_all.sum() > 0:
        nz_t = txt_all > 0
        txt_w[nz_t] = txt_all[nz_t] ** .5
        txt_w /= txt_w.sum()

    fg_tot = fg_row.sum(0)
    fg_w = np.zeros((16, 4096))
    nz_fg = fg_tot > 0
    if nz_fg.any():
        fg_w[:, nz_fg] = fg_row[:, nz_fg] / (fg_tot[nz_fg] ** .5)
        fg_norm = fg_w.sum()
        fg_w /= fg_norm
    else:
        fg_norm = 1.0

    # Text-only screens (title, high scores, story): fit all 7 steady pens directly to text/bobs,
    # keeping pure black exact whenever black text/curtain is present.
    if not nz_fg.any():
        comb = txt_w + bob_w
        idx = np.nonzero(comb > 0)[0]
        if not len(idx): return np.zeros((7, 3), int), np.zeros((16, 7, 3), int)
        col = np.stack([idx >> 8, idx >> 4 & 15, idx & 15], 1).astype(float)
        pin = [(0, 0, 0)] if comb[0] > 0 else ()
        fixed = fit(col, comb[idx] * 1e6, 7, pin)
        return fixed, np.repeat(fixed[None], 16, 0)

    seam_w = np.zeros((16, 4096))
    nz_s = (seam_adj > 0) & (fg_tot[None, :] > 0)
    if nz_s.any():
        seam_w[nz_s] = (seam_adj[nz_s] / (np.broadcast_to(fg_tot, (16, 4096))[nz_s] ** .5)) / fg_norm * 16.0 * SEAM_WT

    flat_tot = sum(fp[2].sum() for fp in flat_pairs) or 1.0
    flat_items = []
    for k in range(16):
        ca, cb, cnt, d2 = flat_pairs[k]
        if len(ca) and FLAT_WT > 0:
            top = np.argsort(-(cnt * d2))[:80]
            flat_items.append((ca[top], cb[top], cnt[top] / flat_tot * FLAT_WT * d2[top]))
        else:
            flat_items.append((np.zeros((0, 3)), np.zeros((0, 3)), np.zeros(0)))

    bob_idx = np.nonzero(bob_w > 0)[0]
    bob_col = np.stack([bob_idx >> 8, bob_idx >> 4 & 15, bob_idx & 15], 1).astype(float)
    bob_wt = bob_w[bob_idx] * BOB_WT

    txt_idx = np.nonzero(txt_w > 0)[0]
    txt_col = np.stack([txt_idx >> 8, txt_idx >> 4 & 15, txt_idx & 15], 1).astype(float)
    txt_wt = txt_w[txt_idx] * .12

    steady_col = np.vstack([bob_col, txt_col]) if len(txt_col) else bob_col
    steady_wt = np.concatenate([bob_wt, txt_wt]) if len(txt_wt) else bob_wt

    row_items = []
    for k in range(16):
        idx = np.nonzero(fg_w[k] > 0)[0]
        c = np.stack([idx >> 8, idx >> 4 & 15, idx & 15], 1).astype(float) if len(idx) else np.zeros((0, 3))
        row_items.append((c, fg_w[k, idx]))

    seam_items = []
    for k in range(16):
        idx = np.nonzero(seam_w[k] > 0)[0]
        if len(idx):
            c = np.stack([idx >> 8, idx >> 4 & 15, idx & 15], 1).astype(float)
            seam_items.append(((k - 1) & 15, k, c, seam_w[k, idx]))
    seam_map = {(ka, kb): (c, w) for ka, kb, c, w in seam_items}

    all_w = fg_w.sum(0) + bob_w * BOB_WT + txt_w * .12
    all_idx = np.nonzero(all_w > 0)[0]
    all_col = np.stack([all_idx >> 8, all_idx >> 4 & 15, all_idx & 15], 1).astype(float)
    all_wt = all_w[all_idx]

    apart = lambda a, b: (((a - b) @ M) ** 2).sum(-1)

    def flat_cost_row(k, pk):
        ca, cb, fw = flat_items[k]
        if not len(ca): return 0.0
        return fw[dist(ca, pk).argmin(1) == dist(cb, pk).argmin(1)].sum()

    def pal_protection(fixed):
        if not active_pals: return 0.0
        per = [(dist(pc, fixed).min(1) * pw).sum() for pc, pw in active_pals]
        return PAL_MEAN_WT * (sum(per) / len(per)) + PAL_MAX_WT * max(per) + tint(fixed)

    def tint(fixed):
        if not active_pals or not TINT_WT: return 0.0
        off = [(((pc - fixed[dist(pc, fixed).argmin(1)]) * pw[:, None]).sum(0) @ M)[1:] for pc, pw in active_pals]
        per = [(x ** 2).sum() for x in off]
        return TINT_WT * (sum(per) / len(per) + max(per))

    def temple_flex_penalty(fixed, flex):
        if not n_flex or temple is None: return 0.0
        t_cols, t_w = temple
        base = fixed[dist(t_cols, fixed).argmin(1)]
        pen = 0.0
        for k in range(16):
            pk = np.vstack([fixed, flex[k]])
            got = pk[dist(t_cols, pk).argmin(1)]
            pen += (apart(base, got) * t_w).sum()
        return TEMPLE_FLEX_WT * pen

    def eval_trial(fixed, flex):
        err = (dist(steady_col, fixed).min(1) * steady_wt).sum() if len(steady_col) else 0.0
        fg_e = fl_e = sm_e = 0.0
        for k in range(16):
            c, w = row_items[k]
            if len(c):
                pk = np.vstack([fixed, flex[k]]) if n_flex else fixed
                fg_e += (dist(c, pk).min(1) * w).sum()
                fl_e += flat_cost_row(k, pk)
        if n_flex:
            for ka, kb, c, w in seam_items:
                pa, pb = np.vstack([fixed, flex[ka]]), np.vstack([fixed, flex[kb]])
                sm_e += (apart(pa[dist(c, pa).argmin(1)], pb[dist(c, pb).argmin(1)]) * w).sum()
        return err + fg_e + sm_e + .25 * fl_e + pal_protection(fixed) + temple_flex_penalty(fixed, flex)

    def optimize_flex_dp(fixed):
        if n_flex == 0: return np.zeros((16, 0, 3))
        all_fg_c = [row_items[k][0] for k in range(16) if len(row_items[k][0])]
        all_fg_w = [row_items[k][1] * dist(row_items[k][0], fixed).min(1) for k in range(16) if len(row_items[k][0])]
        shared = [fixed[0].copy()]
        if all_fg_c:
            C, W = np.vstack(all_fg_c), np.concatenate(all_fg_w)
            far = np.full(len(C), 1e9)
            for _ in range(12):
                p = far * W
                if p.sum() <= 0: break
                cand = C[p.argmax()].copy()
                shared.append(cand)
                far = np.minimum(far, dist(C, cand[None])[:, 0])
            for k in range(16):
                ca, cb, _ = flat_items[k]
                if len(ca):
                    for col_f in np.vstack([ca[:3], cb[:3]]): shared.append(col_f.copy())

        row_cands = []
        for k in range(16):
            c, w = row_items[k]
            cands = [x[None] for x in shared]
            if len(c):
                d_fix = dist(c, fixed).min(1)
                for oi in np.argsort(-(d_fix * w))[:8]:
                    cand = c[oi].copy()
                    cands.append(cand[None])
                    for _ in range(3):
                        m = dist(c, cand[None])[:, 0] < d_fix
                        if m.any(): cand = np.round((c[m] * w[m, None]).sum(0) / w[m].sum())
                    cands.append(cand[None])
            uniq, seen = [], set()
            for x in cands:
                x = np.clip(np.round(x), 0, 15)
                key = (int(x[0, 0]), int(x[0, 1]), int(x[0, 2]))
                if key not in seen: seen.add(key); uniq.append(x)
            row_cands.append(np.array(uniq, float))

        t_base = fixed[dist(temple[0], fixed).argmin(1)] if temple is not None else None
        unary = []
        for k in range(16):
            c, w = row_items[k]
            nc = len(row_cands[k])
            u = np.zeros(nc)
            if len(c):
                for ci in range(nc):
                    pk = np.vstack([fixed, row_cands[k][ci]])
                    t_pen = 0.0
                    if t_base is not None:
                        t_got = pk[dist(temple[0], pk).argmin(1)]
                        t_pen = TEMPLE_FLEX_WT * (apart(t_base, t_got) * temple[1]).sum()
                    u[ci] = (dist(c, pk).min(1) * w).sum() + .25 * flat_cost_row(k, pk) + t_pen
            unary.append(u)

        def seam_pair(ka, kb):
            prev_c, cur_c = row_cands[ka], row_cands[kb]
            np_, nc = len(prev_c), len(cur_c)
            if (ka, kb) not in seam_map:
                return np.zeros((np_, nc))
            sc, sw = seam_map[(ka, kb)]
            pa_m = np.empty((len(sc), np_, 3))
            for i in range(np_):
                p = np.vstack([fixed, prev_c[i]])
                pa_m[:, i, :] = p[dist(sc, p).argmin(1)] @ M
            pb_m = np.empty((len(sc), nc, 3))
            for j in range(nc):
                p = np.vstack([fixed, cur_c[j]])
                pb_m[:, j, :] = p[dist(sc, p).argmin(1)] @ M
            pair = ((sw[:, None] * (pa_m ** 2).sum(2)).sum(0)[:, None]
                    + (sw[:, None] * (pb_m ** 2).sum(2)).sum(0)[None, :]
                    - 2.0 * np.einsum('s,sic,sjc->ij', sw, pa_m, pb_m))
            return np.maximum(pair, 0.0)

        choice = [0] * 16
        if (15, 0) in seam_map:
            n0 = len(unary[0])
            dp_c = np.full((n0, n0), 1e30)
            dp_c[np.arange(n0), np.arange(n0)] = unary[0]
            back_c = [None]
            for k in range(1, 16):
                pair = seam_pair(k - 1, k)
                nc = len(unary[k])
                tot = dp_c[:, :, None] + pair[None, :, :] + unary[k][None, None, :]
                bi = tot.argmin(1)
                dp_c = tot[np.arange(n0)[:, None], bi, np.arange(nc)[None, :]]
                back_c.append(bi)
            total = dp_c + seam_pair(15, 0).T
            s0, s15 = np.unravel_index(int(total.argmin()), total.shape)
            choice[15] = int(s15)
            for k in range(15, 0, -1):
                choice[k - 1] = int(back_c[k][s0, choice[k]])
        else:
            dp = [unary[0].copy()]
            back = [np.zeros(len(unary[0]), dtype=int)]
            for k in range(1, 16):
                pair = seam_pair(k - 1, k)
                nc = len(unary[k])
                tot = dp[-1][:, None] + pair + unary[k][None, :]
                bi = tot.argmin(0)
                dp.append(tot[bi, np.arange(nc)])
                back.append(bi)
            choice[15] = int(dp[15].argmin())
            for k in range(15, 0, -1): choice[k - 1] = int(back[k][choice[k]])
        flex = np.array([row_cands[k][choice[k]] for k in range(16)], float)
        has = [len(row_items[k][0]) > 0 for k in range(16)]
        for k in range(16):
            if not has[k] and any(has):
                flex[k] = next(flex[j] for d in range(1, 16) for j in ((k - d) & 15, (k + d) & 15) if has[j])
        return flex

    rng, best = np.random.default_rng(seed), None
    for trial in range(32):
        cen, far = [], np.full(len(all_col), 1e9)
        for _ in range(n_fixed):
            p = far * all_wt
            if not p.sum(): p = all_wt
            idx = p.argmax() if trial == 0 else rng.choice(len(all_col), p=p / p.sum())
            cen.append(all_col[idx])
            far = np.minimum(far, dist(all_col, all_col[idx:idx + 1])[:, 0])
        fixed = np.array(cen, float)
        flex = np.zeros((16, n_flex, 3), float)
        if n_flex: flex[:] = fixed[:n_flex]

        last = 1e99
        for it in range(10):
            if n_flex and (it == 0 or it % 2 == 1): flex = optimize_flex_dp(fixed)
            num, den = np.zeros((n_fixed, 3)), np.zeros(n_fixed)
            if len(steady_col):
                a = dist(steady_col, fixed).argmin(1)
                for j in range(n_fixed):
                    m = a == j
                    if m.any(): num[j] += (steady_col[m] * steady_wt[m, None]).sum(0); den[j] += steady_wt[m].sum()
            for k in range(16):
                c, w = row_items[k]
                if not len(c): continue
                pk = np.vstack([fixed, flex[k]]) if n_flex else fixed
                a = dist(c, pk).argmin(1)
                for j in range(n_fixed):
                    m = a == j
                    if m.any(): num[j] += (c[m] * w[m, None]).sum(0); den[j] += w[m].sum()
            for j in range(n_fixed):
                if den[j] > 0: fixed[j] = num[j] / den[j]
            cur = eval_trial(np.clip(np.round(fixed), 0, 15), flex)
            if cur > last * .9995 and it >= 3: break
            last = cur

        fixed = np.clip(np.round(fixed), 0, 15)
        if n_flex: flex = optimize_flex_dp(fixed)
        score = eval_trial(fixed, flex)
        if best is None or score < best[0]: best = score, fixed.copy(), flex.copy()

    _, fixed, flex = best
    # Keep the darkest steady pen neutral dark (<= #210, zero blue/purple tint) so
    # temple interiors stay consistent across stage transitions instead of flashing purple.
    dj = int((fixed @ [2, 4, 1]).argmin())
    if fixed[dj, 2] > 0 or fixed[dj, 0] > 2 or fixed[dj, 1] > 1 or (fixed[dj, 0] == 2 and fixed[dj, 1] == 0):
        r_d = min(fixed[dj, 0], 2)
        g_d = 1 if r_d == 2 else min(fixed[dj, 1], 1)
        fixed[dj] = np.array([r_d, g_d, 0], float)

    # Polish: nudge non-dark steady pens one step at a time, while keeping temples consistent. The sprites'
    # soft mixes (see bob_pens) are left out: counting on them would spread the pens until every sprite is checkered.
    def eval_polish(fx, fl):
        err = (dist(bob_col, fx).min(1) * bob_wt).sum() if len(bob_col) else 0.0
        if len(txt_col): err += (dist(txt_col, fx).min(1) * txt_wt).sum()
        if active_pals:
            per = [(dist(pc, fx).min(1) * pw).sum() for pc, pw in active_pals]
            err += PAL_MEAN_WT * (sum(per) / len(per)) + PAL_MAX_WT * max(per) + tint(fx)
        fg_e = fl_e = sm_e = 0.0
        for k in range(16):
            c, w = row_items[k]
            if len(c):
                pk = np.vstack([fx, fl[k]]) if n_flex else fx
                fg_e += (dist(c, pk).min(1) * w).sum()
                fl_e += flat_cost_row(k, pk)
        if n_flex:
            for ka, kb, c, w in seam_items:
                pa, pb = np.vstack([fx, fl[ka]]), np.vstack([fx, fl[kb]])
                sm_e += (apart(pa[dist(c, pa).argmin(1)], pb[dist(c, pb).argmin(1)]) * w).sum()
        t_e = 0.0
        if temple is not None:
            t_cols, t_w = temple
            t_e = 0.08 * (dist(t_cols, fx).min(1) * t_w).sum() + temple_flex_penalty(fx, fl)
        return err + fg_e + sm_e + .25 * fl_e + t_e

    cur_da = eval_polish(fixed, flex)
    for _ in range(3):
        moved = False
        for j in range(n_fixed):
            if j == dj: continue
            for step in (2, 1):
                for ch in (0, 1, 2):
                    for delta in (-step, step):
                        nv = fixed[j, ch] + delta
                        if nv < 0 or nv > 15: continue
                        old = fixed[j, ch]
                        fixed[j, ch] = nv
                        sc = eval_polish(fixed, flex)
                        if sc < cur_da - 1e-6:
                            cur_da = sc; moved = True
                        else:
                            fixed[j, ch] = old
        if not moved: break
    if n_flex: flex = optimize_flex_dp(fixed)
    front = np.zeros((16, 7, 3), int)
    for k in range(16):
        front[k] = np.vstack([fixed, flex[k]]).astype(int) if n_flex else fixed.astype(int)
    # Duplicate fixed[0] in the scenery-only slot(s) so main.c's strict-< nearest() never picks them for bobs.
    usual = np.vstack([fixed] + [fixed[0:1]] * n_flex).astype(int) if n_flex else fixed.astype(int)
    return usual, front


def colours(e, r, S, ends, hud, gpal, temple=None):
    """a palette set for round r; the HUD's colours go to hud"""
    fg_row, bob_pal, txt_all, seam_adj, flat_pairs, rows, sky = collect(e, r, S, ends, hud)
    n_fixed = 7 if r in WALLS or not fg_row.any() else 6
    usual, front = fit_front(fg_row, bob_pal, txt_all, seam_adj, flat_pairs, gpal, n_fixed, temple if r < 27 else None)
    if r in WALLS: rows = [sum(rows, [])] * 16
    if r in SUN or r in SKY:            # pen 7 is the empty background's alone, or pens 6 and 7 the sky's
        rows = [[np.concatenate(x)] if x else x for x in rows]
        rows = [[x[0][(x[0] != sky).any(1)]] if x else x for x in rows]
    back = [fit(*count(np.concatenate(x)), 7 if r in SUN else 6 if r in SKY else 8, [(0, 0, 0)]) if x and len(x[0]) else None for x in rows]
    if r in SUN: back = [np.vstack([x, sky]) if x is not None else None for x in back]
    if r in SKY: back = [np.vstack([x, sky, sky]) if x is not None else None for x in back]
    for k in range(16):                 # rows that never showed: like the nearest one
        if back[k] is None: back[k] = next((back[j] for d in range(16) for j in (k - d, k + d) if 0 <= j < 16 and back[j] is not None), np.zeros((8, 3), int))
    return usual, front, back


def main():
    e = rygar_emu.Rygar(sys.argv[1])
    gpal = global_bobs(e)
    temple = temple_colours(e)
    out, hud, prev, skies = [], [], [], []
    top, bot = TOP, BOT
    yy = np.arange(224)
    for r in range(30):
        S, ends = samples(r)
        usual, front, back = colours(e, r, S, ends, hud, gpal, temple)
        n_rows = len({tuple(front[k].ravel()) for k in range(16)})
        print('set %2d: %d unique fg rows, fixed %s' % (
            r, n_rows, ' '.join('#%x%x%x' % tuple(c) for c in usual[:6 if r not in WALLS and r not in (27, 29) else 7])), flush=True)
        if r in SKY:
            e.restore(S[len(S) // 2])
            back = [x.copy() for x in back]         # rows alike are one array, and their skies differ
            for k, two in enumerate(sky_rows(r, layers(e, False)[0][256], int(e.scroll[5]))): back[k][6:] = two
            skies.append(r)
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
                if m.any(): o[y][m] = flat_row(full[y][m], pal, c, False)
                m = t[y]
                if m.any(): o[y][m] = c[dist(a[y][m], usual).argmin(1)]
                m = b[y]
                if m.any(): o[y][m] = bob_row(full[y][m], pal, usual, y, np.nonzero(m)[0])
            pl = (full != e.indices(14)) & (full < 16)
            o[pl] = a[pl]
            prev.append(np.hstack([a, o]))
    h = fit(*count(np.concatenate(hud)), 16, [(0, 0, 0)])
    w = lambda c: b''.join(int(x[0] << 8 | x[1] << 4 | x[2]).to_bytes(2, 'big') for x in np.clip(c, 0, 15))
    with open(sys.argv[2], 'wb') as f:
        f.write(b''.join(w(x) for x in out) + w(h) + b''.join(x.to_bytes(2, 'big') for x in skies + [0xffff]))
    if prev:
        from PIL import Image
        while len(prev) % 4: prev.append(prev[-1] * 0)
        Image.fromarray((np.vstack([np.hstack(prev[i:i + 4]) for i in range(0, len(prev), 4)]) * 17).astype(np.uint8)).save(sys.argv[3])


if __name__ == '__main__':
    main()

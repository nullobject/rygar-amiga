/* ---- colours ---- */

/* lightness and two hues matter; tools/palettes.py measures the same way */
static const u16 *near_pens;     /* the pens the last search was in */
static s16 near_at[16 * 3], near_l, near_m, near_y;
static u16 near_d;

static SMALL void load_pens(const u16 *pens) {
  s16 *q = near_at;
  u16 k, all = pens == HUD_PENS ? 16 : 8;
  near_pens = pens;
  for (k = 0; k < all; k++, q += 3) {
    s16 r = pens[k] >> 8, g = pens[k] >> 4 & 15, b = pens[k] & 15;
    s16 l = r - g, y = b - g;
    q[0] = 2 * r + 4 * g + b; q[1] = l + l + l; q[2] = y + y + b - r;
  }
}

static u16 nearest(u16 c, const u16 *pens, u16 n) {
  const s16 *q = near_at;
  s16 l, m, y;
  u16 best = 0, k, bd = 65535;
  if (pens != near_pens) load_pens(pens);
  { s16 r = c >> 8, g = c >> 4 & 15, b = c & 15; l = 2 * r + 4 * g + b; m = r - g; m = m + m + m; y = b - g; y = y + y + b - r; }
  for (k = 0; k < n; k++, q += 3) {
    s16 d = l - q[0];
    u16 sum = (u16)(d * d);
    if (sum >= bd) continue;
    d = m - q[1]; sum += (u16)(d * d);
    if (sum >= bd) continue;
    d = y - q[2]; sum += (u16)(d * d);
    if (sum < bd) { bd = sum; best = k; }
  }
  near_l = l; near_m = m; near_y = y; near_d = bd;
  return best;
}

/* pens (from 0) for the 15 colours of an arcade palette, own[0..6] to choose from. Each takes its nearest
 * pen or, if it lies about halfway to another one, perhaps that: whatever keeps shades that follow each
 * other in lightness on different pens, so that texture survives where nothing is dithered. Scenery keeps off
 * a pen much redder than the colour is, or brown rock and brick come out red. tools/palettes.py's flat_pens()
 * is the same */
#define RED 6 /* how much redder (in m) a scenery pen may be for free */
#define RED_PEN 6 /* and no pen this little red counts: browns and darks, which the bushes' shadows need */
static SMALL void flat_pens(const u16 *p, const u16 *own, u16 is_bob, u8 *out) {
  static struct shade { s16 l, m, y, key; u16 more; u8 i, pen[2], from; } s[15];
  struct shade *e = s, *w;
  u32 cost[2];
  u16 i, k, z, o, cool;
  for (i = 1; i < 16; i++) {
    u16 c = p[i], a = nearest(c, own, 7), b = a, d0 = near_d, best = 65535;
    const s16 *pa = near_at + a + a + a, *q = near_at;
    s16 l = near_l, m = near_m, y = near_y, d, lim, key;
    out[i] = a;
    if (!c) continue;
    cool = !is_bob && ((c >> 4 & 15) > (c >> 8) + 1 || (c & 15) > (c >> 8) + 1);
    key = cool ? l + 256 : l; /* scenery's greens and blues first, then its browns: each among themselves */
    lim = m + RED; if (lim < RED_PEN) lim = RED_PEN;
    if (!is_bob && pa[1] > lim) {
      for (k = 0, d0 = 65535; k < 7; k++, q += 3) {
        s16 ex = q[1] - lim;
        u16 sum = 0;
        if (ex > 0) {
          sum = (u16)(ex * ex);
          if (sum > 5000) sum = 30000; else { sum += sum + sum; sum += sum; }
          if (sum >= d0) continue;
        }
        d = l - q[0]; sum += (u16)(d * d);
        if (sum >= d0) continue;
        d = m - q[1]; sum += (u16)(d * d);
        if (sum >= d0) continue;
        d = y - q[2]; sum += (u16)(d * d);
        if (sum < d0) { d0 = sum; a = k; }
      }
      out[i] = b = a; pa = near_at + a + a + a; q = near_at;
    }
    if (d0) {
      s16 far_l = is_bob ? 44 : cool ? 38 : 26, far_hue = is_bob ? 42 : cool ? 0x7fff : 36;
      for (k = 0; k < 7; k++, q += 3) {
        s16 dl = pa[0] - q[0], cm = pa[1] - q[1], cy = pa[2] - q[2];
        u16 dm;
        if (dl < 0) dl = -dl;
        if (!dl || dl > far_l || (!is_bob && q[1] > lim)) continue;
        if (cm < 0) cm = -cm;
        if (cy < 0) cy = -cy;
        if (cm + cy > far_hue) continue;
        d = l - ((pa[0] + q[0]) >> 1); dm = (u16)(d * d);
        d = m - ((pa[1] + q[1]) >> 1); dm += (u16)(d * d);
        d = y - ((pa[2] + q[2]) >> 1); dm += (u16)(d * d);
        if ((u16)(dm + dm) < d0 && dm < best) { best = dm; b = k; }
      }
    }
    for (w = e++; w > s && w[-1].key < key; w--) *w = w[-1]; /* lightest first */
    w->key = key; w->l = l; w->m = m; w->y = y; w->i = i; w->pen[0] = a; w->pen[1] = b;
    q = near_at + b + b + b;
    d = l - q[0]; k = (u16)(d * d);
    d = m - q[1]; k += (u16)(d * d);
    d = y - q[2]; k += (u16)(d * d);
    w->more = k - d0;
  }
  if (e == s) return;
  /* the cheapest way through the shades: twice the usual price for one that comes out lighter than the one before */
#define NEVER 0x40000000UL
  cost[0] = 0; cost[1] = s->pen[1] == s->pen[0] ? NEVER : s->more;
  for (w = s + 1; w < e; w++) {
    u32 now[2];
    s16 d = w[-1].l - w->l;
    u16 gap = (u16)(d * d);
    d = w[-1].m - w->m; gap += (u16)(d * d);
    d = w[-1].y - w->y; gap += (u16)(d * d);
    if (gap > 300) gap = 300;
    if ((w[-1].key ^ w->key) & 256) gap = 0;
    gap = gap + gap + gap; gap += gap;
    w->from = 0;
    now[1] = NEVER;
    for (z = 0; z < (w->pen[1] == w->pen[0] ? 1 : 2); z++) {
      u16 pen = w->pen[z];
      now[z] = NEVER;
      for (o = 0; o < 2; o++) {
        u16 was = w[-1].pen[o];
        u32 v = cost[o];
        if (pen == was) v += gap;
        else if (near_at[pen + pen + pen] > near_at[was + was + was] + 2) v += gap + gap;
        if (v < now[z]) { now[z] = v; if (o) w->from |= 1 << z; }
      }
      if (z) now[z] += w->more;
    }
    cost[0] = now[0]; cost[1] = now[1];
  }
  z = cost[1] < cost[0];
  while (w-- > s) { out[w->i] = w->pen[z]; if (w > s) z = w->from >> z & 1; }
}

/* pen's bits: bit 0 of the four bytes, planes 0 to 3 */
static u32 spread(u16 pen) {
  return (pen & 1 ? 0x01000000UL : 0) | (pen & 2 ? 0x00010000UL : 0) | (pen & 4 ? 0x00000100UL : 0) | (pen & 8 ? 1 : 0);
}

static const u32 *colours(u16 kind, u16 colour) {
  u32 *t = tab[kind][colour];
  if (!tab_ok[kind][colour]) {
    const u16 *p = pal0 + (kind == K_HUDSPR ? 0 : 0x100) + colour * 16;
    u16 i;
    tab_ok[kind][colour] = 1;
    t[0] = 0;
    for (i = 1; i < 16; i++)
      if (kind >= K_HUD) t[i] = spread(nearest(p[i], HUD_PENS, 16));
      else t[i] = spread(nearest(p[i], pens_bob, 7) + 1 + 8); /* plane 3: the mask */
  }
  return t;
}

static u32 pen_tab[16];

/* the rows of the foreground have their own colours too */
static const u32 *fg_colours(u16 row, u16 colour) {
  static u32 t[16];
  static u16 last;
  u16 key = row << 4 | colour, i;
  u8 *pens = tab_fg[row][colour];
  if (tab_fg_ok[row][colour] && last == key) return t;
  if (!tab_fg_ok[row][colour]) {
    const u16 *own = pens_fg + MULU(row, 7), *q = pens_fg + 6;
    for (i = 0; i < 16 && !(tab_fg_ok[i][colour] && *q == own[6]); i++) q += 7; /* rows differ in their last pen alone */
    if (i < 16) { const u8 *o = tab_fg[i][colour]; for (i = 1; i < 16; i++) pens[i] = o[i]; }
    else flat_pens(pal0 + 0x200 + colour * 16, own, 0, pens);
    tab_fg_ok[row][colour] = 1;
  }
  last = key;
  for (i = 1; i < 16; i++) t[i] = pen_tab[pens[i] + 1];
  return t;
}

/* Rounds with the big sun, a sprite behind the background: their rows' last pen is for
 * where the background is empty and nothing else, see draw_sun */
static u8 sunny;

/* Rounds with a graded sky (tools/palettes.py's SKY): pens 6 and 7 are the sky's alone. A row starts in one and
 * ends in the other, mixed in a 4x4 pattern with more of the second every 4 lines, and its colours make the
 * row after it start in that pen: plane 0 of a tile's 16 lines of sky in an even row, the other way in an odd one */
extern const u32 sky_sets;
static u8 sky;
static const u16 sky_mix[16] = {0x8888, 0x0000, 0x2222, 0x0000, 0xaaaa, 0x4444, 0xaaaa, 0x1111, 0xeeee, 0x5555, 0xbbbb, 0x5555, 0xffff, 0xdddd, 0xffff, 0x7777};

static u32 bg_pen(u16 row, u16 colour) {
  if (sky && colour == pal0[0x100]) return spread(6);
  return spread(nearest(colour, pens_bg + row * 8, sky ? 6 : sunny ? 7 : 8));
}

static const u32 *bg_colours(u16 row, u16 colour) {
  u32 *t = tab_bg[row][colour];
  if (!tab_bg_ok[row][colour]) {
    u16 i;
    tab_bg_ok[row][colour] = 1;
    for (i = 1; i < 16; i++) t[i] = bg_pen(row, pal0[0x300 + colour * 16 + i]);
    t[0] = sunny ? spread(7) : bg_pen(row, pal0[0x100]);
  }
  return t;
}

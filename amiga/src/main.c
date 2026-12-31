/* Rygar for OCS: runs the translated arcade program twice per picture (25 pictures
 * a second) and draws what it leaves in the arcade's video memory.
 *
 * Display: the HUD's two strips, 16 colours, and between them 184 lines of dual
 * playfield. Playfield 1 is the foreground tilemap with the sprites and the text
 * drawn into it, playfield 2 the background, both scrolled by the hardware. Rygar
 * and his shield are hardware sprites. Colours: see tools/palettes.py. */
#include "engine.h"
#include "audio.h"

#define SELF_TEST 380 /* ticks until the arcade board's test patterns are over */

/* A layer's bitmap is a ring of 256 lines, three interleaved planes of 40 bytes:
 * pixel (x, y) of the layer is at (y mod 256) * 120 + x / 16 * 2, wrapped at the ring's
 * end. x just keeps growing: 320 pixels on is the next plane's row, so the ring
 * holds any 20 columns of 16 pixels in a row. Two lines after the end repeat the first. */
#define ROW 40
#define LINE 120
#define RING (256 * LINE)
#define RING_MEM (RING + 2 * LINE)

typedef struct {
  s32 x;             /* scroll position, not wrapped */
  s16 sx, y;         /* the arcade's scroll registers */
  s16 lo, hi;        /* columns of x / 16 drawn */
  s16 part, cells;   /* the one that is drawn bit by bit, and how much of it is */
  u8 *ram;           /* the arcade's tilemap */
  u8 *buf[3];        /* bitmaps the tiles go to */
  u8 nbuf, bg;
  u8 left;           /* it last moved that way */
  u16 shadow[512];   /* the tilemap as drawn */
  u16 key[1024], slot[1024]; /* converted tiles: a hash table */
} layer;
#if !defined(__VBCC__) && defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
_Static_assert(__builtin_offsetof(layer, key) == 1060, "checkengine.py layer.key offset");
#endif

typedef struct { u16 off, words, rows; } rect;

static layer fg, bg;

static u8 *pool, *pool_start, *bob_pool, *bob_start;
#define TILE_POOL 0xc000

static u16 pal0[1024];           /* the arcade's palette, 12 bits, as the tiles are drawn */
static u32 pal_shadow[256];      /* the tilemaps' part of its palette memory */
static u8 text_hides;            /* text covers everything */
static u8 curtain;               /* lines from the top that black text covers */
static u8 foot;                  /* and from here to the bottom, LINES if none */
/* A game and its story begin with the scenery fading in. The colours it ends with are known, so it
 * is drawn in them at once: HIDDEN, while only text shows, into the clean bitmap alone. HELD, the
 * copper dims it as far as the arcade does: fade_level sixteenths of its light. The story stays
 * so, as it fades out too */
enum { SHOWN, HELD, HIDDEN };
static u8 fade_in, fade_level, fade_story;
static s16 again, again_end;     /* columns of the background to be drawn again, a few at a time */
static u8 whole[2];              /* a screen bitmap has to be made from the clean one, all of it */
#define SET (7 + 16 * 7 + 16 * 8)
static const u16 *pens_bob, *pens_fg, *pens_bg; /* this round's: 7, 16 x 7 and 16 x 8 */
static u16 pens[SET];
extern const u16 set_bob[], fg_last[], rows[], hud_pens[]; extern const u8 set_rows[]; /* see tools/packpal.py */
#define HUD_PENS hud_pens
/* far: beyond what a4 reaches, see link.ld */
__far static u32 tab[3][16][16];     /* per kind (TEXT/HUD/HUDSPR) and colour: pixel -> plane bits, a byte each */
__far static u32 tab_bg[16][16][16];
__far static u32 pair_bss[2][512];   /* two of the 2 KB bob pair tables live in spare BSS so bob_pool stays full-size */
__far static u32 text_bss[256];      /* one 1 KB text pair table in spare BSS */
static u8 tab_fg[16][16][16];     /* for the foreground just pens: row, colour, pixel */
static u8 tab_ok[3][16], tab_bg_ok[16][16], tab_fg_ok[16][16];
enum { K_TEXT, K_HUD, K_HUDSPR, K_SPR };

u16 *copper[2];
static u32 fg_moves[16][7], pen_moves[16][8]; /* this round's colours, as copper moves */
u8 *hud;
static u16 *spr_data[2];
u16 back;                        /* the buffer being drawn */
static rect dirty[2][320];
static u16 ndirty[2];
static s16 set;
static u16 phase;                /* counts pictures: not all memory is looked at for every one */

static u32 text_shadow[512];     /* the text memory as drawn */
static u8 char_blank[128];
#define CHAR_BLANK(c) (char_blank[(c) >> 3] & (1 << ((c) & 7)))
static u16 overlay[736], noverlay;
static u32 overlay_rows;         /* rows of text to look through again */

#define SPR_X(s) ((s)[5] - (((s)[3] & 0x10) << 4))
#define SPR_Y(s) ((s)[4] - (((s)[3] & 0x20) << 3))
#define SPR_CODE(s, sz) ((((s)[0] & 0xf0) << 4 | (s)[1]) & ~((1 << ((sz) << 1)) - 1))

#define HW volatile u16 *hw = (volatile u16 *)0xdff000
/* one register an assignment: in a = b = c vbcc reads b back, and these are write-only */
#define HR(o) hw[(o) >> 1]
#define HP(o) (*(volatile u32 *)(hw + ((o) >> 1)))
/* The blitter has no priority over the processor, which gets the next blit ready while one runs; only while
 * the processor waits for it, because then it would just be in the way */
#define NASTY(on) (REG(0x96) = (on) ? 0x8400 : 0x0400)
#define WAIT_BLIT() do { NASTY(1); blitter_done(); NASTY(0); } while (0)
static void wait_blit(void);      /* the same, where a call's time does not count: that is much smaller */
#define BACK(a) (back ? (a)[1] : (a)[0]) /* without the multiplication of a[back] */
#define RECT(a, n) ((rect *)((u8 *)(a) + MULU(n, sizeof(rect))))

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
  static u16 fg_last;
  u16 key = row << 4 | colour, i;
  u8 *pens = tab_fg[row][colour];
  if (tab_fg_ok[row][colour] && fg_last == key) return t;
  if (!tab_fg_ok[row][colour]) {
    const u16 *own = pens_fg + MULU(row, 7), *q = pens_fg + 6;
    for (i = 0; i < 16 && !(tab_fg_ok[i][colour] && *q == own[6]); i++) q += 7; /* rows differ in their last pen alone */
    if (i < 16) { const u8 *o = tab_fg[i][colour]; for (i = 1; i < 16; i++) pens[i] = o[i]; }
    else flat_pens(pal0 + 0x200 + colour * 16, own, 0, pens);
    tab_fg_ok[row][colour] = 1;
  }
  fg_last = key;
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

/* ---- graphics from the ROMs' format: 4 bits a pixel, left one first ---- */

static u32 eight_flipped(const u8 *s, const u32 *t) {
  u32 d;
  u16 b;
  b = s[3]; d = t[b & 15]; d += d; d |= t[b >> 4]; d += d;
  b = s[2]; d |= t[b & 15]; d += d; d |= t[b >> 4]; d += d;
  b = s[1]; d |= t[b & 15]; d += d; d |= t[b >> 4]; d += d;
  b = s[0]; d |= t[b & 15]; d += d; d |= t[b >> 4];
  return d;
}

/* ---- tiles ---- */

static SMALL void flush_tiles(void) {
  u16 i;
  u32 *f = (u32 *)fg.key, *b = (u32 *)bg.key;
  wait_blit();                          /* a blit may still read what goes: the processor no longer waits by itself */
  for (i = 512; i; i--) { *f++ = 0xffffffffUL; *b++ = 0xffffffffUL; }
  pool = pool_start;
}

u16 flip;                         /* when the picture on the screen went up */
static u16 converted;             /* tiles so far */

/* converts a tile that is not there yet, into entry h of the table */
static NOINLINE const u16 *new_tile(layer *l, u16 row, u16 key, u16 attr, u16 h) {
  u16 code = key & 1023, y;
  const u8 *s = (l->bg ? GFX_BG : GFX_FG) + (u32)code * 128;
  const u32 *t = (const u32 *)s;
  u8 *d;
  for (y = 32; y && !*t; y--) t++;
  if (pool + 96 > pool_start + TILE_POOL) { flush_tiles(); h = (code ^ row << 6) & 1023; }
  d = pool;
  pool += 96;
  converted++;
  l->key[h] = key;
  l->slot[h] = d - pool_start;
  if (!y) {                             /* a blank one needs just one colour */
    u16 *w = (u16 *)d, pen = !l->bg ? 0 : sky ? 6 : sunny ? 7 : nearest(pal0[0x100], pens_bg + row * 8, 8);
    u16 p0 = pen & 1 ? 0xffff : 0, p1 = pen & 2 ? 0xffff : 0, p2 = pen & 4 ? 0xffff : 0;
    for (y = 16; y; y--) { *w++ = p0; *w++ = p1; *w++ = p2; }
  } else {
    u16 colour = attr >> 4;
    t = l->bg ? bg_colours(row, colour) : fg_colours(row, colour);
    for (y = 0; y < 16; y++) {
      u32 a = eight(s, t), b = eight(s + 32, t);
      movep(a, d); movep(b, d + 1);   /* the fourth bytes go where the next line will, see main() */
      d += 6;
      s += y == 7 ? 36 : 4;
    }
  }
  if (l->bg && sky) {                   /* the sky's pattern, where pens 6 and 7 are */
    u16 *w = (u16 *)(pool_start + l->slot[h]), flip = row & 1 ? 0xffff : 0;
    const u16 *q = sky_mix;
    for (y = 16; y; y--, w += 3) { u16 m = w[1] & w[2]; w[0] = (w[0] & ~m) | (m & (*q++ ^ flip)); }
  }
  return (const u16 *)(pool_start + l->slot[h]);
}

static const u16 *tile(layer *l, u16 row, u16 code, u16 attr) {
  u16 key, h;
  const u16 *keys = l->key;
  code |= (attr & 3) << 8;
  key = code | row << 10;
  h = (code ^ row << 6) & 1023;
  while (keys[h] != key) {
    if (keys[h] == 0xffff) return new_tile(l, row, key, attr, h);
    h = (h + 1) & 1023;
  }
  return (const u16 *)(pool_start + l->slot[h]);
}

/* the tile at p in the tilemap, if it is where tile() looks first: nearly all are */
static INLINE const u16 *known(layer *l, u16 row, const u8 *p) {
  u16 code = p[0] | (p[512] & 3) << 8, h = (code ^ row << 6) & 1023;
  const u16 *e = l->key + h;
  code |= row << 10;
  return *e == code ? (const u16 *)(pool_start + e[1024]) : 0; /* its slot */
}

static u8 fg_drawn, bg_drawn;     /* tiles went to a layer */

static u16 wrap(u32 off) {
  while (off >= RING) off -= RING;
  return off;
}

/* cell i of the tilemap at column c, into the last bitmap: the clean one */
static void draw_cell(layer *l, u16 i, s16 c) {
  u16 row = i >> 5, off = wrap(MULU(row, 16 * LINE) + c * 2);
  const u8 *p = l->ram + i;
  const u16 *src = known(l, row, p);
  u8 *d = l->buf[l->nbuf - 1];
  if (!src) src = tile(l, row, p[0], p[512]);
  if (l->bg) bg_drawn = 1; else fg_drawn = 1;
  if (off <= RING - 16 * LINE) {
    HW;
    d += off;
    WAIT_BLIT();
    HP(0x40) = 0x09f00000UL;
    HP(0x44) = 0xffffffffUL;
    HP(0x64) = ROW - 2;                 /* the tile's lines follow each other */
    HP(0x50) = (u32)src;
    HP(0x54) = (u32)d;
    HR(0x58) = 48 << 6 | 1;
  }
  else {
    u16 n;
    for (n = 48; n; n--) {
      *(u16 *)(d + off) = *src++;
      off += ROW;
      if (off >= RING) off -= RING;
    }
  }
}

static u8 sun_stale;              /* the background changed under the sun */
static u8 sun_on, mask_made;      /* the sun is in the picture; sun_mask is right for mask_at and mask_y */
static s16 sun_lo[2], sun_hi[2]; /* the columns its buffers have */

/* The game jumped to other scenery, which takes most of a second to draw: the picture on the screen stays as it
 * is meanwhile, rather than black. At the end of a round both show the same temple. The foreground goes into its
 * clean bitmap only, and from there to the others once it is whole (see draw) */
static u8 unseen;

#define NO_PART 0x7fff
static void draw_column(layer *l, s16 c) {
  u16 i, sb;
  if (l->bg) {
    /* while scenery hides the sun it has no columns: its mask is made again, as this one may show the sky */
    if (!sun_on) mask_made = 0;
    for (sb = 0; sb < 2; sb++) if (c >= sun_lo[sb] && c <= sun_hi[sb]) sun_stale = 1;
  }
  /* into the last bitmap, the clean one of the foreground, and from there to the others */
  for (i = (l->part == c ? l->cells << 5 : 0) | (c & 31); i < 512; i += 32) draw_cell(l, i, c);
  l->part = NO_PART;
  if (fade_in == HIDDEN || unseen) return;
  if (l->nbuf > 1) {
    HW;
    u16 base_off = wrap(c * 2), rows = DIVU(RING - base_off + ROW - 1, ROW);
    const u8 *s = l->buf[l->nbuf - 1];
    wait_blit();
    HP(0x40) = 0x09f00000UL;
    HP(0x44) = 0xffffffffUL;
    HP(0x64) = (u32)(ROW - 2) << 16 | (ROW - 2);
    for (i = 0; i < l->nbuf - 1; i++) {
      u16 off = base_off;
      wait_blit();
      HP(0x50) = (u32)(s + off);
      HP(0x54) = (u32)(l->buf[i] + off);
      HR(0x58) = rows << 6 | 1;
      if (rows == 768) continue;
      off += rows * ROW - RING;
      wait_blit();
      HP(0x50) = (u32)(s + off);
      HP(0x54) = (u32)(l->buf[i] + off);
      HR(0x58) = (768 - rows) << 6 | 1;
    }
  }
}

static void repeat_start(u8 *b, u16 ring) {
  copy_longs((u32 *)(b + ring), (u32 *)b, 2 * LINE / 4);
}

/* A column of new tiles takes longer to convert than a picture has: gets those of the two
 * columns that come into view next ready, a few in every picture */
static void prepare(layer *l, u16 few) {
  static s16 last[2];
  static u8 next[2];
  s16 c = l->left ? l->lo - 1 : l->hi + 1, step = l->left ? -1 : 1;
  u16 n = next[l->bg], stop = converted + few;
  if (c != last[l->bg]) { n = n == 32 && c == last[l->bg] + step ? 16 : 0; last[l->bg] = c; }
  for (; n < 32 && converted != stop; n++) {
    u16 row = n & 15, i = row << 5 | ((n < 16 ? c : c + step) & 31);
    if (!known(l, row, l->ram + i)) tile(l, row, l->ram[i], l->ram[i + 512]);
  }
  next[l->bg] = n;
}

/* rows from offset off up to the ring's end: the last may run into the repeated lines */
static u16 rows_left(u16 off) { return DIVU(RING - off + ROW - 1, ROW); }

/* k rectangles of the foreground from its clean bitmap to another */
/* The maps whose codes this picture compares with what is drawn: diff_map() gets the changes. The
 * comparing is done while the blitter restores what the bobs covered, as far as it gets */
static u16 changed_map[512], changed_text[1024];
static struct scan { const u8 *now; u8 *shadow; u16 *list, at, bytes, n; } scans[2];

static void start_scan(struct scan *s, const u8 *now, u8 *shadow, u16 *list, u16 bytes) {
  s->now = now; s->shadow = shadow; s->list = list; s->bytes = bytes; s->at = s->n = 0;
}
static void scan_some(struct scan *s, u16 bytes) {
  s->n += diff_words(s->now + s->at, s->shadow + s->at, s->list + s->n, bytes >> 2, s->now);
  s->at += bytes;
}

static void copy_clean(const rect *r, u16 k, u8 *to) {
  HW;
  const u8 *from = fg.buf[2];
  struct scan *s = scans[0].at != scans[0].bytes ? scans : scans + 1;
  const u32 *p = (const u32 *)(s->now + s->at);
  u32 *q = (u32 *)(s->shadow + s->at);
  u16 left = (s->bytes - s->at) >> 4;   /* 16 bytes at a time */
  WAIT_BLIT();
  HP(0x40) = fade_in == HIDDEN ? 0x01000000UL : 0x09f00000UL; /* zeros while nothing but text shows */
  HP(0x44) = 0xffffffffUL;
  for (; k; k--, r++) {
    u16 off = r->off, rows = r->rows, words = r->words, n = rows, mod = ROW - words * 2;
    if (off > RING - 192 * ROW) { u16 left = rows_left(off); if (n > left) n = left; }
    for (;;) {
      const u8 *a = from + off;
      u8 *d = to + off;
      (void)blitter_busy();
      while (blitter_busy()) {
        if (!left) { WAIT_BLIT(); break; } /* nothing to do meanwhile */
        if (differ(p, q))
          s->n += diff_words((const u8 *)p, (u8 *)q, s->list + s->n, 4, s->now);
        p += 4; q += 4;
        if (!--left && s == scans) {
          s->at = s->bytes; s++;
          p = (const u32 *)(s->now + s->at); q = (u32 *)(s->shadow + s->at); left = (s->bytes - s->at) >> 4;
        }
      }
      HR(0x64) = mod; HR(0x66) = mod;
      HP(0x50) = (u32)a;
      HP(0x54) = (u32)d;
      HR(0x58) = n << 6 | words;
      if (n == rows) break;
      off = off + n * ROW - RING;
      rows -= n;
      n = rows;
    }
  }
  s->at = s->bytes - (left << 4);
}

/* tiles that changed and are still to go to the bitmap on the screen, once that is off it */
#define NLATE 32
static rect late[NLATE];
static u16 nlate;

/* What changed in a map: some bytes of codes, and a while later as many of attributes, which hardly
 * ever change alone. Those are looked at if many codes did, and now and then */
static u16 diff_map(const u8 *now, u8 *shadow, u16 *list, u16 bytes, u16 all) {
  struct scan *s = bytes == 1024 ? scans + 1 : scans;
  u16 n;
  if (s->now != now) start_scan(s, now, shadow, list, bytes);
  if (s->at != bytes) scan_some(s, bytes - s->at);
  s->now = 0;
  n = s->n;
  if (n <= (bytes == 1024 ? 6 : 0) && !all) return n; /* of text, the clock's digits don't count */
  return n + diff_words(now + bytes, shadow + bytes, list + n, bytes >> 2, now);
}

/* The game writes a column just before it comes into view: the two at that edge, for pictures
 * that don't look at all of the map */
static u16 diff_edge(layer *l, s16 c, u16 *list) {
  u16 n = 0, k, i, w;
  for (w = 0; w < 2; w++, c++) {
    const u16 *now = (const u16 *)(l->ram + (c & 30));
    u16 *old = (u16 *)((u8 *)l->shadow + (c & 30));
    if (w && (c & 1)) break;            /* both are in one word */
    for (k = 32, i = c & 30; k; k--, now += 16, old += 16, i += 32)
      if (*now != *old) { *old = *now; list[n++] = i; }
  }
  return n;
}

/* redraws an all-blank layer in one (fg) or 48 (bg) blits instead of 272 draw_cell() calls */
static SMALL u16 all_blank(const u8 *ram) {
  const u32 *p = (const u32 *)ram;
  u16 n;
  for (n = 128; n; n--, p++) if (*p || (p[128] & 0x03030303UL)) return 0;
  return 1;
}

static SMALL void fill_blank(layer *l, s16 c0) {
  HW;
  u8 *d = l->buf[l->nbuf - 1];
  if (!l->bg) {
    u16 i, n = fade_in == HIDDEN || unseen ? 1 : l->nbuf;
    for (i = 0; i < n; i++) {
      wait_blit();
      HP(0x40) = 0x01000000UL;
      HR(0x66) = 0;
      HP(0x54) = (u32)l->buf[l->nbuf - 1 - i];
      HR(0x58) = 768 << 6 | (ROW / 2);
    }
    fg_drawn = 1;
  } else {
    /* columns c0..c0+16 sit at offset c0*2, shifting which physical plane row holds planes 0..2;
     * row 15 wraps past RING so draw_cell() handles its 17 columns */
    u16 r, k;
    d += c0 * 2;
    if (sky) for (r = 0; r < 15; r++) for (k = 0; k < 17; k++) draw_cell(l, (r << 5) | ((c0 + k) & 31), c0 + k); /* patterned */
    else for (r = 0; r < 15; r++, d += 16 * LINE) {
      u16 pen = sunny ? 7 : nearest(pal0[0x100], pens_bg + r * 8, 8);
      for (k = 0; k < 3; k++) {
        wait_blit();
        HP(0x40) = pen >> k & 1 ? 0x01ff0000UL : 0x01000000UL;
        HR(0x66) = LINE - 34;
        HP(0x54) = (u32)(d + MULU(k, ROW));
        HR(0x58) = 16 << 6 | 17;
      }
    }
    for (k = 0; k < 17; k++) draw_cell(l, (15 << 5) | ((c0 + k) & 31), c0 + k);
    bg_drawn = 1;
  }
}

/* follows the arcade's scroll registers and tilemap */
static void update_layer(layer *l, u16 sx, u16 sy, u16 redraw) {
  static u16 edge[64];
  static u8 lost;
  u16 *changed = changed_map;
  static u32 cells[16];             /* of the columns from lo on, those that changed */
  u16 rows = 0, anim = 0;
  s16 d = (sx - l->sx) & 511, c0, c1, c, lo0;
  u16 n, k;
  if (d > 255) d -= 512;
  l->sx = sx;
  l->y = (sy + FIRST) & 255;
  if (d) l->left = d < 0;
  if (d > 100 || d < -100 || (!redraw && (l->x + d < 256 || l->x + d > 256000))) redraw = 1;
  if (lost && l->bg) redraw = 1;
  lost = 0;
  if (redraw) {
    /* the other layer's changes are there already, and this one takes their place: it has to be drawn whole */
    if (scans[0].now && scans[0].now != l->ram) { scans[0].now = 0; lost = 1; }
    l->part = NO_PART;
    l->x = 512 + (sx & 511);
    l->lo = 0; l->hi = -1;
  } else l->x += d;
  c0 = l->x >> 4;
  c1 = c0 + 16;
  if (redraw || (phase & 1) == l->bg) n = diff_map(l->ram, (u8 *)l->shadow, changed, 512, redraw || !(phase & 6));
  else { changed = edge; n = d ? diff_edge(l, l->left ? c0 : c1 - 1, changed) : 0; }
  /* Half a row or more at once is scenery that moves, like the lava, and not the map going on: all of the row
   * that is drawn is drawn again, out of view too. Else the columns there would be drawn again whole, every time */
  if (n >= 8) {
    u32 count[4];
    count[0] = count[1] = count[2] = count[3] = 0;
    for (k = 0; k < n; k++) { u16 row = (changed[k] & 511) >> 5; if (++((u8 *)count)[row] == 8) anim |= 1 << row; }
  }
  lo0 = l->lo;                          /* the cells' bits count from here, whatever becomes of lo */
  for (k = 0; k < n; k++) {
    u16 i = changed[k] & 511, e, row = i >> 5;
    if (anim >> row & 1) continue;
    if (((i - l->part) & 31) <= 1 || ((i + 1 - l->part) & 31) == 0) l->part = NO_PART;
    for (e = i + 2; i < e; i++) {
      c = c0 + ((i - c0) & 31);
      if (c > l->hi) c -= 32;
      /* the game writes over columns that are out of view: they aren't drawn any more */
      if (c < c0) { if (c >= l->lo) l->lo = c + 1; continue; }
      if (c > c1) { if (c <= l->hi) l->hi = c - 1; continue; }
      if (c >= l->lo && c <= l->hi) { cells[row] |= 1UL << (c - lo0); rows |= 1 << row; }
    }
  }
  if (anim && l->hi >= l->lo) {
    u32 all = ((2UL << (l->hi - l->lo)) - 1) << (l->lo - lo0);
    rows |= anim;
    for (k = 0; anim; k++, anim >>= 1) if (anim & 1) { cells[k] |= all; if (k < l->cells) l->part = NO_PART; }
  }
  if (rows && l->bg) sun_stale = 1;
  /* a row at a time into the clean bitmap, and in one go to the others: the lava changes all along */
  for (k = 0; rows; k++, rows >>= 1) if (rows & 1) {
    u32 todo = cells[k];
    s16 from = -1, to = 0;
    cells[k] = 0;
    const u16 *keys = l->key;
    u8 *d = l->buf[l->nbuf - 1];
    u16 base = k * (16 * LINE);
    HW;
    WAIT_BLIT();
    HP(0x40) = 0x09f00000UL;
    HP(0x44) = 0xffffffffUL;
    HP(0x64) = ROW - 2;
    for (c = lo0; todo; c++, todo >>= 1) if (todo & 1 && c >= l->lo && c <= l->hi) {
      const u8 *a = l->ram + (k << 5 | (c & 31));
      u16 code = a[0] | (a[512] & 3) << 8, h = (code ^ k << 6) & 1023, off = base + c * 2;
      if (from < 0) from = c;
      to = c;
      /* the usual one: known, and not over the end of the ring */
      if (keys[h] == (u16)(code | (u16)(k << 10)) && c < 1024 && off >= base && off <= RING - 16 * LINE) {
        u32 src = (u32)(pool_start + l->slot[h]);
        WAIT_BLIT();
        HP(0x50) = src;
        HP(0x54) = (u32)(d + off);
        HR(0x58) = 48 << 6 | 1;
        if (l->bg) bg_drawn = 1; else fg_drawn = 1;
      } else draw_cell(l, k << 5 | (c & 31), c);
    }
    if (from >= 0 && !l->bg && fade_in != HIDDEN && !unseen) {
      rect r;
      r.off = wrap(MULU(k, 16 * LINE) + from * 2); r.words = to + 1 - from; r.rows = 48;
      copy_clean(&r, 1, l->buf[back]);
      if (nlate < NLATE) *RECT(late, nlate++) = r;
      else copy_clean(&r, 1, l->buf[back ^ 1]);
    }
  }
  if (l->hi < l->lo) { l->lo = c0; l->hi = c0 - 1; }
  if (l->lo > c1 || l->hi < c0 - 1) { l->lo = c0; l->hi = c0 - 1; }
  if (redraw && all_blank(l->ram)) {
    fill_blank(l, c0);
    l->lo = c0; l->hi = c1;
    return;
  }
  /* there is room for 20 columns: a new one takes the place of the one 20 away */
  while (l->hi < c1) draw_column(l, ++l->hi);
  if (l->lo < l->hi - 19) l->lo = l->hi - 19;
  while (l->lo > c0) draw_column(l, --l->lo);
  if (l->hi > l->lo + 19) l->hi = l->lo + 19;
}

/* draws the column that comes into view next. Returns if there was one to draw */
static u16 draw_ahead(layer *l) {
  s16 c0 = l->x >> 4;
  if (l->left ? l->lo != c0 : l->hi != c0 + 16) return 0;
  if (l->left) { draw_column(l, --l->lo); if (l->hi > l->lo + 19) l->hi = l->lo + 19; }
  else { draw_column(l, ++l->hi); if (l->lo < l->hi - 19) l->lo = l->hi - 19; }
  return 1;
}

/* a few cells of that column in every picture: all at once would make one of them late */
static void draw_part(layer *l, u16 n) {
  s16 c0 = l->x >> 4, c;
  if (l->left ? l->lo != c0 : l->hi != c0 + 16) return;
  c = l->left ? l->lo - 1 : l->hi + 1;
  if (l->part != c) {
    l->part = c; l->cells = 0;
    if (l->lo < c - 19) l->lo = c - 19; /* what it is drawn over */
    if (l->hi > c + 19) l->hi = c + 19;
  }
  for (; n && l->cells < 16; n--) draw_cell(l, l->cells++ << 5 | (c & 31), c);
  if (l->cells == 16) draw_ahead(l);
}

/* ---- blits into the front playfield ---- */

static u16 line_off[256];        /* of a line in a ring */
static u16 ring_x;               /* of the column left of the front layer's first */

static void wait_blit(void) { WAIT_BLIT(); }

/* what the bobs of this buffer covered */
static void restore_all(void) {
  if (whole[back]) {
    static const rect all = {0, ROW / 2, 768};
    whole[back] = ndirty[back] = 0;
    copy_clean(&all, 1, fg.buf[back]);
    return;
  }
  copy_clean(BACK(dirty), ndirty[back], fg.buf[back]);
  ndirty[back] = 0;
}

static void late_tiles(void) {
  copy_clean(late, nlate, fg.buf[back]);
  nlate = 0;
}

/* ---- the sun ----
 *
 * Nine sprites that stay at the top of the screen, behind the background. Here the
 * playfield's first 96 lines come from buffers of their own, one for each picture: rings of
 * 96 lines with a copy of the background, in which the sun takes the place of pen 7. */
#define SUN_LINES 96
#define SUN_X 80
#define SUN_WORDS 8              /* its 96 pixels, and 16 empty ones on both sides */
#define SUN_RING (SUN_LINES * LINE)
extern __far u8 text_end[];      /* free memory after the program */
static u8 *sun_buf[2], *sun_image, *sun_mask;
static s16 sun_at[2], sun_y;     /* the first of the columns with the sun in each buffer */
static u8 sun_drawn;
static u8 sun_made;              /* sun_image is right for the colours and sun_y */
static s16 sun_x[2];
static s16 mask_at, mask_y;      /* where sun_mask was made for, if it is, and whether the sun is in view there */
static u8 mask_first, mask_lines; /* the lines of it that aren't empty: none if scenery hides all of the sun */
static u8 sun_whole[2];          /* the picture's buffer has a sun from another mask: all lines are drawn again */
static u8 sun_first, sun_lines;  /* the lines that go to this picture */
static u8 sun_skip;              /* 2 to leave out the first word, which a sun from the same mask never is in */
static u8 sun_left;              /* planes of the sun that are still to go to the picture */
static u16 sun_start, sun_shift;

/* macros, as vbcc makes calls of functions as small as these */
#define tile8(kind, code) (((kind) == K_TEXT ? GFX_CHAR : GFX_SPR) + ((u32)(u16)(code) << 5))
/* the 8 x 8 tile at column x, row y of a sprite */
static const u8 spaced[8] = {0, 1, 4, 5, 16, 17, 20, 21};
#define part(x, y) (u16)(spaced[x] | (u16)(spaced[y] << 1))

/* the image, inverted: 0 is pen 7 */
static SMALL void make_sun(void) {
  u16 i, x, y, k;
  for (i = 0; i < SUN_LINES * SUN_WORDS * 3; i++) ((u16 *)sun_image)[i] = 0;
  for (i = 0; i < 9; i++) {
    const u8 *s = SPRITE_RAM + i * 8;
    u16 code = (s[0] & 0xf0) << 4 | s[1], sx = s[5] - SUN_X, sy = s[4] - FIRST, last = 16;
    u32 t[16];
    if (sx > 64 || sy > 64) continue;
    for (y = 0; y < 32; y++) {
      u16 row = ((bg.y + sy + y) & 255) >> 4;
      u8 *d = sun_image + MULU(sy + y, SUN_WORDS * 6) + 2 + (sx >> 3);
      if (row != last) {
        last = row;
        t[0] = spread(7);
        for (k = 1; k < 16; k++) t[k] = bg_pen(row, pal0[(s[3] & 15) * 16 + k]);
      }
      for (x = 0; x < 4; x++) {
        u16 v = s[0] & 2 ? 31 - y : y;
        const u8 *g = tile8(K_SPR, code + part(s[0] & 1 ? 3 - x : x, v >> 3)) + (v & 7) * 4;
        u32 p = ~(s[0] & 1 ? eight_flipped(g, t) : eight(g, t));
        d[x] = p >> 24; d[x + SUN_WORDS * 2] = p >> 16; d[x + SUN_WORDS * 4] = p >> 8;
      }
    }
  }
}

/* lines from off to a ring's end */
static u16 lines_left(u16 off, u16 ring) { return DIVU(ring - off + LINE - 1, LINE); }

/* A plane of the picture's sun: the sun there, the background elsewhere. Its blit goes on while the sprites are
 * made ready, which is when sprites() asks for the next one */
static void sun_plane(void) {
  HW;
  const u8 *clean = bg.buf[0], *m = sun_mask;
  u8 *to = sun_buf[back];
  u16 k = 3 - sun_left, n, lines;
  /* the image's first word is empty, and stays so when shifted: 7 words a line, unless that word has the last sun */
  u16 skip = sun_skip;
  const u8 *image = sun_image + k * (SUN_WORDS * 2) + skip + MULU(sun_first, SUN_WORDS * 6);
  u16 d = MULU(k, ROW) + MULU(sun_first, LINE), from = wrap((u32)sun_start + d), over = 0;
  sun_left--;
  m += skip + sun_first * (SUN_WORDS * 2);
  d = MODU(d + MODU(sun_at[back] * 2, SUN_RING), SUN_RING);
  for (lines = sun_lines; lines; lines -= n) {
    u16 left;
    n = lines;
    if (from > RING - SUN_RING) { left = lines_left(from, RING); if (n > left) n = left; }
    left = lines_left(d, SUN_RING);
    if (n >= left) {                    /* its last line may run over the end */
      n = left;
      left = d + (n - 1) * LINE + SUN_WORDS * 2;
      if (left > SUN_RING) over = left - SUN_RING;
    }
    wait_blit();
    HR(0x40) = sun_shift << 12 | 0x0f2e;
    HR(0x42) = 0;
    HP(0x44) = 0xffffffffUL;
    HR(0x60) = LINE - SUN_WORDS * 2 + skip; HR(0x66) = LINE - SUN_WORDS * 2 + skip;
    HR(0x62) = skip;
    HR(0x64) = SUN_WORDS * 4 + skip;
    HP(0x50) = (u32)image;
    HP(0x4c) = (u32)m;
    HP(0x48) = (u32)(clean + from + skip);
    HP(0x54) = (u32)(to + d + skip);
    HR(0x58) = n << 6 | (SUN_WORDS - (skip >> 1));
    image += MULU(n, SUN_WORDS * 6);
    m += n * (SUN_WORDS * 2);
    from += n * LINE; if (from >= RING) from -= RING;
    d += n * LINE; if (d >= SUN_RING) d -= SUN_RING;
  }
  if (over) {
    wait_blit();
    for (n = 0; n < over; n += 2) *(u16 *)(to + n) = *(u16 *)(to + SUN_RING + n);
  }
}

static void draw_sun(void) {
  HW;
  const u8 *s = SPRITE_RAM, *clean = bg.buf[0];
  u8 *to = sun_buf[back];
  u16 on = sunny && (s[0] & 4) && s[3] >> 6 == 3 && s[4] == FIRST, shift, k, n, lines, start, off[3];
  u8 *m;
  s16 c, c0 = bg.x >> 4, at = ((bg.x + SUN_X) >> 4) - 1, was = sun_at[back], lo, hi;
  if (on && (!sun_made || sun_y != bg.y)) { sun_y = bg.y; make_sun(); sun_stale = 1; }
  sun_on = sun_made = on;
  if (!on) return;
  if (sun_stale) { sun_stale = 0; mask_made = 0; sun_hi[0] = sun_hi[1] = -1; sun_lo[0] = sun_lo[1] = 0; }
  if (sun_hi[back] >= 0 && sun_x[back] == bg.x) return;

  /* where the background is empty: all three planes set. That stays as it is while the background moves by
   * less than a column */
  shift = ((u16)bg.x + SUN_X) & 15;
  start = wrap((u32)line_off[bg.y & 255] + at * 2);
  if (!mask_made || mask_at != at || mask_y != bg.y) {
    mask_at = at; mask_y = bg.y; mask_made = 1;
    for (k = 0; k < 3; k++) off[k] = wrap((u32)start + MULU(k, ROW));
    m = sun_mask;
    for (lines = SUN_LINES; lines; lines -= n) {
      n = lines;
      for (k = 0; k < 3; k++) if (off[k] > RING - SUN_RING) { u16 left = lines_left(off[k], RING); if (n > left) n = left; }
      wait_blit();
      HP(0x40) = 0x0f800000UL;
      HP(0x44) = 0xffffffffUL;
      HR(0x60) = LINE - SUN_WORDS * 2; HR(0x62) = LINE - SUN_WORDS * 2; HR(0x64) = LINE - SUN_WORDS * 2;
      HR(0x66) = 0;
      HP(0x50) = (u32)(clean + off[0]);
      HP(0x4c) = (u32)(clean + off[1]);
      HP(0x48) = (u32)(clean + off[2]);
      HP(0x54) = (u32)m;
      HR(0x58) = n << 6 | SUN_WORDS;
      m += n * (SUN_WORDS * 2);
      for (k = 0; k < 3; k++) { off[k] += n * LINE; if (off[k] >= RING) off[k] -= RING; }
    }
    wait_blit();
    {                                   /* the lines that are empty stay as they are */
      const u32 *q = (const u32 *)sun_mask;
      for (k = 0; k < SUN_LINES && !(q[0] | q[1] | q[2] | q[3]); k++) q += 4;
      mask_first = k;
      q = (const u32 *)sun_mask + SUN_LINES * 4;
      for (n = SUN_LINES; n > k && (q -= 4, !(q[0] | q[1] | q[2] | q[3])); n--) ;
      mask_lines = n - k;
    }
    sun_whole[0] = sun_whole[1] = 1;
  }
  /* nowhere: scenery hides all of it, and the background itself can be shown */
  if (!mask_lines) { sun_on = 0; return; }
  sun_x[back] = bg.x;
  sun_drawn = 1;
  /* columns that came into view, and those with the last sun that this one does not cover */
  lo = sun_lo[back]; hi = sun_hi[back];
  for (c = c0; c <= c0 + 16; c++) {
    u16 from, left, rows = SUN_LINES * 3;
    if (c >= lo && c <= hi && (c < was || c >= was + SUN_WORDS || (c >= at && c < at + SUN_WORDS))) continue;
    from = wrap((u32)line_off[bg.y & 255] + c * 2);
    k = MODU(c * 2, SUN_RING);
    while (rows) {
      n = DIVU(RING - from + ROW - 1, ROW);
      if (n > rows) n = rows;
      left = DIVU(SUN_RING - k + ROW - 1, ROW);
      if (n > left) n = left;
      wait_blit();
      HP(0x40) = 0x09f00000UL;
      HP(0x44) = 0xffffffffUL;
      HR(0x64) = ROW - 2; HR(0x66) = ROW - 2;
      HP(0x50) = (u32)(clean + from);
      HP(0x54) = (u32)(to + k);
      HR(0x58) = n << 6 | 1;
      rows -= n;
      from += n * ROW; if (from >= RING) from -= RING;
      k += n * ROW; if (k >= SUN_RING) k -= SUN_RING;
    }
  }
  sun_lo[back] = c0; sun_hi[back] = c0 + 16; sun_at[back] = at;

  sun_start = start; sun_shift = shift;
  sun_first = mask_first; sun_lines = mask_lines; sun_skip = 2;
  if (sun_whole[back]) { sun_whole[back] = 0; sun_first = sun_skip = 0; sun_lines = SUN_LINES; }
  sun_left = 3;
  sun_plane();
}

/* converted bobs, by kind, code, colour and flips */
#define NBOB 512
#define SLOTS 128                /* entries of the sprite list the game uses */
static u32 bob_key[NBOB];
static u8 *bob_ptr[NBOB];

#define NHARD 64                 /* the same for hardware sprites */
static u32 hard_key[NHARD];
static u32 *hard_pairs, hard_blank[8]; /* two pixels at once in the pens as they are, and a tile of nothing */
static u32 *hard_ptr[NHARD];

static u8 *strip[28];            /* a row of text as one bob, or 0: see draw_strips */
/* entries of the sprite list, the half that says which image, and four times the number of its
 * bob: most stay the same from picture to picture */
static struct seen { u32 key[SLOTS]; u16 bob[SLOTS]; } seen_bobs;

static const u32 *pair_has[2][4]; /* the lines a buffer's pair of hardware sprites holds, and how many */
static u16 pair_lines[2][4];

SMALL void flush_bobs(void) {
  u16 i;
  wait_blit();                          /* as in flush_tiles() */
  for (i = 0; i < 4; i++) pair_has[0][i] = pair_has[1][i] = 0;
  for (i = 0; i < 28; i++) strip[i] = 0;
  for (i = 0; i < NBOB; i++) bob_key[i] = 0;
  for (i = 0; i < NHARD; i++) hard_key[i] = 0;
  for (i = 0; i < SLOTS; i++) seen_bobs.key[i] = 0;
  bob_pool = bob_start;
}

static void bob_room(u32 n) { if (bob_pool + n > (u8 *)BOB_POOL_END) flush_bobs(); }

/* a bob's colour as a 2x2 mix of two pens (one | other << 4, from 0), or 0xff. Only pens that are close:
 * the pattern has to stay soft. Two of nearly one hue may be further apart in lightness, a grey and
 * black: those blend better, and an enemy of one hue has no other shading. And only where their mean
 * is clearly nearer than any pen is. tools/palettes.py's bob_pens() is the same */
#define MIX_L 30
#define MIX_HUE 36
#define MIX_L_SAME 46
#define MIX_HUE_SAME 14
static SMALL u8 soft_mix(u16 c) {
  const s16 *pa, *pb;
  s16 l, m, y;
  u16 d0, best, i, j, n = pens_bob[6] == pens_bob[0] ? 6 : 7; /* skip duplicated scenery slot */
  u8 r = 0xff;
  nearest(c, pens_bob, 7);
  l = near_l; m = near_m; y = near_y; best = d0 = near_d;
  if (!c || !d0) return r;
  for (i = 0, pa = near_at; i < n; i++, pa += 3)
    for (j = i + 1, pb = pa + 3; j < n; j++, pb += 3) {
      s16 dl = pa[0] - pb[0], cm = pa[1] - pb[1], cy = pa[2] - pb[2], d;
      u16 dm;
      if (dl < 0) dl = -dl;
      if (dl > MIX_L_SAME) continue;
      if (cm < 0) cm = -cm;
      if (cy < 0) cy = -cy;
      cm += cy;
      if ((dl > MIX_L || cm > MIX_HUE) && cm > MIX_HUE_SAME) continue;
      d = l - ((pa[0] + pb[0]) >> 1); dm = (u16)(d * d);
      d = m - ((pa[1] + pb[1]) >> 1); dm += (u16)(d * d);
      d = y - ((pa[2] + pb[2]) >> 1); dm += (u16)(d * d);
      if ((u16)(dm + dm) < d0 && dm < best) { best = dm; r = (u8)(i | j << 4); }
    }
  return r;
}

/* two pixels at once: sprites use 2 KB (even-y + odd-y for the 2x2 mixes), text uses 1 KB */
#define NSPR 9
#define NTEXT 2
static u32 *spr_pair[NSPR], *text_pair[NTEXT];
static u8 spr_tag[NSPR], spr_next;
static u8 text_tag[NTEXT], text_next;

static void all_pairs(u32 *d, const u32 *t) {
  u16 h, l;
  for (h = 0; h < 16; h++) { u32 v = t[h] << 1; for (l = 0; l < 16; l++) *d++ = v | t[l]; }
}

/* The pens of a sprite colour's 15, as soft_mix() gives them: finding them takes longer than a picture, so they
 * are kept for as long as the round's pens stay, and found ahead of time, a step at a time (see ahead()).
 * mix_at[colour] is the next step, 16 when it is done: the first is the pens by themselves, then the mix of each */
static u8 mix[16][16], mix_at[16];

static SMALL void mix_step(u16 colour) {
  const u16 *p = pal0 + colour * 16;
  u8 *m = mix[colour], h = mix_at[colour]++, v;
  if (!h) {
    flat_pens(p, pens_bob, 1, m);
    for (h = 1; h < 16; h++) m[h] |= m[h] << 4;
    return;
  }
  v = soft_mix(p[h]);
  if (v != 0xff) m[h] = v;
}

static RARE const u32 *spr_pairs(u16 colour) {
  u8 tag = (u8)(colour + 1);
  u16 i, h, l;
  const u8 *m = mix[colour];
  u32 *d, *e, ta[16], tb[16];
  for (i = 0; i < NSPR; i++) if (spr_tag[i] == tag) return spr_pair[i];
  i = spr_next;
  if (++spr_next == NSPR) spr_next = 0;
  spr_tag[i] = tag;
  d = spr_pair[i]; e = d + 256;
  while (mix_at[colour] < 16) mix_step(colour);
  ta[0] = tb[0] = 0;
  for (h = 1; h < 16; h++) {
    ta[h] = pen_tab[(m[h] & 15) + 1 + 8];  /* plane 3: the mask */
    tb[h] = pen_tab[(m[h] >> 4) + 1 + 8];
  }
  for (h = 0; h < 16; h++) {
    u32 va = ta[h] << 1, vb = tb[h] << 1;
    for (l = 0; l < 16; l++) { *d++ = va | tb[l]; *e++ = vb | ta[l]; }
  }
  return spr_pair[i];
}

static RARE const u32 *text_pairs(u16 colour) {
  u8 tag = (u8)(colour + 1);
  u16 i;
  for (i = 0; i < NTEXT; i++) if (text_tag[i] == tag) return text_pair[i];
  i = text_next;
  if (++text_next == NTEXT) text_next = 0;
  text_tag[i] = tag;
  all_pairs(text_pair[i], colours(K_TEXT, colour));
  return text_pair[i];
}

/* size: 0-3 for 8 to 64 pixels. Rows of data, planes interleaved, then the mask in the same
 * form; box is the part that isn't empty. Returns the entry's number */
typedef struct { u8 y, h, x, w; } box; /* lines, and words; w's high four bits: empty pixels at the right of its last word */
static box bob_box[NBOB + 1];

static RARE void measure(const u8 *mask, u16 size, u16 bpr, box *r) {
  u16 lines = 8 << size, first = lines, last = 0, y, x, step = MULU(bpr, 3), col[4];
  u32 a = 0, b = 0;                     /* all its lines in one: the left 32 pixels, and the rest */
  for (y = 0; y < lines; y++, mask += step) {
    u32 v, w = 0;
    if (bpr == 2) v = (u32)*(const u16 *)mask << 16;
    else { v = *(const u32 *)mask; if (bpr == 8) w = ((const u32 *)mask)[1]; }
    if (v | w) { if (first == lines) first = y; last = y; a |= v; b |= w; }
  }
  if (!(a | b)) { r->h = 0; return; }
  col[0] = a >> 16; col[1] = a; col[2] = b >> 16; col[3] = b;
  for (x = 0; !col[x]; x++) ;
  for (y = 3; !col[y]; y--) ;
  r->x = x; r->w = y + 1 - x; r->y = first; r->h = last + 1 - first;
  for (x = col[y], y = 0; !(x & 1); x >>= 1) y++;
  r->w |= y << 4;
}

static RARE u16 bob(u16 kind, u16 code, u16 size, u16 colour, u16 flip) {
  u32 key = (u32)(u16)(0x8000 | kind << 8 | size << 4 | colour) << 16 | (u16)(flip << 13 | code);
  u16 h0 = (code ^ code >> 6 ^ colour << 4 ^ flip << 7) & (NBOB - 1), h = h0, n = 0;
  while (bob_key[h] != key) {
    if (!bob_key[h]) {
      u16 tiles = 1 << size, x, y, k, bpr = size ? tiles : 2, half = MULU(24 << size, bpr), row = MULU(bpr, 24);
      u8 *d;
      if (bob_pool + 2 * (u32)half > (u8 *)BOB_POOL_END || n > NBOB - 64) { flush_bobs(); h = h0; }
      d = bob_pool;
      bob_pool += 2 * half;
      bob_key[h] = key;
      bob_ptr[h] = d;
      if (kind == K_SPR) {
        const u8 *src[64], **p = src;   /* its tiles as convert_bob() takes them */
        for (x = 0; x < tiles; x += 2)
          for (y = 0; y < tiles; y++) {
            k = flip & 1 ? tiles - 1 - x : x;
            *p++ = tile8(kind, (code + part(k, y)) & 4095);
            *p++ = size ? tile8(kind, (code + part(k ^ 1, y)) & 4095) : (const u8 *)hard_blank;
          }
        convert_bob(src, spr_pairs(colour), d, bpr, half, flip, tiles);
      } else {
        const u32 *t = colours(kind, colour);
        const u8 *s = tile8(kind, code);
        u8 *o = d, *m = d + half;
        for (y = 0; y < half; y++) ((u16 *)d)[y] = 0; /* it writes the left bytes alone */
        for (k = 0; k < 8; k++, s += 4) {
          u32 v = eight(s, t);
          o[0] = v >> 24; o[2] = v >> 16; o[4] = v >> 8;
          m[0] = m[2] = m[4] = v;
          o += 6; m += 6;
        }
      }
      measure(d + half, size, bpr, &bob_box[h]);
      bob_ptr[h] = d + MULU(bob_box[h].y, row >> 3) + bob_box[h].x * 2; /* from the first line and word with something in them */
      return h;
    }
    h = (h + 1) & (NBOB - 1);
    n++;
  }
  return h;
}

/* draws an image, 1 << sh bytes wide and with the mask half bytes further on, with its corner
 * at arcade screen position (x, y). The last word's right `spare` pixels are empty in every line: shifted by no
 * more than that, nothing leaves the word, and the blit needs no word after it */
static NOINLINE void draw_image(const u8 *src, u16 sh, u16 half, u16 words, u16 h, s16 x, s16 y, u16 spare) {
  HW;
  u16 bpr = 1 << sh, rows, off, shift, lwm = 0xffff, n;
  s16 c, first = (s16)(fg.x >> 4) - 1, top = FIRST + curtain, bottom = y + h;
  u8 *to = fg.buf[back];
  rect *r;
  if (x <= -(s16)(words << 4) || x >= 256 || y >= FIRST + LINES || bottom <= top) return;
  if (y < top) { n = top - y; src += (u32)(u16)(n + n + n) << sh; h -= n; y = top; }
  if (bottom > FIRST + LINES) h = FIRST + LINES - y;
  rows = h * 3;
  x += (u16)fg.x & 15;
  c = first + 1 + (x >> 4);
  shift = x << 12;
  if ((x & 15) > spare) { words++; lwm = 0; }
  if (c < first) { n = first - c; src += n * 2; words -= n; c = first; }
  /* the last word is out of sight, but what is shifted out of it would come in at the left */
  if (c + (s16)words > first + 19) { words = first + 19 - c; lwm = 0; }
  off = line_off[(y + fg.y - FIRST) & 255] + ring_x + ((c - first) << 1);
  if (off >= RING) off -= RING;
  if (ndirty[back] >= 320) return;
  r = RECT(BACK(dirty), ndirty[back]++);
  r->off = off; r->words = words; r->rows = rows;
  n = rows;
  if (off > RING - 192 * ROW) { u16 left = rows_left(off); if (n > left) n = left; }
  for (;;) {
    u8 *d = to + off;
    u16 to_mod = ROW - words * 2, mod = bpr - words * 2;
    wait_blit();
    HR(0x40) = shift | 0x0fca;
    HR(0x42) = shift;
    HP(0x44) = 0xffff0000UL | lwm;
    HR(0x60) = to_mod;
    HR(0x62) = mod;
    HR(0x64) = mod;
    HR(0x66) = to_mod;
    HP(0x48) = (u32)d;
    HP(0x4c) = (u32)src;
    HP(0x50) = (u32)(src + half);
    HP(0x54) = (u32)d;
    HR(0x58) = n << 6 | words;
    if (n == rows) break;
    rows -= n;
    src += n << sh;
    off = off + n * ROW - RING;
    n = rows;
  }
}

static RARE void draw_bob(u16 which, u16 size, s16 x, s16 y) {
  const box *z = &bob_box[which];
  u16 sh = size ? size : 1;
  if (z->h) draw_image(bob_ptr[which], sh, (u16)(24 << size) << sh, z->w & 15, z->h, x + (z->x << 4), y + z->y, z->w >> 4);
}

/* ---- the sprites ---- */

#define SPR_WORDS (2 * (2 + 64 * 2 + 2)) /* a pair's two sprites */
static u16 pairs;


/* converted strips, 16 pixels wide: both sprites' lines after each other */
static const u32 *hard_strip(u16 code, u16 size, u16 flip, u16 strip) {
  u32 key = 0x80000000UL | (u32)size << 20 | strip << 15 | flip << 13 | code;
  u16 h0 = (code ^ code >> 6 ^ flip << 4 ^ strip << 5) & (NHARD - 1), h = h0, n, tiles = 1 << size, ty, lines = 8 << size;
  const u8 *src[16], **p = src;
  u16 *a;
  for (n = 0; hard_key[h] != key; n++) {
    if (!hard_key[h]) goto make;
    if (n > 20) { flush_bobs(); h = h0; break; }
    h = (h + 1) & (NHARD - 1);
  }
  if (hard_key[h]) return hard_ptr[h];
make:
  if (bob_pool + lines * 8 > (u8 *)BOB_POOL_END) { flush_bobs(); h = h0; }
  a = (u16 *)bob_pool;
  bob_pool += lines * 8;
  hard_key[h] = key;
  hard_ptr[h] = (u32 *)a;
  for (ty = 0; ty < tiles; ty++) {
    u16 tx = strip * 2, ry = flip & 2 ? tiles - 1 - ty : ty;
    *p++ = tile8(K_SPR, (code + part(flip & 1 ? tiles - 1 - tx : tx, ry)) & 4095);
    *p++ = size ? tile8(K_SPR, (code + part(flip & 1 ? tiles - 2 - tx : tx + 1, ry)) & 4095) : (const u8 *)hard_blank;
  }
  convert_strip(src, hard_pairs, a, tiles, flip);
  return hard_ptr[h];
}

/* a sprite in Rygar's colours: strips as attached hardware sprites */
static NOINLINE void hard_sprite(u16 code, u16 size, u16 flip, s16 x, s16 y) {
  u16 strips = size > 1 ? 2 : 1, s, h = 8 << size, lines = h, skip = 0;
  if (x <= -(s16)h || x >= 256 || y >= FIRST + LINES || y + (s16)h <= FIRST + curtain) return;
  if (y < FIRST + curtain) { skip = FIRST + curtain - y; lines -= skip; y = FIRST + curtain; }     /* not over the HUD */
  if (y + lines > FIRST + LINES) lines = FIRST + LINES - y;
  for (s = 0; s < strips; s++) {
    u32 *a = (u32 *)(spr_data[back] + MULU(pairs, SPR_WORDS)), *b = a + SPR_WORDS / 4;
    const u32 *p = hard_strip(code, size, flip, s);
    u16 hx = 0xa0 + x + s * 16, v = y - FIRST + PF_TOP, e = v + lines;
    u32 ctl = (u32)(u16)(v << 8 | (hx >> 1 & 255)) << 16 | (u16)(e << 8) | (v >> 8 & 1) << 2 | (e >> 8 & 1) << 1 | (hx & 1);
    *a++ = ctl;
    *b++ = ctl | 0x80;
    p += skip;
    if (BACK(pair_has)[pairs] != p || BACK(pair_lines)[pairs] != lines) { /* often the same as two pictures ago */
      BACK(pair_has)[pairs] = p; BACK(pair_lines)[pairs] = lines;
      copy_longs(a, p, lines);
      copy_longs(b, p + h, lines);
      a[lines] = 0; b[lines] = 0;
    }
    pairs++;
  }
}

/* what blit_sprites() in start.s goes by: it draws the usual ones, whole and with an image that
 * the last picture had too, and leaves the rest to slow_sprite() */
struct quick {
  struct seen *seen; u8 **ptr; const box *boxes; const u16 *lines; u8 *to;
  s16 top; u16 fine, down, ring, half[4], bytes[4];
  rect *rects; u16 *nrects; s16 bottom;
};
#if !defined(__VBCC__) && defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
_Static_assert(__builtin_offsetof(struct seen, bob) == 512, "start.s seen.bob offset");
_Static_assert(__builtin_offsetof(struct quick, top) == 20, "start.s quick.top offset");
_Static_assert(__builtin_offsetof(struct quick, half) == 28, "start.s quick.half offset");
_Static_assert(__builtin_offsetof(struct quick, rects) == 44, "start.s quick.rects offset");
_Static_assert(__builtin_offsetof(struct quick, bottom) == 52, "start.s quick.bottom offset");
#endif
extern void blit_sprites(const struct quick *q, const u8 **list, u32 n);
static u16 hard[4], nhard;

/* finds the bob of an entry that changed; 0 if it is out of sight */
u16 find_bob(const u8 *s) {
  u16 i = (s - SPRITE_RAM) >> 3, k, size = s[2] & 3, code;
  if (SPR_Y(s) >= FIRST + LINES) return 0;
  code = SPR_CODE(s, size);
  for (k = 0; k < nhard && hard[k] != i; k++) ;
  k = k < nhard ? NBOB : bob(K_SPR, code, size, s[3] & 15, s[0] & 3);
  seen_bobs.key[i] = *(const u32 *)s;
  seen_bobs.bob[i] = k * 4;
  return 1;
}
/* one with a known bob that isn't all in sight, or runs over the end of the ring */
void slow_sprite(const u8 *s) {
  draw_bob(seen_bobs.bob[(s - SPRITE_RAM) >> 3] >> 2, s[2] & 3, SPR_X(s), SPR_Y(s));
}

static NOINLINE void sprites(void) {
  static const u8 *list[SLOTS];
  u16 load = 0, i, k, n;
  const u8 *s;
  while (nhard) seen_bobs.key[hard[--nhard]] = 0;
  pairs = 0;
  /* the body first, then the shield: entries 56, 50, 49, 48 */
  if (!text_hides) for (i = 0; i < 4; i++) {
    static const u8 order[4] = {56, 50, 49, 48};
    s = SPRITE_RAM + order[i] * 8;
    if ((s[0] & 4) && !(s[3] & 15) && (s[2] & 3) < 3 && s[4] < 224 && !(s[3] & 0x20)) {
      k = (s[2] & 3) == 2 ? 2 : 1;
      if (load + k <= 4) { load += k; hard[nhard++] = order[i]; }
    }
  }
  for (i = 0; i < nhard; i++) {
    u16 size;
    s = SPRITE_RAM + hard[i] * 8;
    size = s[2] & 3;
    seen_bobs.key[hard[i]] = *(const u32 *)s; /* nothing for the blitter: the box after the last one is empty */
    seen_bobs.bob[hard[i]] = NBOB * 4;
    hard_sprite(SPR_CODE(s, size), size, s[0] & 3, SPR_X(s), s[4]);
  }
  if (sun_left) sun_plane();
  while (pairs < 4) {
    u16 *a = spr_data[back] + MULU(pairs, SPR_WORDS);
    a[0] = a[1] = a[SPR_WORDS / 2] = a[SPR_WORDS / 2 + 1] = 0;
    pairs++;
  }
  {
    struct quick q = {&seen_bobs, bob_ptr, bob_box, line_off, fg.buf[back],
                      FIRST + curtain, (u16)fg.x & 15, fg.y - FIRST, ring_x + 2, {48, 96, 384, 1536}, {2, 2, 4, 8},
                      BACK(dirty), &ndirty[back], FIRST + LINES};
    n = sprite_list(SPRITE_RAM + SLOTS * 8, SLOTS, list);
    while (sun_left) sun_plane();
    blit_sprites(&q, list, n);
  }
}

/* ---- text: the HUD's strips are a bitmap of their own, the rest is drawn like bobs ---- */

static u32 hud_dirty_mem[5][8], hud_list_mem[27][2]; /* long, to be at even addresses */
#define hud_dirty ((u8 (*)[32])hud_dirty_mem)
#define hud_list ((u8 (*)[8])hud_list_mem)

/* arcade text row -> row of the HUD bitmap, or -1 */
static s16 hud_row(u16 r) { return r >= 2 && r < 5 ? r - 2 : r == 28 || r == 29 ? r - 25 : -1; }

static u8 hud_cover[5][32];      /* how many of the sprites touch a cell */

static SMALL void mark_hud(const u8 *s, s16 more) {
  s16 x0, x1, y, y1, x, r;
  if (!(s[0] & 4)) return;
  x0 = SPR_X(s); x1 = x0 + (8 << (s[2] & 3)) - 1;
  y = SPR_Y(s); y1 = y + (8 << (s[2] & 3)) - 1;
  /* one that reaches into the playfield ends at its edge: drawing the rest here, a pixel at a time, costs a third
   * of a picture. Only those that are in the HUD's rows altogether are drawn into it */
  if (y < FIRST + LINES && y1 >= FIRST) return;
  for (y >>= 3, y1 >>= 3; y <= y1; y++) {
    r = hud_row(y);
    if (r >= 0) for (x = x0 >> 3; x <= x1 >> 3; x++) if (x >= 0 && x < 32) { hud_dirty[r][x] = 1; hud_cover[r][x] += more; }
  }
}

/* characters of the HUD as they are drawn, 32 bytes each: the clock changes in every picture */
#define GLYPHS 64
static u8 *glyphs;
static u16 glyph_key[GLYPHS];    /* code and colour, and bit 15 */

static NOINLINE void draw_hud_cell(u16 r, u16 c) {
#ifdef SHOW_RATE
  if (r < 3) return;
#endif
  u16 row = r < 3 ? r + 2 : r + 25, i = row * 32 + c, y, x, k;
  u8 at = TEXT_RAM[i + 0x400], *d = hud + r * 8 * 128 + c;
  u16 code = TEXT_RAM[i] | (at & 3) << 8;
  const u8 *s = GFX_CHAR + (u32)code * 32;
  const u32 *t;
  u32 px[8][8];
  if (!hud_cover[r][c]) {
    u16 h = code & (GLYPHS - 1), key = 0x8000 | (at >> 4) << 10 | code;
    const u8 *g = glyphs + h * 32;
    if (glyph_key[h] != key) {
      u32 *to = (u32 *)g;
      glyph_key[h] = key;
      t = colours(K_HUD, at >> 4);
      for (y = 8; y; y--, s += 4) *to++ = eight(s, t);
    }
    for (y = 8; y; y--, d += 128) { d[0] = *g++; d[32] = *g++; d[64] = *g++; d[96] = *g++; }
    return;
  }
  t = colours(K_HUD, at >> 4);
  {
    u32 *to = px[0];
    for (y = 32; y; y--) {
      u16 b = *s++, h = b >> 4;
      u32 v = t[h];
      if (h) v |= 0x80;
      *to++ = v;
      b &= 15;
      v = t[b];
      if (b) v |= 0x80;
      *to++ = v;
    }
  }
  for (k = 0; k < 27; k++) { /* sprites under or over it: the first one wins */
    const u8 *q = hud_list[26 - k];
    u16 size = q[2] & 3, h = 8 << size;
    s16 dx = c * 8 - SPR_X(q), dy = row * 8 - SPR_Y(q), x0, x1, y1;
    const u32 *own;
    if (!(q[0] & 4) || dx <= -8 || dy <= -8 || dx >= (s16)h || dy >= (s16)h) continue;
    y1 = SPR_Y(q);
    if (y1 < FIRST + LINES && y1 + (s16)h > FIRST) continue; /* as in mark_hud() */
    code = SPR_CODE(q, size);
    own = colours(K_HUDSPR, q[3] & 15);
    x0 = dx < 0 ? -dx : 0; x1 = (s16)h - dx < 8 ? (s16)h - dx : 8;
    y1 = (s16)h - dy < 8 ? (s16)h - dy : 8;
    for (y = dy < 0 ? -dy : 0; y < y1; y++) {
      u16 v = dy + y, u = dx + x0, last = 0xffff;
      u32 *to = &px[y][x0];
      const u8 *line = 0;
      if (q[0] & 2) v = h - 1 - v;
      if (q[0] & 1) u = h - 1 - u;
      for (x = x0; x < x1; x++, to++) {
        u8 b;
        if (u >> 3 != last) { last = u >> 3; line = tile8(K_SPR, (code + part(last, v >> 3)) & 4095) + (v & 7) * 4; }
        b = line[(u & 7) >> 1];
        b = u & 1 ? b & 15 : b >> 4;
        if (b && (q[3] < 0x40 || !(*to & 0x80))) *to = own[b] | (*to & 0x80);
        if (q[0] & 1) u--; else u++;
      }
    }
  }
  t = px[0];
  for (y = 8; y; y--) {
    u32 v = 0;
    for (x = 8; x; x--) { v += v; v |= *t++ & 0x7fffff7fUL; }
    d[0] = v >> 24; d[32] = v >> 16; d[64] = v >> 8; d[96] = v;
    d += 128;
  }
}

/* Screens with much text and nothing else over the foreground keep it in both buffers and
 * only draw the characters that change: still is set, and pend marks them per buffer. */
static u8 still;
static u32 pend[2][28], pend_rows[2];

static void pend_cell(u16 i) {
  u16 c = i & 31, r;
  if (!c || c == 31) return;
  r = i >> 5;
  pend[0][r] |= 1UL << c; pend_rows[0] |= 1UL << r;
  pend[1][r] |= 1UL << c; pend_rows[1] |= 1UL << r;
}

static u32 strip_cells[28], strip_new[28]; /* a bit for each cell with something in it, and to be converted */
static u32 strip_rows;           /* those that may have any */

/* cell i changed: the list of those with something in them follows */
static SMALL void follow_cell(u16 i) {
  u16 k, blank = CHAR_BLANK(TEXT_RAM[i] | (TEXT_RAM[i + 0x400] & 3) << 8);
  if (!(i & 31) || (i & 31) == 31) return;
  strip_new[i >> 5] |= 1UL << (i & 31);
  if (blank) strip_cells[i >> 5] &= ~(1UL << (i & 31));
  else { strip_cells[i >> 5] |= 1UL << (i & 31); strip_rows |= 1UL << (i >> 5); }
  { const u16 *q = overlay; for (k = 0; k < noverlay && *q++ != i; k++) ; }
  if (blank) {
    if (k < noverlay) overlay[k] = overlay[--noverlay];
  } else if (k == noverlay) overlay[noverlay++] = i;
}

/* A round begins and ends with a curtain, rows of a black character from the top. The copper
 * draws that */
static void find_curtain(void) {
  const u32 *t = (const u32 *)(TEXT_RAM + 5 * 32);
  u16 r, k;
  for (r = 0; r < LINES / 8; r++, t += 8) {
    for (k = 0; k < 8 && t[k] == 0x01010101 && !t[k + 256]; k++) ;
    if (k < 8) break;
  }
  curtain = r * 8;
  text_hides = r == LINES / 8;
  t = (const u32 *)(TEXT_RAM + 28 * 32);
  for (foot = LINES; foot > curtain; foot -= 8) {
    t -= 8;
    for (k = 0; k < 8 && t[k] == 0x01010101 && !t[k + 256]; k++) ;
    if (k < 8) break;
  }
}

/* marks what changed in the text memory */
static void scan_text(u16 all) {
  u16 *const changed = changed_text;
  u16 k, n = diff_map(TEXT_RAM, (u8 *)text_shadow, changed, 1024, all);
  for (k = 0; k < n; k++) {
    u16 at = changed[k] & 1023, row = at >> 5;
    s16 h = hud_row(row);
    if (h >= 0) hud_dirty[h][at & 31] = hud_dirty[h][(at & 31) + 1] = 1;
    else if (row >= 5 && row < 28) {
      if (n > 12) overlay_rows |= 1UL << row;
      else follow_cell(at), follow_cell(at | 1);
      if (still) pend_cell(at), pend_cell(at | 1);
    }
  }
}

static SMALL void draw_char(u16 i) {
  u16 code = TEXT_RAM[i] | (TEXT_RAM[i + 0x400] & 3) << 8;
  if (!CHAR_BLANK(code)) draw_bob(bob(K_TEXT, code, 0, TEXT_RAM[i + 0x400] >> 4, 0), 0, (i & 31) << 3, i >> 5 << 3);
}

/* Text over moving scenery: each row is kept as one image, 32 bytes wide */
#define STRIP (32 * 24)
static void draw_strips(void) {
  u16 r, c, k, end = 5 + (foot >> 3);
  u32 rows;
  r = 5 + (curtain >> 3);
  for (rows = strip_rows >> r; rows && r < end; r++, rows >>= 1) if (rows & 1) {
    u32 cells = strip_cells[r], todo = strip_new[r];
    u8 *m;
    if (!cells) { strip_rows &= ~(1UL << r); continue; }
    if (!strip[r]) {
      bob_room(2 * STRIP);
      strip[r] = bob_pool;
      bob_pool += 2 * STRIP;
      { u32 *q = (u32 *)strip[r]; for (k = 2 * STRIP / 32; k; k--, q += 8) q[0] = q[1] = q[2] = q[3] = q[4] = q[5] = q[6] = q[7] = 0; }
      todo = cells;
    }
    m = strip[r];
    if (todo) wait_blit();
    strip_new[r] = 0;
    for (c = 0; todo; c++, todo >>= 1) if (todo & 1) {
      u16 i = r << 5 | c;
      if (cells >> c & 1) convert(tile8(K_TEXT, TEXT_RAM[i] | (TEXT_RAM[i + 0x400] & 3) << 8), text_pairs(TEXT_RAM[i + 0x400] >> 4), m + c, 32, STRIP);
      else { u8 *q = m + c; for (k = 2 * STRIP / 32; k; k--, q += 32) *q = 0; }
    }
    for (c = 0; cells; c++, cells >>= 2) if (cells & 3) {
      u16 n = 0;                        /* words up to a gap of two */
      do { n++; cells >>= 2; } while (cells & 15);
      draw_image(m + c * 2, 5, STRIP, n, 8, c << 4, r << 3, 0);
      c += n;
    }
  }
}

/* A character of a still screen straight into the buffer, over what the clean one has there:
 * the title's logo glows, which is some 250 of them again and again. 0 if it doesn't fit */
static SMALL u16 put_char(u16 i) {
  u8 cell[48], *m = cell + 24, *c = cell, *d;
  const u8 *s;
  u16 code = TEXT_RAM[i] | (TEXT_RAM[i + 0x400] & 3) << 8, k, x = ((i & 31) << 3) + ((u16)fg.x & 15), off;
  if (x & 7) return 0;
  off = line_off[((i >> 5 << 3) + fg.y - FIRST) & 255] + ring_x + 2 + (x >> 3);
  if (off >= RING) off -= RING;
  if (off > RING - 24 * ROW - 2) return 0;
  d = fg.buf[back] + off;
  s = fg.buf[2] + off;
  if (CHAR_BLANK(code) || text_hides)
    for (k = 24; k; k--, d += ROW, s += ROW) *d = *s;
  else {
    convert(tile8(K_TEXT, code), text_pairs(TEXT_RAM[i + 0x400] >> 4), cell, 1, 24);
    for (k = 24; k; k--, d += ROW, s += ROW) *d = *c++ | (*s & ~*m++);
  }
  return 1;
}

static SMALL void flush_pending(const u16 *p, u16 part) {
  rect *r = BACK(dirty);
  u16 k;
  for (k = 0; k < part; k++, r++) {   /* take the old ones off */
    u16 x = ((p[k] & 31) << 3) + ((u16)fg.x & 15), off;
    off = line_off[((p[k] >> 5 << 3) + fg.y - FIRST) & 255] + ring_x + 2 + (x >> 4 << 1);
    if (off >= RING) off -= RING;
    r->off = off; r->words = (x & 15) > 8 ? 2 : 1; r->rows = 24;
  }
  ndirty[back] = part;
  restore_all();
  if (!text_hides) for (k = 0; k < part; k++) draw_char(p[k]);
  ndirty[back] = 0;
}

static SMALL void draw_pending(void) {
  u32 rows = pend_rows[back], *pm = BACK(pend);
  u16 list[64], n = 0, r, c;
  if (!rows) return;
  wait_blit();
  pend_rows[back] = 0;
  for (r = 5; r < 28 && rows >> r; r++) if (rows >> r & 1) {
    u32 m = pm[r];
    pm[r] = 0;
    for (c = 1; c < 31 && m >> c; c++) if (m >> c & 1) {
      u16 i = r << 5 | c;
      if (put_char(i)) continue;
      list[n++] = i;
      if (n == 64) { flush_pending(list, n); n = 0; }
    }
  }
  if (n) flush_pending(list, n);
}

static void text(u16 redraw) {
  static u8 hud_init;
  u16 n, i, r, c;
  if (redraw || phase & 1) scan_text(redraw || !(phase & 6));
  if (!hud_init) { hud_init = 1; for (r = 0; r < 5; r++) for (c = 0; c < 32; c++) hud_dirty[r][c] = 1; }
  if (redraw || !(phase & 1)) for (i = 0; i < 27; i++) {
    const u32 *s = (const u32 *)(SPRITE_RAM + (i < 26 ? i : 57) * 8);
    u32 *o = (u32 *)hud_list[i];
    if (s[0] != o[0] || s[1] != o[1]) {
      mark_hud(hud_list[i], -1);
      o[0] = s[0]; o[1] = s[1];
      mark_hud(hud_list[i], 1);
    }
  }
  for (r = 0, n = 0; r < 5; r++) {
    const u32 *q = (const u32 *)hud_dirty[r];
    if (!(q[0] | q[1] | q[2] | q[3] | q[4] | q[5] | q[6] | q[7])) continue;
    for (c = 0; c < 32; c++)
      if (hud_dirty[r][c] && (redraw || n < 6)) { hud_dirty[r][c] = 0; draw_hud_cell(r, c); n++; }
  }
  /* its first and last column only hold black bars over the edges: the window is narrower */
  if (overlay_rows) {
    {
      const u16 *q = overlay;
      u16 *o = overlay, last = 0, drop = overlay_rows & 1;
      for (i = noverlay; i; i--) {
        u16 at = *q++;
        if (at >> 5 != last) { last = at >> 5; drop = overlay_rows >> last & 1; }
        if (!drop) *o++ = at;
      }
      n = o - overlay;
    }
    noverlay = n;
    for (r = 5; r < 28; r++) if (overlay_rows >> r & 1) {
      u32 cells = 0;
      for (c = 1, i = r << 5 | 1; c < 31; c++, i++)
        if (!CHAR_BLANK(TEXT_RAM[i] | (TEXT_RAM[i + 0x400] & 3) << 8)) { overlay[noverlay++] = i; cells |= 1UL << c; }
      strip_cells[r] = cells;
      if (cells) strip_rows |= 1UL << r;
      strip_new[r] = 0xffffffff;
    }
    overlay_rows = 0;
  }
  if (still) draw_pending();
  else if (!text_hides && noverlay) draw_strips();
}

static SMALL u16 any_bobs(void) {
  const u8 *s = SPRITE_RAM;
  u16 i;
  for (i = SLOTS; i; i--, s += 8)
    if (s[0] & 4) {
      s16 y = SPR_Y(s);
      if (y < FIRST + LINES && y + (8 << (s[2] & 3)) > FIRST) return 1;
    }
  return 0;
}

/* both buffers become like the clean one: the hidden one now, the other once it is off the screen */
static SMALL void clean_buffers(void) {
  u16 r;
  whole[back] = whole[back ^ 1] = 1;
  pend_rows[0] = pend_rows[1] = 0;
  for (r = 5; r < 28; r++) pend[0][r] = pend[1][r] = 0;
  restore_all();
}

static SMALL void choose_still(u16 moved) {
  u16 k, want = fade_in != HIDDEN && noverlay >= 20 && !(*Z80(0xc029) & 1) && !moved && !any_bobs();
  if (want == still) return;
  still = want;
  clean_buffers();
  if (want) for (k = 0; k < noverlay; k++) pend_cell(overlay[k]);
}

/* the game fades some of the text's colours */
static SMALL void follow_text_palette(void) {
  const u16 *p = (const u16 *)PALETTE_RAM + 0x110;
  u16 c, i, k, any = 0;           /* a bit for each colour */
  for (c = 17; c < 23; c++) {
    u16 *q = pal0 + c * 16;
    for (i = 0; i < 16; i++) {
      u16 v = *p++;
      v = (v << 4 & 0xff0) | (v >> 8 & 15);
      if (v != q[i]) { q[i] = v; tab_ok[K_TEXT][c & 15] = 0; for (k = 0; k < NTEXT; k++) if (text_tag[k] == (u8)((c & 15) + 1)) text_tag[k] = 0; any |= 1 << (c & 15); }
    }
  }
  if (!any) return;
  flush_bobs();
  if (still) for (k = 0; k < noverlay; k++) if (any >> (TEXT_RAM[overlay[k] + 0x400] >> 4) & 1) pend_cell(overlay[k]);
}

/* ---- the copper lists: a fixed head for the HUD's top, the playfields, and a tail
 * common to both for the bottom ---- */

static u16 *cop_on[2];           /* where the lists switch the playfields on */
static u16 *cop_colours[2], *cop_field[2], *cop_tail;
#define MOVE(r, v) (*c++ = (r), *c++ = (v))
#define MOVEL(r, v) (*(u32 *)c = (u32)(r) << 16 | (u16)(v), c += 2)

static u16 *wait_line(u16 *c, u16 l) {
  *c++ = l << 8 | 1; *c++ = 0xff00;
  return c;
}

static u16 *hud_planes(u16 *c, const u8 *p) {
  u16 i;
  MOVE(0x108, 128 - 32); MOVE(0x10a, 128 - 32); MOVE(0x102, 0);
  MOVE(0x92, 0x48); MOVE(0x94, 0xc0);
  MOVE(0x8e, TOP << 8 | 0xa1); MOVE(0x90, ((PF_BOT + 18) & 255) << 8 | 0xa1);
  for (i = 0; i < 4; i++, p += 32) { MOVE(0xe0 + i * 4, (u32)p >> 16); MOVE(0xe2 + i * 4, (u32)p); }
  return c;
}

static SMALL u16 *fixed_copper(u16 *list) {
  u16 b, i, *c;
  cop_tail = c = list;
  MOVE(0x100, 0x0200);
  for (i = 0; i < 16; i++) MOVE(0x180 + i * 2, HUD_PENS[i]);
  c = hud_planes(c, hud + 24 * 128);
#if PF_BOT + 2 >= 256
  *c++ = 0xffdf; *c++ = 0xfffe;
#endif
  c = wait_line(c, PF_BOT + 2);
  MOVE(0x100, 0x4200);
#if PF_BOT + 2 < 256
  *c++ = 0xffdf; *c++ = 0xfffe;
#endif
  c = wait_line(c, PF_BOT + 18);
  MOVE(0x100, 0x0200);
  *c++ = 0xffff; *c++ = 0xfffe;
  for (b = 0; b < 2; b++) {
    copper[b] = c;
    for (i = 0; i < 8; i++) {
      u32 p = (u32)(spr_data[b] + MULU(i, SPR_WORDS / 2));
      MOVE(0x120 + i * 4, p >> 16); MOVE(0x122 + i * 4, p);
    }
    for (i = 0; i < 16; i++) MOVE(0x180 + i * 2, HUD_PENS[i]);
    cop_colours[b] = c + 1;
    for (i = 1; i < 16; i++) MOVE(0x1a0 + i * 2, 0);
    MOVE(0x84, (u32)cop_tail >> 16); MOVE(0x86, (u32)cop_tail);
    c = hud_planes(c, hud);
    c = wait_line(c, TOP);
    MOVE(0x100, 0x4200);
    c = wait_line(c, PF_TOP - 2);
    MOVE(0x100, 0x0200);
    MOVE(0x8e, TOP << 8 | (0xa1 + 4)); MOVE(0x90, ((PF_BOT + 18) & 255) << 8 | (0xa1 - 4));
    MOVE(0x108, LINE - 34); MOVE(0x10a, LINE - 34);
    MOVE(0x92, 0x40); MOVE(0x94, 0xc0);
    cop_field[b] = c;
    c += 2 * 400;
  }
  return c;
}

/* the plane pointers of playfield i, 0 or 1 */
static u16 *planes(u16 *c, u16 i, u32 p) {
  u16 reg = 0xe0 + i * 4, n;
  for (n = 0; n < 3; n++) {
    MOVE(reg, high(p)); MOVE(reg + 2, p);
    p += ROW; reg += 8;
  }
  return c;
}

/* the first line whose bytes start after the ring's end */
static u16 ring_line(u16 off) { return DIVU(RING - off + LINE - 1, LINE); }

static u16 *colour_moves(u16 *c, const u32 *m, u16 n, u16 level) {
  u32 *d = (u32 *)c;
  if (!level) do *d++ = *m++ & 0xffff0000UL; while (--n);
  else if (level < 16) do {
    u32 v = *m++;
    u16 r = v & 0xf00, g = v & 0xf0, b = v & 15;
    r = (u16)(r * level) >> 4 & 0xf00; g = (u16)(g * level) >> 4 & 0xf0; b = (u16)(b * level) >> 4;
    *d++ = (v & 0xffff0000UL) | r | g | b;
  } while (--n);
  else do *d++ = *m++; while (--n);
  return (u16 *)d;
}

/* where a list has plane pointers: these change with every picture, the rest seldom */
typedef struct { u16 *c, y, kind; } place;
enum { FG_WRAP, BG_WRAP, SUN_WRAP, SUN_END };
static place places[2][4];
static u16 nplaces[2];
typedef struct { u16 fg_y, bg_y, end[2], sun_end, hides, foot, level; s16 set; } shape;
static shape shapes[2];

static void copper_list(void) {
  u16 i, y, off[2], scroll[2], next, band, fg_band, row, fg_row, *c;
  u32 at[2] = {0, 0};
  shape now, *old = back ? &shapes[1] : &shapes[0];
  place *p = places[back];
  c = cop_colours[back];
  { const u16 *q = (const u16 *)PALETTE_RAM + 1; /* xB RG, and we need RGB */
    for (i = 15; i; i--) { u16 v = *q++; *c = (v << 4 & 0xff0) | (v >> 8 & 15); c += 2; } }
  now.sun_end = 0;
  c = cop_field[back];
  for (i = 0; i < 2; i++) {
    const layer *l = i ? &bg : &fg;
    u16 fine = l->x & 15;
    s16 col = (s16)(l->x >> 4) - !fine;
    scroll[i] = -fine & 15;
    off[i] = wrap((u32)line_off[l->y & 255] + col * 2);
    now.end[i] = ring_line(off[i]);
    at[i] = (u32)l->buf[i ? 0 : back] + off[i];
    if (i && sun_on) {
      off[1] = MODU(col * 2 + SUN_RING, SUN_RING);
      now.sun_end = lines_left(off[1], SUN_RING);
      c = planes(c, 1, (u32)sun_buf[back] + off[1]);
    } else c = planes(c, i, at[i]);
  }
  MOVE(0x102, scroll[1] << 4 | scroll[0]);
  now.fg_y = fg.y; now.bg_y = bg.y; now.hides = curtain; now.foot = foot; now.level = fade_in == HIDDEN ? 0 : fade_level; now.set = set;
  if (now.set != old->set || now.fg_y != old->fg_y || now.bg_y != old->bg_y || now.hides != old->hides || now.foot != old->foot || now.level != old->level
      || now.end[0] != old->end[0] || now.end[1] != old->end[1] || now.sun_end != old->sun_end) {
    u16 sun_end = now.sun_end;
    *old = now;
    band = 16 - (bg.y & 15); row = (bg.y & 255) >> 4;
    fg_band = 16 - (fg.y & 15); fg_row = (fg.y & 255) >> 4;
    for (y = 0;;) {
      if (y && y == now.end[0]) { p->c = c; p->y = y; p++->kind = FG_WRAP; c += 12; }
      if (y && y < SUN_LINES && y == sun_end) { p->c = c; p->y = y; p++->kind = SUN_WRAP; c += 12; sun_end = SUN_LINES; }
      else if (sun_end && y == SUN_LINES) { p->c = c; p->y = y; p++->kind = SUN_END; c += 12; sun_end = 0; }
      else if (y && y == now.end[1] && !sun_end) { p->c = c; p->y = y; p++->kind = BG_WRAP; c += 12; }
      if (!y || y == band || y == now.hides || y == now.foot) {
        if (y == band) { band += 16; row = (row + 1) & 15; }
        c = colour_moves(c, pen_moves[row], 8, y < now.hides || y >= now.foot ? 0 : now.level);
        /* the sky has a way of its own when the story ends */
        if (now.level < 16 && fade_story && fade_in && y >= now.hides && y < now.foot && (u16)pen_moves[row][0] == pal0[0x100])
          c[-15] = PALETTE_RAM[0x201] << 4 | (PALETTE_RAM[0x200] & 15);
      }
      if (!y || y == fg_band || y == now.hides || y == now.foot) {
        if (y == fg_band) { fg_band += 16; fg_row = (fg_row + 1) & 15; }
        /* the text over it is in the same colours: neither fades */
        c = colour_moves(c, fg_moves[0] + MULU(fg_row, 7), 7, y < now.hides || y >= now.foot ? 0 : 16);
      }
      if (!y) { c = wait_line(c, PF_TOP); MOVE(0x100, 0x6600); cop_on[back] = c - 1; }
      next = band < fg_band ? band : fg_band;
      if (now.hides > y && now.hides < next) next = now.hides;
      if (now.foot > y && now.foot < next) next = now.foot;
      if (now.end[0] > y && now.end[0] < next) next = now.end[0];
      if (sun_end) { if (sun_end < next) next = sun_end; }
      else if (now.end[1] > y && now.end[1] < next) next = now.end[1];
      y = next;
      if (y >= LINES) break;
      MOVEL((PF_TOP + y - 1) << 8 | 0xd1, 0xfffe);
    }
    c = wait_line(c, PF_BOT);
    MOVE(0x8a, 0);
    nplaces[back] = p - places[back];
    p = places[back];
  } else *cop_on[back] = 0x6600;
  for (i = nplaces[back]; i; i--, p++) {
    u32 line = line_off[p->y];
    if (p->kind == FG_WRAP) planes(p->c, 0, at[0] + line - RING);
    else if (p->kind == SUN_WRAP) planes(p->c, 1, (u32)sun_buf[back] + off[1] + line - SUN_RING);
    else planes(p->c, 1, at[1] + line - (p->y >= now.end[1] ? RING : 0));
  }
}

/* ---- */

/* the palettes that fade in: of a round, and of the story */
static const u16 fade_rows[2][4] = {{0x300, 0x210, 0x2e0, 0}, {0x370, 0x3d0, 0, 0}};
static u8 bg_changed;
static u16 fade_wait;            /* pictures to wait for the black it starts with */

static SMALL u16 fades(u16 i) {
  const u16 *r;
  for (r = fade_rows[fade_story]; *r; r++) if ((i & 0x3f0) == *r) return 1;
  return 0;
}

/* where the arcade's fade is: the brightness of its first palette, and that of the board's
 * own table, where it ends. 0 if all of them are black */
static SMALL u16 brightness(const u8 *p) {
  const u16 *r;
  u16 n = 0, i;
  for (r = fade_rows[fade_story]; *r; r++)
    for (i = 2; i < 32; i++) { u8 v = p[*r * 2 + i]; n += (v >> 4) + (v & 15); }
  return n;
}

static SMALL void follow_fade(s16 want) {
  static u8 was_game, was_story;
  const u8 *table = (const u8 *)BANKED + 0x6800, *p;
  u8 game = *Z80(0xc029) & 1 && !(*Z80(0xc02e) & 0x20); /* the demo doesn't fade in */
  u8 st = want == 29;
  u16 now, i, c;
  if (fade_in && ((!game && !st) || fade_story == game)) { /* that one is over, or was skipped */
    if (fade_in == HIDDEN) whole[0] = whole[1] = 1;
    fade_in = SHOWN;
    fade_level = 16;
    for (i = 0; i < 256; i++) pal_shadow[i] = ~pal_shadow[i]; /* all colours are to be looked at again */
  }
  i = (game && !was_game) || (st && !was_story); /* a game or story begins */
  was_game = game;
  was_story = st;
  if (!game && !st) return;
  c = fade_in;
  if (!fade_in) {
    fade_story = !game;
    fade_wait = game && i ? 100 : 0;
    if (!i && (*(const u32 *)(PALETTE_RAM + fade_rows[fade_story][0] * 2 + 4) || brightness(PALETTE_RAM))) return;
    fade_in = HIDDEN;
    whole[0] = whole[1] = 1;
    nlate = 0;
    { const u16 *r; for (r = fade_rows[fade_story]; *r; r++)
        for (i = *r; i < *r + 16; i++) pal0[i] = table[i * 2 + 1] << 4 | (table[i * 2] & 15); }
    for (i = 0; i < 16; i++) for (c = 0; c < 16; c++) tab_bg_ok[i][c] = tab_fg_ok[i][c] = 0;
    bg_changed = 1;
    c = SHOWN;                          /* stay HIDDEN for this picture so draw() switches set before showing */
  }
  i = 0x449;
  if (game) {                           /* the game's own table of what is behind it all */
    p = Z80(0x5531 + 2 * *Z80((Z80(0xc032)[0] | Z80(0xc032)[1] << 8) + 0x36));
    i = p[1] << 4 | (p[0] & 15);
  }
  if (i != pal0[0x100]) {
    pal0[0x100] = i;
    for (i = 0; i < 16; i++) for (now = 0; now < 16; now++) tab_bg_ok[i][now] = 0;
    bg_changed = 1;
  }
  now = brightness(PALETTE_RAM);
  if (fade_wait) { if (now) { fade_wait--; return; } fade_wait = 0; }
  i = brightness(table);
  fade_level = now >= i ? 16 : DIVU((u16)(now << 4), i);
  if (c == HIDDEN && now && (again > again_end || now >= i)) {
    fade_in = HELD;
    whole[0] = whole[1] = 1;
    if (fade_level > 8) fade_level = 8; /* a round's takes four frames: one picture of it */
  }
  if (c == HELD && game && now >= i) fade_in = SHOWN;
}

/* The game loads some colours when a round starts. Returns
 * bit 0 if the foreground's changed, bit 1 the background's, and marks the tables. */
static SMALL u16 follow_palette(void) {
  u16 *const changed = changed_map;     /* free until the maps are compared */
  const u8 *p = PALETTE_RAM + 0x400;
  u16 n = diff_words(p, (u8 *)pal_shadow, changed, 256, p), k, r = 0, i;
  u16 c = PALETTE_RAM[0x201] << 4 | (PALETTE_RAM[0x200] & 15);
  if (!fade_in && c != pal0[0x100]) {               /* what shows where the background is empty */
    pal0[0x100] = c;
    if (!sunny) {
      for (k = 0; k < 16; k++) for (i = 0; i < 16; i++) tab_bg_ok[k][i] = 0;
      r = 2;
    }
  }
  for (k = 0; k < n; k++) {
    u16 a = changed[k];
    c = p[a + 1] << 4 | (p[a] & 15);
    if ((fade_in && fades(0x200 + (a >> 1))) || c == pal0[0x200 + (a >> 1)]) continue;
    pal0[0x200 + (a >> 1)] = c;
    if (a < 0x200) { for (i = 0; i < 16; i++) tab_fg_ok[i][a >> 5] = 0; r |= 1; }
    else { for (i = 0; i < 16; i++) tab_bg_ok[i][(a >> 5) - 16] = 0; r |= 2; }
  }
  return r;
}

/* The layers whose colours changed, once a fade is over: new colours mean drawing it all.
 * Colours that never rest are followed now and then */
static u8 fading;
static SMALL u16 settled(u16 look) {
  static u8 pending, waited;
  u16 r;
  if (!look && !pending) return 0;
  r = follow_palette();
  pending |= r;
  if (!pending) return 0;
  if (r && ++waited < 60) { fading = 1; return 0; }
  r = pending;
  pending = waited = fading = 0;
  return r;
}

static SMALL void change_set(s16 n) {
  u16 i, k, *p;
  const u16 *own = rows;                /* the set's rows come after those of the sets before */
  const u8 *row = set_rows;
  const u16 *q = set_bob + MULU(n, 7);
  u32 *m = fg_moves[0];
  set = n;
  sunny = n == 28 || (n < 27 && (n & 3) == 3);
  sky = sky_sets >> n & 1;
  if (n == 28) for (i = 0x300; i < 0x310; i++) pal0[i] = 0; /* demo's BG palette is blacked out only as the curtain opens */
  pens_bob = p = pens;
  near_pens = 0;
  pens_fg = pens + 7;
  pens_bg = pens_fg + 16 * 7;
  for (i = 0; i < 7; i++) *p++ = *q++;
  for (i = n * 16; i; i--) if (*row++ & 0x80) own += 7;
  q = fg_last + n * 16;                 /* the foreground's rows differ in their last pen alone */
  for (k = 0; k < 16; k++) {
    for (i = 0; i < 6; i++) *p++ = pens[i];
    *p++ = *q++;
  }
  for (k = 0; k < 16; k++) {
    q = own + MULU(*row++ & 0x7f, 7);
    *p++ = 0;
    for (i = 0; i < 7; i++) *p++ = *q++;
  }
  for (i = 0; i < 16; i++) tab_ok[K_TEXT][i] = 0;
  for (i = 0; i < NSPR; i++) spr_tag[i] = 0;
  for (i = 0; i < 16; i++) mix_at[i] = 0;
  for (i = 0; i < NTEXT; i++) text_tag[i] = 0;
  for (k = 0; k < 16; k++) for (i = 0; i < 16; i++) tab_bg_ok[k][i] = tab_fg_ok[k][i] = 0;
  for (k = 0, q = pens_fg; k < 16; k++) for (i = 0; i < 7; i++) *m++ = (u32)(0x182 + i * 2) << 16 | *q++;
  for (k = 0; k < 16; k++) for (i = 0; i < 8; i++) pen_moves[k][i] = (u32)(i ? 0x190 + i * 2 : 0x180) << 16 | pens_bg[k * 8 + i];
  flush_tiles();
  flush_bobs();
}

/* is there time for more? Not in the last 100 lines before the next picture is due */
static u16 spare(void) {
  u16 gone = vblanks - flip;
  return !gone || (gone == 1 && (REG(0x04) & 1 ? 256 : 0) + (REG(0x06) >> 8) < 210);
}

/* A step of what can be done ahead of the pictures that need it: a tile of the columns that come into view next
 * or, when those are all there, such a column; then the sprites' colours. Returns if there was one */
static u16 ahead(u16 big) {
  u16 seen = converted, c;
  prepare(&fg, 1);
  prepare(&bg, 1);
  if (converted != seen || draw_ahead(&fg) || draw_ahead(&bg)) return 1;
  for (c = 0; c < 16 && mix_at[c] == 16; c++) ;
  if (c == 16 || (!big && !mix_at[c])) return 0; /* a colour's first step takes most of a frame */
  mix_step(c);
  return 1;
}

SMALL u16 empty(const u8 *layer) {
  const u32 *p = (const u32 *)layer;
  u16 n;
  for (n = 32; n; n--, p += 4) if (p[0] | p[1] | p[2] | p[3]) return 0;
  return 1;
}

/* The number of the round goes up while the last one's scenery is still there. Its colours stay
 * until the game jumps to the new scenery, which is all drawn then anyway */
static SMALL u16 new_scenery(void) {
  static u16 last;
  u16 x = SCROLL[0] | SCROLL[1] << 8;
  s16 d = x - last;
  last = x;
  return d > 100 || d < -100;
}

/* Draws the background again in new colours, two columns a picture */
static void recolour_some(void) {
  u16 n;
  if (again < bg.lo) again = bg.lo;
  if (again_end > bg.hi) again_end = bg.hi;
  for (n = 0; n < 2 && again <= again_end; n++) draw_column(&bg, again++);
}

#if BENCH > 1
static u16 sum_words(u16 sum, const u8 *base, u32 off, u16 ring, u16 n) {
  for (; n; n--, off += 2) {
    if (off >= ring) off -= ring;
    sum = (u16)(sum << 1 | sum >> 15) + *(const u16 *)(base + off);
  }
  return sum;
}
/* all that the picture just drawn shows: the columns of both playfields that are in view, the sprites, the HUD
 * and the copper list */
static void picture_sum(void) {
  u16 sum = 0, i, y, k;
  const u16 *c;
  wait_blit();                          /* the last sprite may still be on its way */
  for (i = 0; i < 2; i++) {
    const layer *l = i ? &bg : &fg;
    u16 fine = l->x & 15;
    s16 col = (s16)(l->x >> 4) - !fine;
    u32 off = wrap((u32)line_off[l->y & 255] + col * 2 + (fine ? 0 : 2));
    u16 words = fine ? 17 : 16;
    for (y = 0; y < LINES; y++, off = wrap(off + LINE))
      for (k = 0; k < 3; k++) {
        if (i && sun_on && y < SUN_LINES)
          sum = sum_words(sum, sun_buf[back], MODU(MODU(col * 2 + SUN_RING, SUN_RING) + (fine ? 0 : 2) + y * LINE + k * ROW, SUN_RING), SUN_RING, words);
        else sum = sum_words(sum, l->buf[i ? 0 : back], wrap(off + k * ROW), RING, words);
      }
  }
  sum = sum_words(sum, (const u8 *)spr_data[back], 0, 0xffff, 4 * SPR_WORDS);
  sum = sum_words(sum, hud, 0, 0xffff, 20 * 128);
  for (c = copper[back]; *c != 0x8a; c += 2) sum = (u16)(sum << 1 | sum >> 15) + c[0] + c[1];
  bench_picture = sum;
}
#endif

static void draw(void) {
  u16 jump = new_scenery();
  static s32 last_x;
  static s16 last_y;
  u8 playing = *Z80(0xc029) & 1 && set >= 0 && !text_hides;
  u16 redraw = 0, recolour;
  static u8 was_hidden, postponed;
  u8 first;
  s16 want = *Z80(0xc029) & 1 ? *Z80(0xc104) : 27;
  if (want > 27) want = 26;
  if (set != 29 && noverlay >= 60 && empty(FG_RAM)) want = 27; /* the title and the scores after a game */
  if (want == 27 && !(*Z80(0xc029) & 1) && !empty(BG_RAM) && empty(FG_RAM)) want = 29; /* the story */
  /* the demo: round 1 at sunset; switch behind the curtain as soon as its scenery begins */
  if (!want && *Z80(0xc02e) & 0x20) want = set < 0 || !empty(FG_RAM) ? 28 : 27;
  if (playing && want == set + 1 && want < 27 && !jump) want = set;
  follow_fade(want);
  recolour = settled(!(++phase & 7) || !playing);
  if (want != set && (!fading || set < 0 || fade_in == HIDDEN || want == 27)) { wait_blit(); change_set(want); redraw = 1; }
  else if (recolour) {
    flush_tiles();
    if (playing && recolour == 2) { bg.part = NO_PART; again = bg.lo; again_end = bg.hi; recolour = sun_made = 0; }
  }
  /* scenery to be drawn out of sight: first a picture of the text alone, to look at meanwhile */
  first = fade_in == HIDDEN && !was_hidden;
  if (first) postponed = 1;
  else if (postponed) { postponed = 0; redraw = 1; }
  if (redraw || recolour) again_end = again - 1;
  if (bg_changed && !redraw) {          /* the background again out of sight, a few columns at a time */
    flush_tiles();
    bg.part = NO_PART;
    again = bg.lo; again_end = bg.hi;
    if (!empty(FG_RAM)) recolour |= 1;
  }
  bg_changed = 0;
  /* drawing everything takes a while: black out the picture on the screen. After a jump only the background,
   * which has one bitmap and is drawn in it: its colours */
  unseen = jump && fade_in != HIDDEN && cop_on[back ^ 1];
  if (unseen) {
    u16 *c;
    for (c = cop_field[back ^ 1]; *c != 0x8a; c += 2)
      if ((*c & 0xfff0) == 0x190 || *c == 0x180) c[1] = 0; /* not the HUD's */
    shapes[back ^ 1].set = -2;          /* that list has to be made again */
  }
  else if (fade_in != HIDDEN && (redraw || recolour) && cop_on[back ^ 1]) *cop_on[back ^ 1] = 0x0200;
  was_hidden = fade_in == HIDDEN;
  if (!playing || fade_in) follow_text_palette();
  if (!first && !redraw) {              /* as update_layer() and text() will ask for */
    layer *l = phase & 1 ? &bg : &fg;
    start_scan(scans, l->ram, (u8 *)l->shadow, changed_map, 512);
    if (phase & 1) start_scan(scans + 1, TEXT_RAM, (u8 *)text_shadow, changed_text, 1024);
  }
  restore_all();
  late_tiles();
  wait_blit();
  LAP();
  if (!first) {
    update_layer(&fg, (SCROLL[0] | SCROLL[1] << 8) + 48, SCROLL[2], redraw | (recolour & 1));
    update_layer(&bg, (SCROLL[3] | SCROLL[4] << 8) + 48, SCROLL[5], redraw | (recolour & 2));
    if (unseen) { unseen = 0; clean_buffers(); }
    recolour_some();
  }
  if (bg_drawn) { bg_drawn = 0; wait_blit(); repeat_start(bg.buf[0], RING); }
  if (redraw || recolour) sun_made = 0;
  draw_sun();
  LAP();
  ring_x = wrap((u32)((fg.x >> 4) - 1) * 2);
  choose_still(redraw || fg_drawn || fg.x != last_x || fg.y != last_y);
  fg_drawn = 0;
  last_x = fg.x;
  last_y = fg.y;
  find_curtain();
  sprites();
  LAP();
  text(redraw);
  LAP();
  wait_blit();
  repeat_start(fg.buf[back], RING);
  if (sun_drawn) { sun_drawn = 0; repeat_start(sun_buf[back], SUN_RING); }
  copper_list();
#if BENCH > 1
  picture_sum();
#elif defined(BENCH)
  /* for tools/bench.py: a picture of the game being played, not of scenery being put up or coloured again, a fade
   * or much text */
  bench_picture = playing && !(*Z80(0xc02e) & 0x20) && !redraw && !recolour && again > again_end && !jump && !first && !fade_in && !curtain && noverlay < 20;
#endif
  if (first) { BENCH_TO(bench_draw); return; }
  draw_part(&fg, 6);
  draw_part(&bg, 4);
  LAP();
  BENCH_TO(bench_draw);
  /* more in the time that is left; when there is none only in every other picture */
  if (phase & 1 && !spare()) { prepare(&fg, 1); prepare(&bg, 1); }
  while (spare() && ahead(1)) ;
}

SMALL int main(void) {
  u8 *m = (u8 *)WORK;
  u16 i;
  const u8 *p = (const u8 *)BANKED + 0x6800;
  u32 *w;
  fade_level = 16; set = -1;            /* no variable has a value from the start: they are not on the disk */
  for (w = (u32 *)WORK; w < (u32 *)VARS; ) *w++ = 0;
  for (i = 0; i < 1024; i++, p += 2) pal0[i] = p[1] << 4 | (p[0] & 15);
  p = (const u8 *)BANKED + 0x6c00;
  for (i = 0; i < 1024; i++) ((u8 *)pal_shadow)[i] = p[i];
  for (i = 0; i < 1024; i++) {
    const u32 *c = (const u32 *)(GFX_CHAR + (u32)i * 32);
    if (!(c[0] | c[1] | c[2] | c[3] | c[4] | c[5] | c[6] | c[7])) char_blank[i >> 3] |= 1 << (i & 7);
  }
  for (i = 0; i < 256; i++) line_off[i] = i * LINE;
  for (i = 0; i < 16; i++) pen_tab[i] = spread(i);
  for (i = 0; i < 3; i++, m += RING_MEM) fg.buf[i] = m;
  bg.buf[0] = m; m += RING_MEM;
  for (i = 0; i < 2; i++) { sun_buf[i] = m; m += SUN_RING + 2 * LINE; }
  sun_image = m; m += SUN_LINES * SUN_WORDS * 6;
  sun_mask = m; m += SUN_LINES * SUN_WORDS * 2;
  shapes[0].set = shapes[1].set = -2;
  fg.nbuf = 3; bg.nbuf = 1; bg.bg = 1;
  fg.ram = FG_RAM; bg.ram = BG_RAM;
  hud = m; m += 40 * 128;
  glyphs = m; m += GLYPHS * 32;
  for (i = 0; i < 2; i++) {
    spr_data[i] = (u16 *)m; m += 4 * SPR_WORDS * 2;
  }
  m = (u8 *)fixed_copper((u16 *)m);
  pool_start = m; m += TILE_POOL + 4;   /* new_tile() writes 2 bytes too many */
  spr_pair[0] = pair_bss[0];
  spr_pair[1] = pair_bss[1];
  text_pair[0] = text_bss;
  if (text_end + 1024 <= (u8 *)BANKED) text_pair[1] = (u32 *)text_end;
  else { text_pair[1] = (u32 *)m; m += 1024; }
  for (i = 2; i < NSPR; i++) { spr_pair[i] = (u32 *)m; m += 2048; }
  hard_pairs = (u32 *)m; m += 1024;
  all_pairs(hard_pairs, pen_tab);
#ifdef BENCH
  bench_kept = bench_at = (u16 *)m; m += BENCH_KEEP * 22;
#endif
  white_at = (u32)m; m += WHITE_BYTES;
  bob_start = m;
  if (bob_start + 12 * 256 > (u8 *)BOB_POOL_END) for (;;) REG(0x180) = 0xf00;
  INPUTS[6] = 0; INPUTS[7] = 4; INPUTS[8] = 0; INPUTS[9] = 8;
  game_boot();
#ifndef BENCH
  texts();
#endif
  for (i = 0; i < SELF_TEST; i++) game_tick_c();

  REG(0x104) = 0x24; REG(0x1fc) = 0; REG(0x34) = 0xff00;
  REG(0x96) = 0x8240; /* the blitter alone at first */
  draw();
  REGP(0x80) = (u32)copper[0];
  REG(0x88) = 0;
  REG(0x96) = 0x83e0;
  audio_init();
  REG(0x9a) = 0xc020;
  back = 1;
  flip = vblanks;
  for (;;) {
    /* the game runs at 50 steps a second whatever the drawing takes */
    static u16 stepped;
    u16 now = vblanks, gone = now - stepped, due = gone; /* read once: a frame may end in between */
    if (due > 4) due = 4;
    if (due < 2) due = 2;
    stepped = now;
#ifdef BENCH
    due = 2;
    bench_inputs();
#else
    stepped = inputs(stepped, gone > 15 ? 15 : gone);
#endif
    BENCH_FROM();
    LOOP_LAP();
#ifdef TEST_ROUND
    test_round();
#endif
    while (due--) {
      no_sprites = due;
#ifndef BENCH
      pad(stepped, due);
#endif
      game_tick_c();
    }
#ifndef BENCH
    sign_title();
#endif
    BENCH_TO(bench_game);
    LOOP_LAP();
    /* until the last picture is up and the other buffer free: more of what the next ones need, while a step of
     * it still ends in this frame */
    while (vblanks == flip) if ((REG(0x04) & 1 ? 256 : 0) + (REG(0x06) >> 8) < 250) ahead(0);
    LOOP_LAP();
    BENCH_FROM();
    draw();
#ifdef BENCH
    bench_report();
#endif
#if defined(SHOW_RATE) && !defined(BENCH)
    show_times();
#endif
    while ((u16)(vblanks - flip) < 2) ;
    REGP(0x80) = (u32)copper[back];
    flip = vblanks;
    back ^= 1;
  }
}

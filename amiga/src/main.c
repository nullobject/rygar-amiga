/* Rygar for OCS: runs the translated arcade program twice per picture (25 pictures
 * a second) and draws what it leaves in the arcade's video memory.
 *
 * Display: the HUD's two strips, 16 colours, and between them 184 lines of dual
 * playfield. Playfield 1 is the foreground tilemap with the sprites and the text
 * drawn into it, playfield 2 the background, both scrolled by the hardware. Rygar
 * and his shield are hardware sprites. Colours: see tools/palettes.py. */
#include "hw.h"
#include "audio.h"

#define SELF_TEST 380 /* ticks until the arcade board's test patterns are over */
#define LINES 184    /* of the playfield */
#define FIRST 40     /* its first arcade line */
#define TOP 44       /* first raster line of the display */
#define PF_TOP 70    /* of the playfield: 24 HUD lines and 2 blank ones after TOP */
#define PF_BOT (PF_TOP + LINES)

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

typedef struct { u16 off, words, rows; } rect;

static layer fg, bg;

static u8 *pool, *pool_start, *bob_pool, *bob_start;
#define TILE_POOL 0xc000
#define BOB_POOL_END VARS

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
extern const u16 set_bob[], rows[], hud_pens[]; extern const u8 set_rows[]; /* see tools/packpal.py */
#define HUD_PENS hud_pens
/* far: beyond what a4 reaches, see link.ld */
__far static u32 tab[4][16][16];     /* per kind and colour: pixel -> plane bits, a byte each */
__far static u32 tab_bg[16][16][16];
static u8 tab_fg[16][16][16];     /* for the foreground just pens: row, colour, pixel */
static u8 tab_ok[4][16], tab_bg_ok[16][16], tab_fg_ok[16][16];
enum { K_SPR, K_TEXT, K_HUD, K_HUDSPR };

static u16 *copper[2];
static u32 fg_moves[16][7], pen_moves[16][8]; /* this round's colours, as copper moves */
static u8 *hud;
static u16 *spr_data[2];
static u16 back;                 /* the buffer being drawn */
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
#define BACK(a) (back ? (a)[1] : (a)[0]) /* without the multiplication of a[back] */
#define RECT(a, n) ((rect *)((u8 *)(a) + MULU(n, sizeof(rect))))

#if (defined(BENCH) && BENCH <= 1) || (defined(SHOW_RATE) && !defined(BENCH))
static u16 now_line(void) {
  u16 v, a, b;
  do { v = vblanks; a = *(volatile u16 *)0xdff004; b = *(volatile u16 *)0xdff006; } while (v != vblanks || a != *(volatile u16 *)0xdff004);
  return v * 313 + ((a & 1) << 8 | b >> 8);
}
#endif

#ifdef BENCH
/* For tools/bench.py: a play that is the same every time, whatever the speed: two steps a picture, keys and
 * random numbers from a formula (see read_r in start.s). The serial port gets a line for each picture: the raster
 * lines that the game and the drawing took, without the waits and the work done ahead in the time left over, and
 * those of the drawing's parts: restoring, the layers, the sprites, the text, the rest; and the count of frames.
 * With -DBENCH=2 sums of the game's memory and of what the picture shows as well, which take so long that the
 * times mean nothing */
static u16 bench_game, bench_draw, bench_laps[5], bench_nlaps, bench_picture;
#if BENCH > 1                           /* no room for both */
#define BENCH_FROM()
#define BENCH_TO(x)
#define LAP()
#else
static u16 bench_from, bench_last;
#define BENCH_FROM() (bench_from = bench_last = now_line())
#define LAP() do { u16 t = now_line(); if (bench_nlaps < 5) bench_laps[bench_nlaps++] = t - bench_last; bench_last = t; } while (0)
#define BENCH_TO(x) ((x) = now_line() - bench_from)
#endif
/* sending takes longer than drawing: the lines are kept, and go out together after every 64th picture */
#define BENCH_KEEP 64
static u16 *bench_kept, *bench_at;
static void bench_word(u16 v) { *bench_at++ = v; }
static SMALL void bench_send(void) {
  const u16 *q;
  u16 i, k;
  REG(0x32) = 30;                       /* 115200 baud */
  for (q = bench_kept; q < bench_at; ) {
    for (k = 0; k < 11; k++) {
      u16 v = *q++;
      for (i = 0; i < 4; i++, v <<= 4) { while (!(REG(0x18) & 0x2000)) ; REG(0x30) = 0x100 | "0123456789abcdef"[v >> 12]; }
    }
    while (!(REG(0x18) & 0x2000)) ;
    REG(0x30) = 0x100 | 10;
  }
  bench_at = bench_kept;
}
static u16 flip;
static void bench_report(void) {
  const u8 *s = SPRITE_RAM;
  u16 i, n = 0, sum = 0;
  for (i = 0; i < 128; i++, s += 8) if (s[0] & 4) { n++; sum = (u16)(sum << 1 | sum >> 15) + *(const u16 *)(s + 4); }
#if BENCH > 1
  for (i = 0; i < 0x800; i++) sum = (u16)(sum << 1 | sum >> 15) + Z80(0xc000)[i];
#endif
  bench_word(bench_game); bench_word(bench_draw); bench_word(n); bench_word(sum);
  for (i = 0; i < 5; i++) { bench_word(i < bench_nlaps ? bench_laps[i] : 0); bench_laps[i] = 0; }
  bench_nlaps = 0;
  bench_word(flip);                     /* when the picture before this one went up */
  bench_word(bench_picture);
  if (bench_at == bench_kept + BENCH_KEEP * 11) bench_send();
}
static void bench_inputs(void) {
  static u16 pictures, r, left;
  static u8 joy;
  pictures++;
  INPUTS[0] = INPUTS[1] = 0;
  INPUTS[4] = pictures >= 20 && pictures < 24 ? 8 : pictures >= 70 && pictures < 74 ? 2 : 0;
  if (pictures < 100) { r = 0x1234; return; }
  r = MULU(r, 25173) + 13849;
  if (!left) { static const u8 way[8] = {8, 8, 8, 8, 8, 4, 2, 0}; joy = way[r >> 13]; left = 10 + (r >> 8 & 31); }
  left--;
  INPUTS[0] = joy;
  INPUTS[1] = (r >> 4 & 31) < 2 ? 1 : (r >> 4 & 31) < 5 ? 2 : 0;
}
#else
#define BENCH_FROM()
#define BENCH_TO(x)
#endif

#if defined(SHOW_RATE) && !defined(BENCH)
#define LOOP_LAP() LAP()
#else
#define LOOP_LAP()
#endif
#if defined(SHOW_RATE) && !defined(BENCH)
/* bars over the HUD: pictures a second, 8 pixels each, then with 2 the raster lines, 4 a pixel, that the
 * parts of the last picture took */
static u16 times[8], ntimes;
#define LAP() lap()
static void lap(void) { static u16 last; u16 t = now_line(); if (ntimes < 8) times[ntimes++] = t - last; last = t; }
static void show_times(void) {
  static u16 second, count, shown;
  u16 i, k;
  count++;
  if ((u16)(vblanks - second) >= 50) { second = vblanks; shown = count; count = 0; }
  for (i = 0; i < 32; i++) hud[i] = hud[i + 32] = i < shown ? 0x7f : 0;
#if SHOW_RATE > 1
  for (k = 0; k < ntimes; k++)
    for (i = 0; i < 32; i++) { u8 *d = hud + (k * 2 + 2) * 128 + i; s16 w = (s16)(times[k] >> 2) - i * 8; d[0] = d[32] = w >= 8 ? 255 : w > 0 ? 0xff00 >> w : 0; d[64] = d[96] = 0; d[128] = d[160] = d[192] = d[224] = 0; }
#endif
  ntimes = k = 0;
}
#elif !defined(BENCH)
#define LAP()
#endif

/* ---- colours ---- */

/* lightness and two hues matter; tools/palettes.py measures the same way */
static const u16 *near_pens;     /* the pens the last search was in */
static u16 nearest(u16 c, const u16 *pens, u16 n) {
  static s16 at[16 * 3];
  s16 *q = at, l, m, y;
  u16 best = 0, k, bd = 65535;
  if (pens != near_pens) {
    u16 all = pens == HUD_PENS ? 16 : 8;
    near_pens = pens;
    for (k = 0; k < all; k++, q += 3) {
      s16 r = pens[k] >> 8, g = pens[k] >> 4 & 15, b = pens[k] & 15;
      l = r - g; y = b - g;
      q[0] = 2 * r + 4 * g + b; q[1] = l + l + l; q[2] = y + y + b - r;
    }
    q = at;
  }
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
  return best;
}

/* pen's bits: bit 0 of the four bytes, planes 0 to 3 */
static u32 spread(u16 pen) {
  return (pen & 1 ? 0x01000000UL : 0) | (pen & 2 ? 0x00010000UL : 0) | (pen & 4 ? 0x00000100UL : 0) | (pen & 8 ? 1 : 0);
}

static const u32 *colours(u16 kind, u16 colour) {
  u32 *t = tab[kind][colour];
  if (!tab_ok[kind][colour]) {
    const u16 *p = pal0 + (kind == K_SPR || kind == K_HUDSPR ? 0 : 0x100) + colour * 16;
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
  u8 *pens = tab_fg[row][colour];
  u16 i;
  if (!tab_fg_ok[row][colour]) {
    const u16 *own = pens_fg + MULU(row, 7);
    tab_fg_ok[row][colour] = 1;
    for (i = 1; i < 16; i++) pens[i] = nearest(pal0[0x200 + colour * 16 + i], own, 7) + 1;
  }
  for (i = 1; i < 16; i++) t[i] = pen_tab[pens[i]];
  return t;
}

/* Rounds with the big sun, a sprite behind the background: their rows' last pen is for
 * where the background is empty and nothing else, see draw_sun */
static u8 sunny;

static u32 bg_pen(u16 row, u16 colour) {
  return spread(nearest(colour, pens_bg + row * 8, sunny ? 7 : 8));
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
  WAIT_BLIT();                          /* a blit may still read what goes: the processor no longer waits by itself */
  for (i = 512; i; i--) { *f++ = 0xffffffffUL; *b++ = 0xffffffffUL; }
  pool = pool_start;
}

static u16 flip;                  /* when the picture on the screen went up */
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
    u16 *w = (u16 *)d, pen = !l->bg ? 0 : sunny ? 7 : nearest(pal0[0x100], pens_bg + row * 8, 8);
    u16 p0 = pen & 1 ? 0xffff : 0, p1 = pen & 2 ? 0xffff : 0, p2 = pen & 4 ? 0xffff : 0;
    for (y = 16; y; y--) { *w++ = p0; *w++ = p1; *w++ = p2; }
  } else {
    t = l->bg ? bg_colours(row, attr >> 4) : fg_colours(row, attr >> 4);
    for (y = 0; y < 16; y++) {
      u32 a = eight(s, t), b = eight(s + 32, t);
      movep(a, d); movep(b, d + 1);     /* the fourth bytes go where the next line will, see main() */
      d += 6;
      s += y == 7 ? 36 : 4;
    }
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
static s16 sun_lo[2], sun_hi[2]; /* the columns its buffers have */

/* The game jumped to other scenery, which takes most of a second to draw: the picture on the screen stays as it
 * is meanwhile, rather than black. At the end of a round both show the same temple. The foreground goes into its
 * clean bitmap only, and from there to the others once it is whole (see draw) */
static u8 unseen;

#define NO_PART 0x7fff
static void draw_column(layer *l, s16 c) {
  u16 i, sb;
  if (l->bg)
    for (sb = 0; sb < 2; sb++) if (c >= sun_lo[sb] && c <= sun_hi[sb]) sun_stale = 1;
  /* into the last bitmap, the clean one of the foreground, and from there to the others */
  for (i = (l->part == c ? l->cells << 5 : 0) | (c & 31); i < 512; i += 32) draw_cell(l, i, c);
  l->part = NO_PART;
  if (fade_in == HIDDEN || unseen) return;
  if (l->nbuf > 1) {
    HW;
    u16 base_off = wrap(c * 2), rows = DIVU(RING - base_off + ROW - 1, ROW);
    const u8 *s = l->buf[l->nbuf - 1];
    WAIT_BLIT();
    HP(0x40) = 0x09f00000UL;
    HP(0x44) = 0xffffffffUL;
    HP(0x64) = (u32)(ROW - 2) << 16 | (ROW - 2);
    for (i = 0; i < l->nbuf - 1; i++) {
      u16 off = base_off;
      WAIT_BLIT();
      HP(0x50) = (u32)(s + off);
      HP(0x54) = (u32)(l->buf[i] + off);
      HR(0x58) = rows << 6 | 1;
      if (rows == 768) continue;
      off += rows * ROW - RING;
      WAIT_BLIT();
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

static SMALL void fill_blank(layer *l) {
  HW;
  u8 *d = l->buf[l->nbuf - 1];
  if (!l->bg) {
    u16 i, n = fade_in == HIDDEN || unseen ? 1 : l->nbuf;
    for (i = 0; i < n; i++) {
      WAIT_BLIT();
      HP(0x40) = 0x01000000UL;
      HR(0x66) = 0;
      HP(0x54) = (u32)l->buf[l->nbuf - 1 - i];
      HR(0x58) = 768 << 6 | (ROW / 2);
    }
    fg_drawn = 1;
  } else {
    u16 r, k;
    for (r = 0; r < 16; r++, d += 16 * LINE) {
      u16 pen = sunny ? 7 : nearest(pal0[0x100], pens_bg + r * 8, 8);
      for (k = 0; k < 3; k++) {
        WAIT_BLIT();
        HP(0x40) = pen >> k & 1 ? 0x01ff0000UL : 0x01000000UL;
        HR(0x66) = 2 * ROW;
        HP(0x54) = (u32)(d + MULU(k, ROW));
        HR(0x58) = 16 << 6 | (ROW / 2);
      }
    }
    bg_drawn = 1;
  }
}

/* follows the arcade's scroll registers and tilemap */
static void update_layer(layer *l, u16 sx, u16 sy, u16 redraw) {
  static u16 edge[64];
  static u8 lost;
  u16 *changed = changed_map;
  static u32 cells[16];             /* of the columns from lo on, those that changed */
  u16 rows = 0;
  s16 d = (sx - l->sx) & 511, c0, c1, c;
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
  for (k = 0; k < n; k++) {
    u16 i = changed[k] & 511, e;
    if (((i - l->part) & 31) <= 1 || ((i + 1 - l->part) & 31) == 0) l->part = NO_PART;
    for (e = i + 2; i < e; i++) {
      c = c0 + ((i - c0) & 31);
      if (c > l->hi) c -= 32;
      /* the game writes over columns that are out of view: they aren't drawn any more */
      if (c < c0) { if (c >= l->lo) l->lo = c + 1; continue; }
      if (c > c1) { if (c <= l->hi) l->hi = c - 1; continue; }
      if (c >= l->lo && c <= l->hi) { u16 row = i >> 5; cells[row] |= 1UL << (c - l->lo); rows |= 1 << row; }
    }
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
    for (c = l->lo; todo; c++, todo >>= 1) if (todo & 1) {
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
    if (!l->bg && fade_in != HIDDEN && !unseen) {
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
    fill_blank(l);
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
static u8 sun_on, sun_drawn;
static u8 sun_made;              /* sun_image is right for the colours and sun_y */
static s16 sun_x[2];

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

static void draw_sun(void) {
  HW;
  const u8 *s = SPRITE_RAM, *clean = bg.buf[0];
  u8 *to = sun_buf[back];
  u16 on = sunny && (s[0] & 4) && s[3] >> 6 == 3 && s[4] == FIRST, shift, k, n, lines, start, soff, off[3];
  u8 *m, seen = 0;
  s16 c, c0 = bg.x >> 4, at = ((bg.x + SUN_X) >> 4) - 1, was = sun_at[back], lo, hi;
  if (on && (!sun_made || sun_y != bg.y)) { sun_y = bg.y; make_sun(); sun_stale = 1; }
  sun_on = sun_made = on;
  if (!on) return;
  if (sun_stale) { sun_stale = 0; sun_hi[0] = sun_hi[1] = -1; sun_lo[0] = sun_lo[1] = 0; }
  if (sun_hi[back] >= 0 && sun_x[back] == bg.x) return;

  /* where the background is empty: all three planes set */
  shift = ((u16)bg.x + SUN_X) & 15;
  start = wrap((u32)line_off[bg.y & 255] + at * 2);
  for (k = 0; k < 3; k++) off[k] = wrap((u32)start + MULU(k, ROW));
  m = sun_mask;
  for (lines = SUN_LINES; lines; lines -= n) {
    n = lines;
    for (k = 0; k < 3; k++) if (off[k] > RING - SUN_RING) { u16 left = lines_left(off[k], RING); if (n > left) n = left; }
    WAIT_BLIT();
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
    WAIT_BLIT();
    seen |= !(HR(2) & 0x2000);          /* the blitter wrote something else than zeros */
  }
  /* nowhere: scenery hides all of it, and the background itself can be shown */
  if (!seen) { sun_on = 0; return; }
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
      WAIT_BLIT();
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

  /* each plane: the sun there, the background elsewhere */
  soff = MODU(at * 2, SUN_RING);
  for (k = 0; k < 3; k++) {
    const u8 *image = sun_image + k * (SUN_WORDS * 2);
    u16 d = MULU(k, ROW), from = wrap((u32)start + d), over = 0;
    d += soff;
    if (d >= SUN_RING) d -= SUN_RING;
    m = sun_mask;
    for (lines = SUN_LINES; lines; lines -= n) {
      u16 left;
      n = lines;
      if (from > RING - SUN_RING) { left = lines_left(from, RING); if (n > left) n = left; }
      left = lines_left(d, SUN_RING);
      if (n >= left) {                  /* its last line may run over the end */
        n = left;
        left = d + (n - 1) * LINE + SUN_WORDS * 2;
        if (left > SUN_RING) over = left - SUN_RING;
      }
      WAIT_BLIT();
      HR(0x40) = shift << 12 | 0x0f2e;
      HR(0x42) = 0;
      HP(0x44) = 0xffffffffUL;
      HR(0x60) = LINE - SUN_WORDS * 2; HR(0x66) = LINE - SUN_WORDS * 2;
      HR(0x62) = 0;
      HR(0x64) = SUN_WORDS * 4;
      HP(0x50) = (u32)image;
      HP(0x4c) = (u32)m;
      HP(0x48) = (u32)(clean + from);
      HP(0x54) = (u32)(to + d);
      HR(0x58) = n << 6 | SUN_WORDS;
      image += MULU(n, SUN_WORDS * 6);
      m += n * (SUN_WORDS * 2);
      from += n * LINE; if (from >= RING) from -= RING;
      d += n * LINE; if (d >= SUN_RING) d -= SUN_RING;
    }
    if (over) {
      WAIT_BLIT();
      for (n = 0; n < over; n += 2) *(u16 *)(to + n) = *(u16 *)(to + SUN_RING + n);
    }
  }
}

/* converted bobs, by kind, code, colour and flips */
#define NBOB 512
#define SLOTS 128                /* entries of the sprite list the game uses */
static u32 bob_key[NBOB];
static u8 *bob_ptr[NBOB];

#define NHARD 64                 /* the same for hardware sprites */
static u32 hard_key[NHARD];
static u32 *hard_ptr[NHARD];

static u8 *strip[28];            /* a row of text as one bob, or 0: see draw_strips */
/* entries of the sprite list, the half that says which image, and four times the number of its
 * bob: most stay the same from picture to picture */
static struct seen { u32 key[SLOTS]; u16 bob[SLOTS]; } seen_bobs;

static const u32 *pair_has[2][4]; /* the lines a buffer's pair of hardware sprites holds, and how many */
static u16 pair_lines[2][4];

static SMALL void flush_bobs(void) {
  u16 i;
  WAIT_BLIT();                          /* as in flush_tiles() */
  for (i = 0; i < 4; i++) pair_has[0][i] = pair_has[1][i] = 0;
  for (i = 0; i < 28; i++) strip[i] = 0;
  for (i = 0; i < NBOB; i++) bob_key[i] = 0;
  for (i = 0; i < NHARD; i++) hard_key[i] = 0;
  for (i = 0; i < SLOTS; i++) seen_bobs.key[i] = 0;
  bob_pool = bob_start;
}

static void bob_room(u32 n) { if (bob_pool + n > (u8 *)BOB_POOL_END) flush_bobs(); }

/* two pixels at once, for the sprites' colours */
static u32 *pair_tab[16];        /* 256 each, in chip memory */
static u8 pair_ok[16];           /* 0, or the kind it is for plus 1 */

static const u32 *pairs_of(u16 kind, u16 colour) {
  u32 *d = pair_tab[colour];
  if (pair_ok[colour] != kind + 1) {
    const u32 *t = colours(kind, colour);
    u16 h, l;
    pair_ok[colour] = kind + 1;
    for (h = 0; h < 16; h++) { u32 v = t[h] << 1; for (l = 0; l < 16; l++) *d++ = v | t[l]; }
  }
  return pair_tab[colour];
}

/* size: 0-3 for 8 to 64 pixels. Rows of data, planes interleaved, then the mask in the same
 * form; box is the part that isn't empty. Returns the entry's number */
typedef struct { u8 y, h, x, w; } box; /* lines, and words */
static box bob_box[NBOB + 1];

static RARE void measure(const u8 *mask, u16 size, u16 bpr, box *r) {
  u16 lines = 8 << size, first = lines, last = 0, y, x, used = 0, row = MULU(bpr >> 1, 3);
  const u16 *m = (const u16 *)mask;
  for (y = 0; y < lines; y++) {
    u16 any = 0;
    for (x = 0; x < bpr >> 1; x++) if (m[x]) { any = 1; used |= 1 << x; }
    if (any) { if (first == lines) first = y; last = y; }
    m += row;
  }
  if (!used) { r->h = 0; return; }
  for (x = 0; !(used >> x & 1); x++) ;
  for (y = x; used >> y; y++) ;
  r->x = x; r->w = y - x; r->y = first; r->h = last + 1 - first;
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
      if (!size) for (y = 0; y < half; y++) ((u16 *)d)[y] = 0;
      if (kind == K_SPR) {
        const u32 *t = pairs_of(K_SPR, colour);
        for (y = 0; y < tiles; y++)
          for (x = 0; x < tiles; x++)
            convert(tile8(kind, (code + part(flip & 1 ? tiles - 1 - x : x, flip & 2 ? tiles - 1 - y : y)) & 4095),
                    t, d + MULU(y, row) + x, bpr, half, flip);
      } else {
        const u32 *t = colours(kind, colour);
        const u8 *s = tile8(kind, code);
        u8 *o = d, *m = d + half;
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
 * at arcade screen position (x, y) */
static NOINLINE void draw_image(const u8 *src, u16 sh, u16 half, u16 words, u16 h, s16 x, s16 y) {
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
  if (shift) { words++; lwm = 0; }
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
    WAIT_BLIT();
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
  if (z->h) draw_image(bob_ptr[which], sh, (u16)(24 << size) << sh, z->w, z->h, x + (z->x << 4), y + z->y);
}

/* ---- the sprites ---- */

#define SPR_WORDS (2 * (2 + 64 * 2 + 2)) /* a pair's two sprites */
static u16 pairs;


/* converted strips, 16 pixels wide: both sprites' lines after each other */
static const u32 *hard_strip(u16 code, u16 size, u16 flip, u16 strip) {
  u32 key = 0x80000000UL | (u32)size << 20 | strip << 15 | flip << 13 | code;
  u16 h0 = (code ^ code >> 6 ^ flip << 4 ^ strip << 5) & (NHARD - 1), h = h0, n, tiles = 1 << size, ty, k, lines = 8 << size;
  u16 *a, *b;
  for (n = 0; hard_key[h] != key; n++) {
    if (!hard_key[h]) goto make;
    if (n > 20) { flush_bobs(); h = h0; break; }
    h = (h + 1) & (NHARD - 1);
  }
  if (hard_key[h]) return hard_ptr[h];
make:
  if (bob_pool + lines * 8 > (u8 *)BOB_POOL_END) { flush_bobs(); h = h0; }
  a = (u16 *)bob_pool;
  b = a + lines * 2;
  bob_pool += lines * 8;
  hard_key[h] = key;
  hard_ptr[h] = (u32 *)a;
  for (ty = 0; ty < tiles; ty++) {
    u16 tx = strip * 2, ry = flip & 2 ? tiles - 1 - ty : ty;
    const u8 *l = tile8(K_SPR, (code + part(flip & 1 ? tiles - 1 - tx : tx, ry)) & 4095);
    const u8 *r = size ? tile8(K_SPR, (code + part(flip & 1 ? tiles - 2 - tx : tx + 1, ry)) & 4095) : 0;
    s16 step = 4;
    if (flip & 2) { l += 28; if (r) r += 28; step = -4; }
    for (k = 0; k < 8; k++) {
      u32 p = flip & 1 ? eight_flipped(l, pen_tab) : eight(l, pen_tab), q = 0;
      if (r) { q = flip & 1 ? eight_flipped(r, pen_tab) : eight(r, pen_tab); r += step; }
      l += step;
      *a++ = (p >> 16 & 0xff00) | q >> 24;
      *a++ = (p >> 8 & 0xff00) | (q >> 16 & 255);
      *b++ = (p & 0xff00) | (q >> 8 & 255);
      *b++ = (p << 8 & 0xff00) | (q & 255);
    }
  }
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
      if (cells >> c & 1) convert(tile8(K_TEXT, TEXT_RAM[i] | (TEXT_RAM[i + 0x400] & 3) << 8), pairs_of(K_TEXT, TEXT_RAM[i + 0x400] >> 4), m + c, 32, STRIP, 0);
      else { u8 *q = m + c; for (k = 2 * STRIP / 32; k; k--, q += 32) *q = 0; }
    }
    for (c = 0; cells; c++, cells >>= 2) if (cells & 3) {
      u16 n = 0;                        /* words up to a gap of two */
      do { n++; cells >>= 2; } while (cells & 15);
      draw_image(m + c * 2, 5, STRIP, n, 8, c << 4, r << 3);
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
    convert(tile8(K_TEXT, code), pairs_of(K_TEXT, TEXT_RAM[i + 0x400] >> 4), cell, 1, 24, 0);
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
      if (v != q[i]) { q[i] = v; tab_ok[K_TEXT][c & 15] = 0; if (pair_ok[c & 15] == K_TEXT + 1) pair_ok[c & 15] = 0; any |= 1 << (c & 15); }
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
    for (k = 0; k < 16; k++) for (i = 0; i < 16; i++) tab_bg_ok[k][i] = 0;
    r = 2;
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
  pens_bob = p = pens;
  near_pens = 0;
  pens_fg = pens + 7;
  pens_bg = pens_fg + 16 * 7;
  for (i = 0; i < 7; i++) *p++ = *q++;
  for (i = n * 32; i; i--) if (*row++ & 0x80) own += 7;
  for (k = 0; k < 32; k++) {
    q = own + MULU(*row++ & 0x7f, 7);
    if (k > 15) *p++ = 0;
    for (i = 0; i < 7; i++) *p++ = *q++;
  }
  for (k = 0; k < 2; k++) for (i = 0; i < 16; i++) tab_ok[k][i] = 0;
  for (i = 0; i < 16; i++) pair_ok[i] = 0;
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

static SMALL u16 empty(const u8 *layer) {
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
  WAIT_BLIT();                          /* the last sprite may still be on its way */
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
  u16 seen, jump = new_scenery();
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
  /* the demo: round 1 at sunset, once its day colours are blacked out */
  if (!want && *Z80(0xc02e) & 0x20) want = set < 0 || (!pal0[0x30f] && pal0[0x100]) ? 28 : set;
  if (playing && want == set + 1 && want < 27 && !jump) want = set;
  follow_fade(want);
  recolour = settled(!(++phase & 7) || !playing);
  if (want != set && (!fading || set < 0 || fade_in == HIDDEN)) { wait_blit(); change_set(want); redraw = 1; }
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
#endif
  if (first) { BENCH_TO(bench_draw); return; }
  draw_part(&fg, 6);
  draw_part(&bg, 4);
  LAP();
  BENCH_TO(bench_draw);
  /* more in the time that is left; when there is none only in every other picture */
  if (phase & 1 || spare()) do {
    seen = converted;
    prepare(&fg, 1);
    prepare(&bg, 1);
    if (converted == seen) {            /* all are there: the columns themselves */
      if (spare() && !draw_ahead(&fg)) draw_ahead(&bg);
      break;
    }
  } while (spare());
}

#ifndef BENCH /* which plays by itself */
/* A second button, Alt and space jump. The options can make up on the joystick jump too, for joysticks with one
 * button; it's off at first, as up also aims the weapon */
static u8 up_jumps;
enum { SIDEWAYS = 3, UP = 8, FIRE = 16, JUMP = 32, KEY_F1 = 64, KEY_1 = 128, KEY_2 = 256 };

/* what is held now: the arcade's joystick in bits 0 to 3, and the above */
static SMALL u16 controls(void) {
  u16 j = REG(0x0c), s = 0;
  if (j & 0x200 || key_down[0x4f]) s |= 1;
  if (j & 2 || key_down[0x4e]) s |= 2;
  if ((j ^ j << 1) & 2 || key_down[0x4d]) s |= 4;
  if ((j ^ j << 1) & 0x200 || key_down[0x4c]) s |= UP;
  if (!(CIAA(0) & 0x80) || key_down[0x63]) s |= FIRE;
  if (!(REG(0x16) & 0x4000) || key_down[0x64] || key_down[0x40]) s |= JUMP;
  if (key_down[0x50]) s |= KEY_F1;
  if (key_down[1]) s |= KEY_1;
  if (key_down[2]) s |= KEY_2;
  return s;
}

/* The controls of the last 16 frames, kept by the interrupt. A picture takes 2 to 4 frames and as many steps of the
 * game: each step gets the controls of the next frame (see pad()), so the game sees every push and every release,
 * as it would at the arcade's rate. Read once a picture, a release between two quick pushes was lost, and the
 * second push with it */
static volatile u16 pads[16];
static u16 pad_at, pad_was;
void pad_vblank(void) { pads[vblanks & 15] = controls(); }

/* a line of the options, in the arcade's characters: one plane of 32 bytes a row */
static SMALL void say(u8 *to, const char *t) {
  u16 y, x;
  for (; *t; t++, to++) {
    const u8 *g = GFX_CHAR + (u16)((u8)*t * 32);
    for (y = 0; y < 8 * 32; y += 32) {
      u8 v = 0;
      for (x = 0; x < 4; x++, g++) v = v << 2 | (*g & 0xf0 ? 2 : 0) | (*g & 15 ? 1 : 0);
      to[y] = v;
    }
  }
}

static SMALL void next_frame(void) { u16 v = vblanks; while (vblanks == v) ; }

/* the options: a screen of its own, in the memory of the sprites' images. The game waits meanwhile */
#define OPTION_ROWS 11
#define OPTION_MEM ((u8 *)BOB_POOL_END - OPTION_ROWS * 256 - 256)
#define OPTION_LINE(row) ((110 + (row) * 8) << 8 | 1), 0xff00
#define AT(row, col) (OPTION_MEM + (row) * 256 + (col))
static SMALL void show_option(void) { say(AT(3, 8), up_jumps ? "UP TO JUMP: ON " : "UP TO JUMP: OFF"); }
static SMALL void options(void) {
  static const u16 moves[] = {
    0x92, 0x48, 0x94, 0xc0, 0x8e, TOP << 8 | 0xa1, 0x90, ((PF_BOT + 18) & 255) << 8 | 0xa1, 0x102, 0, 0x108, 0,
    0xe0, (u32)OPTION_MEM >> 16, 0xe2, (u32)OPTION_MEM & 0xffff, 0x100, 0x0200, 0x180, 0, 0x182, 0xff0,
    OPTION_LINE(0), 0x100, 0x1200, OPTION_LINE(2), 0x182, 0xfff, OPTION_LINE(5), 0x182, 0x999,
    OPTION_LINE(OPTION_ROWS), 0x100, 0x0200, 0xffff, 0xfffe };
  u16 *list = (u16 *)AT(OPTION_ROWS, 0), held = 0xffff, hit, i;
  u32 *w;
  flush_bobs();
  for (w = (u32 *)OPTION_MEM; w < (u32 *)list; ) *w++ = 0;
  for (i = 0; i < sizeof moves / 2; i++) list[i] = moves[i];
  say(AT(0, 12), "OPTIONS");
  say(AT(5, 4), "BUTTON 2 OR SPACE JUMPS");
  say(AT(8, 5), "LEFT OR RIGHT: CHANGE");
  say(AT(10, 5), "F1 OR FIRE:    BACK");
  show_option();
  next_frame();
  REG(0x96) = 0x0020;                   /* no sprites */
  REGP(0x80) = (u32)list;
  do {
    u16 s;
    next_frame();
    s = controls();
    hit = s & ~held;
    held = s;
    if (hit & SIDEWAYS) { up_jumps ^= 1; show_option(); }
  } while (!(hit & (FIRE | KEY_F1)));
  next_frame();
  REGP(0x80) = (u32)copper[back ^ 1];   /* the picture from before */
  REG(0x96) = 0x8020;
}

/* No coins here: fire starts a game, and goes on with it when it is over. The arcade program still wants a credit
 * (C03A) and the start button, and gets them */
#define CREDITS (*Z80(0xc03a))
static SMALL u16 attract(void) { return !(*Z80(0xc029) & 1) || *Z80(0xc02e) & 0x20; } /* title, scores, story or demo */
static SMALL u16 story(void) { return !(*Z80(0xc029) & 1) && !empty(BG_RAM) && empty(FG_RAM); }

/* until the game takes the credit and begins the story: nothing is drawn while it would ask for start */
static SMALL void start_game(u16 two) {
  u16 n;
  INPUTS[0] = INPUTS[1] = 0;
  INPUTS[4] = two ? 1 : 2;
  CREDITS = two ? 2 : 1;
  no_sprites = 1;
  for (n = 0; n < 300 && CREDITS; n++) game_tick_c();
}

/* the texts about coins. All keep their length */
static SMALL void put_text(u16 at, const char *t) { u8 *d = Z80(at); while (*t) *d++ = *t++; }
static SMALL void texts(void) {
  put_text(0x62e7, "PRESS FIRE ");      /* INSERT COIN on the title screen */
  put_text(0x6287, "F1: OPTIONS");      /* 1COIN 1PLAY */
  put_text(0x63de, "FT");               /* its two numbers, which the game puts over it */
}

/* a line of our own below Tecmo's, while the title screen is up; the game clears it with the rest. @ is the
 * copyright sign */
static SMALL void sign_title(void) {
  if (*(const u32 *)(TEXT_RAM + 0x28a) == 0x46313a20) put_text(0xd2e2, "@ NULLOBJECT (AMIGA OCS) 2026"); /* "F1: " */
}

/* once a picture, before its steps: `last` is the frame of the last one, `gone` how many frames passed.
 * Returns the frame to step up to (moved on if the options screen or starting a game took frames) */
static SMALL u16 inputs(u16 last, u16 gone) {
  static u16 held;
  static u8 skip_story;
  u16 s = 0, hit;
  while (gone--) s |= pads[(u16)(last - gone) & 15];
  hit = s & ~held;
  held = pads[last & 15];
  if (hit & KEY_F1) {
    options();
    flip = last = pad_at = vblanks;
    pad_was = held = pads[last & 15];
    hit = 0;
  }
  INPUTS[4] = 0;
  CREDITS = 0;
  /* INSERT COIN in the demo and below THE END, where nothing can be started yet */
  put_text(0x5614, attract() ? "PRESS FIRE " : "           ");
  if (story()) {
    if (hit & (FIRE | KEY_1 | KEY_2)) skip_story = 1;
    if (skip_story) INPUTS[4] = 3;      /* a second push skips the story */
  } else {
    skip_story = 0;
    if (attract()) {
      if (hit & (FIRE | KEY_1 | KEY_2)) {
        start_game(hit & KEY_2);
        last = pad_at = vblanks;
        pad_was = held = pads[last & 15];
      }
      INPUTS[4] = 0;
      CREDITS = 0;
    } else if (hit & (FIRE | KEY_1) && *(const u32 *)(TEXT_RAM + 0x14c) == 0x434f4e54) { /* "CONT" */
      CREDITS = 1;
      INPUTS[4] = 3;                    /* either player's */
    }
  }
  return last;
}

/* Before each step: the frame after the one that the last step got. When pictures take more frames than they
 * have steps, frames that say the same as the one before are left out, so no push or release is. `now` is the
 * last frame there is, `left` the steps to come before the next picture */
static SMALL void pad(u16 now, u16 left) {
  u16 s;
  if ((u16)(now - pad_at) > 8) pad_at = now - 8;
  do {
    if (pad_at != now) pad_at++;
    s = pads[pad_at & 15];
  } while (s == pad_was && (u16)(now - pad_at) > left);
  pad_was = s;
  INPUTS[0] = s & 15;
  INPUTS[1] = (s & FIRE ? 1 : 0) | (s & JUMP || (s & UP && up_jumps) ? 2 : 0);
}

#endif

#ifdef TEST_ROUND
/* a disk to test a later round with: round 1 goes on to TEST_ROUND (0 is the first; TEST_FG and
 * TEST_BG are where its maps are, streams() in fuzz68k.py), and nothing hurts */
static void test_round(void) {
  static u16 steps;
  if (!(*Z80(0xc029) & 1)) { steps = 0; return; }
  *Z80(0xc0a0) = 5;
  if (steps < 400) { steps++; return; }
  *Z80(0xc0ee) = 4;
  if (steps++ == 400) {
    *Z80(0xc104) = TEST_ROUND - 1;
    *Z80(0xc107) = TEST_FG & 255; *Z80(0xc108) = TEST_FG >> 8;
    *Z80(0xc137) = TEST_BG & 255; *Z80(0xc138) = TEST_BG >> 8;
  }
}
#endif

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
  for (i = 0; i < 16; i++) {            /* after the program while there is room */
    u8 *t = text_end + i * 1024;
    if (t + 1024 > (u8 *)BANKED) { t = m; m += 1024; }
    pair_tab[i] = (u32 *)t;
  }
#ifdef BENCH
  bench_kept = bench_at = (u16 *)m; m += BENCH_KEEP * 22;
#endif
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
    while (vblanks == flip) ; /* the last picture is up, the other buffer free */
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

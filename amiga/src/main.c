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
static u16 set_pens[SET];
extern const u16 set_bob[], fg_last[], bg_rows[], hud_pens[]; extern const u8 set_rows[]; /* see tools/packpal.py */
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

/* the parts of the engine, in the order they need each other. One program for the compiler, as most of what they
 * call is worth having inline */
#include "draw/colours.c"
#include "draw/layers.c"
#include "draw/sun.c"
#include "draw/sprites.c"
#include "draw/text.c"
#include "draw/copper.c"

/* ---- the palettes that fade, and the picture as a whole ---- */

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

/* the round of the player whose turn it is. Not ROUND_1P, which is player 1's */
static NOINLINE u8 round_now(void) { return *Z80(PLAYER_AT + 0x36); }

static SMALL void follow_fade(s16 want) {
  static u8 was_game, was_story;
  const u8 *table = (const u8 *)BANKED + 0x6800, *p;
  u8 game = IN_GAME && !IN_DEMO; /* the demo doesn't fade in */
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
    p = Z80(SKY_TABLE + 2 * round_now());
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
  const u16 *own = bg_rows;                /* the set's rows come after those of the sets before */
  const u8 *row = set_rows;
  const u16 *q = set_bob + MULU(n, 7);
  u32 *m = fg_moves[0];
  set = n;
  sunny = n == 28 || (n < 27 && (n & 3) == 3);
  sky = sky_sets >> n & 1;
  if (n == 28) for (i = 0x300; i < 0x310; i++) pal0[i] = 0; /* demo's BG palette is blacked out only as the curtain opens */
  pens_bob = p = set_pens;
  near_pens = 0;
  pens_fg = set_pens + 7;
  pens_bg = pens_fg + 16 * 7;
  for (i = 0; i < 7; i++) *p++ = *q++;
  for (i = n * 16; i; i--) if (*row++ & 0x80) own += 7;
  q = fg_last + n * 16;                 /* the foreground's rows differ in their last pen alone */
  for (k = 0; k < 16; k++) {
    for (i = 0; i < 6; i++) *p++ = set_pens[i];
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
  u16 gone = vblanks - flipped;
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

SMALL u16 empty(const u8 *map) {
  const u32 *p = (const u32 *)map;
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
  u8 playing = IN_GAME && set >= 0 && !text_hides;
  u16 redraw = 0, recolour;
  static u8 was_hidden, postponed;
  u8 first;
  s16 want = IN_GAME ? round_now() : 27;
  if (want > 27) want = 26;
  if (set != 29 && noverlay >= 60 && empty(FG_RAM)) want = 27; /* the title and the scores after a game */
  if (want == 27 && !IN_GAME && !empty(BG_RAM) && empty(FG_RAM)) want = 29; /* the story */
  /* the demo: round 1 at sunset; switch behind the curtain as soon as its scenery begins */
  if (!want && IN_DEMO) want = set < 0 || !empty(FG_RAM) ? 28 : 27;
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
  bench_picture = playing && !IN_DEMO && !redraw && !recolour && again > again_end && !jump && !first && !fade_in && !curtain && noverlay < 20;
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
  pal0[0x177] = 0xe00;                  /* PLAYER 1 in the HUD: the arcade pulses it, from the table's near-black to red */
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
  flipped = vblanks;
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
    while (vblanks == flipped) if ((REG(0x04) & 1 ? 256 : 0) + (REG(0x06) >> 8) < 250) ahead(0);
    LOOP_LAP();
    BENCH_FROM();
    draw();
#ifdef BENCH
    bench_report();
#endif
#if defined(SHOW_RATE) && !defined(BENCH)
    show_times();
#endif
    while ((u16)(vblanks - flipped) < 2) ;
    REGP(0x80) = (u32)copper[back];
    flipped = vblanks;
    back ^= 1;
  }
}

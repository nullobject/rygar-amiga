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

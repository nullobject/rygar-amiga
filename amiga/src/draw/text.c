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
    if (!text_row[r]) {
      bob_room(2 * STRIP);
      text_row[r] = bob_pool;
      bob_pool += 2 * STRIP;
      { u32 *q = (u32 *)text_row[r]; for (k = 2 * STRIP / 32; k; k--, q += 8) q[0] = q[1] = q[2] = q[3] = q[4] = q[5] = q[6] = q[7] = 0; }
      todo = cells;
    }
    m = text_row[r];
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
  u16 k, want = fade_in != HIDDEN && noverlay >= 20 && !IN_GAME && !moved && !any_bobs();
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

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

u16 flipped;                      /* when the picture on the screen went up */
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

/* k rectangles of the foreground from its clean bitmap to another */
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
    if (off > RING - 192 * ROW) { u16 most = rows_left(off); if (n > most) n = most; }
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
    u8 *clean = l->buf[l->nbuf - 1];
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
        HP(0x54) = (u32)(clean + off);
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

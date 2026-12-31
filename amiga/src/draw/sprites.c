/* converted bobs, by kind, code, colour and flips */
#define NBOB 512
#define SLOTS 128                /* entries of the sprite list the game uses */
static u32 bob_key[NBOB];
static u8 *bob_ptr[NBOB];

#define NHARD 64                 /* the same for hardware sprites */
static u32 hard_key[NHARD];
static u32 *hard_pairs, hard_blank[8]; /* two pixels at once in the pens as they are, and a tile of nothing */
static u32 *hard_ptr[NHARD];

static u8 *text_row[28];         /* a row of text as one bob, or 0: see draw_strips */
/* entries of the sprite list, the half that says which image, and four times the number of its
 * bob: most stay the same from picture to picture */
static struct seen { u32 key[SLOTS]; u16 bob[SLOTS]; } seen_bobs;

static const u32 *pair_has[2][4]; /* the lines a buffer's pair of hardware sprites holds, and how many */
static u16 pair_lines[2][4];

SMALL void flush_bobs(void) {
  u16 i;
  wait_blit();                          /* as in flush_tiles() */
  for (i = 0; i < 4; i++) pair_has[0][i] = pair_has[1][i] = 0;
  for (i = 0; i < 28; i++) text_row[i] = 0;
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

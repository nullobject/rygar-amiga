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

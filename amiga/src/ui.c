/* Controls, options screen, ROM text patches, and benchmark/rate telemetry (compiled at -Os). */
#include "engine.h"
#include "audio.h"

#ifdef BENCH
/* For tools/bench.py: a play that is the same every time, whatever the speed: two steps a picture, keys and
 * random numbers from a formula (see read_r in start.s). The serial port gets a line for each picture: the raster
 * lines that the game and the drawing took, without the waits and the work done ahead in the time left over, and
 * those of the drawing's parts: restoring, the layers, the sprites, the text, the rest; and the count of frames.
 * With -DBENCH=2 sums of the game's memory and of what the picture shows as well, which take so long that the
 * times mean nothing */
u16 bench_game, bench_draw, bench_laps[5], bench_nlaps, bench_picture;
#if BENCH <= 1
u16 bench_from, bench_last;
#endif
/* sending takes longer than drawing: the lines are kept, and go out together after every 64th picture */
u16 *bench_kept, *bench_at;

static void bench_word(u16 v) { *bench_at++ = v; }

static NOINLINE void bench_send(void) {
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

void bench_report(void) {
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

void bench_inputs(void) {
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
#endif

#if defined(SHOW_RATE) && !defined(BENCH)
/* bars over the HUD: pictures a second, 8 pixels each, then with 2 the raster lines, 4 a pixel, that the
 * parts of the last picture took */
static u16 times[8], ntimes;

void lap(void) { static u16 last; u16 t = now_line(); if (ntimes < 8) times[ntimes++] = t - last; last = t; }

void show_times(void) {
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
#endif

#ifndef BENCH /* which plays by itself */
/* A second button, Alt and space jump. The options can make up on the joystick jump too, for joysticks with one
 * button; it's off at first, as up also aims the weapon */
static u8 up_jumps;
enum { SIDEWAYS = 3, UP = 8, FIRE = 16, JUMP = 32, KEY_F1 = 64, KEY_1 = 128, KEY_2 = 256, KEY_P = 512, KEY_M = 1024 };

/* what is held now: the arcade's joystick in bits 0 to 3, and the above */
static u16 controls(void) {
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
  if (key_down[0x19]) s |= KEY_P;
  if (key_down[0x37]) s |= KEY_M;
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
static void say(u8 *to, const char *t) {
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

static void next_frame(void) { u16 v = vblanks; while (vblanks == v) ; }

/* the options: a screen of its own, in the memory of the sprites' images. The game waits meanwhile */
#define OPTION_ROWS 11
#define OPTION_MEM ((u8 *)BOB_POOL_END - OPTION_ROWS * 256 - 256)
#define OPTION_LINE(row) ((110 + (row) * 8) << 8 | 1), 0xff00
#define AT(row, col) (OPTION_MEM + (row) * 256 + (col))
static void show_option(void) { say(AT(3, 8), up_jumps ? "UP TO JUMP: ON " : "UP TO JUMP: OFF"); }

static void options(void) {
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

/* P: the game and its sound stand still until P is let go and pushed again. With their DMA off the voices hold
 * their level; back on, each starts its wave again */
static void pause(void) {
  audio_off |= 2;
  REG(0x96) = 0x000f;
  while (key_down[0x19]) ;
  while (!key_down[0x19]) ;
  REG(0x96) = 0x800f;
  audio_off &= 1;
}

/* No coins here: fire starts a game, and goes on with it when it is over. The arcade program still wants a credit
 * (C03A) and the start button, and gets them */
#define CREDITS (*Z80(0xc03a))
static u16 attract(void) { return !(*Z80(0xc029) & 1) || *Z80(0xc02e) & 0x20; } /* title, scores, story or demo */
static u16 story(void) { return !(*Z80(0xc029) & 1) && !empty(BG_RAM) && empty(FG_RAM); }

/* until the game takes the credit and begins the story: nothing is drawn while it would ask for start */
static void start_game(u16 two) {
  u16 n;
  INPUTS[0] = INPUTS[1] = 0;
  INPUTS[4] = two ? 1 : 2;
  CREDITS = two ? 2 : 1;
  no_sprites = 1;
  for (n = 0; n < 300 && CREDITS; n++) game_tick_c();
}

/* the texts about coins. All keep their length */
static void put_text(u16 at, const char *t) { u8 *d = Z80(at); while (*t) *d++ = *t++; }

void texts(void) {
  put_text(0x62e7, "PRESS FIRE ");      /* INSERT COIN on the title screen */
  put_text(0x6287, "F1: OPTIONS");      /* 1COIN 1PLAY */
  put_text(0x63de, "FT");               /* its two numbers, which the game puts over it */
}

/* a line of our own below Tecmo's, while the title screen is up; the game clears it with the rest. @ is the
 * copyright sign */
void sign_title(void) {
  if (*(const u32 *)(TEXT_RAM + 0x28a) == 0x46313a20) put_text(0xd2e2, "@ NULLOBJECT (AMIGA OCS) 2026"); /* "F1: " */
}

/* once a picture, before its steps: `last` is the frame of the last one, `gone` how many frames passed.
 * Returns the frame to step up to (moved on if the options screen or starting a game took frames) */
u16 inputs(u16 last, u16 gone) {
  static u16 held;
  static u8 skip_story;
  u16 s = 0, hit;
  while (gone--) s |= pads[(u16)(last - gone) & 15];
  hit = s & ~held;
  held = pads[last & 15];
  if (hit & KEY_M) audio_mute();
  if (hit & (KEY_F1 | KEY_P)) {
    if (hit & KEY_F1) options(); else pause();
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
void pad(u16 now, u16 left) {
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
void test_round(void) {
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

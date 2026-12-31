/* Internal interface between the OCS renderer (main.c) and cold UI/input/telemetry code (ui.c). */
#ifndef ENGINE_H
#define ENGINE_H

#include "hw.h"

#define LINES 184    /* of the playfield */
#define FIRST 40     /* its first arcade line */
#define TOP 44       /* first raster line of the display */
#define PF_TOP 70    /* of the playfield: 24 HUD lines and 2 blank ones after TOP */
#define PF_BOT (PF_TOP + LINES)
#define BOB_POOL_END VARS

extern u16 *copper[2];
extern u16 back, flipped;
extern u8 *hud;

void flush_bobs(void);
u16 empty(const u8 *map);

#if (defined(BENCH) && BENCH <= 1) || (defined(SHOW_RATE) && !defined(BENCH))
static INLINE u16 now_line(void) {
  u16 v, a, b;
  do { v = vblanks; a = *(volatile u16 *)0xdff004; b = *(volatile u16 *)0xdff006; } while (v != vblanks || a != *(volatile u16 *)0xdff004);
  return v * 313 + ((a & 1) << 8 | b >> 8);
}
#endif

#ifdef BENCH
#define BENCH_KEEP 64
extern u16 bench_game, bench_draw, bench_laps[5], bench_nlaps, bench_picture;
extern u16 *bench_kept, *bench_at;
#if BENCH > 1
#define BENCH_FROM()
#define BENCH_TO(x)
#define LAP()
#else
extern u16 bench_from, bench_last;
#define BENCH_FROM() (bench_from = bench_last = now_line())
#define LAP() do { u16 t = now_line(); if (bench_nlaps < 5) bench_laps[bench_nlaps++] = t - bench_last; bench_last = t; } while (0)
#define BENCH_TO(x) ((x) = now_line() - bench_from)
#endif
void bench_report(void);
void bench_inputs(void);
#else
#define BENCH_FROM()
#define BENCH_TO(x)
void pad_vblank(void);
void texts(void);
void sign_title(void);
u16 inputs(u16 last, u16 gone);
void pad(u16 now, u16 left);
#endif

#if defined(SHOW_RATE) && !defined(BENCH)
#define LOOP_LAP() LAP()
#define LAP() lap()
void lap(void);
void show_times(void);
#else
#define LOOP_LAP()
#if !defined(BENCH)
#define LAP()
#endif
#endif

#ifdef TEST_ROUND
void test_round(void);
#endif

#endif

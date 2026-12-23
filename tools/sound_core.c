/* Rygar's sound board as a library (see sound.py): the Z80 with its program, a model of the
 * YM3526 and the MSM5205. The FM model follows what is published about the OPL family: log-sine
 * and exponent tables, 9-bit envelopes. Tremolo and vibrato (1 dB, 7 cents) are left out. */
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#define CHIPS_IMPL
#include "chips/z80.h"

#define YM_CLOCKS 72 /* a sample: 4 MHz / 72 = 55.6 kHz */

typedef struct { uint8_t r20, r40, r60, r80; uint32_t phase; int env, state; } op_t; /* state: 0 off, 1 attack, 2 decay, 3 sustain, 4 release */
typedef struct { op_t op[2]; uint16_t fnum; uint8_t block, key, c0; int fb[2]; } channel_t;
typedef struct { channel_t ch[9]; uint32_t count; } ym_t;

static uint16_t logsin[256], expo[256];
static const uint8_t mult[16] = {1, 2, 4, 6, 8, 10, 12, 14, 16, 18, 20, 20, 24, 24, 30, 30};
static const uint8_t ksl_rom[16] = {0, 32, 40, 45, 48, 51, 53, 55, 56, 58, 59, 60, 61, 62, 63, 64};
static const uint8_t ksl_shift[4] = {8, 1, 2, 0};
static const uint8_t inc[4][8] = {{0, 1, 0, 1, 0, 1, 0, 1}, {0, 1, 0, 1, 1, 1, 0, 1}, {0, 1, 1, 1, 0, 1, 1, 1}, {0, 1, 1, 1, 1, 1, 1, 1}};

static void tables(void) {
  for (int i = 0; i < 256; i++) {
    logsin[i] = (uint16_t)lround(-log2(sin((i + .5) * M_PI / 512)) * 256);
    expo[i] = (uint16_t)lround((pow(2, i / 256.) - 1) * 1024);
  }
}

static int wave(int phase, int env) { /* 10 bits, 9 bits -> 13 bits signed */
  int i = phase & 255, l;
  if (phase & 256) i ^= 255;
  l = logsin[i] + (env << 3);
  if (l > 0x1fff) l = 0x1fff;
  l = ((expo[(l & 255) ^ 255] | 1024) << 1) >> (l >> 8);
  return phase & 512 ? -l : l;
}

static int level(const channel_t *c, const op_t *o) { /* total level and key scaling */
  int k = (ksl_rom[c->fnum >> 6] << 2) - ((8 - c->block) << 5);
  return ((o->r40 & 63) << 2) + (k > 0 ? k >> ksl_shift[o->r40 >> 6] : 0);
}

static void envelope(const channel_t *c, op_t *o, uint32_t count) {
  int r, ks = c->block << 1 | (c->fnum >> 9 & 1), hi, step;
  if (!(o->r20 & 0x10)) ks >>= 2;
  switch (o->state) {
    case 1: r = o->r60 >> 4; break;
    case 2: r = o->r60 & 15; break;
    case 3: r = o->r20 & 0x20 ? 0 : o->r80 & 15; break;
    case 4: r = o->r80 & 15; break;
    default: return;
  }
  if (!r) return;
  r = r * 4 + ks; if (r > 63) r = 63;
  hi = r >> 2;
  if (o->state == 1 && hi == 15) { o->env = 0; o->state = 2; return; }
  if (hi < 12) {
    int s = 12 - hi;
    if (count & ((1u << s) - 1)) return;
    step = inc[r & 3][count >> s & 7];
  } else if (hi == 12) step = inc[r & 3][count & 7];
  else step = hi == 15 ? 4 : (1 + inc[r & 3][count & 7]) << (hi - 13);
  if (o->state == 1) {
    o->env += (~o->env * step) >> 3;
    if (o->env <= 0) { o->env = 0; o->state = 2; }
  } else {
    o->env += step;
    if (o->env > 511) o->env = 511;
    if (o->state == 2) {
      int sl = o->r80 >> 4;
      if (o->env >= (sl == 15 ? 31 : sl) << 4) o->state = 3;
    }
  }
}

static int att(int e) { return e > 511 ? 511 : e; }

static int channel(channel_t *c, uint32_t count) {
  op_t *m = &c->op[0], *a = &c->op[1];
  int o[2], fb = c->c0 >> 1 & 7, in;
  uint32_t base = (uint32_t)c->fnum << c->block >> 1;
  for (int i = 0; i < 2; i++) {
    envelope(c, &c->op[i], count);
    c->op[i].phase += base * mult[c->op[i].r20 & 15] >> 1;
  }
  in = fb ? (c->fb[0] + c->fb[1]) >> (9 - fb) : 0;
  o[0] = wave((m->phase >> 9) + in, att(m->env + level(c, m)));
  c->fb[1] = c->fb[0]; c->fb[0] = o[0];
  o[1] = wave((a->phase >> 9) + (c->c0 & 1 ? 0 : o[0]), att(a->env + level(c, a)));
  return c->c0 & 1 ? o[0] + o[1] : o[1];
}

static void key(channel_t *c, int on) {
  for (int i = 0; i < 2; i++) {
    op_t *o = &c->op[i];
    if (on && !c->key) { o->state = 1; o->phase = 0; if ((o->r60 >> 4) == 15) { o->env = 0; o->state = 2; } }
    else if (!on && c->key && o->state) o->state = 4;
  }
  c->key = on;
}

static void ym_write(ym_t *y, uint8_t r, uint8_t v) {
  if (r >= 0xa0 && r < 0xa9) y->ch[r - 0xa0].fnum = (y->ch[r - 0xa0].fnum & 0x300) | v;
  else if (r >= 0xb0 && r < 0xb9) {
    channel_t *c = &y->ch[r - 0xb0];
    c->fnum = (c->fnum & 255) | (v & 3) << 8; c->block = v >> 2 & 7; key(c, v >> 5 & 1);
  } else if (r >= 0xc0 && r < 0xc9) y->ch[r - 0xc0].c0 = v;
  else if (r >= 0x20 && r < 0xa0 && (r & 31) < 22 && (r & 7) < 6) {
    int k = r & 31; op_t *o = &y->ch[(k >> 3) * 3 + (k & 7) % 3].op[(k & 7) / 3];
    switch (r >> 5) { case 1: o->r20 = v; break; case 2: o->r40 = v; break; case 3: o->r60 = v; break; case 4: o->r80 = v; break; }
  }
}

/* ---- the board ---- */
static uint8_t rom[0x2000], ram[0x800], pcm[0x4000];
static z80_t cpu;
static uint64_t pins;
static ym_t ym;
static uint8_t reg, latch, nmi, ctl, status;
static int timer, clocks;
static uint32_t pcm_pos, pcm_end; static int pcm_on, pcm_sig, pcm_step, pcm_vol; static double pcm_at;
uint32_t log_count, ticks;
uint8_t reg_log[1 << 20][4]; /* tick lo, hi, register, value; register FF: sample start (256 bytes), FE: its end */

static void note_log(uint8_t r, uint8_t v) { uint8_t *l = reg_log[log_count++ & 0xfffff]; l[0] = ticks; l[1] = ticks >> 8; l[2] = r; l[3] = v; }

int adpcm(int nibble) {
  static const int8_t idx[8] = {-1, -1, -1, -1, 2, 4, 6, 8};
  int s = (int)(16 * pow(1.1, pcm_step)), d = s >> 3;
  if (nibble & 1) d += s >> 2;
  if (nibble & 2) d += s >> 1;
  if (nibble & 4) d += s;
  pcm_sig += nibble & 8 ? -d : d;
  if (pcm_sig > 2047) pcm_sig = 2047;
  if (pcm_sig < -2048) pcm_sig = -2048;
  pcm_step += idx[nibble & 7]; if (pcm_step < 0) pcm_step = 0; if (pcm_step > 48) pcm_step = 48;
  return pcm_sig;
}
void adpcm_reset(void) { pcm_sig = pcm_step = 0; }

void snd_init(const uint8_t *r, const uint8_t *p) {
  tables(); memcpy(rom, r, sizeof rom); memcpy(pcm, p, sizeof pcm); memset(ram, 0, sizeof ram); memset(&ym, 0, sizeof ym);
  for (int i = 0; i < 18; i++) ym.ch[i / 2].op[i & 1].env = 511;
  pins = z80_init(&cpu); reg = nmi = ctl = status = 0; timer = clocks = pcm_on = 0; log_count = ticks = 0; pcm_vol = 15;
}
void snd_command(uint8_t c) { latch = c; nmi = 1; }

static uint8_t rd(uint16_t a) {
  if (a < 0x2000) return rom[a];
  if (a >= 0x4000 && a < 0x4800) return ram[a & 0x7ff];
  if (a == 0x8000) return status;
  if (a == 0xc000) return latch;
  return 0xff;
}
static void wr(uint16_t a, uint8_t v) {
  if (a >= 0x4000 && a < 0x4800) ram[a & 0x7ff] = v;
  else if (a == 0x8000) reg = v;
  else if (a == 0x8001) {
    if (reg == 2) timer = 0;
    if (reg == 4) { if (v & 0x80) status = 0; else ctl = v; }
    ym_write(&ym, reg, v); note_log(reg, v);
  } else if (a == 0xc000) { pcm_pos = v << 9; pcm_on = 1; adpcm_reset(); note_log(0xff, v); }
  else if (a == 0xd000) { pcm_end = ((v + 1) << 9); note_log(0xfe, v); }
  else if (a == 0xe000) pcm_vol = v & 15;
}

/* n samples at 55.6 kHz */
void snd_run(float *out, int n) {
  while (n--) {
    int s = 0;
    for (int i = 0; i < YM_CLOCKS; i++) {
      if (status & 0x80) pins |= Z80_INT; else pins &= ~Z80_INT;
      if (nmi) { pins |= Z80_NMI; nmi++; if (nmi > 8) nmi = 0; } else pins &= ~Z80_NMI;
      pins = z80_tick(&cpu, pins);
      if (pins & Z80_MREQ) {
        if (pins & Z80_RD) { Z80_SET_DATA(pins, rd(Z80_GET_ADDR(pins))); }
        else if (pins & Z80_WR) wr(Z80_GET_ADDR(pins), Z80_GET_DATA(pins));
      } else if ((pins & (Z80_IORQ | Z80_M1)) == (Z80_IORQ | Z80_M1)) { Z80_SET_DATA(pins, 0xff); }
    }
    if (ctl & 1 && ++timer >= (256 - 0x8e) * 4) { timer = 0; status |= 0xc0; ticks++; } /* timer 1 always has 8E here */
    ym.count++;
    for (int i = 0; i < 9; i++) s += channel(&ym.ch[i], ym.count);
    pcm_at += 400e3 / 48 / (4e6 / 72);
    if (pcm_at >= 1) {
      pcm_at -= 1;
      if (pcm_on) {
        if (pcm_pos >= pcm_end || pcm_pos >= 0x8000) { pcm_on = 0; pcm_sig = 0; }
        else { adpcm(pcm[pcm_pos >> 1] >> (pcm_pos & 1 ? 0 : 4) & 15); pcm_pos++; }
      }
    }
    *out++ = (s / 4096.f + (pcm_on ? pcm_sig / 2048.f * pcm_vol / 15 : 0)) * .25f;
  }
}

/* One channel by itself, for making the Amiga's instruments: regs is an instrument as in the ROM
 * (20 20 40 40 60 60 80 80 C0). Writes n samples, and both envelopes with their levels to env. */
void snd_note(const uint8_t *r, int fnum, int block, int off, float *out, int16_t *env, int n) {
  ym_t y; memset(&y, 0, sizeof y); tables();
  channel_t *c = &y.ch[0];
  for (int i = 0; i < 2; i++) { op_t *o = &c->op[i]; o->r20 = r[i]; o->r40 = r[2 + i]; o->r60 = r[4 + i]; o->r80 = r[6 + i]; o->env = 511; }
  c->c0 = r[8]; c->fnum = fnum; c->block = block; key(c, 1);
  for (int i = 0; i < n; i++) {
    if (i == off) key(c, 0);
    out[i] = channel(c, ++y.count) / 4096.f;
    for (int k = 0; k < 2; k++) env[2 * i + k] = att(c->op[k].env + level(c, &c->op[k]));
  }
}

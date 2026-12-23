/* Rygar main board, as a library for the analysis tools (see rygar_emu.py).
 *
 * The CPU is the cycle-stepped Z80 of rygar-emu (floooh/chips). Everything the
 * program does is recorded as it runs: which addresses are executed, read and
 * written, and by which instruction. Rendering follows MAME's tecmo.cpp.
 *
 * ROM space is numbered 0-BFFF for the fixed ROM and 10000-17FFF for the
 * banked ROM, so one set of tables covers both. */
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#define CHIPS_IMPL
#include "chips/z80.h"

#define FRAME_TICKS (384 * 264) /* 6 MHz, 59.18 Hz */
#define VBLANK_TICK (240 * 384)

typedef struct {
  z80_t cpu;
  uint64_t pins;
  uint8_t ram[0x3000]; /* C000-EFFF */
  uint8_t scroll[6];   /* F800-F805 */
  uint8_t bank, flip, irq;
  uint8_t in[16];      /* F800-F80F as read */
  uint32_t tick, frame;
} machine_t;

/* flags in access[]: what a traced run did with each address */
enum { A_OP = 1, A_ARG = 2, A_READ = 4, A_WRITE = 8 };

static machine_t m;
static uint8_t rom[0x18000];
static uint8_t gfx_char[0x10000], gfx_fg[0x40000], gfx_bg[0x40000], gfx_spr[0x40000];
uint8_t access_map[0x20000];
uint16_t last_reader[0x20000], last_writer[0x20000];
uint16_t cur_pc;
uint8_t sound_log[4096][4]; /* frame lo, frame hi, value, 0 */
uint32_t sound_count;
uint32_t halt_ticks; /* ticks spent in HALT during the last frame */
uint32_t frame_steps; /* instructions during the last frame */
uint16_t irq_pc;      /* where the last interrupt was taken */
uint32_t pc_ticks[0x10000];
int profile;
/* a watched address range logs (pc, addr, value, frame) */
uint32_t watch_log[65536][4];
uint32_t watch_count, watch_lo = 1, watch_hi = 0;
uint32_t break_pc = ~0u;
uint32_t break_hits;

static void decode(const uint8_t *src, uint8_t *dst, int tiles, int size) {
  for (int t = 0; t < tiles; t++)
    for (int y = 0; y < size; y++)
      for (int x = 0; x < size; x++) {
        int quad = size == 16 ? (y >> 3) * 2 + (x >> 3) : 0;
        int b = src[t * size * size / 2 + quad * 32 + (y & 7) * 4 + ((x & 7) >> 1)];
        dst[t * size * size + y * size + x] = (x & 1) ? b & 15 : b >> 4;
      }
}

void emu_reset(void) {
  uint8_t in[16];
  memcpy(in, m.in, 16);
  memset(&m, 0, sizeof m);
  memcpy(m.in, in, 16);
  m.pins = z80_init(&m.cpu);
}

void emu_init(const uint8_t *fixed, const uint8_t *banked, const uint8_t *chr,
              const uint8_t *fg, const uint8_t *bg, const uint8_t *spr) {
  memcpy(rom, fixed, 0xc000);
  memcpy(rom + 0x10000, banked, 0x8000);
  decode(chr, gfx_char, 1024, 8);
  decode(fg, gfx_fg, 1024, 16);
  decode(bg, gfx_bg, 1024, 16);
  decode(spr, gfx_spr, 4096, 8);
  emu_reset();
}

uint32_t emu_state_size(void) { return sizeof m; }
void *emu_state(void) { return &m; }
uint8_t *emu_ram(void) { return m.ram; }
uint8_t *emu_rom(void) { return rom; }
uint8_t *emu_in(void) { return m.in; }
uint8_t *emu_scroll(void) { return m.scroll; }
uint8_t *emu_gfx(int i) {
  return i == 0 ? gfx_char : i == 1 ? gfx_fg : i == 2 ? gfx_bg : gfx_spr;
}
void emu_regs(uint16_t *r) {
  z80_t *c = &m.cpu;
  uint16_t v[] = {c->af, c->bc, c->de, c->hl, c->ix, c->iy, c->sp, c->pc, c->af2, c->bc2, c->de2, c->hl2, m.bank};
  memcpy(r, v, sizeof v);
}

static uint32_t space(uint16_t a) {
  return a >= 0xf000 && a < 0xf800 ? 0x10000u + m.bank * 0x800 + (a & 0x7ff) : a;
}

/* What the data accesses of the instruction at each address touched (keyed like
 * access_map): 1 fixed ROM, 2 RAM, 4 banked window, 8 I/O; writes the same << 4. */
uint8_t access_class[0x20000];
static uint8_t class_of(uint16_t a) { return a < 0xc000 ? 1 : a < 0xf000 ? 2 : a < 0xf800 ? 4 : 8; }

/* Lockstep mode: the vertical blank interrupt comes only while the main program
 * waits for it, as in the 68000 version. wait_at marks the instructions that
 * branch back to the head of a wait loop (value: 1), or halt (2). */
uint8_t wait_at[0x10000];
static uint32_t cur_key;
uint8_t r_log[65536];
uint32_t r_count;
uint32_t pc_log[1 << 22], pc_count;     /* the instructions of the step, keyed */

static uint8_t rd(uint16_t a) {
  if (a < 0xc000) return rom[a];
  if (a < 0xf000) return m.ram[a - 0xc000];
  if (a < 0xf800) return rom[space(a)];
  if (a < 0xf810) return m.in[a & 15];
  return 0;
}

static void wr(uint16_t a, uint8_t v) {
  if (a >= 0xc000 && a < 0xf000) m.ram[a - 0xc000] = v;
  else if (a >= 0xf800 && a < 0xf806) m.scroll[a - 0xf800] = v;
  else if (a == 0xf806) {
    uint8_t *s = sound_log[sound_count++ & 4095];
    s[0] = m.frame; s[1] = m.frame >> 8; s[2] = v;
  } else if (a == 0xf807) m.flip = v & 1;
  else if (a == 0xf808) m.bank = (v >> 3) & 15;
}

/* Raises the interrupt (if irq) and runs until the main program waits for the
 * next one: returns the instruction count, 0 if it took over max_ticks. The
 * values `ld a,r` gives go to r_log. */
uint32_t emu_lockstep(int irq, uint32_t max_ticks) {
  uint64_t pins = m.pins;
  static uint8_t prefixed;
  static uint16_t prev;
  bool ed = false, ld_a_r = false;
  uint32_t steps = 0, rounds = 0;
  prefixed = 0;
  r_count = pc_count = 0;
  m.irq = irq;
  while (max_ticks--) {
    if (m.irq) pins |= Z80_INT; else pins &= ~Z80_INT;
    pins = z80_tick(&m.cpu, pins);
    if (pins & Z80_MREQ) {
      uint16_t a = Z80_GET_ADDR(pins);
      if (pins & Z80_RD) {
        uint8_t op = rd(a);
        Z80_SET_DATA(pins, op);
        if (pins & Z80_M1) {
          if (!prefixed) {
            if (ld_a_r) { r_log[r_count++ & 65535] = m.cpu.a; ld_a_r = false; }
            prev = cur_pc; cur_pc = a; cur_key = space(a); steps++;
            pc_log[pc_count++ & 0x3fffff] = cur_key;
            access_map[cur_key] |= A_OP;
            /* the second time round: the interrupt may have come in the middle of the first */
            if (!m.irq && wait_at[prev] == 1 && a < prev && a + 8 > prev && ++rounds == 2) { m.pins = pins; m.frame++; return steps; }
          } else if (ed && op == 0x5f) ld_a_r = true;
          ed = !prefixed && op == 0xed;
          prefixed = !prefixed && (op == 0xcb || op == 0xed || op == 0xdd || op == 0xfd);
        } else if (!((uint16_t)(a - cur_pc) < 4)) access_class[cur_key] |= class_of(a);
      } else if (pins & Z80_WR) {
        wr(a, Z80_GET_DATA(pins));
        access_class[cur_key] |= class_of(a) << 4;
        last_writer[a] = cur_pc;
        if (a >= watch_lo && a <= watch_hi) {
          uint32_t *w = watch_log[watch_count++ & 65535];
          w[0] = cur_pc; w[1] = a; w[2] = Z80_GET_DATA(pins); w[3] = m.frame;
        }
      }
    } else if ((pins & (Z80_IORQ | Z80_M1)) == (Z80_IORQ | Z80_M1)) {
      m.irq = rounds = 0;
      Z80_SET_DATA(pins, 0xff);
    }
  }
  m.pins = pins;
  return 0;
}

/* Runs until the start of the next vertical blank (line 240). */
uint32_t emu_frame(void) {
  uint64_t pins = m.pins;
  static bool in_fetch;
  static uint8_t prefixed;
  halt_ticks = frame_steps = 0;
  do {
    if (++m.tick >= FRAME_TICKS) m.tick = 0;
    if (m.tick == VBLANK_TICK + 1) m.irq = 1;
    if (m.irq) pins |= Z80_INT; else pins &= ~Z80_INT;
    pins = z80_tick(&m.cpu, pins);
    if (pins & Z80_HALT) halt_ticks++;
    if (profile) pc_ticks[cur_pc]++;
    if (pins & Z80_MREQ) {
      uint16_t a = Z80_GET_ADDR(pins);
      if (pins & Z80_RD) {
        Z80_SET_DATA(pins, rd(a));
        uint32_t s = space(a);
        if (pins & Z80_M1) {
          uint8_t op = rd(a);
          if (!prefixed) { cur_pc = a; frame_steps++; access_map[s] |= A_OP; if (a == break_pc) break_hits++; }
          else access_map[s] |= A_ARG;
          prefixed = !prefixed && (op == 0xcb || op == 0xed || op == 0xdd || op == 0xfd);
        } else if ((uint16_t)(a - cur_pc) < 4 && a < 0xc000) {
          access_map[s] |= A_ARG;
        } else {
          access_map[s] |= A_READ;
          last_reader[s] = cur_pc;
        }
      } else if (pins & Z80_WR) {
        uint8_t v = Z80_GET_DATA(pins);
        wr(a, v);
        access_map[a] |= A_WRITE;
        last_writer[a] = cur_pc;
        if (a >= watch_lo && a <= watch_hi) {
          uint32_t *w = watch_log[watch_count++ & 65535];
          w[0] = cur_pc; w[1] = a; w[2] = v; w[3] = m.frame;
        }
      }
    } else if ((pins & (Z80_IORQ | Z80_M1)) == (Z80_IORQ | Z80_M1)) {
      m.irq = 0;
      irq_pc = cur_pc;
      Z80_SET_DATA(pins, 0xff);
    }
  } while (m.tick != VBLANK_TICK);
  (void)in_fetch;
  m.pins = pins;
  m.frame++;
  return frame_steps;
}

/* ---- video: 256x224, palette indices, with the layer each pixel came from ---- */

static void put_tilemap(uint16_t *out, const uint8_t *vram, const uint8_t *gfx, int sx, int sy, int pal, uint8_t *pri, int layer) {
  for (int y = 16; y < 240; y++)
    for (int x = 0; x < 256; x++) {
      int u = (x + sx) & 511, v = (y + sy) & 255;
      int i = (v >> 4) * 32 + (u >> 4);
      int at = vram[i + 0x200], code = vram[i] | (at & 3) << 8;
      int p = gfx[code * 256 + (v & 15) * 16 + (u & 15)];
      if (p) { out[(y - 16) * 256 + x] = pal + (at >> 4) * 16 + p; pri[(y - 16) * 256 + x] = layer; }
    }
}

/* layers: bit 0 sprites, 1 text, 2 foreground, 3 background */
void emu_render(uint16_t *out, int layers) {
  static uint8_t pri[256 * 224];
  const uint8_t *r = m.ram;
  memset(pri, 0, sizeof pri);
  for (int i = 0; i < 256 * 224; i++) out[i] = 0x100;
  if (layers & 8) put_tilemap(out, r + 0x1c00, gfx_bg, (m.scroll[3] | m.scroll[4] << 8) + 48, m.scroll[5], 0x300, pri, 8);
  if (layers & 4) put_tilemap(out, r + 0x1800, gfx_fg, (m.scroll[0] | m.scroll[1] << 8) + 48, m.scroll[2], 0x200, pri, 4);
  if (layers & 2)
    for (int y = 16; y < 240; y++)
      for (int x = 0; x < 256; x++) {
        int i = (y >> 3) * 32 + (x >> 3), at = r[0x1400 + i];
        int p = gfx_char[(r[0x1000 + i] | (at & 3) << 8) * 64 + (y & 7) * 8 + (x & 7)];
        if (p) { out[(y - 16) * 256 + x] = 0x100 + (at >> 4) * 16 + p; pri[(y - 16) * 256 + x] = 2; }
      }
  if (!(layers & 1)) return;
  for (int a = 0x7f8; a >= 0; a -= 8) {
    const uint8_t *s = r + 0x2000 + a;
    if (!(s[0] & 4)) continue;
    static const uint8_t behind[4] = {0, 2, 6, 14};
    int size = 8 << (s[2] & 3), code = ((s[0] & 0xf0) << 4 | s[1]) & ~((1 << (s[2] & 3) * 2) - 1);
    int px = s[5] - ((s[3] & 0x10) << 4), py = s[4] - ((s[3] & 0x20) << 3), mask = behind[s[3] >> 6] | 1;
    for (int y = 0; y < size; y++)
      for (int x = 0; x < size; x++) {
        int X = px + x, Y = py + y - 16;
        if (X < 0 || X > 255 || Y < 0 || Y > 223) continue;
        int u = s[0] & 1 ? size - 1 - x : x, v = s[0] & 2 ? size - 1 - y : y;
        int tx = u >> 3, ty = v >> 3;
        int off = (tx & 1) | (ty & 1) << 1 | (tx & 2) << 1 | (ty & 2) << 2 | (tx & 4) << 2 | (ty & 4) << 3;
        int p = gfx_spr[((code + off) & 4095) * 64 + (v & 7) * 8 + (u & 7)];
        int i = Y * 256 + X;
        if (p && !(pri[i] & mask)) { out[i] = (s[3] & 15) * 16 + p; }
        if (p) pri[i] |= 1;
      }
  }
}

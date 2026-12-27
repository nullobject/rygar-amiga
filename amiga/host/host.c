/* audio.c on the build machine, with a Paula: see tools/checksound.py */
#include <stdint.h>
#include <string.h>
static int8_t mem[0x100000];
#include "../src/audio.c"
#include "../build/sound_data.c"

u16 regs[256]; u32 ptrs[4];
static struct { u32 at; int left, frac; } dma[4];
static u16 intreq;

void host_init(void) {
  memset(fm, 0, sizeof fm); memset(tracks, 0, sizeof tracks); memset(dma, 0, sizeof dma); memset(live, 0, sizeof live);
  queue_in = queue_out = mode = 0; changed = 1; intreq = 0;
  white_at = 0xe0000;
  audio_init();
}
void host_mem(u32 a, const int8_t *p, int n) { memcpy(mem + a, p, n); }

/* one tick of the program alone; what the channels did: tick, channel, event, instrument, note */
int host_tick(u8 (*out)[4]) {
  struct fm old[9]; int n = 0;
  memcpy(old, fm, sizeof fm);
  tick(1);
  for (int c = 0; c < 9; c++) {
    if (fm[c].fresh) { out[n][0] = c; out[n][1] = 1; out[n][2] = fm[c].instrument; out[n++][3] = fm[c].note; }
    else if (old[c].on && !fm[c].on) { out[n][0] = c; out[n][1] = 0; out[n][2] = 0; out[n++][3] = 0; }
    else if (old[c].on && old[c].note != fm[c].note) { out[n][0] = c; out[n][1] = 2; out[n][2] = fm[c].instrument; out[n++][3] = fm[c].note; }
    fm[c].fresh = 0;
  }
  return n;
}

/* a frame: the interrupt, then n samples of the left and right voices; returns bad accesses */
int host_frame(float *out, int n, u8 *used) {
  int bad = 0;
  regs[0x1e >> 1] = intreq; regs[0x9c >> 1] = 0;
  audio_vblank();
  intreq &= ~regs[0x9c >> 1];
  for (int v = 0; v < 4; v++) { used[v] = voices[v].sample ? 200 : voices[v].channel < 0 ? 255 : voices[v].channel; }
  for (int i = 0; i < n; i++) {
    float s[2] = {0, 0};
    for (int v = 0; v < 4; v++) {
      int per = AUD(v, 6);
      if (per < 124) { bad++; per = 124; }
      dma[v].frac += 3546895 / 44100;
      while (dma[v].frac >= per) {
        dma[v].frac -= per;
        dma[v].at++;
        if (--dma[v].left <= 0) { dma[v].at = AUDP(v); dma[v].left = AUD(v, 4) * 2; intreq |= 0x80 << v; if (dma[v].at & 1 || dma[v].at >= 0x100000 || !dma[v].left) bad++; }
      }
      s[(v + 1) >> 1 & 1] += mem[dma[v].at & 0xfffff] * AUD(v, 8) / 8192.f;
    }
    out[2 * i] = s[0] * .5f; out[2 * i + 1] = s[1] * .5f;
  }
  return bad;
}

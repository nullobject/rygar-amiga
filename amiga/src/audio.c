/* The sound. Three layers:
 *
 * - The arcade's sound program, written again from cpu_4h.bin: 9 tracks of music and 9 of
 *   effects play the original data. An effect takes over the FM channel of its number, and
 *   the music gets it back at the end. It runs at the arcade's 122 ticks a second, two or
 *   three at each vertical blank.
 * - The FM channels: the note, instrument and envelope of each.
 * - Paula: the four voices go to the channels that matter most. An instrument is up to four
 *   looped waves, one for each stage of its timbre, and a table with its volume by frame.
 *
 * Everything runs in the vertical blank interrupt. Audio DMA stays on: new pointers are taken
 * at the end of a wave, so there is never a click or a wait. */
#ifdef HOST
#include "host.h"
#else
#include "hw.h"
#endif
#include "audio.h"

/* an envelope, which sounds.py put among the waves */
#ifdef HOST
#define ENV(a) ((const u8 *)mem + (a))
#else
#define ENV(a) ((const u8 *)(a))
#endif

/* ---- FM channels ---- */
static struct fm {
  u8 on, fresh, cut, effect; /* fresh: started since the last frame; cut: silent at once when off */
  u8 instrument, att, note;
  s8 voice;
  u8 loud;                   /* this frame, 0-79 */
  u8 twice;                  /* louder by this: another channel has the same note */
  u16 age, released;         /* released: attenuation since the note was let go, in 1/8 */
  const struct instrument *sound; /* &instruments[instrument] */
} fm[9];

static u8 event; /* a channel does something new: Paula has to hear at once */

static void key_on(struct fm *f, u8 note) {
  f->on = f->fresh = 1; f->cut = 0; f->note = note; f->age = f->released = 0;
}

/* ---- the sound program ---- */
#define ACTIVE 1
#define ENDED 2
#define MUTED 4   /* an effect has the channel */
#define RELOAD 8  /* the instrument */
#define LEGATO 16

static struct track {
  struct fm *fm;
  u8 n; /* 0-17 */
  u8 flags, instrument, att, base, gate, loops;
  s8 transpose;
  u16 at, length, left, sounding, loop, ret;
} tracks[18]; /* music, effects */
#if !defined(HOST) && !defined(__VBCC__) && defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
_Static_assert(sizeof(struct track) == 24 && __builtin_offsetof(struct track, at) == 12, "checkengine.py track.at offset");
#endif
static struct track *live[19]; /* the active ones, and 0 */

static volatile u8 queue[32];
static volatile u8 queue_in, queue_out;
static u8 mode; /* 4261 */
static u8 changed; /* a track has ENDED or RELOAD set */
static u8 story_bgm; /* 0x32 is playing; on PAL it reaches 0x33's melody before 0x33 arrives */
static u16 run_wait, run_gone, vb_part;
static u8 vb_passed;
u8 audio_off;

static void sample_start(u8 start);

#define BYTE(a) song[(a) - SONG]
#define WORD(a) (BYTE(a) | BYTE((a) + 1) << 8)

static void all_end(u8 n) {
  struct track *t = tracks;
  queue_out = queue_in;
  for (; n; n--, t++)
    if (t->flags & ACTIVE) { t->flags = ACTIVE; t->at = 0x84c; t->left = 1; }
}

static void command(u8 c) {
  static const u8 choice[8] = {2, 0x1c, 2, 0x1c, 0x1b, 0x1d, 0x1b, 0x1d}; /* throwing the shield */
  u16 p;
  if (!c) { story_bgm = 0; all_end(15); changed = 1; return; }
  if (c >= 0xf8) { mode |= 1 << (c & 7); return; }
  if (c >= 0x40) return;
  if (c == 0x33 && story_bgm && (tracks[6].flags & ACTIVE) && tracks[6].at >= 0x107c) { story_bgm = 0; return; }
  if (c >= 0x30) story_bgm = c == 0x32;
  if (c == 2) c = choice[mode & 7];
  else if (c >= 5 && c < 0x30) mode &= 0x7f;
  changed = 1;
  for (p = WORD(SONG_TABLE + 2 * c); BYTE(p) != 0xff; p += 3) {
    u8 n = BYTE(p);
    struct track *t;
    if (n >= 16) { n -= 7; tracks[n - 9].flags = (tracks[n - 9].flags & ~RELOAD) | MUTED; }
    t = &tracks[n];
    t->flags = (t->flags & MUTED) | ACTIVE | RELOAD;
    t->at = WORD(p + 1);
    t->instrument = BYTE(t->at);
    t->left = 1;
    t->base = t->transpose = t->att = 0;
    t->gate = 1;
  }
}

/* reads a track up to its next note or rest */
static void advance(struct track *t) {
  struct fm *f = t->fm;
  u16 p = t->at;
  for (;;) {
    u8 b = BYTE(++p);
    if (b < 0x80) {
      if (t->flags & MUTED) break;
      event = 1;
      if ((b & 15) == 12) { f->on = 0; f->cut = 1; t->sounding = 0; break; }
      b = (u8)((b >> 4) * 12 + (b & 15) + t->transpose);
      if (t->flags & LEGATO) {
        f->note = b;
        if (!t->sounding) f->on = 0;
        break;
      }
      key_on(f, b);
      f->effect = t->n >= 9;
      t->sounding = t->gate & 0x80 ? 0x8001 - (t->gate & 0x7f) : t->gate;
      break;
    }
    if (b < 0xeb) { t->length = WORD(0x618 + 2 * (u8)((b ^ 0x80) + t->base)); continue; }
    switch (b) {
      case 0xeb: all_end(18); break;
      case 0xec: mode |= 0x80; break;
      case 0xed: mode &= 0x7f; break;
      case 0xee: mode |= 2; break;
      case 0xef: mode &= ~2; break;
      case 0xf0: t->instrument = BYTE(++p); t->flags |= RELOAD; changed = 1; break;
      case 0xf1: t->att = BYTE(++p); if (!(t->flags & MUTED)) f->att = t->att; break;
      case 0xf2: t->base = BYTE(++p); break;
      case 0xf3: t->transpose = BYTE(++p); break;
      case 0xf4: t->gate = BYTE(++p); if (!t->gate) t->gate = 1; break;
      case 0xf5: t->flags |= LEGATO; break;
      case 0xf6: t->flags &= ~LEGATO; break;
      case 0xf7: p = WORD(p + 1) - 1; break;
      case 0xf8: t->loops = BYTE(++p); t->loop = p; break;
      case 0xf9: if (--t->loops) p = t->loop; break;
      case 0xfa: t->ret = p + 2; p = WORD(p + 1) - 1; break;
      case 0xfb: p = t->ret; break;
      case 0xfc: sample_start(BYTE(p + 2)); p += 3; break;
      case 0xfd: t->transpose += (s8)BYTE(++p); break;
      default:
        t->flags = (t->flags & 7) | ENDED;
        changed = 1;
        if (t->n >= 9) {
          u8 *m = &t[-9].flags;
          if (*m & ACTIVE) *m |= RELOAD;
          *m &= ~MUTED;
        }
        return;
    }
    if (b == 0xeb) p = t->at; /* the end that all_end() gave this track too */
  }
  t->at = p;
  t->left = t->length;
}

/* The next tick, when the n - 1 before it did nothing but count. Returns how many ticks from
 * now the next one is that does more. */
static u16 tick(u16 n) {
  struct track *t, **l;
  u16 wait = 0x7fff;
  for (l = live; (t = *l); l++) {
    if (!(t->flags & ACTIVE)) continue;
    if (t->sounding) {
      if (!(t->sounding -= n)) { if (!(t->flags & MUTED)) t->fm->on = 0, event = 1; }
      else if (t->sounding < wait) wait = t->sounding;
    }
    if (!(t->left -= n)) {
      advance(t);
      if (t->sounding && t->sounding < wait) wait = t->sounding;
    }
    if (t->left < wait) wait = t->left;
  }
  if (queue_out != queue_in) {
    u8 c = queue[queue_out];
    queue_out = (queue_out + 1) & 31;
    command(c);
  }
  if (!changed) return wait ? wait : 1;
  changed = 0;
  event = 1;
  for (l = live, t = tracks; t < tracks + 18; t++) {
    struct fm *f = t->fm;
    if (!(t->flags & ACTIVE)) continue;
    if (t->flags & ENDED) {
      u8 muted = t->flags & MUTED;
      t->flags = muted;
      if (!muted) f->on = 0;
      continue;
    }
    *l++ = t;
    if ((t->flags & (MUTED | RELOAD)) == RELOAD) {
      t->flags &= ~RELOAD;
      f->instrument = t->instrument;
      f->sound = &instruments[t->instrument];
      f->att = t->att;
    }
  }
  *l = 0;
  return 1;
}

/* n ticks */
static void run(u8 n) {
  while (n) {
    if (queue_out != queue_in || changed) n--;
    else if (run_wait > n) { run_wait -= n; run_gone += n; return; }
    else { n -= run_wait; run_gone += run_wait - 1; }
    run_wait = tick(run_gone + 1);
    run_gone = 0;
  }
}

/* ---- Paula ---- */
static struct voice {
  s8 channel;       /* FM channel, or -1 */
  u8 stage, level;  /* the wave playing: instrument * 4 + stage, or FF */
  u8 note, score;
  u8 instrument;    /* of that wave, which is right while the note's age is in from-until */
  u16 from, until;
  u16 piece, pieces; /* of a sample: the next one, and how many are left */
  u8 sample;        /* playing one: 1, or 2 when only silence is to come */
} voices[4];

u32 white_at;

#define AUD(v, r) REG(0xa0 + ((v) << 4) + (r))
#define AUDP(v) REGP(0xa0 + ((v) << 4))

static void quiet(u8 v) {
  AUD(v, 8) = 0;
  AUDP(v) = silence;
  AUD(v, 4) = 1;
  AUD(v, 6) = 400;
  voices[v].channel = -1;
  voices[v].stage = 0xff;
  voices[v].score = 0;
  voices[v].sample = 0;
}

static void next_piece(u8 v) {
  struct voice *o = &voices[v];
  if (o->pieces) {
    AUDP(v) = pieces[o->piece].at;
    AUD(v, 4) = pieces[o->piece].words;
    o->piece++;
    o->pieces--;
  } else {
    AUDP(v) = silence;
    AUD(v, 4) = 1;
    o->sample = 2;
  }
}

static void sample_start(u8 start) {
  u8 v, best = 0, i;
  for (v = 0; v < 4; v++) if (voices[v].sample) { quiet(v); best = v; break; }
  if (start == 0xfe) return;
  if (v == 4) for (v = 1; v < 4; v++) if (voices[v].score < voices[best].score) best = v;
  i = start == 0 ? 0 : start == 6 ? 1 : 2;
  if (voices[best].channel >= 0) fm[voices[best].channel].voice = -1;
  voices[best].channel = -1;
  voices[best].stage = 0xff;
  voices[best].score = 255;
  voices[best].sample = 1;
  voices[best].piece = samples[i].first;
  voices[best].pieces = samples[i].count;
#ifndef HOST
  /* stop DMA on this voice for >= 2 scanlines so piece 0 starts clean without tearing or losing its IRQ */
  AUD(best, 8) = 0;
  REG(0x96) = 1 << best;
  { u8 n = 3, last = REG(0x06) >> 8; while (n) { u8 cur = REG(0x06) >> 8; if (cur != last) { last = cur; n--; } } }
#endif
  REG(0x9c) = 0x80 << best;
  AUD(best, 6) = SAMPLE_PERIOD;
  AUD(best, 8) = audio_off ? 0 : 56; /* as loud as one operator, see HEADROOM in sounds.py */
  next_piece(best);
#ifndef HOST
  REG(0x96) = 0x8000 | (1 << best);
#endif
}

/* how much a channel is heard now, 0-79 */
static u8 loudness(struct fm *f) {
  const struct instrument *i = f->sound;
  u16 a = i->frames, last;
  if (f->on) f->cut = 0;
  last = f->age;
  if (last >= a) last = a - 1;
  a = f->released >> 3;
  a += ENV(i->env)[last];
  a += f->att;
  if (a < SILENT) return SILENT - a;
  if (!f->on) f->cut = 1; /* it won't come back */
  return 0;
}

/* The period of a note for the waves of the first level. semitone[] is for octave 0 and 64
 * samples to a cycle, times 16; scale is 4096 for an instrument like that. */
static u16 period(const struct instrument *i, u8 note) {
  u8 octave = 0;
  while (note >= 12) { note -= 12; octave++; }
  octave &= 7;
  return (u16)(((MULU(semitone[note], i->scale) >> octave) + 0x8000) >> 16);
}

static void show(u8 v, struct fm *f) {
  struct voice *o = &voices[v];
  const struct instrument *i = f->sound;
  u8 stage = 0, level = 0;
  if (o->stage != 0xff && o->instrument == f->instrument && o->note == f->note && f->age >= o->from && f->age < o->until) goto same;
  while (stage + 1 < i->stages && f->age >= i->from[stage + 1]) stage++;
  o->instrument = f->instrument;
  o->from = stage ? i->from[stage] : 0;
  o->until = stage + 1 < i->stages ? i->from[stage + 1] : 0xffff;
  stage += f->instrument * 4;
  if (o->stage != stage || o->note != f->note) {
    u16 p = period(i, f->note);
    while (p < 126 && level + 1 < i->levels) { p <<= 1; level++; }
    if (p < 124) p = 124;
    AUD(v, 6) = p;
    o->note = f->note;
    if (o->stage != stage || o->level != level) {
      o->stage = stage;
      o->level = level;
      if (i->noise) {
        AUD(v, 4) = WHITE_BYTES / 2;
        AUDP(v) = white_at;
      } else {
        AUD(v, 4) = i->words >> level;
        for (level += i->first, stage &= 3; stage; stage--) level += i->levels;
        AUDP(v) = wave_at[level];
      }
    }
  }
same:
  stage = f->loud + f->twice;
  AUD(v, 8) = audio_off ? 0 : volume[stage < SILENT ? SILENT - stage : 0];
}

static void share(void) {
  u8 v, c, note;
  struct fm *f, *k;
  u16 left;
  for (f = fm, left = 9; left; left--, f++) { f->twice = 0; f->loud = f->cut && !f->on ? 0 : loudness(f); }
  for (f = fm, left = 9; left; left--, f++) {
    s8 w = f->voice;
    if (w < 0) continue;
    if (!f->loud) { f->voice = -1; quiet(w); }
    else { u8 score = f->loud; if (f->effect) score += 60; voices[w].score = score; }
  }
  for (f = fm, c = 0; c < 9; c++, f++) {
    u8 best = 0, score = f->loud;
    if (!score || f->voice >= 0) continue;
    note = f->note;
    for (k = fm, left = 9; left; left--, k++) /* the same note twice is only louder */
      if (k->note == note && k->voice >= 0 && k->sound == f->sound && k->loud + 4 >= score) break;
    if (left) { k->twice = 4; continue; }
    if (f->effect) score += 60;
    for (v = 1; v < 4; v++) if (voices[v].score < voices[best].score) best = v;
    /* a note that already sounds elsewhere is not cut for one that is hardly louder */
    if (voices[best].score && score <= voices[best].score + (f->fresh ? 0 : 8)) continue;
    if (voices[best].channel >= 0) fm[voices[best].channel].voice = -1;
    voices[best].channel = c;
    voices[best].score = score;
    f->voice = best;
  }
}

void audio_init(void) {
  u8 i;
  u32 s = 0x12345679;
  u16 n;
  changed = 1;
  story_bgm = 0;
  run_wait = run_gone = vb_part = vb_passed = 0;
  if (white_at) {
#ifdef HOST
    u8 *p = (u8 *)(mem + white_at);
    for (n = WHITE_BYTES / 4; n; n--) {
      s ^= s << 13; s ^= s >> 17; s ^= s << 5;
      *p++ = (u8)(s >> 24); *p++ = (u8)(s >> 16); *p++ = (u8)(s >> 8); *p++ = (u8)s;
    }
#else
    u32 *p = (u32 *)white_at;
    for (n = WHITE_BYTES / 4; n; n--) {
      s ^= s << 13; s ^= s >> 17; s ^= s << 5;
      *p++ = s;
    }
#endif
  }
  for (i = 0; i < 18; i++) { tracks[i].n = i; tracks[i].fm = &fm[i < 9 ? i : i - 9]; }
  for (i = 0; i < 9; i++) { fm[i].voice = -1; fm[i].cut = 1; fm[i].sound = instruments; }
  for (i = 0; i < 4; i++) quiet(i);
  REG(0x9e) = 0xff; /* no modulation */
  REG(0x96) = 0x820f;
}

void audio_command(u8 c) {
  u8 n = (queue_in + 1) & 31;
  if (n == queue_out) return;
  queue[queue_in] = c;
  queue_in = n;
}

/* the notes come back by themselves, see show(); a sample that is playing stays silent */
void audio_mute(void) {
  u8 v;
  audio_off ^= 1;
  for (v = 0; v < 4; v++) AUD(v, 8) = 0;
}

void audio_vblank(void) {
  struct fm *f;
  u8 v;
  u16 left, requests = REG(0x1e), ack = 0;
  if (audio_off & 2) return;
  if (requests & 0x780) {
    for (v = 0; v < 4; v++)
      if (voices[v].sample && requests & 0x80 << v) {
        ack |= 0x80 << v;
        if (voices[v].sample == 2) quiet(v);
        else next_piece(v);
      }
    if (ack) REG(0x9c) = ack;
  }
  vb_part += 624; /* 122 ticks a second */
  run(vb_part >> 8);
  vb_part &= 255;
  /* the volumes follow at half the rate when there is nothing new */
  vb_passed++;
  if (event || vb_passed > 1) {
    event = 0;
    share();
    for (f = fm, left = 9; left; left--, f++) if (f->voice >= 0) show(f->voice, f);
    for (f = fm, left = 9; left; left--, f++) {
      if (f->cut) continue;
      f->fresh = 0;
      if (f->age < 0x7fff) f->age += vb_passed;
      if (!f->on && f->released < 0x1000) {
        u16 r = f->sound->release;
        if (vb_passed > 1) r += r;
        f->released += r;
      }
    }
    vb_passed = 0;
  }
}

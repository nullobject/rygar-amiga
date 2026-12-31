/* Rygar's sound: the arcade's sound program and an FM chip played by Paula. See audio.c. */
#ifndef AUDIO_H
#define AUDIO_H

/* made by tools/sounds.py */
struct instrument {
  u16 scale;      /* the period of a note, see period() */
  u16 words;      /* length of the waves of the first level, each next one has half */
  u8 levels;
  u8 stages, first; /* timbres one after the other, from wave_at[first] */
  u8 frames, release; /* length of env; what the volume loses in a frame, in 1/8 of a step */
  u8 noise;       /* 1: play the boot-filled WHITE_BYTES buffer in white_at */
  u32 env;        /* attenuation by frame, in steps of 0.75 dB; the last one stays: where it is, among the waves */
  u8 from[4];     /* the frame each stage starts */
};
struct piece { u32 at; u16 words; };
struct sample { u16 first, count; };

extern const u8 song[];              /* the sound ROM from SONG up: tables and tracks */
extern const struct instrument instruments[];
extern const u32 wave_at[];          /* by stage, then level */
extern const u16 semitone[12];
extern const u32 volume_at;          /* Paula's volumes, by attenuation: where they are, among the waves */
extern const struct piece pieces[];  /* of the samples */
extern const struct sample samples[];
#define SONG 0x600
#define SONG_TABLE 0x7cb
#define SILENT 80                    /* no sound from this attenuation on */
#define SAMPLE_PERIOD 426
#define WHITE_BYTES 8192             /* 0.29 s @ 28.6 kHz, filled once in audio_init() */
extern const u32 silence;
extern u32 white_at;

void audio_init(void);
void audio_vblank(void);
void audio_command(u8 c);
/* the keys P and M, see level3 in start.s */
extern volatile u8 audio_paused;     /* nothing moves on, the voices' DMA is off */
extern u8 audio_loud;                /* the volume of a sample; 0: all is silent */

#endif

/* The custom chips, the memory map and the arcade's memory as the engine sees them. */
#ifndef HW_H
#define HW_H

typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned long u32;
typedef signed char s8;
typedef short s16;
typedef long s32;

/* 16-bit results of the 68000's own division: in C both sides would become 32 bits and go through a library */
u16 divu(__reg("d0") u32 a, __reg("d1") u16 b) = "\tdivu.w\td1,d0";
u16 modu(__reg("d0") u32 a, __reg("d1") u16 b) = "\tdivu.w\td1,d0\n\tswap\td0";
#define DIVU(a, b) divu((u16)(a), b)
#define MODU(a, b) modu((u16)(a), b)

#define REG(o) (*(volatile u16 *)(0xdff000 + (o)))
#define REGP(o) (*(volatile u32 *)(0xdff000 + (o)))
#define CIAA(o) (*(volatile u8 *)(0xbfe001 + ((o) << 8)))

/* Memory, all chip RAM. The boot block loads everything up to WORK. */
#define BANKED 0x20000 /* the arcade's banked ROM */
#define IMAGE 0x30000  /* the middle of the Z80's address space, see transz80.py */
#define GFX 0x38000    /* characters, foreground, background and sprites as in the ROMs */
#define WORK 0xa0000
#define VARS 0xec800     /* the variables, see link.ld; stacks from fd000 */

#define GFX_CHAR ((const u8 *)GFX)
#define GFX_FG (GFX_CHAR + 0x8000)
#define GFX_BG (GFX_FG + 0x20000)
#define GFX_SPR (GFX_BG + 0x20000)

#define Z80(a) ((u8 *)(IMAGE + (s16)(a)))
#define TEXT_RAM Z80(0xd000)
#define FG_RAM Z80(0xd800)
#define BG_RAM Z80(0xdc00)
#define SPRITE_RAM Z80(0xe000)
#define PALETTE_RAM Z80(0xe800)
#define INPUTS Z80(0xf800)
#define SCROLL Z80(0xf810)

/* start.s, rt.s */
extern volatile u16 vblanks;
extern volatile u8 key_down[128];
void game_boot(void);
void game_tick_c(void);
u16 sprite_list(const u8 *end, u32 n, const u8 **list); /* those of n entries that are on, last to first */
extern u16 no_sprites; /* the next step's sprite list won't be drawn */
void copy_longs(u32 *to, const u32 *from, u32 n);
u16 diff_words(const u8 *now, u8 *shadow, u16 *list, u32 longs, const u8 *base); /* offsets from base of the words that changed */

/* an 8 x 8 tile of a sprite: t has the plane bits of two pixels for each byte value. Three
 * planes bpr bytes apart to dst, the mask three times to dst + mask; flip bit 0 x, bit 1 y */
void convert(const u8 *src, const u32 *t, u8 *dst, u32 bpr, u32 mask, u32 flip);

#endif

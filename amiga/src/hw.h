/* The custom chips, the memory map and the arcade's memory as the engine sees them. */
#ifndef HW_H
#define HW_H

typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned long u32;
typedef signed char s8;
typedef short s16;
typedef long s32;

/* The C code is for vbcc and for GCC with AmigaOS support, see the Makefile */
#ifdef __VBCC__
#define RARE
#define SMALL
#define NOINLINE
#define INLINE inline
/* 16-bit results of the 68000's own division: in C both sides would become 32 bits and go through a library */
u16 divu(__reg("d0") u32 a, __reg("d1") u16 b) = "\tdivu.w\td1,d0";
u16 modu(__reg("d0") u32 a, __reg("d1") u16 b) = "\tdivu.w\td1,d0\n\tswap\td0";
#define DIVU(a, b) divu((u16)(a), b)
#define MODU(a, b) modu((u16)(a), b)
/* and of multiplication: 16 by 16 bits, where C multiplies 32 by 32 in three steps. That goes for a[i]
 * too when the size of an element is no power of two */
__regsused("d0/d1") u32 mulu(__reg("d0") u16 a, __reg("d1") u16 b) = "\tmulu.w\td1,d0";
#define MULU(a, b) mulu(a, b)
/* v to four bytes, two apart */
__regsused("") void movep(__reg("d0") u32 v, __reg("a0") u8 *to) = "\tmovep.l\td0,(0,a0)";
/* v >> 16 */
__regsused("d0") u16 high(__reg("d0") u32 v) = "\tswap\td0";
/* are 16 bytes not the same? */
__regsused("d0/d1/a0/a1") u32 differ(__reg("a0") const u32 *a, __reg("a1") const u32 *b) =
  "\tmove.l\t(a0)+,d0\n\tsub.l\t(a1)+,d0\n\tmove.l\t(a0)+,d1\n\tsub.l\t(a1)+,d1\n\tor.l\td1,d0\n"
  "\tmove.l\t(a0)+,d1\n\tsub.l\t(a1)+,d1\n\tor.l\td1,d0\n\tmove.l\t(a0),d1\n\tsub.l\t(a1),d1\n\tor.l\td1,d0";
__regsused("d0") u16 blitter_busy(void) = "\tmoveq\t#$40,d0\n\tand.b\t$dff002,d0";
/* waits until the blitter is ready */
__regsused("") void blitter_done(void) = "\ttst.w\t$dff002\n\tbtst\t#6,$dff002\n\tbne.s\t*-8";
#else
/* what runs now and then: one copy is enough */
#define RARE __attribute__((noinline))
#define NOINLINE __attribute__((noinline))
/* and what speed does not matter for at all: compiled for size */
#define SMALL __attribute__((noinline, optimize("Os")))
#define INLINE inline __attribute__((always_inline))
/* GCC does these well by itself */
#define DIVU(a, b) ((u16)((u16)(a) / (u16)(b)))
#define MODU(a, b) ((u16)((u16)(a) % (u16)(b)))
#define MULU(a, b) ((u32)(u16)(a) * (u16)(b))
static INLINE void movep(u32 v, u8 *to) { __asm__ volatile ("movep%.l %0,%1@(0)" : : "d"(v), "a"(to) : "memory"); }
#define high(v) ((u16)((v) >> 16))
#define differ(a, b) ((a)[0] != (b)[0] || (a)[1] != (b)[1] || (a)[2] != (b)[2] || (a)[3] != (b)[3])
#define blitter_busy() (*(volatile u16 *)0xdff002 & 0x4000)
#define blitter_done() do { (void)blitter_busy(); while (blitter_busy()) ; } while (0)
#endif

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

/* The arcade program's variables. The two players' are in a block each, 1's from C09E and 2's from C18E on: what is
 * called _1P is player 1's, also while player 2 plays */
#define IN_GAME (*Z80(0xc029) & 1) /* the demo counts too */
#define IN_DEMO (*Z80(0xc02e) & 0x20)
#define CREDITS (*Z80(0xc03a))
#define PLAYER_AT (Z80(0xc032)[0] | Z80(0xc032)[1] << 8) /* 30 bytes into the block of the player whose turn it is */
#define LIVES_1P (*Z80(0xc0a0))
#define POWERS_1P (*Z80(0xc0ee))      /* bit 2: nothing can hurt */
#define ROUND_1P (*Z80(0xc104))       /* the first is 0 */
#define SKY_TABLE 0x5531              /* in ROM: for each round the colour behind it all */

/* start.s, rt.s */
extern volatile u16 vblanks;
extern volatile u8 key_down[128];
void game_boot(void);
void game_tick_c(void);
u16 sprite_list(const u8 *end, u32 n, const u8 **list); /* those of n entries that are on, last to first */
extern u16 no_sprites; /* the next step's sprite list won't be drawn */
/* 8 pixels of 4 bits, left one first, to a byte for each plane: t has the plane bits of each pixel value */
#ifdef __VBCC__
u32 eight(__reg("a0") const u8 *s, __reg("a1") const u32 *t);
#else
u32 eight(const u8 *s __asm__("a0"), const u32 *t __asm__("a1"));
#endif
void copy_longs(u32 *to, const u32 *from, u32 n);
u16 diff_words(const u8 *now, u8 *shadow, u16 *list, u32 longs, const u8 *base); /* offsets from base of the words that changed */

/* an 8 x 8 tile of text: t has the plane bits of two pixels for each byte value. Three planes bpr bytes apart
 * to dst, the mask three times to dst + mask */
void convert(const u8 *src, const u32 *t, u8 *dst, u32 bpr, u32 mask);
/* a whole sprite, tiles of them high, with the 2x2 mixes (the odd lines' table at t + 256 longs): its planes are
 * bpr bytes apart. src has the tiles of each pair of columns, left to right as they are drawn: from the top one
 * down, the left and the right one of each. flip bit 0 mirrors every tile, bit 1 draws the lines from the last up */
void convert_bob(const u8 **src, const u32 *t, u8 *dst, u32 bpr, u32 mask, u32 flip, u32 tiles);
/* a strip of a hardware sprite, 16 pixels wide and tiles of them high: for each line two words of planes 0 and 1
 * to dst, and after all of those two of planes 2 and 3. src has the left and the right tile of each pair, top to
 * bottom as they are drawn; with flip bit 1 their lines are read from the last one up */
void convert_strip(const u8 **src, const u32 *t, u16 *dst, u32 tiles, u32 flip);

#endif

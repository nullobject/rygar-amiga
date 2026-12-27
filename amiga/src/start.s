; Entry of the loaded program, the interrupts, and the parts of the engine in assembly.
; The boot block jumps to _start in supervisor mode with interrupts and DMA off.

STACK	equ	$fe000			; the engine's, and below it the game's main thread
GSTACK	equ	$ff000

	xdef	_start,_vblanks,_key_down,_game_boot,_game_tick_c,_diff_words,_convert,_sprite_list,_copy_longs,_blit_sprites,_eight,_eight_dither
	xdef	read_r,sound_out
	xref	_slow_sprite,_find_bob,_main,_audio_vblank,_audio_command,__bss_start,_end,_SDA_BASE_
	ifnd	BENCH
	xref	_pad_vblank
	endc

	section	code,code
_start:
	lea	STACK,sp
	lea	__bss_start,a0
	lea	_end,a1
.clear:	clr.l	(a0)+
	cmp.l	a1,a0
	bcs.s	.clear
	lea	$8,a0				; anything unexpected: a red screen
	lea	crash,a1
	moveq	#61,d0
.vec:	move.l	a1,(a0)+
	dbra	d0,.vec
	move.l	#level3,$6c
	lea	_SDA_BASE_,a4			; C finds its variables with a4: set it wherever C is called
	jsr	_main
	bra.s	*

crash:	move.w	#$7fff,$dff09a
	move.w	#$7fff,$dff096
.loop:	move.w	#$f00,$dff180
	bra.s	.loop

level3:	movem.l	d0-d2/a0-a1/a4,-(sp)
	lea	_SDA_BASE_,a4
	move.w	#$20,$dff09c
	addq.w	#1,_vblanks
	moveq	#-1,d2
	btst	#3,$bfed01			; a key?
	beq.s	.nokey
	move.b	$bfec01,d0
	bset	#6,$bfee01			; acknowledge: hold the line for 85 us or more across audio_vblank
	moveq	#0,d2
	move.b	$dff006,d2
	not.b	d0
	ror.b	#1,d0
	moveq	#0,d1
	move.b	d0,d1
	and.w	#$7f,d1
	lea	_key_down,a0
	not.b	d0
	and.b	#$80,d0
	move.b	d0,(a0,d1.w)
.nokey:
	ifnd	BENCH
	jsr	_pad_vblank			; after the key: what is held in this frame, for a step of the game
	endc
	jsr	_audio_vblank
	tst.w	d2
	bmi.s	.done
	move.b	$dff006,d0			; already >= 2 full scanlines (~128 us >= 85 us) without PAL 312->0 wrap?
	sub.b	d2,d0
	cmp.b	#3,d0
	bcs.s	.wait
	cmp.b	#64,d0
	bcs.s	.rel
.wait:	moveq	#1,d1				; fallback: wait 2 raster line transitions (wrap-safe)
.wline:	move.b	$dff006,d0
.wedge:	cmp.b	$dff006,d0
	beq.s	.wedge
	dbra	d1,.wline
.rel:	bclr	#6,$bfee01
.done:	movem.l	(sp)+,d0-d2/a0-a1/a4
	rte

_game_boot:
	lea	$30000,a0
	lea	$20000,a1
	move.l	#GSTACK,d0
	jmp	game_start
_game_tick_c:
	jmp	game_tick

; the Z80's refresh counter, which the game takes for random numbers
read_r:
	ifd	BENCH
	moveq	#89,d0
	else
	move.b	$dff007,d0
	endc
	add.b	seed,d0
	move.b	d0,seed
	and.b	#$7f,d0
	rts
; the game sends a sound command: d0. The translated code may still need the flags after it
sound_out:
	move.w	sr,-(sp)
	movem.l	d0-d1/a0-a1/a4,-(sp)
	lea	_SDA_BASE_,a4
	and.l	#$ff,d0
	move.l	d0,-(sp)
	jsr	_audio_command
	addq.l	#4,sp
	movem.l	(sp)+,d0-d1/a0-a1/a4
	move.w	(sp)+,ccr
	rts

; u32 eight(a0 const u8 *s, a1 const u32 *t): see hw.h
two	macro
	moveq	#0,d1
	move.b	(a0)+,d1
	add.w	d1,d1
	add.w	d1,d1
	move.w	d1,a2
	lsr.w	#4,d1
	and.w	#$3c,d1
	\1.l	(a1,d1.w),d0
	add.l	d0,d0
	move.w	a2,d1
	and.w	#$3c,d1
	or.l	(a1,d1.w),d0
	endm
_eight:	move.l	a2,-(sp)
	two	move
	add.l	d0,d0
	two	or
	add.l	d0,d0
	two	or
	add.l	d0,d0
	two	or
	move.l	(sp)+,a2
	rts

; u32 eight_dither(a0 const u8 *s, a1 const u32 *t): t[0..15] even X, t[16..31] odd X
two_d	macro
	moveq	#0,d1
	move.b	(a0)+,d1
	add.w	d1,d1
	add.w	d1,d1
	move.w	d1,a2
	lsr.w	#4,d1
	and.w	#$3c,d1
	\1.l	(a1,d1.w),d0
	add.l	d0,d0
	move.w	a2,d1
	and.w	#$3c,d1
	or.l	64(a1,d1.w),d0
	endm
_eight_dither:
	move.l	a2,-(sp)
	two_d	move
	add.l	d0,d0
	two_d	or
	add.l	d0,d0
	two_d	or
	add.l	d0,d0
	two_d	or
	move.l	(sp)+,a2
	rts

; void copy_longs(u32 *to, const u32 *from, u32 n)
_copy_longs:
	move.l	4(sp),a1
	move.l	8(sp),a0
	move.l	12(sp),d0
	move.w	d0,d1
	lsr.w	#3,d1
	beq.s	.few
	movem.l	d2-d7/a2-a3,-(sp)
	subq.w	#1,d1
.eight:	movem.l	(a0)+,d2-d7/a2-a3
	movem.l	d2-d7/a2-a3,(a1)
	lea	32(a1),a1
	dbra	d1,.eight
	movem.l	(sp)+,d2-d7/a2-a3
.few:	and.w	#7,d0
	bra.s	.in
.one:	move.l	(a0)+,(a1)+
.in:	dbra	d0,.one
	rts

; u16 diff_words(const u8 *now, u8 *shadow, u16 *list, u32 longs, const u8 *base)
_diff_words:
	movem.l	d2-d3/a2-a3,-(sp)
	move.l	20(sp),a0
	move.l	24(sp),a1
	move.l	28(sp),a2
	move.l	36(sp),a3
	moveq	#0,d0
	move.l	32(sp),d1
	beq.s	.end
	subq.w	#1,d1
.next:	cmpm.l	(a0)+,(a1)+
	dbne	d1,.next
	beq.s	.end
	move.l	a0,d2
	sub.l	a3,d2
	subq.w	#4,d2
	move.w	-4(a0),d3
	cmp.w	-4(a1),d3
	beq.s	.second
	move.w	d3,-4(a1)
	move.w	d2,(a2)+
	addq.w	#1,d0
.second:
	addq.w	#2,d2
	move.w	-2(a0),d3
	cmp.w	-2(a1),d3
	beq.s	.go
	move.w	d3,-2(a1)
	move.w	d2,(a2)+
	addq.w	#1,d0
.go:	dbra	d1,.next
.end:	movem.l	(sp)+,d2-d3/a2-a3
	rts

; void blit_sprites(const struct quick *q, const u8 **list, u32 n): see struct quick in main.c
_blit_sprites:
	movem.l	d2-d7/a2-a6,-(sp)
	movem.l	48(sp),d5-d7
	move.l	d5,a5
	move.l	d6,a4
	lea	$dff000,a6
	bra	.in
.sprite:
	move.l	(a4)+,a2
	move.l	(a2),d1
	cmp.b	#$c0,d1				; the sun is behind the background
	bcc	.in
.soft:	move.w	a2,d0				; its number
	and.w	#$3f8,d0
	lsr.w	#1,d0
	move.l	(a5),a0
	cmp.l	(a0,d0.w),d1
	bne	.changed
	lsr.w	#1,d0
	add.w	d0,a0
	move.w	512(a0),d0
	move.l	8(a5),a0
	move.l	(a0,d0.w),d6			; its box: line, lines, word, words
	move.l	4(a5),a0
	move.l	(a0,d0.w),a1
	moveq	#0,d2
	move.b	d6,d2
	lsr.w	#8,d6
	lsl.w	#4,d6
	moveq	#0,d4
	move.b	5(a2),d4
	btst	#4,d1
	beq.s	.right
	sub.w	#256,d4
.right:	add.w	d6,d4
	bpl.s	.in_left
	move.w	d2,d0				; not to be seen at all?
	lsl.w	#4,d0
	add.w	d4,d0
	ble	.in
	bra	.slow
.in_left:
	add.w	22(a5),d4			; d4 x in the words fetched
	swap	d6
	moveq	#0,d3
	move.b	d6,d3
	beq	.in				; empty
	lsr.w	#8,d6
	moveq	#0,d5
	move.b	4(a2),d5
	btst	#5,d1
	beq.s	.below
	sub.w	#256,d5
.below:	add.w	d6,d5				; d5 y
	cmp.w	20(a5),d5
	blt	.slow
	move.w	d5,d6
	add.w	d3,d6
	cmp.w	52(a5),d6
	bgt	.slow
	move.w	d4,d6
	lsr.w	#4,d6
	move.w	d6,d0
	add.w	d2,d0
	cmp.w	#17,d0
	bhi	.slow
	add.w	24(a5),d5
	and.w	#255,d5
	add.w	d5,d5
	move.l	12(a5),a0
	move.w	(a0,d5.w),d5
	add.w	26(a5),d5
	add.w	d6,d6
	add.w	d6,d5
	cmp.w	#30720,d5			; RING
	bcs.s	.once
	sub.w	#30720,d5
.once:	move.l	12(a5),a0			; over its end?
	move.w	d3,d0
	add.w	d0,d0
	move.w	(a0,d0.w),d0
	add.w	d5,d0
	cmp.w	#30720,d0
	bhi	.slow
	move.l	48(a5),a0
	move.w	(a0),d0
	cmp.w	#320,d0
	bcc	.slow
	addq.w	#1,(a0)
	moveq	#-1,d6				; the masks
	and.w	#15,d4
	beq.s	.even
	addq.w	#1,d2
	clr.w	d6
	ror.w	#4,d4
.even:	add.w	d0,d0				; the rectangle to clean later
	move.w	d0,a3
	add.w	d0,d0
	add.w	a3,d0
	move.l	44(a5),a0
	add.w	d0,a0
	move.w	d3,d0
	add.w	d3,d3
	add.w	d0,d3
	move.w	d5,(a0)+
	move.w	d2,(a0)+
	move.w	d3,(a0)
	move.l	16(a5),a3
	add.w	d5,a3
	lsr.w	#7,d1				; size * 2
	and.w	#6,d1
	lea	28(a5),a0
	add.w	d1,a0
	move.w	d2,d5
	add.w	d5,d5
	moveq	#40,d0
	sub.w	d5,d0
	move.w	8(a0),d1
	sub.w	d5,d1
	move.w	(a0),d5
	lea	(a1,d5.w),a0
	lsl.w	#6,d3
	or.w	d2,d3
	move.w	d4,d5
	or.w	#$0fca,d5
	move.w	#$8400,$96(a6)			; the blitter first, while there is nothing else to do: see WAIT_BLIT in main.c
	tst.w	2(a6)
.wait:	btst	#6,2(a6)
	bne.s	.wait
	move.w	#$0400,$96(a6)
	move.w	d5,$40(a6)
	move.w	d4,$42(a6)
	move.l	d6,$44(a6)
	move.w	d0,$60(a6)
	move.w	d1,$62(a6)
	move.w	d1,$64(a6)
	move.w	d0,$66(a6)
	move.l	a3,$48(a6)
	move.l	a1,$4c(a6)
	move.l	a0,$50(a6)
	move.l	a3,$54(a6)
	move.w	d3,$58(a6)
.in:	dbra	d7,.sprite
	movem.l	(sp)+,d2-d7/a2-a6
	rts
.changed:
	move.l	a4,-(sp)
	move.l	a2,-(sp)
	lea	_SDA_BASE_,a4
	jsr	_find_bob
	addq.l	#4,sp
	move.l	(sp)+,a4
	tst.w	d0
	beq.s	.in
	move.l	(a2),d1
	bra	.soft
.slow:	move.l	a4,-(sp)
	move.l	a2,-(sp)
	lea	_SDA_BASE_,a4
	jsr	_slow_sprite
	addq.l	#4,sp
	move.l	(sp)+,a4
	bra.s	.in

; u16 sprite_list(const u8 *end, u32 n, const u8 **list)
_sprite_list:
	move.l	4(sp),a0
	move.l	8(sp),d1
	move.l	12(sp),a1
	move.l	d2,-(sp)
	move.l	a1,d2
	tst.w	d1
	beq.s	.end
	subq.w	#1,d1
.next:	subq.l	#8,a0
	btst	#2,(a0)
	dbne	d1,.next
	beq.s	.end
	move.l	a0,(a1)+
	dbra	d1,.next
.end:	move.l	a1,d0
	sub.l	d2,d0
	lsr.w	#2,d0
	move.l	(sp)+,d2
	rts

; void convert(const u8 *src, const u32 *t, u8 *dst, u32 bpr, u32 mask, u32 flip): see hw.h
_convert:
	movem.l	d2-d7/a2-a3,-(sp)
	movem.l	36(sp),a0-a2
	move.l	48(sp),d4			; a line of a plane
	move.l	52(sp),d3
	lea	(a2,d3.l),a3
	move.l	56(sp),d2
	move.w	d4,d5
	add.w	d5,d5
	move.w	d5,d6
	add.w	d4,d6
	moveq	#7,d7
	moveq	#0,d3				; from the end of a line to the next one
	btst	#1,d2
	beq.s	.down
	lea	28(a0),a0
	moveq	#-8,d3
.down:	move.w	d2,d0
	moveq	#0,d2				; flip bit 2: alternate t (even y) and t + 1024 (odd y)
	btst	#2,d0
	beq.s	.nodith
	move.w	#1024,d2
.nodith:
	btst	#0,d0
	bne	.mirrored
.line:
	moveq	#0,d0
	move.b	(a0)+,d0
	add.w	d0,d0
	add.w	d0,d0
	move.l	(a1,d0.w),d1
	moveq	#0,d0
	move.b	(a0)+,d0
	add.w	d0,d0
	add.w	d0,d0
	lsl.l	#2,d1
	or.l	(a1,d0.w),d1
	moveq	#0,d0
	move.b	(a0)+,d0
	add.w	d0,d0
	add.w	d0,d0
	lsl.l	#2,d1
	or.l	(a1,d0.w),d1
	moveq	#0,d0
	move.b	(a0)+,d0
	add.w	d0,d0
	add.w	d0,d0
	lsl.l	#2,d1
	or.l	(a1,d0.w),d1
	add.w	d3,a0
	move.b	d1,(a3)
	move.b	d1,(a3,d4.w)
	move.b	d1,(a3,d5.w)
	add.w	d6,a3
	lsr.w	#8,d1
	move.b	d1,(a2,d5.w)
	swap	d1
	move.b	d1,(a2,d4.w)
	lsr.w	#8,d1
	move.b	d1,(a2)
	add.w	d6,a2
	add.w	d2,a1
	neg.w	d2
	dbra	d7,.line
	movem.l	(sp)+,d2-d7/a2-a3
	rts

.mirrored:
	addq.l	#4,a0
	addq.w	#8,d3
.mline:
	moveq	#0,d0
	move.b	-(a0),d0
	ror.b	#4,d0
	add.w	d0,d0
	add.w	d0,d0
	move.l	(a1,d0.w),d1
	moveq	#0,d0
	move.b	-(a0),d0
	ror.b	#4,d0
	add.w	d0,d0
	add.w	d0,d0
	lsl.l	#2,d1
	or.l	(a1,d0.w),d1
	moveq	#0,d0
	move.b	-(a0),d0
	ror.b	#4,d0
	add.w	d0,d0
	add.w	d0,d0
	lsl.l	#2,d1
	or.l	(a1,d0.w),d1
	moveq	#0,d0
	move.b	-(a0),d0
	ror.b	#4,d0
	add.w	d0,d0
	add.w	d0,d0
	lsl.l	#2,d1
	or.l	(a1,d0.w),d1
	add.w	d3,a0
	move.b	d1,(a3)
	move.b	d1,(a3,d4.w)
	move.b	d1,(a3,d5.w)
	add.w	d6,a3
	lsr.w	#8,d1
	move.b	d1,(a2,d5.w)
	swap	d1
	move.b	d1,(a2,d4.w)
	lsr.w	#8,d1
	move.b	d1,(a2)
	add.w	d6,a2
	add.w	d2,a1
	neg.w	d2
	dbra	d7,.mline
	movem.l	(sp)+,d2-d7/a2-a3
	rts

	section	vars,bss
_vblanks: ds.w	1
_key_down: ds.b	128
seed:	ds.b	2

	include	"rt.s"
	include	"game68k.s"

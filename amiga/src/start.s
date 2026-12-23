; Entry of the loaded program, the interrupts, and the parts of the engine in assembly.
; The boot block jumps to _start in supervisor mode with interrupts and DMA off.

STACK	equ	$fe000			; the engine's, and below it the game's main thread
GSTACK	equ	$ff000

	xdef	_start,_vblanks,_key_down,_game_boot,_game_tick_c,_diff_words,_put_tile
	xdef	read_r,sound_out
	xref	_main,game_start,game_tick,__bss_start,_end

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
	jsr	_main
	bra.s	*

crash:	move.w	#$7fff,$dff09a
	move.w	#$7fff,$dff096
.loop:	move.w	#$f00,$dff180
	bra.s	.loop

level3:	movem.l	d0-d1/a0-a1,-(sp)
	move.w	#$20,$dff09c
	addq.w	#1,_vblanks
	btst	#3,$bfed01			; a key?
	beq.s	.nokey
	move.b	$bfec01,d0
	bset	#6,$bfee01			; acknowledge: hold the line for 85 us or more
	not.b	d0
	ror.b	#1,d0
	moveq	#0,d1
	move.b	d0,d1
	and.w	#$7f,d1
	lea	_key_down,a0
	not.b	d0
	and.b	#$80,d0
	move.b	d0,(a0,d1.w)
	move.b	$dff006,d1
	add.b	#3,d1
.hold:	cmp.b	$dff006,d1
	bne.s	.hold
	bclr	#6,$bfee01
.nokey:	movem.l	(sp)+,d0-d1/a0-a1
	rte

_game_boot:
	lea	$30000,a0
	lea	$20000,a1
	move.l	#GSTACK,d0
	jmp	game_start
_game_tick_c:
	jmp	game_tick

; the Z80's refresh counter, which the game takes for random numbers
read_r:	move.b	$dff007,d0
	add.b	seed,d0
	move.b	d0,seed
	and.b	#$7f,d0
	rts
sound_out:
	rts

; u16 diff_words(const u8 *now, u8 *shadow, u16 *list)
_diff_words:
	movem.l	d2-d3/a2-a3,-(sp)
	move.l	20(sp),a0
	move.l	24(sp),a1
	move.l	28(sp),a2
	move.l	a0,a3
	moveq	#0,d0
	move.w	#255,d1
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

; void put_tile(const u16 *src, u8 *dst): 16 lines of three planes, 40 bytes apart
_put_tile:
	move.l	4(sp),a0
	move.l	8(sp),a1
	moveq	#3,d0
.row:	move.w	(a0)+,(a1)
	move.w	(a0)+,40(a1)
	move.w	(a0)+,80(a1)
	move.w	(a0)+,120(a1)
	move.w	(a0)+,160(a1)
	move.w	(a0)+,200(a1)
	move.w	(a0)+,240(a1)
	move.w	(a0)+,280(a1)
	move.w	(a0)+,320(a1)
	move.w	(a0)+,360(a1)
	move.w	(a0)+,400(a1)
	move.w	(a0)+,440(a1)
	lea	480(a1),a1
	dbra	d0,.row
	rts

	section	vars,bss
_vblanks: ds.w	1
_key_down: ds.b	128
seed:	ds.b	2

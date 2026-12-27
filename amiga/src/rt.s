; Runtime of the translated game code: the two threads it runs as, and the Z80's
; block moves. See ../../tools/transz80.py for the register conventions.
;
; The arcade program is a main program that waits for the vertical blank interrupt
; in a few places, and the interrupt routine. Here the main program has its own stack
; and gives up the CPU where it waits; game_tick runs the interrupt routine once and
; then the main program up to its next wait.

	xdef	game_start,game_tick,yield,ldir,lddr
	xdef	image_mid,bank_base,main_stack,saved_sp,jump_table,_no_sprites

	section	code,code

; a0 = the middle of the image (a multiple of 64K), a1 = the banked ROM, d0 = top of
; the main program's stack. Runs the main program up to its first wait.
game_start:
	movem.l	d2-d7/a2-a6,-(sp)
	move.l	a0,image_mid
	lea	$1000(a1),a1
	move.l	a1,bank_base
	move.l	d0,main_stack
	lea	jump_table,a1
	moveq	#2,d2
.jumps:	move.w	(a1)+,d1
	tst.l	(a1)+
	beq.s	.go
	move.w	d2,(a0,d1.w)
	addq.w	#6,d2
	bra.s	.jumps
.go:	move.l	a0,a4
	move.l	bank_base,a5
	move.l	sp,host_sp
	move.l	main_stack,sp
	moveq	#0,d0
	moveq	#0,d1
	moveq	#0,d2
	moveq	#0,d3
	move.l	a4,a2
	move.l	a4,a3
	jmp	L_00000

game_tick:
	movem.l	d2-d7/a2-a6,-(sp)
	move.l	image_mid,a4
	move.l	main_bank,a5		; the bank register is common to both threads
	jsr	L_00038
	move.l	sp,host_sp
	move.l	main_sp,sp
	movem.l	(sp)+,d0-d7/a2-a4/a6
	rts

yield:
	move.l	a5,main_bank
	movem.l	d0-d7/a2-a4/a6,-(sp)
	move.l	sp,main_sp
	move.l	host_sp,sp
	movem.l	(sp)+,d2-d7/a2-a6
	rts

; (DE)+ = (HL)+, BC times, a byte at a time: a source just before the destination
; repeats. Keeps d0, d4 and d6.
ldir:
	move.w	d3,d5
	move.l	a4,a0
	and.w	#$f800,d5
	cmp.w	#$f000,d5
	bne.s	.fixed
	move.l	a5,a0
.fixed:	add.w	d3,a0
	move.l	a4,a1
	add.w	d2,a1
	move.w	d2,d5
	sub.w	d3,d5			; the distance
	add.w	d1,d3
	add.w	d1,d2
	tst.w	d1
	beq.s	.bytes
	cmp.w	#1,d5
	beq.s	.fill
	cmp.w	#4,d5
	bcs.s	.bytes
	btst	#0,d5
	bne.s	.bytes			; one odd, one even
	move.w	a0,d7
	btst	#0,d7
	beq.s	.even
	move.b	(a0)+,(a1)+
	subq.w	#1,d1
	beq.s	.done
.even:	move.w	d1,d7
	lsr.w	#4,d7
	bra.s	.next16
.loop16:
	move.l	(a0)+,(a1)+
	move.l	(a0)+,(a1)+
	move.l	(a0)+,(a1)+
	move.l	(a0)+,(a1)+
.next16:
	dbra	d7,.loop16
	and.w	#15,d1
	beq.s	.done
.bytes:	subq.w	#1,d1
.loop:	move.b	(a0)+,(a1)+
	dbra	d1,.loop
.done:	moveq	#0,d1
	rts

.fill:	move.b	(a0),d5
	move.w	d5,d7
	lsl.w	#8,d5
	move.b	d7,d5
	move.w	d5,d7
	swap	d5
	move.w	d7,d5
	move.w	a1,d7
	btst	#0,d7
	beq.s	.feven
	move.b	d5,(a1)+
	subq.w	#1,d1
	beq.s	.done
.feven:	move.w	d1,d7
	lsr.w	#4,d7
	bra.s	.fnext
.floop:	move.l	d5,(a1)+
	move.l	d5,(a1)+
	move.l	d5,(a1)+
	move.l	d5,(a1)+
.fnext:	dbra	d7,.floop
	and.w	#15,d1
	beq.s	.done
	subq.w	#1,d1
.fbyte:	move.b	d5,(a1)+
	dbra	d1,.fbyte
	bra.s	.done

; (DE)- = (HL)-, BC times (fixed/RAM source only; verified by transz80.py)
lddr:
	lea	1(a4,d3.w),a0
	lea	1(a4,d2.w),a1
	sub.w	d1,d3
	sub.w	d1,d2
	subq.w	#1,d1
.loop:	move.b	-(a0),-(a1)
	dbra	d1,.loop
	moveq	#0,d1
	rts

	section	vars,bss
image_mid:	ds.l	1
bank_base:	ds.l	1
main_stack:	ds.l	1
main_sp:	ds.l	1
main_bank:	ds.l	1
host_sp:	ds.l	1
saved_sp:	ds.l	1
_no_sprites: ds.w	1		; not 0: this step's sprite list is not going to be drawn

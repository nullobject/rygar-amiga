; Boot block: reads the program from track 0 on into chip memory, takes the machine
; over and moves the program to its place.
; With HD defined, a program for AmigaDOS instead, with all of it in a hunk for chip memory.

LOAD	equ	$1000
	section	code,code
	ifd	HD
	lea	image,a4
	move.l	4,a6
	else
boot:	dc.b	'DOS',0
	dc.l	0				; checksum, set by mkadf.py
	dc.l	880
	move.l	a1,a5
	move.l	4,a6
	move.l	#PROGSIZE,d0
	moveq	#2,d1				; chip
	jsr	-198(a6)			; AllocMem
	tst.l	d0
	beq.s	.fail
	move.l	d0,a4
	move.l	a5,a1
	move.w	#2,28(a1)			; CMD_READ
	move.l	d0,40(a1)
	move.l	#PROGSIZE,36(a1)
	move.l	#1024,44(a1)
	jsr	-456(a6)			; DoIO
	tst.b	d0
	bne.s	.fail
	move.l	a5,a1
	move.w	#9,28(a1)			; TD_MOTOR off
	clr.l	36(a1)
	jsr	-456(a6)
	endc
	jsr	-150(a6)			; SuperState
	lea	$dff000,a0
	move.w	#$7fff,$9a(a0)
	move.w	#$7fff,$9c(a0)
	ifd	HD
	tst.w	2(a0)				; the system may be drawing
.blit:	btst	#6,2(a0)
	bne.s	.blit
	endc
	move.w	#$7fff,$96(a0)
	move.w	#0,$180(a0)
	lea	move(pc),a0			; the last part runs below the program
	lea	$200,a1
	moveq	#(moveend-move)/2,d0
.copy:	move.w	(a0)+,(a1)+
	dbra	d0,.copy
	jmp	$200
	ifnd	HD
.fail:	move.w	#$f80,$dff180
	bra.s	.fail
	endc

move:	lea	LOAD,a1
	move.l	#PROGSIZE/4,d0
.loop:	move.l	(a4)+,(a1)+
	subq.l	#1,d0
	bne.s	.loop
	jmp	LOAD
moveend:
	ifd	HD
	section	image,data_c
image:	incbin	"rygar.img"
	endc

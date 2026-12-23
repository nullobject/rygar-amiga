; What verify68k.py needs around the translated code: the `ld a,r` values come from
; a list, the sounds go to one.
	section	code,code
	xdef	v_start,v_tick,v_end,r_next,snd_next,read_r,sound_out
v_start:
	lea	$20000,a0
	lea	$28000,a1
	move.l	#$90000,d0
	jsr	game_start
	bra.s	v_end
v_tick:	jsr	game_tick
v_end:	bra.s	v_end

read_r:	move.l	a0,-(sp)
	move.l	r_next,a0
	move.b	(a0)+,d0
	move.l	a0,r_next
	move.l	(sp)+,a0
	rts
sound_out:
	move.l	snd_next,a0
	move.b	d0,(a0)+
	move.l	a0,snd_next
	rts
	section	vars,bss
r_next:	ds.l	1
snd_next: ds.l	1

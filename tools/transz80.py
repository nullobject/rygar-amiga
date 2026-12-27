#!/usr/bin/env python3
"""Static translation of Rygar's Z80 program to 68000 assembly.

usage: transz80.py romdir out.s

Registers of the translated code:

  d0.b      A                          a2, a3   IX, IY as pointers into the image
  d1.w      BC                         a4       the image: Z80 address n (signed) is n(a4)
  d2.w      DE                         a5       the banked ROM window: Z80 address F000 + n is
  d3.w      HL                                  F000+n (signed) (a5)
  d6.w      the flags, where they      d5, d7, a0, a1   scratch
            have to be kept

The image is the Z80's address space, 8000-FFFF followed by 0000-7FFF, with a4 in
its middle, which must be a multiple of 64K: then the low word of an IX pointer is
the Z80 address. Values in it stay little-endian. Calls use the 68000's stack: a return
address takes four bytes there, a register pair two, AF four.

Z80 Z and C are the 68000's Z and C. Instructions that leave the flags alone on
the Z80 often change them on the 68000, so for each instruction the translator works
out, over the whole program (calls and returns included), which registers and flags
matter afterwards, whether the 68000's flags still hold them where they are used, and
keeps a copy in d6 where they do not.

See program.py for the control flow and rt.s for the runtime.
"""
import collections, os, re, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import disz80 as D
import program

BITS = {n: 1 << i for i, n in enumerate(['a', 'b', 'c', 'd', 'e', 'h', 'l', 'ix', 'iy', 'FZ', 'FC'])}
FZ, FC = BITS['FZ'], BITS['FC']
FLAGS = FZ | FC
ALL = sum(BITS.values())
PAIR = dict(bc=BITS['b'] | BITS['c'], de=BITS['d'] | BITS['e'], hl=BITS['h'] | BITS['l'], af=BITS['a'] | FLAGS,
            ix=BITS['ix'], iy=BITS['iy'], sp=0)
DN = dict(a='d0', b='d1', c='d1', d='d2', e='d2', h='d3', l='d3', bc='d1', de='d2', hl='d3', ix='a2', iy='a3')
HIGH = 'bdh'
LOWOF = dict(b='c', d='e', h='l')
CCUSE = dict(nz=FZ, z=FZ, nc=FC, c=FC)
CC68 = dict(nz='ne', z='eq', nc='cc', c='cs')
INV = dict(nz='eq', z='ne', nc='cs', c='cc')
HL, DE, BC, A = PAIR['hl'], PAIR['de'], PAIR['bc'], BITS['a']
SCROLL_SHADOW = 0x10            # writes to F800-F805 go to F810-F815: the image has the inputs at F800-F80F


def ind(x):
    """'(hl)' -> 'hl', '(ix+5)' -> 'ix'; None for anything else"""
    return x[1:3] if isinstance(x, str) and x[0] == '(' else None


def reads(x):
    if isinstance(x, str):
        r = ind(x)
        if r == 'sp': return 0
        return PAIR[r] if r else BITS.get(x, PAIR.get(x, 0))
    return 0


def effects(i):
    """(registers and flags read, written) by a Z80 instruction, as bit masks"""
    o, a = i.op, i.args
    if o in ('nop', 'di', 'ei', 'im', 'halt', 'exx', 'ret', 'reti', 'jr', 'jp', 'call', 'djnz') or a[:1] == ('af',) and o == 'ex':
        u = w = 0
        if i.flow in ('cond', 'cret', 'ccall') and o != 'djnz': u = CCUSE[a[0]]
        if o == 'djnz': u = w = BITS['b']
        if i.flow == 'ijump': u = HL
        return u, w
    if o == 'rst':
        return {8: (HL | A, HL | DE | A | FC | FZ), 0x10: (HL, HL | DE), 0x18: (HL, HL | DE),
                0x20: (HL | A, HL | DE | FC), 0x28: (HL, HL | BC | A | FLAGS)}[i.target]
    if o == 'ld':
        d, s = a
        u = reads(s) | (reads(d) if ind(d) else 0)
        if s == 'r': return 0, A | FZ
        return u, (0 if ind(d) or isinstance(d, tuple) else reads(d))
    if o in ('push',): return PAIR[a[0]], 0
    if o == 'pop': return 0, PAIR[a[0]]
    if o == 'ex':
        if a[0] == 'de': return HL | DE, HL | DE
        return HL, HL
    if o in ('add', 'adc', 'sbc') and a[0] != 'a':
        w = PAIR[a[0]] | FC | (0 if o == 'add' else FZ)
        return PAIR[a[0]] | PAIR[a[1]] | (0 if o == 'add' else FC), w
    if o in D.ALU:
        u = reads(a[1]) | A
        if o in ('xor', 'sub') and a[1] == 'a': u = 0
        return u | (FC if o in ('adc', 'sbc') else 0), (0 if o == 'cp' else A) | FLAGS
    if o in ('inc', 'dec'):
        r = a[0]
        if r in PAIR: return PAIR[r], PAIR[r]
        return reads(r), (0 if ind(r) else BITS[r]) | FZ
    if o in ('rlca', 'rrca'): return A, A | FC
    if o in ('rla', 'rra'): return A | FC, A | FC
    if o == 'daa': return A | FC, A | FLAGS
    if o == 'cpl': return A, A
    if o == 'neg': return A, A | FLAGS
    if o == 'scf': return 0, FC
    if o == 'ccf': return FC, FC
    if o in D.ROT: return reads(a[0]) | (FC if o in ('rl', 'rr') else 0), BITS[a[0]] | FLAGS
    if o == 'bit': return reads(a[1]), FZ
    if o in ('set', 'res'): return reads(a[1]), 0 if ind(a[1]) else BITS[a[1]]
    if o in ('ldir', 'lddr', 'ldi'): return HL | DE | BC, HL | DE | BC
    raise NotImplementedError(D.text(i))


class Unit:
    """one or a few Z80 instructions translated together"""
    def __init__(self, addr, ins):
        self.addr, self.ins, self.last = addr, ins, ins[-1]
        u, w = 0, 0
        for i in ins:
            iu, iw = effects(i)
            u |= iu & ~w
            w |= iw
        self.use, self.defs = u, w


# Hot spots written by hand: at the address the code to put in, which carries on at the second
# address with no register the arcade code still needs changed (the same address: the
# code only deals with the common case first; None: it returns).
NATIVE = {
    # the scroll registers, from the values of the step before, which get the new ones: HL + DE, and (C04F) + 1D0
    0x00070: (0x000A6, '''
	add.w d2,d3
	move.b $c031-$10000(a4),-(sp)
	move.w (sp)+,d2
	move.b $c030-$10000(a4),d2
	lea $2b(a4,d2.w),a0
	move.b (a0),$f810-$10000(a4)
	move.b 1(a0),$f811-$10000(a4)
	move.b d3,(a0)+
	move.w d3,-(sp)
	move.b (sp)+,(a0)+
	move.b $c04c-$10000(a4),$f812-$10000(a4)
	move.b $c050-$10000(a4),-(sp)
	move.w (sp)+,d3
	move.b $c04f-$10000(a4),d3
	add.w #$1d0,d3
	move.b (a0),$f813-$10000(a4)
	move.b 1(a0),$f814-$10000(a4)
	move.b d3,(a0)+
	move.w d3,-(sp)
	move.b (sp)+,(a0)
	bra L_000A6'''),
    # the joysticks' bits 0 and 1, and 2 and 3, change places
    0x00FF7: (0x0101B, '''
	lea $c055-$10000(a4),a0
	moveq #1,d7
.stick:	move.b (a0),d0
	moveq #5,d5
	and.b d0,d5
	add.b d5,d5
	lsr.b #1,d0
	and.b #5,d0
	or.b d5,d0
	move.b d0,(a0)+
	dbra d7,.stick
	bra L_0101B'''),
    # the sprite list's entries of enemies: 24 of 6 bytes from the first four parts of the
    # six 48-byte objects at C589, and 19 from the 32-byte objects at C6A9; the two bytes
    # after each stay
    0x004B1: (0x004F4, '''
	lea $c589-$10000(a4),a0
	lea $e200-$10000(a4),a1
	moveq #5,d7
.obj:	rept 4
	move.b (a0)+,(a1)+
	move.b (a0)+,(a1)+
	move.b (a0)+,(a1)+
	move.b (a0)+,(a1)+
	move.b (a0)+,(a1)+
	move.b (a0)+,(a1)+
	addq.l #2,a1
	endr
	lea 24(a0),a0
	dbra d7,.obj
	lea $c6a9-$10000(a4),a0
	lea $e2c0-$10000(a4),a1
	moveq #18,d7
.small:	move.b (a0)+,(a1)+
	move.b (a0)+,(a1)+
	move.b (a0)+,(a1)+
	move.b (a0)+,(a1)+
	move.b (a0)+,(a1)+
	move.b (a0)+,(a1)+
	addq.l #2,a1
	lea 26(a0),a0
	dbra d7,.small
	bra L_004F4'''),
    # the sprite list's entries of the player and what he throws
    0x0041C: (0x00471, '''
	lea $e190-$10000(a4),a0
	lea $e0c0-$10000(a4),a1
	move.l (a0)+,(a1)+
	move.w (a0),(a1)
	move.b #$28,$e0c1-$10000(a4)
	lea $c07e-$10000(a4),a0
	lea $e180-$10000(a4),a1
	rept 5
	move.l (a0)+,(a1)+
	endr
	move.w (a0),(a1)
	move.b #$20,$e191-$10000(a4)
	lea $c46f-$10000(a4),a0
	lea $e1c8-$10000(a4),a1
	rept 6
	move.b (a0)+,(a1)+
	endr
	lea $c482-$10000(a4),a0
	lea $e380-$10000(a4),a1
	moveq #1,d7
.timed:	tst.b (a0)+
	beq.s .over
	subq.b #1,-1(a0)
	bne.s .shown
	clr.b (a0)
.shown:	rept 6
	move.b (a0)+,(a1)+
	endr
	addq.l #2,a1
	dbra d7,.timed
	bra.s .end
.over:	addq.l #6,a0
	addq.l #8,a1
	dbra d7,.timed
.end:	moveq #0,d1
	bra L_00471'''),
    # the rest of the sprite list, when no picture is drawn from it; up to the enemies when one is
    0x00471: (0x004B1, '''
	tst.w _no_sprites
	bne L_00515
	lea $c452-$10000(a4),a0
	lea $e1a0-$10000(a4),a1
	rept 4
	move.l (a0)+,(a1)+
	endr
	lea $c441-$10000(a4),a0
	rept 8
	move.b (a0)+,(a1)+
	endr
	lea $c44b-$10000(a4),a0
	rept 6
	move.b (a0)+,(a1)+
	endr
	lea $c476-$10000(a4),a0
	lea $e198-$10000(a4),a1
	move.l (a0)+,(a1)+
	move.w (a0),(a1)
	move.b $c031-$10000(a4),-(sp)
	move.w (sp)+,d3
	move.b $c030-$10000(a4),d3
	lea 3(a4,d3.w),a0
	move.b 1(a0),-(sp)
	move.w (sp)+,d3
	move.b (a0),d3
	lea 3(a4,d3.w),a0
	lea $e1c0-$10000(a4),a1
	rept 6
	move.b (a0)+,(a1)+
	endr
	bra L_004B1'''),
    # which column of the map an object is over: HL += E = ((x + 16 + scroll) & 1FF) >> 4
    0x02800: (None, '''
	moveq #0,d2
	move.b 8(a2),d2
	btst #4,6(a2)
	beq.s .left
	add.w #256,d2
.left:	move.b $c049-$10000(a4),-(sp)
	move.w (sp)+,d0
	move.b $c048-$10000(a4),d0
	add.w d0,d2
	add.w #16,d2
	and.w #511,d2
	lsr.w #4,d2
	move.b d2,d0
	move.b d2,d1
	and.b #15,d1
	add.w d2,d3
	rts'''),
    # Loops over slots: the free ones, which mostly come in a row, in a short loop. The counters in
    # memory have to be right again at the next used one, and where the arcade's loop ends.
    # Rygar against the enemies
    0x04174: (0x04174, '''
	move.b (a4,d3.w),d7
	moveq #$ffffffc1,d5
	and.b d5,d7
	subq.b #1,d7
	beq.s .used
	moveq #0,d7
	move.b 39(a2),d7
	subq.w #2,d7
	bmi L_044C7
	lea (a4,d3.w),a0
	move.l a0,a1
.free:	lea 32(a0),a0
	move.b (a0),d0
	and.b d5,d0
	subq.b #1,d0
	dbeq d7,.free
	bne L_044C7
	addq.b #1,d7
	move.b d7,39(a2)
	sub.l a1,a0
	add.w a0,d3
	add.l a0,a3
.used:'''),
    # and against the six large objects
    0x044E4: (0x044EE, '''
	move.b (a4,d3.w),d7
	moveq #$ffffffc1,d5
	and.b d5,d7
	subq.b #1,d7
	beq.s .used
	moveq #0,d7
	move.b 39(a2),d7
	subq.w #2,d7
	bmi.s .end
	lea (a4,d3.w),a0
	move.l a0,a1
.free:	lea 48(a0),a0
	move.b (a0),d0
	and.b d5,d0
	subq.b #1,d0
	dbeq d7,.free
	bne.s .end
	addq.b #1,d7
	move.b d7,39(a2)
	sub.l a1,a0
	add.w a0,d3
	add.l a0,a3
	bra.s .used
.end:	clr.b 39(a2)
	lea $c6a6-$10000(a4),a3
	rts
.used:	move.w d3,-(sp)
	bra L_044EE'''),
    # his weapon against the enemies
    0x006C6: (0x006CC, '''
	move.b (a4,d3.w),d0
	bgt.s .used
	moveq #0,d7
	move.b 6(a3),d7
	subq.w #2,d7
	bmi L_0089A
	lea (a4,d3.w),a0
	move.l a0,a1
.free:	lea 32(a0),a0
	move.b (a0),d0
	dbgt d7,.free
	ble L_0089A
	addq.b #1,d7
	move.b d7,6(a3)
	sub.l a1,a0
	add.w a0,d3
	add.l a0,a2
.used:	move.w d3,-(sp)
	bra L_006D1'''),
    # Rygar's sprites that he stands on or runs into
    0x048C1: (0x048C7, '''
	btst #3,(a4,d3.w)
	bne.s .used
	moveq #0,d7
	move.b 39(a2),d7
	subq.w #2,d7
	bmi.s .end
	lea (a4,d3.w),a0
	move.l a0,a1
	moveq #3,d5
.free:	addq.l #8,a0
	btst d5,(a0)
	dbne d7,.free
	beq.s .end
	addq.b #1,d7
	move.b d7,39(a2)
	sub.l a1,a0
	add.w a0,d3
	bra.s .used
.end:	clr.b 39(a2)
	moveq #8,d2
	bra L_04920
.used:	move.w d3,-(sp)
	bra L_048C7'''),
    # the objects' updates
    0x0655D: (0x06580, '''
	moveq #$ffffffc1,d5
	move.b (a2),d7
	and.b d5,d7
	bne.s .used
	move.w d1,d7
	lsr.w #8,d7
	subq.w #2,d7
	bmi.s .end
.free:	add.w d2,a2
	move.b (a2),d0
	and.b d5,d0
	dbne d7,.free
	beq.s .end
	addq.w #1,d7
	lsl.w #8,d7
	move.b d1,d7
	move.w d7,d1
	move.b d0,d7
	bra.s .used
.end:	add.w d2,a2
	and.w #$ff,d1
	rts
.used:	move.w d1,-(sp)
	move.w d2,-(sp)
	pea L_06579
	tst.b d7
	bmi L_06580
	add.b d7,d7
	bmi L_069E4
	bra L_06A96'''),
    # the update routine of an object's type, from the table at AB00: it gets the registers that the arcade code has there
    0x06A96: (0x06AAE, '''
	move.w a2,-(sp)
	move.w a3,-(sp)
	move.b 2(a2),d0
	add.b d0,d0
	moveq #0,d7
	move.b d0,d7
	lea $ab00-$10000(a4),a0
	add.w d7,a0
	move.b 1(a0),-(sp)
	move.w (sp)+,d3
	move.b (a0),d3
	move.w #$6aae,d2
	moveq #0,d6
	pea L_06AAE
	move.w d3,d7
	addq.w #1,d7
	and.w #$fffe,d7
	move.w (a4,d7.w),d7
	lea jump_table,a0
	move.l (a0,d7.w),a0
	jmp (a0)'''),
    # is A in the table of 7 at 7134?
    0x065F9: (0x06602, '''
	lea $7134(a4),a0
	moveq #6,d7
.find:	cmp.b (a0)+,d0
	dbeq d7,.find
	beq L_06602
	rts'''),
    # an object's step to the side: position (IX+8, IX+10) + or - speed (IX+12, IX+11), when neither Rygar is dying nor
    # the enemies are slowed down
    0x09C31: (0x09C31, '''
	move.b $c028-$10000(a4),d0
	and.b #6,d0
	bne.s .other
	move.b $c031-$10000(a4),-(sp)
	move.w (sp)+,d3
	move.b $c030-$10000(a4),d3
	btst #6,(a4,d3.w)
	bne.s .other
	move.w d1,-(sp)
	move.b 3(a2),(sp)
	move.w (sp)+,d1
	move.b 12(a2),-(sp)
	move.w (sp)+,d2
	move.b 11(a2),d2
	move.b 8(a2),-(sp)
	move.w (sp)+,d3
	move.b 10(a2),d3
	btst #8,d1
	bne.s .right
	sub.w d2,d3
	bcs.s .over
.store:	move.b d3,10(a2)
	move.w d3,-(sp)
	move.b (sp)+,8(a2)
	btst #4,6(a2)
	bne L_09CA6
	moveq #0,d6
	rts
.right:	add.w d2,d3
	bcc.s .store
.over:	move.b d3,10(a2)
	move.w d3,-(sp)
	move.b (sp)+,8(a2)
	move.b 6(a2),d0
	eor.b #16,d0
	move.b d0,6(a2)
	moveq #0,d6
	rts
.other:'''),
    # HL + or - DE by an object's direction, when the enemies are not slowed down
    0x09F29: (0x09F29, '''
	move.b $c028-$10000(a4),d0
	btst #1,d0
	bne.s .other
	btst #0,3(a2)
	beq.s .left
	add.w d2,d3
	move.w sr,d6
	rts
.left:	sub.w d2,d3
	move.w sr,d6
	rts
.other:'''),
    # the 32 tiles of a row that change places with the one below
    0x00E71: (0x00EAF, '''
	lea (a4,d3.w),a0
	move.w d1,d7
	lsr.w #8,d7
	subq.w #1,d7
.tile:	move.b (a0)+,d0
	cmp.b #$66,d0
	beq.s .swap
	cmp.b #$78,d0
	beq.s .swap
	cmp.b #$c5,d0
	bcs.s .next
	cmp.b #$cb,d0
	bcc.s .next
	cmp.b #$c8,d0
	bcs.s .swap
	cmp.b #$ca,d0
	beq.s .swap
.next:	dbra d7,.tile
	and.w #$ff,d1
	bra L_00EAF
.swap:	addq.w #1,d7
	lsl.w #8,d7
	move.b d1,d7
	move.w d7,d1
	move.w a0,d3
	subq.w #1,d3
	move.w d1,-(sp)
	bra L_00E72'''),
    # an object low on the screen: is it over one of the tiles at 7113 (A = 3) or 7119 (A = 2)?
    0x06FE3: (0x07014, '''
	moveq #1,d5
	and.b d1,d5
	move.w #$d960,d3
	bsr L_02800
	move.b (a4,d3.w),d0
	lea $7113(a4),a0
	moveq #1,d7
	tst.b d5
	beq.s .deep
	moveq #5,d7
.deep:	cmp.b (a0)+,d0
	dbeq d7,.deep
	beq.s .three
	lea $7119(a4),a0
	moveq #1,d7
	tst.b d5
	beq.s .edge
	moveq #6,d7
.edge:	cmp.b (a0)+,d0
	dbeq d7,.edge
	bne L_07014
	moveq #2,d0
	addq.l #2,sp
	bra L_0708F
.three:	moveq #3,d0
	addq.l #2,sp
	bra L_0708F'''),
    # is an object (IX) next to one of the player's six sprites (C906, or C936), less than
    # B across: A = 1 and no carry, or carry
    0x07014: (0x0708B, '''
	move.w (sp)+,d1
	lsr.w #8,d1
	lea $c906-$10000(a4),a3
	move.b $c031-$10000(a4),-(sp)
	move.w (sp)+,d3
	move.b $c030-$10000(a4),d3
	btst #1,(a4,d3.w)
	beq.s .first
	lea 48(a3),a3
.first:	moveq #0,d2
	move.b 8(a2),d2
	btst #4,6(a2)
	beq.s .left
	add.w #256,d2
.left:	add.w #32,d2
	and.w #511,d2
	moveq #30,d5
	sub.b 7(a2),d5
	moveq #5,d7
.sprite: move.b 6(a3),d0
	add.b d5,d0
	cmp.b #60,d0
	bcc.s .next
	btst #2,2(a3)
	beq.s .next
	move.b 6(a3),d0			; the arcade's sums are of 8 bits: not over the top edge
	add.b #30,d0
	cmp.b #60,d0
	bcs.s .next
	cmp.b 7(a2),d0
	bcs.s .next
	moveq #0,d3
	move.b 7(a3),d3
	btst #4,5(a3)
	beq.s .near
	add.w #256,d3
.near:	add.w #32,d3
	and.w #511,d3
	sub.w d2,d3
	bpl.s .right
	not.w d3
.right:	cmp.w d1,d3
	bcs.s .hit
.next:	addq.l #8,a3
	dbra d7,.sprite
	bra L_0708B
.hit:	moveq #1,d0
	bra L_0708F'''),
}


class Translator:
    def __init__(self, romdir):
        self.p = p = program.Program(romdir)
        self.f = program.Flow(p)
        self.windows()
        self.make_units()
        self.liveness()
        self.emit_all()

    # ---- which instructions read the banked window ----

    def windows(self):
        """win[a]: what the pointers used at a can point to, 'W' the window, 'N' elsewhere"""
        p, nxt = self.p, self.f.next
        IDX = dict(hl=0, de=1, bc=2)
        state, force, pushed = {}, set(), {}
        q = [(e, (1, 1, 1)) for e in program.VECTORS]           # bit 0: elsewhere, bit 1: window
        while q:
            a, s = q.pop()
            o = state.get(a, (0, 0, 0))
            n = tuple(x | y for x, y in zip(o, s))
            if n == o and a not in force: continue
            force.discard(a)
            state[a] = n
            i, s = p.code[a], list(n)
            read = 3 if a >= 0x10000 else 1                     # a pointer read from memory: code in the window has pointers there
            if i.op == 'rst' and i.target == 0x28: s[2], s[0] = s[0], 2
            elif i.op == 'rst' and i.target in (0x10, 0x18): s[0], s[1] = (read, s[0]) if i.target == 0x18 else (s[0], read)
            elif i.op == 'rst': s[1] = 1
            elif i.op == 'ex' and i.args[0] == 'de': s[0], s[1] = s[1], s[0]
            elif i.op == 'ex' and i.args[0] == '(sp)': s[0] = self.pop_kind(a, state)
            elif i.op == 'pop' and i.args[0] in IDX: s[IDX[i.args[0]]] = self.pop_kind(a, state)
            elif i.op == 'ld' and i.args[0] in IDX:
                v = i.args[1]
                s[IDX[i.args[0]]] = 2 if isinstance(v, int) and 0xf000 <= v < 0xf800 else 1
            elif i.op == 'add' and i.args[0] == 'hl' and i.args[1] in IDX and s[IDX[i.args[1]]] == 2: s[0] = 2
            elif i.op == 'ld' and i.args == ('d', 'h'): s[1] = s[0]
            elif i.op == 'ld' and i.args == ('h', 'd'): s[0] = s[1]
            elif i.op == 'ld' and i.args == ('b', 'h'): s[2] = s[0]
            elif i.op == 'ld' and i.args == ('h', 'b'): s[0] = s[2]
            elif i.op == 'ld' and i.args[0] in ('h', 'd', 'b'): s['hdb'.index(i.args[0])] = read if ind(i.args[1]) else 1
            if i.op == 'ex' and i.args[0] == '(sp)' or i.op == 'push' and i.args[0] in IDX:
                k = n[0 if i.op == 'ex' else IDX[i.args[0]]]
                if pushed.get(a) != k:
                    pushed[a] = k
                    for t in self.pushed_to.get(a, ()):
                        if t in state: q.append((t, state[t])); force.add(t)
            for t in nxt[a]: q.append((t, tuple(s)))
        self.win = state

    @property
    def pushed_to(self):
        if not hasattr(self, '_pt'):
            self._pt = collections.defaultdict(set)
            for a, v in self.f.pops.items():
                for x in v:
                    if x != 'ret' and x[0] in 'WF': self._pt[x[1]].add(a)
        return self._pt

    def pop_kind(self, a, state):
        k = 0
        for x in self.f.pops[a]:
            if x == 'ret' or x[0] != 'W': k |= 1; continue
            i = self.p.code[x[1]]
            if i.op == 'ex': k |= state.get(x[1], (0, 0, 0))[0]
            elif i.op == 'push' and i.args[0] in ('hl', 'de', 'bc'):
                k |= state.get(x[1], (0, 0, 0))[('hl', 'de', 'bc').index(i.args[0])]
            else: k |= 1
        return k or 1

    # ---- grouping ----

    def make_units(self):
        p, f = self.p, self.f
        preds = collections.defaultdict(set)
        for a, ts in f.next.items():
            for t in ts: preds[t].add(a)
        self.units, k = collections.OrderedDict(), 0
        o = [a for a in p.order if a in f.st and a not in program.RST_CODE]
        while k < len(o):
            a, ins = o[k], [p.code[o[k]]]
            def more(n):
                """the n instructions after a, if they can only be reached from it one by one"""
                r = [p.code[x] for x in o[k + 1:k + 1 + n]]
                q = a
                for i in r:
                    if q + p.code[q].n != i.addr or preds[i.addr] != {q}: return None
                    q = i.addr
                return r if len(r) == n else None
            n = self.group(ins[0], more)
            if n: ins += more(n)
            self.units[a] = Unit(a, ins)
            k += len(ins)

    def group(self, i, more):
        """how many instructions after i to translate together with it"""
        m = more(1)
        if not m: return 0
        j, t = m[0], (i.op,) + i.args
        if i.op == 'add' and j.op == 'daa': return 1
        if i.op in ('or', 'and') and i.args[1] == 'a':
            if j.op == 'sbc' and j.args[0] == 'hl': return 1
            m2 = more(2)
            if m2 and j.op == 'ex' and j.args[0] == 'de' and m2[1].op == 'sbc': return 2
        if t in (('rlca',), ('rrca',), ('sla', 'a'), ('srl', 'a'), ('inc', 'hl'), ('inc', 'de'), ('dec', 'hl'), ('dec', 'de')):
            n = 0
            while n < 7 and more(n + 1) and (lambda x: (x.op,) + x.args)(more(n + 1)[-1]) == t: n += 1
            if n: return n
        if i.op == 'ld' and i.args[0] == 'a' and i.args[1] != 'r' and j.op in ('or', 'and') and j.args[1] == 'a': return 1
        if i.op == 'ld' and j.op == 'ld':
            r, s = i.args[0], j.args[0]
            if (r, s) in (('l', 'h'), ('e', 'd'), ('c', 'b'), ('h', 'l'), ('d', 'e'), ('b', 'c')):
                x, y = i.args[1], j.args[1]
                if isinstance(x, str) and isinstance(y, str):
                    if x + y in ('de', 'hl', 'bc', 'ed', 'lh', 'cb') and (x in HIGH) == (r in HIGH) and (y in HIGH) == (s in HIGH): return 1
                    if ind(x) in ('ix', 'iy') and ind(y) in ('ix', 'iy') and r in 'lec': return 1
        if t in (('ld', 'e', '(hl)'), ('ld', '(hl)', 'e')):
            m = more(2)
            if m and m[0].op == 'inc' and m[0].args == ('hl',) and (m[1].op,) + m[1].args == ('ld',) + tuple({'e': 'd'}.get(x, x) for x in i.args): return 2
        return 0

    # ---- liveness ----

    def liveness(self):
        """live[a]: what matters after the unit at a"""
        f, un = self.f, self.units
        self.succ = {a: f.next[u.last.addr] for a, u in un.items()}
        self.preds = collections.defaultdict(set)
        for a, ts in self.succ.items():
            for t in ts:
                assert t in un, '%04X -> %04X' % (a, t)
                self.preds[t].add(a)
        # a push of AF saves the flags only if one of its pops needs them
        self.af_flags = set()
        while True:
            self.live = {a: 0 for a in un}
            live_in = {a: 0 for a in un}
            q = collections.deque(reversed(un))
            inq = set(un)
            while q:
                a = q.popleft(); inq.discard(a)
                u = un[a]
                out = 0
                for t in self.succ[a]: out |= live_in[t]
                self.live[a] = out
                use = u.use
                if u.last.op == 'push' and u.last.args[0] == 'af' and a not in self.af_flags: use &= ~FLAGS
                n = out & ~u.defs | use
                if n != live_in[a]:
                    live_in[a] = n
                    for b in self.preds[a]:
                        if b not in inq: inq.add(b); q.append(b)
            self.live_in = live_in
            need = {x[1] for a, u in un.items() if u.last.op == 'pop' and u.last.args[0] == 'af' and self.live[a] & FLAGS
                    for x in f.pops[a] if x != 'ret' and x[0] == 'F'}
            if need <= self.af_flags: break
            self.af_flags |= need

    # ---- code ----

    def emit_all(self):
        un = self.units
        self.code, status = {}, {}
        for a, u in un.items():
            self.out, self.n_label = [], 0
            self.ccr = {}
            self.cur, self.lv = u, self.live[a]
            self.k = (0, 0, 0) if a not in self.win else self.win[a]
            st = self.emit(u)
            self.code[a] = self.out
            st = dict(FZ=st[0], FC=st[1])
            for n, m in (('FZ', FZ), ('FC', FC)):
                if u.defs & m and st[n] != 'D' and self.lv & m: raise AssertionError('%04X %s not made: %s' % (a, n, D.text(u.last)))
            status[a] = st
        # where the 68000's flags hold the Z80's
        ok = {a: FLAGS for a in un}                # after the unit
        ok_in = {}
        for v in program.VECTORS: ok_in[v] = 0
        q, inq = collections.deque(un), set(un)
        compose = {}
        while q:
            a = q.popleft(); inq.discard(a)
            u, st = un[a], status[a]
            i = FLAGS if a not in program.VECTORS else 0
            for b in self.preds[a]: i &= ok[b]
            ok_in[a] = i
            need = self.need(u) & FLAGS
            if need & ~i: i = FLAGS                # restored from d6 first
            r = 0
            for n, m in (('FZ', FZ), ('FC', FC)):
                if st[n] == 'D' or st[n] == 'K' and i & m: r |= m
            lost = self.live[a] & FLAGS & ~r
            made = u.defs & self.live[a] & FLAGS
            compose[a] = bool(lost and made and lost & ~u.defs)
            if compose[a]: r = 0
            if r != ok[a]:
                ok[a] = r
                for t in self.succ[a]:
                    if t not in inq: inq.add(t); q.append(t)
        # where a copy in d6 is needed: before (restore, compose) and hence after the units that make the flags
        save, seen = set(), set()
        q = [a for a, u in un.items() if self.need(u) & FLAGS & ~ok_in[a] or compose[a] and self.live_in[a] & FLAGS & ~ok_in[a]]
        restore = {a for a, u in un.items() if self.need(u) & FLAGS & ~ok_in[a]}
        while q:
            a = q.pop()
            if a in seen: continue
            seen.add(a)
            for b in self.preds[a]:
                if compose[b]: continue                     # leaves them in d6
                lf = self.live[b] & FLAGS
                if not lf & ~ok[b]: save.add(b); continue
                assert not un[b].defs & lf, '%04X' % b
                q.append(b)
        self.stats = dict(units=len(un), saves=len(save), restores=len(restore), composes=sum(compose.values()))
        self.final = {}
        for a, u in un.items():
            pre, c, post = [], self.code[a], []
            if a in restore: pre = ['move.w d6,ccr']
            if a in save:
                if u.last.flow == 'next': post = ['move.w sr,d6']
                else: pre = pre + ['move.w sr,d6']; assert u.last.flow != 'next'
            if compose[a]:
                made = u.defs & self.live[a] & FLAGS
                mask = (4 if made & FZ else 0) | (1 if made & FC else 0)
                pre = pre + ([] if self.live_in[a] & FLAGS & ~ok_in[a] else ['move.w sr,d6'])
                post = ['move.w sr,d7', 'and.w #%d,d7' % mask, 'and.w #%d,d6' % (5 - mask), 'or.w d7,d6']
            self.final[a] = pre + c + post

    def need(self, u):
        """the flags the unit reads"""
        n = u.use
        if u.last.op == 'push' and u.last.args[0] == 'af' and u.addr not in self.af_flags: n = 0
        return n & FLAGS

    # ---- one unit; returns what happens to the 68000's Z and C: D made, K kept, L lost ----

    def o(self, *l): self.out += l

    def label(self):
        self.n_label += 1
        return 'x%05X_%d' % (self.cur.addr, self.n_label)

    def dead(self, r): return not self.lv & BITS[r]

    def ea(self, x):
        """68000 operand for a memory operand"""
        if isinstance(x, tuple):
            n = x[0]
            return '%d(a4)' % (n - 65536 if n > 32767 else n)
        r = ind(x)
        if r in ('ix', 'iy'):
            n = int(x[3:-1])
            return '%d(%s)' % (n, DN[r]) if n else '(%s)' % DN[r]
        k = self.k[('hl', 'de', 'bc').index(r)]
        if k == 1: return '(a4,%s.w)' % DN[r]
        if k == 2: return '(a5,%s.w)' % DN[r]
        l = self.label()
        self.o('move.w %s,d7' % DN[r], 'and.w #$f800,d7', 'move.l a4,a0', 'cmp.w #$f000,d7', 'bne.s %s' % l, 'move.l a5,a0', '%s:' % l)
        return '(a0,%s.w)' % DN[r]

    def src(self, x, scratch='d7', need_reg=False):
        """68000 operand for an 8-bit source"""
        if isinstance(x, int): e = '#%d' % x
        elif isinstance(x, tuple) or ind(x): e = self.ea(x)
        elif x in HIGH:
            self.o('move.w %s,-(sp)' % DN[x], 'move.b (sp)+,%s' % scratch)
            return scratch
        else: return DN[x]
        if need_reg:
            self.o('move.b %s,%s' % (e, scratch))
            return scratch
        return e

    def store_high(self, r, e):
        """high half r of a pair = the byte operand e"""
        d = DN[r]
        if self.dead(LOWOF[r]): self.o('move.b %s,-(sp)' % e, 'move.w (sp)+,%s' % d)
        else: self.o('move.w %s,-(sp)' % d, 'move.b %s,(sp)' % e, 'move.w (sp)+,%s' % d)

    def ld8(self, d, s):
        if isinstance(d, tuple) and d[0] >= 0xf800:
            assert s == 'a'
            if d[0] == 0xf808: self.o('move.b d0,d7', 'and.w #$78,d7', 'lsl.w #8,d7', 'move.l bank_base,a5', 'add.w d7,a5')
            elif d[0] == 0xf806: self.o('bsr sound_out')
            elif d[0] < 0xf806: self.o('move.b d0,%s' % self.ea((d[0] + SCROLL_SHADOW,)))
            return
        if isinstance(d, tuple) or ind(d):
            if isinstance(s, str) and s in HIGH and not ind(s):
                e = self.ea(d)
                self.o('move.w %s,-(sp)' % DN[s], 'move.b (sp)+,%s' % e)
            else: self.o('move.b %s,%s' % (self.src(s), self.ea(d)))
        elif d in HIGH:
            if isinstance(s, int):
                if self.dead(LOWOF[d]): self.o('move.w #%d,%s' % (s << 8, DN[d]))
                else:
                    self.o('and.w #$ff,%s' % DN[d])
                    if s: self.o('or.w #%d,%s' % (s << 8, DN[d]))
            elif s in HIGH:
                if self.dead(LOWOF[d]): self.o('move.w %s,%s' % (DN[s], DN[d]))
                else: self.o('move.w %s,d7' % DN[s], 'clr.b d7', 'and.w #$ff,%s' % DN[d], 'or.w d7,%s' % DN[d])
            else: self.store_high(d, self.src(s))
        elif isinstance(s, str) and s in HIGH: self.o('move.w %s,-(sp)' % DN[s], 'move.b (sp)+,%s' % DN[d])
        elif isinstance(s, int) and d == 'a': self.o('moveq #%d,d0' % (s - 256 if s > 127 else s))
        else: self.o('move.b %s,%s' % (self.src(s), DN[d]))

    def ld16(self, d, s):
        if isinstance(d, tuple):
            n = d[0] + (SCROLL_SHADOW if d[0] >= 0xf800 else 0)
            assert s == 'hl'
            self.o('move.b d3,%s' % self.ea((n,)), 'move.w d3,-(sp)', 'move.b (sp)+,%s' % self.ea((n + 1,)))
        elif d in ('ix', 'iy'):
            if isinstance(s, int): self.o('lea %s,%s' % (self.ea((s,)), DN[d])); return 'KK'
            self.o('move.b %s,-(sp)' % self.ea((s[0] + 1,)), 'move.b %s,1(sp)' % self.ea(s), 'move.w (sp)+,%s' % DN[d], 'add.l a4,%s' % DN[d])
        elif isinstance(s, int): self.o('moveq #%d,%s' % (s, DN[d]) if s < 128 else 'move.w #%d,%s' % (s, DN[d]))
        else: self.o('move.b %s,-(sp)' % self.ea((s[0] + 1,)), 'move.w (sp)+,%s' % DN[d], 'move.b %s,%s' % (self.ea(s), DN[d]))
        return 'LL'

    def branch(self, t): return 'L_%05X' % t

    def emit(self, u):
        i, a = u.last, u.last.args
        o = i.op
        if len(u.ins) > 1: return self.emit_group(u)
        if o in ('nop', 'di', 'ei', 'im', 'exx') or o == 'ex' and a[0] == 'af': return 'KK'
        if o == 'halt': self.o('bsr yield'); return 'LL'
        if o == 'rst': return self.emit_rst(i.target)
        if i.flow == 'ijump':
            self.o('move.w d3,d7', 'addq.w #1,d7', 'and.w #$fffe,d7', 'move.w (a4,d7.w),d7', 'lea jump_table,a0', 'move.l (a0,d7.w),a0', 'jmp (a0)')
            return 'LL'
        if o == 'djnz':
            if i.target == i.addr:
                self.o('and.w #$ff,d1'); return 'LL'          # a delay
            self.o('sub.w #$100,d1', 'cmp.w #$100,d1', 'bcc %s' % self.branch(i.target)); return 'LL'
        if o in ('jr', 'jp'):
            if i.addr in program.WAITS:
                l = self.label()
                self.o('b%s.s %s' % (INV[a[0]], l), 'bsr yield', 'bra %s' % self.branch(i.target), '%s:' % l)
            elif i.flow == 'jump': self.o('bra %s' % self.branch(i.target))
            else: self.o('b%s %s' % (CC68[a[0]], self.branch(i.target)))
            return 'KK'
        if o == 'call':
            if i.target in program.STORES_PC:
                self.o('move.w #%d,d3' % (i.addr + i.n), 'bra %s' % self.branch(i.target + 1)); return 'LL'
            if i.flow == 'ccall':
                l = self.label()
                self.o('b%s.s %s' % (INV[a[0]], l), 'bsr %s' % self.branch(i.target), '%s:' % l)
            else: self.o('bsr %s' % self.branch(i.target))
            return 'KK'
        if o in ('ret', 'reti'):
            if i.flow == 'cret':
                l = self.label()
                self.o('b%s.s %s' % (INV[a[0]], l), 'rts', '%s:' % l)
            else: self.o('rts')
            return 'KK'
        if o == 'ld':
            d, s = a
            if s == 'r': self.o('bsr read_r', 'tst.b d0'); return 'DL'
            if d == 'sp':
                self.o('move.l main_stack,sp' if isinstance(s, int) else 'move.l saved_sp,sp'); return 'KK'
            if d in PAIR or s in PAIR: return self.ld16(d, s)
            self.ld8(d, s)
            return 'LL' if self.out else 'KK'
        if o == 'push':
            if u.addr in self.p.cont_push: self.o('pea %s' % self.branch(self.p.cont_push[u.addr])); return 'KK'
            if a[0] == 'af':
                if u.addr in self.af_flags: self.o('move.w sr,-(sp)')
                else: self.o('subq.l #2,sp')
                self.o('move.w d0,-(sp)')
            else: self.o('move.w %s,-(sp)' % DN[a[0]])
            return 'LL'
        if o == 'pop':
            kinds = self.f.pops[u.addr]
            if any(x == 'ret' or x[0] == 'R' for x in kinds): self.o('addq.l #4,sp'); return 'LL' if a[0] != 'af' else 'DD'
            if a[0] == 'af':
                self.o('move.w (sp)+,d0', 'move.w (sp)+,ccr' if self.lv & FLAGS else 'addq.l #2,sp'); return 'DD'
            self.o('move.w (sp)+,%s' % DN[a[0]])
            if a[0] in ('ix', 'iy'): self.o('add.l a4,%s' % DN[a[0]]); return 'KK'
            return 'LL'
        if o == 'ex':
            if a[0] == 'de': self.o('exg d2,d3'); return 'KK'
            if u.addr in program.EX_RET: self.o('move.l #%s,(sp)' % self.branch(program.EX_RET[u.addr])); return 'LL'
            self.o('move.w (sp),d7', 'move.w d3,(sp)', 'move.w d7,d3'); return 'LL'
        if o in ('add', 'sbc') and a[0] != 'a':
            if a[0] in ('ix', 'iy'):
                if a[1] == 'sp': self.o('lea 4(sp),a0', 'move.l a0,saved_sp'); return 'LD'
                if self.lv & FC: self.o('move.w %s,d7' % DN[a[0]], 'add.w %s,d7' % DN[a[1]])
                self.o('add.w %s,%s' % (DN[a[1]], DN[a[0]]))
                return 'LD' if self.lv & FC else 'KK'
            if o == 'add': self.o('add.w %s,d3' % DN[a[1]]); return 'LD'
            self.o('scs d7', 'add.b d7,d7', 'moveq #0,d7', 'subx.w %s,d3' % DN[a[1]]); return 'DD'
        if o in D.ALU: return self.emit_alu(o, a[1])
        if o in ('inc', 'dec'):
            r, op = a[0], 'addq' if o == 'inc' else 'subq'
            if r in PAIR:
                self.o('%s.%s #1,%s' % (op, 'l' if r in ('ix', 'iy') else 'w', DN[r]))
                return 'KK' if r in ('ix', 'iy') else 'LL'
            if r in HIGH:
                self.o('%s.w #$100,%s' % (op[:3], DN[r]))
                if self.lv & FZ: self.o('move.w %s,-(sp)' % DN[r], 'tst.b (sp)+')
                return 'DL'
            self.o('%s.b #1,%s' % (op, DN[r] if r in BITS else self.ea(r))); return 'DL'
        if o in ('rlca', 'rrca'): self.o('ro%s.b #1,d0' % o[1]); return 'LD'
        if o in ('rla', 'rra'): self.o('scs d7', 'add.b d7,d7', 'rox%s.b #1,d0' % o[1]); return 'LD'
        if o == 'cpl': self.o('not.b d0'); return 'LL'
        if o == 'neg': self.o('neg.b d0'); return 'DD'
        if o == 'scf': self.o('move.w #1,ccr'); return 'LD'
        if o == 'ccf': self.o('eor.b #1,ccr'); return 'KD'
        if o in D.ROT:
            r = a[0]
            t = 'd7' if r in HIGH else DN[r]
            if r in HIGH: self.o('move.w %s,-(sp)' % DN[r], 'move.b (sp)+,d7')
            if o == 'rr': self.o('scs d5', 'add.b d5,d5')
            self.o(dict(sla='add.b {0},{0}', srl='lsr.b #1,{0}', rlc='rol.b #1,{0}', rrc='ror.b #1,{0}', rr='roxr.b #1,{0}')[o].format(t))
            if r in HIGH:
                if self.lv & FLAGS: self.o('move.w sr,d5')
                self.store_high(r, 'd7')
                if self.lv & FLAGS: self.o('move.w d5,ccr')
            return 'DD'
        if o in ('bit', 'set', 'res'):
            n, r = a
            e = DN[r] if r in BITS else self.ea(r)
            if r in HIGH: n += 8
            self.o('%s #%d,%s' % (dict(bit='btst', set='bset', res='bclr')[o], n, e))
            z = 'D' if o == 'bit' else 'L'
            return z + ('K' if len(self.out) == 1 else 'L')
        if o in ('ldir', 'lddr'):
            if o == 'lddr': assert self.k[0] == 1, 'lddr from banked window at %04X' % u.addr
            self.o('bsr %s' % o); return 'LL'
        if o == 'ldi':
            s = self.ea('(hl)')
            self.o('move.b %s,(a4,d2.w)' % s, 'addq.w #1,d3', 'addq.w #1,d2', 'subq.w #1,d1'); return 'LL'
        raise NotImplementedError(D.text(i))

    def emit_alu(self, o, s):
        if s == 'a':
            if o in ('or', 'and'): self.o('tst.b d0'); return 'DD'
            if o in ('xor', 'sub'): self.o('moveq #0,d0'); return 'DD'
        if o == 'sbc':
            self.o('scs d7')
            e = self.src(s, 'd5', True)
            self.o('add.b d7,d7', 'moveq #0,d7', 'subx.b %s,d0' % e)
            return 'DD'
        if o == 'cp' and s == 0: self.o('tst.b d0'); return 'DD'
        e = self.src(s, need_reg=o == 'xor' and not isinstance(s, int))
        if o in ('add', 'sub') and isinstance(s, int) and 1 <= s <= 8: o += 'q'
        self.o('%s.b %s,d0' % (dict(xor='eor', cp='cmp').get(o, o), e))
        return 'DD'

    def emit_rst(self, t):
        if t in (8, 0x20):
            if t == 8: self.o('add.b d0,d0')
            self.o('moveq #0,d2', 'move.b d0,d2', 'add.w d2,d3')
            assert not self.lv & FZ or t == 0x20, '%04X' % self.cur.addr
            return 'LD'
        if t == 0x28:
            self.o('move.w d3,d1', 'move.w d3,d7', 'and.w #$7800,d7', 'move.l bank_base,a5', 'add.w d7,a5')
            if not self.dead('a'): self.o('move.w d3,-(sp)', 'move.b (sp)+,d0', 'or.b #$f0,d0', 'and.b #$f7,d0')
            self.o('or.w #$f000,d3', 'and.w #$f7ff,d3')
            assert not self.lv & FLAGS
            return 'LL'
        e = self.ea('(hl)')
        self.o('lea %s,a0' % e, 'move.b 1(a0),-(sp)', 'move.w (sp)+,d2', 'move.b (a0),d2')
        if t == 0x10: self.o('addq.w #2,d3')
        else: self.o('addq.w #2,d3', 'exg d2,d3')
        return 'LL'

    def emit_group(self, u):
        i, j = u.ins[0], u.ins[1]
        n = len(u.ins)
        if j.op == 'daa':
            e = self.src(i.args[1], 'd7', True)
            if e == 'd0': self.o('move.b d0,d7'); e = 'd7'
            self.o('move.w #4,ccr', 'abcd %s,d0' % e)
            return 'DD'
        if u.last.op == 'sbc':
            if n == 3: self.o('exg d2,d3')
            self.o('sub.w %s,d3' % DN[u.last.args[1]]); return 'DD'
        if i.op in ('rlca', 'rrca'): self.o('ro%s.b #%d,d0' % (i.op[1], n)); return 'LD'
        if i.op in ('sla', 'srl'): self.o('ls%s.b #%d,d0' % (dict(sla='l', srl='r')[i.op], n)); return 'DD'
        if i.op in ('inc', 'dec'): self.o('%s.w #%d,%s' % (dict(inc='addq', dec='subq')[i.op], n, DN[i.args[0]])); return 'LL'
        if n == 3:                                                    # ld e,(hl); inc hl; ld d,(hl) and back
            self.o('lea %s,a0' % self.ea('(hl)'))
            if i.args[0] == 'e': self.o('move.b 1(a0),-(sp)', 'move.w (sp)+,d2', 'move.b (a0),d2')
            else: self.o('move.b d2,(a0)+', 'move.w d2,-(sp)', 'move.b (sp)+,(a0)')
            self.o('addq.w #1,d3'); return 'LL'
        if j.op in ('or', 'and'): self.ld8('a', i.args[1]); return 'DD'   # the move sets the flags
        x, y = i.args[1], j.args[1]
        if ind(x): self.o('move.b %s,-(sp)' % self.ea(y), 'move.w (sp)+,%s' % DN[i.args[0]], 'move.b %s,%s' % (self.ea(x), DN[i.args[0]]))
        else: self.o('move.w %s,%s' % (DN[x], DN[i.args[0]]))
        return 'LL'

    # ---- output ----

    def write(self, fn):
        p, un = self.p, self.units
        assert set(NATIVE) <= set(un), 'NATIVE inside a group'
        # Drop translated units made unreachable by replacing NATIVE blocks (where NATIVE[a][0] != a).
        replacing = {a for a, (cont, _) in NATIVE.items() if cont != a}
        native_refs = {a: {int(x, 16) for x in re.findall(r'L_([0-9A-F]{5})', body)} for a, (_, body) in NATIVE.items()}
        roots = (set(program.VECTORS) | set(p.jump_targets()) | set(p.cont_push.values()) |
                 set(program.EX_RET.values())) & set(un)
        live = set()
        q = list(roots)
        while q:
            a = q.pop()
            if a in live or a not in un: continue
            live.add(a)
            if a in replacing:
                q.extend(native_refs[a])
                if re.search(r'\brts\b', NATIVE[a][1]):
                    for e, _ in self.f.st[a]:
                        for c in p.callers.get(e, ()):
                            q.append(c + p.code[c].n)
            else:
                if a in NATIVE: q.extend(native_refs[a])
                q.extend(self.succ[a])
        with open(fn, 'w') as f:
            w = lambda s: f.write(s + '\n')
            w('; made by transz80.py from the arcade ROMs: do not edit, do not publish')
            w('\tsection code,code')
            w('\txdef L_00000,L_00038,jump_table')
            prev = None
            for a, u in un.items():
                if a not in live: continue
                if prev is not None and prev not in ('jump', 'ret', 'ijump') and end != a: w('\tillegal')
                w('L_%05X:' % a)
                if a in NATIVE: w(NATIVE[a][1].strip('\n'))
                if a in replacing:
                    prev, end = 'jump', u.last.addr + u.last.n
                    continue
                w('; %05X %s' % (a, '; '.join(D.text(x) for x in u.ins)))
                for l in self.final[a]: w(l if l.endswith(':') else '\t' + l)
                prev, end = u.last.flow, u.last.addr + u.last.n
            w('; jp (hl): the 68000 code for a Z80 address. game_start puts the place in this')
            w('; table at the address (made even) in the image, where nothing reads the Z80 code.')
            seen = set()
            w('jump_table:')
            for t in p.jump_targets():
                n = (t + 1) & 0xfffe
                assert n not in seen; seen.add(n)
                w('\tdc.w %d' % (n - 65536 if n > 32767 else n))
                w('\tdc.l L_%05X' % t)
            w('\tdc.w 0,0,0')


if __name__ == '__main__':
    t = Translator(sys.argv[1])
    t.write(sys.argv[2])
    print(t.stats)
    mixed = [a for a, u in t.units.items() if any(3 in (t.win[a][('hl', 'de', 'bc').index(ind(x))],) for i in u.ins for x in i.args if ind(x) in ('hl', 'de', 'bc'))]
    print('window or not, decided when run:', ' '.join('%04X' % a for a in mixed))

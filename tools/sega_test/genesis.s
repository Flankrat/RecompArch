| SPDX-License-Identifier: GPL-3.0-or-later
| RecompArch's Genesis test program: own work, no Sega code. It works as many of the console's parts
| as one screen can: both planes with scrolling, a palette changed in the middle of the picture by
| line interrupts, 40 moving sprites, all three kinds of VDP copying (from memory, fill, copy), the
| controller, the Z80 with its FM and PSG (z80prog.s), and a load of arithmetic whose checksum is
| written on the screen in hexadecimal together with the Z80's.
| Work RAM: FF0000 frame, FF0004 checksum, FF0008 line interrupts, FF000C HV counter samples (they
| depend on exact timing, so they are only in memory), FF0010 pad, FF0100 sprite table, FF0400 scroll.
	.text
	.org 0
	.long 0x00FFFE00, start, trap, trap, illegal, zerodiv, chk, trapv
	.long trap, trap, linea, trap, trap, trap, trap, trap
	.long trap,trap,trap,trap,trap,trap,trap,trap
	.long trap, trap, trap, trap, hint, trap, vint, trap
	.long trap0,trap,trap,trap,trap,trap,trap,trap,trap,trap,trap,trap,trap,trap,trap,trap
	.long trap,trap,trap,trap,trap,trap,trap,trap,trap,trap,trap,trap,trap,trap,trap,trap
	.ascii "SEGA GENESIS    "
	.ascii "RECOMPARCH 2026 "
	.ascii "RECOMPARCH GENESIS TEST PROGRAM                 "
	.ascii "RECOMPARCH GENESIS TEST PROGRAM                 "
	.ascii "GM 00000000-00"
	.word 0
	.ascii "J               "
	.long 0, 0x0FFFF, 0xFF0000, 0xFFFFFF
	.ascii "            "
	.ascii "            "
	.long z80prog, z80end			| for make_code.py
	.ascii "                                "
	.ascii "JUE             "

	.equ VDATA, 0xC00000
	.equ VCTRL, 0xC00004
	.equ RAM, 0xFF0000
start:
	move.w	#0x2700, %sr
	move.b	0xA10001, %d0
	andi.b	#0x0F, %d0
	beq.s	1f
	move.l	#0x53454741, 0xA14000
1:	lea	RAM, %a0		| clear work RAM
	move.w	#0x3F7F, %d0
	moveq	#0, %d1
2:	move.l	%d1, (%a0)+
	dbra	%d0, 2b
	| the Z80's program
	move.w	#0x100, 0xA11100
	move.w	#0x100, 0xA11200
3:	btst	#0, 0xA11100
	bne.s	3b
	lea	z80prog, %a0
	lea	0xA00000, %a1
	move.w	#z80end-z80prog-1, %d0
4:	move.b	(%a0)+, (%a1)+
	dbra	%d0, 4b
	move.w	#0, 0xA11200
	moveq	#40, %d0
	dbra	%d0, .
	move.w	#0, 0xA11100
	move.w	#0x100, 0xA11200
	move.b	#0x40, 0xA10009
	| the VDP
	lea	VCTRL, %a5
	lea	VDATA, %a6
	tst.w	(%a5)
	lea	vdpregs, %a0
	moveq	#(vdpend-vdpregs)/2-1, %d0
5:	move.w	(%a0)+, (%a5)
	dbra	%d0, 5b
	| fill all video memory with 0 (DMA fill)
	move.w	#0x8F01, (%a5)
	move.w	#0x93FF, (%a5)
	move.w	#0x94FF, (%a5)
	move.w	#0x9780, (%a5)
	move.l	#0x40000080, (%a5)
	move.w	#0, (%a6)
6:	move.w	(%a5), %d0
	btst	#1, %d0
	bne.s	6b
	move.w	#0x8F02, (%a5)
	| colours
	move.l	#0xC0000000, (%a5)
	lea	palette, %a0
	moveq	#63, %d0
7:	move.w	(%a0)+, (%a6)
	dbra	%d0, 7b
	| tiles 1-16: hex digits, from 1 bit per pixel; tiles 17-32: patterns by arithmetic
	move.l	#0x40200000, (%a5)
	lea	font, %a0
	moveq	#127, %d0
8:	move.b	(%a0)+, %d1
	bsr	spread
	move.l	%d2, (%a6)
	dbra	%d0, 8b
	moveq	#0, %d3
9:	move.l	%d3, %d2
	mulu	#0x1235, %d2
	move.w	%d3, %d4
	lsr.w	#3, %d4
	rol.l	%d4, %d2
	andi.l	#0x77777777, %d2
	move.l	%d2, (%a6)
	addq.w	#1, %d3
	cmpi.w	#128, %d3
	bne.s	9b
	| plane B at E000: a pattern; plane A at C000: some tiles
	move.l	#0x60000003, (%a5)
	move.w	#2047, %d0
10:	move.w	%d0, %d1
	mulu	#7, %d1
	lsr.w	#4, %d1
	andi.w	#15, %d1
	addi.w	#0x2011, %d1
	btst	#5, %d0
	beq.s	11f
	eori.w	#0x0800, %d1
11:	move.w	%d1, (%a6)
	dbra	%d0, 10b
	move.l	#0x46000003, (%a5)
	move.w	#255, %d0
12:	move.w	%d0, %d1
	andi.w	#15, %d1
	addi.w	#0x4011, %d1
	move.w	%d1, (%a6)
	dbra	%d0, 12b
	| a VDP copy: tiles 17-32 to 64-79
	move.w	#0x8F01, (%a5)
	move.w	#0x9300, (%a5)
	move.w	#0x9402, (%a5)
	move.w	#0x9520, (%a5)
	move.w	#0x9602, (%a5)
	move.w	#0x97C0, (%a5)
	move.l	#0x480000C0, (%a5)
13:	move.w	(%a5), %d0
	btst	#1, %d0
	bne.s	13b
	move.w	#0x8F02, (%a5)
	move.l	#0x12345678, RAM+4
	move.w	#0x8174, (%a5)		| screen and frame interrupt on, DMA on
	move.w	#0x8014, (%a5)		| line interrupts on
	move.w	#0x2300, %sr
main:
	move.l	RAM, %d6
	bsr	work
14:	cmp.l	RAM, %d6
	bne.s	main
	stop	#0x2300
	bra.s	14b

| d1.b -> d2.l: a bit becomes a pixel of colour 15 or 0
spread:	moveq	#7, %d5
	moveq	#0, %d2
1:	lsl.l	#4, %d2
	add.b	%d1, %d1
	bcc.s	2f
	ori.b	#15, %d2
2:	dbra	%d5, 1b
	rts

| arithmetic with a checksum: d0-d5/a0-a3
work:
	movem.l	%d6-%d7/%a4-%a6, -(%sp)
	move.l	RAM+4, %d0
	add.l	%d6, %d0		| the frame's number, or the sum settles on one value
	moveq	#24, %d7
1:	move.w	%d7, %d1
	and.w	#15, %d1
	add.w	%d1, %d1
	move.w	table(%pc,%d1.w), %d1
	jmp	table(%pc,%d1.w)
table:	.word	w0-table,w1-table,w2-table,w3-table,w4-table,w5-table,w6-table,w7-table
	.word	w8-table,w9-table,w10-table,w11-table,w12-table,w13-table,w14-table,w15-table
w0:	mulu	#0xC34F, %d0
	bra	next
w1:	move.l	%d0, %d2		| a quarter: an overflow would leave d2 = d0, and the sum 0
	lsr.l	#2, %d2
	divu	#0x7123, %d2
	eor.l	%d2, %d0
	bra	next
w2:	move.l	%d0, %d2
	asr.l	#7, %d2
	divs	#-1235, %d2
	add.l	%d2, %d0
	bra	next
w3:	move.b	%d0, %d2
	move.b	%d7, %d3
	andi.b	#0x99, %d2
	andi.b	#0x77, %d3
	abcd	%d2, %d3
	sbcd	%d3, %d2
	add.b	%d2, %d0
	bra	next
w4:	roxl.l	#3, %d0
	ror.w	%d7, %d0
	bra	next
w5:	movem.l	%d0-%d5, RAM+0x800
	lea	RAM+0x802, %a0
	move.l	(%a0)+, %d2
	sub.l	-(%a0), %d0
	add.l	%d2, %d0
	bra	next
w6:	trap	#0
	bra	next
w7:	move.w	#3, %d2
	divu	#0, %d2
	bra	next
w8:	move.w	#0x7FFF, %d2
	addq.w	#1, %d2
	trapv
	bra	next
w9:	moveq	#-1, %d2
	chk	#100, %d2
	bra	next
w10:	illegal
	bra	next
w11:	.word	0xA123
	bra	next
w12:	lea	RAM+0x900, %a0
	move.b	%d0, (%a0)
	tas	(%a0)
	scs	%d2
	smi	%d3
	add.b	%d2, %d0
	eor.b	%d3, %d0
	bra	next
w13:	lea	RAM+0x900, %a0
	movep.l	%d0, 0x10(%a0)
	bra	next
w14:	muls	#-12345, %d0
	swap	%d0
	ext.l	%d0
	bra	next
w15:	bsr	inner
	link	%a6, #-8
	move.l	%d0, -4(%a6)
	neg.l	-4(%a6)
	sub.l	-4(%a6), %d0
	unlk	%a6
next:	rol.l	#5, %d0
	addi.l	#0x9E3779B9, %d0
	dbra	%d7, 1b
	move.l	%d0, RAM+4
	movem.l	(%sp)+, %d6-%d7/%a4-%a6
	rts
inner:	lea	string(%pc), %a1
	lea	string(%pc), %a2
	moveq	#7, %d2
1:	cmpm.b	(%a1)+, (%a2)+
	bne.s	2f
	add.b	(%a1), %d0
2:	dbeq	%d2, 1b
	rts
string:	.ascii	"checksum of words"
	.even

trap:	rte
trap0:	addi.l	#0x01000193, %d0
	rte
illegal: linea:
	addq.l	#2, 2(%sp)
	eori.l	#0x55, %d0
	rte
zerodiv: chk: trapv:
	addq.l	#3, %d0
	rte

| the line interrupt: every 16 lines another background colour and scroll
hint:	movem.l	%d0-%d1/%a0, -(%sp)
	move.l	RAM+8, %d0
	addq.l	#1, RAM+8
	andi.w	#15, %d0
	add.w	%d0, %d0
	lea	bars(%pc), %a0
	move.l	#0xC0000000, VCTRL
	move.w	(%a0,%d0.w), VDATA
	move.w	VCTRL+4, %d1
	add.w	%d1, RAM+12
	movem.l	(%sp)+, %d0-%d1/%a0
	rte

vint:	movem.l	%d0-%d7/%a0-%a6, -(%sp)
	addq.l	#1, RAM
	clr.l	RAM+8
	lea	VCTRL, %a5
	lea	VDATA, %a6
	tst.w	(%a5)
	bsr	pad
	| sprites: 40, on curves
	lea	RAM+0x100, %a0
	lea	sine(%pc), %a1
	move.l	RAM, %d6
	moveq	#0, %d0
1:	move.w	%d0, %d1
	mulu	#13, %d1
	add.w	%d6, %d1
	andi.w	#63, %d1
	move.b	(%a1,%d1.w), %d2
	ext.w	%d2
	addi.w	#128+104, %d2
	move.w	%d2, (%a0)+
	move.w	%d0, %d3
	andi.w	#3, %d3
	lsl.w	#2, %d3
	or.w	%d0, %d3
	andi.w	#0x5, %d3
	lsl.w	#8, %d3
	addq.w	#1, %d3
	add.w	%d0, %d3
	cmpi.w	#39, %d0
	bne.s	2f
	clr.b	%d3
2:	move.w	%d3, (%a0)+
	move.w	%d0, %d3
	andi.w	#15, %d3
	addi.w	#0x6040, %d3
	move.w	%d3, (%a0)+
	move.w	%d0, %d1
	lsl.w	#3, %d1
	add.w	%d6, %d1
	add.w	%d6, %d1
	andi.w	#0x1FF, %d1
	addi.w	#100, %d1
	move.w	%d1, (%a0)+
	addq.w	#1, %d0
	cmpi.w	#40, %d0
	bne.s	1b
	| line scroll for both planes
	lea	RAM+0x400, %a0
	move.w	#223, %d0
3:	move.w	%d0, %d1
	add.w	%d6, %d1
	andi.w	#63, %d1
	move.b	(%a1,%d1.w), %d2
	ext.w	%d2
	asr.w	#3, %d2
	move.w	%d2, %d3
	neg.w	%d3
	add.w	%d6, %d3
	cmpi.w	#200, %d0
	bcs.s	31f
	moveq	#0, %d2			| the text stands still
31:	move.w	%d2, (%a0)+
	move.w	%d3, (%a0)+
	dbra	%d0, 3b
	| both to video memory by DMA (the Z80 has to keep off the cartridge meanwhile)
	move.w	#0x100, 0xA11100
4:	btst	#0, 0xA11100
	bne.s	4b
	move.b	0xA01F00, %d7		| what the Z80 found
	lsl.w	#8, %d7
	move.b	0xA01F01, %d7
	move.l	#0x940093A0, (%a5)
	move.l	#0x96809580, (%a5)
	move.w	#0x977F, (%a5)
	move.l	#0x78000083, (%a5)	| F800: sprites
	move.l	#0x940193C0, (%a5)
	move.l	#0x96829500, (%a5)
	move.w	#0x977F, (%a5)
	move.l	#0x7C000083, (%a5)	| FC00: line scroll
	move.w	#0, 0xA11100
	| vertical scroll of plane B
	move.l	#0x40020010, (%a5)
	move.w	%d6, %d0
	lsr.w	#1, %d0
	move.w	%d0, (%a6)
	| text: frame, checksum, pad, Z80's interrupts seen? (its sum depends on timing: memory only)
	move.w	%d7, RAM+0x20
	move.l	#0x40840003, (%a5)
	move.l	%d6, %d0
	bsr	hex8
	move.w	#0, (%a6)
	move.l	RAM+4, %d0
	bsr	hex8
	move.w	#0, (%a6)
	move.w	RAM+16, %d0
	swap	%d0
	moveq	#3, %d1
	bsr	hexn
	movem.l	(%sp)+, %d0-%d7/%a0-%a6
	rte
hex8:	moveq	#7, %d1
hexn:	rol.l	#4, %d0
	move.w	%d0, %d2
	andi.w	#15, %d2
	addi.w	#0x8001, %d2
	move.w	%d2, (%a6)
	dbra	%d1, hexn
	rts
pad:	lea	0xA10003, %a0
	move.b	#0x40, (%a0)
	nop
	nop
	move.b	(%a0), %d0
	move.b	#0, (%a0)
	nop
	nop
	move.b	(%a0), %d1
	andi.w	#0x3F, %d0
	andi.w	#0x30, %d1
	lsl.w	#2, %d1
	or.w	%d1, %d0
	move.w	%d0, RAM+16
	rts

vdpregs: .word	0x8004,0x8134,0x8230,0x833C,0x8407,0x857C,0x8600,0x8700,0x8800,0x8900
	.word	0x8A0F,0x8B03,0x8C81,0x8D3F,0x8E00,0x8F02,0x9001,0x9100,0x9200
vdpend:
bars:	.word	0x0400,0x0420,0x0440,0x0462,0x0484,0x04A6,0x04C8,0x06CA,0x08CC,0x0AAC,0x0C8A,0x0C68,0x0A46,0x0824,0x0602,0x0400
palette:
	.irp	n,0,1,2,3
	.word	0,0x0EEE*0+0x222*(\n+1),0x0246,0x0468,0x068A,0x08AC,0x0ACE,0x0CEE
	.word	0x0E00,0x00E0,0x000E,0x0EE0,0x00EE,0x0E0E,0x0888,0x0EEE
	.endr
sine:	.byte	0,9,19,28,37,46,54,62,69,75,81,86,90,93,95,96,96,95,93,90,86,81,75,69,62,54,46,37,28,19,9,0
	.byte	0,-9,-19,-28,-37,-46,-54,-62,-69,-75,-81,-86,-90,-93,-95,-96,-96,-95,-93,-90,-86,-81,-75,-69,-62,-54,-46,-37,-28,-19,-9,0
font:	.byte	0x3C,0x66,0x6E,0x76,0x66,0x66,0x3C,0, 0x18,0x38,0x18,0x18,0x18,0x18,0x7E,0
	.byte	0x3C,0x66,0x06,0x0C,0x18,0x30,0x7E,0, 0x3C,0x66,0x06,0x1C,0x06,0x66,0x3C,0
	.byte	0x0C,0x1C,0x2C,0x4C,0x7E,0x0C,0x0C,0, 0x7E,0x60,0x7C,0x06,0x06,0x66,0x3C,0
	.byte	0x1C,0x30,0x60,0x7C,0x66,0x66,0x3C,0, 0x7E,0x06,0x0C,0x18,0x18,0x30,0x30,0
	.byte	0x3C,0x66,0x66,0x3C,0x66,0x66,0x3C,0, 0x3C,0x66,0x66,0x3E,0x06,0x0C,0x38,0
	.byte	0x18,0x3C,0x66,0x66,0x7E,0x66,0x66,0, 0x7C,0x66,0x66,0x7C,0x66,0x66,0x7C,0
	.byte	0x3C,0x66,0x60,0x60,0x60,0x66,0x3C,0, 0x78,0x6C,0x66,0x66,0x66,0x6C,0x78,0
	.byte	0x7E,0x60,0x60,0x78,0x60,0x60,0x7E,0, 0x7E,0x60,0x60,0x78,0x60,0x60,0x60,0
z80prog: .incbin "z80prog.bin"
z80end:
	.even
	.org 0x8000
	.set v, 0x1234
	.rept 0x4000
	.word v
	.set v, (v*25173+13849)&0xFFFF
	.endr

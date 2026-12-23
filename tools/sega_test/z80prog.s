; SPDX-License-Identifier: GPL-3.0-or-later
; RecompArch's Genesis test program, the Z80's half: own work, no Sega code.
; Plays notes on the YM2612 and the PSG, counts its 60 Hz interrupts, reads the cartridge through
; the bank window, and keeps a checksum of what it saw where the 68000 looks (0x1F00).
	org 0
	di
	im 1
	ld sp, 0x1FF0
	jr start
	ds 0x38 - $
	push af
	push hl
	ld hl, (0x1F02)		; interrupts seen
	inc hl
	ld (0x1F02), hl
	ld a, 1
	ld (0x1F04), a
	ld a, 20		; stay until the interrupt line is quiet again (it is low for one
wait:	dec a			; line of the picture, 171 cycles), or it would count twice
	jr nz, wait
	pop hl
	pop af
	ei
	reti
start:
	ld hl, 0
	ld (0x1F02), hl
	ld (0x1F00), hl
	xor a
	ld (0x1F04), a
	ld hl, 0x6000		; bank window: cartridge 0x008000
	ld (hl), 1
	ld b, 8
	xor a
bank:	ld (hl), a
	djnz bank
	ld hl, patch		; one instrument for channel 1
	ld b, 25
regs:	ld a, (hl)
	inc hl
	ld c, (hl)
	inc hl
	call ym
	djnz regs
	ei
again:
	ld a, (0x1F04)
	or a
	jr z, again
	xor a
	ld (0x1F04), a
	ld a, (0x1F02)		; a new note every 8 interrupts
	and 7
	call z, note
	call window
	jp again
note:
	ld a, 0x28
	ld c, 0
	call ym			; key off
	ld a, (0x1F02)
	rrca
	rrca
	rrca
	and 7
	ld e, a
	ld d, 0
	ld ix, notes
	add ix, de
	add ix, de
	ld a, 0xA4
	ld c, (ix+1)
	call ym
	ld a, 0xA0
	ld c, (ix+0)
	call ym
	ld a, 0x28
	ld c, 0xF0
	call ym			; key on
	ld a, e			; the PSG's square wave
	or 0x80
	ld (0x7F11), a
	ld a, 8
	add a, e
	ld (0x7F11), a
	ld a, 0x94
	ld (0x7F11), a
	ld a, 0xE4		; and its noise
	ld (0x7F11), a
	ld a, e
	add a, 0xF4
	or 0xF0
	ld (0x7F11), a
	ret
ym:	push af			; register a := c
ymw:	ld a, (0x4000)
	rlca
	jr c, ymw
	pop af
	ld (0x4000), a
	nop
	nop
	ld a, c
	ld (0x4001), a
	ret
window:				; 64 bytes of the cartridge, at a place that moves
	ld a, (0x1F02)
	ld l, a
	ld h, 0x80
	ld de, (0x1F00)
	ld b, 64
sum:	ld a, (hl)
	add a, e
	ld e, a
	ld a, d
	adc a, 0
	rlca
	ld d, a
	inc hl
	djnz sum
	ld (0x1F00), de
	ret
notes:	dw 0x2269, 0x22A1, 0x22DF, 0x2301, 0x2347, 0x2A69, 0x2AA1, 0x2ADF
patch:	db 0x22,0, 0x27,0, 0x28,0, 0x2B,0
	db 0x30,0x71, 0x34,0x0D, 0x38,0x33, 0x3C,0x01
	db 0x40,0x23, 0x44,0x2D, 0x48,0x26, 0x4C,0x00
	db 0x50,0x5F, 0x54,0x99, 0x58,0x5F, 0x5C,0x94
	db 0x60,0x05, 0x64,0x05, 0x68,0x05, 0x6C,0x07
	db 0x80,0x11, 0x8C,0xA6, 0xB0,0x32, 0xB4,0xC0, 0x28,0

/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ps1_machine.h: a PlayStation to switch on and run frame by frame. */
#ifndef RECOMPARCH_PS1_MACHINE_H
#define RECOMPARCH_PS1_MACHINE_H

#include <stdbool.h>
#include <stdint.h>

typedef struct Ps1Frame
{
    const uint32_t* pixels; /* a row is `pitch` pixels; the picture is the rectangle below */
    int32_t pitch, x, y, width, height;
    const int32_t* line_widths; /* each line's own width when the picture changed its mode in between */
    const int16_t* sound; /* left, right; 44100 a second; valid until the next frame */
    uint32_t sound_frames;
    int32_t cycles;
} Ps1Frame;

int ps1_machine_open(bool pal); /* 0: out of memory */
/* region: the four letters the drive reads off a PlayStation disc ("SCEA"), or NULL for a disc that has none. They come
 * from the player's disc, never from a setting. 0: the image can't be opened */
int ps1_machine_disc(const char* path, const char* region);
/* A disc that somebody else reads (ps1_image.h for the hub's games). The functions may be called from another thread; 0: the image
 * doesn't have it. raw: the 2352 bytes of a sector as they are on the disc; mode2: without sync and header; data: the 2048 a program
 * sees; subcode: the eight subchannels as a drive gives them, only where the image holds them. */
typedef struct Ps1DiscTrack { uint8_t number, control; bool music; uint32_t start, pregap; } Ps1DiscTrack; /* control: the Q channel's flags, 4 data */
typedef struct Ps1DiscReader
{
    void* disc;
    int (*raw)(void* disc, uint32_t sector, uint8_t* out);
    int (*mode2)(void* disc, uint32_t sector, uint8_t* out);
    int (*data)(void* disc, uint32_t sector, uint8_t* out);
    int (*subcode)(void* disc, uint32_t sector, uint8_t* out);
    const Ps1DiscTrack* tracks;
    uint32_t count, sectors; /* tracks; where the lead-out begins */
} Ps1DiscReader;
/* Puts it in, between two frames, also while a program runs; NULL opens the lid with nothing in. What was in before is not
 * read any more when this returns. Everything `disc` points to stays until then. 0: it can't be a CD, nothing is in */
int ps1_machine_disc_put(const Ps1DiscReader* disc, const char* region);
/* Before a start: the disc lay in the drive when the console was switched on, so the drive doesn't tell the program that its lid was
 * open (it says that once after a disc was put in, and a program then takes it for a new disc, or for none). ready: it has come up
 * to speed, too, as the BIOS expects when it asks for the disc */
void ps1_machine_disc_was_in(bool ready);
/* 0 while a disc is still coming up to speed (the drive answers a program only after that; a console shows its logo
 * meanwhile, so programs expect a drive that is ready). Run frames until it is, then start the program */
int ps1_machine_disc_ready(void);
int ps1_machine_disc_sector(uint32_t sector, uint8_t* data); /* for the console's system: 2048 bytes, read directly. 0: no disc, no such sector, no data */
/* The player's own BIOS, 512 KB (install/player_bios.h), between ps1_machine_open and the first frame. Without it that memory is empty */
void ps1_machine_bios(const uint8_t* bios);
uint32_t ps1_machine_interrupts(void); /* asked for << 16 | wanted, for the log */
void ps1_machine_close(void);
void ps1_machine_frame(Ps1Frame* out);
uint8_t* ps1_machine_ram(void);
int64_t ps1_machine_time(void); /* cycles since power-on */
void ps1_machine_pad(unsigned port, uint16_t buttons); /* 1 = pressed, in the pad's own order */

uint16_t ps1_machine_pad_lines(unsigned port); /* as the console reads them: 0 = pressed */

/* Memory cards: 128 KB each, slots 0 and 1. Before the machine is opened: whether a slot has one (both do otherwise). */
enum { PS1_CARD_SIZE = 0x20000 };
void ps1_machine_card_slot(unsigned slot, bool card);
int ps1_machine_card_put(unsigned slot, const uint8_t* data); /* what the player's file holds; without it: formatted, empty */
const uint8_t* ps1_machine_card_changed(unsigned slot); /* all of it when the console has written since the last time, else NULL */
/* for the console's system: a sector of 128 bytes read or written directly; whether a card is there; whether it is one that nobody has written to since it was put in */
int ps1_machine_card_sector(unsigned slot, uint32_t sector, uint8_t* data, bool write);
int ps1_machine_card_here(unsigned slot);
int ps1_machine_card_new(unsigned slot);

#endif

/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ps1_reader.c: a disc that somebody else reads (Ps1DiscReader, ps1_machine.h), as the core's disc drive wants it: whole
 * sectors with their subchannels, and the table of contents. The core's own readers of image files aren't involved.
 *
 * What an image keeps of a sector is given as it is. What it leaves out is filled in as every pressed disc has it, because a
 * drive has to answer something: the sync, the header with the sector's time and the checks, a plain subheader where only
 * the 2048 bytes of data are kept, and a Q channel that counts along the tracks. A Q channel the image does hold is never
 * replaced or put right, and nothing here looks for one elsewhere: a disc whose own check needs what the image lacks
 * behaves as the image does. */
#include <stdlib.h>
#include <string.h>

#include "mednafen/cdrom/CDAccess.h"
#include "ps1_machine.h"
#include "ps1_reader.h"

typedef struct { CDAccess base; Ps1DiscReader from; } Reader; /* (base first: the core hands its address back) */

static uint8_t bcd(uint32_t n) { return (uint8_t)(n / 10 % 10 << 4 | n % 10); }
static void put_time(uint8_t* to, uint32_t n) { to[0] = bcd(n / 4500); to[1] = bcd(n / 75 % 60); to[2] = bcd(n % 75); }

/* the track a sector lies in (its gap before index 1 too), or the last one */
static const Ps1DiscTrack* track_at(const Ps1DiscReader* r, uint32_t sector)
{
    uint32_t i;
    for (i = r->count - 1; i > 0 && sector + r->tracks[i].pregap < r->tracks[i].start; i--) {}
    return &r->tracks[i];
}
static void subchannels(const Reader* d, uint8_t* out, int32_t lba)
{
    const Ps1DiscTrack* t = track_at(&d->from, (uint32_t)lba);
    const int gap = (uint32_t)lba < t->start;
    uint8_t q[12];
    unsigned i;
    if (d->from.subcode(d->from.disc, (uint32_t)lba, out)) return;
    q[0] = (uint8_t)(t->control << 4 | 1);
    q[1] = bcd(t->number);
    q[2] = !gap;
    put_time(q + 3, gap ? t->start - (uint32_t)lba : (uint32_t)lba - t->start);
    q[6] = 0;
    put_time(q + 7, (uint32_t)lba + 150);
    subq_generate_checksum(q);
    for (i = 0; i < 96; i++) out[i] = (uint8_t)((gap ? 0x80 : 0) | (q[i / 8] >> (7 - i % 8) & 1) << 6);
}
static bool read_sector(CDAccess* self, uint8_t* out, int32_t lba)
{
    static const uint8_t PLAIN[8] = { 0, 0, 8, 0, 0, 0, 8, 0 }; /* file 0, channel 0, data, twice */
    Reader* d = (Reader*)self;
    const uint32_t sector = (uint32_t)lba;
    subchannels(d, out + 2352, lba);
    if (d->from.raw(d->from.disc, sector, out)) return true;
    memset(out, 0, 2352);
    if (track_at(&d->from, sector)->music) return true; /* (silence) */
    if (d->from.mode2(d->from.disc, sector, out + 16)) encode_mode2_sector(sector + 150, out);
    else if (d->from.data(d->from.disc, sector, out + 24)) { memcpy(out + 16, PLAIN, 8); encode_mode2_form1_sector(sector + 150, out); }
    else memset(out, 0, 2352); /* (not in the image: a drive finds nothing it can read there) */
    return true;
}
static bool read_subchannels(CDAccess* self, uint8_t* out, int32_t lba) { subchannels((Reader*)self, out, lba); return true; }
static bool read_contents(CDAccess* self, TOC* toc)
{
    const Ps1DiscReader* r = &((Reader*)self)->from;
    uint32_t i;
    TOC_Clear(toc);
    toc->first_track = r->tracks[0].number;
    toc->last_track = r->tracks[r->count - 1].number;
    toc->disc_type = DISC_TYPE_CDDA_OR_M1;
    for (i = 0; i < r->count; i++)
    {
        TOC_Track* t = &toc->tracks[r->tracks[i].number];
        t->adr = 1;
        t->control = r->tracks[i].control;
        t->lba = r->tracks[i].start;
        t->valid = true;
        if (!r->tracks[i].music) toc->disc_type = DISC_TYPE_CD_XA;
    }
    toc->tracks[100].adr = 1;
    toc->tracks[100].control = r->tracks[r->count - 1].control & 4;
    toc->tracks[100].lba = r->sectors;
    toc->tracks[100].valid = true;
    if (toc->last_track < 99) toc->tracks[toc->last_track + 1] = toc->tracks[100];
    return true;
}
static void eject(CDAccess* self, bool out) { (void)self; (void)out; }
static void destroy(CDAccess* self) { free(self); }

struct CDAccess* ps1_reader_new(const Ps1DiscReader* from)
{
    Reader* d;
    uint32_t i;
    if (!from->count || from->count > 99 || from->sectors > 99 * 4500u) return NULL;
    for (i = 0; i < from->count; i++)
        if (from->tracks[i].number < 1 || from->tracks[i].number > 99 || from->tracks[i].number != from->tracks[0].number + i ||
            from->tracks[i].start >= from->sectors || (i && from->tracks[i].start <= from->tracks[i - 1].start)) return NULL;
    if (!(d = (Reader*)calloc(1, sizeof *d))) return NULL;
    d->from = *from;
    d->base.Read_Raw_Sector = read_sector;
    d->base.Read_Raw_PW = read_subchannels;
    d->base.Read_TOC = read_contents;
    d->base.Eject = eject;
    d->base.destroy = destroy;
    return &d->base;
}

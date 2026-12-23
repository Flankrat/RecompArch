/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Stands in for zlib's header: BlastEm's network event log and CD images use it, and neither is part
 * of this build. The type is only named. */
#ifndef ZLIB_H
#define ZLIB_H
typedef struct z_stream_s
{
    int unused;
} z_stream;
#endif

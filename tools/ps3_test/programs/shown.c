// SPDX-License-Identifier: GPL-3.0-or-later
// PNG and JPEG files into pixels, with the console's two libraries for that. Each argument is letters for how, a colon and a file's
// name on /dev_hdd0; the pixels go to <name>.<how> there, behind two numbers for width and height. The test makes the files and checks the pixels.
//   a ARGB, r RGBA, b RGB, g grey, h grey and alpha; u the lowest line first; f alpha is 0x5A everywhere; 2, 4, 8 smaller (JPEG only)
//   m the file from memory; c handed over in pieces of 100 bytes; s the picture comes in strips
//   i with s: between two strips it reads the header again and wishes for grey; p a pitch that wraps round when it is multiplied
#include "ps3.h"
#define FUNCTION(library, name, id, ...) s64 name(__VA_ARGS__); WISH(library, name, id)
LIBRARY(cellPngDec);
LIBRARY(cellJpgDec);
FUNCTION(cellPngDec, png_create, 0x157d30c5, u32*, const void*, void*);
FUNCTION(cellPngDec, png_create2, 0x48436b2d, u32*, const void*, void*);
FUNCTION(cellPngDec, png_destroy, 0x820dae1a, u32);
FUNCTION(cellPngDec, png_open, 0xd2bc5bfd, u32, u32*, const void*, void*);
FUNCTION(cellPngDec, png_open2, 0x0c515302, u32, u32*, const void*, void*, const void*);
FUNCTION(cellPngDec, png_close, 0x5b3d1ff1, u32, u32);
FUNCTION(cellPngDec, png_header, 0x9ccdcc95, u32, u32, void*);
FUNCTION(cellPngDec, png_header2, 0x8b33f863, u32, u32, void*, void*);
FUNCTION(cellPngDec, png_set, 0xe97c9bd4, u32, u32, const void*, void*);
FUNCTION(cellPngDec, png_set2, 0x9e9d7d42, u32, u32, const void*, void*, const void*, void*);
FUNCTION(cellPngDec, png_decode, 0x2310f155, u32, u32, void*, const void*, void*);
FUNCTION(cellPngDec, png_decode2, 0x726fc1d0, u32, u32, void*, const void*, void*, const void*, void*);
FUNCTION(cellJpgDec, jpg_create, 0xa7978f59, u32*, const void*, void*);
FUNCTION(cellJpgDec, jpg_destroy, 0xd8ea91f8, u32);
FUNCTION(cellJpgDec, jpg_open, 0x976ca5c2, u32, u32*, const void*, void*);
FUNCTION(cellJpgDec, jpg_open2, 0xa9f703e3, u32, u32*, const void*, void*, const void*);
FUNCTION(cellJpgDec, jpg_close, 0x9338a07a, u32, u32);
FUNCTION(cellJpgDec, jpg_header, 0x6d9ebccf, u32, u32, void*);
FUNCTION(cellJpgDec, jpg_header2, 0xb91eb3d2, u32, u32, void*, void*);
FUNCTION(cellJpgDec, jpg_set, 0xe08f3910, u32, u32, const void*, void*);
FUNCTION(cellJpgDec, jpg_set2, 0x65cbbb16, u32, u32, const void*, void*, const void*, void*);
FUNCTION(cellJpgDec, jpg_decode, 0xaf8bb012, u32, u32, void*, const void*, void*);
FUNCTION(cellJpgDec, jpg_decode2, 0x716f8792, u32, u32, void*, const void*, void*, const void*, void*);

static u8 file[0x100000], pixels[0x200000], strip[0x20000];
static u32 file_size, given, got_lines, line_bytes;
static u32 the_decoder, the_stream, meddle, is_jpeg;
static int same(const char* a, char c)
{
    while (*a && *a != ':')
        if (*a++ == c) return 1;
    return 0;
}
// how much of the last piece was used; where the next one lies
static void next_piece(const u32* used, u32* piece, u32 argument)
{
    given += *used;
    const u32 left = file_size - given;
    piece[0] = (u32)(u64)(file + given);
    piece[1] = left < argument ? left : argument;
}
static void next_strip(const void* about, u32* place, u32 argument)
{
    const u32 lines = ((const u32*)about)[10], at = ((const u32*)about)[6];
    if (at != got_lines) say_number("wrong line", at);
    memcpy(pixels + argument + at * line_bytes, strip, lines * line_bytes);
    got_lines += lines;
    place[0] = (u32)(u64)strip;
    if (!meddle) return;
    static u32 info[16], other[16];
    static const u32 png_grey[8] = { 0, 0, 1, 8 }, jpg_grey[8] = { 0, 8, 0, 0, 1 };
    const u32 e = (u32)(is_jpeg ? jpg_header(the_decoder, the_stream, info) : png_header(the_decoder, the_stream, info));
    const u32 f = (u32)(is_jpeg ? jpg_set(the_decoder, the_stream, jpg_grey, other) : png_set(the_decoder, the_stream, png_grey, other));
    if (e | f) say_hex("in between", e | f);
}
static u32 one(const char* how)
{
    static char name[64], to[64];
    static const u32 none[8];
    static const char* const forms = "gb______hr";
    u32 n = 0, k = 0, decoder, stream, e, about[16] = { 0 }, info[16] = { 0 }, more[8];
    u64 done;
    s32 f;
    const char* rest = how;
    while (*rest != ':') rest++;
    for (const char* p = "/dev_hdd0/"; *p; p++) name[n++] = *p;
    for (const char* p = rest + 1; *p; p++) name[n++] = *p;
    name[n] = 0;
    const int jpeg = name[n - 1] == 'g' && name[n - 2] == 'p', memory = same(how, 'm') || same(how, 'c'), strips = same(how, 's');
    if (call(801, name, 0, &f, 0, 0, 0)) return 1;
    call(802, f, file, sizeof file, &done);
    call(804, f);
    file_size = (u32)done;
    u32 source[8] = { memory, (u32)(u64)name, 0, 0, 0, (u32)(u64)file, file_size, 0 };
    const Function pieces = function_of((void*)next_piece), show = function_of((void*)next_strip);
    const u32 control[2] = { (u32)(u64)&pieces, 100 }, show_it[2] = { (u32)(u64)&show, 8 };
    given = got_lines = 0;
    if (jpeg) jpg_create(&decoder, none, more);
    else same(how, 'r') ? png_create2(&decoder, none, more) : png_create(&decoder, none, more);
    if (same(how, 'c')) e = (u32)(jpeg ? jpg_open2(decoder, &stream, source, more, control) : png_open2(decoder, &stream, source, more, control));
    else e = (u32)(jpeg ? jpg_open(decoder, &stream, source, more) : png_open(decoder, &stream, source, more));
    if (e) return e;
    if (strips) e = (u32)(jpeg ? jpg_header2(decoder, stream, info, more) : png_header2(decoder, stream, info, more));
    else e = (u32)(jpeg ? jpg_header(decoder, stream, info) : png_header(decoder, stream, info));
    if (e) return (jpeg ? jpg_close(decoder, stream) : png_close(decoder, stream)), e;
    u32 form = 20;
    for (u32 j = 0; j < 10; j++)
        if (forms[j] != '_' && forms[j] != 'a' && same(how, forms[j])) form = j + 1;
    const u32 upside = same(how, 'u'), scale = same(how, '2') ? 2 : same(how, '4') ? 4 : same(how, '8') ? 8 : 1;
    const u32 png_in[8] = { 0, upside, form, 8, 0, same(how, 'f'), 0x5A }, jpg_in[8] = { 0, scale, 0, upside, form, 0x5A000000 };
    const u32 strips_in[4] = { 0, jpeg ? 1 : 3, 3 };
    if (strips) e = (u32)(jpeg ? jpg_set2(decoder, stream, jpeg ? jpg_in : png_in, about, strips_in, more) : png_set2(decoder, stream, jpeg ? jpg_in : png_in, about, strips_in, more));
    else e = (u32)(jpeg ? jpg_set(decoder, stream, jpeg ? jpg_in : png_in, about) : png_set(decoder, stream, jpeg ? jpg_in : png_in, about));
    if (e) return e;
    line_bytes = about[1];
    ((u32*)pixels)[0] = about[2], ((u32*)pixels)[1] = about[3];
    const u64 pitch[1] = { same(how, 'p') ? 1ull << 61 : line_bytes };
    the_decoder = decoder, the_stream = stream, meddle = (u32)same(how, 'i'), is_jpeg = (u32)jpeg;
    u32 first = (u32)(u64)strip;
    if (strips) e = (u32)(jpeg ? jpg_decode2(decoder, stream, strip, pitch, more, show_it, &first) : png_decode2(decoder, stream, strip, pitch, more, show_it, &first));
    else e = (u32)(jpeg ? jpg_decode(decoder, stream, pixels + 8, pitch, more) : png_decode(decoder, stream, pixels + 8, pitch, more));
    (jpeg ? jpg_close(decoder, stream) : png_close(decoder, stream));
    if (e) return e;
    if ((jpeg ? jpg_close(decoder, stream) : png_close(decoder, stream)) == 0) return 2; // (twice)
    (jpeg ? jpg_destroy(decoder) : png_destroy(decoder));
    while (name[k]) to[k] = name[k], k++;
    to[k++] = '.';
    for (const char* p = how; *p != ':'; p++) to[k++] = *p;
    to[k] = 0;
    call(801, to, 01101, &f, 0777, 0, 0);
    call(803, f, pixels, 8 + about[3] * line_bytes, &done);
    call(804, f);
    return 0;
}
static int test(int argc, char** argv)
{
    for (int k = 1; k < argc; k++)
    {
        say(argv[k]);
        say_hex("", one(argv[k]));
    }
    return 0;
}

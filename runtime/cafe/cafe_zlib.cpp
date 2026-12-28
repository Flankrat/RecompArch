// SPDX-License-Identifier: GPL-3.0-or-later
// The console's zlib125: packing and unpacking, done by the zlib the program is built with. What a stream is at between two
// calls stays on the PC, not in the game's memory: the PC's zlib needs more room than a game may have set aside for the old
// one. The game's stream holds a number for it where zlib keeps a pointer of its own.
#include <algorithm>
#include <map>
#include <memory>
#include <mutex>

#include <zlib.h>

#include "cafe_base.h"
#include "cafe_life.h"

namespace cafe
{
namespace
{
struct GameStream                    // z_stream as a 32-bit console has it
{
    /* +0x00 */ MEMPTR<uint8> in;
    /* +0x04 */ uint32be inSize, inTotal;
    /* +0x0C */ MEMPTR<uint8> out;
    /* +0x10 */ uint32be outSize, outTotal;
    /* +0x18 */ uint32be message, state, allocate, release, opaque, kind, sum, reserved;
};
static_assert(sizeof(GameStream) == 0x38);
struct OnPc
{
    z_stream z{};
    bool packs = false;
    ~OnPc() { packs ? deflateEnd(&z) : inflateEnd(&z); }
};
std::mutex s_lock;                   // for the list; a stream itself is one thread's at a time, as zlib asks
std::map<uint32, std::shared_ptr<OnPc>> s_streams;
uint32 s_next = 1;

std::shared_ptr<OnPc> Find(const GameStream* stream)
{
    std::lock_guard lock(s_lock);
    const auto it = s_streams.find(stream->state);
    return it == s_streams.end() ? nullptr : it->second;
}
void Take(z_stream& z, const GameStream* s)
{
    z.next_in = s->in.GetPtr();
    z.avail_in = s->inSize;
    z.total_in = (uint32)s->inTotal;
    z.next_out = s->out.GetPtr();
    z.avail_out = s->outSize;
    z.total_out = (uint32)s->outTotal;
}
sint32 Give(GameStream* s, const z_stream& z, int result)
{
    s->in = z.next_in;
    s->inSize = z.avail_in;
    s->inTotal = (uint32)z.total_in;
    s->out = z.next_out;
    s->outSize = z.avail_out;
    s->outTotal = (uint32)z.total_out;
    s->kind = (uint32)z.data_type;
    s->sum = (uint32)z.adler;
    s->message = 0;
    return result;
}
template <class Begin>
sint32 New(GameStream* s, bool packs, Begin begin)
{
    auto pc = std::make_shared<OnPc>();
    pc->packs = packs;
    Take(pc->z, s);
    const int result = begin(&pc->z);
    s->state = 0;
    if (result == Z_OK)
    {
        std::lock_guard lock(s_lock);
        s->state = s_next;
        s_streams[s_next++] = pc;
    }
    s->inTotal = s->outTotal = 0;
    s->message = 0;
    s->sum = (uint32)pc->z.adler;
    return result;
}
template <class Work>
sint32 With(GameStream* s, Work work)
{
    const auto pc = Find(s);
    if (!pc) return Z_STREAM_ERROR;
    Take(pc->z, s);
    const int result = work(&pc->z);
    return Give(s, pc->z, result);
}
sint32 End(GameStream* s)
{
    std::lock_guard lock(s_lock);
    const bool there = s_streams.erase(s->state);
    s->state = 0;
    return there ? Z_OK : Z_STREAM_ERROR;
}

sint32 InflateInit(GameStream* s) { return New(s, false, [](z_stream* z) { return inflateInit(z); }); }
sint32 InflateInit2(GameStream* s, sint32 window) { return New(s, false, [=](z_stream* z) { return inflateInit2(z, window); }); }
sint32 Inflate(GameStream* s, sint32 flush) { return With(s, [=](z_stream* z) { return inflate(z, flush); }); }
sint32 InflateReset(GameStream* s) { return With(s, [](z_stream* z) { return inflateReset(z); }); }
sint32 InflateReset2(GameStream* s, sint32 window) { return With(s, [=](z_stream* z) { return inflateReset2(z, window); }); }
sint32 DeflateInit(GameStream* s, sint32 level) { return New(s, true, [=](z_stream* z) { return deflateInit(z, level); }); }
sint32 DeflateInit2(GameStream* s, sint32 level, sint32 method, sint32 window, sint32 memory, sint32 strategy)
{
    return New(s, true, [=](z_stream* z) { return deflateInit2(z, level, method, window, memory, strategy); });
}
sint32 Deflate(GameStream* s, sint32 flush) { return With(s, [=](z_stream* z) { return deflate(z, flush); }); }
sint32 DeflateReset(GameStream* s) { return With(s, [](z_stream* z) { return deflateReset(z); }); }
uint32 DeflateBound(GameStream* s, uint32 size)
{
    const auto pc = Find(s);
    return (uint32)deflateBound(pc ? &pc->z : nullptr, size);
}
template <class Work>
sint32 Whole(uint32be* outSize, Work work)
{
    uLongf size = (uint32)*outSize;
    const int result = work(&size);
    *outSize = (uint32)size;
    return result;
}
sint32 Uncompress(uint8* out, uint32be* outSize, const uint8* in, uint32 inSize) { return Whole(outSize, [=](uLongf* size) { return uncompress(out, size, in, inSize); }); }
sint32 Compress(uint8* out, uint32be* outSize, const uint8* in, uint32 inSize) { return Whole(outSize, [=](uLongf* size) { return compress(out, size, in, inSize); }); }
sint32 Compress2(uint8* out, uint32be* outSize, const uint8* in, uint32 inSize, sint32 level) { return Whole(outSize, [=](uLongf* size) { return compress2(out, size, in, inSize, level); }); }
uint32 CompressBound(uint32 size) { return (uint32)compressBound(size); }
uint32 Crc32(uint32 crc, const uint8* data, uint32 size) { return (uint32)crc32(crc, data, size); }
uint32 Adler32(uint32 sum, const uint8* data, uint32 size) { return (uint32)adler32(sum, data, size); }
}

void ForgetZlib()
{
    std::lock_guard lock(s_lock);
    s_streams.clear();
}
void InitializeZlib()
{
    ForgetZlib();
    cafeExportRegisterFunc(InflateInit, "zlib125", "inflateInit_", 0);
    cafeExportRegisterFunc(InflateInit2, "zlib125", "inflateInit2_", 0);
    cafeExportRegisterFunc(Inflate, "zlib125", "inflate", 0);
    cafeExportRegisterFunc(InflateReset, "zlib125", "inflateReset", 0);
    cafeExportRegisterFunc(InflateReset2, "zlib125", "inflateReset2", 0);
    cafeExportRegisterFunc(End, "zlib125", "inflateEnd", 0);
    cafeExportRegisterFunc(DeflateInit, "zlib125", "deflateInit_", 0);
    cafeExportRegisterFunc(DeflateInit2, "zlib125", "deflateInit2_", 0);
    cafeExportRegisterFunc(Deflate, "zlib125", "deflate", 0);
    cafeExportRegisterFunc(DeflateReset, "zlib125", "deflateReset", 0);
    cafeExportRegisterFunc(DeflateBound, "zlib125", "deflateBound", 0);
    cafeExportRegisterFunc(End, "zlib125", "deflateEnd", 0);
    cafeExportRegisterFunc(Uncompress, "zlib125", "uncompress", 0);
    cafeExportRegisterFunc(Compress, "zlib125", "compress", 0);
    cafeExportRegisterFunc(Compress2, "zlib125", "compress2", 0);
    cafeExportRegisterFunc(CompressBound, "zlib125", "compressBound", 0);
    cafeExportRegisterFunc(Crc32, "zlib125", "crc32", 0);
    cafeExportRegisterFunc(Adler32, "zlib125", "adler32", 0);
}
}

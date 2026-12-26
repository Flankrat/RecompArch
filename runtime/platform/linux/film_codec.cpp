// SPDX-License-Identifier: GPL-3.0-or-later
// Films on Linux (film_codec.h): the system's FFmpeg (libavcodec and libavutil), opened with dlopen when the first film plays,
// like libcurl in http.cpp. FFmpeg's headers are not used: distributions have different versions of it, and what is needed here
// is the same in all of those listed below (a few functions, and the first fields of two structures).
#include "../film_codec.h"

#include <dlfcn.h>

#include <cstring>
#include <string>

namespace
{
constexpr int kH264 = 27;                    // AV_CODEC_ID_H264
constexpr int kPlanar = 0, kPlanarFull = 12, kTurns = 23;                    // AV_PIX_FMT_YUV420P, YUVJ420P, NV12

struct Packet                                // AVPacket's beginning
{
    void* owner;
    int64_t pts, dts;
    uint8_t* data;
    int size;
};
struct Frame                                 // AVFrame's beginning
{
    uint8_t* data[8];
    int row[8];
    uint8_t** more;
    int width, height, sounds, format;
    int older[4];                            // (key_frame, which newer ones don't have, pict_type, the points' shape: 16 bytes either way)
    int64_t pts;
};
static_assert(offsetof(Frame, width) == 104 && offsetof(Frame, pts) == 136);

struct Ffmpeg
{
    const void* (*find)(int);
    void* (*allocContext)(const void*);
    void (*freeContext)(void**);
    int (*open)(void*, const void*, void**);
    int (*send)(void*, const Packet*);
    int (*receive)(void*, Frame*);
    Packet* (*allocPacket)();
    void (*freePacket)(Packet**);
    int (*newPacket)(Packet*, int);
    void (*unrefPacket)(Packet*);
    Frame* (*allocFrame)();
    void (*freeFrame)(Frame**);
    int (*setNumber)(void*, const char*, int64_t, int);
    void (*logLevel)(int);
    const void* codec = nullptr;
    bool there = false;                      // the library (codec: and it can read H.264)

    Ffmpeg()
    {
        // libavcodec's number and the libavutil that belongs to it, FFmpeg 8 to 4
        static constexpr struct { int codec, util; } kVersions[] = { { 62, 60 }, { 61, 59 }, { 60, 58 }, { 59, 57 }, { 58, 56 } };
        for (const auto& version : kVersions)
        {
            void* c = dlopen(("libavcodec.so." + std::to_string(version.codec)).c_str(), RTLD_NOW | RTLD_LOCAL);
            if (!c) continue;
            void* u = dlopen(("libavutil.so." + std::to_string(version.util)).c_str(), RTLD_NOW | RTLD_LOCAL);
            bool all = u != nullptr;
            const auto get = [&](auto& to, void* lib, const char* name) {
                to = lib ? (std::remove_reference_t<decltype(to)>)dlsym(lib, name) : nullptr;
                all &= to != nullptr;
            };
            get(find, c, "avcodec_find_decoder");
            get(allocContext, c, "avcodec_alloc_context3");
            get(freeContext, c, "avcodec_free_context");
            get(open, c, "avcodec_open2");
            get(send, c, "avcodec_send_packet");
            get(receive, c, "avcodec_receive_frame");
            get(allocPacket, c, "av_packet_alloc");
            get(freePacket, c, "av_packet_free");
            get(newPacket, c, "av_new_packet");
            get(unrefPacket, c, "av_packet_unref");
            get(allocFrame, u, "av_frame_alloc");
            get(freeFrame, u, "av_frame_free");
            get(setNumber, u, "av_opt_set_int");
            get(logLevel, u, "av_log_set_level");
            if (all)
            {
                there = true;
                // (tried out: a distribution may have the name of a decoder without one behind it)
                codec = find(kH264);
                void* context = codec ? allocContext(codec) : nullptr;
                logLevel(-8);                // (AV_LOG_QUIET: what it says of a damaged film is no use to a player)
                if (!context || open(context, codec, nullptr) < 0) codec = nullptr;
                if (context) freeContext(&context);
                if (codec) return;
            }
            // (some distributions leave H.264 out of theirs; another version beside it may have it)
            if (u) dlclose(u);
            dlclose(c);
        }
    }
};
const Ffmpeg& TheFfmpeg()
{
    static const Ffmpeg it;
    return it;
}

class Codec final : public FilmCodec
{
public:
    bool Open()
    {
        const Ffmpeg& av = TheFfmpeg();
        if (!av.codec || !(m_context = av.allocContext(av.codec))) return false;
        av.setNumber(m_context, "threads", 1, 0);            // (more would each hold a picture back)
        av.setNumber(m_context, "apply_cropping", 0, 0);     // (we do it)
        return av.open(m_context, av.codec, nullptr) >= 0 && (m_packet = av.allocPacket()) && (m_frame = av.allocFrame());
    }
    ~Codec() override
    {
        const Ffmpeg& av = TheFfmpeg();
        if (m_frame) av.freeFrame(&m_frame);
        if (m_packet) av.freePacket(&m_packet);
        if (m_context) av.freeContext(&m_context);
    }
    bool Decode(const uint8_t* stream, size_t size, uint32_t number, bool, const FilmShow& show) override
    {
        const Ffmpeg& av = TheFfmpeg();
        if (!size || size > 0x7FFFFFFF - 64 || av.newPacket(m_packet, (int)size) < 0) return false;
        memcpy(m_packet->data, stream, size);
        m_packet->pts = m_packet->dts = number;
        const bool fine = av.send(m_context, m_packet) >= 0;
        av.unrefPacket(m_packet);
        TakePictures(show);
        return fine;
    }
    void Drain(const FilmShow& show) override
    {
        TheFfmpeg().send(m_context, nullptr);
        TakePictures(show);
    }
private:
    void TakePictures(const FilmShow& show)
    {
        while (TheFfmpeg().receive(m_context, m_frame) >= 0)
        {
            const Frame& f = *m_frame;
            if ((f.format != kPlanar && f.format != kPlanarFull && f.format != kTurns) || f.width <= 0 || f.height <= 0 || f.row[0] <= 0 || f.row[1] <= 0) continue;
            FilmPlanes picture;
            const bool turns = f.format == kTurns;
            picture.y = f.data[0];
            picture.u = f.data[1];
            picture.v = turns ? f.data[1] + 1 : f.data[2];
            picture.yRow = (size_t)f.row[0];
            picture.uvRow = (size_t)f.row[1];
            picture.uvStep = turns ? 2 : 1;
            picture.width = (uint32_t)f.width;
            picture.height = (uint32_t)f.height;
            picture.number = (uint32_t)f.pts;
            show(picture);
        }
    }

    void* m_context = nullptr;
    Packet* m_packet = nullptr;
    Frame* m_frame = nullptr;
};
}

const char* FilmCodec_WhyNone()
{
    const Ffmpeg& av = TheFfmpeg();
    if (av.codec) return nullptr;
    return av.there ? "The FFmpeg on this system was made without H.264, the format of this film. Install your distribution's full FFmpeg (on Fedora: ffmpeg from RPM Fusion), then start the game again. "
                      "Until then the picture stays black while a film plays; the game goes on after it."
                    : "Films need FFmpeg, which this system doesn't have. Install it (the package is called ffmpeg), then start the game again. "
                      "Until then the picture stays black while a film plays; the game goes on after it.";
}
bool FilmCodec_InStreamOrder() { return false; }
std::unique_ptr<FilmCodec> FilmCodec_Open(uint32_t, uint32_t, uint32_t)
{
    auto codec = std::make_unique<Codec>();
    if (!codec->Open()) return nullptr;
    return codec;
}

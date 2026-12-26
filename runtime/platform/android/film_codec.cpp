// SPDX-License-Identifier: GPL-3.0-or-later
// Films on Android (film_codec.h): MediaCodec. Its software decoder is asked for first: every phone has the same one, it is fast
// enough for a console's films, and its pictures lie in memory the way it says; the chips' own differ from phone to phone.
#include "../film_codec.h"

#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>

#include <algorithm>
#include <cstring>
#include <memory>

namespace
{
constexpr int32_t kPlanar = 19, kTurns = 21;                            // COLOR_FormatYUV420Planar, SemiPlanar
constexpr int64_t kEach = 1000;                                         // a piece's number as a time, in microseconds
constexpr int64_t kLongest = 500000;                                    // waited for a picture, or for room for a piece

struct Release
{
    void operator()(AMediaCodec* p) const { AMediaCodec_delete(p); }
    void operator()(AMediaFormat* p) const { AMediaFormat_delete(p); }
};
using CodecPointer = std::unique_ptr<AMediaCodec, Release>;
using FormatPointer = std::unique_ptr<AMediaFormat, Release>;

CodecPointer Create(bool& software)
{
    CodecPointer codec(AMediaCodec_createCodecByName("c2.android.avc.decoder"));
    software = codec != nullptr;
    if (!codec) codec.reset(AMediaCodec_createDecoderByType("video/avc"));
    return codec;
}

class Codec final : public FilmCodec
{
public:
    explicit Codec(uint32_t heldBack) : m_heldBack(heldBack) {}
    ~Codec() override { if (m_started) AMediaCodec_stop(m_codec.get()); }
    bool Open(uint32_t width, uint32_t height)
    {
        m_codec = Create(m_software);
        FormatPointer format(AMediaFormat_new());
        if (!m_codec || !format) return false;
        AMediaFormat_setString(format.get(), AMEDIAFORMAT_KEY_MIME, "video/avc");
        AMediaFormat_setInt32(format.get(), AMEDIAFORMAT_KEY_WIDTH, (int32_t)width);
        AMediaFormat_setInt32(format.get(), AMEDIAFORMAT_KEY_HEIGHT, (int32_t)height);
        AMediaFormat_setInt32(format.get(), AMEDIAFORMAT_KEY_COLOR_FORMAT, m_software ? kPlanar : kTurns);
        AMediaFormat_setInt32(format.get(), AMEDIAFORMAT_KEY_MAX_INPUT_SIZE, (int32_t)std::max<uint32_t>(width * height * 3 / 2, 1u << 20));
        if (AMediaCodec_configure(m_codec.get(), format.get(), nullptr, nullptr, 0) != AMEDIA_OK) return false;
        return m_started = AMediaCodec_start(m_codec.get()) == AMEDIA_OK;
    }
    bool Decode(const uint8_t* stream, size_t size, uint32_t number, bool picture, const FilmShow& show) override
    {
        if (!Send(stream, size, number, 0, show)) return false;
        m_inside += picture;
        // It works on threads of its own: a picture the stream lets it show by now is waited for. If none comes it holds back more
        // than the stream says, or could not read one, or it was half a picture; after a few of those nothing is waited for any more,
        // or the film would crawl
        while (m_inside > m_heldBack && !m_broken && m_misses < 3)
            if (!TakePicture(kLongest, show)) { m_heldBack = m_inside; m_misses++; }
        while (TakePicture(0, show)) {}
        return !m_broken;
    }
    bool Broken() const override { return m_broken; }
    void Drain(const FilmShow& show) override
    {
        if (!Send(nullptr, 0, 0, AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM, show)) return;
        while (!m_ended && TakePicture(kLongest, show)) {}
    }
private:
    bool Send(const uint8_t* stream, size_t size, uint32_t number, uint32_t flags, const FilmShow& show)
    {
        ssize_t which = -1;
        for (int64_t waited = 0; which < 0 && waited < kLongest && !m_broken; waited += 10000)
        {
            which = AMediaCodec_dequeueInputBuffer(m_codec.get(), 10000);
            if (which < 0) while (TakePicture(0, show)) {}         // (it may wait for us to take some)
        }
        if (which < 0) return false;
        size_t room = 0;
        uint8_t* to = AMediaCodec_getInputBuffer(m_codec.get(), (size_t)which, &room);
        const bool fits = to && size <= room;
        if (fits && size) memcpy(to, stream, size);
        return AMediaCodec_queueInputBuffer(m_codec.get(), (size_t)which, 0, fits ? size : 0, (uint64_t)number * kEach, flags) == AMEDIA_OK && fits;
    }
    // False: none came in that time
    bool TakePicture(int64_t wait, const FilmShow& show)
    {
        for (int news = 0; news < 8; news++)
        {
            AMediaCodecBufferInfo info{};
            const ssize_t which = AMediaCodec_dequeueOutputBuffer(m_codec.get(), &info, wait);
            if (which == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) { ReadLayout(); continue; }
            if (which == AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) continue;
            if (which < 0)
            {
                m_broken |= which != AMEDIACODEC_INFO_TRY_AGAIN_LATER;
                return false;
            }
            m_ended |= (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) != 0;
            size_t size = 0;
            const uint8_t* p = AMediaCodec_getOutputBuffer(m_codec.get(), (size_t)which, &size);
            const bool picture = p && info.size > 0;
            if (picture)
            {
                Show(p + info.offset, (size_t)info.size, (uint32_t)((info.presentationTimeUs + kEach / 2) / kEach), show);
                if (m_inside) m_inside--;
            }
            AMediaCodec_releaseOutputBuffer(m_codec.get(), (size_t)which, false);
            return picture || !m_ended;
        }
        return false;
    }
    void ReadLayout()
    {
        FormatPointer format(AMediaCodec_getOutputFormat(m_codec.get()));
        if (!format) return;
        const auto get = [&](const char* name, int32_t otherwise) {
            int32_t v = 0;
            return AMediaFormat_getInt32(format.get(), name, &v) && v > 0 ? v : otherwise;
        };
        m_width = get(AMEDIAFORMAT_KEY_WIDTH, 0);
        m_height = get(AMEDIAFORMAT_KEY_HEIGHT, 0);
        m_row = std::max(get(AMEDIAFORMAT_KEY_STRIDE, m_width), m_width);
        m_rows = std::max(get(AMEDIAFORMAT_KEY_SLICE_HEIGHT, m_height), m_height);
        m_kind = get(AMEDIAFORMAT_KEY_COLOR_FORMAT, 0);
    }
    void Show(const uint8_t* p, size_t size, uint32_t number, const FilmShow& show)
    {
        if (!m_width) ReadLayout();
        const size_t row = (size_t)m_row, points = row * (size_t)m_rows;
        // (some only say "flexible": the software decoder is planar then, the chips' take turns)
        const bool turns = m_kind != kPlanar && (m_kind == kTurns || !m_software);
        // (the last row of the colour may end where the picture does)
        const size_t colour = turns ? row * (size_t)(m_height / 2 - 1) + (size_t)m_width : row / 2 * (size_t)(m_rows / 2 + m_height / 2 - 1) + (size_t)m_width / 2;
        if (m_width < 2 || m_height < 2 || size < points + colour) return;
        FilmPlanes picture;
        picture.y = p;
        picture.u = p + points;
        picture.v = turns ? picture.u + 1 : picture.u + row / 2 * (size_t)(m_rows / 2);
        picture.yRow = row;
        picture.uvRow = turns ? row : row / 2;
        picture.uvStep = turns ? 2 : 1;
        picture.width = (uint32_t)m_width;
        picture.height = (uint32_t)m_height;
        picture.number = number;
        show(picture);
    }

    CodecPointer m_codec;
    uint32_t m_heldBack, m_inside = 0, m_misses = 0;
    int32_t m_width = 0, m_height = 0, m_row = 0, m_rows = 0, m_kind = 0;
    bool m_started = false, m_ended = false, m_software = false, m_broken = false;
};
}

const char* FilmCodec_WhyNone()
{
    static const bool there = [] { bool software; return Create(software) != nullptr; }();
    return there ? nullptr : "This phone has no decoder for films (H.264). The picture stays black while one plays; the game goes on after it.";
}
bool FilmCodec_InStreamOrder() { return true; }
std::unique_ptr<FilmCodec> FilmCodec_Open(uint32_t width, uint32_t height, uint32_t heldBack)
{
    auto codec = std::make_unique<Codec>(heldBack);
    if (!codec->Open(width, height)) return nullptr;
    return codec;
}

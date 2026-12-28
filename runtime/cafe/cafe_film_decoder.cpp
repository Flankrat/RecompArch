// SPDX-License-Identifier: GPL-3.0-or-later
// Films of Wii U games: reads what a stream says of itself and hands it to the system's decoder (platform/film_codec.h).
#include "cafe_film_decoder.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <map>

#include "platform/film_codec.h"

namespace cafe
{
namespace
{
using Bytes = std::vector<uint8_t>;
constexpr uint32_t kMostWidth = 4096, kMostHeight = 2304;        // (the console: 2800 by 1408)
constexpr uint32_t kMostHeldBack = 5;                            // pictures the console holds back, to bring them into order

// The bits of one parameter set, without the bytes that only keep start marks out of it
class Bits
{
public:
    Bits(const uint8_t* p, size_t size)
    {
        int zeros = 0;
        for (size_t i = 0; i < size; i++)
        {
            if (zeros >= 2 && p[i] == 3) { zeros = 0; continue; }
            if (zeros >= 2 && p[i] < 3) break;                    // (the next mark)
            zeros = p[i] ? 0 : zeros + 1;
            m_bytes.push_back(p[i]);
        }
    }
    bool Good() const { return m_at <= m_bytes.size() * 8; }
    size_t At() const { return m_at; }
    void Go(size_t at) { m_at = at; }
    uint32_t Take(int count)
    {
        uint32_t v = 0;
        for (; count; count--, m_at++) v = v << 1 | (m_at / 8 < m_bytes.size() ? m_bytes[m_at / 8] >> (7 - m_at % 8) & 1 : 0);
        return v;
    }
    uint32_t Number()                                             // ue(v)
    {
        int zeros = 0;
        while (!Take(1))
            if (++zeros > 31 || !Good()) { m_at = m_bytes.size() * 8 + 1; return 0; }
        return zeros ? (1u << zeros) - 1 + Take(zeros) : 0;
    }
    int32_t Signed()                                              // se(v)
    {
        const uint32_t n = Number();
        return n & 1 ? (int32_t)((n + 1) / 2) : -(int32_t)(n / 2);
    }
private:
    Bytes m_bytes;
    size_t m_at = 0;
};
class BitWriter
{
public:
    void Put(uint32_t v, int count)
    {
        for (int i = count - 1; i >= 0; i--)
        {
            if (!m_used) m_bytes.push_back(0);
            m_bytes.back() |= (uint8_t)((v >> i & 1) << (7 - m_used));
            m_used = (m_used + 1) % 8;
        }
    }
    void Number(uint32_t v)
    {
        int bits = 0;
        while (((uint64_t)v + 1) >> (bits + 1)) bits++;
        Put(0, bits);
        if (bits == 32) Put(1, 1);
        Put(v + 1, std::min(bits + 1, 32));
    }
    // Ends the set and adds it, with a 3 wherever it would look like a start mark
    void End(Bytes& to)
    {
        Put(1, 1);
        int zeros = 0;
        for (const uint8_t b : m_bytes)
        {
            if (zeros >= 2 && b <= 3) { to.push_back(3); zeros = 0; }
            to.push_back(b);
            zeros = b ? 0 : zeros + 1;
        }
    }
private:
    Bytes m_bytes;
    int m_used = 0;
};
// What a decoder has to know beyond the format, and where it stands in the set
struct Set
{
    FilmFormat format;
    uint32_t profile = 0, limits = 0, level = 0;
    uint32_t order = 0, references = 0;                          // how pictures are numbered (2: shown as they come), how many are looked back to
    size_t crop = 0, more = 0;                                   // the bits that say whether cropping, and more about showing it (VUI), follow
};
bool ReadSet(Bits in, Set& set)
{
    FilmFormat& f = set.format;
    const uint32_t profile = set.profile = in.Take(8);
    if (profile != 66 && profile != 77 && profile != 100) return false;      // (baseline, main, high: what the console plays)
    set.limits = in.Take(8);
    set.level = in.Take(8);
    if (in.Number() > 31) return false;
    if (profile == 100)
    {
        if (in.Number() > 1) return false;                        // (4:2:0 only)
        in.Number(); in.Number();
        in.Take(1);
        if (in.Take(1))
            for (int list = 0; list < 8; list++)
                if (in.Take(1))
                    for (int i = 0, last = 8, next = 8; i < (list < 6 ? 16 : 64); i++)
                    {
                        if (next)
                        {
                            const int32_t step = in.Signed();
                            if (step < -128 || step > 127) return false;
                            next = (last + step + 256) % 256;
                        }
                        if (next) last = next;
                    }
    }
    in.Number();
    const uint32_t order = set.order = in.Number();
    if (order == 0) in.Number();
    else if (order == 1)
    {
        in.Take(1);
        in.Signed(); in.Signed();
        for (uint32_t n = in.Number(); n && in.Good(); n--) in.Signed();
    }
    set.references = in.Number();
    if (set.references > 16) return false;
    in.Take(1);
    const uint32_t across = in.Number() + 1, down = in.Number() + 1;
    f = {};
    f.halves = !in.Take(1);
    if (f.halves) in.Take(1);
    in.Take(1);
    if (across > kMostWidth / 16 || down > kMostHeight / 16) return false;
    f.width = across * 16;
    f.height = down * 16 * (f.halves ? 2 : 1);
    set.crop = in.At();
    f.cropped = in.Take(1);
    if (f.cropped)
    {
        for (uint32_t* side : { &f.left, &f.right, &f.top, &f.bottom })
            if ((*side = in.Number()) > kMostWidth) return false;
        if (2 * (f.left + f.right) >= f.width || (f.halves ? 4 : 2) * (f.top + f.bottom) >= f.height) return false;
    }
    set.more = in.At();
    return in.Good() && f.height <= kMostHeight;
}

// How many pictures a decoder has room for: 16, less for large ones of a low level (H.264, table A-1)
uint32_t RoomOf(const Set& set)
{
    static constexpr struct { uint32_t level, blocks; } kRooms[] = {
        { 10, 396 }, { 11, 900 }, { 20, 2376 }, { 21, 4752 }, { 30, 8100 }, { 31, 18000 }, { 32, 20480 }, { 41, 32768 }, { 42, 34816 }, { 50, 110400 }, { 51, 184320 } };
    uint32_t blocks = 184320;
    for (const auto& room : kRooms)
        if (set.level <= room.level) { blocks = room.blocks; break; }
    return std::clamp(blocks / (set.format.width / 16 * (set.format.height / 16)), 1u, 16u);
}
// The set as it goes to a decoder: written anew, saying how many pictures are held back, and without cropping.
// A decoder may hold back as many pictures as it has room for (up to 16) unless the stream says how many it needs, and many of
// the console's films don't say. The game would get its pictures long after it asked, in memory it has used again since: so
// the set says what the console does. Cropping: we do it (Take); Media Foundation loses the other edge of films cropped left or above.
Bytes ForDecoder(Bits in, const Set& set, bool inShownOrder, uint8_t kind, uint32_t& heldBack)
{
    inShownOrder |= !FilmCodec_InStreamOrder();
    in.Go(set.more);
    size_t upTo = 0;                                             // the bit that says whether the limits follow
    uint32_t held = 0, room = 0;
    bool said = false;
    if (in.Take(1))
    {
        if (in.Take(1) && in.Take(8) == 255) in.Take(32);
        if (in.Take(1)) in.Take(1);
        if (in.Take(1))
        {
            in.Take(4);
            if (in.Take(1)) in.Take(24);
        }
        if (in.Take(1)) { in.Number(); in.Number(); }
        if (in.Take(1)) { in.Take(32); in.Take(32); in.Take(1); }
        bool buffers = false;
        for (int which = 0; which < 2; which++)
            if (in.Take(1))
            {
                buffers = true;
                const uint32_t count = in.Number() + 1;
                in.Take(8);
                for (uint32_t i = 0; i < count && in.Good(); i++) { in.Number(); in.Number(); in.Take(1); }
                in.Take(20);
            }
        if (buffers) in.Take(1);
        in.Take(1);
        upTo = in.At();
        said = in.Take(1);
        if (said)
        {
            in.Take(1);
            for (int i = 0; i < 4; i++) in.Number();
            held = in.Number();
            room = in.Number();
        }
        if (!in.Good() || held > 16 || room > 16) { said = false; upTo = room = 0; }       // (as if it said nothing)
    }
    heldBack = !inShownOrder ? 0 : said ? held : set.order == 2 ? 0 : std::min(kMostHeldBack, RoomOf(set));
    BitWriter w;
    in.Go(0);
    while (in.At() < set.crop) w.Put(in.Take(1), 1);
    w.Put(0, 1);
    w.Put(1, 1);
    if (upTo)
    {
        in.Go(set.more + 1);
        while (in.At() < upTo) w.Put(in.Take(1), 1);
    }
    else w.Put(0, 8);                                            // (nothing of the rest is said)
    w.Put(1, 1);
    w.Put(1, 1);
    w.Number(0); w.Number(0); w.Number(16); w.Number(16);
    w.Number(heldBack);
    w.Number(std::max({ heldBack, set.references, room, 1u }));
    Bytes to{ 0, 0, 0, 1, kind };
    w.End(to);
    return to;
}

// Calls part(kind, from, to) for each part of the stream, its start mark included
template <class Part>
void EachPart(const uint8_t* s, size_t size, Part part)
{
    size_t begin = size;
    for (size_t i = 0; i + 3 < size; i++)
        if (!s[i] && !s[i + 1] && s[i + 2] == 1)
        {
            const size_t mark = i && !s[i - 1] ? i - 1 : i;
            if (begin < size) part(s[begin + (s[begin + 2] ? 3 : 4)] & 0x1F, begin, mark);
            begin = mark;
            i += 2;
        }
    if (begin < size) part(s[begin + (s[begin + 2] ? 3 : 4)] & 0x1F, begin, size);
}
}

bool FindFilmFormat(const uint8_t* s, size_t size, FilmFormat& format)
{
    for (size_t i = 0; i + 4 < size; i++)
        if (!s[i] && !s[i + 1] && s[i + 2] == 1 && (s[i + 3] & 0x1F) == 7)
        {
            Set set;
            if (!ReadSet(Bits(s + i + 4, size - i - 4), set)) return false;
            format = set.format;
            return true;
        }
    return false;
}
static std::atomic<bool> s_wontOpen;                            // the system's decoder, for a film
bool SetForDecoder(const uint8_t* s, size_t size, bool inShownOrder, std::vector<uint8_t>& to, uint32_t& heldBack)
{
    Set set;
    const Bits bits(s + std::min<size_t>(size, 1), size ? size - 1 : 0);
    if (!ReadSet(bits, set)) return false;
    to = ForDecoder(bits, set, inShownOrder, s[0], heldBack);
    return true;
}
const char* WhyNoFilms()
{
    // (RECOMP_NO_FILMS: as on a system without a decoder, for tests)
    static const bool off = std::getenv("RECOMP_NO_FILMS") != nullptr;
    return off ? "Films are switched off (RECOMP_NO_FILMS). The picture stays black while one plays; the game goes on after it."
         : s_wontOpen ? "This system's decoder can't play this film. The picture stays black until it is over; the game goes on after it." : FilmCodec_WhyNone();
}
bool FilmFormatOf(const uint8_t* stream, size_t size, const FilmFormat& asked, FilmFormat& format)
{
    if (FindFilmFormat(stream, size, format)) return true;
    format = asked;
    return asked.width && asked.height;
}

struct FilmDecoder::Inside
{
    bool inShownOrder = true;
    FilmFormat format;
    std::unique_ptr<FilmCodec> codec;                            // null: none yet, or after a Flush
    Bytes set;                                                   // the stream's last parameter sets: a new codec needs them again
    std::map<uint32_t, Bytes> details;                           // (by their numbers)
    uint32_t heldBack = kMostHeldBack;

    void Take(const FilmPlanes& p, std::vector<FilmPicture>& out) const
    {
        const uint32_t wide = format.ShownWidth(), high = format.ShownHeight();
        FilmPicture picture{ format, p.number, Bytes((size_t)wide * high, 16), Bytes((size_t)wide * high / 2, 128) };
        // (some have cropped it already)
        const bool whole = p.width >= format.width && p.height >= format.height;
        const uint32_t left = whole ? 2 * format.left : 0, top = whole ? (format.halves ? 4 : 2) * format.top : 0;
        if (p.width <= left || p.height <= top) return;
        const uint32_t w = std::min(wide, p.width - left), h = std::min(high, p.height - top);
        for (uint32_t y = 0; y < h; y++) memcpy(&picture.brightness[(size_t)y * wide], p.y + (size_t)(y + top) * p.yRow + left, w);
        for (uint32_t y = 0; y < h / 2; y++)
        {
            uint8_t* to = &picture.colour[(size_t)y * wide];
            const size_t from = (size_t)(y + top / 2) * p.uvRow + left / 2 * p.uvStep;
            if (p.uvStep == 2 && p.v == p.u + 1) memcpy(to, p.u + from, w & ~1u);
            else
                for (uint32_t x = 0; x < w / 2; x++)
                {
                    to[2 * x] = p.u[from + x * p.uvStep];
                    to[2 * x + 1] = p.v[from + x * p.uvStep];
                }
        }
        out.push_back(std::move(picture));
    }
};

FilmDecoder::FilmDecoder(bool inShownOrder, const FilmFormat& asked) : m(std::make_unique<Inside>())
{
    m->inShownOrder = inShownOrder;
    m->format = asked;
}
FilmDecoder::~FilmDecoder() = default;
bool FilmDecoder::Decode(const uint8_t* s, size_t size, uint32_t number, std::vector<FilmPicture>& out)
{
    // A black picture for a piece, as large as the stream or the game says: a game may wait for one, and goes on then
    const auto black = [&] {
        FindFilmFormat(s, size, m->format);
        if (!m->format.width) return false;
        const size_t points = (size_t)m->format.ShownWidth() * m->format.ShownHeight();
        out.push_back({ m->format, number, Bytes(points, 16), Bytes(points / 2, 128) });       // (black, as television counts it)
        return true;
    };
    if (WhyNoFilms()) return black();
    Bytes piece;
    piece.reserve(size + 64);
    bool hasSet = false, readable = true, picture = false;
    std::vector<uint32_t> has;                                   // details
    EachPart(s, size, [&](int kind, size_t from, size_t to) {
        if (kind == 7)
        {
            const size_t head = from + (s[from + 2] ? 4 : 5);    // (behind the mark and the kind)
            const Bits bits(s + std::min(head, to), to - std::min(head, to));
            Set set;
            if (!ReadSet(bits, set)) { readable = false; return; }
            uint32_t heldBack = 0;
            const Bytes now = ForDecoder(bits, set, m->inShownOrder, s[head - 1], heldBack);
            // (a second one in the same piece is for no picture in it: its size is not this film's)
            if (!hasSet && (now != m->set || set.format.Differs(m->format)))
            {
                // (another film: what is held back is of the old one, and the decoder begins anew)
                Flush(out);
                m->set = now;
                m->details.clear();
                m->format = set.format;
                m->heldBack = heldBack;
            }
            hasSet = true;
            piece.insert(piece.end(), now.begin(), now.end());
            return;
        }
        if (kind == 8)
        {
            const size_t head = std::min(from + (s[from + 2] ? 4 : 5), to);
            const uint32_t which = Bits(s + head, to - head).Number();
            if (which < 256)
            {
                m->details[which].assign(s + from, s + to);
                has.push_back(which);
            }
        }
        // (the mark for a new picture: a piece is one anyway, and behind the sets, where Hyrule Warriors has it, Media Foundation
        // takes the sets for a picture of their own: the film's first one comes without its number then, and is lost)
        if (kind == 9) return;
        picture |= kind == 1 || kind == 5;
        piece.insert(piece.end(), s + from, s + to);
    });
    if (m->set.empty()) return black();                          // (nothing can be read before the first set, or of a kind we can't)
    if (piece.empty()) return false;
    if (!m->codec)
    {
        m->codec = FilmCodec_Open(m->format.width, m->format.height, m->heldBack);
        if (!m->codec)
        {
            s_wontOpen = true;
            return black();
        }
        if (!hasSet || std::any_of(m->details.begin(), m->details.end(), [&](const auto& one) { return std::find(has.begin(), has.end(), one.first) == has.end(); }))
        {
            Bytes all = m->set;
            for (const auto& [which, bytes] : m->details) all.insert(all.end(), bytes.begin(), bytes.end());
            all.insert(all.end(), piece.begin(), piece.end());
            piece = std::move(all);
        }
    }
    const bool fine = m->codec->Decode(piece.data(), piece.size(), number, picture, [&](const FilmPlanes& p) { m->Take(p, out); });
    if (m->codec->Broken()) m->codec.reset();                    // (the next piece gets a new one, which shows something from the next whole picture on)
    return fine && readable;
}
void FilmDecoder::Flush(std::vector<FilmPicture>& out)
{
    if (!m->codec) return;
    m->codec->Drain([&](const FilmPlanes& p) { m->Take(p, out); });
    m->codec.reset();
}
}

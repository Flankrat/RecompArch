// SPDX-License-Identifier: GPL-3.0-or-later
// Tests of the Wii U's films (runtime/cafe/cafe_film_decoder.h) with streams made on the spot: pictures whose points are
// stored as they are (H.264's I_PCM), pictures that repeat the one before, cropping, another size, damage. Decoded by the
// system's decoder: without one it only checks that films are black then, and says so.
// recomparch_film_test <film.264> <pictures.nv12>: a film (with a delimiter before each picture) against another decoder's pictures.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <random>

#include "../../runtime/cafe/cafe_film_decoder.h"
#include "../../runtime/platform/film_codec.h"

using namespace cafe;
using Bytes = std::vector<uint8_t>;

static int s_checks, s_failed;
#define CHECK(what) do { s_checks++; if (!(what)) { s_failed++; std::printf("%s:%d: %s\n", __FILE__, __LINE__, #what); } } while (0)

class Writer
{
public:
    void Put(uint32_t v, int count) { for (int i = count - 1; i >= 0; i--) Bit(v >> i & 1); }
    void Number(uint32_t v)
    {
        int bits = 0;
        while (((uint64_t)v + 1) >> (bits + 1)) bits++;
        Put(0, bits);
        Put(v + 1, bits + 1);
    }
    void Align() { while (m_used) Bit(0); }
    void Byte(uint8_t b) { m_bytes.push_back(b); }
    // as a part of a stream: a start mark, the kind, and a 3 wherever the content would look like a mark
    void End(Bytes& stream, uint8_t kind)
    {
        Bit(1);
        Align();
        stream.insert(stream.end(), { 0, 0, 0, 1, kind });
        int zeros = 0;
        for (const uint8_t b : m_bytes)
        {
            if (zeros >= 2 && b <= 3) { stream.push_back(3); zeros = 0; }
            stream.push_back(b);
            zeros = b ? 0 : zeros + 1;
        }
    }
private:
    void Bit(uint32_t v)
    {
        if (!m_used) m_bytes.push_back(0);
        m_bytes.back() |= (uint8_t)(v << (7 - m_used));
        m_used = (m_used + 1) % 8;
    }
    Bytes m_bytes;
    int m_used = 0;
};
static Bytes Load(const char* path)
{
    std::ifstream in(path, std::ios::binary);
    return Bytes(std::istreambuf_iterator<char>(in), {});
}
static void Compare(const char* film, const char* pictures)
{
    const Bytes stream = Load(film), wanted = Load(pictures);
    std::vector<size_t> begins;
    for (size_t i = 0; i + 5 < stream.size(); i++)
        if (!stream[i] && !stream[i + 1] && !stream[i + 2] && stream[i + 3] == 1 && (stream[i + 4] & 0x1F) == 9) begins.push_back(i);
    begins.push_back(stream.size());
    for (const bool shown : { true, false })
    {
        FilmDecoder decoder(shown, {});
        std::vector<FilmPicture> got;
        size_t late = 0;
        const auto start = std::chrono::steady_clock::now();
        bool fine = true;
        for (size_t n = 0; n + 1 < begins.size(); n++)
        {
            fine &= decoder.Decode(&stream[begins[n]], begins[n + 1] - begins[n], (uint32_t)n, got);
            late = std::max(late, n + 1 - std::min(got.size(), n + 1));
        }
        decoder.Flush(got);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        CHECK(fine);
        CHECK(got.size() == begins.size() - 1);
        CHECK(late <= (shown || !FilmCodec_InStreamOrder() ? 5u : 0u));
        size_t at = 0, wrong = 0, most = 0, disorder = 0, last = 0;
        for (const FilmPicture& p : got) disorder += &p != &got[0] && p.number < last, last = p.number;
        if (shown)
            for (const FilmPicture& p : got)
                for (const Bytes* part : { &p.brightness, &p.colour })
                {
                    if (at + part->size() > wanted.size()) { wrong += part->size(); break; }
                    for (size_t i = 0; i < part->size(); i++)
                        if (const int off = std::abs((*part)[i] - wanted[at + i])) { wrong++; most = std::max(most, (size_t)off); }
                    at += part->size();
                }
        if (shown) CHECK(at == wanted.size() && wrong == 0);
        std::printf("%s, %s: %zu pictures of %zu, at most %zu late, %zu points wrong (by up to %zu), %zu out of the stream's order, %.2f ms each\n", film,
                    shown ? "in shown order" : "each at once", got.size(), begins.size() - 1, late, wrong, most, disorder, ms / (double)std::max<size_t>(got.size(), 1));
    }
}
struct Film { uint32_t across, down, cropRight, cropBottom, cropLeft = 0, cropTop = 0; };
static void Begin(Bytes& stream, const Film& film)
{
    Writer w;
    w.Put(66, 8); w.Put(0xC0, 8); w.Put(30, 8);
    w.Number(0);                     // its own number
    w.Number(0);                     // picture numbers have 4 bits
    w.Number(2);                     // shown in the order of the stream
    w.Number(1);                     // one picture to look back to
    w.Put(0, 1);
    w.Number(film.across - 1);
    w.Number(film.down - 1);
    w.Put(1, 1); w.Put(1, 1);
    const bool cropped = film.cropRight || film.cropBottom || film.cropLeft || film.cropTop;
    w.Put(cropped, 1);
    if (cropped) { w.Number(film.cropLeft); w.Number(film.cropRight); w.Number(film.cropTop); w.Number(film.cropBottom); }
    w.Put(0, 1);
    w.End(stream, 0x67);
    Writer p;
    p.Number(0); p.Number(0);
    p.Put(0, 1); p.Put(0, 1);
    p.Number(0); p.Number(0); p.Number(0);
    p.Put(0, 1); p.Put(0, 2);
    p.Number(0); p.Number(0); p.Number(0);
    p.Put(1, 1); p.Put(0, 1); p.Put(0, 1);
    p.End(stream, 0x68);
}
struct Picture { Bytes brightness, colour; };           // as it is stored; colour: u, v, u, v
static Picture MakeUp(const Film& film, std::mt19937& random)
{
    Picture p;
    p.brightness.resize((size_t)film.across * film.down * 256);
    p.colour.resize(p.brightness.size() / 2);
    // (many zeros, so that marks have to be kept out of it; 0 itself is allowed in I_PCM)
    for (Bytes* b : { &p.brightness, &p.colour })
        for (uint8_t& v : *b) v = random() % 3 ? (uint8_t)random() : 0;
    return p;
}
static void Whole(Bytes& stream, const Film& film, const Picture& picture, uint32_t which)
{
    Writer w;
    w.Number(0); w.Number(7); w.Number(0);
    w.Put(0, 4);
    w.Number(which & 1);
    w.Put(0, 2);
    w.Number(0);
    w.Number(1);                     // edges stay as they are
    const uint32_t width = film.across * 16;
    for (uint32_t block = 0; block < film.across * film.down; block++)
    {
        const uint32_t x = block % film.across, y = block / film.across;
        w.Number(25);
        w.Align();
        for (uint32_t row = 0; row < 16; row++)
            for (uint32_t c = 0; c < 16; c++) w.Byte(picture.brightness[(y * 16 + row) * width + x * 16 + c]);
        for (uint32_t part = 0; part < 2; part++)
            for (uint32_t row = 0; row < 8; row++)
                for (uint32_t c = 0; c < 8; c++) w.Byte(picture.colour[(y * 8 + row) * width + x * 16 + c * 2 + part]);
    }
    w.End(stream, 0x65);
}
static void Same(Bytes& stream, const Film& film, uint32_t number)        // as the one before
{
    Writer w;
    w.Number(0); w.Number(5); w.Number(0);
    w.Put(number, 4);
    w.Put(0, 1);
    w.Put(0, 1);
    w.Put(0, 1);
    w.Number(0);
    w.Number(1);
    w.Number(film.across * film.down);
    w.End(stream, 0x41);
}
static bool Equal(const FilmPicture& got, const Film& film, const Picture& wanted)
{
    const uint32_t width = film.across * 16, w = width - 2 * (film.cropLeft + film.cropRight), h = film.down * 16 - 2 * (film.cropTop + film.cropBottom);
    if (got.format.ShownWidth() != w || got.format.ShownHeight() != h || got.brightness.size() != (size_t)w * h || got.colour.size() != (size_t)w * h / 2) return false;
    for (uint32_t y = 0; y < h; y++)
        if (!std::equal(&got.brightness[(size_t)y * w], &got.brightness[(size_t)y * w] + w, &wanted.brightness[(size_t)(y + 2 * film.cropTop) * width + 2 * film.cropLeft])) return false;
    for (uint32_t y = 0; y < h / 2; y++)
        if (!std::equal(&got.colour[(size_t)y * w], &got.colour[(size_t)y * w] + w, &wanted.colour[(size_t)(y + film.cropTop) * width + 2 * film.cropLeft])) return false;
    return true;
}

// The sets as the system's decoder gets them
struct Said { uint32_t level, across, down, order, references; int more; uint32_t held, room; };         // more: 0 nothing about showing it, 1 all but the limits, 2 those too
static Bytes SetOf(const Said& said, bool lists)
{
    Writer w;
    w.Put(lists ? 100 : 77, 8); w.Put(0, 8); w.Put(said.level, 8);
    w.Number(0);
    if (lists)
    {
        w.Number(1); w.Number(0); w.Number(0);
        w.Put(0, 1); w.Put(1, 1);
        for (int list = 0; list < 8; list++)
        {
            w.Put(list % 2, 1);
            // (steps of +1: se(v) 1; the last list ends early with a step to 0: 8 - 8 = se(v) -8, written 16)
            if (list == 7) w.Number(16);
            else if (list % 2) for (int i = 0; i < 16; i++) w.Number(1);
        }
    }
    w.Number(0);
    w.Number(said.order);
    if (said.order == 0) w.Number(2);
    if (said.order == 1) { w.Put(0, 1); w.Number(3); w.Number(4); w.Number(2); w.Number(5); w.Number(6); }
    w.Number(said.references);
    w.Put(0, 1);
    w.Number(said.across - 1); w.Number(said.down - 1);
    w.Put(1, 1); w.Put(1, 1);
    w.Put(1, 1); w.Number(1); w.Number(2); w.Number(3); w.Number(1);
    w.Put(said.more != 0, 1);
    if (said.more)
    {
        w.Put(1, 1); w.Put(255, 8); w.Put(40, 16); w.Put(33, 16);
        w.Put(1, 1); w.Put(0, 1);
        w.Put(1, 1); w.Put(5, 3); w.Put(1, 1); w.Put(1, 1); w.Put(0x010101, 24);
        w.Put(1, 1); w.Number(1); w.Number(2);
        w.Put(1, 1); w.Put(1001, 32); w.Put(60000, 32); w.Put(1, 1);
        w.Put(1, 1); w.Number(1); w.Put(0x21, 8); w.Number(900); w.Number(70); w.Put(0, 1); w.Number(1800); w.Number(140); w.Put(1, 1); w.Put(0x5A5A5, 20);
        w.Put(0, 1);
        w.Put(1, 1);
        w.Put(1, 1);
        w.Put(said.more == 2, 1);
        if (said.more == 2) { w.Put(1, 1); w.Number(2); w.Number(1); w.Number(10); w.Number(11); w.Number(said.held); w.Number(said.room); }
    }
    Bytes stream;
    w.End(stream, 0x67);
    return Bytes(stream.begin() + 4, stream.end());
}
static void Sets()
{
    const bool atOnce = FilmCodec_InStreamOrder();
    const struct { Said said; uint32_t shown, once, room; } kSets[] = {
        { { 40, 80, 45, 0, 3, 0, 0, 0 }, 5, 0, 5 },           // 1280 x 720: nothing is said, what the console holds back
        { { 40, 80, 45, 0, 3, 1, 0, 0 }, 5, 0, 5 },
        { { 40, 80, 45, 1, 3, 2, 2, 4 }, 2, 0, 4 },           // it says 2
        { { 31, 80, 45, 0, 5, 2, 0, 1 }, 0, 0, 5 },           // (room for those it looks back to)
        { { 40, 80, 45, 2, 1, 0, 0, 0 }, 0, 0, 1 },           // shown as they come
        { { 40, 120, 68, 0, 1, 0, 0, 0 }, 4, 0, 4 },          // 1920 x 1088 of level 4: a decoder has room for 4
        { { 40, 80, 45, 0, 3, 2, 2, 4000000000u }, 5, 0, 5 }, // nonsense
    };
    for (const auto& one : kSets)
        for (const bool lists : { false, true })
            for (const bool shown : { true, false })
            {
                const Bytes set = SetOf(one.said, lists);
                Bytes stream{ 0, 0, 1 }, made;
                stream.insert(stream.end(), set.begin(), set.end());
                FilmFormat format, plain;
                CHECK(FindFilmFormat(stream.data(), stream.size(), format));
                CHECK(format.width == one.said.across * 16 && format.height == one.said.down * 16 && format.left == 1 && format.right == 2 && format.top == 3 && format.bottom == 1);
                uint32_t held = 99;
                CHECK(SetForDecoder(set.data(), set.size(), shown, made, held));
                const uint32_t wanted = shown || !atOnce ? one.shown : one.once;
                CHECK(held == wanted);
                CHECK(FindFilmFormat(made.data(), made.size(), plain) && plain.width == format.width && plain.height == format.height && !plain.cropped);
                // made again from what was made: it says the same now, so nothing changes any more
                Bytes again;
                uint32_t heldAgain = 99;
                CHECK(SetForDecoder(made.data() + 4, made.size() - 4, true, again, heldAgain) && heldAgain == held && again == made);
                // what was said of the rest is still in it: as many bits longer as those take
                Said nothing = one.said;
                nothing.more = 0;
                Bytes shorter;
                const Bytes bare = SetOf(nothing, lists);
                CHECK(SetForDecoder(bare.data(), bare.size(), shown, shorter, heldAgain));
                CHECK((made.size() > shorter.size() + 20) == (one.said.more && one.said.room <= 16));
            }
    // numbers no film has: refused, not counted to
    Said wild{ 40, 80, 45, 0, 0x7FFFFFFF, 0, 0, 0 };
    const Bytes set = SetOf(wild, false);
    Bytes made;
    uint32_t held;
    CHECK(!SetForDecoder(set.data(), set.size(), true, made, held));
    CHECK(!SetForDecoder(set.data(), 0, true, made, held));
}

int main(int argc, char** argv)
{
    std::mt19937 random(1);
    if (const char* why = WhyNoFilms())
    {
        std::printf("NO DECODER HERE, only black films checked: %s\n", why);
        FilmDecoder decoder(true, {});
        std::vector<FilmPicture> got;
        Bytes stream;
        Begin(stream, Film{ 8, 5, 0, 4 });
        CHECK(decoder.Decode(stream.data(), stream.size(), 3, got));
        CHECK(got.size() == 1 && got[0].number == 3 && got[0].brightness == Bytes(128 * 72, 16) && got[0].colour == Bytes(128 * 36, 128));
        std::printf("%d checks, %d failed\n", s_checks, s_failed);
        return s_failed != 0;
    }
    if (argc == 3)
    {
        Compare(argv[1], argv[2]);
        std::printf("%d checks, %d failed\n", s_checks, s_failed);
        return s_failed != 0;
    }
    for (const Film film : { Film{ 4, 3, 0, 0 }, Film{ 8, 5, 0, 4 }, Film{ 28, 20, 8, 4 }, Film{ 20, 14, 1, 2, 3, 3 }, Film{ 12, 9, 0, 0, 5, 1 } })
        for (const bool shown : { false, true })
        {
            FilmDecoder decoder(shown, {});
            std::vector<FilmPicture> got;
            Bytes stream;
            Begin(stream, film);
            FilmFormat format;
            CHECK(FindFilmFormat(stream.data(), stream.size(), format));
            CHECK(format.width == film.across * 16 && format.height == film.down * 16 && !format.halves);
            CHECK(format.right == film.cropRight && format.bottom == film.cropBottom && format.left == film.cropLeft && format.top == film.cropTop);
            std::vector<Picture> wanted;
            for (uint32_t n = 0; n < 9; n++)
            {
                if (n % 3) { Same(stream, film, n % 3); wanted.push_back(wanted.back()); }
                else
                {
                    if (n) Begin(stream, film);
                    wanted.push_back(MakeUp(film, random));
                    Whole(stream, film, wanted.back(), n);
                }
                CHECK(decoder.Decode(stream.data(), stream.size(), 100 + n, got));
                if (!shown) CHECK(got.size() == n + 1);
                stream.clear();
            }
            decoder.Flush(got);
            CHECK(got.size() == wanted.size());
            for (size_t n = 0; n < std::min(got.size(), wanted.size()); n++) CHECK(got[n].number == 100 + n && Equal(got[n], film, wanted[n]));
            // another film, of another size, with the same decoder
            got.clear();
            const Film other{ film.across + 1, film.down + 2, 0, 0 };
            Begin(stream, other);
            const Picture picture = MakeUp(other, random);
            Whole(stream, other, picture, 0);
            CHECK(decoder.Decode(stream.data(), stream.size(), 7, got));
            decoder.Flush(got);
            CHECK(got.size() == 1 && Equal(got[0], other, picture));
        }
    Sets();
    // The film's sets, when they are not sent again: after a flush, with a picture that has none or only the first; and the same
    // sets before a picture that builds on the one before, which is no new film
    for (const int again : { 0, 1, 2 })
    {
        const Film film{ 8, 6, 1, 0, 1, 0 };
        FilmDecoder decoder(true, {});
        std::vector<FilmPicture> got;
        Bytes stream, sets, first;
        Begin(sets, film);
        for (size_t i = 5; i + 4 < sets.size() && first.empty(); i++)
            if (!sets[i] && !sets[i + 1] && !sets[i + 2] && sets[i + 3] == 1) first.assign(sets.begin(), sets.begin() + (ptrdiff_t)i);
        const Picture one = MakeUp(film, random), two = MakeUp(film, random);
        stream = sets;
        Whole(stream, film, one, 0);
        CHECK(decoder.Decode(stream.data(), stream.size(), 1, got));
        stream = again == 2 ? sets : Bytes();
        Same(stream, film, 1);
        CHECK(decoder.Decode(stream.data(), stream.size(), 2, got));
        decoder.Flush(got);
        stream = again == 1 ? first : Bytes();
        Whole(stream, film, two, 1);
        CHECK(decoder.Decode(stream.data(), stream.size(), 3, got));
        decoder.Flush(got);
        CHECK(got.size() == 3);
        for (size_t n = 0; n < std::min<size_t>(got.size(), 3); n++) CHECK(got[n].number == n + 1 && Equal(got[n], film, n < 2 ? one : two));
    }
    // The mark for a new picture (a delimiter) behind the film's sets, as in Hyrule Warriors, or before them, and notes (SEI) behind it
    for (const bool shown : { true, false })
        for (const bool behind : { true, false })
        {
            const Film film{ 8, 6, 0, 0 };
            FilmDecoder decoder(shown, {});
            std::vector<FilmPicture> got;
            const Picture picture = MakeUp(film, random);
            const auto mark = [](Bytes& stream) { stream.insert(stream.end(), { 0, 0, 1, 9, 0x10, 0, 0, 1, 6, 5, 4, 1, 2, 3, 4, 0x80 }); };
            Bytes stream;
            if (!behind) mark(stream);
            Begin(stream, film);
            if (behind) mark(stream);
            Whole(stream, film, picture, 0);
            CHECK(decoder.Decode(stream.data(), stream.size(), 1, got));
            for (uint32_t n = 1; n < 4; n++)
            {
                stream.clear();
                mark(stream);
                Same(stream, film, n);
                CHECK(decoder.Decode(stream.data(), stream.size(), n + 1, got));
            }
            decoder.Flush(got);
            CHECK(got.size() == 4);
            for (size_t n = 0; n < got.size(); n++) CHECK(got[n].number == n + 1 && Equal(got[n], film, picture));
        }
    // damage: anything but a crash; and nothing at all without a beginning
    {
        const Film film{ 6, 4, 0, 0 };
        FilmDecoder decoder(false, {});
        std::vector<FilmPicture> got;
        Bytes stream;
        const Picture picture = MakeUp(film, random);
        Whole(stream, film, picture, 0);
        CHECK(!decoder.Decode(stream.data(), stream.size(), 0, got) && got.empty());
        for (int round = 0; round < 300; round++)
        {
            stream.clear();
            Begin(stream, film);
            Whole(stream, film, picture, 0);
            Same(stream, film, 1);
            for (int hits = 1 + (int)(random() % 8); hits; hits--) stream[random() % (round % 2 ? 60 : stream.size())] = (uint8_t)random();
            stream.resize(stream.size() - random() % 40);
            decoder.Decode(stream.data(), stream.size(), round, got);
            if (got.size() > 40) got.clear();
        }
        decoder.Flush(got);
    }
    std::printf("%d checks, %d failed\n", s_checks, s_failed);
    return s_failed != 0;
}

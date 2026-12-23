// SPDX-License-Identifier: GPL-3.0-or-later
// Packed disc images: CSO and ZSO (an ISO in blocks, each packed on its own) and CHD (MAME's format,
// unpacked by libchdr).
#include "disc_parts.h"

#include "libchdr_api.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace discs {
namespace {

uint32_t Le32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

// ---- CSO, CSO version 2 and ZSO. A header of 24 bytes, then one 32-bit entry for each block and one for the end:
// where the block starts (shifted right by `shift`), and in the top bit how it's stored.
class Cso final : public Bytes
{
public:
    Cso(std::shared_ptr<Bytes> file, const std::string& name) : m_file(std::move(file))
    {
        const Error damaged(name + " is a kind of CSO or ZSO this program does not know, or it is damaged.");
        uint8_t head[24];
        if (m_file->size() < sizeof head) throw damaged;
        if (!m_file->read(0, sizeof head, head)) throw damaged;
        m_size = Le32(head + 8) | (uint64_t)Le32(head + 12) << 32;
        m_block = Le32(head + 16);
        const uint8_t version = head[20];
        m_shift = head[21];
        const bool zso = head[0] == 'Z';
        m_kind = zso ? Kind::Zso : version == 2 ? Kind::Cso2 : Kind::Cso1;
        if (version > (zso ? 1 : 2) || m_block < kUser || m_block > 1 << 20 || m_shift > 11 || !m_size || m_size % kUser || m_size > kMaxBytes)
            throw damaged;
        m_blocks = (m_size + m_block - 1) / m_block;
        if (sizeof head + 4 * (m_blocks + 1) > m_file->size()) throw damaged;
        m_plain.resize(m_block);
    }

    uint64_t size() const override { return m_size; }

    bool read(uint64_t at, size_t n, uint8_t* out) override
    {
        if (at > m_size || n > m_size - at) return false;
        while (n)
        {
            const uint64_t block = at / m_block;
            const size_t skip = (size_t)(at % m_block), part = std::min<size_t>(n, m_block - skip);
            if (!Unpack(block)) return false;
            memcpy(out, m_plain.data() + skip, part);
            at += part, out += part, n -= part;
        }
        return true;
    }

private:
    enum class Kind { Cso1, Cso2, Zso };
    static constexpr uint64_t kNone = ~0ull, kPage = 1024;

    // The table is read as it's needed, a page at a time: an 8 GB image's has 16 MB
    bool Entry(uint64_t n, uint32_t& out)
    {
        if (m_page_at == kNone || n < m_page_at || n - m_page_at >= m_page.size() / 4)
        {
            const uint64_t first = n / kPage * kPage;
            m_page.resize((size_t)std::min<uint64_t>(kPage, m_blocks + 1 - first) * 4);
            m_page_at = first;
            if (!m_file->read(24 + first * 4, m_page.size(), m_page.data()))
            {
                m_page_at = kNone;
                return false;
            }
        }
        out = Le32(m_page.data() + (n - m_page_at) * 4);
        return true;
    }

    bool Unpack(uint64_t block)
    {
        if (m_have == block) return true;
        m_have = kNone;
        uint32_t here, next;
        if (!Entry(block, here) || !Entry(block + 1, next)) return false;
        const uint64_t at = (uint64_t)(here & 0x7FFFFFFF) << m_shift, end = (uint64_t)(next & 0x7FFFFFFF) << m_shift;
        const size_t want = (size_t)std::min<uint64_t>(m_block, m_size - block * m_block);
        // (a block is never much longer than unpacked; the shift pads it)
        if (end <= at || end - at > m_block * 2ull + (1ull << m_shift)) return false;
        const size_t length = (size_t)(end - at);
        const bool top = here >> 31;
        const bool stored = m_kind == Kind::Cso2 ? length >= m_block : top;
        if (stored)
        {
            if (length < want || !m_file->read(at, want, m_plain.data())) return false;
        }
        else
        {
            m_packed.resize(length);
            if (!m_file->read(at, length, m_packed.data())) return false;
            const bool lz4 = m_kind == Kind::Zso || (m_kind == Kind::Cso2 && top);
            const size_t got = lz4 ? Lz4Block(m_packed.data(), length, m_plain.data(), want)
                                   : discs_inflate(m_plain.data(), m_block, m_packed.data(), length);
            if (got < want) return false;
        }
        m_have = block;
        return true;
    }

    std::shared_ptr<Bytes> m_file;
    Kind m_kind = Kind::Cso1;
    uint64_t m_size = 0, m_blocks = 0, m_have = kNone, m_page_at = kNone;
    uint32_t m_block = 0, m_shift = 0;
    std::vector<uint8_t> m_page, m_packed, m_plain;
};

// ---- CHD: its unpacked side as bytes; libchdr reads the file through ours
uint64_t FileSize(void* f) { return ((Bytes*)f)->size(); }

class Chd final : public Bytes
{
public:
    Chd(std::shared_ptr<Bytes> file, const std::string& name) : m_in{ std::move(file), 0 }
    {
        static const core_file_callbacks calls = {
            [](void* p) { return FileSize(((Input*)p)->file.get()); },
            [](void* out, size_t size, size_t count, void* p) -> size_t
            {
                Input& in = *(Input*)p;
                const uint64_t end = in.file->size();
                if (!size || in.at >= end) return 0;
                // (as fread: as many whole items as there are)
                count = (size_t)std::min<uint64_t>(count, (end - in.at) / size);
                if (!count || !in.file->read(in.at, size * count, (uint8_t*)out)) return 0;
                in.at += size * count;
                return count;
            },
            [](void*) { return 0; },   // (the file is ours: libchdr closes it at different times)
            [](void* p, int64_t to, int whence)
            {
                Input& in = *(Input*)p;
                const int64_t from = whence == SEEK_SET ? 0 : whence == SEEK_CUR ? (int64_t)in.at : (int64_t)in.file->size();
                if (to < 0 ? to < -from : to > INT64_MAX - from) return -1;
                in.at = (uint64_t)(from + to);
                return 0;
            } };
        // the header alone first: its sizes decide how much memory opening takes
        chd_header h{};
        chd_error e = chd_read_header_core_file_callbacks(&calls, &m_in, &h);
        if (e == CHDERR_NONE && (!h.hunkbytes || h.hunkbytes > 1 << 20 || h.totalhunks > 1 << 23 || !h.logicalbytes || h.logicalbytes > kMaxBytes ||
                                 h.logicalbytes > (uint64_t)h.hunkbytes * h.totalhunks))
            e = CHDERR_INVALID_DATA;
        m_in.at = 0;
        if (e == CHDERR_NONE) e = chd_open_core_file_callbacks(&calls, &m_in, CHD_OPEN_READ, nullptr, &m_chd);
        if (e == CHDERR_REQUIRES_PARENT) throw Error(name + " holds only the differences to another CHD; only complete ones can be read.");
        if (e != CHDERR_NONE) throw Error(name + " is a damaged CHD or a kind this program does not know (" + chd_error_string(e) + ").");
        m_size = h.logicalbytes;
        m_hunk_bytes = h.hunkbytes;
        m_hunk.resize(m_hunk_bytes);
    }
    ~Chd() override { if (m_chd) chd_close(m_chd); }
    Chd(const Chd&) = delete;
    Chd& operator=(const Chd&) = delete;

    uint64_t size() const override { return m_size; }
    uint32_t unit() const { return chd_get_header(m_chd)->unitbytes; }

    bool read(uint64_t at, size_t n, uint8_t* out) override
    {
        if (at > m_size || n > m_size - at) return false;
        while (n)
        {
            const uint64_t hunk = at / m_hunk_bytes;
            const size_t skip = (size_t)(at % m_hunk_bytes), part = std::min<size_t>(n, m_hunk_bytes - skip);
            if (m_have != hunk)
            {
                m_have = ~0ull;
                if (chd_read(m_chd, (uint32_t)hunk, m_hunk.data()) != CHDERR_NONE) return false;
                m_have = hunk;
            }
            memcpy(out, m_hunk.data() + skip, part);
            at += part, out += part, n -= part;
        }
        return true;
    }

    bool Text(uint32_t tag, uint32_t index, std::string& out)
    {
        char text[512];
        uint32_t length = 0;
        if (chd_get_metadata(m_chd, tag, index, text, sizeof text, &length, nullptr, nullptr) != CHDERR_NONE) return false;
        length = std::min<uint32_t>(length, sizeof text);
        out.assign(text, strnlen(text, length));
        return true;
    }

private:
    struct Input { std::shared_ptr<Bytes> file; uint64_t at; };
    Input m_in;
    chd_file* m_chd = nullptr;
    uint64_t m_size = 0, m_have = ~0ull;
    uint32_t m_hunk_bytes = 0;
    std::vector<uint8_t> m_hunk;
};

// "TRACK:1 TYPE:MODE1_RAW ...": the word behind a key, or ""
std::string Value(const std::string& text, const std::string& key)
{
    const std::string all = " " + text + " ";
    const size_t at = all.find(" " + key + ":");
    if (at == std::string::npos) return {};
    const size_t from = at + key.size() + 2;
    return all.substr(from, all.find(' ', from) - from);
}

struct ChdKind { const char* name; const char* other; DiscTrackKind kind; uint32_t size; };
constexpr ChdKind kChdKinds[] = {
    { "MODE1", "MODE1/2048", DiscTrackKind::Mode1, kUser },        { "MODE1_RAW", "MODE1/2352", DiscTrackKind::Mode1, kRaw },
    { "MODE2", "MODE2/2336", DiscTrackKind::Mode2, kMode2 },       { "MODE2_FORM1", "MODE2/2048", DiscTrackKind::Mode2, kUser },
    { "MODE2_FORM_MIX", "", DiscTrackKind::Mode2, kMode2 },        { "MODE2_RAW", "MODE2/2352", DiscTrackKind::Mode2, kRaw },
    { "AUDIO", "", DiscTrackKind::Audio, kRaw } };

}   // namespace

std::shared_ptr<Bytes> OpenCso(std::shared_ptr<Bytes> file, const std::string& name) { return std::make_shared<Cso>(std::move(file), name); }

// A CD or GD-ROM in a CHD: frames of 2352 + 96 bytes, one track behind the other, each padded to a multiple of
// four frames; the list of tracks is in its metadata. A DVD or UMD: 2048-byte sectors.
Layout OpenChd(std::shared_ptr<Bytes> file, const std::string& name)
{
    constexpr uint32_t kFrame = kRaw + 96;
    const auto chd = std::make_shared<Chd>(std::move(file), name);
    std::string text;
    uint32_t tag = 0;
    for (const uint32_t t : { CDROM_TRACK_METADATA2_TAG, CDROM_TRACK_METADATA_TAG, GDROM_TRACK_METADATA_TAG, GDROM_OLD_METADATA_TAG })
        if (!tag && chd->Text(t, 0, text)) tag = t;
    if (!tag)
    {
        const bool dvd = chd->Text(DVD_METADATA_TAG, 0, text);
        if ((dvd || chd->unit() == kUser) && chd->size() % kUser == 0) return OnePlainTrack(chd, dvd ? DiscMedium::Dvd : DiscMedium::Data);
        throw Error(name + " is a CHD, but not of a CD, GD-ROM or DVD.");
    }
    const Error damaged(name + " is a CHD whose list of tracks is damaged.");
    const bool gd = tag == GDROM_TRACK_METADATA_TAG || tag == GDROM_OLD_METADATA_TAG;
    Layout out;
    out.medium = gd ? DiscMedium::GdRom : DiscMedium::Cd;
    uint64_t at = 0, frame = 0;   // on the disc, in the CHD
    for (uint32_t k = 0; chd->Text(tag, k, text); k++)
    {
        uint32_t number = 0, frames = 0, pregap = 0, postgap = 0, pad = 0;
        const std::string type = Value(text, "TYPE"), sub = Value(text, "SUBTYPE"), gap = Value(text, "PGTYPE");
        const ChdKind* kind = nullptr;
        for (const ChdKind& c : kChdKinds)
            if (type == c.name || (!type.empty() && type == c.other)) kind = &c;
        if (k >= 99 || !kind || !Number(Value(text, "TRACK"), number) || number != k + 1 || !Number(Value(text, "FRAMES"), frames)) throw damaged;
        for (const auto& [key, to] : { std::pair("PREGAP", &pregap), std::pair("POSTGAP", &postgap), std::pair("PAD", &pad) })
            if (const std::string v = Value(text, key); !v.empty() && !Number(v, *to)) throw damaged;
        // the gap before a track is among its frames when its type starts with V, else only described
        const bool stored = !gap.empty() && gap[0] == 'V';
        const uint32_t lead = stored ? pregap : 0;
        // (a GD-ROM's padding up to the next track's place counts as frames, but it is nothing from the disc)
        if (pad > frames || frames - pad <= lead) throw damaged;
        const uint32_t count = frames - pad;
        Extent e;
        e.size = kind->size;
        e.stride = kFrame;
        e.audio = kind->kind == DiscTrackKind::Audio;
        auto described = [&](uint32_t n)
        {
            if (!n) return;
            Extent g = e;
            g.first = at;
            g.count = n;
            g.bytes = nullptr;
            out.extents.push_back(g);
            at += n;
        };
        if (!stored) described(pregap);
        if (frame + frames > chd->size() / kFrame) throw damaged;
        e.first = at;
        e.count = count;
        e.bytes = chd;
        e.offset = frame * kFrame;
        e.swap = e.audio && tag != GDROM_OLD_METADATA_TAG;   // (music is kept big-endian, except in the oldest GD-ROM ones)
        e.sub = sub == "RW" || sub == "RW_RAW";
        out.extents.push_back(e);
        DiscTrack t;
        t.number = (int)number;
        t.kind = kind->kind;
        t.control = ControlOf(t.kind);
        t.whole = kind->size == kRaw;
        t.start = at + lead;
        t.pregap = pregap;
        t.sectors = count - lead;
        t.session = gd && t.start >= kHighDensity ? 2 : 1;
        out.tracks.push_back(t);
        at += frames;
        described(postgap);
        frame += (frames + 3) / 4 * 4;
    }
    return out;
}

size_t Lz4Block(const uint8_t* in, size_t n, uint8_t* out, size_t room)
{
    size_t i = 0, o = 0;
    // a length that goes on in further bytes while they are 255
    auto more = [&](size_t length) -> size_t
    {
        for (;;)
        {
            if (i >= n) return ~(size_t)0;
            const uint8_t b = in[i++];
            length += b;
            if (b != 255) return length;
        }
    };
    while (i < n)
    {
        const uint8_t token = in[i++];
        size_t literals = token >> 4;
        if (literals == 15 && (literals = more(15)) == ~(size_t)0) return 0;
        const size_t copy = std::min(literals, room - o);
        if (copy > n - i) return 0;
        memcpy(out + o, in + i, copy);
        o += copy, i += copy;
        if (o == room) return o;   // (what follows is padding)
        if (i >= n) return o;      // the last sequence has no match
        if (n - i < 2) return 0;
        const size_t back = in[i] | in[i + 1] << 8;
        i += 2;
        if (!back || back > o) return 0;
        size_t match = token & 15;
        if (match == 15 && (match = more(15)) == ~(size_t)0) return 0;
        for (match = std::min(match + 4, room - o); match; match--, o++) out[o] = out[o - back];   // (byte by byte: it may repeat itself)
        if (o == room) return o;
    }
    return o;
}

}   // namespace discs

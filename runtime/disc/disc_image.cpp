// SPDX-License-Identifier: GPL-3.0-or-later
// Disc images: the sectors of an opened one, whatever kind of file it came from (disc_image.h).
#include "disc_parts.h"

#include "platform/utf8_path.h"

#include <algorithm>
#include <array>
#include <cstring>

using namespace discs;

namespace
{
constexpr uint8_t kSync[12] = { 0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0 };

class Image final : public DiscSource
{
public:
    Image(Layout layout, const std::filesystem::path& opened) : m_layout(std::move(layout))
    {
        m_layout.files.insert(m_layout.files.begin(), opened);
        for (const Extent& e : m_layout.extents) m_sectors = std::max(m_sectors, e.first + e.count);
        for (const DiscTrack& t : m_layout.tracks)
        {
            if (m_sessions.empty() || m_sessions.back().number != t.session)
                m_sessions.push_back({ t.session, t.number, t.number, 0 });
            m_sessions.back().last_track = t.number;
            m_sessions.back().lead_out = t.start + t.sectors;
        }
        FindSubLayout();
    }

    DiscMedium medium() const override { return m_layout.medium; }
    const std::vector<DiscTrack>& tracks() const override { return m_layout.tracks; }
    const std::vector<DiscSession>& sessions() const override { return m_sessions; }
    uint64_t sectors() const override { return m_sectors; }
    std::vector<std::filesystem::path> files() const override { return m_layout.files; }

    bool read_raw(uint64_t sector, uint8_t out[2352]) override
    {
        const Extent* e = Find(sector);
        if (e && e->size == kRaw && Stored(*e, sector, 0, kRaw, out)) return true;
        memset(out, 0, kRaw);
        return false;
    }

    bool read_data(uint64_t sector, uint32_t count, void* out) override
    {
        uint8_t* to = (uint8_t*)out;
        for (uint32_t left = count; left;)
        {
            const Extent* e = Find(sector);
            uint32_t n = 1;
            bool good = e && !e->audio;
            if (good && e->size == kUser && (e->stride == kUser || !e->bytes))
            {
                // sectors that lie one behind the other: in one go
                n = (uint32_t)std::min<uint64_t>(left, e->first + e->count - sector);
                good = Stored(*e, sector, 0, (size_t)n * kUser, to);
            }
            else if (good)
            {
                good = User(*e, sector, to);
            }
            if (!good)
            {
                memset(out, 0, (size_t)count * kUser);
                return false;
            }
            sector += n;
            to += (size_t)n * kUser;
            left -= n;
        }
        return true;
    }

    bool subheader(uint64_t sector, uint8_t out[8]) override
    {
        const Extent* e = Find(sector);
        uint8_t head[24];
        if (e && !e->audio && e->size == kMode2 && Stored(*e, sector, 0, 8, out)) return true;
        if (e && !e->audio && e->size == kRaw && Stored(*e, sector, 0, 24, head) && head[15] == 2)
        {
            memcpy(out, head + 16, 8);
            return true;
        }
        memset(out, 0, 8);
        return false;
    }

    bool read_mode2(uint64_t sector, uint8_t out[2336]) override
    {
        const Extent* e = Find(sector);
        uint8_t whole[kRaw];
        // (2336-byte sectors: the sheet calls them Mode 2 and they have no mode byte to ask)
        if (e && !e->audio && e->size == kMode2 && Stored(*e, sector, 0, kMode2, out)) return true;
        if (e && !e->audio && e->size == kRaw && Stored(*e, sector, 0, kRaw, whole) && whole[15] == 2)
        {
            memcpy(out, whole + 16, kMode2);
            return true;
        }
        memset(out, 0, kMode2);
        return false;
    }

    bool subq(uint64_t sector, uint8_t out[12]) override
    {
        uint8_t sub[96];
        if (m_sub != SubLayout::None && Sub(sector, sub))
        {
            QOf(sub, m_sub, out);
            return true;
        }
        memset(out, 0, 12);
        return false;
    }

    bool subcode(uint64_t sector, uint8_t out[96]) override
    {
        uint8_t sub[96];
        memset(out, 0, 96);
        if (!Sub(sector, sub)) return false;
        if (m_sub != SubLayout::Separate) memcpy(out, sub, 96);
        else
            for (int bit = 0; bit < 96; bit++)
                for (int channel = 0; channel < 8; channel++)
                    if (sub[channel * 12 + bit / 8] & (0x80 >> bit % 8)) out[bit] |= (uint8_t)(0x80 >> channel);
        return true;
    }

private:
    const Extent* Find(uint64_t sector) const
    {
        const auto& all = m_layout.extents;
        auto e = std::upper_bound(all.begin(), all.end(), sector, [](uint64_t s, const Extent& x) { return s < x.first; });
        if (e == all.begin()) return nullptr;
        --e;
        return sector - e->first < e->count ? &*e : nullptr;
    }

    // n bytes from byte `skip` of a sector on (more than the sector: into the next ones)
    bool Stored(const Extent& e, uint64_t sector, uint32_t skip, size_t n, uint8_t* out)
    {
        if (!e.bytes)
        {
            memset(out, 0, n);
            return true;
        }
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!e.bytes->read(e.offset + (sector - e.first) * e.stride + skip, n, out)) return false;
        if (e.swap)
            for (size_t i = 0; i + 1 < n; i += 2) std::swap(out[i], out[i + 1]);
        return true;
    }

    // the 2048 bytes a program sees, of a sector that has more around them
    bool User(const Extent& e, uint64_t sector, uint8_t* out)
    {
        if (e.size == kUser) return Stored(e, sector, 0, kUser, out);
        if (e.size == kMode2) return Stored(e, sector, 8, kUser, out);
        uint8_t whole[24 + kUser];
        if (!Stored(e, sector, 0, sizeof whole, whole)) return false;
        // (its own mode byte decides, not what the sheet calls the track)
        memcpy(out, whole + (whole[15] == 2 ? 24 : 16), kUser);
        return true;
    }

    bool Sub(uint64_t sector, uint8_t out[96])
    {
        const Extent* e = Find(sector);
        if (!e || !e->sub || !e->bytes) return false;
        std::lock_guard<std::mutex> lock(m_mutex);
        return e->bytes->read(e->offset + (sector - e->first) * e->stride + kRaw, 96, out);
    }

    // Images store the 96 bytes in one of two orders and their label isn't reliable; Q's checksum
    // tells. Asked once, for the whole image: a disc may hold single wrong checksums on purpose, and
    // those are handed out as they are. No right one anywhere: there is no Q channel in the image.
    void FindSubLayout()
    {
        int right[2] = {};
        for (const Extent& e : m_layout.extents)
            for (uint64_t k = 0; e.sub && k < 16 && k < e.count; k++)
            {
                uint8_t sub[96], q[12];
                if (!Sub(e.first + e.count * k / 16, sub)) continue;
                for (int i = 0; i < 2; i++)
                {
                    QOf(sub, i ? SubLayout::Separate : SubLayout::Interleaved, q);
                    right[i] += QChecksumRight(q);
                }
            }
        if (right[0] || right[1]) m_sub = right[1] > right[0] ? SubLayout::Separate : SubLayout::Interleaved;
    }

    Layout m_layout;
    std::vector<DiscSession> m_sessions;
    uint64_t m_sectors = 0;
    SubLayout m_sub = SubLayout::None;
    std::mutex m_mutex;                  // around every read: the packed kinds keep their last block
};

std::string Lower(std::string s)
{
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    return s;
}

Layout OpenAny(const std::filesystem::path& path)
{
    const std::string kind = Lower(PathShown(path.extension()));
    if (kind == ".cue") return OpenCue(path);
    if (kind == ".gdi") return OpenGdi(path);
    if (kind == ".cdi") return OpenCdi(path);

    // the rest by what is in the file
    const std::string name = NameOf(path);
    std::shared_ptr<Bytes> file = OpenFile(path);
    uint8_t head[16] = {};
    const uint64_t size = file->size();
    if (size >= sizeof head && !file->read(0, sizeof head, head)) throw Error(name + " can't be read.");
    if (!memcmp(head, "MComprHD", 8)) return OpenChd(file, name);
    if (!memcmp(head, "CISO", 4) || !memcmp(head, "ZISO", 4)) return OnePlainTrack(OpenCso(file, name), DiscMedium::Data);
    if (size > kMaxBytes) throw Error(name + " is larger than any disc.");
    if (size && size % kRaw == 0 && !memcmp(head, kSync, 12))
    {
        Layout out;
        out.medium = DiscMedium::Cd;
        DiscTrack t;
        t.kind = head[15] == 2 ? DiscTrackKind::Mode2 : DiscTrackKind::Mode1;
        t.control = ControlOf(t.kind);
        t.whole = true;
        t.sectors = size / kRaw;
        Extent e;
        e.count = t.sectors;
        e.bytes = file;
        out.tracks.push_back(t);
        out.extents.push_back(e);
        return out;
    }
    if (size && size % kUser == 0) return OnePlainTrack(file, DiscMedium::Data);
    throw Error(name + " is not a disc image this program knows, or it is cut off (it takes .cue with .bin, .gdi, .cdi, .chd, .bin, "
                       ".iso, .cso and .zso).");
}
}   // namespace

namespace discs {

Layout OnePlainTrack(std::shared_ptr<Bytes> bytes, DiscMedium medium)
{
    Layout out;
    out.medium = medium;
    DiscTrack t;
    t.control = ControlOf(t.kind);
    t.sectors = bytes->size() / kUser;
    Extent e;
    e.count = t.sectors;
    e.bytes = std::move(bytes);
    e.size = e.stride = kUser;
    out.tracks.push_back(t);
    out.extents.push_back(e);
    return out;
}

bool Number(const std::string& text, uint32_t& out)
{
    if (text.empty() || text.size() > 9) return false;
    out = 0;
    for (const char c : text)
    {
        if (c < '0' || c > '9') return false;
        out = out * 10 + (uint32_t)(c - '0');
    }
    return true;
}

bool QChecksumRight(const uint8_t q[12])
{
    uint16_t crc = 0;   // CRC-16 with x^16 + x^12 + x^5 + 1, stored inverted
    for (int i = 0; i < 10; i++)
    {
        crc = (uint16_t)(crc ^ (q[i] << 8));
        for (int bit = 0; bit < 8; bit++) crc = (uint16_t)(crc & 0x8000 ? (crc << 1) ^ 0x1021 : crc << 1);
    }
    return (uint16_t)~crc == (uint16_t)(q[10] << 8 | q[11]);
}

void QOf(const uint8_t sub[96], SubLayout layout, uint8_t out[12])
{
    if (layout == SubLayout::Separate)
    {
        memcpy(out, sub + 12, 12);
        return;
    }
    memset(out, 0, 12);
    for (int bit = 0; bit < 96; bit++)
        if (sub[bit] & 0x40) out[bit / 8] |= (uint8_t)(0x80 >> bit % 8);
}

}   // namespace discs

std::unique_ptr<DiscSource> DiscImage_Open(const std::filesystem::path& path, std::string* error)
{
    std::string why;
    try
    {
        return std::make_unique<Image>(OpenAny(path), path);
    }
    catch (const Error& e)
    {
        why = e.what();
    }
    catch (const std::bad_alloc&)
    {
        why = "There is not enough memory to open the disc image.";
    }
    catch (const std::exception& e)   // (the file system's own)
    {
        why = "The disc image can't be opened: " + Utf8_FromForeign(e.what());
    }
    if (error) *error = why;
    return nullptr;
}

bool DiscImage_HasKnownName(const std::filesystem::path& path)
{
    const std::string kind = Lower(PathShown(path.extension()));
    for (const char* k : { ".cue", ".gdi", ".cdi", ".chd", ".iso", ".bin", ".cso", ".zso" })
        if (kind == k) return true;
    return false;
}

DiscPosition DiscImage_Position(const DiscSource& disc, uint64_t sector)
{
    DiscPosition p;
    const auto& tracks = disc.tracks();
    for (size_t i = 0; i < tracks.size(); i++)
    {
        const DiscTrack& t = tracks[i];
        const uint64_t end = t.start + t.sectors;
        const bool last = i + 1 == tracks.size() || tracks[i + 1].session != t.session;
        // (sectors between two tracks that belong to neither, a GDI's say, count as the later one's gap)
        if (sector >= end && !last) continue;
        if (sector >= end && i + 1 < tracks.size() && sector >= tracks[i + 1].start - tracks[i + 1].pregap) continue;
        p.control = t.control;
        if (sector >= end)
        {
            p.track = DISC_LEAD_OUT;
            p.index = 1;
            p.in_track = (int64_t)(sector - end);
            return p;
        }
        p.track = t.number;
        p.in_track = (int64_t)(sector - t.start);
        p.index = sector >= t.start;
        for (const uint64_t at : t.later) p.index += sector >= at;
        return p;
    }
    return p;
}

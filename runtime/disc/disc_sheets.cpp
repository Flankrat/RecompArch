// SPDX-License-Identifier: GPL-3.0-or-later
// Disc images with a list of tracks: CUE sheets and GDI lists, a text and one or more files with sectors (the same rules as
// tools/disc/image.py), and .cdi, which has its list behind the sectors.
#include "disc_parts.h"

#include "platform/utf8_path.h"

#include <algorithm>
#include <cstring>
#include <map>

namespace fs = std::filesystem;

namespace discs {
namespace {

constexpr size_t kMostText = 1 << 20;   // a sheet has at most 99 tracks

std::string Upper(std::string s)
{
    for (char& c : s)
        if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
    return s;
}

void AddOnce(std::vector<fs::path>& files, const fs::path& file)
{
    if (std::find(files.begin(), files.end(), file) == files.end()) files.push_back(file);
}

// Text out of the sheet for a message: short, and always UTF-8
std::string Shown(const std::string& s)
{
    std::string t = Utf8_FromForeign(s.substr(0, 60));
    for (char& c : t)
        if ((unsigned char)c < 32 || c == 127) c = ' ';
    return t;
}

std::vector<std::string> Lines(const std::string& text)
{
    std::vector<std::string> out;
    size_t from = 0;
    for (size_t i = 0; i <= text.size(); i++)
        if (i == text.size() || text[i] == '\n' || text[i] == '\r')
        {
            if (i > from) out.push_back(text.substr(from, i - from));
            from = i + 1;
        }
    return out;
}

// Words between spaces; "a name" in quotes is one word
std::vector<std::string> Words(const std::string& line)
{
    std::vector<std::string> out;
    for (size_t i = 0; i < line.size();)
    {
        if (line[i] == ' ' || line[i] == '\t') i++;
        else if (const size_t end = line[i] == '"' ? line.find('"', i + 1) : std::string::npos; end != std::string::npos)
        {
            out.push_back(line.substr(i + 1, end - i - 1));
            i = end + 1;
        }
        else
        {
            const size_t end2 = std::min(line.find_first_of(" \t", i), line.size());
            out.push_back(line.substr(i, end2 - i));
            i = end2;
        }
    }
    return out;
}

uint64_t Time(const std::string& text)
{
    const size_t a = text.find(':'), b = a == std::string::npos ? a : text.find(':', a + 1);
    uint32_t m, s, f;
    if (b == std::string::npos || a > 3 || b - a != 3 || text.size() - b != 3 || !Number(text.substr(0, a), m) ||
        !Number(text.substr(a + 1, 2), s) || !Number(text.substr(b + 1), f) || s > 59 || f > 74)
        throw Error("The CUE sheet has a time that is not mm:ss:ff: " + Shown(text) + ".");
    return (m * 60ull + s) * 75 + f;
}

struct Kind { DiscTrackKind kind; uint32_t size; };
const Kind* KindOf(const std::string& name)
{
    static const std::map<std::string, Kind> kinds = {
        { "AUDIO", { DiscTrackKind::Audio, kRaw } },        { "MODE1/2048", { DiscTrackKind::Mode1, kUser } },
        { "MODE1/2352", { DiscTrackKind::Mode1, kRaw } },   { "MODE2/2336", { DiscTrackKind::Mode2, kMode2 } },
        { "MODE2/2352", { DiscTrackKind::Mode2, kRaw } },   { "CDI/2352", { DiscTrackKind::Mode2, kRaw } } };
    const auto it = kinds.find(name);
    return it == kinds.end() ? nullptr : &it->second;
}

struct SheetTrack
{
    uint32_t number = 0;
    Kind kind{};
    size_t file = 0;
    std::map<uint32_t, uint64_t> index;   // counted from the start of its file
    uint64_t pregap = 0, postgap = 0;
    int session = 1;
    bool high_density = false;            // the first track of a GD-ROM's second area
    uint8_t control = 0;
    // worked out below
    uint64_t first = 0, byte = 0;         // where its bytes begin, as an index and in bytes
};

// Where every track's sectors are on the disc and in the files. Index times count sectors from the
// start of the track's file; PREGAP and POSTGAP are sectors that are in no file.
Layout LayOut(std::vector<SheetTrack>& tracks, const std::vector<std::shared_ptr<Bytes>>& files, const std::vector<std::string>& names)
{
    Layout out;
    out.medium = DiscMedium::Cd;
    uint64_t at = 0;
    auto extent = [&](const SheetTrack& t, uint64_t count, std::shared_ptr<Bytes> bytes)
    {
        if (!count) return;
        Extent e;
        e.first = at;
        e.count = count;
        e.bytes = std::move(bytes);
        e.offset = t.byte;
        e.size = e.stride = t.kind.size;
        e.audio = t.kind.kind == DiscTrackKind::Audio;
        out.extents.push_back(std::move(e));
        at += count;
    };
    for (size_t k = 0; k < tracks.size(); k++)
    {
        SheetTrack& t = tracks[k];
        const std::string number = std::to_string(t.number);
        if (!t.index.count(1)) throw Error("The CUE sheet's track " + number + " has no INDEX 01.");
        const SheetTrack* before = k && tracks[k - 1].file == t.file ? &tracks[k - 1] : nullptr;
        const uint64_t one = t.index[1];
        // (whatever is before a file's first index is on the disc too)
        t.first = !before ? 0 : t.index.count(0) ? t.index[0] : one;
        if (one < t.first || (before && t.first < before->index.at(1)))
            throw Error("The CUE sheet's times for track " + number + " run backwards.");
        t.byte = before ? before->byte + (t.first - before->first) * before->kind.size : 0;
        const SheetTrack* after = k + 1 < tracks.size() && tracks[k + 1].file == t.file ? &tracks[k + 1] : nullptr;
        const uint64_t length = files[t.file]->size();
        uint64_t count = t.byte < length ? (length - t.byte) / t.kind.size : 0;
        if (after)
        {
            const auto end = after->index.count(0) ? after->index.find(0) : after->index.find(1);
            const uint64_t want = end != after->index.end() && end->second > t.first ? end->second - t.first : 0;
            count = want <= count ? want : 0;
        }
        const uint64_t lead = one - t.first;
        if (count <= lead) throw Error("Track " + number + "'s file " + Shown(names[t.file]) + " is shorter than the CUE sheet says.");
        if (k && t.session > tracks[k - 1].session && !t.high_density)
        {
            // Between two sessions a disc has the earlier one's lead-out (90 seconds behind the first session, 30 behind any later one)
            // and the next one's lead-in (60 seconds). No image stores them and the sheet's times don't count them, but the disc's
            // own sector numbers do: a later session's programs ask for those.
            at += (tracks[k - 1].session == tracks[0].session ? 6750 : 2250) + 4500;
        }
        if (t.high_density)
        {
            if (at > kHighDensity) throw Error("The CUE sheet's first area is too long for a GD-ROM.");
            at = kHighDensity;
            out.medium = DiscMedium::GdRom;
        }
        extent(t, t.pregap, nullptr);
        DiscTrack d;
        d.number = (int)t.number;
        d.kind = t.kind.kind;
        d.session = t.session;
        d.control = t.control | ControlOf(d.kind);
        d.whole = t.kind.size == kRaw;
        d.start = at + lead;
        d.pregap = (uint32_t)(t.pregap + lead);
        d.sectors = count - lead;
        for (const auto& [n, when] : t.index)
        {
            if (n < 2) continue;
            const uint64_t last = d.later.empty() ? d.start : d.later.back();
            if (when < one || at + (when - t.first) <= last || when - t.first >= count)
                throw Error("The CUE sheet's times for track " + number + " run backwards.");
            d.later.push_back(at + (when - t.first));
        }
        out.tracks.push_back(std::move(d));
        extent(t, count, files[t.file]);
        extent(t, t.postgap, nullptr);
    }
    return out;
}

}   // namespace

Layout OpenCue(const fs::path& path)
{
    std::vector<std::string> names;
    std::vector<SheetTrack> tracks;
    int session = 1;
    bool high_density = false;
    for (const std::string& line : Lines(ReadText(path, kMostText)))
    {
        const std::vector<std::string> w = Words(line);
        const std::string what = w.empty() ? std::string() : Upper(w[0]);
        uint32_t n = 0;
        if (what == "FILE" && w.size() >= 3)
        {
            if (Upper(w.back()) != "BINARY")
                throw Error("The CUE sheet uses a " + Shown(w.back()) + " file; only BINARY ones are supported.");
            if (names.size() >= 99) throw Error("The CUE sheet has more files than a disc has tracks.");
            std::string name = w[1];
            for (size_t i = 2; i + 1 < w.size(); i++) name += ' ' + w[i];
            names.push_back(std::move(name));
        }
        else if (what == "TRACK" && w.size() >= 3)
        {
            const Kind* kind = KindOf(Upper(w[2]));
            if (!kind || !Number(w[1], n)) throw Error("The CUE sheet has a kind of track this program does not know: " + Shown(w[2]) + ".");
            if (names.empty()) throw Error("The CUE sheet has a track before its first FILE line.");
            if (n < 1 || n > 99 || (!tracks.empty() && n != tracks.back().number + 1)) throw Error("The CUE sheet's tracks are not in order.");
            SheetTrack t;
            t.number = n;
            t.kind = *kind;
            t.file = names.size() - 1;
            t.session = session;
            t.high_density = high_density;
            high_density = false;
            tracks.push_back(std::move(t));
        }
        else if (what == "INDEX" && !tracks.empty() && w.size() >= 3 && Number(w[1], n) && n <= 99) tracks.back().index[n] = Time(w[2]);
        else if (what == "PREGAP" && !tracks.empty() && w.size() >= 2) tracks.back().pregap = Time(w[1]);
        else if (what == "POSTGAP" && !tracks.empty() && w.size() >= 2) tracks.back().postgap = Time(w[1]);
        else if (what == "FLAGS" && !tracks.empty())
            for (const std::string& flag : w)
                tracks.back().control |= flag == "PRE" ? 1 : flag == "DCP" ? 2 : flag == "4CH" ? 8 : 0;
        else if (what == "REM" && w.size() >= 3 && Upper(w[1]) == "SESSION" && Number(w[2], n) && n >= 1 && n <= 99)
        {
            if ((int)n < session) throw Error("The CUE sheet's sessions are not in order.");
            session = (int)n;
        }
        else if (what == "REM" && w.size() >= 3 && Upper(w[1]) == "HIGH-DENSITY" && !tracks.empty())
        {
            high_density = true;   // (how a GD-ROM is written as a CUE sheet)
            session = 2;
        }
        // (CATALOG, ISRC, TITLE...: nothing a reader needs)
    }
    if (tracks.empty()) throw Error("The CUE sheet has no tracks.");
    std::vector<std::shared_ptr<Bytes>> files;
    std::vector<fs::path> found;
    for (const std::string& name : names)
    {
        const fs::path file = Beside(path, name);
        files.push_back(OpenFile(file));
        AddOnce(found, file);
    }
    Layout out = LayOut(tracks, files, names);
    out.files = std::move(found);
    return out;
}

// One line for each track: number, first sector, 0 (sound) or 4 (data), bytes of a sector, file, where it begins in the file
Layout OpenGdi(const fs::path& path)
{
    std::vector<std::vector<std::string>> lines;
    for (const std::string& line : Lines(ReadText(path, 1 << 16)))
        if (std::vector<std::string> w = Words(line); !w.empty()) lines.push_back(std::move(w));
    uint32_t many = 0;
    if (lines.empty() || lines[0].size() != 1 || !Number(lines[0][0], many) || many < 1 || many > 99 || many != lines.size() - 1)
        throw Error("The GDI file does not list as many tracks as it says.");
    Layout out;
    out.medium = DiscMedium::GdRom;
    for (size_t k = 1; k < lines.size(); k++)
    {
        const std::vector<std::string>& w = lines[k];
        uint32_t number, start, type, size, offset;
        if (w.size() != 6 || !Number(w[0], number) || !Number(w[1], start) || !Number(w[2], type) || !Number(w[3], size) || !Number(w[5], offset) ||
            (type != 0 && type != 4) || (size != kUser && size != kRaw) || (type == 0 && size != kRaw))
            throw Error("The GDI file has a line this program does not understand (track " + std::to_string(k) + ").");
        if (number != k) throw Error("The GDI file's tracks are not in order.");
        Extent e;
        const fs::path file = Beside(path, w[4]);
        e.bytes = OpenFile(file);
        AddOnce(out.files, file);
        e.first = start;
        e.count = offset < e.bytes->size() ? (e.bytes->size() - offset) / size : 0;
        e.offset = offset;
        e.size = e.stride = size;
        e.audio = type == 0;
        if (!e.count || (k > 1 && start < out.extents.back().first + out.extents.back().count))
            throw Error("The GDI file's track " + std::to_string(k) + " is empty or overlaps the one before it.");
        DiscTrack t;
        t.number = (int)number;
        t.kind = e.audio ? DiscTrackKind::Audio : DiscTrackKind::Mode1;
        t.control = ControlOf(t.kind);
        t.session = start >= kHighDensity ? 2 : 1;
        t.whole = size == kRaw;
        t.start = start;
        t.sectors = e.count;
        out.tracks.push_back(std::move(t));
        out.extents.push_back(std::move(e));
    }
    return out;
}

// DiscJuggler's .cdi: all tracks one after the other from the file's start, each with the gap before it, then the list of them.
// The file's last 8 bytes are the version and where the list is: from the file's start, in version 3.5 from its end. What the list's
// fields are is what the tool cdirip (DeXT, Lawrence Williams) knows of them; no code of it is here. Numbers are little-endian:
//   sessions (2), then for each: tracks (2), the tracks, 12 bytes (13 from version 3 on)
//   a track: 4 bytes, and 8 more if they aren't zero; the mark twice; 4; a name's length (1) and the name; 19; 4, and 8 more if they are
//   80000000; 2; gap (4), sectors (4); 6; kind (4: 0 music, 1 Mode 1, 2 Mode 2); 12; first sector (4), all sectors with the gap (4); 16;
//   bytes of a sector (4: 0 2048, 1 2336, 2 2352); 29; from version 3 on 5, then 4, and 78 more if they are FFFFFFFF
Layout OpenCdi(const fs::path& path)
{
    constexpr uint32_t kVersion2 = 0x80000004, kVersion3 = 0x80000005, kVersion35 = 0x80000006;
    constexpr uint8_t kMark[10] = { 0, 0, 1, 0, 0, 0, 0xFF, 0xFF, 0xFF, 0xFF };
    constexpr uint64_t kLongestCd = 1 << 20;    // sectors; no CD has half as many
    const Error damaged(NameOf(path) + " is damaged or cut off, or a kind of CDI file this program does not know.");
    const std::shared_ptr<Bytes> file = OpenFile(path);
    const uint64_t size = file->size();
    uint8_t foot[8];
    if (size < 16 || size > kMaxBytes || !file->read(size - 8, 8, foot)) throw damaged;
    const auto word = [](const uint8_t* p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; };
    const uint32_t version = word(foot), where = word(foot + 4);
    if (version != kVersion2 && version != kVersion3 && version != kVersion35) throw damaged;
    if (!where || where > size) throw damaged;
    const uint64_t list = version == kVersion35 ? size - where : where;
    if (list >= size - 8 || size - 8 - list > kMostText) throw damaged;
    std::vector<uint8_t> text((size_t)(size - 8 - list));
    if (!file->read(list, text.size(), text.data())) throw damaged;
    size_t at = 0;
    const auto skip = [&](size_t n)
    {
        if (text.size() - at < n) throw damaged;
        at += n;
        return text.data() + at - n;
    };
    const auto number = [&](size_t n)
    {
        const uint8_t* p = skip(n);
        uint32_t v = 0;
        for (size_t i = 0; i < n; i++) v |= (uint32_t)p[i] << 8 * i;
        return v;
    };

    Layout out;
    out.medium = DiscMedium::Cd;
    uint64_t stored = 0;                        // where the next track's bytes begin
    int64_t next = -150;                        // and the sector its gap begins at: the first track's lies before sector 0
    const uint32_t sessions = number(2);
    for (uint32_t s = 1; s <= sessions; s++)
    {
        const uint32_t tracks = number(2);
        for (uint32_t k = 0; k < tracks; k++)
        {
            if (number(4)) skip(8);
            for (int i = 0; i < 2; i++)
                if (memcmp(skip(sizeof kMark), kMark, sizeof kMark) != 0) throw damaged;
            skip(4);
            skip(number(1));
            skip(19);
            if (number(4) == 0x80000000) skip(8);
            skip(2);
            const uint32_t gap = number(4), length = number(4);
            skip(6);
            const uint32_t kind = number(4);
            skip(12);
            const uint32_t first = number(4), all = number(4);
            skip(16);
            const uint32_t code = number(4);
            skip(29);
            if (version != kVersion2)
            {
                skip(5);
                if (number(4) == 0xFFFFFFFF) skip(78);
            }
            if (kind > 2 || code > 2 || (kind == 0 && code != 2) || (kind == 1 && code == 1) || !length || (uint64_t)gap + length > all || all > kLongestCd ||
                out.tracks.size() >= 99) throw damaged;
            const uint32_t bytes = code == 0 ? kUser : code == 1 ? kMode2 : kRaw;
            if (stored + (uint64_t)all * bytes > list) throw damaged;

            if (out.tracks.empty()) next = std::max<int64_t>(next, -(int64_t)gap);
            else if (const int before = out.tracks.back().session; before != (int)s)
            {
                // the lead-out and lead-in between two sessions, as for a CUE sheet above; the list says itself where the usual gap ends
                next += (before == out.tracks[0].session ? 6750 : 2250) + 4500;
                if (gap == 150 && first < kLongestCd) next = std::max(next, (int64_t)first - 150);
            }
            DiscTrack t;
            t.number = (int)out.tracks.size() + 1;
            t.kind = kind == 0 ? DiscTrackKind::Audio : kind == 1 ? DiscTrackKind::Mode1 : DiscTrackKind::Mode2;
            t.session = (int)s;
            t.control = ControlOf(t.kind);
            t.whole = bytes == kRaw;
            t.start = (uint64_t)(next + gap);
            t.sectors = length;
            Extent e;
            e.first = (uint64_t)std::max<int64_t>(next, 0);
            e.count = t.start + length - e.first;
            e.bytes = file;
            e.offset = stored + (uint64_t)((int64_t)e.first - next) * bytes;
            e.size = e.stride = bytes;
            e.audio = kind == 0;
            t.pregap = (uint32_t)(t.start - e.first);
            out.tracks.push_back(std::move(t));
            out.extents.push_back(std::move(e));
            next += all;
            stored += (uint64_t)all * bytes;
        }
        skip(version == kVersion2 ? 12 : 13);
    }
    if (out.tracks.empty()) throw damaged;
    return out;
}

}   // namespace discs

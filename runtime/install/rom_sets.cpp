// SPDX-License-Identifier: GPL-3.0-or-later
// Discs and game folders of the small consoles (rom_sets.h): telling whose they are, their ID, and copying them.
#include "rom_sets.h"

#ifdef __ANDROID__   // (the app plays none of these consoles yet and has no reader for their discs)
std::vector<std::string> RomSet_DiscEndings() { return {}; }
bool RomSet_IsDisc(const std::filesystem::path&) { return false; }
bool RomSet_ReadDisc(const std::filesystem::path&, RomInfo&, RomSet*, std::string& error) { return error = "this app can't read such discs yet", false; }
bool RomSet_ReadFolder(const RomConsole&, const std::filesystem::path&, int, uint32_t, const std::string&, RomInfo&, RomSet*, std::string& error,
                       const std::function<bool(const std::filesystem::path&, uint64_t)>&)
{
    return error = "this app can't install game folders yet", false;
}
bool RomSet_Copy(const RomSet&, const std::filesystem::path&, std::string&, std::atomic<uint64_t>*, const std::atomic<bool>*, std::string&) { return false; }
bool RomSet_ListInstall(const std::filesystem::path&, const std::string&, std::string&, const std::atomic<bool>*, std::string&) { return false; }
std::string RomSet_MainOf(const std::filesystem::path&) { return {}; }
bool RomSet_CheckInstall(const std::filesystem::path&, bool&, std::string&) { return false; }
bool RomSet_FullCheck(const std::filesystem::path&, std::atomic<uint64_t>&, std::atomic<uint64_t>&, const std::atomic<bool>&, std::string&) { return false; }
#else

#include "disc/disc_image.h"
#include "file_names.h"
#include "game_file.h"
#include "releases.h"
#include "rom_disc.h"
#include "rom_parts.h"
#include "room.h"
#include "unsupported_consoles.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <format>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <span>
#include <unordered_map>

namespace fs = std::filesystem;

namespace
{
constexpr size_t kMostFiles = 100000;   // of a game folder; more is somebody's whole drive

std::string Utf8(const fs::path& p)
{
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}
fs::path FromUtf8(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }
std::string Lower(std::string s)
{
    for (char& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}
std::string EndingOf(const fs::path& file) { return Lower(Utf8(GameFile_Name(file).extension())); }

// (the reader's sentences end with a full stop; the hub's reasons don't)
std::string NoStop(std::string s)
{
    if (!s.empty() && s.back() == '.') s.pop_back();
    return s;
}

const char* const kSheets[] = { ".cue", ".gdi", ".cdi", ".chd", ".cso", ".zso" };   // nothing else has these endings
const char* const kImages[] = { ".iso", ".bin", ".img" };
bool OneOf(const std::string& ending, std::span<const char* const> list)
{
    for (const char* e : list)
        if (ending == e) return true;
    return false;
}

bool SomebodyTakesDiscs()
{
    for (size_t i = 0; const RomConsole* c = RomConsole_At(i); i++)
        if (c->disc) return true;
    return false;
}

// ---- one image

struct Looked
{
    const RomConsole* console = nullptr;   // whose it is; nullptr: nobody's, or it can't be read
    std::string error;                     // why it can't be played; "": it can
    std::string crc;
    RomDisc disc;
    std::vector<fs::path> files;           // the image's, the one that was opened first
};

// What a disc that no console here takes is
std::string WhatElse(DiscSource& disc)
{
    uint8_t first[2048];
    bool data = false;
    for (const DiscTrack& t : disc.tracks())
    {
        if (t.kind == DiscTrackKind::Audio) continue;
        data = true;
        if (!disc.read_data(t.start, 1, first)) continue;
        if (const char* what = Rom_InsteadOfDisc(first, sizeof(first))) return std::string("this is ") + what;
    }
    if (!data) return "this is a music CD, not a game";
    DiscVolume volume;
    if (DiscFiles_Volume(disc, volume) && volume.system == "PLAYSTATION") return Rom_PlayStationDiscSays();
    return "this disc is not a game of a console whose discs RecompArch can play, or its image is damaged";
}

// The disc's own checksum: the same however the image is packed, so only of what a program sees. The main program, the start of the
// data area with the file system's, and sectors spread over the rest; so a changed disc is another game without reading all of it.
// false: a sector that must be there can't be read
bool Checksum(DiscSource& disc, const RomDisc& what, std::string& crc, std::string& error)
{
    // (a GD-ROM's games are in its second area, other discs' in their last session)
    const DiscTrack* track = nullptr;
    for (const DiscTrack& t : disc.tracks())
        if (t.kind != DiscTrackKind::Audio && (!track || t.session > track->session)) track = &t;
    if (!track)
    {
        error = "this disc has no data track";
        return false;
    }
    RomCrc32 sum;
    sum.Add(what.program.data(), what.program.size());
    std::vector<uint8_t> sector(2048);
    const auto add = [&](uint64_t n) {
        if (!disc.read_data(n, 1, sector.data()))
        {
            error = std::format("this disc's image is damaged: sector {} can't be read", n);
            return false;
        }
        sum.Add(sector.data(), sector.size());
        return true;
    };
    DiscVolume volume;
    const bool files = DiscFiles_Volume(disc, volume, track->start);
    for (uint64_t n = 0; n < 17 && n < track->sectors; n++)
        if (!add(track->start + n)) return false;
    // (the file system's own length, where there is one: images of the same disc differ in the empty sectors at its end)
    uint64_t length = files && volume.sectors ? volume.sectors : track->sectors;
    // (some discs' file system counts the tracks behind the first one too, films and music: so the whole image is what must be long enough)
    uint64_t end = track->sectors;
    for (const DiscTrack& t : disc.tracks()) end = std::max<uint64_t>(end, t.start + t.sectors);
    if (track->start == 0 && files && end < length / 10 * 9)
    {
        error = std::format("this disc's image is cut off: it holds {} MB of the disc's {} MB", (end * 2048) >> 20, (length * 2048) >> 20);
        return false;
    }
    length = std::min(length, track->sectors);
    for (uint64_t i = 1; i < 64 && length > 17; i++)
        if (!add(track->start + 16 + (length - 17) * i / 64)) return false;
    crc = sum.Text();
    return true;
}

// "Game (Disc 2) (Europe)", "Game [CD2]", "Game (Disc 2 of 3)": 2, and the name without that part. 0: the name doesn't say. Only in
// brackets, as the usual lists of discs write it: "Demo Disc 2" may be another game than "Demo Disc 1"
int TakeNumber(std::string& name)
{
    const std::string low = Lower(name);
    for (size_t open = low.find_first_of("(["); open != std::string::npos; open = low.find_first_of("([", open + 1))
    {
        const size_t close = low.find_first_of(")]", open);
        if (close == std::string::npos) break;
        const std::string in = low.substr(open + 1, close - open - 1);
        for (const std::string word : { "disc", "disk", "cd" })
        {
            size_t at = in.rfind(word, 0) == 0 ? in.find_first_not_of(" _-", word.size()) : std::string::npos;
            int number = 0;
            for (int digits = 0; at < in.size() && digits < 2 && in[at] >= '0' && in[at] <= '9'; digits++) number = number * 10 + in[at++] - '0';
            if (!number || (at != in.size() && in.compare(at, 4, " of "))) continue;
            name.erase(open, close - open + 1);
            return number;
        }
    }
    return 0;
}

// Which disc of its game an image is, by its file's name or else by its folder's
void NumberFromName(const fs::path& file, RomDisc& disc)
{
    std::error_code ec;
    std::string name = Utf8(file.stem()), folder = Utf8(fs::absolute(file, ec).parent_path().filename());
    int number = TakeNumber(name);
    if (!number && (number = TakeNumber(folder))) name += "/" + folder;
    if (number) disc.set = Lower(name), disc.number = number, disc.count = 0;
}

Looked Read(const fs::path& file)
{
    Looked out;
    std::string why;
    const std::unique_ptr<DiscSource> disc = DiscImage_Open(file, &why);
    if (!disc)
    {
        // (an image that was cut off in the middle of a sector: its first ones can still say whose it is)
        const std::string whose = OneOf(EndingOf(file), kImages) ? unsupported_consoles::DiscConsole(file) : "";
        out.error = Rom_IsPlayStationDisc(file) ? Rom_PlayStationDiscSays() : whose.empty() ? NoStop(why) : "this image of a " + whose + " disc is damaged or cut off";
        return out;
    }
    out.files = disc->files();
    if (out.files.empty()) out.files = { file };
    // (the reader looks for a list's track files beside it only, whatever path the list has; a link there could still lead anywhere)
    std::error_code ec;
    const fs::path home = fs::weakly_canonical(fs::absolute(file, ec).parent_path(), ec);
    for (size_t i = 1; i < out.files.size(); i++)
        if (fs::is_symlink(out.files[i], ec) && fs::weakly_canonical(out.files[i], ec).parent_path() != home)
        {
            out.error = "the file " + Utf8(out.files[i].filename()) + " that this disc's list of tracks needs is a link to another folder";
            return out;
        }
    for (size_t i = 0; const RomConsole* c = RomConsole_At(i); i++)
    {
        RomDisc found;
        if (!c->disc || !c->disc(*disc, found)) continue;
        out.console = c;
        out.disc = std::move(found);
        if (out.disc.numberInName) NumberFromName(file, out.disc);
        out.error = out.disc.refuse;
        if (out.error.empty() && out.disc.program.empty()) out.error = std::string("this ") + c->name + " disc has no program that can be read: its image is damaged or cut off";
        if (out.error.empty()) Checksum(*disc, out.disc, out.crc, out.error);
        return out;
    }
    out.error = WhatElse(*disc);
    return out;
}

// The last few images that were looked at: the game list asks about the same file several times in a row
std::shared_ptr<const Looked> Look(const fs::path& file)
{
    // (state: the size and time of every file of the image, because a track file can be replaced under the same list)
    struct Entry { fs::path file; std::string state, consoles; std::shared_ptr<const Looked> what; };
    static std::mutex s_lock;
    static std::vector<Entry> s_last;
    const auto stateOf = [](const std::vector<fs::path>& files) {
        std::string out;
        for (const fs::path& f : files)
        {
            std::error_code size, time;
            const uint64_t bytes = fs::file_size(f, size);
            const auto written = fs::last_write_time(f, time);
            if (size || time) return std::string();
            out += std::format("{} {}\n", bytes, (long long)written.time_since_epoch().count());
        }
        return out;
    };
    std::string consoles;   // (which ones are shown can change: tests)
    for (size_t i = 0; const RomConsole* c = RomConsole_At(i); i++)
        if (c->disc) consoles += std::string(c->console) + " ";
    {
        std::lock_guard lk(s_lock);
        for (const Entry& e : s_last)
            if (e.file == file && e.consoles == consoles && stateOf(e.what->files) == e.state) return e.what;
    }
    auto what = std::make_shared<const Looked>(Read(file));
    // (one that couldn't be read is looked at again: a sheet's track file may have come meanwhile)
    const std::string state = stateOf(what->files);
    if (!what->error.empty() || state.empty()) return what;
    std::lock_guard lk(s_lock);
    std::erase_if(s_last, [&](const Entry& e) { return e.file == file; });
    if (s_last.size() >= 8) s_last.erase(s_last.begin());
    s_last.push_back({ file, state, consoles, what });
    return what;
}

// Whether a list of tracks beside the file names it: then that list is the game, and the file only a part of it
bool PartOfASheet(const fs::path& file)
{
    const std::string name = Lower(Utf8(file.filename()));
    std::error_code ec;
    for (fs::directory_iterator it(file.has_parent_path() ? file.parent_path() : fs::path("."), ec), end; !ec && it != end; it.increment(ec))
    {
        const std::string ending = EndingOf(it->path());
        if (ending != ".cue" && ending != ".gdi") continue;
        std::string text(64 << 10, '\0');
        text.resize(GameFile_Read(it->path(), 0, text.data(), text.size()));
        if (Lower(text).find(name) != std::string::npos) return true;
    }
    return false;
}

// A name with its numbers left out: the same for "Game (Disc 1).cue" and "Game (Disc 2).cue"
std::string WithoutNumbers(const std::string& name)
{
    std::string out;
    for (const char c : Lower(name))
        if (c < '0' || c > '9') out += c;
    return out;
}

// The other discs of the same game: beside the image, or in folders beside its own, under the same name but for the number
void FindOthers(const fs::path& file, const Looked& first, std::map<int, std::pair<fs::path, std::shared_ptr<const Looked>>>& discs)
{
    std::error_code ec;
    const fs::path at = fs::absolute(file, ec);
    const std::string name = WithoutNumbers(Utf8(at.filename())), folder = WithoutNumbers(Utf8(at.parent_path().filename()));
    std::vector<fs::path> places = { at.parent_path() };
    if (at.parent_path().has_relative_path())
        for (fs::directory_iterator it(at.parent_path().parent_path(), ec), end; !ec && it != end; it.increment(ec))
            if (std::error_code no; it->is_directory(no) && it->path() != at.parent_path() && WithoutNumbers(Utf8(it->path().filename())) == folder) places.push_back(it->path());
    for (const fs::path& place : places)
        for (fs::directory_iterator it(place, ec), end; !ec && it != end; it.increment(ec))
        {
            if (it->path() == at || WithoutNumbers(Utf8(it->path().filename())) != name) continue;
            const auto other = Look(it->path());
            if (other->console == first.console && other->error.empty() && other->disc.set == first.disc.set && other->disc.count == first.disc.count)
                discs.emplace(other->disc.number, std::pair{ it->path(), other });
        }
}
}   // namespace

std::vector<std::string> RomSet_DiscEndings()
{
    if (!SomebodyTakesDiscs()) return {};
    std::vector<std::string> out;
    for (const char* e : kSheets) out.push_back(e + 1);
    for (const char* e : kImages) out.push_back(e + 1);
    return out;
}

bool RomSet_IsDisc(const fs::path& file)
{
    const std::string ending = EndingOf(file);
    const bool sheet = OneOf(ending, kSheets);
    if ((!sheet && !OneOf(ending, kImages)) || !SomebodyTakesDiscs()) return false;
    if (sheet) return true;
    // (an image that can't be opened, but has a console's mark, is a damaged game: it is listed, and says so)
    const auto what = Look(file);
    return (what->console || (what->files.empty() && !unsupported_consoles::DiscConsole(file).empty())) && (ending == ".iso" || !PartOfASheet(file));
}

bool RomSet_ReadDisc(const fs::path& file, RomInfo& out, RomSet* set, std::string& error)
{
    out = {};
    if (set) *set = {};
    const auto first = Look(file);
    if (!first->error.empty())
    {
        error = first->error;
        return false;
    }
    std::map<int, std::pair<fs::path, std::shared_ptr<const Looked>>> discs;
    discs[first->disc.number] = { file, first };
    if (!first->disc.set.empty() && first->disc.count != 1) FindOthers(file, *first, discs);
    // (without disc 1 nothing can start; and the game would get another ID, and other saves, once that disc is there)
    const bool alone = !first->disc.set.empty() && !discs.count(1);
    if (alone && !first->disc.count)   // (only its name says so, and many such discs start by themselves)
    {
        discs.clear();
        discs[first->disc.number] = { file, first };
    }
    else if (alone)
    {
        error = std::format("this is disc {} of {}: put disc 1 beside it, under the same name but for the number, and install that one", first->disc.number,
                            first->disc.count);
        return false;
    }
    const auto& [start, main] = discs.begin()->second;   // (disc 1, whichever was picked, so that the game has one ID)
    out.console = first->console;
    out.id = out.console->idPrefix + main->crc;
    Rom_NameOf(start, out);
    if (out.title.empty()) out.title = main->disc.title.empty() ? out.id : main->disc.title;
    if (!set) return true;
    set->program = main->disc.program;
    std::error_code ec;
    for (const auto& [number, one] : discs)
    {
        const std::string place = discs.size() > 1 ? std::format("image/{}/", number) : "image/";
        for (const fs::path& f : one.second->files)
            set->files.push_back({ f, place + Utf8(f.filename()), fs::file_size(f, ec) });
        set->discs.push_back(place + Utf8(one.second->files.front().filename()));
    }
    set->main = set->discs.front();
    std::string missing;
    const int last = first->disc.count ? first->disc.count : std::max(2, discs.rbegin()->first);
    for (int n = 1; n <= last && !first->disc.set.empty(); n++)
        if (!discs.count(n)) missing += (missing.empty() ? "" : ", ") + std::to_string(n);
    if (alone)
        set->note = std::format("This is disc {} of {}, and disc 1 isn't beside it, so it was installed by itself. If the game asks for disc 1, put that one beside it, "
                                "under the same name but for the number, and install that; it is then a game of its own, with its own saves.",
                                first->disc.number, out.title);
    else if (!missing.empty())
        set->note = std::format("{} has {} discs, and only {} of them {} here (missing: {}). It can be played up to there. For the rest, put the other discs "
                                "beside the first one, under the same name but for the number, and install the game again; its saves stay.",
                                out.title, first->disc.count ? std::to_string(first->disc.count) : "several", discs.size(), discs.size() == 1 ? "is" : "are", missing);
    if (!main->disc.note.empty()) set->note += (set->note.empty() ? "" : " ") + main->disc.note;
    return true;
}

bool RomSet_ReadFolder(const RomConsole& console, const fs::path& file, int up, uint32_t crc, const std::string& header, RomInfo& out, RomSet* set,
                       std::string& error, const std::function<bool(const fs::path&, uint64_t)>& leaveOut)
{
    out = {};
    if (set) *set = {};
    std::error_code ec;
    const fs::path main = fs::absolute(file, ec);
    fs::path root = main;
    for (int i = 0; i < up; i++) root = root.parent_path();
    // (a console says how deep its games' folders are; a file that lies about elsewhere would bring everything beside it along)
    const std::string name = Lower(Utf8(root.filename()));
    bool shared = !root.has_relative_path() || name == "downloads" || name == "desktop" || name == "documents";
    for (const char* v : { "USERPROFILE", "HOME" })
        if (const char* home = std::getenv(v); home && *home) shared = shared || fs::equivalent(root, fs::path(home), ec);
    if (shared)
    {
        error = "this game's files lie among others: put them into a folder of their own first";
        return false;
    }
    std::map<std::string, std::pair<fs::path, uint64_t>> files;   // (in an order that doesn't depend on the drive)
    for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec))
    {
        // (as it is itself, not where a link leads. A link's file would be missing in the install, or come from anywhere)
        const fs::file_type kind = it->symlink_status(ec).type();
        if (kind == fs::file_type::directory) continue;
        if (kind != fs::file_type::regular)
        {
            error = "this game's folder holds a link to another place (" + Utf8(it->path().filename()) + "): copy the files themselves into it";
            return false;
        }
        // (what the system itself leaves in folders is no part of the game)
        if (const std::string own = Lower(Utf8(it->path().filename())); own == "thumbs.db" || own == "desktop.ini" || own == ".ds_store") continue;
        const uint64_t size = it->file_size(ec);
        if (leaveOut && !ec && leaveOut(it->path(), size)) continue;
        files[Utf8(it->path().lexically_relative(root).generic_u8string())] = { it->path(), size };
        if (files.size() > kMostFiles) break;
    }
    if (ec || files.size() > kMostFiles)
    {
        error = ec ? "the game's folder can't be read" : std::format("the folder {} has more files than any game", Utf8(root.filename()));
        return false;
    }
    RomCrc32 sum;
    sum.Add(std::format("{:08X}\n", crc));
    for (const auto& [to, from] : files) sum.Add(std::format("{} {}\n", from.second, to));
    out.console = &console;
    out.id = console.idPrefix + sum.Text();
    Rom_NameOf(root.filename() += ".x", out);
    if (!header.empty()) out.title = header;
    if (out.title.empty()) out.title = out.id;
    if (!set) return true;
    for (const auto& [to, from] : files) set->files.push_back({ from.first, "folder/" + to, from.second });
    set->main = "folder/" + Utf8(main.lexically_relative(root).generic_u8string());
    return true;
}

bool RomSet_Copy(const RomSet& set, const fs::path& to, std::string& marker, std::atomic<uint64_t>* done, const std::atomic<bool>* cancel, std::string& error)
{
    std::error_code ec;
    std::string lines = "main " + set.main + "\n";
    const auto line = [&](const std::string& name, uint64_t size, const RomCrc32& crc) { lines += std::format("file {} {} {}\n", size, crc.Text(), name); };
    std::set<std::string> there;
    // (what a `made` file really has is only known while it is written: a small packed one can become a very large one)
    const uint64_t most = set.most ? set.most : kInstallMaxBytes;
    uint64_t written = 0, coming = set.Bytes();   // so far; and what is still to come, by the sizes that are known
    for (const RomSet::File& f : set.files)
    {
        coming -= f.size;
        // (names come from the player's own drive, but one that the marker can't hold would make the install look damaged)
        for (const fs::path& part : FromUtf8(f.to))
            if (!FileName_IsPlain(Utf8(part)))
            {
                error = "a file of this game has a name that can't be used here: " + Utf8(part);
                return false;
            }
        if (!there.insert(f.to).second) continue;   // (one file that a list names for several tracks)
        const fs::path target = to / FromUtf8(f.to).make_preferred();
        fs::create_directories(target.parent_path(), ec);
        std::ofstream out(target, std::ios::binary | std::ios::trunc);
        RomCrc32 crc;
        bool stopped = false;
        if (f.made)
        {
            uint64_t bytes = 0, left = most - std::min(most, written + coming);
            bool full = false, over = false;
            const fs::space_info room = fs::space(to, ec);
            if (!ec && room.capacity && room.capacity != static_cast<std::uintmax_t>(-1))   // (as in room.h: a drive that says how big it is)
                if (const uint64_t free = room.available - std::min<uint64_t>(room.available, coming); free < left) left = free, full = true;
            const bool all = set.read(f, [&](const uint8_t* p, size_t n) {
                if (cancel && *cancel) return stopped = true, false;
                if (n > left) return over = true, false;
                left -= n;
                crc.Add(p, n);
                out.write((const char*)p, (std::streamsize)n);
                if (done) *done += n;
                bytes += n;
                return (bool)out;
            }, error);
            out.close();
            if (stopped) error = "canceled";
            else if (over) error = full ? "writing the game's files failed: there isn't enough room on the drive" : "the game's files are damaged: unpacked they have more bytes than a disc holds";
            else if (!out) error = "writing " + Utf8(target) + " failed (the drive may be out of space)";
            else if (all)
            {
                written += bytes;
                line(f.to, bytes, crc);
                continue;
            }
            return false;
        }
        std::ifstream in(f.from, std::ios::binary);
        const uint64_t size = fs::file_size(f.from, ec);
        const bool all = !ec && in && size == f.size && RomReadPieces(in, size, [&](const uint8_t* p, size_t n) {
            if (cancel && *cancel) return stopped = true, false;
            crc.Add(p, n);
            out.write((const char*)p, (std::streamsize)n);
            if (done) *done += n;
            return (bool)out;
        });
        out.close();
        if (stopped) error = "canceled";
        else if (!out) error = "writing " + Utf8(target) + " failed (the drive may be out of space)";
        else if (!all) error = size == f.size ? "the file " + Utf8(f.from.filename()) + " can't be read" : "the file " + Utf8(f.from.filename()) + " changed while it was being installed";
        else
        {
            written += f.size;
            line(f.to, f.size, crc);
            continue;
        }
        return false;
    }
    const auto write = [&](const std::string& name, const void* data, size_t size) {
        fs::create_directories((to / name).parent_path(), ec);
        std::ofstream out(to / name, std::ios::binary | std::ios::trunc);
        out.write((const char*)data, (std::streamsize)size);
        out.close();
        if (!out) error = "writing " + Utf8(to / name) + " failed (the drive may be out of space)";
        return (bool)out;
    };
    if (!set.program.empty())
    {
        RomCrc32 crc;
        crc.Add(set.program.data(), set.program.size());
        if (!write(kRomProgramFile, set.program.data(), set.program.size())) return false;
        line(kRomProgramFile, set.program.size(), crc);
        if (done) *done += set.program.size();
    }
    if (set.discs.size() > 1)
    {
        std::string list;
        for (const std::string& d : set.discs) list += d + "\n";
        if (!write("disc/discs.txt", list.data(), list.size())) return false;
    }
    marker += lines;
    return true;
}

bool RomSet_ListInstall(const fs::path& to, const std::string& main, std::string& marker, const std::atomic<bool>* cancel, std::string& error)
{
    std::error_code ec;
    std::map<std::string, std::pair<fs::path, uint64_t>> files;
    for (fs::recursive_directory_iterator it(to / "folder", ec), end; !ec && it != end; it.increment(ec))
        if (it->is_regular_file(ec)) files[Utf8(it->path().lexically_relative(to).generic_u8string())] = { it->path(), it->file_size(ec) };
    if (ec || !files.count(main))
    {
        error = "writing the game's files failed: they can't be read back";
        return false;
    }
    std::string lines = "main " + main + "\n";
    for (const auto& [name, file] : files)
    {
        std::ifstream in(file.first, std::ios::binary);
        RomCrc32 crc;
        if (!in || !RomReadPieces(in, file.second, [&](const uint8_t* p, size_t n) { return crc.Add(p, n), !(cancel && *cancel); }))
        {
            error = cancel && *cancel ? "canceled" : "writing the game's files failed: " + name + " can't be read back";
            return false;
        }
        lines += std::format("file {} {} {}\n", file.second, crc.Text(), name);
    }
    marker += lines;
    return true;
}

namespace
{
// A "file" line of the marker
struct Listed
{
    std::string name, crc;
    uint64_t size = 0;
};
std::vector<Listed> FilesOf(const fs::path& install);

// The lines of an install's marker that begin with this word, without it. (most: a Wii U game's marker names thousands of files)
std::vector<std::string> Lines(const fs::path& install, const std::string& word, size_t most = SIZE_MAX)
{
    std::vector<std::string> out;
    std::ifstream f(install / kReleaseMarker, std::ios::binary);
    for (std::string line; out.size() < most && std::getline(f, line);)
        if (line.rfind(word + " ", 0) == 0) out.push_back(line.substr(word.size() + 1));
    return out;
}

std::vector<Listed> FilesOf(const fs::path& install)
{
    std::vector<Listed> out;
    for (const std::string& line : Lines(install, "file"))   // "<bytes> <CRC-32> <name>"
    {
        const size_t a = line.find(' '), b = a == std::string::npos ? a : line.find(' ', a + 1);
        if (b != std::string::npos) out.push_back({ line.substr(b + 1), line.substr(a + 1, b - a - 1), std::strtoull(line.c_str(), nullptr, 10) });
    }
    return out;
}

// The sizes of the files in the folders these are in, by name as the marker has it. Read from the folders' lists, which is many
// times faster than asking for each file: the hub does this on its window's thread, and a Wii U game can have 15,000 files
std::unordered_map<std::string, uint64_t> SizesOf(const fs::path& install, const std::vector<Listed>& files)
{
    std::set<std::string> folders;
    for (const Listed& f : files)
        if (const size_t slash = f.name.find('/'); slash != std::string::npos) folders.insert(f.name.substr(0, slash));
    std::unordered_map<std::string, uint64_t> sizes;
    sizes.reserve(files.size());
    for (const std::string& folder : folders)
    {
        std::error_code ec, one;
        const std::u8string root = (install / FromUtf8(folder)).generic_u8string();
        for (fs::recursive_directory_iterator it(install / FromUtf8(folder), ec), end; !ec && it != end; it.increment(ec))
        {
            if (!it->is_regular_file(one) || one) continue;
            const uint64_t size = it->file_size(one);
            const std::u8string name = it->path().generic_u8string();
            if (!one && name.size() > root.size()) sizes[folder + Utf8(name.substr(root.size()))] = size;
        }
    }
    return sizes;
}
}   // namespace

std::string RomSet_MainOf(const fs::path& install)
{
    const std::vector<std::string> main = Lines(install, "main", 1);
    if (main.empty()) return {};
    // (written by RomSet_Copy; one that leads out of the install isn't followed)
    for (const fs::path& part : FromUtf8(main.front()))
        if (!FileName_IsPlain(Utf8(part))) return {};
    return main.front();
}

bool RomSet_CheckInstall(const fs::path& install, bool& missing, std::string& problem)
{
    std::error_code ec;
    missing = !fs::exists(install / FromUtf8(RomSet_MainOf(install)).make_preferred(), ec);
    if (missing)
    {
        problem = "this folder has no installed game in it; the game has to be installed first";
        return false;
    }
    // (sizes only: this is asked before every start, and a disc has gigabytes)
    const std::vector<Listed> files = FilesOf(install);
    std::unordered_map<std::string, uint64_t> sizes;
    if (files.size() > 32) sizes = SizesOf(install, files);
    for (const Listed& f : files)
    {
        if (const auto known = sizes.find(f.name); known != sizes.end() && known->second == f.size) continue;
        // (not in a list, or another size there: the file itself has the last word, since a list can be behind)
        if (fs::file_size(install / FromUtf8(f.name).make_preferred(), ec) == f.size && !ec) continue;
        problem = f.name + (ec ? " is missing" : " has changed since the game was installed");
        return false;
    }
    return true;
}

bool RomSet_FullCheck(const fs::path& install, std::atomic<uint64_t>& done, std::atomic<uint64_t>& total, const std::atomic<bool>& cancel, std::string& problem)
{
    const std::vector<Listed> files = FilesOf(install);
    uint64_t all = 0;
    for (const Listed& f : files) all += f.size;
    total = all;
    done = 0;
    size_t bad = 0;
    for (const Listed& f : files)
    {
        std::ifstream in(install / FromUtf8(f.name).make_preferred(), std::ios::binary);
        RomCrc32 crc;
        const bool read = in && RomReadPieces(in, f.size, [&](const uint8_t* p, size_t n) {
            crc.Add(p, n);
            done += n;
            return !cancel;
        });
        if (cancel) break;   // (stopped: what was found so far counts)
        if (read && crc.Text() == f.crc) continue;
        if (bad++ == 0) problem = f.name + (read ? " has changed since the game was installed" : " can't be read");
    }
    if (bad > 1) problem += std::format(", plus {} other file(s)", bad - 1);
    return bad == 0;
}
#endif

// SPDX-License-Identifier: GPL-3.0-or-later
#include "report_names.h"
#include "install/game_file.h"
#include "install/rom_games.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <sstream>
#include <string_view>

namespace fs = std::filesystem;

namespace
{
bool Separator(char c) { return c == '/' || c == '\\'; }
// (a byte of a letter outside ASCII counts as part of a word)
bool Word(char c) { return std::isalnum((unsigned char)c) || c == '_' || (unsigned char)c >= 0x80; }

// Every place where name stands in text by itself, or, inPath, as a whole folder name
void Replace(std::string& text, const std::string& name, const std::string& with, bool inPath)
{
    if (name.empty() || name == with) return;
    for (size_t at = 0; (at = text.find(name, at)) != std::string::npos;)
    {
        const char before = at ? text[at - 1] : '\n', after = at + name.size() < text.size() ? text[at + name.size()] : '\n';
        const bool whole = inPath ? Separator(before) && (Separator(after) || !Word(after)) : !Word(before) && !Word(after);
        if (whole) text.replace(at, name.size(), with);
        at += whole ? with.size() : 1;
    }
}

// A title that is an ordinary word of a log would take that word out of all of it, and names nobody
bool OrdinaryWord(const std::string& title)
{
    static const char* const kWords[] = { "audio", "build", "code", "console", "crash", "data", "disc", "error", "file", "folder", "game", "games",
                                          "hub", "image", "installed", "launcher", "library", "log", "play", "playing", "program", "report", "save",
                                          "saves", "settings", "sound", "start", "stop", "test", "the", "video", "window" };
    std::string low = title;
    for (char& c : low) c = (char)std::tolower((unsigned char)c);
    return title.size() < 3 || std::any_of(std::begin(kWords), std::end(kWords), [&](const char* w) { return low == w; });
}

struct Ending
{
    std::string text;    // ".gb"
    bool cartridge;      // the hub makes the game's title from such a file's name
};
std::vector<Ending> Endings()
{
    std::vector<Ending> out;
    for (size_t i = 0; const RomConsole* c = RomConsole_At(i); i++)
    {
        std::istringstream in(c->extensions);
        for (std::string e; in >> e;)
            if (e != ".exe" && std::none_of(out.begin(), out.end(), [&](const Ending& o) { return o.text == e; })) out.push_back({ e, true });
    }
    std::vector<const char*> discs(std::begin(kDiscImageEndings), std::end(kDiscImageEndings));
    discs.push_back(kPickedImageEnding);
    for (const char* e : discs)
        if (std::none_of(out.begin(), out.end(), [&](const Ending& o) { return o.text == e; })) out.push_back({ e, false });
    return out;
}

// A file this program itself names so: it says what the log is about
bool OwnFile(std::string_view stem, std::string_view ending)
{
    static constexpr std::string_view kOwn[] = { "rom", "mem1_dump", "mem2_dump", "rso_image", "boot", "bi2", "fst", "mem1", "mem2" };
    return ending == ".bin" && std::find(std::begin(kOwn), std::end(kOwn), stem) != std::end(kOwn);
}

// Game files named in the text: their names become "<file>"; the result is the titles cartridge files' names give
std::vector<std::string> HideFiles(std::string& text)
{
    std::vector<std::string> titles;
    const std::vector<Ending> endings = Endings();
    std::string out;
    size_t done = 0;   // the text up to here is in out
    for (size_t at = text.find('.'); at != std::string::npos; at = text.find('.', at + 1))
        for (const Ending& ending : endings)
        {
            const size_t end = at + ending.text.size();
            if (end > text.size() || (end < text.size() && Word(text[end])) ||
                !std::equal(ending.text.begin(), ending.text.end(), text.begin() + at, [](char a, char b) { return a == std::tolower((unsigned char)b); }))
                continue;
            // back to where the name begins: a path's last part, or after a quote or "<words>: " in a log line
            size_t from = at;
            while (from > done && at - from < 1024 && !Separator(text[from - 1]) && !std::strchr("\"\n\r\t<>|", text[from - 1]) &&
                   !(text[from - 1] == ' ' && from > 1 && text[from - 2] == ':'))
                from--;
            const std::string stem = text.substr(from, at - from);
            if (stem.empty() || OwnFile(stem, ending.text)) break;
            if (ending.cartridge)
            {
                // as the hub makes it ("My_Hack, The (World)": "The My Hack"), and as it stands in the name
                titles.push_back(Rom_TitleOf(fs::path(std::u8string(stem.begin(), stem.end()) + u8".x")));
                std::string plain = stem.substr(0, std::min(stem.find('('), stem.find('[')));
                while (!plain.empty() && plain.back() == ' ') plain.pop_back();
                titles.push_back(plain);
            }
            out.append(text, done, from - done).append("<file>");
            done = at;
            break;
        }
    text = out.append(text, done, std::string::npos);
    return titles;
}
}   // namespace

std::string ReportNames_Game(const std::string& id)
{
    const RomConsole* c = RomConsole_OfId(id);
    return c ? std::string(c->name) + " game (" + id + ")" : std::string();
}

std::vector<ReportRom> ReportNames_Installed(const fs::path& userDir)
{
    std::vector<ReportRom> out;
    std::error_code ec, ec2;
    for (auto game = fs::directory_iterator(userDir / "games", ec); !ec && game != fs::directory_iterator(); game.increment(ec))
        for (auto data = fs::directory_iterator(game->path() / "game", ec2); !ec2 && data != fs::directory_iterator(); data.increment(ec2))
            if (RomInfo rom; Rom_ReadInstall(data->path(), rom))
            {
                const std::u8string folder = game->path().filename().u8string();
                out.push_back({ rom.id, rom.title, std::string(folder.begin(), folder.end()) });
            }
    // (the longest first: one name can be the start of another)
    std::sort(out.begin(), out.end(), [](const ReportRom& a, const ReportRom& b) { return a.title.size() > b.title.size(); });
    return out;
}

std::string ReportNames_Hide(const std::string& text, const std::vector<ReportRom>& roms)
{
    std::string out = text;
    std::vector<std::string> files = HideFiles(out);
    for (const ReportRom& r : roms)
    {
        Replace(out, r.folder, r.id, true);
        if (!OrdinaryWord(r.title)) Replace(out, r.title, r.id, false);
    }
    std::sort(files.begin(), files.end(), [](const std::string& a, const std::string& b) { return a.size() > b.size(); });
    for (const std::string& title : files)
        if (!OrdinaryWord(title)) Replace(out, title, "<file>", false);
    return out;
}

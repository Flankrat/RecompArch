// SPDX-License-Identifier: GPL-3.0-or-later
// A renamed program takes over what its old name left behind (app_rename.h).
#include "app_rename.h"

#include <mutex>

namespace fs = std::filesystem;

namespace
{
std::mutex s_lock;
std::vector<std::string> s_notes;

// a path as UTF-8 text for the log (fs::path::string() throws on Windows for names the
// system's code page can't hold)
std::string Text(const fs::path& p)
{
    std::u8string s = p.u8string();
    return std::string(reinterpret_cast<const char*>(s.data()), s.size());
}

// UTF-8 text as a path (the names are ASCII today; a recipe could hold any letters)
fs::path PathOf(const std::string& s)
{
    return fs::path(std::u8string(s.begin(), s.end()));
}

// renames from to to when to is free; adds "<from> -> <to>" (or why it failed) to done
void MoveIfFree(const fs::path& from, const fs::path& to, std::vector<std::string>& done)
{
    std::error_code ec;
    if (!fs::is_regular_file(from, ec) || fs::exists(to, ec)) return;
    fs::rename(from, to, ec);
    done.push_back(ec ? Text(from.filename()) + " not renamed (" + ec.message() + ")"
                      : Text(from.filename()) + " -> " + Text(to.filename()));
}
}   // namespace

std::vector<std::string> AppRename_Names(const char* list)
{
    std::vector<std::string> out;
    std::string cur;
    for (const char* p = list ? list : ""; ; ++p)
    {
        if (*p == ';' || *p == 0)
        {
            if (!cur.empty()) out.push_back(cur);
            cur.clear();
            if (*p == 0) break;
        }
        else
            cur += *p;
    }
    return out;
}

std::string AppRename_MoveFolder(const fs::path& parent, const std::vector<std::string>& oldNames,
                                 const std::string& newName)
{
    std::error_code ec;
    const fs::path target = parent / PathOf(newName);
    if (newName.empty() || fs::exists(target, ec)) return "";   // (both there: the new one is used)
    for (const std::string& old : oldNames)
    {
        if (old.empty() || old == newName) continue;
        const fs::path from = parent / PathOf(old);
        if (!fs::is_directory(from, ec)) continue;
        fs::rename(from, target, ec);
        if (ec)
            return "program renamed: cannot move the old data folder " + Text(from) + " to " + Text(target) + " (" +
                   ec.message() + "): starting with a new one, the old one is left as it is";
        return "program renamed from " + old + " to " + newName + ": its data folder " + Text(from) + " is now " +
               Text(target);
    }
    return "";
}

std::string AppRename_MoveFiles(const fs::path& dir, const std::vector<std::string>& oldNames,
                                const std::string& newName)
{
    if (newName.empty()) return "";
    std::vector<std::string> done;
    for (const std::string& old : oldNames)
    {
        if (old.empty() || old == newName) continue;
        for (const char* suffix : { ".log", "-hub.log" })
            MoveIfFree(dir / PathOf(old + suffix), dir / PathOf(newName + suffix), done);
        // a session of the old program that ended without a clean exit: its marker under the new
        // name, so this start still offers its crash report (crash_report.cpp)
        std::error_code ec;
        const std::string prefix = old + ".";
        std::vector<fs::path> markers;
        for (const auto& e : fs::directory_iterator(dir / "crash_reports", ec))
        {
            const std::string n = Text(e.path().filename());
            if (n.rfind(prefix, 0) == 0 && e.path().extension() == ".running") markers.push_back(e.path());
        }
        for (const fs::path& m : markers)
        {
            const std::string rest = Text(m.filename()).substr(old.size());   // ".<pid>.running"
            const std::string to = newName + rest;
            MoveIfFree(m, m.parent_path() / PathOf(to), done);
        }
    }
    if (done.empty()) return "";
    std::string line = "program renamed to " + newName + ": in " + Text(dir) + ", ";
    for (size_t i = 0; i < done.size(); i++) line += (i ? ", " : "") + done[i];
    return line;
}

void AppRename_Note(const std::string& line)
{
    if (line.empty()) return;
    std::lock_guard<std::mutex> g(s_lock);
    s_notes.push_back(line);
}

std::vector<std::string> AppRename_TakeNotes()
{
    std::lock_guard<std::mutex> g(s_lock);
    std::vector<std::string> out;
    out.swap(s_notes);
    return out;
}

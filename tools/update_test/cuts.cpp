// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_update_test, the part about updates that are cut off: the hub's start (ui/updater.cpp) and
// the updater's work (update/apply.cpp) as they are, in this process, on a made-up program of a few small
// files. "The PC is switched off" is an exception thrown at a change on the disk, so every moment can be
// tried, and what the disk loses then can be made up too. Whatever happens, the folder has to be one
// whole release in the end, checked file by file, with the player's own files as they were.
#include "platform/platform.h"
#include "sha256.h"
#include "ui/updater.h"
#include "update/apply.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <map>
#include <random>
#include <set>
#include <thread>

namespace fs = std::filesystem;
using update::Report;
using update::Result;

extern std::vector<std::string> s_started;   // main.cpp: what the hub started in its place
extern update::Lock g_updateLock;            // ui/updater.cpp

namespace
{
int s_cases = 0, s_wrong = 0;
std::string s_case;
bool Must(bool ok, const char* what)
{
    if (!ok && ++s_wrong <= 20) std::printf("FAILED %s: %s\n", s_case.c_str(), what);
    return ok;
}
#define MUST(x) Must((x), #x)

struct File
{
    std::string body;
    bool exec = false;
    bool operator==(const File&) const = default;
};
using Tree = std::map<std::string, File>;
struct Cut {};

fs::path Root() { return Platform_ExeDir(); }
std::string Hash(const std::string& s)
{
    Sha256 h;
    h.Add((const uint8_t*)s.data(), s.size());
    return h.Hex();
}
std::string Read(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}
void Write(const fs::path& p, const File& f)
{
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    fs::remove(p, ec);
    std::ofstream(p, std::ios::binary) << f.body;
#ifndef _WIN32
    fs::permissions(p, f.exec ? fs::perms(0755) : fs::perms(0644), ec);
#endif
}
Tree Load()
{
    Tree t;
    for (const auto& e : fs::recursive_directory_iterator(Root()))
    {
        if (!e.is_regular_file()) continue;
        const std::string name = e.path().lexically_relative(Root()).generic_string();
        if (name == "updating/lock") continue;
#ifdef _WIN32
        t[name] = { Read(e.path()) };
#else
        t[name] = { Read(e.path()), (e.status().permissions() & fs::perms::owner_exec) != fs::perms::none };
#endif
    }
    return t;
}
void Restore(const Tree& t)
{
    std::error_code ec;
    for (int i = 0; i < 50; i++)   // (Windows: a virus scanner may look at a file just then)
    {
        fs::remove_all(Root(), ec);
        if (!ec) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    fs::create_directories(Root());
    for (const auto& [name, f] : t) Write(Root() / name, f);
}

const std::string kKeys = "shadercache/a_keys.bin", kList = update::kListFile;
#ifdef _WIN32
constexpr bool kExec = false;
#else
constexpr bool kExec = true;
#endif
const File kMine{ "key1 mine " }, kSave{ "a player's save" };
Tree s_old, s_new, s_ready;   // (only looked at after MakeReady: with .at)

File ListOf(const Tree& files, const std::string& version)
{
    std::string s = "{\"format\":1,\"version\":\"" + version + "\",\"files\":[";
    for (const auto& [name, f] : files)
        s += std::string(s.back() == '[' ? "" : ",") + "{\"path\":\"" + name + "\",\"size\":" + std::to_string(f.body.size()) + ",\"sha256\":\"" +
             Hash(f.body) + "\"" + (f.exec ? ",\"exec\":true}" : "}");
    return { s + "]}" };
}

// An installed program with an update that the hub has downloaded
void MakeReady()
{
    s_old = { { "RecompArch", { "program one", kExec } }, { update::kUpdaterFile, { "updater one", kExec } }, { "usb.dll", { "library one", kExec } },
              { "CREDITS.md", { "old credits" } }, { "README.md", { "read me" } }, { "gone.txt", { "gone" } }, { "old/Name.txt", { "a name" } },
              { "tools/build.py", { "old tool" } }, { "tools/x/deep.py", { "old deep" } }, { "empty.txt", { "" } }, { kKeys, { "key1 " } } };
    s_new = s_old;
    for (const auto& [name, body] : { std::pair<std::string, std::string>{ "RecompArch", "program two" }, { update::kUpdaterFile, "updater two" }, { "usb.dll", "library two" },
                                      { "CREDITS.md", "new credits" }, { "tools/build.py", "new tool" }, { "tools/x/deep.py", "new deep" }, { "empty.txt", "not empty" }, { kKeys, "key2 " } })
        s_new[name].body = body;
    s_new["zz/new.txt"] = { "new" };
    s_new.erase("gone.txt");
    const File oldList = ListOf(s_old, "v1.0.0"), newList = ListOf(s_new, "v1.1.0");
    s_ready = s_old;
    s_ready[kKeys] = kMine;
    s_ready["saves/mine.sav"] = kSave;
    s_ready["notes.txt"] = { "the player's own" };
    std::string plan = "recomparch-update 1\nversion\tv1.1.0\nstart\tRecompArch\n";
    for (const auto& [name, f] : s_new)
        if (!s_old.count(name) || s_old[name].body != f.body)
        {
            plan += (name == kKeys ? "append\t" : "put\t") + name + "\n";
            s_ready["update/files/" + name] = f;
        }
    s_ready["update/plan.txt"] = { plan + "remove\tgone.txt\nput\t" + kList + "\n" };
    s_ready["update/files/" + kList] = newList;
    s_old[kList] = s_ready[kList] = oldList;
    s_new[kList] = newList;
    s_old[kKeys] = kMine;
    s_new[kKeys] = { "key1 mine key2 " };
}

bool s_takenLate = false;           // a file in place went away after the updater had looked: the hub, which looks again, sees it
bool Whole(const Tree& t, const Tree& release, const Tree& other)
{
    for (const auto& [name, f] : release)
        if (auto it = t.find(name); it == t.end() || !(it->second == f)) return false;
    for (const auto& [name, f] : other)
        if (!release.count(name) && t.count(name)) return false;
    return t.count("saves/mine.sav") && t.at("saves/mine.sav") == kSave && t.count("notes.txt");
}
bool IsNew(const Tree& t) { return Whole(t, s_new, s_old); }
bool IsOld(const Tree& t)
{
    // (put back at the very end, the list of shader keys keeps what was added to it)
    Tree old = s_old;
    if (s_takenLate) old[kKeys] = s_new.at(kKeys);
    return Whole(t, s_old, s_new) || Whole(t, old, s_new);
}

int s_changes = 0, s_writes = 0, s_stop = 0, s_fullFrom = 0;
bool s_atWork = false;              // the updater is
bool s_wasNew = false;              // ... and had put a new file in place
std::function<void()> s_meanwhile;   // something else that happens at each change

void Hooks()
{
    update::g_applyFlushes = false;
    update::g_applyTries = 1;
    update::g_applyChanged = [] {
        s_changes++;
        if (s_meanwhile) s_meanwhile();
        // (another hub, started at this moment, sees that it has to keep its hands off)
        if (update::Lock other; s_atWork) MUST(other.Take(Root(), false) == update::Lock::State::Updater);
        // the program can be started at every moment
        const std::string program = Read(Root() / "RecompArch");
        MUST(program.starts_with("program "));
        // that it goes back is written down before the first file does
        const std::string credits = s_atWork ? Read(Root() / "CREDITS.md") : "";
        if (s_wasNew && credits == "old credits") MUST(Read(Root() / "updating/journal.json").find("\"forwards\": false") != std::string::npos);
        s_wasNew |= credits == "new credits";
        if (s_changes == s_stop) throw Cut();
    };
    update::g_applyMayWrite = [] { return !s_fullFrom || ++s_writes < s_fullFrom; };
}

Report Work(bool finishOnly)
{
    update::Lock lock;
    MUST(lock.Take(Root(), true) == update::Lock::State::Ours);
    s_atWork = true;
    s_wasNew = false;
    struct End { ~End() { s_atWork = false; } } end;
    const update::Report o = update::Apply(Root(), Root() / (finishOnly ? "updating" : "update/files") / update::kUpdaterFile, finishOnly, [](const std::string& s) {
        if (std::getenv("UPDATE_TEST_LOG")) std::printf("    %s\n", s.c_str());
    });
    return o;
}
void Updater(bool finishOnly)
{
    const Report o = Work(finishOnly);
    const Tree t = Load();
    // (on a full disk nothing can be added to a list of shader keys: that is done at the next start)
    Tree keys = t;
    if (s_fullFrom) keys[kKeys] = s_new.at(kKeys);
    if (o.result == Result::Installed) MUST(IsNew(keys) || s_takenLate);
    if (o.result == Result::PutBack || o.result == Result::Unchanged) MUST(IsOld(t));
}

// The player starts the program, and it the updater, until there is nothing to do. oldHub: the program one is v0.1.66,
// which knows nothing of all this, and only deletes update/. What the hub shows
std::string PlayerStarts(bool oldHub)
{
    for (int i = 0; i < 8; i++)
    {
        const std::string program = Read(Root() / "RecompArch");
        if (oldHub && program == "program one")
        {
            std::error_code ec;
            fs::remove_all(Root() / "update", ec);
            return {};
        }
        s_started.clear();
        MUST(Updater_AtStart());
        if (s_started.empty())
        {
            const std::string shown = Updater_CleanUp();
            if (shown.find("tries once more") == std::string::npos) return shown;
            continue;   // (the player does what it says)
        }
        MUST(s_started.back() == "--finish" && fs::path(s_started[0]) == Root() / "updating" / update::kUpdaterFile);
        g_updateLock.Drop();   // (the hub has ended)
        Updater(true);
    }
    MUST(!"it goes round in a circle");
    return {};
}

// One time at the PC, ended at the stop-th change on the disk (0: not). Whether it was
bool Session(bool first, bool oldHub, int stop, std::string* shown = nullptr)
{
    s_changes = s_writes = 0;
    s_stop = stop;
    bool cut = false;
    try
    {
        if (first) Updater(false);
        const std::string s = PlayerStarts(oldHub);
        if (shown) *shown = s;
    }
    catch (const Cut&) { cut = true; }
    g_updateLock.Drop();
    s_stop = 0;
    return cut;
}

// After a last time without a cut: one whole release, and nothing left lying about
bool EndsWell(bool oldHub, const char* what = "whole")
{
    s_cases++;
    Session(false, oldHub, 0);
    const Tree t = Load();
    const bool isNew = IsNew(t), isOld = IsOld(t);
    if (!Must(isNew || isOld, what)) return false;
    if (oldHub && isOld) return true;   // (it doesn't clear up)
    for (const auto& [name, f] : t)
        if (name.starts_with("update/") || name.ends_with(".recomparch-new") || (name.starts_with("updating/") && !name.starts_with("updating/aside/")))
            return Must(false, ("left: " + name).c_str());
    return true;
}
void Case(const std::string& name) { s_case = name; }
std::string N(int n) { return " " + std::to_string(n); }
}   // namespace

// The number of cases, and how many checks failed
std::pair<int, int> TestCuts()
{
    MakeReady();
    Hooks();
    std::mt19937 random(1);
    auto pick = [&](int from, int to) { return from + (int)(random() % (unsigned)(to - from + 1)); };
#ifdef _WIN32
    const int every = 7, rounds = 60;   // (a file takes ten times as long there)
#else
    const int every = 1, rounds = 600;
#endif

    int changes = 0, left = 0;
    for (const bool oldHub : { false, true })
    {
        const std::string hub = oldHub ? " (first program v0.1.66)" : "";
        Case("no cut" + hub);
        Restore(s_ready);
        MUST(!Session(true, oldHub, 0) && IsNew(Load()) && Updater_JustInstalled() == "v1.1.0" && !Updater_WasCutOff());
        changes = s_changes;
        s_cases++;

        // cut at every change, and in what is done after that, again at every change
        for (int n = 1; n <= changes; n++)
        {
            Case("cut" + N(n) + hub);
            Restore(s_ready);
            MUST(Session(true, oldHub, n));
            const Tree after = Load();
            if (!EndsWell(oldHub)) continue;
            // (v0.1.66's hub doesn't clear up updating/: the copies are there only for the few changes around the journal)
            if (const Tree t = Load(); oldHub && IsOld(t)) left += t.count("updating/new/RecompArch");
            for (int m = 1 + n % every;; m += every)
            {
                Case("cuts" + N(n) + N(m) + hub);
                Restore(after);
                const bool cut = Session(false, oldHub, m);
                EndsWell(oldHub);
                if (!cut) break;
            }
        }
        // three in a row
        for (int i = 0; i < rounds; i++)
        {
            const int a = pick(1, changes), b = pick(1, changes), c = pick(1, changes);
            Case("cuts" + N(a) + N(b) + N(c) + hub);
            Restore(s_ready);
            Session(true, oldHub, a);
            Session(false, oldHub, b);
            Session(false, oldHub, c);
            EndsWell(oldHub);
        }
    }

    Case("copies left by a cut before the new program is there");
    MUST(left > 0 && left <= 6);

    // What the disk had not written yet when the PC went off: some of the files in place are as they were at an earlier
    // moment (their renames are lost, in any order), or have their new name and length but only zeros in them
    std::vector<Tree> moments;
    Restore(s_ready);
    s_meanwhile = [&] { moments.push_back(Load()); };
    Session(true, false, 0);
    s_meanwhile = {};
    size_t begun = 0, finished = 0;
    for (size_t i = 0; i < moments.size(); i++)
    {
        const std::string journal = moments[i].count("updating/journal.json") ? moments[i]["updating/journal.json"].body : "";
        if (!begun && !journal.empty()) begun = i;
        if (!finished && journal.find("\"finished\": true") != std::string::npos) finished = i;
    }
    Case("moments");
    MUST(begun && finished > begun);
    for (int i = 0; i < rounds; i++)
    {
        const int n = pick((int)begun, (int)finished - 1);
        Tree t = moments[n];
        std::set<std::string> names;
        for (const auto& [name, f] : s_old) names.insert(name);
        for (const auto& [name, f] : s_new) names.insert(name);
        const bool zeros = i % 2;
        for (const std::string& name : names)
        {
            if (pick(0, 2)) continue;
            if (zeros && name != kKeys && t.count(name) && !(s_old.count(name) && t[name] == s_old.at(name))) t[name].body.assign(t[name].body.size(), '\0');
            else if (const Tree& was = moments[pick((int)begun, n)]; was.count(name)) t[name] = was.at(name);
            else t.erase(name);
        }
        // (a program of zeros doesn't start: then the updater is started by hand)
        Case((zeros ? "zeros" : "lost renames") + N(n) + N(i));
        const auto look = update::g_applyChanged;
        update::g_applyChanged = {};
        Restore(t);
        Updater(true);
        update::g_applyChanged = look;
        EndsWell(false);
    }

    // The updater started by hand on what a cut left, and the hub not at all
    for (int n = (int)begun + 1; n <= (int)finished; n++)
    {
        Case("by hand" + N(n));
        Restore(s_ready);
        Session(true, false, n);
        Updater(true);
        const Tree t = Load();
        MUST(IsNew(t));
        s_cases++;
    }

    // A new file goes away, is damaged, or comes back; at any moment, and in any copy
    for (const std::string& name : { std::string("tools/build.py"), std::string("RecompArch"), kList })
        for (int n = 0; n <= changes; n += every)
            for (const int what : { 0, 1, 2, 3 })   // gone, damaged, gone and back, gone from its place too
            {
                Case("a new file, " + name + N(what) + N(n));
                Restore(s_ready);
                const std::vector<fs::path> places = { Root() / "update/files" / name, Root() / "update/copies/new" / name, Root() / "updating/new" / name };
                auto spoil = [&] {
                    for (const fs::path& p : places)
                    {
                        std::error_code ec;
                        if (!fs::exists(p, ec)) continue;
                        if (what == 1) Write(p, { "damaged" });
                        else fs::remove(p, ec);
                    }
                    // (3: from its place too, as long as there are copies: afterwards nobody could help)
                    if (what == 3 && name != "RecompArch" && update::JournalThere(Root()) && Read(Root() / name) == s_new.at(name).body)
                        s_takenLate = fs::remove(Root() / name);
                };
                if (!n) spoil();
                s_meanwhile = [&] {
                    if (what >= 2 ? s_changes == n : s_changes >= n) spoil();   // (0 and 1: again and again)
                };
                Session(true, false, 0);
                s_meanwhile = {};
                EndsWell(false);
                s_takenLate = false;
            }

    // The disk is full from some moment on; also after a cut; then there is room again
    for (int n = 0; n <= changes; n += n ? 5 : 1)
        for (int full = 1; full <= 45; full += every)
        {
            Case("full disk" + N(n) + N(full));
            Restore(s_ready);
            if (n) Session(true, false, n);
            s_fullFrom = full;
            Session(!n, false, 0);
            s_fullFrom = 0;
            EndsWell(false);
        }

    // Going back with room for the journal, but not for a copy: the backup itself goes in. Cut there, it is still known
    for (int n = (int)begun + 2; n < (int)finished; n++)
        for (int m = 0; m <= 16; m += every == 1 ? 1 : 3)
        {
            Case("back without room" + N(n) + N(m));
            Restore(s_ready);
            Session(true, false, n);
            fs::remove(Root() / "updating/new/zz/new.txt");
            if (fs::exists(Root() / "zz/new.txt")) break;   // (in place already: it goes forwards)
            s_fullFrom = 3;   // (the try and the direction are written)
            Session(false, false, m);
            s_fullFrom = 0;
            if (!m) MUST(IsOld(Load()));
            EndsWell(false);
            MUST(IsOld(Load()));
        }
    // ... the same for a file that the new release removes: it went already, and comes back
    for (int m = 0; m <= 40; m += every)
    {
        Case("back without room, a removed file" + N(m));
        Restore(s_ready);
        Session(true, false, (int)finished);   // (up to just before the journal says that all is done)
        fs::remove(Root() / "updating/new/zz/new.txt");
        fs::remove(Root() / "zz/new.txt");
        s_takenLate = true;
        s_fullFrom = 3;
        Session(false, false, m);
        s_fullFrom = 0;
        EndsWell(false);
        MUST(IsOld(Load()));
        s_takenLate = false;
    }

    // Another release is unpacked over what a cut left: it stays, to the last byte
    Tree newer = s_new;
    for (auto& [name, f] : newer)
        if (name != "tools/build.py" && name != kKeys && name != kList) f.body = f.body == "read me" ? "read me" : "by hand " + name;
    newer["RecompArch"].body = "program three";
    newer["only/this.txt"] = { "of the newer one" };
    newer[kKeys] = { "key1 key2 key3 " };
    newer.erase(kList);
    newer[kList] = ListOf(newer, "v1.2.0");
    for (int n = 1; n <= changes; n++)
        for (const Tree* byHand : { &newer, &s_new, &s_old })
            for (const bool nothingStarted : { false, true })
            {
                Case(std::string("unpacked over it: ") + (byHand == &newer ? "newer" : byHand == &s_new ? "the same" : "older") + N(n));
                Restore(s_ready);
                Session(true, false, n);
                for (const auto& [name, f] : *byHand) Write(Root() / name, f);
                if (nothingStarted && update::JournalThere(Root()))   // (the updater is started by hand)
                {
                    update::Lock lock;
                    lock.Take(Root(), true);
                    update::Apply(Root(), {}, true, [](const std::string&) {});
                }
                if (byHand != &newer)
                {
                    // (what the older one doesn't have, or the newer one no longer: v1.1.0's own files, that were there)
                    s_cases++;
                    Session(false, false, 0);
                    const Tree t = Load();
                    bool whole = true;
                    for (const auto& [name, f] : t.at(kList).body == s_new[kList].body ? s_new : s_old)
                        if (name != kKeys) whole &= t.count(name) && t.at(name) == f;
                    MUST(whole);
                    continue;
                }
                s_cases++;
                Session(false, false, 0);
                const Tree t = Load();
                for (const auto& [name, f] : newer) Must(t.count(name) && t.at(name) == f, name.c_str());
                MUST(!update::JournalThere(Root()) && t.count("saves/mine.sav"));
            }

    // Something is in the way: a folder (moved aside, and kept) or a file where a folder belongs (the update doesn't
    // install), or a file the player made where a new one goes
    Case("a folder in the way");
    Tree t = s_ready;
    t.erase("tools/build.py");
    t["tools/build.py/mine.txt"] = { "mine" };
    Restore(t);
    Session(true, false, 0);
    MUST(IsNew(Load()));
    bool kept = false;
    for (const auto& [name, f] : Load()) kept |= name.starts_with("updating/aside/") && f.body == "mine";
    MUST(kept);
    // (a file that somebody changed after the cut is neither release's: replaced, and kept too)
    for (int n = (int)begun + 1; n < (int)finished; n += 3)
    {
        Case("a file changed after the cut" + N(n));
        Restore(s_ready);
        Session(true, false, n);
        Write(Root() / "CREDITS.md", { "changed by somebody" });
        MUST(EndsWell(false));
        kept = false;
        for (const auto& [name, f] : Load()) kept |= name.starts_with("updating/aside/") && f.body == "changed by somebody";
        MUST(kept);
    }
    // ... where the release has a new file, too: that is no sign of another release
    Case("a folder in the way of a new file");
    t = s_ready;
    t["zz/new.txt/mine.txt"] = { "mine" };
    Restore(t);
    Session(true, false, 0);
    t = Load();
    MUST(IsNew(t) && !update::JournalThere(Root()));
    kept = false;
    for (const auto& [name, f] : t) kept |= name.starts_with("updating/aside/") && f.body == "mine";
    MUST(kept);
    // What is in place can't be replaced (as a file in use on Windows: here a folder that comes at that moment), is moved
    // out of the way, and then the new file is lost: it comes back at once
    Case("a swap that fails halfway");
    Restore(s_ready);
    bool came = false, lost = false, undone = false;
    s_meanwhile = [&] {
        const fs::path place = Root() / "tools/build.py", beside = Root() / "tools/build.py.recomparch-new";
        if (!came && fs::exists(beside))
        {
            fs::remove(place);
            Write(place / "mine.txt", { "mine" });
            came = true;
        }
        else if (came && !lost && !fs::exists(place) && fs::exists(beside)) lost = fs::remove(beside);
        else undone |= lost && fs::is_directory(place);
    };
    Work(false);
    s_meanwhile = {};
    MUST(lost && undone);
    s_cases += 2;
    Case("a file in the way");
    t = s_ready;
    t["zz"] = { "mine" };
    Restore(t);
    std::string shown;
    Session(true, false, 0, &shown);
    t = Load();
    MUST(IsOld(t) && t["zz"].body == "mine" && shown.find("didn't install") != std::string::npos && !Updater_Info().version.empty());
    const std::function<void()> vanishes = [] {
        std::error_code ec;
        if (update::JournalThere(Root())) fs::remove(Root() / "updating/new/tools/build.py", ec);
    };
    Case("the player's own file where a new one goes, then back");
    s_old["zz/new.txt"] = { "mine" };
    t = s_ready;
    t["zz/new.txt"] = { "mine" };
    Restore(t);
    s_meanwhile = vanishes;
    Session(true, false, 0);
    s_meanwhile = {};
    MUST(IsOld(Load()));
    s_old.erase("zz/new.txt");
    s_cases += 3;

    // A file is taken from its place every time, not its copy: the old ones go back, and the player reads which it was
    Case("taken from its place");
    Restore(s_ready);
    s_meanwhile = [] {
        if (Read(Root() / "tools/build.py") == "new tool") fs::remove(Root() / "tools/build.py");
    };
    Session(true, false, 0, &shown);
    s_meanwhile = {};
    MUST(IsOld(Load()) && shown.find("tools/build.py") != std::string::npos);
    // It was going back, and now an old file is lost, but no new one: forwards, not a mix
    Case("an old file is lost while it goes back");
    Restore(s_ready);
    Session(true, false, (int)begun + 8);
    {
        const fs::path journal = Root() / "updating/journal.json";
        std::string text = Read(journal);
        const size_t at = text.find("\"forwards\": true");
        MUST(at != std::string::npos && Read(Root() / "usb.dll") == "library two");
        Write(journal, { text.replace(at, 16, "\"forwards\": false") });
        fs::remove(Root() / "updating/backup/usb.dll");
    }
    EndsWell(false);
    MUST(IsNew(Load()));
    // An update that was cut off comes before a new plan, which was made for a folder that was whole
    for (int n = (int)begun + 4; n < (int)finished; n += 4)
    {
        Case("a new plan on top of a cut" + N(n));
        Restore(s_ready);
        Session(true, false, n);
        s_meanwhile = vanishes;
        Work(false);
        s_meanwhile = {};
        EndsWell(false);
    }
    // A program that lost its right to run gets it back
    if (kExec)
    {
        Case("the right to run");
        Restore(s_ready);
        Session(true, false, (int)finished - 1);
        MUST(Read(Root() / "usb.dll") == "library two");
        fs::permissions(Root() / "usb.dll", fs::perms(0644));
        EndsWell(false);
        MUST(IsNew(Load()));
        s_cases++;
    }
    // What the new release removes stays when the player changed it, or when it is there under other capitals (on
    // Windows that is the same file)
    Case("changed, and removed by the release");
    t = s_ready;
    t["gone.txt"] = { "changed by the player" };
    Restore(t);
    MUST(Work(false).result == Result::Installed && Load()["gone.txt"].body == "changed by the player");
    Case("other capitals");
    t = s_ready;
    {
        Tree renamed = s_new;
        renamed.erase(kList);
        renamed[kKeys] = { "key2 " };
        renamed["old/name.txt"] = renamed["old/Name.txt"];
        renamed.erase("old/Name.txt");
        t["update/files/" + kList] = ListOf(renamed, "v1.1.0");
        std::string& plan = t["update/plan.txt"].body;
        plan.insert(plan.find("remove\t"), "remove\told/Name.txt\n");
    }
    Restore(t);
    MUST(Work(false).result == Result::Installed && Read(Root() / "old/Name.txt") == "a name" && !fs::exists(Root() / "gone.txt"));
    s_cases += 5;

    // The updater doesn't work on this PC: every second start is one of the program, and says so. As soon as the
    // updater works the new version is there, or after three tries the old one, and then the player reads why
    for (const int starts : { 1, 2, 5, 6, 7, 10 })
    {
        Case("the updater doesn't work" + N(starts));
        Restore(s_ready);
        Session(true, false, (int)begun + 8);
        std::string seen;
        for (int i = 0; i < starts; i++)
        {
            s_started.clear();
            MUST(Updater_AtStart());
            g_updateLock.Drop();
            seen += s_started.empty() ? 'p' : 'u';
            if (s_started.empty()) MUST(Updater_CleanUp().find("tries once more") != std::string::npos);
        }
        MUST(seen == std::string("upupupupup").substr(0, starts) && fs::exists(Root() / "updating/backup/RecompArch"));
        Session(false, false, 0, &shown);
        MUST(starts < 5 ? IsNew(Load()) && shown.empty() : IsOld(Load()) && shown.find("three times") != std::string::npos);
        MUST(!update::JournalThere(Root()));
        s_cases++;
    }
    // ... with an old file lost there is no way back: it goes on forwards
    Case("the updater doesn't work, and no way back");
    Restore(s_ready);
    Session(true, false, (int)begun + 8);
    fs::remove(Root() / "updating/backup/usb.dll");
    for (int i = 0; i < 8; i++)
    {
        MUST(Updater_AtStart());
        g_updateLock.Drop();
    }
    EndsWell(false);
    MUST(IsNew(Load()));
    // ... a try can't be counted (a full disk): the program starts at once, and next time it is finished
    Case("a try can't be counted");
    Restore(s_ready);
    Session(true, false, (int)begun + 8);
    s_fullFrom = 1;
    s_started.clear();
    MUST(Updater_AtStart() && s_started.empty() && Updater_CleanUp().find("disk full") != std::string::npos);
    s_fullFrom = 0;
    EndsWell(false);
    // ... what finishes it is damaged, or a new file and another's old one are gone: said, nothing run, nothing deleted
    for (const int what : { 0, 1, 2 })
    {
        Case("nothing to finish it with" + N(what));
        Restore(s_ready);
        Session(true, false, (int)begun + 5);
        const fs::path ours = Root() / "updating";
        if (what == 0) Write(ours / update::kUpdaterFile, { "not it" });
        if (what == 1) Write(ours / "journal.json", { "{" });
        if (what == 2)
        {
            fs::remove(ours / "new/zz/new.txt");
            fs::remove(ours / "backup/RecompArch");
        }
        s_started.clear();
        MUST(Updater_AtStart() && s_started.empty() && Updater_CleanUp().find("Download the release") != std::string::npos);
        MUST(fs::exists(ours / "backup/usb.dll") && update::JournalThere(Root()));
        for (const auto& [name, f] : newer) Write(Root() / name, f);
        Session(false, false, 0);
        MUST(!update::JournalThere(Root()) && Updater_CleanUp().empty() && Load()["RecompArch"].body == "program three");
        s_cases++;
    }
    // an installed file goes away just before the copies would: they stay, and the next start puts it right
    Case("a file goes away before the copies do");
    Restore(s_ready);
    Updater(false);
    s_started.clear();
    MUST(Updater_AtStart() && s_started.empty());
    fs::remove(Root() / "tools/build.py");
    MUST(Updater_CleanUp().empty() && update::JournalThere(Root()));
    EndsWell(false);
    MUST(IsNew(Load()));
    // v0.1.66 updates once more after an update was put back, which it can't clear up
    Case("v0.1.66 after an update was put back");
    Restore(s_ready);
    s_meanwhile = vanishes;
    Session(true, true, 0);
    s_meanwhile = {};
    MUST(IsOld(Load()) && update::JournalThere(Root()));
    for (const auto& [name, f] : s_ready)
        if (name.starts_with("update/")) Write(Root() / name, f);
    Session(true, true, 0);
    MUST(IsNew(Load()) && !update::JournalThere(Root()));
    s_cases++;

    update::g_applyChanged = {};
    update::g_applyMayWrite = {};
    update::g_applyFlushes = true;
    update::g_applyTries = 50;
    std::printf("made-up cuts: %d changes on the disk in one update, %d cases, %d failed checks\n", changes, s_cases, s_wrong);
    return { s_cases, s_wrong };
}

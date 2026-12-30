// SPDX-License-Identifier: GPL-3.0-or-later
// Written for RecompArch.
//
// Programs on the second processor (runtime/ps2/iop_modules.*, iop_library.cpp) and the sound chip they use (spu2.*). Every module is put together
// here, word by word, so no foreign file is needed. What a module does it writes down in a list in memory; what must stand there is worked out by hand
// from the rules of the calls, not taken from a run.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "ps2/iop.h"
#include "ps2/iop_words.h"
#include "ps2_disc.h"

void Check(bool ok, const std::string& what);

namespace
{
using Bytes = std::vector<uint8_t>;
using Words = std::vector<uint32_t>;
constexpr uint32_t V0 = 2, A0 = 4, A1 = 5, A2 = 6, A3 = 7, T0 = 8, T1 = 9, S0 = 16, S1 = 17, LIST = 0x1C0000;

// A module: 0x400 bytes of data at its start, then code. Functions are written before those that name them.
class Module
{
public:
    std::string name;
    explicit Module(const std::string& n) : name(n), image_(0x100)
    {
        log = Here(); // log(a0): the list's first word is how long it is
        Add({0x3C080000 | LIST >> 16, 0x8D090000, 0, 0x25290004, 0xAD090000, 0x01284821, 0x03E00008, 0xAD240000});
    }
    uint32_t log = 0;
    uint32_t Here() const { return (uint32_t)image_.size() * 4; }
    void Add(std::initializer_list<uint32_t> w) { image_.insert(image_.end(), w); }
    void Data(uint32_t at, std::initializer_list<uint32_t> w) { std::copy(w.begin(), w.end(), image_.begin() + at / 4); }
    void Number(uint32_t reg, uint32_t v) { Add({0x3C000000 | reg << 16 | v >> 16, 0x34000000 | reg << 21 | reg << 16 | (v & 0xFFFF)}); }
    void Place(uint32_t reg, uint32_t offset) // an address in this module
    {
        relocs_.push_back({Here(), 5}), relocs_.push_back({Here() + 4, 6});
        Add({0x3C000000 | reg << 16 | ((offset + 0x8000) >> 16), 0x24000000 | reg << 21 | reg << 16 | (offset & 0xFFFF)});
    }
    void Move(uint32_t to, uint32_t from) { Add({from << 21 | to << 11 | 0x21}); }
    void Go(uint32_t function) { relocs_.push_back({Here(), 4}), Add({0x0C000000 | function >> 2, 0}); }
    void Call(const std::string& library, uint32_t number) { calls_.push_back({Here(), {library, number}}), Go(0); }
    void Log(uint32_t v) { Number(A0, v), Go(log); }
    void LogResult() { Move(A0, V0), Go(log); }
    void Load(uint32_t reg, uint32_t data) { Place(reg, data), Add({0x8C000000 | reg << 21 | reg << 16, 0}); }
    void Store(uint32_t reg, uint32_t data) { Place(T1, data), Add({0xAC000000 | T1 << 21 | reg << 16}); }
    void Begin() { Add({0x27BDFFD8, 0xAFBF0024, 0xAFB00020, 0xAFB1001C}); } // room for eight arguments
    void End(uint32_t result) { Add({0x8FBF0024, 0x8FB00020, 0x8FB1001C, 0x24000000 | V0 << 16 | result, 0x03E00008, 0x27BD0028}); }
    void Offer(const std::string& library, std::initializer_list<uint32_t> functions)
    {
        offered_ = Here();
        uint32_t letters[2]{};
        std::memcpy(letters, library.data(), std::min<size_t>(library.size(), 8));
        Add({0x41C00000, 0, 0x101, letters[0], letters[1]});
        for (const uint32_t f : functions)
            relocs_.push_back({Here(), 2}), Add({f});
        Add({0});
    }
    uint32_t Offered() const { return offered_; }
    Bytes File(uint32_t entry)
    {
        std::map<std::string, std::vector<uint32_t>> wanted;
        for (const auto& [at, what] : calls_)
            if (auto& n = wanted[what.first]; std::find(n.begin(), n.end(), what.second) == n.end())
                n.push_back(what.second);
        std::map<std::pair<std::string, uint32_t>, uint32_t> stubs;
        for (const auto& [library, numbers] : wanted)
        {
            uint32_t letters[2]{};
            std::memcpy(letters, library.data(), std::min<size_t>(library.size(), 8));
            Add({0x41E00000, 0, 0x101, letters[0], letters[1]});
            for (const uint32_t n : numbers)
                stubs[{library, n}] = Here(), Add({0x03E00008, 0x24000000 | n});
            Add({0, 0});
        }
        for (const auto& [at, what] : calls_)
            image_[at / 4] = 0x0C000000 | stubs[what] >> 2;
        const uint32_t size = (uint32_t)image_.size() * 4, rel = (uint32_t)relocs_.size() * 8;
        Bytes f(0x100 + size + rel + 40);
        const auto word = [&](size_t at, uint32_t v) { std::memcpy(&f[at], &v, 4); };
        std::memcpy(&f[0], "\x7F" "ELF\1\1\1", 7);
        word(16, 0xFF80 | 8 << 16), word(20, 1), word(24, entry), word(28, 52), word(32, 0x100 + size + rel), word(40, 52 | 32 << 16), word(44, 2 | 40 << 16), word(48, 1);
        const uint32_t heads[2][8] = {{0x70000080, 0xC0, 0, 0, 64, 64, 4, 4}, {1, 0x100, 0, 0, size, size + 64, 7, 16}};
        std::memcpy(&f[52], heads, 64);
        word(0xC0, ~0u), word(0xC4, entry), word(0xC8, 0x8000), word(0xCC, size), word(0xD4, 64), word(0xD8, 0x101);
        std::memcpy(&f[0xDA], name.data(), std::min<size_t>(name.size(), 30));
        std::memcpy(&f[0x100], image_.data(), size);
        for (size_t n = 0; n < relocs_.size(); n++)
            word(0x100 + size + n * 8, relocs_[n].first), word(0x100 + size + n * 8 + 4, relocs_[n].second);
        const size_t section = 0x100 + size + rel;
        word(section + 4, 9), word(section + 16, 0x100 + size), word(section + 20, rel);
        return f;
    }

private:
    Words image_;
    std::vector<std::pair<uint32_t, uint32_t>> relocs_;
    std::vector<std::pair<uint32_t, std::pair<std::string, uint32_t>>> calls_;
    uint32_t offered_ = 0;
};

struct Bench
{
    Bytes main = Bytes(1u << 20);
    iop::Side io;
    std::string printed;
    int64_t now = 0, step = 8000; // (how many cycles at a time)
    Bench()
    {
        io.read_main = [this](uint32_t a, void* out, uint32_t n) { return a < main.size() && n <= main.size() - a ? std::memcpy(out, &main[a], n), true : false; };
        io.write_main = [this](uint32_t a, const void* in, uint32_t n) { return a < main.size() && n <= main.size() - a ? std::memcpy(&main[a], in, n), true : false; };
        io.print = [this](std::string_view t) { printed += t; };
        const uint32_t none = 0;
        io.Receive(LIST, &none, 4, false);
    }
    uint32_t At(uint32_t a) const { uint32_t v; std::memcpy(&v, &main[a], 4); return v; }
    void Send(Words w) { w.resize(16), io.Receive(iop::Side::PACKETS, w.data(), 64, true); }
    void Run(int64_t cycles) // of the main processor
    {
        for (const int64_t end = now + cycles; now < end;)
            now = std::min(now + step, end), io.Run(now);
    }
    Words Answer()
    {
        Words w = io.to_main.empty() ? Words() : io.to_main.front();
        if (!io.to_main.empty())
            io.to_main.pop_front();
        w.resize(16);
        return w;
    }
    Words Memory(uint32_t from, uint32_t words) // of the second processor's
    {
        const auto kept = io.to_main;
        Send({64, 0, 0x8000000C, 0, 0, 0, 0, 0, from, 0xE0000, words * 4});
        io.to_main = kept;
        Words w(words);
        std::memcpy(w.data(), &main[0xE0000], words * 4);
        return w;
    }
    Words List() // what the modules wrote down, and the list is empty again
    {
        Words w = Memory(LIST, 1);
        w = Memory(LIST, std::min(w[0] / 4 + 1, 1000u));
        const uint32_t none = 0;
        io.Receive(LIST, &none, 4, false);
        return w.erase(w.begin()), w;
    }
    // Loads a module as a program does it: into memory of this side, then "start what lies there". Its number, or the error; `result`: what its start gave.
    int32_t Load(Bytes file, uint32_t* result = nullptr, const std::string& arguments = "", int64_t wait = 3000000)
    {
        file.resize(0x4000); // (nothing of the one before stays behind it)
        io.Receive(0x140000, file.data(), (uint32_t)file.size(), false);
        Bytes a(512);
        const uint32_t w[2] = {0x140000, (uint32_t)arguments.size()};
        std::memcpy(a.data(), w, 8), std::memcpy(&a[260], arguments.data(), arguments.size());
        Send({64, 0, 0x80000009, 0, 1, 2, 3, 4, 0x80000006});
        const Words s = Answer();
        io.Receive(s[10], a.data(), 512, false);
        const uint32_t none[2] = {0xAAAAAAAA, 0xAAAAAAAA};
        std::memcpy(&main[0x80000], none, 8);
        Send({64, 0, 0x8000000A, 0, 1, 2, 3, 4, 6, 512, 0x80000, 8, 1, s[9]});
        Run(wait);
        const Words back = Answer();
        Check(back[2] == 0x80000008 && back[8] == 0x8000000A, "modules: the answer to a start");
        if (result)
            *result = At(0x80004);
        return (int32_t)At(0x80000);
    }
    uint32_t Bind(uint32_t service, uint32_t* buffer)
    {
        Send({64, 0, 0x80000009, 0, 1, 2, 3, 4, service});
        const Words s = Answer();
        return *buffer = s[10], s[9];
    }
};
std::string Shown(const Words& w)
{
    std::string t;
    char c[16];
    for (const uint32_t v : w)
        std::snprintf(c, sizeof c, " %x", v), t += c;
    return t;
}
void Same(const Words& got, const Words& want, const std::string& what) { Check(got == want, what + ":" + Shown(got) + ", not" + Shown(want)); }
void Clean(const Bench& b, const std::string& what)
{
    std::string all;
    for (const std::string& m : b.io.missing)
        all += " [" + m + "]";
    Check(all.empty(), what + ": nothing is missing:" + all);
}

// One module calls another's function through its library, is given its arguments, and says what its start gives back.
void TestLinks()
{
    Module helper("helper");
    const uint32_t twice = helper.Here();
    helper.Add({0x03E00008, 0x00841021}); // jr ra; addu v0, a0, a0
    helper.Offer("helper", {twice, twice, twice, twice, twice});
    const uint32_t start = helper.Here();
    helper.Begin(), helper.Place(A0, helper.Offered()), helper.Call("loadcore", 6), helper.LogResult(), helper.End(0);
    Module user("user");
    const uint32_t begin = user.Here();
    user.Begin(), user.Move(S0, A0), user.Move(S1, A1);
    user.Number(A0, 21), user.Call("helper", 4), user.LogResult();
    user.Move(A0, S0), user.Go(user.log);                                       // how many arguments
    user.Add({0x8E240008, 0}), user.Add({0x8C840000}), user.Add({0}), user.Go(user.log); // the third one's first letters
    user.Load(A0, 0x10), user.Go(user.log);                                     // a word of its own, relocated
    user.Place(A0, 0x20), user.Number(A1, 77), user.Number(A2, 0x1234ABCD), user.Place(A3, 0x40), user.Call("stdio", 4);
    user.End(1); // it doesn't stay
    user.Data(0x10, {0x5EED5EED}), user.Data(0x20, {0x3D333025, 0x7838253A, 0x3A73253A, 0x0A2525}), user.Data(0x40, {0x6B6F}); // "%03=" is no order: see below
    user.Data(0x20, {0x64343025, 0x5838253A, 0x3A73253A, 0x000A2525}); // "%04d:%8X:%s:%%\n"
    const Bytes first = helper.File(start), second = user.File(begin);
    Bench b;
    Check(b.Load(second) == -200 && b.io.missing.back().find("wants helper") != std::string::npos, "modules: a library that isn't loaded");
    b.io.missing.clear(), b.io.foreign.clear();
    uint32_t result = 9;
    const int32_t one = b.Load(first, &result);
    Check(one >= 32 && result == 0, "modules: a start: " + std::to_string(one));
    Same(b.List(), {0}, "modules: a library is offered");
    const uint32_t room = [&] { uint32_t at; const uint32_t s = b.Bind(0x80000003, &at); b.Send({64, 0, 0x8000000A, 0, 1, 2, 3, 4, 7, 0, 0x80000, 4, 1, s}); b.Answer(); return b.At(0x80000); }();
    const int32_t two = b.Load(second, &result, std::string("first\0ab\0", 9));
    Check(two > one && result == 1, "modules: one that doesn't stay");
    Same(b.List(), {42, 3, 0x6261, 0x5EED5EED}, "modules: another one's function, the arguments, its own data");
    Check(b.printed == "0077:1234ABCD:ok:%\n", "modules: text: " + b.printed);
    uint32_t at;
    const uint32_t s = b.Bind(0x80000003, &at);
    b.Send({64, 0, 0x8000000A, 0, 1, 2, 3, 4, 7, 0, 0x80000, 4, 1, s}), b.Answer();
    Check(b.At(0x80000) == room, "modules: the memory of one that went is free again");
    Clean(b, "modules");
    Module greedy("greedy");
    const uint32_t main_part = greedy.Here();
    greedy.Begin(), greedy.Call("helper", 5), greedy.End(0);
    Check(b.Load(greedy.File(main_part)) == -200 && b.io.missing.back().find("function 5 of helper") != std::string::npos, "modules: a function behind the end of the list");
    // One that names a kind of relocation there isn't: an error, no more.
    Bytes odd = second;
    odd[odd.size() - 40 - 4] = 99;
    Check(b.Load(odd) == -200, "modules: a broken file");
}

// Three threads and a semaphore, sleep and wake, time, an event, a message box, a pool: who runs first after what.
void TestThreads()
{
    Module m("threads");
    // data: 0x00 the semaphore, 0x04 event, 0x08 box, 0x10 thread descriptions, 0x60 semaphore's, 0x70 event's, 0x80 messages, 0xA0 ids, 0xB0 a time
    m.Data(0x60, {0, 0, 0, 1}), m.Data(0x70, {2, 0, 0}), m.Data(0x80, {0, 1, 0, 2}), m.Data(0xC0, {0, 0, 1000});
    const uint32_t high = m.Here(); // priority 20: waits for the semaphore three times
    m.Begin(), m.Log(0x100);
    m.Load(A0, 0), m.Call("thsemap", 8), m.Log(0x101);
    m.Load(A0, 0), m.Call("thsemap", 8), m.Log(0x102);
    m.Load(A0, 4), m.Number(A1, 6), m.Number(A2, 0x10), m.Place(A3, 0xD0), m.Call("thevent", 10), m.Load(A0, 0xD0), m.Go(m.log); // both bits, and all are cleared
    m.Place(A0, 0xD4), m.Load(A1, 8), m.Call("thmsgbx", 8), m.Load(A0, 0xD4), m.Add({0x8C840004, 0}), m.Go(m.log);            // a message: its second word
    m.Call("thbase", 24), m.Log(0x103), m.End(0);
    const uint32_t low = m.Here(); // priority 40
    m.Begin(), m.Log(0x200);
    m.Load(A0, 0), m.Call("thsemap", 6), m.Log(0x201);  // the higher one goes on at once, then this
    m.Load(A0, 0), m.Call("thsemap", 6), m.Log(0x202);
    m.Load(A0, 4), m.Number(A1, 2), m.Call("thevent", 6), m.Log(0x203); // one bit isn't enough
    m.Load(A0, 4), m.Number(A1, 4), m.Call("thevent", 6), m.Log(0x204);
    m.Load(A0, 4), m.Number(A1, 1), m.Number(A2, 1), m.Number(A3, 0), m.Call("thevent", 11), m.LogResult(); // none is left
    m.Load(A0, 8), m.Place(A1, 0x80), m.Call("thmsgbx", 6), m.Log(0x205);
    m.Load(A0, 0xA0), m.Call("thbase", 25), m.Log(0x206);
    m.Load(A0, 0), m.Call("thsemap", 6), m.LogResult(), m.Load(A0, 0), m.Call("thsemap", 6), m.LogResult(); // one fits, the second is too many
    m.Load(A0, 0), m.Call("thsemap", 9), m.LogResult(), m.Load(A0, 0), m.Call("thsemap", 9), m.LogResult(); // one is there, then none
    m.Call("thbase", 43), m.Move(S0, V0), m.Number(A0, 1000), m.Call("thbase", 33), m.Call("thbase", 43), m.Add({0x00502023}), m.Go(m.log); // a thousandth of a second
    m.End(0);
    const uint32_t start = m.Here();
    m.Data(0x10, {0x02000000, 0, high, 0x1000, 20}), m.Data(0x30, {0x02000000, 0, low, 0x1000, 40});
    m.Begin();
    m.Place(A0, 0x60), m.Call("thsemap", 4), m.Store(V0, 0);
    m.Place(A0, 0x70), m.Call("thevent", 4), m.Store(V0, 4);
    m.Place(A0, 0x60), m.Call("thmsgbx", 4), m.Store(V0, 8);
    m.Place(T0, high), m.Store(T0, 0x18), m.Place(T0, low), m.Store(T0, 0x38);
    m.Place(A0, 0x10), m.Call("thbase", 4), m.Store(V0, 0xA0), m.Move(A0, V0), m.Number(A1, 0), m.Call("thbase", 6);
    m.Place(A0, 0x30), m.Call("thbase", 4), m.Store(V0, 0xA4), m.Move(A0, V0), m.Number(A1, 0), m.Call("thbase", 6);
    m.Log(1), m.End(0);
    for (const int64_t step : {8000, 8}) // (the second: one cycle of this processor at a time, so that everything also happens just before a stretch of time ends)
    {
        const std::string what = "threads, " + std::to_string(step) + " cycles at a time";
        Bench b;
        b.step = step;
        Check(b.Load(m.File(start)) >= 32, what + ": a start");
        Words got = b.List();
        const uint32_t time = got.empty() ? 0 : got.back();
        if (!got.empty())
            got.pop_back();
        Same(got, {1, 0x100, 0x200, 0x101, 0x201, 0x102, 0x202, 0x203, 6, 0x204, (uint32_t)-421, 1, 0x205, 0x103, 0x206, 0, (uint32_t)-420, 0, (uint32_t)-419}, what + ": who runs when");
        Check(time >= 36864 && time < 37500, what + ": a thousandth of a second is that many cycles: " + std::to_string(time));
        Clean(b, what);
    }
}

// A service of a module's own: two calls at once are served in order, the answer is the server's, and a call nobody waits for is given back.
void TestService()
{
    Module m("service");
    const uint32_t serve = m.Here(); // (number, buffer, size): the first word plus the number, in place
    m.Add({0x8CA80000, 0, 0x01044021, 0xACA80000, 0xACA60004, 0x03E00008, 0x00A01021});
    const uint32_t thread = m.Here();
    m.Begin(), m.Call("thbase", 20), m.Move(A1, V0), m.Place(A0, 0x100), m.Call("sifcmd", 19);
    m.Place(A0, 0x140), m.Number(A1, 0x11223344), m.Place(A2, serve), m.Place(A3, 0x200);
    m.Place(T0, 0x100), m.Add({0xAFA00010, 0xAFA00014, 0xAFA80018}), m.Call("sifcmd", 17);
    m.Place(A0, 0x100), m.Call("sifcmd", 22), m.Log(0xBAD), m.End(0);
    const uint32_t heard = m.Here(); // a packet of the program's own: (packet, argument)
    m.Begin(), m.Move(S0, A1), m.Add({0x8C840010, 0}), m.Go(m.log), m.Move(A0, S0), m.Go(m.log), m.End(0);
    const uint32_t start = m.Here();
    m.Begin();
    m.Data(0x10, {0x02000000, 0, 0, 0x1000, 30}), m.Place(T0, thread), m.Store(T0, 0x18), m.Place(A0, 0x10), m.Call("thbase", 4), m.Move(A0, V0), m.Call("thbase", 6);
    m.Number(A0, 5), m.Place(A1, heard), m.Number(A2, 0x99), m.Call("sifcmd", 10);
    m.End(0);
    Bench b;
    const int32_t id = b.Load(m.File(start));
    Check(id >= 1024, "service: a start, with a number that none of the console's own has");
    uint32_t buffer = 0;
    {
        const uint32_t loader = b.Bind(0x80000006, &buffer);
        const auto find = [&](const char* name) {
            Bytes a(260);
            std::memcpy(&a[8], name, std::strlen(name));
            b.io.Receive(buffer, a.data(), 260, false);
            b.Send({64, 0, 0x8000000A, 0, 1, 2, 3, 4, 9, 260, 0x80000, 4, 1, loader});
            b.Answer();
            return (int32_t)b.At(0x80000);
        };
        Check(find("service") == id && find("another") < 0, "service: the module is found by its name");
    }
    const uint32_t server = b.Bind(0x11223344, &buffer);
    Check(server && buffer, "service: it is found");
    const auto call = [&](uint32_t number, uint32_t value, uint32_t to, uint32_t packet, uint32_t wait) {
        const uint32_t d[2] = {value, 0};
        b.io.Receive(buffer, d, 8, false);
        b.Send({64, 0, 0x8000000A, 0, 7, packet, 9, 0xC1, number, 8, to, 8, wait, server});
    };
    call(100, 1000, 0x1000, 0x70, 1);
    Check(b.io.to_main.empty(), "service: the answer takes its time");
    b.Run(200000);
    Words back = b.Answer();
    Check(back[2] == 0x80000008 && back[4] == 7 && back[5] == 0x70 && back[7] == 0xC1 && b.At(0x1000) == 1100 && b.At(0x1004) == 8, "service: an answer: " + std::to_string(b.At(0x1000)));
    call(1, 5, 0x1010, 0x71, 1), b.Send({64, 0, 0x8000000A, 0, 7, 0x72, 9, 0xC1, 2, 8, 0x1020, 8, 1, server});
    b.Run(200000);
    back = b.Answer();
    const Words second = b.Answer();
    Check(back[5] == 0x71 && second[5] == 0x72 && b.At(0x1010) == 6 && b.At(0x1020) == 8, "service: two calls, one after the other");
    const uint32_t busy[3] = {1, 1, 1};
    std::memcpy(&b.main[0x3010], busy, 12);
    call(3, 5, 0x1030, 0x3000, 0), b.Run(200000);
    Check(b.io.to_main.empty() && b.At(0x1030) == 8 && !b.At(0x3010) && !b.At(0x3018), "service: a call nobody waits for");
    b.Send({20, 0, 5, 0, 0xABCD}), b.Send({20, 0, 5, 0, 0xABCE}), b.Run(200000);
    Same(b.List(), {0xABCD, 0x99, 0xABCE, 0x99}, "service: packets of the program's own");
    for (int n = 0; n < 256; n++) // as many calls as can wait while the service has no time, then one more: that ends the program (System::SifTransfer)
        b.Send({64, 0, 0x8000000A, 0, 7, 0x100, 9, 0xC1, 1, 8, 0x1040, 8, 1, server});
    Check(!b.io.flooded, "service: 256 calls may wait");
    b.Send({64, 0, 0x8000000A, 0, 7, 0x100, 9, 0xC1, 1, 8, 0x1040, 8, 1, server});
    Check(b.io.flooded, "service: not one more");
    Clean(b, "service");
    b.Send({64, 0, 0x80000003, 0, 0, 0}); // the processor starts anew
    Check(b.Bind(0x11223344, &buffer) == 0 && !b.io.Busy(), "service: gone after a restart");
    b.Run(100000);
}

// Interrupts: an alarm that comes again until it is told not to, the picture's pause, a timer, and one that waits while interrupts are off.
void TestInterrupts()
{
    Module m("clock");
    m.Data(0x20, {0}), m.Data(0x30, {36864, 0});
    const uint32_t alarm = m.Here(); // three times, a thousandth of a second apart
    m.Begin(), m.Go(m.log), m.Load(T0, 0x20), m.Add({0x25080001}), m.Store(T0, 0x20), m.Add({0x8FBF0024, 0x2D020003, 0x00021023, 0x30429000, 0x03E00008, 0x27BD0028}); // t0 < 3 ? 0x9000 : 0
    const uint32_t pause = m.Here(); // the first one, then no more
    m.Begin(), m.Go(m.log), m.End(0);
    const uint32_t tick = m.Here(); // (and whether interrupts are on inside it: bit 0 of Status)
    m.Begin(), m.Go(m.log), m.Add({0x40046000, 0, 0x30840001, 0x348400D0}), m.Go(m.log), m.End(0);
    const uint32_t start = m.Here();
    m.Begin();
    m.Place(A0, 0x40), m.Call("intrman", 17), m.LogResult(), m.Call("intrman", 23), m.LogResult(); // interrupts off; not in one
    m.Place(A0, 0x30), m.Place(A1, alarm), m.Number(A2, 0xA1), m.Call("thbase", 35);
    m.Number(A0, 0), m.Number(A1, 1), m.Place(A2, pause), m.Number(A3, 0xB1), m.Call("vblank", 8);
    m.Number(A0, 1), m.Number(A1, 32), m.Number(A2, 1), m.Call("timrman", 4), m.Move(S0, V0);
    m.Move(A0, S0), m.Number(A1, 1), m.Number(A2, 0), m.Number(A3, 1), m.Call("timrman", 22);
    m.Move(A0, S0), m.Number(A1, 50000), m.Place(A2, tick), m.Number(A3, 0xC1), m.Call("timrman", 20), m.Move(A0, S0), m.Call("timrman", 23);
    m.Number(S1, 30000), m.Add({0x2631FFFF, 0x1620FFFE, 0});                                    // about 90,000 cycles: everything is due by now
    m.Log(0xE0), m.Load(A0, 0x40), m.Call("intrman", 18), m.Log(0xE1), m.End(0);
    Bench b;
    Check(b.Load(m.File(start)) >= 32, "interrupts: a start");
    Words got = b.List();
    Check(got.size() >= 6 && got[0] == 0 && got[1] == 0 && got[2] == 0xE0 && got[3] == 0xA1 && got[4] == 0xC1, "interrupts: they wait until they may come:" + Shown(got));
    b.Run(4000000);
    for (const uint32_t v : b.List())
        got.push_back(v);
    Check(got[5] == 0xD0, "interrupts: off inside a handler:" + Shown(got));
    Check(std::count(got.begin(), got.end(), 0xA1u) == 3 && std::count(got.begin(), got.end(), 0xC1u) == 1 && !std::count(got.begin(), got.end(), 0xB1u), "interrupts: three alarms, one tick:" + Shown(got));
    b.io.HalfPicture(), b.Run(100000), b.io.HalfPicture(), b.Run(100000);
    Same(b.List(), {0xB1}, "interrupts: the picture's pause, once");
    Clean(b, "interrupts");
}

// Modules that go wrong: they end, with a line in the log, and everything else goes on.
void TestBroken()
{
    for (const int how : {0, 1, 2, 3})
    {
        Module m("broken");
        const uint32_t start = m.Here();
        m.Begin(), m.Log(1);
        if (how == 0)
            m.Add({0x8C020001}); // a word from an odd address
        else if (how == 1)
            m.Add({0xFC000000}); // no instruction
        else if (how == 2)
            m.Call("intrman", 8), m.Add({0x1000FFFF, 0}); // for ever, with interrupts off
        else
            m.Call("thbase", 77), m.LogResult(); // a function that isn't there
        m.Log(2), m.End(0);
        Bench b;
        const auto began = b.now;
        if (how == 2)
        {
            b.io.Receive(0x140000, m.File(start).data(), 16, false);
            const Bytes f = m.File(start);
            b.io.Receive(0x140000, f.data(), (uint32_t)f.size(), false);
            uint32_t at;
            const uint32_t s = b.Bind(0x80000006, &at), a[2] = {0x140000, 0};
            b.io.Receive(at, a, 8, false), b.Send({64, 0, 0x8000000A, 0, 1, 2, 3, 4, 6, 512, 0x80000, 8, 1, s});
            b.Run(5000000);
            Check(b.now == began + 5000000 && b.io.to_main.empty(), "broken modules: an endless loop only uses its own time");
            Same(b.List(), {1}, "broken modules: an endless loop");
            continue;
        }
        const int32_t v = b.Load(m.File(start));
        const std::string said = b.io.missing.empty() ? "" : b.io.missing.back();
        if (how == 3)
            Same(b.List(), {1, ~0u, 2}, "broken modules: a function that isn't there gives an error"), Check(said == "a module calls thbase, function 77", "broken modules: and is written down: " + said);
        else
            Same(b.List(), {1}, "broken modules: it stops there"), Check(v >= 32 && said.find("broken + 0x") != std::string::npos, "broken modules: the log says where: " + said);
        Module after("after");
        const uint32_t begin = after.Here();
        after.Begin(), after.Log(3), after.End(0);
        Check(b.Load(after.File(begin)) > v, "broken modules: the next one starts");
        Same(b.List(), {3}, "broken modules: and runs");
    }
}

// The disc for a module: sectors, a file by its name, the call back; and the newer file service after a restart with a set.
void TestDrive()
{
    Bytes big(5000);
    for (size_t n = 0; n < big.size(); n++)
        big[n] = (uint8_t)(n * 11 + 1);
    const std::string set = std::string(100, 'x') + "PsIIfileio  3000" + std::string(50, 'y');
    const Bytes iso = ps2_disc::Iso({{"SYSTEM.CNF;1", ps2_disc::SystemCnf()}, {"DATA/BIG.BIN;1", big}, {"SET.IMG;1", Bytes(set.begin(), set.end())}}, 400);
    Module m("reader");
    m.Data(0x40, {0x5441445C, 0x49425C41, 0x49422E47, 0x00313B4E}); // "\DATA\BIG.BIN;1"
    const uint32_t through = m.Here();
    m.Begin(), m.Go(m.log), m.End(0);
    const uint32_t start = m.Here();
    m.Begin();
    m.Place(A0, through), m.Call("cdvdman", 37);
    m.Place(A0, 0x60), m.Place(A1, 0x40), m.Call("cdvdman", 10), m.LogResult(), m.Load(A0, 0x64), m.Go(m.log);
    m.Load(A0, 0x60), m.Number(A1, 1), m.Number(A2, 0x1A0000), m.Number(A3, 0), m.Call("cdvdman", 6), m.LogResult();
    m.Load(A0, 0x60), m.Number(A1, 1), m.Number(A2, 0x1A0000), m.Number(A3, 0), m.Call("cdvdman", 6), m.LogResult(); // it is busy
    m.Number(A0, 1), m.Call("cdvdman", 11), m.LogResult(), m.Number(A0, 0), m.Call("cdvdman", 11), m.LogResult();
    m.Number(A0, 1), m.Call("cdvdman", 11), m.LogResult(), m.Call("cdvdman", 8), m.LogResult(), m.End(0);
    Bench b;
    b.io.disc = std::make_shared<ps2_disc::Disc>(iso);
    Check(b.Load(m.File(start), nullptr, "", 20000000) >= 32, "drive: a start");
    Words got = b.List();
    const auto back = std::find(got.begin() + (ptrdiff_t)std::min<size_t>(got.size(), 5), got.end(), 1u);
    Check(back != got.end(), "drive: it calls back when it is through:" + Shown(got));
    if (back != got.end())
        got.erase(back);
    Same(got, {1, 5000, 1, 0, 1, 0, 0, 0}, "drive: a file, sectors, busy and through");
    const Words sector = b.Memory(0x1A0000, 512);
    Check(!std::memcmp(sector.data(), big.data(), 2048), "drive: what was read");
    Clean(b, "drive");

    // The restart, as the program's library orders it, and the file service from then on.
    const std::string order = "rom0:UDNL cdrom0:\\SET.IMG;1";
    Bytes packet(24 + 80);
    const uint32_t head[5] = {104, 0, 0x80000003, 0, (uint32_t)order.size() + 1};
    std::memcpy(packet.data(), head, 20), std::memcpy(&packet[24], order.data(), order.size());
    b.io.Receive(iop::Side::PACKETS, packet.data(), (uint32_t)packet.size(), true);
    uint32_t at = 0;
    const uint32_t files = b.Bind(0x80000001, &at);
    const auto call = [&](uint32_t function, const Words& w, const std::string& text = "", uint32_t text_at = 0) {
        Bytes a(1100);
        std::memcpy(a.data(), w.data(), w.size() * 4), std::memcpy(&a[text_at], text.data(), text_at ? text.size() : 0);
        b.io.Receive(at, a.data(), (uint32_t)a.size(), false);
        b.Send({64, 0, 0x8000000A, 0, 1, 2, 3, 4, function, (uint32_t)a.size(), 0x80000, 8, 1, files});
    };
    call(255, {0x90000, 0x91000}), b.Answer();
    Check(!std::memcmp(&b.main[0x80000], "3000....", 8), "newer files: the version is the set's");
    const auto taken = [&](uint32_t function, uint32_t sema) { // two packets: "it lies there", and the call's own end
        const Words one = b.Answer(), two = b.Answer();
        Check(one[2] == 0x80000011 && two[2] == 0x80000008 && b.At(0x80000) == 1 && b.At(0x90000) == sema && b.At(0x90004) == function && b.At(0x90008) == 0x5555 && b.At(0x9000C) == 4, "newer files: how an answer comes, function " + std::to_string(function));
        return (int32_t)b.At(0x90010);
    };
    call(0, {77, 0x5555, 4, 1, 0}, "cdrom0:\\DATA\\BIG.BIN;1", 20);
    const int32_t f = taken(0, 77);
    call(4, {78, 0x5555, 4, (uint32_t)f, 4000, 0});
    const int32_t where = taken(4, 78);
    call(2, {79, 0x5555, 4, (uint32_t)f, 0x2000, 5000});
    const int32_t size = taken(2, 79);
    Check(f >= 3 && where == 4000 && size == 1000 && !std::memcmp(&b.main[0x2000], &big[4000], 1000), "newer files: open, go to, read: " + std::to_string(size));
    call(12, {80, 0x5555, 4, 0x6000}, "cdrom0:\\DATA\\BIG.BIN;1", 16);
    Check(taken(12, 80) == 0 && b.At(0x90014) == 0x6000 && b.At(0x90018 + 8) == 5000 && !b.At(0x6008), "newer files: facts about a name");
    call(1, {81, 0x5555, 4, (uint32_t)f});
    Check(taken(1, 81) == 0, "newer files: close");
    call(2, {82, 0x5555, 4, (uint32_t)f, 0x2000, 1});
    Check(taken(2, 82) == -9, "newer files: a closed file");
}

// The sound chip by itself: a voice, its end, the place that is watched, a stream; and through a module's transfer.
void TestSoundChip()
{
    constexpr uint32_t ON = 0x1A0, OFF = 0x1A4, ATTR = 0x19A, MIX = 0x198, ENDED = 0x340, SECOND = 0x400;
    const auto loud = [](iop::Spu2& s) { int most = 0; for (const int16_t v : s.out) most = std::max(most, std::abs((int)v)); s.out.clear(); return most; };
    const auto voice = [](iop::Spu2& s, uint32_t place, uint32_t n) { // everything a voice needs, on the second half
        const uint32_t v = SECOND + n * 16;
        s.Write(v, 0x3FFF), s.Write(v + 2, 0x3FFF), s.Write(v + 4, 0x1000), s.Write(v + 6, 0x000F), s.Write(v + 8, 0x1FC0);
        s.Write(SECOND + 0x1C0 + n * 12, (uint16_t)(place >> 16)), s.Write(SECOND + 0x1C2 + n * 12, (uint16_t)place);
        s.Write(SECOND + 0x188, 0xFFFF), s.Write(SECOND + 0x190, 0xFFFF), s.Write(SECOND + MIX, 0x0C00), s.Write(SECOND + ATTR, 0x8000), s.Write(0x788, 0x3FFF), s.Write(0x78A, 0x3FFF);
    };
    iop::Spu2 s;
    Bytes ram(2u << 20);
    // Two blocks, the first is where it goes back to, the second its end: 56 samples of 0x4000 each, without packing (shift 0: the 4 bits are the top ones).
    const uint8_t blocks[32] = {0x00, 0x04, 0x44, 0x44, 0x44, 0x44, 0x44, 0x44, 0x44, 0x44, 0x44, 0x44, 0x44, 0x44, 0x44, 0x44, 0x00, 0x03, 0x44, 0x44, 0x44, 0x44, 0x44, 0x44, 0x44, 0x44, 0x44, 0x44, 0x44, 0x44, 0x44, 0x44};
    std::memcpy(&ram[0x1000], blocks, 32);
    s.Write(SECOND + 0x1A8, 0), s.Write(SECOND + 0x1AA, 0x5000);
    Check(s.Transfer(1, ram.data(), 0x1000, 32, true) >= 32, "sound chip: a transfer takes time");
    Bytes back(2u << 20);
    s.Write(SECOND + 0x1A8, 0), s.Write(SECOND + 0x1AA, 0x5000), s.Transfer(1, back.data(), 0x40, 32, false);
    Check(!std::memcmp(&back[0x40], blocks, 32), "sound chip: its memory, and back");
    voice(s, 0x5000, 3);
    int64_t now = 100 * iop::Spu2::CYCLES;
    s.Run(now);
    Check(s.out.size() == 200 && loud(s) == 0, "sound chip: silent until a voice is on");
    s.Write(SECOND + ON, 1 << 3), s.Run(now += 20 * iop::Spu2::CYCLES);
    Check(!s.Read(SECOND + ENDED), "sound chip: the end isn't reached yet");
    s.Run(now += 480 * iop::Spu2::CYCLES);
    const int full = loud(s);
    // 0x4000 by the voice (nearly half), by the main volume (nearly half): 0x4000 * 0x7FFE/0x8000 * 0x7FFE/0x8000, the envelope is at its top
    Check(full > 0x3F00 && full <= 0x4000 && s.Read(SECOND + ENDED) == 1 << 3 && s.Read(SECOND + 3 * 16 + 10) > 0x7F00, "sound chip: a voice that goes round: " + std::to_string(full));
    s.Write(SECOND + OFF, 1 << 3), s.Run(now += 100 * iop::Spu2::CYCLES), s.out.clear(), s.Run(now += 10 * iop::Spu2::CYCLES);
    Check(loud(s) == 0 && s.Read(SECOND + 3 * 16 + 10) == 0, "sound chip: and is let go");
    // The same without "go back": it ends by itself. The watched place is its second block.
    int told = 0;
    s.interrupt = [&] { told++; };
    ram[0x1011] = 1, s.Write(SECOND + 0x1A8, 0), s.Write(SECOND + 0x1AA, 0x6000), s.Transfer(1, ram.data(), 0x1000, 32, true);
    voice(s, 0x6000, 5), s.Write(SECOND + 0x19C, 0), s.Write(SECOND + 0x19E, 0x6008), s.Write(SECOND + ATTR, 0x8040), s.Write(SECOND + ON, 1 << 5);
    s.Run(now += 20 * iop::Spu2::CYCLES);
    const int before = told;
    s.Run(now += 200 * iop::Spu2::CYCLES);
    Check(before == 0 && told == 1 && s.Read(0x7C2) == 8, "sound chip: the watched place, once: " + std::to_string(told));
    s.Write(SECOND + ATTR, 0x8000), s.out.clear(), s.Run(now += 50 * iop::Spu2::CYCLES);
    Check(!s.Read(0x7C2) && loud(s) == 0, "sound chip: a voice without a way back ends");
    // A stream on the first half, heard through the second: left 1000, right -1000.
    for (uint32_t n = 0; n < 1024; n++)
    {
        const int16_t v = n / 256 % 2 ? -1000 : 1000;
        std::memcpy(&ram[0x2000 + n * 2], &v, 2);
    }
    for (const uint32_t at : {0x760u, 0x762u, 0x76Cu, 0x76Eu, 0x790u, 0x792u}) // main volume and stream of the first, the other half's of the second
        s.Write(at, 0x3FFF);
    s.Write(ATTR, 0x8000), s.Write(MIX, 0x00C0), s.Write(SECOND + MIX, 0x000C), s.Write(0x1B0, 1);
    const int64_t takes = s.Transfer(0, ram.data(), 0x2000, 2048, true);
    s.Run(now += 100 * iop::Spu2::CYCLES);
    Check(takes == (512 - 128) * iop::Spu2::CYCLES && s.out.size() == 200 && s.out[198] > 990 && s.out[198] <= 1000 && s.out[199] < -990 && s.out[199] >= -1000, "sound chip: a stream: " + std::to_string(s.out[198]) + " " + std::to_string(s.out[199]));
    s.Run(now += 500 * iop::Spu2::CYCLES), s.out.clear(), s.Run(now += 10 * iop::Spu2::CYCLES);
    Check(loud(s) == 0, "sound chip: a stream that has ended is silent");

    // A module's transfer: its interrupt comes when it is through, and the samples lie in the chip.
    Module m("sounds");
    const uint32_t done = m.Here();
    m.Begin(), m.Go(m.log), m.End(1);
    const uint32_t start = m.Here();
    m.Data(0x80, {0x11112222, 0x33334444, 0x55556666, 0x77778888}), m.Begin();
    m.Number(A0, 0x28), m.Number(A1, 1), m.Place(A2, done), m.Number(A3, 0x5D), m.Call("intrman", 4), m.Number(A0, 0x28), m.Call("intrman", 6);
    m.Number(T0, 0xBF900400), m.Add({0xA50001A8, 0x24097000, 0xA50901AA}); // to 0x7000
    m.Number(T0, 0xBF801500), m.Place(T1, 0x80), m.Add({0xAD090000}), m.Number(T1, 0x00010004), m.Add({0xAD090004}), m.Number(T1, 0x01000201), m.Add({0xAD090008});
    m.Log(1), m.Number(A0, 1000), m.Call("thbase", 33), m.End(0);
    Bench b;
    Check(b.Load(m.File(start)) >= 32, "sound chip: a module starts");
    Same(b.List(), {1, 0x5D}, "sound chip: a module's transfer and its interrupt");
    b.io.chip.Write(SECOND + 0x1A8, 0), b.io.chip.Write(SECOND + 0x1AA, 0x7000);
    Check(b.io.chip.Read(SECOND + 0x1AC) == 0x2222 && b.io.chip.Read(SECOND + 0x1AC) == 0x1111, "sound chip: what a module sent");
    Clean(b, "sound chip");
}

// From the review of #375: what a hostile or careless module could do to the program that runs it.
void TestCareless()
{
    {   // numbers in bases that don't exist, then in some that do
        Module m("numbers");
        const uint32_t start = m.Here();
        m.Data(0x20, {0x007A7A31}); // "1zz"
        m.Begin();
        for (const uint32_t base : {100u, 37u, 1u, 36u, 10u})
            for (const uint32_t function : {36u, 38u})
                m.Place(A0, 0x20), m.Place(A1, 0x40), m.Number(A2, base), m.Call("sysclib", function), m.LogResult(), m.Load(A0, 0x40), m.Place(T0, 0x20), m.Add({0x00882023}), m.Go(m.log); // (its end, from the start)
        m.End(0);
        Bench b;
        Check(b.Load(m.File(start)) >= 32, "careless: a start");
        const uint32_t z = 36 * 36 + 35 * 36 + 35;
        Same(b.List(), {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, z, 3, z, 3, 1, 1, 1, 1}, "careless: numbers in odd bases");
        Clean(b, "careless numbers");
    }
    for (const auto& [count, over] : std::vector<std::pair<uint32_t, bool>>{{0xFFFFFFFFu, false}, {0u, false}, {0xFFFFFFFFu, true}})
    {   // a timer of 16 bits that is told to stand at -1, and goes round at every count, or only at its end; its handler asks to be called again
        Module m("timer");
        const uint32_t tick = m.Here();
        m.Add({0x3C080000 | LIST >> 16, 0x8D090000, 0, 0x25290004, 0xAD090000, 0x03E00008, 0x24020001}); // the list grows by a word; 1
        const uint32_t start = m.Here();
        m.Begin(), m.Number(A0, 1), m.Number(A1, 16), m.Number(A2, 1), m.Call("timrman", 4), m.Move(S0, V0);
        m.Move(A0, S0);
        if (over)
            m.Place(A1, tick), m.Number(A2, 0), m.Call("timrman", 21);
        else
            m.Number(A1, 1), m.Place(A2, tick), m.Number(A3, 0), m.Call("timrman", 20);
        m.Move(A0, S0), m.Call("timrman", 23), m.Move(A0, S0), m.Number(A1, count), m.Call("timrman", 9), m.End(0);
        Bench b;
        Check(b.Load(m.File(start), nullptr, "", 100000) >= 32, "careless: a timer starts");
        if (!over)
            b.List();
        b.Run(over ? 8 * 65536 * 3 : 8 * 128 * 200); // three times round; 200 times 128 of its cycles
        const uint32_t times = b.Memory(LIST, 1)[0] / 4;
        Check(over ? times == 4 : times > 150 && times <= 201, "careless: a timer that goes round at every count: " + std::to_string(times));
        Clean(b, "careless timer");
    }
    struct Near { uint32_t target, count; bool soon; };
    for (const Near& t : {Near{36864, 36800, true}, Near{0, 0xFFC0, true}, Near{16, 1000, false}})
    {   // a timer of 16 bits, shortly before its target; one without a target, shortly before its end; and one that has to pass its end before its short target
        Module m("nearly");
        const uint32_t tick = m.Here();
        m.Begin(), m.Go(m.log), m.End(0);
        const uint32_t start = m.Here();
        m.Begin(), m.Number(A0, 1), m.Number(A1, 16), m.Number(A2, 1), m.Call("timrman", 4), m.Move(S0, V0), m.Move(A0, S0);
        if (t.target)
            m.Number(A1, t.target), m.Place(A2, tick), m.Number(A3, 0xC1), m.Call("timrman", 20);
        else
            m.Place(A1, tick), m.Number(A2, 0xC1), m.Call("timrman", 21);
        m.Move(A0, S0), m.Call("timrman", 23), m.Move(A0, S0), m.Number(A1, t.count), m.Call("timrman", 9);
        m.Number(S1, 1000), m.Add({0x2631FFFF, 0x1620FFFE, 0}); // about 3,000 cycles
        m.Log(0xE0), m.End(0);
        Bench b;
        Check(b.Load(m.File(start)) >= 32, "careless: a timer that is nearly there");
        Same(b.List(), t.soon ? Words({0xC1, 0xE0}) : Words({0xE0, 0xC1}), "careless: a timer, target " + std::to_string(t.target) + ", at " + std::to_string(t.count));
        Clean(b, "careless: nearly there");
    }
    {   // packets to the main processor, more than it takes
        Module m("flood");
        const uint32_t start = m.Here();
        m.Begin(), m.Number(S1, 3000);
        const uint32_t again = m.Here();
        m.Place(A0, 0x40), m.Number(A1, 0x77), m.Number(A2, 1), m.Call("sifcmd", 15), m.Add({0x2631FFFF});
        m.Add({0x16200000 | ((again - m.Here() - 4) / 4 & 0xFFFF), 0}), m.Log(9), m.End(0);
        Bench b;
        b.io.Receive(0x140000, m.File(start).data(), 0, false);
        const Bytes f = m.File(start);
        b.io.Receive(0x140000, f.data(), (uint32_t)f.size(), false);
        uint32_t at;
        const uint32_t service = b.Bind(0x80000006, &at), a[2] = {0x140000, 0};
        b.io.Receive(at, a, 8, false), b.Send({64, 0, 0x8000000A, 0, 1, 2, 3, 4, 6, 512, 0x80000, 8, 1, service});
        b.Run(20000000);
        Check(b.io.to_main.size() == 1024 && b.io.flooded, "careless: a flood of packets is cut off: " + std::to_string(b.io.to_main.size()));
        Same(b.List(), {9}, "careless: the module that sent them goes on");
    }
    {   // the picture's pause again and again while nobody answers: the calls that wait are counted too. And one handler ends before the next begins.
        Module m("pauses");
        const uint32_t handler[2] = {m.Here(), 0};
        m.Begin(), m.Log(0xA0), m.Number(T0, 3000), m.Add({0x2508FFFF, 0x1500FFFE, 0}), m.Log(0xA1), m.End(1);
        const uint32_t second = m.Here();
        m.Begin(), m.Log(0xB0), m.Log(0xB1), m.End(1);
        const uint32_t start = m.Here();
        m.Begin();
        m.Number(A0, 0), m.Number(A1, 1), m.Place(A2, handler[0]), m.Number(A3, 0), m.Call("vblank", 8);
        m.Number(A0, 0), m.Number(A1, 2), m.Place(A2, second), m.Number(A3, 0), m.Call("vblank", 8), m.End(0);
        Bench b;
        Check(b.Load(m.File(start)) >= 32, "careless: pauses");
        b.io.HalfPicture(), b.Run(1000000);
        const Words one = b.List();
        Check(one == Words({0xA0, 0xA1, 0xB0, 0xB1}) || one == Words({0xB0, 0xB1, 0xA0, 0xA1}), "careless: one handler after the other:" + Shown(one));
        for (int n = 0; n < 3000; n++)
            b.io.HalfPicture();
        b.Run(200000000);
        const uint32_t words = b.Memory(LIST, 1)[0] / 4;
        Check(words >= 2000 && words <= 1024 * 2 + 4, "careless: calls that wait are cut off: " + std::to_string(words));
    }
    {   // the first module of a program that has run for an hour: the sound chip doesn't work the hour out
        Module m("late");
        const uint32_t start = m.Here();
        m.Begin(), m.Log(1), m.End(0);
        Bench b;
        b.now = 3600 * 294912000ll, b.io.Run(b.now);
        Check(b.Load(m.File(start)) >= 32, "careless: a late module");
        Check(b.io.chip.worked_out < 1000, "careless: the sound chip starts now: " + std::to_string(b.io.chip.worked_out));
    }
}

// The sound chip's sums, against the public description (psx-spx) written down once more here, in the plainest way.
struct Chip
{
    static constexpr uint32_t SECOND = 0x400;
    iop::Spu2 s;
    Bytes ram = Bytes(2u << 20);
    int64_t now = 0;
    void Put(uint32_t words, const Bytes& data)
    {
        std::copy(data.begin(), data.end(), ram.begin());
        s.Write(SECOND + 0x1A8, (uint16_t)(words >> 16)), s.Write(SECOND + 0x1AA, (uint16_t)words), s.Transfer(1, ram.data(), 0, (uint32_t)data.size(), true);
    }
    void Voice(uint32_t n, uint32_t place, uint16_t pitch = 0x1000, uint16_t adsr1 = 0x000F, uint16_t adsr2 = 0x1FC0) // on the second half, as loud as it goes, both sides
    {
        const uint32_t v = SECOND + n * 16;
        s.Write(v, 0x3FFF), s.Write(v + 2, 0x3FFF), s.Write(v + 4, pitch), s.Write(v + 6, adsr1), s.Write(v + 8, adsr2);
        s.Write(SECOND + 0x1C0 + n * 12, (uint16_t)(place >> 16)), s.Write(SECOND + 0x1C2 + n * 12, (uint16_t)place);
        s.Write(SECOND + 0x188, 0xFFFF), s.Write(SECOND + 0x190, 0xFFFF), s.Write(SECOND + 0x198, 0x0C00), s.Write(SECOND + 0x19A, 0x8000), s.Write(0x788, 0x3FFF), s.Write(0x78A, 0x3FFF);
    }
    void On(uint32_t voices) { s.Write(SECOND + 0x1A0, (uint16_t)voices); }
    std::vector<int16_t> Play(int pairs)
    {
        s.out.clear(), s.Run(now += pairs * iop::Spu2::CYCLES);
        return std::exchange(s.out, {});
    }
    uint32_t Level(uint32_t n) { return s.Read(SECOND + n * 16 + 10); }
};
Bytes SoundBlock(int shift, int way, int marks, uint32_t seed)
{
    Bytes b = {(uint8_t)(shift | way << 4), (uint8_t)marks};
    for (int n = 0; n < 14; n++)
        b.push_back((uint8_t)((seed = seed * 1103515245 + 12345) >> 16));
    return b;
}
void TestSoundSums()
{
    // How samples are packed: every way to foretell, and the shifts that count as 9.
    for (const auto& [shift, way] : std::vector<std::pair<int, int>>{{4, 0}, {4, 1}, {5, 2}, {5, 3}, {6, 4}, {13, 1}, {14, 2}, {15, 0}, {12, 0}})
    {
        const Bytes one = SoundBlock(shift, way, 4, 7 + way), two = SoundBlock(shift, way, 3, 99 + way);
        Bytes both = one;
        both.insert(both.end(), two.begin(), two.end());
        Chip c;
        c.Put(0x5000, both), c.Voice(0, 0x5000), c.On(1);
        const std::vector<int16_t> got = c.Play(50);
        constexpr double FIRST[5] = {0, 60, 115, 98, 122}, SECOND_[5] = {0, 0, -52, -55, -60};
        double before = 0, further = 0;
        int far = 0, loudest = 0;
        for (int n = 0; n < 49; n++) // (the first is heard one later: it is what the straight line begins with)
        {
            const uint8_t byte = both[(size_t)(n / 28 * 16 + 2 + n % 28 / 2)];
            const int bits = n & 1 ? byte >> 4 : byte & 15, real = shift > 12 ? 9 : shift;
            const double now = std::clamp(std::floor((bits > 7 ? bits - 16 : bits) * 4096.0 / (1 << real)) + std::floor((before * FIRST[way] + further * SECOND_[way] + 32) / 64), -32768.0, 32767.0);
            further = before, before = now;
            if (n > 3) // (it takes three to come up)
                far = std::max(far, std::abs(got[(size_t)(n + 1) * 2] - (int)now));
            loudest = std::max(loudest, std::abs((int)now));
        }
        Check(far <= 3 + loudest / 5000 && loudest > 5, "sound sums: way " + std::to_string(way) + ", shift " + std::to_string(shift) + ": " + std::to_string(far) + " off, loudest " + std::to_string(loudest));
    }
    // Falling: how loud a voice is so many samples after it is let go, for both kinds, and in its third part.
    Bytes steady(16, 0x44);
    steady[0] = 0, steady[1] = 7;
    for (const int how : {0, 1, 2, 3})
    {
        Chip c;
        const bool bends = how & 1, held = how & 2; // (rate 11: a step of 8 at every sample; the bent one is that part of what is left)
        c.Put(0x5000, steady), c.Voice(0, 0x5000, 0x1000, 0x000F, held ? (uint16_t)(0x4000 | (bends ? 0x8000 : 0) | 11 << 8) : (uint16_t)(0x1FC0 | 11 | (bends ? 32 : 0))), c.On(1);
        c.Play(held ? 10 : 100);
        if (!held)
            c.s.Write(Chip::SECOND + 0x1A4, 1);
        double level = c.Level(0);
        const double from = level;
        c.Play(1000);
        for (int n = 0; n < 1000; n++)
            level += bends ? std::floor(-8 * level / 32768) : -8;
        Check(from > 32000 && std::abs(level - c.Level(0)) < 20, std::string("sound sums: falling, ") + (bends ? "bent" : "straight") + (held ? ", held: " : ", let go: ") + std::to_string(c.Level(0)) + ", not " + std::to_string(level));
    }
    // A voice whose speed follows the one before it: that one stands at 0x4000, so this one runs half as fast again.
    for (const bool follows : {false, true})
    {
        Chip c;
        Bytes sound = steady;
        for (int n = 0; n < 40; n++)
            sound.insert(sound.end(), steady.begin(), steady.end()), sound[sound.size() - 15] = n == 39 ? 1 : 0; // 40 blocks, then its end
        sound[1] = 7;
        c.Put(0x5000, sound), c.Voice(2, 0x5000), c.Voice(3, 0x5008), c.s.Write(Chip::SECOND + 0x180, follows ? 8 : 0), c.On(4 | 8);
        int n = 0;
        while (n < 3000 && !(c.s.Read(Chip::SECOND + 0x340) & 8))
            c.Play(1), n++;
        Check(std::abs(n - (follows ? 39 * 28 * 2 / 3 : 39 * 28)) < 12, "sound sums: speed by the voice before: " + std::to_string(n));
    }
    // Which side hears what, through which half.
    for (int how = 0; how < 6; how++)
    {
        Chip c;
        c.Put(0x5000, steady), c.Voice(0, 0x5000);
        if (how < 2)
            c.s.Write(Chip::SECOND + (how ? 0x188 : 0x190), 0); // the voice only right, only left
        else if (how < 4)
            c.s.Write(Chip::SECOND + 0x198, how == 2 ? 0x0800 : 0x0400); // all voices only left, only right
        else if (how == 4)
            c.s.Write(Chip::SECOND + 0x19A, 0); // the half is off
        else
            c.s.Write(0x788, 0x1FFF), c.s.Write(Chip::SECOND + 2, 0x1FFF); // half as loud: all of the left, the voice on the right
        c.On(1);
        const std::vector<int16_t> got = c.Play(100);
        const int left = got[198], right = got[199], full = 0x3FF0;
        const int want[6][2] = {{full, 0}, {0, full}, {full, 0}, {0, full}, {0, 0}, {full / 2, full / 2}};
        Check(std::abs(left - want[how][0]) < 40 && std::abs(right - want[how][1]) < 40, "sound sums: sides, " + std::to_string(how) + ": " + std::to_string(left) + ", " + std::to_string(right));
    }
    // What the second half takes from the first: a stream, left 1000, right -1000.
    for (int how = 0; how < 4; how++)
    {
        Chip c;
        for (uint32_t n = 0; n < 1024; n++)
        {
            const int16_t v = n / 256 % 2 ? -1000 : 1000;
            std::memcpy(&c.ram[n * 2], &v, 2);
        }
        for (const uint32_t at : {0x760u, 0x762u, 0x76Cu, 0x76Eu, 0x788u, 0x78Au, 0x790u, 0x792u})
            c.s.Write(at, 0x3FFF);
        if (how > 1)
            c.s.Write(how == 2 ? 0x790 : 0x792, 0x1FFF); // the left, the right half as loud
        c.s.Write(0x19A, 0x8000), c.s.Write(0x198, 0x00C0), c.s.Write(Chip::SECOND + 0x19A, 0x8000), c.s.Write(Chip::SECOND + 0x198, how == 0 ? 0x0008 : how == 1 ? 0x0004 : 0x000C), c.s.Write(0x1B0, 1);
        c.s.Transfer(0, c.ram.data(), 0, 2048, true);
        const std::vector<int16_t> got = c.Play(100);
        const int want[4][2] = {{1000, 0}, {0, -1000}, {500, -1000}, {1000, -500}};
        Check(std::abs(got[198] - want[how][0]) < 10 && std::abs(got[199] - want[how][1]) < 10, "sound sums: from the other half, " + std::to_string(how) + ": " + std::to_string(got[198]) + ", " + std::to_string(got[199]));
    }
    // A voice begins: where it goes back to is its start, until a mark or the program says otherwise. What was there before counts no more.
    {
        Chip c;
        Bytes round = steady;
        round[1] = 3; // its end, "go back", but no mark where to
        c.Put(0x5000, round), c.Voice(0, 0x5000);
        c.s.Write(Chip::SECOND + 0x1C4, 0), c.s.Write(Chip::SECOND + 0x1C6, 0x7000), c.On(1); // (an old place, where nothing lies)
        c.Play(500);
        const std::vector<int16_t> got = c.Play(10);
        Check(got[18] > 0x3F00, "sound sums: a voice without a mark goes back to its start: " + std::to_string(got[18]));
    }
}
} // namespace

void TestModulesRun()
{
    TestLinks();
    TestThreads();
    TestService();
    TestInterrupts();
    TestBroken();
    TestDrive();
    TestSoundChip();
    TestCareless();
    TestSoundSums();
}

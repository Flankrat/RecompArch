// SPDX-License-Identifier: GPL-3.0-or-later
// Starting a program: into memory, its wishes for system functions filled in, first thread, off it goes.
#include "lv2.h"

#include <algorithm>
#include <map>
#include <set>

namespace ps3::lv2
{
Options g_options;
void Log(const std::string& text)
{
    if (g_options.log) g_options.log(text);
}
void TellPlayer(const std::string& title, const std::string& text)
{
    Log("told the player: " + title + ": " + text);
    if (g_options.notice) g_options.notice(title, text);
}
// lv2_threads.cpp
void Threads_SetTls(uint32_t address, uint32_t file_size, uint32_t size);
void Threads_AfterCall();
Outcome Threads_Run();
// lv2_fault.cpp
bool Fault_Start();

namespace
{
constexpr uint32_t kTypeTls = 7, kTypeProcess = 0x60000001, kTypeParameters = 0x60000002, kParametersMagic = 0x1B434CEC, kProcessMagic = 0x13BCC5F6;
constexpr uint32_t kDescriptors = 0xFFF00000; // where the descriptors of our system functions lie
constexpr uint32_t kCallCost = 200;           // what a system call takes, in instructions (unsettled)

std::map<uint32_t, Function> s_calls;
std::map<std::pair<std::string, uint32_t>, Function> s_library;
struct Native
{
    std::string library;
    uint32_t id;
    Function function; // nullptr: not there yet
};
std::vector<Native> s_natives; // by the place of their address
std::set<std::string> s_missing;

std::string Hex(uint32_t v)
{
    char t[16];
    std::snprintf(t, sizeof t, "%08X", v);
    return t;
}
void Missing(const std::string& what)
{
    if (s_missing.insert(what).second) Log("not there yet: " + what);
}

// A system function, whatever addresses the program gave it
void Do(Function f, Ppu& c)
{
    const uint64_t stack = c.r[1], toc = c.r[2], lr = c.lr;
    const uint32_t next = c.next;
    try
    {
        f(c);
    }
    catch (const BadAddress&)
    {
        c.r[1] = stack, c.r[2] = toc, c.lr = lr, c.next = next; // (it may have been about to call the program)
        AnswerError(c, kBadAddress);
    }
}

void SystemCall(Ppu& c)
{
    c.budget -= kCallCost;
    const uint32_t number = uint32_t(c.r[11]);
    const auto f = s_calls.find(number);
    if (f == s_calls.end())
    {
        Missing("system call " + std::to_string(number));
        AnswerError(c, kNotThere);
    }
    else Do(f->second, c);
    Threads_AfterCall();
}
void NativeCall(Ppu& c)
{
    const uint32_t place = (c.next - kPpuNativeFirst) / 4;
    c.budget -= kCallCost;
    if (place < s_natives.size() && s_natives[place].function) Do(s_natives[place].function, c);
    else
    {
        Missing(place < s_natives.size() ? s_natives[place].library + " " + Hex(s_natives[place].id) : "a jump to nowhere");
        AnswerError(c, kNotThere);
    }
    Threads_AfterCall();
    PPU_RETURN
}
void Fault(Ppu&, uint32_t address, PpuFault fault)
{
    EndProgram(End::Fault, 0, (fault == PpuFault::Trap ? "The program stopped itself (trap) at " : "The program ran into something that isn't an instruction at ") + Hex(address));
}

void ProcessExit(Ppu& c) { EndProgram(End::Exited, int32_t(c.r[3]), ""); }
void ProcessId(Ppu& c) { Answer(c, 1); }

// The list of wanted functions: for each library its name, the functions' numbers and the places their descriptors' addresses go
bool FillImports(uint32_t at, uint32_t end)
{
    while (at < end)
    {
        if (!Memory_Usable(at, 0x2C)) return false;
        const uint32_t size = Read<uint8_t>(at), count = Read<uint16_t>(at + 6);
        if (size < 0x1C) return false;
        const std::string library = ReadText(Read<uint32_t>(at + 0x10), 64);
        const uint32_t numbers = Read<uint32_t>(at + 0x14), places = Read<uint32_t>(at + 0x18);
        if (!Memory_Usable(numbers, 4 * count) || !Memory_Usable(places, 4 * count) || s_natives.size() + count > 0xC000) return false;
        for (uint32_t k = 0; k < count; k++)
        {
            const uint32_t id = Read<uint32_t>(numbers + 4 * k), n = uint32_t(s_natives.size());
            const auto f = s_library.find({ library, id });
            if (f == s_library.end()) Log("wanted, not there yet: " + library + " " + Hex(id));
            s_natives.push_back({ library, id, f == s_library.end() ? nullptr : f->second });
            Write<uint32_t>(kDescriptors + 8 * n, kPpuNativeFirst + 4 * n);
            Write<uint32_t>(kDescriptors + 8 * n + 4, 0);
            Write<uint32_t>(places + 4 * k, kDescriptors + 8 * n);
        }
        at += size;
    }
    return true;
}

Outcome Refuse(const std::string& why)
{
    Outcome o;
    o.end = End::NotReadable;
    o.message = why;
    return o;
}
} // namespace

uint32_t NativeDescriptor(Function f)
{
    uint32_t n = 0;
    while (n < s_natives.size() && s_natives[n].function != f) n++;
    if (n == s_natives.size())
    {
        s_natives.push_back({ "", 0, f });
        Write<uint32_t>(kDescriptors + 8 * n, kPpuNativeFirst + 4 * n);
        Write<uint32_t>(kDescriptors + 8 * n + 4, 0);
    }
    return kDescriptors + 8 * n;
}
void AddCalls(std::initializer_list<Call> calls)
{
    for (const Call& c : calls) s_calls[c.number] = c.function;
}
void AddLibrary(std::initializer_list<LibraryFunction> functions)
{
    for (const LibraryFunction& f : functions) s_library[{ f.library, f.id }] = f.function;
}

Outcome RunProgram(const std::vector<uint8_t>& file, const Options& options)
{
    g_options = options;
    ProgramFile p;
    if (const ReadResult r = ReadProgram(file.data(), file.size(), p); !r) return Refuse(r.message);
    if (p.kind != FileKind::PpuProgram) return Refuse("This is a part of a PlayStation 3 program, not one that can be started.");
    if (!Memory_Start() || !Fault_Start()) return Refuse("Not enough address space for the console's memory.");
    int priority = 1001;
    uint32_t stack = 0x10000, imports = 0, imports_end = 0;
    if (!Memory_Take(kDescriptors, 0x80000)) return Refuse("Not enough memory.");
    for (const Segment& s : p.segments)
    {
        if (s.type != kSegmentLoad || s.memory_size == 0) continue;
        if (s.address >= kProgramEnd || s.memory_size > kProgramEnd - s.address) return Refuse("This program lies where the console keeps other things.");
        if (!Memory_Take(uint32_t(s.address), uint32_t(s.memory_size))) return Refuse("Not enough memory for the program.");
        std::memcpy(g_memory + s.address, file.data() + s.file_offset, size_t(s.file_size));
    }
    for (const Segment& s : p.segments)
    {
        const uint32_t at = uint32_t(s.address);
        if (s.type == kTypeTls && s.memory_size)
        {
            if (s.memory_size > 0x100000 || s.file_size > s.memory_size || !Memory_Usable(at, s.file_size)) return Refuse("This program is damaged: its thread-local variables.");
            Threads_SetTls(at, uint32_t(s.file_size), uint32_t(s.memory_size));
        }
        if (s.type == kTypeProcess && s.file_size >= 0x18 && Memory_Usable(at, 0x18) && Read<uint32_t>(at + 4) == kProcessMagic)
        {
            priority = std::clamp(Read<int32_t>(at + 0x10), 0, 3071);
            const uint32_t wish = Read<uint32_t>(at + 0x14);
            // small numbers are names for sizes: 0x10 is 32 KiB and so on up to 0x70 for 1 MiB
            static constexpr uint32_t kSizes[] = { 0x10000, 0x8000, 0x10000, 0x18000, 0x20000, 0x40000, 0x80000, 0x100000 };
            stack = wish <= 0x70 ? kSizes[wish >> 4] : std::min(wish, 0x800000u);
        }
        if (s.type == kTypeParameters && s.file_size >= 0x20 && Memory_Usable(at, 0x20) && Read<uint32_t>(at + 4) == kParametersMagic)
        {
            imports = Read<uint32_t>(at + 0x18);
            imports_end = Read<uint32_t>(at + 0x1C);
        }
    }
    AddCalls({ { 1, ProcessId } });
    AddLibrary({ { "sysPrxForUser", 0xE6F2C1E7, ProcessExit } });
    Memory_AddCalls();
    Threads_Start();
    Sync_Start();
    Spu_Start();
    Files_Start();
    Pads_Start();
    Audio_Start();
    Net_Start();
    Keyboard_Start();
    Graphics_Start();
    Modules_Start();
    Pictures_Start();
    Saves_Start();
    Basics_Start();
    NothingThere_Start();
    Dialogs_Start();
    Game_Start();
    if (!FillImports(imports, imports_end)) return Refuse("This program is damaged: its list of system functions.");
    g_ppu_system_call = SystemCall;
    g_ppu_native = NativeCall;
    g_ppu_fault = Fault;

    Thread* const main = NewThread(p.entry, p.toc, 0, priority, stack, false, "main");
    if (!main) return Refuse("Not enough memory.");
    // argc and argv: texts and 64-bit pointers to them, at the bottom of a page of their own
    constexpr uint32_t arguments = kDescriptors + 0x80000 - 0x10000;
    uint32_t text = arguments + 0x1000, count = 0;
    for (const std::string& a : options.arguments)
    {
        if (count == 500 || text + a.size() + 1 > arguments + 0x10000) break;
        std::memcpy(g_memory + text, a.c_str(), a.size() + 1);
        Write<uint64_t>(arguments + 8 * count++, text);
        text += uint32_t(a.size()) + 1;
    }
    main->c.r[3] = count;
    main->c.r[4] = arguments;
    Outcome o = Threads_Run();
    Files_End(o.end == End::Exited && !o.stopped, uint64_t(o.guest_seconds * double(kUnitsPerSecond)));
    o.missing.assign(s_missing.begin(), s_missing.end());
    return o;
}
} // namespace ps3::lv2

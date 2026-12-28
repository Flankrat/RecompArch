// SPDX-License-Identifier: GPL-3.0-or-later
// cellGcmSys (commands to the graphics processor, which picture is shown) and the video part of cellSysutil.
// Functions and structures from PSL1GHT's rsx/gcm_sys.h and sysutil/video.h (MIT).
//
// The graphics processor looks for new commands every 20 microseconds of guest time; a picture is shown
// at the next of 59.94 beats a second. So all of it happens at the same guest time on every PC.
#include "../lv2/lv2.h"
#include "../rsx/rsx.h"

#include <algorithm>
#include <deque>
#include <map>

namespace ps3::lv2
{
namespace
{
constexpr uint32_t kMegabyte = 0x100000;
constexpr uint32_t kContext = rsx::kSystem + 0x50000, kTables = rsx::kSystem + 0x60000, kDisplayInfo = rsx::kSystem + 0x70000;
constexpr uint32_t kFirstCommands = 0x1000, kPart = 0x8000; // the program's command memory is used in parts of 32 KiB
constexpr uint64_t kLook = 20; // microseconds
constexpr uint32_t kFailure = kInvalid; // (the library's own error numbers are unsettled)

bool s_started = false;
uint32_t s_io_address = 0, s_command_size = 0, s_io_size = 0;
uint32_t s_context_at = 0;    // where the program keeps the address of the list it writes commands to
std::map<uint32_t, uint32_t> s_mapped; // offset and size of what the program opened itself
uint32_t s_reserved = 0;
struct Buffer
{
    uint32_t offset = 0, pitch = 0, width = 0, height = 0;
};
Buffer s_buffers[8];
uint32_t s_status = 1;        // 0: the picture asked for is on the screen
int s_waiting = -1, s_shown = 0;
bool s_beat = true;           // pictures change with the beat, or at once
uint64_t s_first_beat = 0, s_beats = 0;
int64_t s_last_shown = 0;

// ---- the program's own functions for beats and pictures: they run on a thread of ours
enum Handler { kBeat, kPicture, kHandlers };
uint32_t s_handlers[kHandlers] = {};
std::deque<Handler> s_calls;
WaitList s_caller;
bool s_has_thread = false;
void CallHandlers(Ppu& c)
{
    for (;;)
    {
        while (s_calls.empty()) Wait(s_caller, kNever);
        const Handler h = s_calls.front();
        s_calls.pop_front();
        if (s_handlers[h]) CallProgram(c, s_handlers[h], { 1 });
    }
}
void Tell(Handler h)
{
    if (!s_handlers[h] || s_calls.size() > 8) return;
    s_calls.push_back(h);
    if (!s_caller.empty()) Wake(*s_caller.front());
}
uint32_t SetHandler(Handler h, uint32_t function)
{
    s_handlers[h] = function;
    if (function && !s_has_thread)
    {
        Thread* const t = NewThread(Read<uint32_t>(NativeDescriptor(CallHandlers)), 0, 0, 0, 0x10000, false, "graphics handlers");
        if (!t) return kNoMemory;
        t->ours = true;
        s_has_thread = true;
    }
    return kOk;
}
uint32_t SetBeatHandler(uint32_t function) { return SetHandler(kBeat, function); }
uint32_t SetPictureHandler(uint32_t function) { return SetHandler(kPicture, function); }

// ---- showing pictures
int64_t Microseconds() { return int64_t(Now() / (kUnitsPerSecond / 1'000'000)); }
void ShowNow()
{
    const Buffer& b = s_buffers[s_waiting];
    s_shown = s_waiting;
    s_waiting = -1;
    s_status = 0;
    s_last_shown = Microseconds();
    if (g_options.picture && b.width && b.height && b.offset < rsx::kLocalSize && b.width <= 4096 && b.height <= 4096
        && uint64_t(b.pitch) * (b.height - 1) + b.width * 4 <= rsx::kLocalSize - b.offset)
        g_options.picture(g_memory + rsx::kLocal + b.offset, int(b.width), int(b.height), int(b.pitch));
    Tell(kPicture);
}
bool Show(uint32_t buffer)
{
    if (s_waiting >= 0) return false;
    s_waiting = int(buffer & 7);
    if (!s_beat) ShowNow();
    return true;
}
bool AllShown() { return s_waiting < 0; }

void Look()
{
    if (!s_started) return;
    rsx::Run();
    At(Now() + kLook * (kUnitsPerSecond / 1'000'000), Look);
}
void Beat()
{
    if (!s_started) return;
    s_beats++;
    if (s_waiting >= 0) ShowNow();
    Tell(kBeat);
    const uint64_t n = s_beats + 1; // the n-th beat comes after n * 1001 / 60000 seconds
    At(s_first_beat + n / 60000 * (1001 * kUnitsPerSecond) + n % 60000 * 1001 * (kUnitsPerSecond / 100) / 600, Beat);
}

// ---- commands into the program's list
// The part is full: a jump to the next one, once the graphics processor is done with everything before
uint32_t NextPart(uint32_t context)
{
    const uint32_t begin = Read<uint32_t>(context), current = Read<uint32_t>(context + 8);
    uint32_t offset;
    if (!rsx::OffsetOf(begin, offset) || !Memory_Usable(current, 4)) return kFailure;
    uint32_t next = offset / kPart * kPart + kPart;
    if (next + kPart > s_command_size) next = kFirstCommands;
    Write<uint32_t>(current, 0x20000000 | next);
    Write<uint32_t>(rsx::kControl, next);
    while (Read<uint32_t>(rsx::kControl + 4) != next) Sleep(After(30));
    Write<uint32_t>(context, s_io_address + next);
    Write<uint32_t>(context + 4, s_io_address + next / kPart * kPart + kPart - 4);
    Write<uint32_t>(context + 8, s_io_address + next);
    return kOk;
}
uint32_t PartFull(uint32_t context, uint32_t) { return NextPart(context); }
uint32_t Command(uint32_t context, uint32_t what, uint32_t value)
{
    if (!Memory_Usable(context, 16)) return kFailure;
    if (Read<uint32_t>(context + 8) + 8 > Read<uint32_t>(context + 4))
        if (const uint32_t e = NextPart(context)) return e;
    const uint32_t at = Read<uint32_t>(context + 8);
    Write<uint32_t>(at, 1 << 18 | what);
    Write<uint32_t>(at + 4, value);
    Write<uint32_t>(context + 8, at + 8);
    return kOk;
}

// The tables a program may read to turn addresses into offsets by itself: for each MiB the MiB on the other side
void WriteTables()
{
    for (uint32_t k = 0; k < 4096; k++) Write<uint16_t>(kTables + 2 * k, 0xFFFF);
    for (uint32_t k = 0; k < 512; k++) Write<uint16_t>(kTables + 0x4000 + 2 * k, 0xFFFF);
    for (uint32_t address = 0; address < rsx::kLocal; address += kMegabyte)
        if (uint32_t offset; rsx::OffsetOf(address, offset))
        {
            Write<uint16_t>(kTables + 2 * (address / kMegabyte), uint16_t(offset / kMegabyte));
            Write<uint16_t>(kTables + 0x4000 + 2 * (offset / kMegabyte), uint16_t(address / kMegabyte));
        }
}

uint32_t Init(uint32_t answer, uint32_t command_size, uint32_t io_size, uint32_t io_address)
{
    if (s_started) return kFailure;
    if (io_address % kMegabyte || io_size % kMegabyte || io_size == 0 || command_size < 2 * kPart || command_size > io_size || !Memory_Usable(io_address, io_size)) return kFailure;
    if (!Memory_Take(rsx::kLocal, rsx::kLocalSize) || !Memory_Take(rsx::kSystem, rsx::kSystemSize)) return kNoMemory;
    s_io_address = io_address;
    s_io_size = io_size;
    s_command_size = command_size / kPart * kPart;
    rsx::Reset();
    rsx::MapMain(0, io_address, io_size);
    WriteTables();
    rsx::g_show = Show;
    rsx::g_all_shown = AllShown;
    rsx::g_clock = [] { return Now() * 5 / 8; };
    Write<uint32_t>(rsx::kControl, kFirstCommands);
    Write<uint32_t>(rsx::kControl + 4, kFirstCommands);
    Write<uint32_t>(rsx::kControl + 8, 0xFFFFFFFF);
    Write<uint32_t>(kContext, io_address + kFirstCommands);
    Write<uint32_t>(kContext + 4, io_address + kPart - 4);
    Write<uint32_t>(kContext + 8, io_address + kFirstCommands);
    Write<uint32_t>(kContext + 12, NativeDescriptor(LV2_CALL(PartFull)));
    Write<uint32_t>(answer, kContext);
    s_context_at = answer;
    s_mapped.clear();
    s_reserved = 0;
    s_started = true;
    s_first_beat = Now();
    At(s_first_beat + 1001 * (kUnitsPerSecond / 100) / 600, Beat);
    Look();
    return kOk;
}
uint32_t Configuration(uint32_t at)
{
    if (!Memory_Usable(at, 24)) return kFailure;
    Write<uint32_t>(at, rsx::kLocal);
    Write<uint32_t>(at + 4, s_io_address);
    Write<uint32_t>(at + 8, rsx::kLocalSize);
    Write<uint32_t>(at + 12, s_io_size);
    Write<uint32_t>(at + 16, 650'000'000); // memory and processor clock in Hz
    Write<uint32_t>(at + 20, 500'000'000);
    return kOk;
}
void ControlRegister(Ppu& c) { Answer(c, rsx::kControl); }
void LabelAddress(Ppu& c) { Answer(c, rsx::kLabels + (uint32_t(c.r[3]) & 255) * 16); }
void ReportAddress(Ppu& c) { Answer(c, rsx::kReports + (uint32_t(c.r[3]) & 2047) * 16); }
uint32_t AddressToOffset(uint32_t address, uint32_t answer)
{
    uint32_t offset;
    if (!Memory_Usable(answer, 4) || !rsx::OffsetOf(address, offset)) return kFailure;
    Write<uint32_t>(answer, offset);
    return kOk;
}
uint32_t OffsetToAddress(uint32_t offset, uint32_t answer)
{
    const uint32_t address = rsx::Address(0xFEED0001, offset, 1);
    if (!address) return kFailure;
    Write<uint32_t>(answer, address);
    return kOk;
}
uint32_t MapAt(uint32_t address, uint32_t offset, uint32_t size)
{
    if (address % kMegabyte || offset % kMegabyte || size % kMegabyte || size == 0 || uint64_t(offset) + size > 512ull * kMegabyte || !Memory_Usable(address, size)) return kFailure;
    for (uint32_t k = 0; k < size; k += kMegabyte)
        if (uint32_t o; rsx::OffsetOf(address + k, o) || rsx::Address(0xFEED0001, offset + k, 1)) return kFailure;
    rsx::MapMain(offset, address, size);
    s_mapped[offset] = size;
    WriteTables();
    return kOk;
}
uint32_t MapWithFlags(uint32_t address, uint32_t offset, uint32_t size, uint32_t) { return MapAt(address, offset, size); }
uint32_t UnmapOffset(uint32_t offset)
{
    const auto m = s_mapped.find(offset);
    if (m == s_mapped.end()) return kFailure;
    for (uint32_t k = 0; k < m->second; k += kMegabyte) rsx::UnmapMain(offset + k);
    s_mapped.erase(m);
    WriteTables();
    return kOk;
}
uint32_t UnmapAddress(uint32_t address)
{
    uint32_t offset;
    return address < rsx::kLocal && rsx::OffsetOf(address, offset) ? UnmapOffset(offset) : kFailure;
}
uint32_t MapLocal(uint32_t address, uint32_t size) // the RSX's own memory lies there from the start
{
    Write<uint32_t>(address, rsx::kLocal);
    Write<uint32_t>(size, rsx::kLocalSize);
    return kOk;
}
constexpr uint32_t kMostMapped = 256 * kMegabyte; // (unsettled)
void MostMapped(Ppu& c) { Answer(c, kMostMapped - s_reserved); }
uint32_t Reserve(uint32_t size)
{
    if (size % kMegabyte || size > kMostMapped - s_reserved) return kFailure;
    s_reserved += size;
    return kOk;
}
uint32_t Unreserve(uint32_t size)
{
    if (size % kMegabyte || size > s_reserved) return kFailure;
    s_reserved -= size;
    return kOk;
}
// The program has written commands somewhere else and goes back to the list it got from Init
void DefaultList(Ppu& c)
{
    if (s_context_at) Write<uint32_t>(s_context_at, kContext);
    AnswerError(c, kOk);
}
void TimeStamp(Ppu& c) { Answer(c, Read<uint64_t>(rsx::kReports + (uint32_t(c.r[3]) & 2047) * 16)); }
void Report(Ppu& c) { Answer(c, Read<uint32_t>(rsx::kReports + (uint32_t(c.r[4]) & 2047) * 16 + 8)); }
bool OwnReports(uint32_t place) // reports can also lie in the program's memory
{
    if (place == 1) Log("graphics, not there yet: reports in the program's memory");
    return place == 0;
}
void ReportIn(Ppu& c) { Answer(c, OwnReports(uint32_t(c.r[4])) ? Read<uint32_t>(rsx::kReports + (uint32_t(c.r[3]) & 2047) * 16 + 8) : 0); }
void TimeStampIn(Ppu& c) { Answer(c, OwnReports(uint32_t(c.r[4])) ? Read<uint64_t>(rsx::kReports + (uint32_t(c.r[3]) & 2047) * 16) : 0); }
void ReportAddressIn(Ppu& c) { Answer(c, OwnReports(uint32_t(c.r[4])) ? rsx::kReports + (uint32_t(c.r[3]) & 2047) * 16 : 0); }
// Tiled memory knows only these distances between two lines: 1, 3, 5, 7 or 13 times a power of two. The next larger one; 0: none
void TiledPitch(Ppu& c)
{
    const uint32_t size = uint32_t(c.r[3]);
    uint32_t best = 0;
    for (const uint32_t odd : { 1, 3, 5, 7, 13 })
        for (uint32_t p = odd * 0x100; p <= 0x10000; p *= 2)
            if (p >= 0x200 && p >= size && (!best || p < best)) best = p;
    Answer(c, best);
}
uint32_t Map(uint32_t address, uint32_t size, uint32_t answer) // wherever there is room
{
    for (uint32_t offset = 0; uint64_t(offset) + size <= 512ull * kMegabyte; offset += kMegabyte)
        if (MapAt(address, offset, size) == kOk)
        {
            Write<uint32_t>(answer, offset);
            return kOk;
        }
    return kFailure;
}
uint32_t OffsetTable(uint32_t answer)
{
    Write<uint32_t>(answer, kTables);
    Write<uint32_t>(answer + 4, kTables + 0x4000);
    return kOk;
}

uint32_t SetBuffer(uint32_t id, uint32_t offset, uint32_t pitch, uint32_t width, uint32_t height)
{
    if (id > 7) return kFailure;
    s_buffers[id] = { offset, pitch, width, height };
    const uint32_t v[4] = { offset, pitch, width, height };
    for (uint32_t k = 0; k < 4; k++) Write<uint32_t>(kDisplayInfo + 16 * id + 4 * k, v[k]);
    return kOk;
}
void DisplayInfo(Ppu& c) { Answer(c, kDisplayInfo); }
uint32_t SetMode(uint32_t mode)
{
    s_beat = mode != 1;
    return kOk;
}
void Status(Ppu& c) { Answer(c, s_status); }
uint32_t ResetStatus()
{
    s_status = 1;
    return kOk;
}
uint32_t SetStatus()
{
    s_status = 0;
    return kOk;
}
uint32_t SetFlip(uint32_t context, uint32_t id) { return id > 7 ? kFailure : Command(context, rsx::kShow, id); }
void PrepareFlip(Ppu& c)
{
    const uint32_t id = uint32_t(c.r[4]);
    AnswerError(c, SetFlip(uint32_t(c.r[3]), id) == kOk ? id : kFailure);
}
uint32_t FlipImmediate(uint32_t id)
{
    if (id > 7) return kFailure;
    s_waiting = int(id);
    ShowNow();
    return kOk;
}
uint32_t FlipOnceLabel(uint32_t context, uint32_t id, uint32_t label, uint32_t value)
{
    if (id > 7 || label > 255) return kFailure;
    if (const uint32_t e = Command(context, 0x64, label * 16)) return e;
    if (const uint32_t e = Command(context, 0x68, value)) return e;
    return SetFlip(context, id);
}
uint32_t WaitFlip(uint32_t context) { return Command(context, rsx::kWaitShown, 0); }
void LastFlip(Ppu& c) { Answer(c, uint64_t(s_last_shown)); }
void LastBeat(Ppu& c) { Answer(c, uint64_t(s_beats ? (s_first_beat + s_beats / 60000 * (1001 * kUnitsPerSecond) + s_beats % 60000 * 1001 * (kUnitsPerSecond / 100) / 600) / (kUnitsPerSecond / 1'000'000) : 0)); }
void Field(Ppu& c) { Answer(c, 0); } // (pictures aren't sent in halves here)
void BeatCount(Ppu& c) { Answer(c, s_beats); }
uint32_t CurrentBuffer(uint32_t answer)
{
    Write<uint8_t>(answer, uint8_t(s_shown));
    return kOk;
}
// Tiles and depth culling only make the console faster; what is told about the second screen, about errors and in which way the command
// memory is used never happens here
uint32_t Fine() { return kOk; }

// ---------------------------------------------------------------- the screen
uint32_t s_mode = 2; // 720p
bool SizeOf(uint32_t mode, uint32_t& width, uint32_t& height)
{
    switch (mode)
    {
    case 1: width = 1920, height = 1080; return true;
    case 2: width = 1280, height = 720; return true;
    case 4: width = 720, height = 480; return true;
    case 5: width = 720, height = 576; return true;
    case 10: width = 1600, height = 1080; return true;
    case 11: width = 1440, height = 1080; return true;
    case 12: width = 1280, height = 1080; return true;
    case 13: width = 960, height = 1080; return true;
    default: return false;
    }
}
void ModeAvailable(Ppu& c)
{
    uint32_t w, h;
    Answer(c, c.r[3] == 0 && SizeOf(uint32_t(c.r[4]), w, h) ? 1 : 0);
}
uint32_t Resolution(uint32_t mode, uint32_t answer)
{
    uint32_t w, h;
    if (!SizeOf(mode, w, h)) return kInvalid;
    Write<uint16_t>(answer, uint16_t(w));
    Write<uint16_t>(answer + 2, uint16_t(h));
    return kOk;
}
uint32_t s_pitch = 0, s_format = 0;
uint32_t ConfigureVideo(uint32_t out, uint32_t at)
{
    uint32_t w, h;
    if (out != 0 || !Memory_Usable(at, 16) || !SizeOf(g_memory[at], w, h)) return kInvalid;
    s_mode = g_memory[at];
    s_format = g_memory[at + 1];
    s_pitch = Read<uint32_t>(at + 12);
    if (s_format != 0) Log("video, not there yet: a buffer format other than XRGB");
    return kOk;
}
uint32_t VideoConfiguration(uint32_t, uint32_t at)
{
    if (!Memory_Usable(at, 16)) return kInvalid;
    std::memset(g_memory + at, 0, 16);
    g_memory[at] = uint8_t(s_mode);
    g_memory[at + 1] = uint8_t(s_format);
    Write<uint32_t>(at + 12, s_pitch);
    return kOk;
}
void ScreenCount(Ppu& c) { Answer(c, c.r[3] == 0 ? 1 : 0); }
uint32_t ScreenInfo(uint32_t out, uint32_t device, uint32_t at)
{
    if (out != 0 || device != 0 || !Memory_Usable(at, 456)) return kInvalid;
    std::memset(g_memory + at, 0, 456);
    g_memory[at + 1] = 1; // RGB. (The first number, 0, is the kind of plug: HDMI)
    g_memory[at + 5] = 1; // it is there
    uint32_t n = 0;
    for (const uint32_t mode : { 1, 2, 4, 5 }) // each: size, whole pictures, no scaling, 16:9, and 59.94 of them a second
    {
        const uint32_t to = at + 32 + 8 * n++;
        g_memory[to] = uint8_t(mode), g_memory[to + 1] = 1, g_memory[to + 3] = 2;
        Write<uint16_t>(to + 6, 1);
    }
    g_memory[at + 4] = uint8_t(n);
    return kOk;
}
uint32_t ScreenCallback(uint32_t slot) { return slot < 4 ? kOk : kInvalid; } // (nobody pulls the plug: the functions are never called)
uint32_t VideoState(uint32_t, uint32_t, uint32_t at)
{
    if (!Memory_Usable(at, 16)) return kInvalid;
    std::memset(g_memory + at, 0, 16);
    g_memory[at] = 1;     // on
    g_memory[at + 1] = 1; // RGB
    g_memory[at + 8] = uint8_t(s_mode);
    g_memory[at + 9] = 1;  // progressive
    g_memory[at + 11] = 2; // 16:9
    Write<uint16_t>(at + 14, 1); // 59.94 Hz
    return kOk;
}
} // namespace

void Graphics_Start()
{
    AddLibrary({ { "cellGcmSys", 0x15BAE46B, LV2_CALL(Init) }, { "cellGcmSys", 0xE315A0B2, LV2_CALL(Configuration) }, { "cellGcmSys", 0xA547ADDE, ControlRegister },
                 { "cellGcmSys", 0xF80196C1, LabelAddress }, { "cellGcmSys", 0x9A0159AF, ReportAddress }, { "cellGcmSys", 0x21AC3697, LV2_CALL(AddressToOffset) },
                 { "cellGcmSys", 0x2A6FBA9C, LV2_CALL(OffsetToAddress) }, { "cellGcmSys", 0xA114EC67, LV2_CALL(Map) }, { "cellGcmSys", 0x63441CB4, LV2_CALL(MapAt) },
                 { "cellGcmSys", 0x2922AED0, LV2_CALL(OffsetTable) }, { "cellGcmSys", 0xA53D12AE, LV2_CALL(SetBuffer) }, { "cellGcmSys", 0x0E6B0DAE, DisplayInfo },
                 { "cellGcmSys", 0x4AE8D215, LV2_CALL(SetMode) }, { "cellGcmSys", 0x72A577CE, Status }, { "cellGcmSys", 0xB2E761D4, LV2_CALL(ResetStatus) },
                 { "cellGcmSys", 0xA47C09FF, LV2_CALL(SetStatus) }, { "cellGcmSys", 0xDC09357E, LV2_CALL(SetFlip) }, { "cellGcmSys", 0x0B4B62D5, PrepareFlip },
                 { "cellGcmSys", 0xACEE8542, LV2_CALL(FlipImmediate) }, { "cellGcmSys", 0x983FB9AA, LV2_CALL(WaitFlip) }, { "cellGcmSys", 0x63387071, LastFlip },
                 { "cellGcmSys", 0x723BBC7E, BeatCount }, { "cellGcmSys", 0x93806525, LV2_CALL(CurrentBuffer) }, { "cellGcmSys", 0xA91B0402, LV2_CALL(SetBeatHandler) },
                 { "cellGcmSys", 0xA41EF7E8, LV2_CALL(SetPictureHandler) }, { "cellGcmSys", 0xD0B1D189, LV2_CALL(Fine) },
                 { "cellGcmSys", 0xBD100DBC, LV2_CALL(Fine) }, { "cellGcmSys", 0x4524CCCD, LV2_CALL(Fine) }, { "cellGcmSys", 0xD9B7653E, LV2_CALL(Fine) },
                 { "cellGcmSys", 0xA75640E8, LV2_CALL(Fine) } });
    AddLibrary({ { "cellGcmSys", 0xCAABD992, LV2_CALL(Fine) }, { "cellGcmSys", 0x9BA451E4, LV2_CALL(Fine) }, { "cellGcmSys", 0xBC982946, DefaultList },
                 { "cellGcmSys", 0x5A41C10F, TimeStamp }, { "cellGcmSys", 0x99D397AC, Report }, { "cellGcmSys", 0xA6B180AC, ReportIn }, { "cellGcmSys", 0x2AD4951B, TimeStampIn },
                 { "cellGcmSys", 0x8572BCE2, ReportAddressIn }, { "cellGcmSys", 0x055BD74D, TiledPitch }, { "cellGcmSys", 0xD34A420D, LV2_CALL(Fine) },
                 { "cellGcmSys", 0x9DC04436, LV2_CALL(Fine) }, { "cellGcmSys", 0xBD6D60D9, LV2_CALL(Fine) }, { "cellGcmSys", 0x51C9D62B, LV2_CALL(Fine) },
                 { "cellGcmSys", 0xFFE0160E, LV2_CALL(Fine) }, { "cellGcmSys", 0x4D7CE993, LV2_CALL(Fine) }, { "cellGcmSys", 0xD01B570D, LV2_CALL(Fine) },
                 { "cellGcmSys", 0xDC494430, LV2_CALL(Fine) }, { "cellGcmSys", 0xC8F3BD09, Field }, { "cellGcmSys", 0xE44874F3, LastBeat },
                 { "cellGcmSys", 0xEFD00F54, LV2_CALL(UnmapAddress) }, { "cellGcmSys", 0xDB23E867, LV2_CALL(UnmapOffset) }, { "cellGcmSys", 0x626E8518, LV2_CALL(MapWithFlags) },
                 { "cellGcmSys", 0xDB769B32, LV2_CALL(MapLocal) }, { "cellGcmSys", 0xFB81C03E, MostMapped }, { "cellGcmSys", 0xA7EDE268, LV2_CALL(Reserve) },
                 { "cellGcmSys", 0x3B9BD5BD, LV2_CALL(Unreserve) }, { "cellGcmSys", 0x21397818, LV2_CALL(SetFlip) }, { "cellGcmSys", 0xD8F88E1A, LV2_CALL(FlipOnceLabel) } });
    AddLibrary({ { "cellSysutil", 0xA322DB75, ModeAvailable }, { "cellSysutil", 0xE558748D, LV2_CALL(Resolution) }, { "cellSysutil", 0x0BAE8772, LV2_CALL(ConfigureVideo) },
                 { "cellSysutil", 0x15B0B0CD, LV2_CALL(VideoConfiguration) }, { "cellSysutil", 0x887572D5, LV2_CALL(VideoState) },
                 { "cellSysutil", 0x75BBB672, ScreenCount }, { "cellSysutil", 0x1E930EEF, LV2_CALL(ScreenInfo) }, { "cellSysutil", 0x8E8BC444, LV2_CALL(ScreenCallback) },
                 { "cellSysutil", 0x7871BED4, LV2_CALL(ScreenCallback) }, { "cellSysutil", 0xCFDF24BB, LV2_CALL(Fine) } });
}
} // namespace ps3::lv2

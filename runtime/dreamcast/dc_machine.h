// SPDX-License-Identifier: GPL-3.0-or-later
// dc_machine.h: one Dreamcast. Everything it consists of hangs on a DcMachine; there are no globals,
// so two can run in one program.
//
// TIME AND ORDER. The machine has one clock: `now`, in cycles of the 200 MHz main processor. The
// processor runs until the next thing that is due (a scan line, a timer, the end of a transfer),
// that thing happens, an interrupt is taken if one is allowed, and the processor goes on. All of it is
// on one host thread and nothing asks the PC for the time, so the same program with the same input
// gives the same result on every PC, busy or not. Work done elsewhere (a disc read, later the picture)
// must come back at a console time worked out beforehand.
//
// Written from the public descriptions of the hardware: Hitachi's SH7750 manual and KallistiOS
// (github.com/KallistiOS/KallistiOS 06c34108, BSD-like KOS License; register addresses, bit meanings and
// data layouts, no code). Needs no BIOS or settings file from a console.
// Seven numbers are in neither: the processor's and the graphics chip's names and the two picture
// timing start values (Reset), and three words by which controllers and memory units describe
// themselves (MapleAnswer). It wasn't noted where they came from when they were written. All seven are
// in Flycast (github.com/flyinghead/flycast ec8e7148: core/hw/sh4/modules/ccn.cpp,
// core/hw/pvr/pvr_regs.cpp, core/hw/maple/maple_devs.cpp), parts of which had been read before, so
// they are credited to it; marked [F] in the code. No code of Flycast's is here.
// The forms of the scan line interrupt follow MAME's src/mame/sega/powervr2.cpp (BSD-3-Clause,
// Olivier Galibert), as behaviour, no code.
#pragma once
#include <bitset>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "dreamcast/dc_aica.h"
#include "dreamcast/dc_arm7.h"
#include "dreamcast/dc_bios.h"
#include "dreamcast/dc_program.h"
#include "dreamcast/dc_ta.h"

constexpr uint64_t DC_CLOCK = 200'000'000;          // main processor cycles per second
constexpr uint64_t DC_NEVER = ~0ull;
constexpr size_t DC_FLASH_SIZE = 0x20000;           // the settings memory, 128 KB
// Places we chose ourselves. The words behind our own calls (32 bytes each, in the area of main memory that
// belongs to the system) and our handlers for programs that crash; the font, where nothing else answers.
constexpr uint32_t DC_OWN_CALLS = 0x8C001000, DC_OWN_VECTORS = 0x8C002000, DC_FONT_AT = 0xA0300000;
constexpr size_t DC_FONT_SIZE = 536496;
const std::vector<uint8_t>& DcFont();              // our own font in the console's order (dc_font.cpp); what a machine starts with
enum { DC_OWN_END = DC_CALL_COUNT, DC_OWN_BACK, DC_OWN_COUNT };     // behind the calls of dc_bios.h: the program has ended; a function is done
constexpr size_t DC_UNKNOWN_LIMIT = 4096;           // addresses nothing answers that are counted one by one
constexpr size_t DC_PLAIN_LIMIT = 32768;            // from here on no new registers that only hold a value
constexpr uint32_t DC_ILLEGAL_LOGGED = 16;          // so many illegal instructions get a line in the log
constexpr uint64_t DC_SHOW_GAP = DC_CLOCK / 125;    // pictures closer together than any television takes them aren't shown
constexpr size_t DC_FRAGMENT_LIMIT = 2u << 20;      // see-through dots kept at a time while drawing (64 MB)

// What can be due. Two things at the same cycle happen in this order.
enum DcEvent { DC_EV_LINE, DC_EV_TMU0, DC_EV_TMU1, DC_EV_TMU2, DC_EV_TA, DC_EV_RENDER, DC_EV_CH2, DC_EV_PVR_DMA,
               DC_EV_MAPLE, DC_EV_G2_0, DC_EV_G2_1, DC_EV_G2_2, DC_EV_G2_3, DC_EV_DMAC, DC_EV_WATCHDOG, DC_EV_SOUND, DC_EV_COUNT };

// The sound processor's clock: 2.8224 MHz, 64 cycles a sample of 44,100 a second (MAME dccons.cpp a9ce991f, a fact).
// Its cycle k comes at main processor cycle k * 31250 / 441, sample n at n * 2,000,000 / 441: nothing adds up.
constexpr uint64_t DC_ARM_NUM = 441, DC_ARM_DEN = 31250, DC_ARM_PER_SAMPLE = 64;

// The system chip's interrupt sources: number = 32 * register (0 normal, 1 external, 2 error) + bit
enum DcIrq { DC_IRQ_RENDER_VIDEO = 0, DC_IRQ_RENDER_ISP = 1, DC_IRQ_RENDER_TSP = 2, DC_IRQ_VBLANK_IN = 3, DC_IRQ_VBLANK_OUT = 4,
             DC_IRQ_HBLANK = 5, DC_IRQ_LIST_OPAQUE = 7, DC_IRQ_PVR_DMA = 11, DC_IRQ_MAPLE = 12, DC_IRQ_DISC_DMA = 14, DC_IRQ_G2_0 = 15,
             DC_IRQ_CH2 = 19, DC_IRQ_LIST_PUNCH = 21, DC_IRQ_AICA = 32 + 1 };

// A controller as the player holds it: buttons as the console numbers them, 1 = pressed here
struct DcPad
{
    bool connected = false;
    uint16_t buttons = 0;       // C 1, B 2, A 4, Start 8, up 10h, down 20h, left 40h, right 80h, Z 100h, Y 200h, X 400h, D 800h
    uint8_t left = 0, right = 0;                    // triggers, 0 to 255
    uint8_t x = 0x80, y = 0x80, x2 = 0x80, y2 = 0x80;   // 80h = centre, 0 = left / up
};
// A keyboard; it takes a port of its own. Keys by the USB numbers (A = 4, 1 = 1Eh, Enter = 28h), up to six at a time, 0 = none
struct DcKeys
{
    bool connected = false;
    uint8_t shift = 0;                              // left Ctrl 1, Shift 2, Alt 4, S1 8; the right ones 10h to 80h
    uint8_t keys[6] = {};
};
// A memory unit in a controller's first slot: 256 blocks of 512 bytes, and its screen
struct DcVmu
{
    bool connected = false, changed = false;
    std::vector<uint8_t> data;                      // 128 KB
    // Nothing says when a program is through with a save. But when it writes a part again that it has just written, then one save
    // was over: `pass` is what the unit held right before that (empty: never yet)
    std::vector<uint8_t> pass;
    std::bitset<1024> written;                      // the parts written since then, four a block
    uint8_t screen[48 * 32 / 8] = {};               // one bit a dot, as the program sent it
    uint32_t screen_updates = 0;
};
void DcVmu_Format(DcVmu& vmu);                      // an empty file system

// The disc in the drive. A reader of image files (GDI, CHD) stands behind it; it hands out what is in
// the player's file and nothing else.
struct DcDisc
{
    int kind = DC_DISC_GDROM;                       // DC_DISC_..., dc_bios.h
    std::vector<DcTrack> tracks;
    virtual ~DcDisc() = default;
    virtual bool Read(uint32_t sector, uint32_t count, uint8_t* out) = 0;   // 2048 bytes each; false: not there
    virtual bool HasWhole() const { return false; }                         // are all 2352 bytes of a sector in the file?
    virtual bool ReadWhole(uint32_t, uint32_t, uint8_t*) { return false; }
};
// Music from the disc, by the console's clock: 75 sectors a second. The sound chip gets it (DcAica::disc_music).
struct DcDiscSound
{
    int state = DC_SOUND_NONE, repeats = 0;
    uint32_t first = 0, end = 0;
    uint64_t since = 0, passed = 0;                 // playing since then; played before that (cycles)
};

struct DcTimer { uint32_t reload = ~0u, count = ~0u; uint16_t control = 0; uint64_t since = 0; };
struct DcDmaChannel { uint32_t source = 0, target = 0, count = 0, control = 0; };

struct DcMachine : DcBusHead
{
    ShCpu cpu{};
    std::vector<uint8_t> ram_, vram, sound_ram, flash, on_chip_ram, font;
    std::function<void(const std::string&)> log;    // one line of text
    std::function<void(int index)> host_call;       // the program ran our call opcode (dc_bios.h)
    std::function<void(uint8_t)> serial;            // a byte left by the serial port
    std::function<void(const uint32_t* bgra, int width, int height)> frame;    // a finished picture

    // time
    uint64_t due[DC_EV_COUNT];
    uint64_t slice_end = 0;                         // console time at which cpu.cycles is 0
    uint64_t now() const { return slice_end - uint64_t(int64_t(cpu.cycles)); }
    bool attention = false;                         // leave the processor loop: something to decide (Attend)
    bool sleeping = false;
    bool stopped = false;                           // the program crashed (Exception): time goes on, it doesn't. Reset() ends that
    void Schedule(DcEvent e, uint64_t at);

    // the processor's own registers, by their offset; the ones with behaviour have fields below
    std::unordered_map<uint32_t, uint32_t> plain;   // registers that only hold what was written
    uint32_t tra = 0, expevt = 0, intevt = 0, ccr = 0, qacr[2] = {}, mmucr = 0;
    uint16_t ipr[4] = {}, icr = 0;
    uint8_t tstr = 0;
    DcTimer timer[3];
    DcDmaChannel dma[4];
    uint64_t dma_end[4];                            // when "done" is told; the bytes have moved already
    uint32_t dmaor = 0;
    uint16_t scif_control = 0;
    uint8_t watch_count = 0, watch_control = 0;     // the watchdog: counts up to 255, then an interrupt or a restart
    uint64_t watch_since = 0;
    alignas(32) uint8_t store_queue[64] = {};

    // system chip
    uint32_t irq_state[3] = {}, irq_mask[3][3] = {};    // state: normal, external, error; mask[level][same]
    uint32_t sb[0x2000 / 4] = {};                   // 005F6000-005F7FFF as last written
    // graphics chip
    uint32_t pvr[0x2000 / 4] = {};                  // 005F8000-005F9FFF
    uint64_t frame_start = 0;                       // when scan line 0 began
    uint32_t field = 0, frames = 0;
    uint64_t next_show = 0;                         // no picture goes to `frame` before this
    int next_line = 0;
    DcTa ta;
    // sound chip and its processor. The processor runs behind the main one and catches up to the main processor's
    // time whenever that one touches sound memory or a sound register, and at DC_EV_SOUND: both always see each
    // other's writes in the order of console time, compiled or not.
    DcArm7 arm;
    DcAica aica;
    uint64_t arm_time = 0;                          // the sound processor's cycles since Reset (held in reset: they pass too)
    uint64_t sound_samples = 0;                     // samples the chip has counted
    void SoundSync();                               // both brought up to now()
    // controllers
    DcPad pad[4];
    DcKeys keyboard[4];                             // where one is connected, the port has no controller
    DcVmu vmu[4];

    uint64_t interrupts = 0, instructions = 0, native_entries = 0;     // counters for reports
    uint64_t trail = 0;                             // a hash of when, where and why each interrupt came: two runs with the same one did the same
    uint32_t illegal = 0, drawings = 0;             // illegal instructions met, scenes drawn
    int draw_threads = 0;                           // that draw a picture together; 0: as many as suit this PC. The dots are the same
    std::shared_ptr<class DcWorkers> workers;       // dc_workers.h; from the first picture on
    size_t most_fragments = 0;                      // see-through dots kept at once, at most
    std::unordered_map<uint32_t, uint32_t> unknown;      // accesses nothing answers, by address
    uint64_t unknown_more = 0;                      // ... and those to further addresses, together
    uint32_t clock_base = 1'600'000'000;            // the console's date at time 0: seconds since 1950 (fixed: same run, same result)

    DcMachine();
    void Reset();
    bool LoadRam(uint32_t addr, const void* data, size_t size);
    // Recompiled pieces. One is used while memory holds exactly the bytes it was made from; that is looked
    // at again whenever the program empties the instruction cache, as it must after it loads code.
    // They have to be made with cgen's cost='exact': then a program does the same at the same time either way.
    void AddCode(const ShCode* code, unsigned count);
    void AddParts(const DcProgramPart* const* parts, unsigned count) { for (unsigned i = 0; i < count; i++) AddCode(parts[i]->code, parts[i]->count); }
    void Run(uint64_t until);                       // until the console clock reaches `until`
    // What of the program ran compiled and what is left to the interpreter, and where. The lines "start ADDRESS
    // times" are for the next build (tools/dreamcast/program.py --found). Counted once there is recompiled code.
    std::string NativeReport() const;

    uint32_t Read(uint32_t a, int size);
    void Write(uint32_t a, uint32_t v, int size);
    uint8_t* Ptr(uint32_t a, uint32_t size);        // main memory for a transfer, or null
    void Raise(int irq);
    void ShowFrame();                               // video memory to `frame`
    void Exception(uint32_t code, uint32_t return_pc);      // an instruction that needs the program's handler

    DcDisc* disc = nullptr;
    uint32_t disc_head = 0;                         // the sector the drive would read next
    uint32_t DiscTime(uint32_t sector, uint32_t count) const;       // cycles such a read takes from now
    uint32_t DiscEnd() const;                       // the first sector behind the last track; 0: no disc
    bool OnDisc(uint32_t sector, uint32_t count) const { return uint64_t(sector) + count <= DiscEnd(); }
    DcDiscSound disc_sound;
    int DiscSound(uint32_t* sector) const;          // DC_SOUND_..., and where it is
    void DiscMusic();                               // the sample the drive gives at the next sample's time, to the sound chip
    std::function<void(int reason)> leave_game;     // the program gives up the console (DC_LEAVE_...); it has stopped
    // Our system calls (dc_bios.h). PrepareBios puts our words into memory, before a program is started.
    std::function<void(int call, DcBiosRegs& regs)> bios_call;     // DC_CALL_...: the unit behind that entry
    std::function<void()> restore_entries, settings_changed;
    void PrepareBios();
    DcBiosHost BiosHost();                          // this machine for a unit
    void CallProgram(uint32_t address, uint32_t r4);
    void Leave(int reason);
    void OwnCall(uint32_t pc);                      // the program came to one of our words

private:
    uint32_t music_sector_ = ~0u;                   // which sector of music music_ holds; ~0: none
    std::vector<uint8_t> music_ = std::vector<uint8_t>(2352);
    struct Piece { const ShCode* code; uint32_t checked; bool fits; };
    std::vector<Piece> pieces_;
    std::unordered_map<uint32_t, std::vector<uint32_t>> code_;      // entry address to pieces (overlays share addresses)
    uint32_t code_check_ = 1;                       // a piece looked at before this number must be looked at again
    const ShCode* Native(uint32_t pc);
    void Interpreted(uint32_t pc, uint64_t cycles);     // one step, for the report
    uint64_t native_time_ = 0, interpreted_time_ = 0;   // console time either way took
    std::vector<uint32_t> interpreted_;             // steps for every 64 bytes of main memory; the last: anywhere else
    std::unordered_map<uint32_t, uint32_t> begun_;  // where the interpreter had to begin: from compiled code, by a call, at an interrupt
    bool begins_ = true;                            // the next step is such a place
    std::unordered_map<uint32_t, uint32_t> comes_back_;     // where interrupts came: going on there is no beginning
    void Attend();
    struct Waiting { uint32_t address, r4; };
    std::vector<Waiting> waiting_;                  // functions of the program to run when the call is over
    std::vector<ShCpu> interrupted_;                // what the processor held before each that runs
    void NextFunction();
    uint8_t gather_[32] = {};                       // single writes to the graphics chip, until 32 bytes are together
    void Happen(int event);
    void Reslice();
    bool TakeInterrupt();
    uint32_t OnChipRead(uint32_t a, int size);
    void OnChipWrite(uint32_t a, uint32_t v, int size);
    void TimerSync(int i);
    void TimerSchedule(int i);
    void WatchdogSync();
    void WatchdogSchedule();
    void SoundSchedule();
    void SoundLines();                              // the chip's interrupt lines to both processors
    void SoundWrite(uint32_t offset, uint32_t v, int size, bool from_sound_cpu);
    bool sound_syncing_ = false;
    static uint32_t ArmRead(void* m, uint32_t a, int size);
    static void ArmWrite(void* m, uint32_t a, uint32_t v, int size);
    void DmaTry(int channel);
    bool dma_moving_ = false;                       // one of the processor's transfers is moving bytes right now
    bool Running(DcEvent end) const { return due[end] != DC_NEVER; }        // a transfer whose end is still to come
    uint32_t Plain(uint32_t a) const;
    uint32_t SystemRead(uint32_t a);
    void SystemWrite(uint32_t a, uint32_t v);
    uint32_t PvrRead(uint32_t a);
    void PvrWrite(uint32_t a, uint32_t v);
    uint64_t LineAt(int line) const;
    int LineNow() const;
    int Lines() const;
    int NextHblank(int after) const;
    void ScheduleLine();
    void Line();
    void Channel2();
    void Maple();
    uint32_t MapleAnswer(const uint8_t* request, uint32_t words, uint8_t* answer);
    void Area4(uint32_t a, const uint8_t* data, uint32_t size);
    void Unknown(uint32_t a, bool write, uint32_t v);
    friend void DcPref(ShCpu*, uint32_t);
    friend void DcSrWritten(ShCpu*);
};

const DcHostCalls& DcMachine_HostCalls();         // what a game's own library gets (dc_bus.h)

// Video memory has two address layouts: across both chips (64 bits wide, how textures lie; the array
// is kept that way) and one chip after the other (32 bits wide, how pictures and lists lie).
static inline uint32_t DcVram32(uint32_t a)
{
    a &= 0x7FFFFF;
    return ((a & 0x3FFFFC) << 1) | ((a >> 20) & 4) | (a & 3);
}

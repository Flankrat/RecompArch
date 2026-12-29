// SPDX-License-Identifier: GPL-3.0-or-later
// dc_system.cpp: the chips around the processor: the system chip's interrupts and transfers, the
// picture's timing, the way into the graphics chip, controllers and memory units. See dc_machine.h.
#include <algorithm>
#include <cstring>

#include "dreamcast/dc_machine.h"

// Registers by the last 13 bits of their address (005F6000 and 005F8000 on)
constexpr uint32_t SB_CH2_TO = 0x800, SB_CH2_SIZE = 0x804, SB_CH2_GO = 0x808, SB_VIDEO_WAY = 0x884, SB_IRQ = 0x900, SB_MASK = 0x910,
                   SB_MAPLE_LIST = 0xC04, SB_MAPLE_ON_VBLANK = 0xC10, SB_MAPLE_ON = 0xC14, SB_MAPLE_GO = 0xC18,
                   SB_G2 = 0x1800, SB_PVR_DMA = 0x1C00;
constexpr uint32_t PVR_RESET = 0x08, PVR_START = 0x14, PVR_VBLANK = 0xCC, PVR_HBLANK = 0xC8, PVR_SPG = 0xD0, PVR_SCAN = 0xD8,
                   PVR_STATUS = 0x10C, PVR_FB_R_CTRL = 0x44, PVR_LIST_START = 0x128, PVR_LIST_AT = 0x138, PVR_LIST_INIT = 0x144,
                   PVR_OPB_START = 0x164, PVR_OPB_AT = 0x134, PVR_FB_READ_AT = 0x114, PVR_FB_R_START = 0x50;

// ---- system chip
uint32_t DcMachine::SystemRead(uint32_t a)
{
    if (a >= SB_IRQ && a < SB_IRQ + 12)
    {
        // the first word also says whether the other two hold anything
        if (a == SB_IRQ) return irq_state[0] | (irq_state[1] ? 1u << 30 : 0) | (irq_state[2] ? 1u << 31 : 0);
        return irq_state[(a - SB_IRQ) / 4];
    }
    switch (a)
    {
    case 0x88C: return 0;                           // the buffers between the chips: always empty
    case 0x89C: return 0x0B;                        // this chip's version
    case 0x1880: return 0x12;                       // the expansion bus's version
    }
    return sb[a / 4];
}

void DcMachine::SystemWrite(uint32_t a, uint32_t v)
{
    if (a >= SB_IRQ && a < SB_IRQ + 12)             // writing a 1 clears it (external ones clear at their source)
    {
        const uint32_t r = (a - SB_IRQ) / 4;
        if (r != 1) irq_state[r] &= ~v;
        return;
    }
    if (a >= SB_MASK && a < SB_MASK + 0x30 && (a & 15) < 12)     // three wires, the weakest first
    {
        irq_mask[2 - (a - SB_MASK) / 16][(a & 15) / 4] = v;
        Attend();
    }
    sb[a / 4] = v;
    if (!(v & 1)) return;
    // A transfer that runs can't be started again before its end, also not by its own words when its target
    // is these registers. That is why each one below sets its end first and moves the bytes after that.
    // One that is switched off doesn't start, and its register says so: programs wait there for a 0.
    if (a == SB_CH2_GO) Channel2();
    else if (a == SB_MAPLE_GO)
    {
        if (sb[SB_MAPLE_ON / 4] & 1) Maple();
        else if (!Running(DC_EV_MAPLE)) sb[a / 4] = 0;
    }
    else if (a == SB_PVR_DMA + 0x18)
    {
        if (Running(DC_EV_PVR_DMA)) return;
        if (!(sb[(SB_PVR_DMA + 0x14) / 4] & 1)) { sb[a / 4] = 0; return; }
        uint32_t video = sb[SB_PVR_DMA / 4], memory = sb[(SB_PVR_DMA + 4) / 4], n = sb[(SB_PVR_DMA + 8) / 4] & 0xFFFFE0;
        const bool to_memory = sb[(SB_PVR_DMA + 12) / 4] & 1;
        Schedule(DC_EV_PVR_DMA, now() + n);
        for (uint32_t i = 0; i < n; i += 4)
            if (to_memory) DcWrite(&cpu, memory + i, DcRead(&cpu, video + i, 4), 4);
            else DcWrite(&cpu, video + i, DcRead(&cpu, memory + i, 4), 4);
    }
    else if (a >= SB_G2 && a < SB_G2 + 0x80 && (a & 0x1F) == 0x18)      // four channels to the sound chip and the expansion port
    {
        const uint32_t c = (a - SB_G2) >> 5, at = (SB_G2 + c * 0x20) / 4;
        if (Running(DcEvent(DC_EV_G2_0 + c))) return;
        if (!(sb[at + 5] & 1)) { sb[a / 4] = 0; return; }
        const uint32_t out = sb[at], memory = sb[at + 1], n = sb[at + 2] & 0x1FFFFE0;
        const bool to_memory = sb[at + 3] & 1, once = sb[at + 2] >> 31;
        Schedule(DcEvent(DC_EV_G2_0 + c), now() + uint64_t(n) * 8);
        for (uint32_t i = 0; i < n; i += 4)
            if (to_memory) DcWrite(&cpu, memory + i, DcRead(&cpu, out + i, 4), 4);
            else DcWrite(&cpu, out + i, DcRead(&cpu, memory + i, 4), 4);
        if (once) sb[at + 5] = 0;                   // "switch off when done"
    }
}

// The processor's transfer channel 2, which feeds the graphics chip
void DcMachine::Channel2()
{
    if (Running(DC_EV_CH2)) return;
    DcDmaChannel& d = dma[2];
    const uint32_t to = sb[SB_CH2_TO / 4] & 0x1FFFFFE0, n = sb[SB_CH2_SIZE / 4] & 0xFFFFE0;
    for (uint32_t i = 0; i < n; i += 32)
        if (const uint8_t* p = Ptr(d.source + i, 32)) Area4(((to >> 24) & 1) ? to + i : to, p, 32);
        else Unknown(d.source + i, false, 0);
    d.source += n;
    Schedule(DC_EV_CH2, now() + n / 4 + 64);        // about 800 MB a second
}

// ---- into the graphics chip: 10000000 lists, 10800000 film pictures, 11000000 and 13000000 video memory. Which of its two
// layouts these mean, the program says in two registers (005F6884 for the first, 005F6888 for the second): 0 across both chips, as
// textures lie, 1 one chip after the other, as the picture on the screen lies. (KallistiOS, pvr_dma.c. Rockbot's SDL sends its
// finished picture to 11000000 like that)
void DcMachine::Area4(uint32_t a, const uint8_t* data, uint32_t size)
{
    if (a >> 24 & 1)
    {
        const bool one_by_one = sb[(SB_VIDEO_WAY + (a >> 25 & 1) * 4) / 4] & 1;
        for (uint32_t i = 0; i < size; i++)
        {
            const uint32_t at = a + i;
            vram[one_by_one ? DcVram32(at) : at & 0x7FFFFF] = data[i];
        }
        return;
    }
    if (a & 0x800000) return Unknown(0x10800000, true, 0);       // (turning YUV pictures into textures: not done yet)
    for (uint32_t i = 0; i < size; i += 32)
    {
        const int ended = ta.Piece(data + i);
        pvr[PVR_LIST_AT / 4] += 32;
        static const int irq[5] = {7, 8, 9, 10, 21};
        // (the console tells a little later; programs only wait for it)
        if (ended >= 0 && ended < 5) Raise(irq[ended]);
    }
}

uint32_t DcMachine::PvrRead(uint32_t a)
{
    if (a == PVR_STATUS)                            // where the beam is
    {
        const int line = LineNow();
        const int out = int(pvr[PVR_VBLANK / 4] >> 16 & 0x3FF), in = int(pvr[PVR_VBLANK / 4] & 0x3FF);
        const bool blank = in > out ? line >= in || line < out : line >= in && line < out;
        return uint32_t(line) | (field & 1) << 10 | (blank ? 1u << 13 | 1u << 11 : 0);
    }
    if (a == PVR_FB_READ_AT) return pvr[PVR_FB_R_START / 4];
    return pvr[a / 4];
}

void DcMachine::PvrWrite(uint32_t a, uint32_t v)
{
    if (a < 8 || a == PVR_STATUS) return;           // name, version, beam: read only
    pvr[a / 4] = v;
    switch (a)
    {
    case PVR_LIST_INIT:
        if (!(v >> 31)) break;
        pvr[PVR_LIST_AT / 4] = pvr[PVR_LIST_START / 4];
        pvr[PVR_OPB_AT / 4] = pvr[PVR_OPB_START / 4] >> 2;
        pvr[a / 4] = 0;
        ta.Begin(pvr[PVR_LIST_START / 4] & 0xF00000);
        break;
    case PVR_RESET:                                 // bit 1: the part that draws. Its drawing is over, and no end is told;
        if (v & 2) due[DC_EV_RENDER] = DC_NEVER;    // else a start right after the reset would be ignored
        break;
    case PVR_START:
        // The chip draws one scene at a time. A start while it draws is ignored: otherwise a transfer or a
        // loop that writes here again and again would draw every time and push the end away for ever.
        if (Running(DC_EV_RENDER)) break;
        drawings++;
        DcDraw(*this);
        // how long the console takes depends on the scene; programs wait for the end, which is all that
        // counts here: a tenth of a picture
        Schedule(DC_EV_RENDER, now() + DC_CLOCK / 600);
        break;
    case PVR_SCAN: case PVR_SPG: case PVR_VBLANK: case PVR_FB_R_CTRL: case PVR_HBLANK:
        ScheduleLine();
        break;
    }
}

// ---- the picture's timing
int DcMachine::Lines() const
{
    const int lines = int(pvr[PVR_SCAN / 4] >> 16 & 0x3FF) + 1;
    return pvr[PVR_SPG / 4] & 0x10 ? std::max(1, lines / 2) : lines;       // interlaced: counted for two half pictures
}
// When a line starts, in cycles after the picture did: dots a line at 27 or 13.5 MHz, so a line isn't a
// whole number of cycles, but nothing adds up
uint64_t DcMachine::LineAt(int line) const
{
    const uint64_t dots = (pvr[PVR_SCAN / 4] & 0x3FF) + 1, clock = pvr[PVR_FB_R_CTRL / 4] >> 23 & 1 ? 27'000'000 : 13'500'000;
    return uint64_t(line) * dots * DC_CLOCK / clock;
}
int DcMachine::LineNow() const                      // the last line with LineAt(line) <= the time passed
{
    const uint64_t dots = (pvr[PVR_SCAN / 4] & 0x3FF) + 1, clock = pvr[PVR_FB_R_CTRL / 4] >> 23 & 1 ? 27'000'000 : 13'500'000;
    return int(std::min<uint64_t>(((now() - frame_start + 1) * clock - 1) / (dots * DC_CLOCK), uint64_t(Lines() - 1)));
}
// The scan line interrupt, by bits 12 and 13 of its register: on the line in bits 0-9; on every n-th line,
// n in the same bits; or on every line. Returns the first such line after `after` (Lines() or more: none).
// Not done: bits 16-25 say how far into the line it comes; here it is always the line's start.
int DcMachine::NextHblank(int after) const
{
    const uint32_t v = pvr[PVR_HBLANK / 4];
    const int n = int(v & 0x3FF);
    if (v & 0x1000 && n) return (after / n + 1) * n;        // (line 0 isn't one of them)
    if (v & 0x2000 && !(v & 0x1000)) return after + 1;
    return n > after ? n : Lines();
}
// The next line on which something happens
void DcMachine::ScheduleLine()
{
    const int lines = Lines(), now_line = LineNow();
    int next = lines;                               // the end of the picture
    auto want = [&](int line) { if (line > now_line && line < next) next = line; };
    want(int(pvr[PVR_VBLANK / 4] & 0x3FF));
    want(int(pvr[PVR_VBLANK / 4] >> 16 & 0x3FF));
    want(NextHblank(now_line));
    next_line = next;
    Schedule(DC_EV_LINE, std::max(now() + 1, frame_start + LineAt(next)));
}
void DcMachine::Line()
{
    int line = next_line;
    if (line >= Lines())
    {
        frame_start += LineAt(Lines());
        field++;
        line = 0;
    }
    if (line == int(pvr[PVR_VBLANK / 4] & 0x3FF))
    {
        Raise(DC_IRQ_VBLANK_IN);
        frames++;
        if (now() >= next_show)                     // (a program may set up "pictures" of one dot, millions a second)
        {
            next_show = now() + DC_SHOW_GAP;
            ShowFrame();
        }
        if ((sb[SB_MAPLE_ON_VBLANK / 4] & 1) && (sb[SB_MAPLE_ON / 4] & 1)) Maple();
    }
    if (line == int(pvr[PVR_VBLANK / 4] >> 16 & 0x3FF)) Raise(DC_IRQ_VBLANK_OUT);
    if (NextHblank(line - 1) == line) Raise(DC_IRQ_HBLANK);
    ScheduleLine();
}

// ---- controllers. The program leaves a list of requests in memory; each answer goes where its request says.
constexpr uint8_t CMD_INFO = 1, CMD_ALL_INFO = 2, CMD_RESET = 3, CMD_KILL = 4, CMD_STATE = 9, CMD_MEMORY = 10, CMD_READ = 11, CMD_WRITE = 12,
                  CMD_WRITTEN = 13, CMD_SET = 14, ANS_INFO = 5, ANS_ALL_INFO = 6, ANS_OK = 7, ANS_DATA = 8, ANS_BAD_FUNCTION = 0xFE, ANS_BAD_COMMAND = 0xFD,
                  ANS_FILE_ERROR = 0xFB;
constexpr uint32_t FN_PAD = 0x01000000, FN_MEMORY = 0x02000000, FN_SCREEN = 0x04000000, FN_CLOCK = 0x08000000, FN_KEYS = 0x40000000;

static void Put32(uint8_t* p, uint32_t v) { std::memcpy(p, &v, 4); }
static uint32_t Get32(const uint8_t* p) { uint32_t v; std::memcpy(&v, p, 4); return v; }

void DcMachine::Maple()
{
    if (Running(DC_EV_MAPLE)) return;
    uint32_t at = sb[SB_MAPLE_LIST / 4] & 0x1FFFFFE0, words = 0;
    for (int i = 0; i < 1024; i++)
    {
        const uint8_t* p = Ptr(at, 8);
        if (!p) break;
        const uint32_t head = Get32(p), to = Get32(p + 4) & 0x1FFFFFE0, n = (head & 0xFF) + 1;
        if ((head >> 8 & 7) == 0)                   // a request (the other kinds hold the wires for light guns, or do nothing)
        {
            const uint8_t* request = Ptr(at + 8, n * 4);
            if (!request) break;
            uint8_t answer[1024 + 4];
            const uint32_t length = MapleAnswer(request, n, answer);
            if (uint8_t* out = Ptr(to, length)) std::memcpy(out, answer, length);
            words += n + length / 4;
            at += 8 + n * 4;
        }
        else
            at += 4;
        if (head >> 31) break;
    }
    Schedule(DC_EV_MAPLE, now() + 2000 + uint64_t(words) * 32 * 100);      // 2 million bits a second
}

// The answer to one request; returns its length in bytes
uint32_t DcMachine::MapleAnswer(const uint8_t* q, uint32_t words, uint8_t* a)
{
    const uint8_t command = q[0], address = q[1];
    const int port = address >> 6 & 3;
    const bool main = address & 0x20 || !(address & 0x1F), unit = address & 1 && !main;
    DcPad& p = pad[port];
    DcVmu& mem = vmu[port];
    if (const DcKeys& k = keyboard[port]; k.connected && main)      // how it answers: KallistiOS, dc/maple/keyboard.h and keyboard.c
    {
        const uint32_t function = words > 1 ? Get32(q + 4) : 0;
        uint32_t length = 0;
        a[0] = ANS_BAD_COMMAND;
        if (command == CMD_INFO || command == CMD_ALL_INFO)
        {
            a[0] = command == CMD_INFO ? ANS_INFO : ANS_ALL_INFO, length = 28;
            std::memset(a + 4, 0, 28 * 4);
            Put32(a + 4, FN_KEYS), Put32(a + 8, 2);     // the low byte: its letters are laid out as in the US
            a[20] = 0xFF;
            std::memset(a + 22, ' ', 90);
            std::memcpy(a + 22, "Keyboard", 8), std::memcpy(a + 52, "RecompArch", 10);
        }
        else if (command == CMD_RESET || command == CMD_KILL) a[0] = ANS_OK;
        else if (command == CMD_STATE && function != FN_KEYS) a[0] = ANS_BAD_FUNCTION;
        else if (command == CMD_STATE)
        {
            a[0] = ANS_DATA, length = 3;
            Put32(a + 4, FN_KEYS);
            a[8] = k.shift, a[9] = 0;               // (its lamps: none is lit)
            std::memcpy(a + 10, k.keys, 6);
        }
        a[1] = q[2], a[2] = uint8_t(port << 6 | 0x20), a[3] = uint8_t(length);
        return 4 + length * 4;
    }
    if (!p.connected || keyboard[port].connected || (!main && !(unit && mem.connected)))
    {
        Put32(a, 0xFFFFFFFF);                       // nobody there
        return 4;
    }
    auto answer = [&](uint8_t what, uint32_t data_words) {
        a[0] = what;
        a[1] = q[2];
        a[2] = main ? uint8_t(port << 6 | 0x20 | (mem.connected ? 1 : 0)) : address;
        a[3] = uint8_t(data_words);
        return 4 + data_words * 4;
    };
    const uint32_t function = words > 1 ? Get32(q + 4) : 0;
    if (command == CMD_INFO || command == CMD_ALL_INFO)
    {
        std::memset(a + 4, 0, 28 * 4);
        Put32(a + 4, main ? FN_PAD : FN_MEMORY | FN_SCREEN | FN_CLOCK);
        // what it can do ([F]: credited to Flycast, see dc_machine.h). Pad: which buttons and axes it has. Memory: 1 partition of 512-byte blocks, written in 4 parts.
        if (main) Put32(a + 8, 0xFE060F00);         // [F]
        else Put32(a + 8, 0x403F7E7E), Put32(a + 12, 0x00100500), Put32(a + 16, 0x00410F00);       // the last two [F]
        a[20] = 0xFF;                               // every region
        std::memset(a + 22, ' ', 90);
        std::memcpy(a + 22, main ? "Controller" : "Memory unit", main ? 10 : 11);
        std::memcpy(a + 52, "RecompArch", 10);
        return answer(command == CMD_INFO ? ANS_INFO : ANS_ALL_INFO, 28);
    }
    if (command == CMD_RESET || command == CMD_KILL) return answer(ANS_OK, 0);
    if (main)
    {
        if (command != CMD_STATE) return answer(ANS_BAD_COMMAND, 0);
        if (function != FN_PAD) return answer(ANS_BAD_FUNCTION, 0);
        Put32(a + 4, FN_PAD);
        const uint16_t buttons = uint16_t(~p.buttons);          // on the wire 0 means pressed
        std::memcpy(a + 8, &buttons, 2);
        const uint8_t axes[6] = {p.right, p.left, p.x, p.y, p.x2, p.y2};
        std::memcpy(a + 10, axes, 6);
        return answer(ANS_DATA, 3);
    }
    // the memory unit: a request names the block (upper byte first) and which part of it
    const uint32_t block = words > 2 ? uint32_t(q[10]) << 8 | q[11] : 0, part = words > 2 ? q[9] : 0;
    switch (command)
    {
    case CMD_MEMORY:
    {
        if (function != FN_MEMORY) return answer(ANS_BAD_FUNCTION, 0);
        Put32(a + 4, FN_MEMORY);
        static const uint16_t layout[12] = {255, 0, 255, 254, 1, 253, 13, 0, 200, 31, 0, 0};
        // last block, partition, where the root, the table and its size, the directory and its size, the icon, the user area lie
        std::memcpy(a + 8, layout, 24);
        return answer(ANS_DATA, 7);
    }
    case CMD_READ:
        if (function != FN_MEMORY) return answer(ANS_BAD_FUNCTION, 0);
        if (words < 3 || block > 255) return answer(ANS_FILE_ERROR, 0);
        std::memcpy(a + 4, q + 4, 8);
        std::memcpy(a + 12, &mem.data[block * 512], 512);
        return answer(ANS_DATA, 130);
    case CMD_WRITE:
        if (words < 3) return answer(ANS_FILE_ERROR, 0);
        if (function == FN_SCREEN)
        {
            if (words >= 3 + sizeof mem.screen / 4) std::memcpy(mem.screen, q + 12, sizeof mem.screen), mem.screen_updates++;
            return answer(ANS_OK, 0);
        }
        if (function != FN_MEMORY) return answer(ANS_OK, 0);     // the beeper: nothing to hear
        if (block > 255 || part > 3 || (words - 3) * 4 > 512 - part * 128) return answer(ANS_FILE_ERROR, 0);
        if (const size_t n = block * 4 + part; mem.written[n]) mem.pass = mem.data, mem.written.reset(), mem.written[n] = true;
        else mem.written[n] = true;
        std::memcpy(&mem.data[block * 512 + part * 128], q + 12, (words - 3) * 4);
        mem.changed = true;
        return answer(ANS_OK, 0);
    case CMD_WRITTEN: case CMD_SET: return answer(ANS_OK, 0);
    }
    return answer(ANS_BAD_COMMAND, 0);
}

// An empty memory unit: the root block (255) says where everything is, the table (254) which blocks
// are free (FFFC), the directory (253 down to 241) is empty
void DcVmu_Format(DcVmu& vmu)
{
    vmu.data.assign(128 * 1024, 0);
    uint8_t* root = &vmu.data[255 * 512];
    auto put = [](uint8_t* p, int v) { p[0] = uint8_t(v), p[1] = uint8_t(v >> 8); };
    std::memset(root, 0x55, 16);
    static const int fields[][2] = {{0x40, 255}, {0x44, 255}, {0x46, 254}, {0x48, 1}, {0x4A, 253}, {0x4C, 13}, {0x50, 200}};
    for (auto& f : fields) put(root + f[0], f[1]);
    uint8_t* table = &vmu.data[254 * 512];
    for (int i = 0; i < 256; i++) put(table + i * 2, 0xFFFC);
    put(table + 255 * 2, 0xFFFA), put(table + 254 * 2, 0xFFFA);
    for (int i = 253; i > 241; i--) put(table + i * 2, i - 1);
    put(table + 241 * 2, 0xFFFA);
    vmu.changed = true;
}

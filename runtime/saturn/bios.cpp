/*  bios.c:    Copyright 2006-2007 Theo Berkau
    yabause.c: Copyright 2003-2005 Guillaume Duhamel
               Copyright 2004-2006 Theo Berkau
               Copyright 2006      Anders Montonen

    This file is part of Yabause.

    Yabause is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.

    Yabause is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with Yabause; if not, write to the Free Software
    Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301  USA
*/
// SPDX-License-Identifier: GPL-2.0-or-later
//
// Modified for RecompArch (Dec 2026): a replacement for the Saturn's BIOS, after the high-level BIOS of Yabause as kept
// in Kronos (github.com/FCare/Kronos, yabause/src/sys/bios/src/bios.c, commit e21fe2f983165eb80800d1916d59234680ebaa45):
// which services there are, their addresses, arguments and results, the starting state, and the backup memory's
// layout come from there. The picture and SCU registers' starting values (kHardware) are those of YabauseSpeedySetup in
// yabause/src/ctrl/src/yabause.c, same commit. Nothing comes from a console's BIOS; none was opened. What is different:
//  - Yabause catches the processor's program counter. Here the services are small SH-2 programs of our own, put
//    together below, in the place of the BIOS ROM. So they take time like any code, both processors can run
//    them, and recompiled code can call them like any function. Only the backup memory services and two others ask the
//    host, by a write to one ROM address (a write that does nothing on the console);
//  - which interrupts wait while another is handled is worked out from the SCU's own levels (kLevel), not a table;
//  - names must match in full, except when listing; dates are worked out with the calendar;
//  - a processor fault is logged with its address and stops the program there.
//  - a program from a disc starts when the drive has looked at the disc, as after the console's own start (BuildDiscStart).
//    The host has put it into memory (disc_start.cpp). The small programs in the disc's first sectors aren't run, and the
//    BIOS's comparison of what they hold isn't made.
// Not here: the CD player and memory screens (the hub has its own pages).
#include "bios.h"
#include "saturn.h"
#include "sh2_asm.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <vector>

namespace saturn {
namespace {

BiosHost g_host;
uint16_t* g_rom;

Asm At(uint32_t address) { return Asm(g_rom, 0, address); }

// ---- where things are ---------------------------------------------------------------------------

enum : uint32_t
{
    kHostCall = 0x200FFFF0,     // machine.inc hands writes here to BiosCall
    kEntry = 0x10, kBoot = 0x200, kBareRte = 0x300, kFault = 0x310, kInterrupts = 0x400, kInterruptBody = 0x500,
    kHostBody = 0x600, kServices = 0x800, kMaskTable = 0x1000, kSrTable = 0x1080, kHardwareTable = 0x1100, kMissing = 0x1300, kDiscStart = 0x1700,

    kHandlers = 0x06000900,     // + vector * 4: what programs registered for the SCU's interrupts
    kMask = 0x06000348,         // the SCU's interrupt mask as last set
    kClock = 0x06000324,
    kSemaphores = 0x06000B00,
    kTable = 0x06000200,        // pointers to the services, 128
    kSlaveEntry = 0x06000250, kSlaveStack = 0x060002AC, // in that table, but data: where the second processor starts, its stack
    kBupTable = 0x06000354,
    kScuMask = 0x25FE00A0, kScuStatus = 0x25FE00A4, kScuAck = 0x25FE00A8,
};

enum Service
{
    kSvcFault, kSvcPriorities, kSvcBupInit, kSvcBupPartition, kSvcBupFormat, kSvcBupStatus, kSvcBupWrite, kSvcBupRead,
    kSvcBupDelete, kSvcBupDirectory, kSvcBupVerify, kSvcBupGetDate, kSvcBupSetDate, kSvcDiscReady, kSvcMissing, kSvcCount
};
uint32_t g_service[kSvcCount]; // each one's stub
uint32_t g_bare_return;
uint32_t g_asked[128];           // how often a program called a service that isn't there, by its place in the table

// The SCU's interrupts: the level each one asks the processor for (Mednafen, src/ss/scu.inc, internal_tab and
// external_tab). Bit n of the mask register holds back source n; bit 15 all sixteen of the cartridge port.
const uint8_t kLevel[32] = { 15, 14, 13, 12, 11, 10, 9, 8, 8, 6, 6, 5, 3, 2, 0, 0, 7, 7, 7, 7, 4, 4, 4, 4, 1, 1, 1, 1, 1, 1, 1, 1 };

void PutLong(uint32_t at, uint32_t v) { g_rom[at / 2] = uint16_t(v >> 16); g_rom[at / 2 + 1] = uint16_t(v); }

// While a source is handled, everything of its level and below waits.
void DefaultPriorities()
{
    for (int s = 0; s < 32; s++)
    {
        uint32_t mask = 0;
        for (int other = 0; other < 14; other++)
            if (kLevel[other] <= kLevel[s]) mask |= 1u << other;
        if (kLevel[s] >= 7) mask |= 0xFFFF8000;
        PutLong(kMaskTable + s * 4, mask);
        PutLong(kSrTable + s * 4, uint32_t(kLevel[s]) << 4);
    }
}

// ---- the programs -------------------------------------------------------------------------------

void BuildBoot(const Config& config, uint32_t entry, bool from_disc)
{
    for (uint32_t at : { 0u, 8u }) // power on and manual reset: where to start, stack
    {
        PutLong(at, 0x20000000 | kBoot);
        PutLong(at + 4, config.master_stack);
    }
    PutLong(kEntry, entry);

    Asm a = At(kBoot);
    // Each processor's cache starts out as all-zero entries, which look like valid lines for addresses 0 to 0x3FF holding
    // zeros (Mednafen, sh7095.inc, TruePowerOn). The console's BIOS purges the cache before anything runs; without that, a
    // program that turns the cache on reads zeros from this ROM's first KB (constants of the code at kBoot and kFault).
    a.Const(1, 0xFFFFFE92); a.Set(0, 0x10); a.StoreB(1, 0); // CCR: purge, cache still off
    // the bus controller as every Saturn has it (values: Mednafen, src/ss/sh7095.inc, "Unusual ... register value")
    a.Const(1, 0xFFFFFFE0);
    a.Const(0, 0xA55A03F1); a.Store(1, 0); a.Add(1, 4);
    a.Const(0, 0xA55A00FC); a.Store(1, 0); a.Add(1, 4);
    a.Const(0, 0xA55A5555); a.Store(1, 0); a.Add(1, 4);
    a.Const(0, 0xA55A0078); a.Store(1, 0);
    // which processor is this? The second one's BCR1 has bit 15 set.
    a.Const(1, 0xFFFFFFE0); a.Load(0, 1); a.Const(2, 0x8000); a.Test(0, 2);
    const uint32_t second = a.BranchLater(false);
    // --- the first: hardware registers, then the program
    a.Const(1, kHardwareTable);
    const uint32_t next = a.pc;
    a.LoadNext(2, 1); a.LoadNext(3, 1);     // address (0 at the end), halfword
    a.Test(2, 2);
    const uint32_t done = a.BranchLater(true);
    a.StoreW(2, 3);
    a.Bra(next); a.Nop();
    a.Land(done);
    a.Const(0, 0x06000000); a.LoadVbr(0);
    a.Const(15, config.master_stack);
    if (from_disc) { a.Const(0, kDiscStart); a.Call(0); }
    a.Const(0, kEntry); a.Load(0, 0);
    a.Set(1, 0); a.LoadSr(1);               // interrupts open; the SCU still holds all of its own back
    a.Jump(0);
    // --- the second: where the program told it to start
    a.Land(second);
    a.Const(0, 0x06000400); a.LoadVbr(0);
    a.Const(0, 0x20000000 | kSlaveStack); a.Load(15, 0);  // a stack of the program's choice
    a.Test(15, 15);
    const uint32_t has_stack = a.BranchLater(false);
    a.Const(15, config.slave_stack);
    a.Land(has_stack);
    a.Const(0, 0x20000000 | kSlaveEntry); a.Load(0, 0);
    a.Set(1, 0); a.LoadSr(1);
    a.Jump(0);
    a.Pool();
    if (a.pc > kBareRte) throw std::logic_error("the BIOS replacement's start doesn't fit its place");

    // The state programs find after the BIOS (Kronos, YabauseSpeedySetup): SCU quiet, picture on, one plain layer.
    static const struct { uint32_t address; uint16_t value; } kHardware[] = {
        { 0xFFFFFEE0, 0x0001 }, // the first processor asks the SCU which interrupt it is (the second one keeps its own numbers)
        { 0x25FE00B0, 0x1FF0 }, { 0x25FE00B2, 0x1FF0 }, { 0x25FE00B4, 0x1FF0 }, { 0x25FE00B6, 0x1FF0 }, { 0x25FE00BA, 0x001F },
        { 0x25FE00A0, 0xFFFF }, { 0x25FE00A2, 0xFFFF },
        { 0x25F80000, 0x8000 }, { 0x25F80010, 0x0F44 }, { 0x25F80012, 0xFFFF }, { 0x25F80014, 0xFFFF }, { 0x25F80016, 0xFFFF },
        { 0x25F80018, 0xFFFF }, { 0x25F8001A, 0xFFFF }, { 0x25F8001C, 0xFFFF }, { 0x25F8001E, 0xFFFF }, { 0x25F80020, 0x0001 },
        { 0x25F80030, 0x8000 }, { 0x25F80040, 0x0303 }, { 0x25F80042, 0x0303 }, { 0x25F80078, 0x0001 }, { 0x25F8007C, 0x0001 },
        { 0x25F80088, 0x0001 }, { 0x25F8008C, 0x0001 }, { 0x25F800AE, 0x4000 }, { 0x25F800E0, 0x0020 }, { 0x25F800F8, 0x0007 },
        { 0x25F80110, 0x0001 }, { 0x25F80114, 0x0200 }, { 0x25F80116, 0x0200 }, { 0x25F80118, 0x0200 },
    };
    uint32_t at = kHardwareTable;
    for (const auto& h : kHardware) { PutLong(at, h.address); PutLong(at + 4, h.value); at += 8; }
    PutLong(at, 0); PutLong(at + 4, 0);
}

// Waits until the drive has read the disc's table of contents, then asks it what kind of disc that is. The drive answers
// that by itself, by reading the first sector (Mednafen, src/ss/cdb.cpp, COMMAND_AUTH_DEVICE); it hands out no data before.
// Commands: four words to 0x25890018 and on; bit 0 of 0x25890008 says that one was taken, bit 9 that such a question is answered.
void BuildDiscStart()
{
    Asm a = At(kDiscStart);
    a.Op(0x4F22);                                       // PR kept
    a.Const(8, 0x25890008);
    a.Const(5, 0xFDFE);                                 // clears bits 0 and 9
    const auto command = [&a](uint32_t first) {
        a.Mov(0, 5); a.Op(0x8180);                      // mov.w r0,@(0,r8)
        a.Const(0, first); a.Op(0x8188);                // mov.w r0,@(16,r8)
        a.Set(0, 0); a.Op(0x818A); a.Op(0x818C); a.Op(0x818E);
        const uint32_t wait = a.pc;
        a.Op(0x8580); a.Op(0xC801); a.BranchBack(true, wait);
        a.Op(0x8588); a.Mov(4, 0);                      // the answer's first word: R4; the others are read too, or it stays
        a.Op(0x858A); a.Op(0x858C); a.Op(0x858E);
    };
    const uint32_t again = a.pc;
    command(0x0000);                                    // how are you?
    a.Mov(0, 4); a.Op(0x4019); a.Op(0xC90F);            // shlr8 r0; and #15,r0
    a.Op(0x8801); a.BranchBack(false, again);           // until it says "paused"
    command(0xE000);
    a.Const(3, 0x200);
    const uint32_t looking = a.pc;
    a.Op(0x8580); a.Test(0, 3); a.BranchBack(true, looking);
    // The drive raised "disc changed" (bit 5) when the disc went in (Mednafen, src/ss/cdb.cpp, HIRQ_DCHG). The start has
    // dealt with that disc, so the program mustn't find the flag: NiGHTS' file library takes it for a new disc and won't
    // start, so the game loads no sound driver and later copies with a table from the empty sound memory over itself.
    a.Const(0, 0xFFDF); a.Op(0x8180);                   // mov.w r0,@(0,r8): writing 0 clears a bit, only bit 5 here
    a.Const(0, g_service[kSvcDiscReady]); a.Call(0);
    a.Op(0x4F26);
    a.Return();
    a.Pool();
}

void BuildInterrupts()
{
    Asm r = At(kBareRte);
    r.ReturnFromInterrupt();
    // One entry per source: R0 saved, then the source's number for the common part.
    for (int s = 0; s < 32; s++)
    {
        Asm e = At(kInterrupts + s * 8);
        e.Push(0); e.Bra(kInterruptBody); e.Set(0, s); e.Nop();
    }
    Asm a = At(kInterruptBody);
    for (int i = 1; i < 8; i++) a.Push(i);
    a.Op(0x4F22); a.Op(0x4F13);          // PR, GBR
    a.Const(1, kMask); a.Load(2, 1); a.Push(2);
    a.Times4(0);
    a.Const(3, kMaskTable); a.LoadIndexed(4, 3); a.Or(4, 2); a.Store(1, 4);
    a.Const(5, kScuMask); a.Store(5, 4);
    a.Const(3, kHandlers + 0x100); a.LoadIndexed(5, 3);
    a.Const(3, kSrTable); a.LoadIndexed(4, 3);
    a.LoadSr(4);
    a.Call(5);
    a.Const(0, 0xF0); a.LoadSr(0);
    a.Pop(2);
    a.Const(1, kMask); a.Store(1, 2);
    a.Const(3, kScuMask); a.Store(3, 2);
    a.Op(0x4F17); a.Op(0x4F26);
    for (int i = 7; i >= 0; i--) a.Pop(i);
    a.ReturnFromInterrupt();
    a.Pool();
}

// The way to the host. The frame, from its start: service, R4, R5, R6, R7, R0, R2, R1.
uint32_t BuildHostCalls(uint32_t at)
{
    Asm a = At(kHostBody);
    a.Push(2); a.Push(0); a.Push(7); a.Push(6); a.Push(5); a.Push(4); a.Push(1);
    a.Mov(2, 15);
    a.Const(1, 0x20000000); a.Or(2, 1);  // past the cache: the host changes memory
    a.Const(1, kHostCall); a.Store(1, 2);
    // what the host wrote for the caller mustn't be hidden by old cache lines: purge
    a.Const(1, 0xFFFFFE92); a.LoadB(0, 1); a.Op(0xCB10); a.StoreB(1, 0);
    a.LoadAt(0, 2, 20);
    a.Add(15, 24); a.Pop(2); a.Pop(1);
    a.Return();
    a.Pool();
    for (int s = 0; s < kSvcCount; s++)
    {
        Asm e = At(at);
        g_service[s] = at;
        e.Push(1); e.Bra(kHostBody); e.Set(1, s); e.Nop();
        at = e.pc;
    }
    Asm f = At(kFault);                       // a processor fault: say so, then stay here
    f.Mov(4, 15);
    f.Const(0, g_service[kSvcFault]); f.Call(0);
    const uint32_t stay = f.pc;
    f.Bra(stay); f.Nop();
    f.Pool();
    Asm bare = At(at);
    g_bare_return = at;
    bare.Return();
    return bare.pc;
}

void Link(uint32_t where, uint32_t to) // a pointer in low work RAM
{
    for (int i = 0; i < 4; i++) g_host.write(where + i, uint8_t(to >> (24 - 8 * i)));
}

void BuildServices(uint32_t at)
{
    auto begin = [&](uint32_t pointer) { at = (at + 3) & ~3u; Link(pointer, at); return At(at); };
    auto end = [&](Asm& a) { a.Pool(); at = a.pc; };
    // Every place in the table has something, so that a program that calls a service we don't have goes on, and the log names it.
    // Not the two places that hold data: where the second processor starts and its stack (0: the default). A stub's address in the
    // stack's place gave the second processor a stack in ROM, and it never reached its program.
    for (uint32_t i = 0; i < 128; i++)
    {
        g_asked[i] = 0;
        if (kTable + i * 4 == kSlaveEntry || kTable + i * 4 == kSlaveStack) continue;
        Asm a = At(kMissing + i * 8);
        a.Set(0, int(i)); a.Bra(g_service[kSvcMissing]); a.Nop();
        Link(kTable + i * 4, kMissing + i * 8);
    }
    // nothing to do here: memory clear, CD player, Video CD card, two CD start-up calls
    for (uint32_t p : { 0x06000210u, 0x0600026Cu, 0x06000274u, 0x0600029Cu, 0x060002DCu }) Link(p, g_bare_return);
    auto set_vector = [&](Asm& a, uint32_t otherwise) { // [R1 + R4 * 4] = R5, or `otherwise` for 0
        a.Mov(0, 4); a.Times4(0); a.Test(5, 5);
        const uint32_t given = a.BranchLater(false);
        a.Const(5, otherwise);
        a.Land(given);
        a.StoreIndexed(1, 5);
        a.Return();
    };
    auto get_vector = [](Asm& a) { a.Mov(0, 4); a.Times4(0); a.LoadIndexed(0, 1); a.Return(); };
    // the SCU's interrupts (called as functions), then the processor's own vectors
    { Asm a = begin(0x06000300); a.Const(1, kHandlers); set_vector(a, g_bare_return); end(a); }
    { Asm a = begin(0x06000304); a.Const(1, kHandlers); get_vector(a); end(a); }
    { Asm a = begin(0x06000310); a.ReadVbr(1); set_vector(a, kBareRte); end(a); }
    { Asm a = begin(0x06000314); a.ReadVbr(1); get_vector(a); end(a); }
    {   // take a semaphore: R0 = 1 if it was free
        Asm a = begin(0x06000330);
        a.Const(0, kSemaphores); a.AddReg(0, 4);
        a.Op(0x401B); a.Op(0x0029); a.Return(); end(a); // tas.b @r0; movt r0
    }
    { Asm a = begin(0x06000334); a.Const(0, kSemaphores); a.AddReg(0, 4); a.Set(1, 0); a.StoreB(0, 1); a.Return(); end(a); }
    auto ack = [](Asm& a, int mask) { // the cartridge port's interrupts go on when their mask bit is clear
        a.Const(1, 0x8000); a.Test(mask, 1);
        const uint32_t held = a.BranchLater(false);
        a.Const(1, kScuAck); a.Set(0, 1); a.Store(1, 0);
        a.Land(held);
    };
    {   // set the SCU's mask
        Asm a = begin(0x06000340);
        a.Const(1, kMask); a.Store(1, 4); a.Const(1, kScuMask); a.Store(1, 4);
        ack(a, 4);
        a.Return();
        end(a);
    }
    {   // change it: AND with R4, OR with R5; what R4 opens is cleared first
        Asm a = begin(0x06000344);
        a.Const(1, kMask); a.Load(2, 1); a.And(2, 4); a.Or(2, 5); a.Store(1, 2);
        a.Const(1, kScuStatus); a.Store(1, 4);
        a.Const(1, kScuMask); a.Store(1, 2);
        ack(a, 2);
        a.Return();
        end(a);
    }
    {   // the clock: R4 = 0 for 320 dots a line, else 352. The SMPC switches it, resets the picture and wakes us by NMI
        Asm a = begin(0x06000320);
        a.Const(1, kClock); a.Store(1, 4);
        a.Const(1, kScuMask); a.Set(0, -1); a.Store(1, 0);
        a.Set(2, 0x0F); a.Test(4, 4);
        const uint32_t small = a.BranchLater(true);
        a.Set(2, 0x0E);
        a.Land(small);
        a.Const(1, 0x20100063); a.Set(0, 1); a.StoreB(1, 0); // busy
        a.Const(3, 0x2010001F); a.StoreB(3, 2);
        const uint32_t wait = a.pc;
        a.LoadB(0, 1); a.Op(0xC801);                         // tst #1,r0
        a.BranchBack(false, wait);
        a.Const(1, kMask); a.Load(2, 1); a.Const(1, kScuMask); a.Store(1, 2);
        a.Return();
        end(a);
    }
    Link(0x06000280, g_service[kSvcPriorities]);
    Link(0x06000358, g_service[kSvcBupInit]);
}

// ---- memory by address --------------------------------------------------------------------------

uint32_t Get(uint32_t a, int bytes)
{
    uint32_t v = 0;
    for (int i = 0; i < bytes; i++) v = v << 8 | g_host.read(a + i);
    return v;
}
void Put(uint32_t a, uint32_t v, int bytes)
{
    for (int i = 0; i < bytes; i++) g_host.write(a + i, uint8_t(v >> 8 * (bytes - 1 - i)));
}

// ---- backup memory ------------------------------------------------------------------------------
// A save is a chain of blocks; block 0 holds the format's name, block 1 is unused. The first four bytes of a block are
// 0x80000000 in a save's first block, else 0. Then, in the first block: name (11), language, comment (10), date, size
// (4 each, big-endian), the numbers of the other blocks (2 each, 0 ends them) and the data, running on into those.

enum { kNameLength = 11, kDirectoryEntry = 36 };
enum BupResult { kOk = 0, kNotThere = 1, kNoSpace = 4, kNotFound = 5, kFound = 6, kNoMatch = 7, kBroken = 8 };
const char kFormatName[] = "BackUpRam Format";

struct Bup
{
    BackupDevice& d;
    uint32_t Blocks() const { return uint32_t(d.size / d.block); }
    uint8_t Read(size_t i) const { return i < d.size ? d.bytes[i ^ d.swap] : 0; }
    void Write(size_t i, uint8_t v) { if (i < d.size) d.bytes[i ^ d.swap] = v; }
    bool Starts(uint32_t b) const { return Read(size_t(b) * d.block) & 0x80; }
    // The first block holds the format's name, over and over. One that is whole is enough: a damaged byte there says
    // nothing about the saves behind it.
    bool Formatted() const
    {
        for (uint32_t at = 0; at + 16 <= d.block; at += 16)
        {
            int same = 0;
            while (same < 16 && Read(at + same) == uint8_t(kFormatName[same])) same++;
            if (same == 16) return true;
        }
        return false;
    }
    bool WriteFormatName() // true: something was wrong
    {
        bool changed = false;
        for (uint32_t i = 0; i < d.block; i++)
            if (Read(i) != uint8_t(kFormatName[i % 16])) { changed = true; Write(i, uint8_t(kFormatName[i % 16])); }
        return changed;
    }

    // Walks through a save's bytes behind the 34 of its header, across its blocks.
    struct Cursor
    {
        uint32_t block;
        std::vector<uint32_t> chain; // the blocks, first one included
        size_t index = 0;
        uint32_t offset = 34;
        size_t Next()
        {
            if (offset == block) { index++; offset = 4; }
            const size_t at = index < chain.size() ? size_t(chain[index]) * block + offset : SIZE_MAX;
            offset++;
            return at;
        }
    };
    // The save's blocks, and the cursor left at its data. False: the chain doesn't make sense.
    bool Chain(uint32_t first, Cursor& c) const
    {
        c = Cursor{ d.block, { first } };
        for (;;)
        {
            const size_t hi = c.Next(), lo = c.Next();
            if (hi == SIZE_MAX || lo == SIZE_MAX) return false;
            const uint32_t b = Read(hi) << 8 | Read(lo);
            if (!b) return true;
            if (b < 2 || b >= Blocks() || c.chain.size() > Blocks()) return false;
            c.chain.push_back(b);
        }
    }
    std::vector<bool> Used() const
    {
        std::vector<bool> used(Blocks());
        used[0] = used[1] = true;
        Cursor c{};
        for (uint32_t b = 2; b < Blocks(); b++)
            if (Starts(b))
            {
                Chain(b, c);
                for (uint32_t x : c.chain) used[x] = true;
            }
        return used;
    }
    uint32_t Free() const { uint32_t n = 0; for (bool u : Used()) n += !u; return n; }
    // Blocks for this many bytes: 30 + 2 of header and end mark, and each further block costs its own number (2) and 4.
    uint32_t Needed(uint32_t bytes) const { return 1 + (bytes + 32 + d.block - 6 - 1 - (d.block - 4)) / (d.block - 6); }
    uint32_t Find(uint32_t name, uint32_t from, bool prefix) const
    {
        for (uint32_t b = from; b < Blocks(); b++)
        {
            if (!Starts(b)) continue;
            bool same = true;
            for (int i = 0; i < kNameLength && same; i++)
            {
                const uint8_t want = g_host.read(name + i), have = Read(size_t(b) * d.block + 4 + i);
                if (!want && (prefix || !have)) break;
                same = want == have;
            }
            if (same) return b;
        }
        return 0;
    }
    uint32_t Size(uint32_t b) const
    {
        uint32_t n = 0;
        for (int i = 30; i < 34; i++) n = n << 8 | Read(size_t(b) * d.block + i);
        return n;
    }
    void Remove(uint32_t b) { Write(size_t(b) * d.block, 0); }
};

BackupDevice* Device(uint32_t n) { return n < 3 && g_host.device[n].bytes ? &g_host.device[n] : nullptr; }

void Format(BackupDevice& d)
{
    Bup m{ d };
    for (size_t i = d.block; i < d.size; i++) m.Write(i, 0);
    m.WriteFormatName();
    d.changed();
}

uint32_t BupWrite(Bup m, uint32_t info, uint32_t data, bool keep_old)
{
    const uint32_t old = m.Find(info, 2, false), size = Get(info + 28, 4);
    if (old && keep_old) return kFound;
    if (size > m.d.size) return kNoSpace;
    const uint32_t needed = m.Needed(size);
    std::vector<bool> used = m.Used();
    Bup::Cursor c{};
    if (old) // its blocks may be used again
    {
        m.Chain(old, c);
        for (uint32_t b : c.chain) used[b] = false;
    }
    c = Bup::Cursor{ m.d.block, {} };
    for (uint32_t b = 2; b < m.Blocks() && c.chain.size() < needed; b++)
        if (!used[b]) c.chain.push_back(b);
    if (c.chain.size() < needed) return kNoSpace; // the old one stays
    if (old) m.Remove(old);
    for (uint32_t b : c.chain)
        for (int i = 0; i < 4; i++) m.Write(size_t(b) * m.d.block + i, b == c.chain[0] && i == 0 ? 0x80 : 0);
    const size_t head = size_t(c.chain[0]) * m.d.block;
    bool ended = false;
    for (int i = 0; i < kNameLength; i++)
    {
        const uint8_t ch = g_host.read(info + i);
        ended |= !ch;
        m.Write(head + 4 + i, ended ? 0 : ch);
    }
    m.Write(head + 15, g_host.read(info + 22));
    for (int i = 0; i < 10; i++) m.Write(head + 16 + i, g_host.read(info + 12 + i));
    for (int i = 0; i < 8; i++) m.Write(head + 26 + i, g_host.read(info + 24 + i));
    for (size_t i = 1; i <= c.chain.size(); i++)
    {
        const uint32_t b = i < c.chain.size() ? c.chain[i] : 0;
        m.Write(c.Next(), uint8_t(b >> 8));
        m.Write(c.Next(), uint8_t(b));
    }
    for (uint32_t i = 0; i < size; i++) m.Write(c.Next(), g_host.read(data + i));
    m.d.changed();
    return kOk;
}

uint32_t BupDirectory(Bup m, uint32_t name, uint32_t room, uint32_t out)
{
    uint32_t count = 0;
    for (uint32_t b = 2; (b = m.Find(name, b, true)) != 0; b++) count++;
    if (count > room) return uint32_t(-int32_t(count)); // a bigger table is needed
    for (uint32_t b = 2; (b = m.Find(name, b, true)) != 0; b++, out += kDirectoryEntry)
    {
        const size_t head = size_t(b) * m.d.block;
        for (int i = 0; i < kNameLength; i++) g_host.write(out + i, m.Read(head + 4 + i));
        g_host.write(out + 11, 0);
        for (int i = 0; i < 10; i++) g_host.write(out + 12 + i, m.Read(head + 16 + i));
        g_host.write(out + 22, m.Read(head + 15));
        g_host.write(out + 23, 0);
        for (int i = 0; i < 8; i++) g_host.write(out + 24 + i, m.Read(head + 26 + i));
        Put(out + 32, m.Needed(m.Size(b)), 2);
        Put(out + 34, 0, 2);
    }
    return count;
}

// Days since the start of 1980 (years counted from March, so that the leap day comes last).
uint32_t Days(uint32_t year, uint32_t month, uint32_t day)
{
    const uint32_t y = year - (month < 3), m = (month + 9) % 12;
    return y * 365 + y / 4 - y / 100 + y / 400 + (m * 153 + 2) / 5 + day - 1 - 723120;
}

} // namespace

void BiosInstall(uint16_t* rom, const BiosHost& host, const Config& config, const Program& program)
{
    g_rom = rom;
    g_host = host;
    std::memset(rom, 0, 0x80000);
    BuildBoot(config, program.entry, program.from_disc);
    BuildInterrupts();
    DefaultPriorities();
    const uint32_t at = BuildHostCalls(kServices);
    BuildDiscStart();

    for (int v = 0; v < 128; v++)
    {
        const bool fault = v == 4 || v == 6 || v == 9 || v == 10; // illegal instruction, in a slot, address errors
        const bool scu = v >= 0x40 && v < 0x60;
        Link(0x06000000 + v * 4, fault ? uint32_t(kFault) : scu ? kInterrupts + (v - 0x40) * 8 : uint32_t(kBareRte));
        Link(0x06000400 + v * 4, fault ? uint32_t(kFault) : uint32_t(kBareRte));
        if (scu) Link(kHandlers + v * 4, g_bare_return);
    }
    BuildServices(at);
    Link(kMask, 0xFFFFFFFF);
    Link(kClock, 0);
    Link(kBupTable, 0);
    for (BackupDevice& d : g_host.device)
    {
        if (!d.bytes) continue;
        if (Bup m{ d }; !m.Formatted()) Format(d);
        else if (m.WriteFormatName()) d.changed();
    }
}

bool HasFormat(SaveKind kind, const void* data, size_t size)
{
    BackupDevice d{ const_cast<uint8_t*>(static_cast<const uint8_t*>(data)), size, kind == SaveKind::Internal ? kInternalBlock : kCartridgeBlock }; // (only read)
    return Bup{ d }.Formatted();
}

bool SaveUsable(SaveKind kind, const void* data, size_t size)
{
    const uint8_t* bytes = static_cast<const uint8_t*>(data);
    return kind == SaveKind::Clock || HasFormat(kind, data, size) || std::all_of(bytes, bytes + size, [](uint8_t b) { return !b; });
}

void BiosCall(uint32_t frame)
{
    const uint32_t service = Get(frame, 4), r4 = Get(frame + 4, 4), r5 = Get(frame + 8, 4), r6 = Get(frame + 12, 4),
                   r7 = Get(frame + 16, 4);
    uint32_t result = kOk;
    BackupDevice* d = Device(r4);
    const auto saved = [&] { return Bup{ *d }.Find(r5, 2, false); };
    char text[200];
    switch (service)
    {
    case kSvcFault: // R4: the stack as the processor left it: PC, SR
        std::snprintf(text, sizeof text, "the program hit an instruction or address it can't use at 0x%08X (SR 0x%03X, stack 0x%08X) and stopped", Get(r4, 4),
                      Get(r4 + 4, 4), r4); // the stack too: PC and SR read as 0 where it lies outside work RAM
        g_host.log(true, text);
        break;
    case kSvcPriorities: // 32 longs: SR for the source, mask to add
        for (int s = 0; s < 32; s++)
        {
            const uint32_t v = Get(r4 + s * 4, 4);
            PutLong(kSrTable + s * 4, v >> 16);
            PutLong(kMaskTable + s * 4, uint32_t(int32_t(int16_t(v))));
        }
        break;
    case kSvcBupInit: // R5: work area, which gets the function table; R6: three pairs (kind, partitions)
        Put(kBupTable, r5, 4);
        Put(r5, g_bare_return, 4);
        for (int i = 0; i < 10; i++) Put(r5 + 4 + i * 4, g_service[kSvcBupPartition + i], 4);
        for (int i = 0; i < 3; i++)
        {
            Put(r6 + i * 4, Device(i) ? i + 1 : 0, 2);
            Put(r6 + i * 4 + 2, Device(i) ? 1 : 0, 2);
        }
        break;
    case kSvcBupPartition: result = d ? kOk : kNotThere; break;
    case kSvcBupFormat:
        if (d) Format(*d);
        result = d ? kOk : kNotThere;
        break;
    case kSvcBupStatus: // R5: a save's size; R6: size, blocks, block size, free bytes, free blocks, what fits besides
        if (!d) { result = kNotThere; break; }
        {
            const Bup m{ *d };
            const uint32_t blocks = m.Free(), per_block = d->block - 6;
            const int64_t bytes = blocks ? int64_t(per_block) * blocks - 30 : 0, after = bytes - r5;
            const uint32_t out[6] = { uint32_t(d->size), m.Blocks(), d->block, uint32_t(bytes > 0 ? bytes : 0), blocks,
                                      uint32_t(after > 0 ? after / d->block : 0) };
            for (int i = 0; i < 6; i++) Put(r6 + i * 4, out[i], 4);
        }
        break;
    case kSvcBupWrite: result = d ? BupWrite(Bup{ *d }, r5, r6, r7 != 0) : uint32_t(kNotThere); break;
    case kSvcBupRead:
    case kSvcBupVerify:
        if (!d) { result = kNotThere; break; }
        if (const uint32_t b = saved())
        {
            const Bup m{ *d };
            Bup::Cursor c{};
            if (!m.Chain(b, c)) { result = kBroken; break; }
            for (uint32_t i = 0, n = m.Size(b); i < n && result == kOk; i++)
            {
                const size_t at = c.Next();
                if (at == SIZE_MAX) result = kBroken;
                else if (service == kSvcBupRead) g_host.write(r6 + i, m.Read(at));
                else if (g_host.read(r6 + i) != m.Read(at)) result = kNoMatch;
            }
        }
        else result = kNotFound;
        break;
    case kSvcBupDelete:
        if (!d) { result = kNotThere; break; }
        if (const uint32_t b = saved()) { Bup{ *d }.Remove(b); d->changed(); }
        else result = kNotFound;
        break;
    case kSvcBupDirectory: result = d ? BupDirectory(Bup{ *d }, r5, r6, r7) : 0; break;
    case kSvcBupGetDate: // R4 minutes since 1980, R5: year - 1980, month, day, hour, minute, weekday (0 = Sunday)
    {
        const uint32_t days = r4 / 1440;
        uint32_t year = 1980, month = 12;
        while (Days(year + 1, 1, 1) <= days) year++;
        while (Days(year, month, 1) > days) month--;
        const uint8_t out[6] = { uint8_t(year - 1980), uint8_t(month), uint8_t(days - Days(year, month, 1) + 1), uint8_t(r4 % 1440 / 60),
                                 uint8_t(r4 % 60), uint8_t((days + 2) % 7) };
        for (int i = 0; i < 6; i++) g_host.write(r5 + i, out[i]);
        result = Get(frame + 20, 4); // R0 stays
        break;
    }
    case kSvcBupSetDate:
        result = (Days(1980 + g_host.read(r4), g_host.read(r4 + 1), g_host.read(r4 + 2)) * 24 + g_host.read(r4 + 3)) * 60 + g_host.read(r4 + 4);
        break;
    case kSvcDiscReady: g_host.disc_ready(); break;
    case kSvcMissing: // R0: which
    {
        const uint32_t which = Get(frame + 20, 4) & 127;
        if (g_asked[which]++ < 3)
        {
            std::snprintf(text, sizeof text, "the program called the BIOS service at 0x%08X, which RecompArch doesn't have (R4 0x%X, R5 0x%X, R6 0x%X, R7 0x%X)",
                          kTable + which * 4, r4, r5, r6, r7);
            g_host.log(true, text);
        }
        break;
    }
    default:
        g_host.log(true, "a program asked the BIOS for something that isn't there");
        break;
    }
    Put(frame + 20, result, 4);
}

} // namespace saturn

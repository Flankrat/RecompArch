/*
    Copyright 2016-2026 melonDS team

    This file is part of melonDS.

    melonDS is free software: you can redistribute it and/or modify it under
    the terms of the GNU General Public License as published by the Free
    Software Foundation, either version 3 of the License, or (at your option)
    any later version.

    melonDS is distributed in the hope that it will be useful, but WITHOUT ANY
    WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
    FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.

    You should have received a copy of the GNU General Public License along
    with melonDS. If not, see http://www.gnu.org/licenses/.
*/
// From github.com/Flankrat/melonDS (branch kuruma-de-ds, commit 57516c68), a fork of melonDS, for RecompArch (Dec 2026).

#include <algorithm>
#include <cstring>

#include "CartRetailNavi.h"
#include "../NDSCart.h"
#include "../Platform.h"

namespace melonDS::NDSCart
{


static constexpr s32 SystemClock = 33513982;
static constexpr s32 TickCycles = SystemClock / CarNavi::TicksPerSecond;

// How long the controller takes to answer the wake-up byte. The driver ignores interrupts
// for the first few microseconds and then waits for one, so an immediate answer is lost.
// It goes on regardless after 20 ms, but at that pace it runs out of buffers during speech,
// and then never sends anything again.
static constexpr s32 WakeCycles = SystemClock / 5000;

CartRetailNavi::CartRetailNavi(std::unique_ptr<u8[]>&& rom, u32 len, u32 chipid, ROMListEntry romparams, std::unique_ptr<u8[]>&& sram, u32 sramlen, void* userdata) :
    CartRetail(std::move(rom), len, chipid, false, romparams, nullptr, 0, userdata, CartType::RetailNavi),
    Navi(Radio),
    Radio(*this, Navi)
{
    Navi.LoadTowns(ROM.get(), ROMLength);

    // no DS save type is this large, so the ROM list gives this game none
    SRAMLength = FlashSize;
    if (sram && sramlen == FlashSize)
        SRAM = std::move(sram);
    else
    {
        SRAM = std::make_unique<u8[]>(FlashSize);
        memset(SRAM.get(), 0xFF, FlashSize);
        if (sram) memcpy(SRAM.get(), sram.get(), std::min(sramlen, FlashSize));
    }
}

CartRetailNavi::~CartRetailNavi() = default;

void CartRetailNavi::Reset()
{
    CartRetail::Reset();
    RxLen = TxLen = TxPos = 0;
    SPIOpen = false;
    Waking = false;
    Radio.Reset();
    Navi.Reset();
    if (Slot) Slot->ScheduleCartTimer(TickCycles, 0);
}

void CartRetailNavi::DoSavestate(Savestate* file)
{
    CartRetail::DoSavestate(file);

    file->VarArray(RxBuf, sizeof(RxBuf));
    file->Var32(&RxLen);
    file->VarArray(TxBuf, sizeof(TxBuf));
    file->Var32(&TxLen);
    file->Var32(&TxPos);
    file->VarBool(&SPIOpen);
    file->VarBool(&Waking);
    file->Var32(&TickLeft);
    if (TickLeft > (u32)TickCycles) TickLeft = TickCycles;
    // the buffers are indexed by these unchecked
    if (RxLen > BufferSize) RxLen = 0;
    if (TxLen > BufferSize) TxLen = 0;
    if (TxPos > TxLen) TxPos = TxLen;

    Radio.DoSavestate(file);
    Navi.DoSavestate(file);
}

void CartRetailNavi::SetSlot(NDSCartSlot* slot) noexcept
{
    Slot = slot;
    if (Slot) Slot->ScheduleCartTimer(TickCycles, 0);
}

// The slot has a single timer, so the tick makes room for the wake-up and follows it.
void CartRetailNavi::Wake()
{
    if (!Slot || Waking) return;
    TickLeft = std::max(Slot->CartTimerRemaining() - WakeCycles, 1);
    Waking = true;
    Slot->ScheduleCartTimer(WakeCycles, 1);
}

void CartRetailNavi::OnTimer(u32 wake)
{
    if (wake)
    {
        Waking = false;
        if (Slot) Slot->ScheduleCartTimer((s32)TickLeft, 0);
        RaiseIRQ();
        return;
    }

    if (Navi.Tick()) Radio.Tick();
    SendPending();
    if (Slot) Slot->ScheduleCartTimer(TickCycles, 0);
}

void CartRetailNavi::SetNavi(bool powered, const NaviPosition& position)
{
    Navi.SetPosition(position);
    Radio.SetPowered(powered);
    SendPending();
}

// Out-of-range reads return 0xFF; out-of-range writes and erases are ignored.
void CartRetailNavi::Read(u32 addr, u8* out, u32 len)
{
    memset(out, 0xFF, len);
    if (addr < FlashSize) memcpy(out, &SRAM[addr], std::min(len, FlashSize - addr));
}

void CartRetailNavi::Write(u32 addr, const u8* in, u32 len)
{
    if (addr >= FlashSize) return;
    len = std::min(len, FlashSize - addr);
    memcpy(&SRAM[addr], in, len);
    Platform::WriteNDSSave(SRAM.get(), SRAMLength, addr, len, UserData);
}

void CartRetailNavi::EraseSector(u32 addr)
{
    if (addr >= FlashSize) return;
    addr &= ~(FlashSectorSize - 1);
    memset(&SRAM[addr], 0xFF, FlashSectorSize);
    Platform::WriteNDSSave(SRAM.get(), SRAMLength, addr, FlashSectorSize, UserData);
}

void CartRetailNavi::RaiseIRQ()
{
    if (Slot) Slot->RaiseCardIRQ();
}

bool CartRetailNavi::LoadNextPacket()
{
    if (TxPos < TxLen) return false;

    std::vector<u8> pkt;
    if (!Radio.NextPacket(pkt) || pkt.size() + 4 > BufferSize) return false;

    // type (2, LE) | length (2, BE) | packet
    TxBuf[0] = 0x01;
    TxBuf[1] = 0x00;
    TxBuf[2] = (u8)(pkt.size() >> 8);
    TxBuf[3] = (u8)pkt.size();
    memcpy(&TxBuf[4], pkt.data(), pkt.size());
    TxLen = (u32)pkt.size() + 4;
    TxPos = 0;
    return true;
}

void CartRetailNavi::SendPending()
{
    // mid-session the packet would go out in whatever is being clocked now
    if (!SPIOpen && LoadNextPacket()) RaiseIRQ();
}

void CartRetailNavi::SPISelect()
{
    SPIOpen = true;
    RxLen = 0;
}

u8 CartRetailNavi::SPITransmitReceive(u8 val)
{
    if (RxLen < BufferSize) RxBuf[RxLen++] = val;

    // 01: the DS writes. FF: wakes the controller. 02: the DS reads what is waiting.
    if (RxBuf[0] != 0x02 || TxPos >= TxLen) return 0x00;
    return TxBuf[TxPos++];
}

void CartRetailNavi::SPIRelease()
{
    SPIOpen = false;
    if (RxLen == 0)
    {
        SendPending();
        return;
    }

    if (RxLen >= 5 && RxBuf[0] == 0x01)
    {
        u32 len = (RxBuf[2] << 8) | RxBuf[3];
        if (len >= 1 && RxLen >= 4 + len)
            Radio.HostPacket(&RxBuf[4], len);
    }

    // The driver waits for the interrupt after waking the controller, and for as long as
    // a packet is not fully read. Raising it any more often makes it fall back to retries.
    LoadNextPacket();
    if (RxLen == 1 && RxBuf[0] == 0xFF) Wake();
    else if (TxPos < TxLen) RaiseIRQ();
}

}

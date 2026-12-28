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

#ifndef NDSCART_CARTRETAILNAVI_H
#define NDSCART_CARTRETAILNAVI_H

#include "CartRetail.h"
#include "BTSerialPeer.h"
#include "CarNavi.h"

namespace melonDS::NDSCart
{

// CartRetailNavi - Kuruma de DS (SPI BT controller, talking to a car navigation unit)
//
// The same controller and SPI framing as Pokémon Typing Adventure (see CartRetailBT), but
// with no save chip next to it and far more flash behind it.
class CartRetailNavi : public CartRetail, private BTSerialPeer::FlashBackend
{
public:
    CartRetailNavi(std::unique_ptr<u8[]>&& rom, u32 len, u32 chipid, ROMListEntry romparams, std::unique_ptr<u8[]>&& sram, u32 sramlen, void* userdata);
    ~CartRetailNavi() override;

    void Reset() override;
    void DoSavestate(Savestate* file) override;

    void SPISelect() override;
    void SPIRelease() override;
    u8 SPITransmitReceive(u8 val) override;

    /// Needed to raise IREQ_MC. Set when the cart is inserted, cleared when it is ejected.
    void SetSlot(NDSCartSlot* slot) noexcept;
    void OnTimer(u32 param);

    /// Switch the navigation unit on or off, and say where it is.
    void SetNavi(bool powered, const NaviPosition& position);

    [[nodiscard]] const NaviPosition& GetNaviPosition() const { return Navi.GetPosition(); }

    [[nodiscard]] bool IsNaviPowered() const { return Radio.IsPowered(); }

    /// Where the unit gets its maps and sends its sound. May be null.
    void SetNaviHost(NaviHost* host) { Navi.SetHost(host); }

    // The game uses the first 21 MB, for downloaded maps and saved drives, so 32 MB is
    // the likely size. A blank chip is right for a new save: the game formats it on first
    // start, which takes minutes, and then marks it with "NTRUZCJ" at 0xF000. Planting
    // that mark makes it skip formatting and report its data as corrupt.
    static constexpr u32 FlashSize = 0x2000000;
    static constexpr u32 FlashSectorSize = 0x1000;

private:
    void Read(u32 addr, u8* out, u32 len) override;
    void Write(u32 addr, const u8* in, u32 len) override;
    void EraseSector(u32 addr) override;

    bool LoadNextPacket();
    void SendPending();
    void RaiseIRQ();
    void Wake();

    NDSCartSlot* Slot = nullptr;

    // an ACL packet of the largest size the controller offers, and its headers
    static constexpr u32 BufferSize = 1040;
    u8 RxBuf[BufferSize] {};
    u32 RxLen = 0;
    u8 TxBuf[BufferSize] {};
    u32 TxLen = 0;
    u32 TxPos = 0;
    bool SPIOpen = false;
    u32 TickLeft = 0;           // while waking: cycles from the wake interrupt to the next tick
    bool Waking = false;

    CarNavi Navi;
    BTSerialPeer Radio;
};

}

#endif

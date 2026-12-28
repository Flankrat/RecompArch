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

#ifndef NDSCART_BTSERIALPEER_H
#define NDSCART_BTSERIALPEER_H

#include <deque>
#include <vector>

#include "../types.h"
#include "../Savestate.h"

namespace melonDS::NDSCart
{

// Kuruma de DS's Bluetooth controller together with the one device in range of it: a car
// navigation unit offering a serial port. This class is the radio and the link, from
// HCI through L2CAP and SDP up to RFCOMM. What is said over the serial port is CarNavi's.
//
// Packets carry the HCI packet type in byte 0: 0x01 command, 0x02 ACL data, 0x04 event.
class BTSerialPeer
{
public:
    // The controller's on-board flash, addressed as on the wire.
    struct FlashBackend
    {
        virtual ~FlashBackend() {}
        virtual void Read(u32 addr, u8* out, u32 len) = 0;
        virtual void Write(u32 addr, const u8* in, u32 len) = 0;
        virtual void EraseSector(u32 addr) = 0;
    };

    // The far end of the serial port.
    struct SerialPort
    {
        virtual ~SerialPort() {}
        virtual void SerialOpened() = 0;
        virtual void SerialClosed() = 0;
        virtual void SerialReceived(const u8* data, u32 len) = 0;
    };

    BTSerialPeer(FlashBackend& flash, SerialPort& port) : Flash(flash), Port(port) { Reset(); }

    void Reset() noexcept;
    void DoSavestate(Savestate* file);

    /// Whether the navigation unit is switched on. Turning it off drops the link.
    void SetPowered(bool on);
    [[nodiscard]] bool IsPowered() const { return Powered; }

    /// Feed one HCI packet from the DS.
    void HostPacket(const u8* data, u32 len);

    /// Take the next packet for the DS. False when nothing is waiting.
    bool NextPacket(std::vector<u8>& out);

    /// Two seconds have passed.
    void Tick();

    [[nodiscard]] bool SerialIsOpen() const noexcept { return DataDLCI != 0 && PortOpen; }

    /// Send over the serial port. Queued until the DS grants room for it.
    void SerialSend(const u8* data, u32 len);

private:
    void Event(u8 code, const std::vector<u8>& params);
    void CommandComplete(u16 opcode, const std::vector<u8>& ret = {0x00});
    void CommandStatus(u16 opcode, u8 status = 0x00);
    void HandleCommand(u16 opcode, const u8* p, u32 len);
    void AnswerInquiry();
    void LinkDown(u8 reason);

    void HandleACL(const u8* data, u32 len);
    void HandleL2CAP(u16 cid, const u8* data, u32 len);
    void HandleSignal(const u8* data, u32 len);
    void SendL2CAP(u16 cid, const std::vector<u8>& payload);
    void Signal(u8 code, u8 id, const std::vector<u8>& payload);

    void HandleSDP(u16 remotecid, const u8* data, u32 len);

    void HandleRFCOMM(const u8* data, u32 len);
    void HandleMux(const u8* data, u32 len);
    void SendRFCOMM(u8 dlci, u8 control, bool response, const std::vector<u8>& info, int credits = -1);
    void ClosePort();
    void PumpSerial();

    struct Channel
    {
        u16 LocalCID;
        u16 RemoteCID;
        u16 PSM;
    };
    Channel* FindChannel(u16 localcid);

    FlashBackend& Flash;
    SerialPort& Port;

    bool Powered = false;

    std::deque<std::vector<u8>> Outgoing;

    u32 InquiryTicksLeft;
    bool LinkUp;
    std::vector<Channel> Channels;
    u16 NextCID;
    u8 NextSignalID;
    std::vector<u8> Fragment;       // an L2CAP frame split over several ACL packets

    u16 RFCOMMRemoteCID;            // 0 while there is no RFCOMM session
    u8 DataDLCI;                    // 0 until the DS opens the serial port
    bool PortOpen;
    u32 FrameSize;
    u32 TxCredits;                  // frames the DS still has room for
    u32 RxSinceGrant;               // frames received since it was last given more room
    std::vector<u8> SerialQueue;
};

}

#endif // NDSCART_BTSERIALPEER_H

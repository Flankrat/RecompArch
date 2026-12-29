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

#include "BTSerialPeer.h"
#include "../Platform.h"

namespace melonDS::NDSCart
{

using Platform::Log;
using Platform::LogLevel;

using Bytes = std::vector<u8>;

// little-endian, as HCI carries it
static const u8 NaviAddr[6] = { 0x01, 0x5A, 0x4E, 0x3B, 0x26, 0x00 };

// Audio service, major class audio/video, minor class hands-free. The game's inquiry
// filter only lets a device through if all three of these bits are set (0x200408).
static const u8 NaviClass[3] = { 0x08, 0x04, 0x20 };

static const char NaviName[] = "CAR NAVI";

static constexpr u16 ConnHandle = 0x0042;
static constexpr u8 StatusPageTimeout = 0x04;

// Handed out when pairing and accepted back afterwards. Nothing verifies it.
static const u8 LinkKey[16] = "melonDS carnavi";

static constexpr u16 PSM_SDP = 0x0001;
static constexpr u16 PSM_RFCOMM = 0x0003;

static constexpr u8 SerialChannel = 1;

// RFCOMM control fields, without the poll/final bit
static constexpr u8 SABM = 0x2F, UA = 0x63, DM = 0x0F, DISC = 0x43, UIH = 0xEF, PF = 0x10;

// frames the DS may send before it has to wait for more room
static constexpr u32 CreditWindow = 7;

// The DS asks for frames of 935 bytes on a channel of 960, and sends them that size even to
// a unit that only agreed to less. Its own stack then drops them, and their credits are
// never returned.
static constexpr u16 ChannelMTU = 960;
static constexpr u32 MaxFrameSize = 935;

static u16 Get16(const u8* p) { return (u16)(p[0] | (p[1] << 8)); }
static u16 Get16BE(const u8* p) { return (u16)((p[0] << 8) | p[1]); }
static void Put16(Bytes& v, u16 x) { v.push_back((u8)x); v.push_back((u8)(x >> 8)); }
static void Put16BE(Bytes& v, u16 x) { v.push_back((u8)(x >> 8)); v.push_back((u8)x); }

void BTSerialPeer::Reset() noexcept
{
    Outgoing.clear();
    InquiryTicksLeft = 0;
    LinkUp = false;
    Channels.clear();
    NextCID = 0x0040;               // the ones below are reserved
    NextSignalID = 1;
    Fragment.clear();
    RFCOMMRemoteCID = 0;
    DataDLCI = 0;
    PortOpen = false;
    FrameSize = 127;
    TxCredits = 0;
    RxSinceGrant = 0;
    SerialQueue.clear();
}

static void SaveBytes(Savestate* file, Bytes& v)
{
    u32 n = (u32)v.size();
    file->Var32(&n);
    if (!file->Saving)
    {
        if (n > 0x100000) { file->Error = true; v.clear(); return; }
        v.resize(n);
    }
    if (n) file->VarArray(v.data(), n);
}

void BTSerialPeer::DoSavestate(Savestate* file)
{
    u32 n = (u32)Outgoing.size();
    file->Var32(&n);
    if (!file->Saving)
    {
        if (n > 4096) { file->Error = true; return; }
        Outgoing.assign(n, {});
    }
    for (Bytes& pkt : Outgoing) SaveBytes(file, pkt);

    n = (u32)Channels.size();
    file->Var32(&n);
    if (!file->Saving)
    {
        if (n > 256) { file->Error = true; return; }
        Channels.assign(n, {});
    }
    for (Channel& ch : Channels)
    {
        file->Var16(&ch.LocalCID);
        file->Var16(&ch.RemoteCID);
        file->Var16(&ch.PSM);
    }

    file->Var32(&InquiryTicksLeft);
    file->VarBool(&LinkUp);
    file->Var16(&NextCID);
    file->Var8(&NextSignalID);
    SaveBytes(file, Fragment);
    file->Var16(&RFCOMMRemoteCID);
    file->Var8(&DataDLCI);
    file->VarBool(&PortOpen);
    file->Var32(&FrameSize);
    file->Var32(&TxCredits);
    file->Var32(&RxSinceGrant);
    SaveBytes(file, SerialQueue);
    if (FrameSize == 0) FrameSize = 127;

    // The power switch is the user's, not the state's. If it is off, the link in the state
    // has just been lost.
    if (!file->Saving && !Powered && LinkUp) LinkDown(0x08);
}

void BTSerialPeer::SetPowered(bool on)
{
    if (Powered == on) return;
    Powered = on;
    if (!on && LinkUp) LinkDown(0x08);      // connection timeout: it just went silent
}

bool BTSerialPeer::NextPacket(Bytes& out)
{
    if (Outgoing.empty()) return false;
    out = std::move(Outgoing.front());
    Outgoing.pop_front();
    return true;
}

void BTSerialPeer::HostPacket(const u8* data, u32 len)
{
    if (len >= 4 && data[0] == 0x01 && len >= 4u + data[3])
        HandleCommand(Get16(&data[1]), &data[4], data[3]);
    else if (len >= 5 && data[0] == 0x02)
        HandleACL(&data[1], len - 1);
}

void BTSerialPeer::Tick()
{
    if (InquiryTicksLeft == 0) return;
    // switched on while the DS was looking
    if (Powered) { AnswerInquiry(); return; }
    if (--InquiryTicksLeft == 0) Event(0x01, {0x00});       // Inquiry Complete: nobody
}

// ---- HCI

void BTSerialPeer::Event(u8 code, const Bytes& params)
{
    Bytes pkt { 0x04, code, (u8)params.size() };
    pkt.insert(pkt.end(), params.begin(), params.end());
    Outgoing.push_back(std::move(pkt));
}

void BTSerialPeer::CommandComplete(u16 opcode, const Bytes& ret)
{
    Bytes p { 0x01, (u8)opcode, (u8)(opcode >> 8) };
    p.insert(p.end(), ret.begin(), ret.end());
    Event(0x0E, p);
}

void BTSerialPeer::CommandStatus(u16 opcode, u8 status)
{
    Event(0x0F, { status, 0x01, (u8)opcode, (u8)(opcode >> 8) });
}

void BTSerialPeer::AnswerInquiry()
{
    InquiryTicksLeft = 0;

    Bytes p { 0x01 };                                       // responses
    p.insert(p.end(), NaviAddr, NaviAddr + 6);
    p.insert(p.end(), { 0x01, 0x00, 0x00 });                // page scan mode R1, reserved
    p.insert(p.end(), NaviClass, NaviClass + 3);
    p.insert(p.end(), { 0x00, 0x00 });                      // clock offset
    Event(0x02, p);                                         // Inquiry Result
    Event(0x01, { 0x00 });                                  // Inquiry Complete
}

void BTSerialPeer::LinkDown(u8 reason)
{
    ClosePort();
    LinkUp = false;
    Channels.clear();
    Fragment.clear();
    RFCOMMRemoteCID = 0;
    Event(0x05, { 0x00, (u8)ConnHandle, (u8)(ConnHandle >> 8), reason });
}

void BTSerialPeer::HandleCommand(u16 opcode, const u8* p, u32 len)
{
    const u8 hlo = (u8)ConnHandle, hhi = (u8)(ConnHandle >> 8);
    auto withaddr = [](Bytes v, std::initializer_list<u8> rest = {})
    {
        v.insert(v.end(), NaviAddr, NaviAddr + 6);
        v.insert(v.end(), rest);
        return v;
    };
    auto address = [&] { return (u32)Get16(p) | ((u32)Get16(&p[2]) << 16); };

    switch (opcode)
    {
    case 0x0401: // Inquiry: LAP (3), length (units of 1.28 s), responses
        CommandStatus(opcode);
        // in two-second ticks, rounded up
        InquiryTicksLeft = std::max(1u, ((len >= 4 ? p[3] : 10u) * 128 + 199) / 200);
        if (Powered) AnswerInquiry();
        return;

    case 0x0402: // Inquiry Cancel
        InquiryTicksLeft = 0;
        CommandComplete(opcode);
        return;

    case 0x0405: // Create Connection
        CommandStatus(opcode);
        LinkUp = Powered;
        Event(0x03, withaddr({ (u8)(Powered ? 0x00 : StatusPageTimeout), hlo, hhi }, { 0x01, 0x00 }));
        return;

    case 0x0406: // Disconnect
        CommandStatus(opcode);
        LinkDown(0x16);                                     // ended by the DS
        return;

    case 0x040B: // Link Key Request Reply
    case 0x040D: // PIN Code Request Reply
        CommandComplete(opcode, withaddr({ 0x00 }));
        if (opcode == 0x040D)
        {
            Bytes ev = withaddr({});
            ev.insert(ev.end(), LinkKey, LinkKey + 16);
            ev.push_back(0x00);                             // a combination key
            Event(0x18, ev);                                // Link Key Notification
        }
        Event(0x06, { 0x00, hlo, hhi });                    // Authentication Complete
        return;

    case 0x040C: // Link Key Request Negative Reply
        CommandComplete(opcode, withaddr({ 0x00 }));
        Event(0x16, withaddr({}));                          // PIN Code Request
        return;

    case 0x040E: // PIN Code Request Negative Reply
        CommandComplete(opcode, withaddr({ 0x00 }));
        Event(0x06, { 0x05, hlo, hhi });                    // authentication failure
        return;

    case 0x0411: // Authentication Requested
        CommandStatus(opcode);
        Event(0x17, withaddr({}));                          // Link Key Request
        return;

    case 0x0413: // Set Connection Encryption
        CommandStatus(opcode);
        Event(0x08, { 0x00, hlo, hhi, (u8)(len >= 3 ? p[2] : 0) });
        return;

    case 0x0419: // Remote Name Request
        {
            CommandStatus(opcode);
            Bytes ev = withaddr({ (u8)(Powered ? 0x00 : StatusPageTimeout) });
            if (Powered) ev.insert(ev.end(), NaviName, NaviName + sizeof(NaviName) - 1);
            ev.resize(255);
            Event(0x07, ev);
        }
        return;

    case 0x041B: // Read Remote Supported Features
        CommandStatus(opcode);
        Event(0x0B, { 0x00, hlo, hhi, 0xFF, 0xFF, 0x8F, 0xFE, 0x9B, 0xFF, 0x79, 0x83 });
        return;

    case 0x041C: // Read Remote Extended Features: no Secure Simple Pairing, so a PIN is used
        CommandStatus(opcode);
        Event(0x23, { 0x00, hlo, hhi, (u8)(len >= 3 ? p[2] : 0), 0x01, 0, 0, 0, 0, 0, 0, 0, 0 });
        return;

    case 0x041D: // Read Remote Version Information: Bluetooth 2.1, Broadcom
        CommandStatus(opcode);
        Event(0x0C, { 0x00, hlo, hhi, 0x04, 0x0F, 0x00, 0x1B, 0x00 });
        return;

    case 0x041F: // Read Clock Offset
        CommandStatus(opcode);
        Event(0x1C, { 0x00, hlo, hhi, 0x00, 0x00 });
        return;

    case 0x040F: // Change Connection Packet Type
        CommandStatus(opcode);
        Event(0x1D, { 0x00, hlo, hhi, (u8)(len >= 4 ? p[2] : 0), (u8)(len >= 4 ? p[3] : 0) });
        return;

    case 0x0803: // Sniff Mode: handle, longest interval...
    case 0x0804: // Exit Sniff Mode
        CommandStatus(opcode);
        if (opcode == 0x0803 && len >= 4) Event(0x14, { 0x00, hlo, hhi, 0x02, p[2], p[3] });
        else Event(0x14, { 0x00, hlo, hhi, 0x00, 0x00, 0x00 });
        return;

    case 0x080B: // Switch Role
        CommandStatus(opcode);
        Event(0x12, withaddr({ 0x00 }, { (u8)(len >= 7 ? p[6] : 0) }));
        return;

    // What the chip in Pokémon Typing Adventure, which is the same one, says of itself:
    // recorded by windwakr (gist 812809405341775c3d9e42228f5b8696).
    case 0x1001: CommandComplete(opcode, { 0x00, 0x04, 0x17, 0x02, 0x04, 0x0F, 0x00, 0x20, 0x41 }); return;
    case 0x1003: CommandComplete(opcode, { 0x00, 0xFF, 0xFF, 0x8F, 0xFE, 0x9B, 0xFF, 0x79, 0x83 }); return;
    case 0x1005: CommandComplete(opcode, { 0x00, 0xFD, 0x03, 0x40, 0x08, 0x00, 0x01, 0x00 }); return;
    case 0xFC6E: CommandComplete(opcode, { 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }); return;
    case 0xFC79: CommandComplete(opcode, { 0x00, 0x13, 0x11, 0x15, 0x02, 0x17, 0x02 }); return;

    case 0x1009: // Read BD_ADDR
        CommandComplete(opcode, { 0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66 });
        return;

    case 0x0809: // Role Discovery: the DS is the master
        CommandComplete(opcode, { 0x00, hlo, hhi, 0x00 });
        return;

    // these name the connection they were for
    case 0x080D: // Write Link Policy Settings
    case 0x0811: // Sniff Subrating
    case 0x0C28: // Write Automatic Flush Timeout
    case 0x0C37: // Write Link Supervision Timeout
        CommandComplete(opcode, { 0x00, hlo, hhi });
        return;

    case 0x1405: // Read RSSI: as good as it gets
        CommandComplete(opcode, { 0x00, hlo, hhi, 0x00 });
        return;

    // The controller's flash: Kuruma de DS's own numbers for what Typing Adventure does
    // with 0xFC4C, 0xFC4D and 0xFF5E. Also from windwakr's notes.
    case 0xFCEC: // write: address (4), data
        if (len > 4) Flash.Write(address(), &p[4], len - 4);
        CommandComplete(opcode);
        return;

    case 0xFCED: // read: address (4), length
        {
            // an event has room for 251 bytes of data
            if (len < 5 || p[4] > 251) { CommandComplete(opcode, { 0x12 }); return; }
            Bytes ret(1 + p[4]);
            Flash.Read(address(), &ret[1], p[4]);
            CommandComplete(opcode, ret);
        }
        return;

    case 0xFCEE: // erase the 4 KB sector at an address
        if (len >= 4) Flash.EraseSector(address());
        CommandComplete(opcode);
        return;

    default:
        // configuration, which has nothing to configure here
        CommandComplete(opcode);
        return;
    }
}

// ---- L2CAP

void BTSerialPeer::HandleACL(const u8* data, u32 len)
{
    // the DS stops sending once it believes its allowance is all in flight
    Event(0x13, { 0x01, (u8)ConnHandle, (u8)(ConnHandle >> 8), 0x01, 0x00 });
    if (!LinkUp) return;

    u32 n = Get16(&data[2]);
    if (4 + n > len) return;

    // packet boundary flag 1 continues the frame before it
    if (((data[1] >> 4) & 3) != 1) Fragment.clear();
    if (Fragment.size() + n > 0x20000) { Fragment.clear(); return; }
    Fragment.insert(Fragment.end(), &data[4], &data[4 + n]);

    if (Fragment.size() < 4) return;
    u32 framelen = Get16(&Fragment[0]);
    if (Fragment.size() < 4 + framelen) return;

    Bytes frame = std::move(Fragment);
    Fragment.clear();
    HandleL2CAP(Get16(&frame[2]), &frame[4], framelen);
}

BTSerialPeer::Channel* BTSerialPeer::FindChannel(u16 localcid)
{
    for (Channel& ch : Channels)
        if (ch.LocalCID == localcid) return &ch;
    return nullptr;
}

void BTSerialPeer::SendL2CAP(u16 cid, const Bytes& payload)
{
    Bytes pkt { 0x02 };
    Put16(pkt, ConnHandle | 0x2000);                        // start of a frame
    Put16(pkt, (u16)(payload.size() + 4));
    Put16(pkt, (u16)payload.size());
    Put16(pkt, cid);
    pkt.insert(pkt.end(), payload.begin(), payload.end());
    Outgoing.push_back(std::move(pkt));
}

void BTSerialPeer::Signal(u8 code, u8 id, const Bytes& payload)
{
    Bytes v { code, id };
    Put16(v, (u16)payload.size());
    v.insert(v.end(), payload.begin(), payload.end());
    SendL2CAP(0x0001, v);
}

void BTSerialPeer::HandleL2CAP(u16 cid, const u8* data, u32 len)
{
    if (cid == 0x0001)
    {
        // one frame may hold several commands
        while (len >= 4 && 4u + Get16(&data[2]) <= len)
        {
            u32 n = 4 + Get16(&data[2]);
            HandleSignal(data, n);
            data += n;
            len -= n;
        }
        return;
    }

    Channel* ch = FindChannel(cid);
    if (!ch) return;
    if (ch->PSM == PSM_SDP) HandleSDP(ch->RemoteCID, data, len);
    else if (ch->PSM == PSM_RFCOMM) HandleRFCOMM(data, len);
}

void BTSerialPeer::HandleSignal(const u8* data, u32 len)
{
    const u8 code = data[0], id = data[1];
    const u8* p = &data[4];
    len -= 4;

    switch (code)
    {
    case 0x02: // Connection Request: PSM, the DS's channel
        {
            if (len < 4) return;
            u16 psm = Get16(p), theirs = Get16(&p[2]);
            bool known = (psm == PSM_SDP || psm == PSM_RFCOMM) && Channels.size() < 64;
            u16 ours = known ? NextCID++ : 0;

            Bytes r;
            Put16(r, ours);
            Put16(r, theirs);
            Put16(r, known ? 0x0000 : 0x0002);              // or: no such service
            Put16(r, 0x0000);
            Signal(0x03, id, r);
            if (!known)
            {
                Log(LogLevel::Warn, "Kuruma de DS: asked the navi for unknown PSM %04X\n", psm);
                return;
            }

            Channels.push_back({ ours, theirs, psm });
            if (psm == PSM_RFCOMM) RFCOMMRemoteCID = theirs;

            Bytes c;
            Put16(c, theirs);
            Put16(c, 0x0000);
            c.push_back(0x01); c.push_back(0x02);           // MTU
            Put16(c, ChannelMTU);
            Signal(0x04, NextSignalID++, c);
            if (NextSignalID == 0) NextSignalID = 1;
        }
        return;

    case 0x04: // Configuration Request
        {
            if (len < 4) return;
            Channel* ch = FindChannel(Get16(p));
            if (!ch) return;
            Bytes r;
            Put16(r, ch->RemoteCID);
            Put16(r, 0x0000);
            Put16(r, 0x0000);                               // accepted
            Signal(0x05, id, r);
        }
        return;

    case 0x06: // Disconnection Request
        {
            if (len < 4) return;
            u16 ours = Get16(p);
            Channel* ch = FindChannel(ours);
            if (!ch) return;
            if (ch->PSM == PSM_RFCOMM) { ClosePort(); RFCOMMRemoteCID = 0; }
            Signal(0x07, id, Bytes(p, p + 4));
            Channels.erase(Channels.begin() + (ch - Channels.data()));
        }
        return;

    case 0x08: // Echo Request
        Signal(0x09, id, Bytes(p, p + len));
        return;

    case 0x0A: // Information Request: nothing beyond the basics
        {
            if (len < 2) return;
            Bytes r { p[0], p[1], 0x00, 0x00 };
            r.resize(p[0] == 0x01 ? 6 : 8);
            Signal(0x0B, id, r);
        }
        return;

    case 0x01: case 0x03: case 0x05: case 0x07: case 0x09: case 0x0B:
        return;                                             // responses

    default:
        Signal(0x01, id, { 0x00, 0x00 });                   // not understood
        return;
    }
}

// ---- SDP: one record, a serial port

namespace
{

Bytes Seq(std::initializer_list<Bytes> parts)
{
    Bytes body;
    for (const Bytes& b : parts) body.insert(body.end(), b.begin(), b.end());
    Bytes v { 0x35, (u8)body.size() };
    v.insert(v.end(), body.begin(), body.end());
    return v;
}
Bytes UUID(u16 u) { return { 0x19, (u8)(u >> 8), (u8)u }; }
Bytes Num16(u16 u) { return { 0x09, (u8)(u >> 8), (u8)u }; }
Bytes Num8(u8 u) { return { 0x08, u }; }
Bytes Text(const char* s)
{
    Bytes v { 0x25, (u8)strlen(s) };
    v.insert(v.end(), s, s + strlen(s));
    return v;
}

struct Attribute { u16 ID; Bytes Value; };

const std::vector<Attribute>& SerialRecord()
{
    static const std::vector<Attribute> record =
    {
        { 0x0000, { 0x0A, 0x00, 0x01, 0x00, 0x01 } },                       // record handle
        { 0x0001, Seq({ UUID(0x1101) }) },                                  // Serial Port
        { 0x0004, Seq({ Seq({ UUID(0x0100) }),                              // over L2CAP,
                        Seq({ UUID(0x0003), Num8(SerialChannel) }) }) },    // RFCOMM channel
        { 0x0005, Seq({ UUID(0x1002) }) },                                  // public browse group
        { 0x0009, Seq({ Seq({ UUID(0x1101), Num16(0x0100) }) }) },          // profile version
        { 0x0100, Text("SerialPort") },
    };
    return record;
}

// One SDP data element: where its contents start and how long they are.
bool Element(const u8* p, u32 len, u32& hdr, u32& n)
{
    if (len < 1) return false;
    u8 size = p[0] & 7;
    if ((p[0] >> 3) == 0) { hdr = 1; n = 0; return true; }
    if (size < 5) { hdr = 1; n = 1u << size; }
    else if (size == 5) { if (len < 2) return false; hdr = 2; n = p[1]; }
    else if (size == 6) { if (len < 3) return false; hdr = 3; n = Get16BE(&p[1]); }
    else return false;
    return hdr + n <= len;
}

}

void BTSerialPeer::HandleSDP(u16 cid, const u8* data, u32 len)
{
    if (len < 5) return;
    const u8 pdu = data[0];
    const u16 tid = Get16BE(&data[1]);
    const u8* p = &data[5];
    u32 left = std::min<u32>(len - 5, Get16BE(&data[3]));

    auto reply = [&](u8 code, const Bytes& params)
    {
        Bytes v { code };
        Put16BE(v, tid);
        Put16BE(v, (u16)params.size());
        v.insert(v.end(), params.begin(), params.end());
        SendL2CAP(cid, v);
    };
    auto bad = [&] { reply(0x01, { 0x00, 0x03 }); };

    // ServiceSearchPattern: the record must have every UUID in it
    bool match = true;
    if (pdu == 0x02 || pdu == 0x06)
    {
        u32 hdr, n;
        if (!Element(p, left, hdr, n)) return bad();
        for (u32 i = 0; i < n;)
        {
            u32 h, m;
            const u8* e = &p[hdr + i];
            if (!Element(e, n - i, h, m) || (e[0] >> 3) != 3 || (m != 2 && m != 4 && m != 16)) return bad();
            u16 u = (m == 2) ? Get16BE(&e[h]) : Get16BE(&e[h + 2]);
            if (u != 0x1101 && u != 0x0100 && u != 0x0003 && u != 0x1002) match = false;
            if (!match) Log(LogLevel::Debug, "Kuruma de DS: SDP search for %04X\n", u);
            i += h + m;
        }
        p += hdr + n;
        left -= hdr + n;
    }
    else if (pdu == 0x04)
    {
        if (left < 4) return bad();
        p += 4;                                             // there is only one record
        left -= 4;
    }
    else return bad();

    if (left < 2) return bad();
    u32 limit = Get16BE(p);
    p += 2;
    left -= 2;

    if (pdu == 0x02)
    {
        if (match) reply(0x03, { 0x00, 0x01, 0x00, 0x01, 0x00, 0x01, 0x00, 0x01, 0x00 });
        else reply(0x03, { 0x00, 0x00, 0x00, 0x00, 0x00 });
        return;
    }

    // AttributeIDList: single IDs and ranges
    u32 hdr, n;
    if (!Element(p, left, hdr, n)) return bad();
    Bytes attrs;
    for (const Attribute& a : SerialRecord())
    {
        bool wanted = false;
        for (u32 i = 0; i < n;)
        {
            u32 h, m;
            const u8* e = &p[hdr + i];
            if (!Element(e, n - i, h, m)) return bad();
            if (m == 2 && Get16BE(&e[h]) == a.ID) wanted = true;
            if (m == 4 && Get16BE(&e[h]) <= a.ID && a.ID <= Get16BE(&e[h + 2])) wanted = true;
            i += h + m;
        }
        if (!wanted || !match) continue;
        Bytes id = Num16(a.ID);
        attrs.insert(attrs.end(), id.begin(), id.end());
        attrs.insert(attrs.end(), a.Value.begin(), a.Value.end());
    }
    p += hdr + n;
    left -= hdr + n;

    Bytes list { 0x35, (u8)attrs.size() };
    list.insert(list.end(), attrs.begin(), attrs.end());
    if (pdu == 0x06)
    {
        if (!match) list.clear();
        Bytes outer { 0x35, (u8)list.size() };
        outer.insert(outer.end(), list.begin(), list.end());
        list = outer;
    }

    // continuation state: where the last answer stopped
    u32 from = (left >= 3 && p[0] == 2) ? Get16BE(&p[1]) : 0;
    if (from > list.size()) return bad();
    u32 chunk = std::min<u32>({ (u32)list.size() - from, std::max(limit, 1u), 512 });

    Bytes r;
    Put16BE(r, (u16)chunk);
    r.insert(r.end(), list.begin() + from, list.begin() + from + chunk);
    if (from + chunk < list.size()) { r.push_back(0x02); Put16BE(r, (u16)(from + chunk)); }
    else r.push_back(0x00);
    reply(pdu + 1, r);
}

// ---- RFCOMM

static u8 FCS(const u8* data, u32 len)
{
    u8 crc = 0xFF;
    while (len--)
    {
        crc ^= *data++;
        for (int i = 0; i < 8; i++) crc = (crc & 1) ? (crc >> 1) ^ 0xE0 : crc >> 1;
    }
    return 0xFF - crc;
}

void BTSerialPeer::SendRFCOMM(u8 dlci, u8 control, bool response, const Bytes& info, int credits)
{
    // The DS opened the session, so its commands and our responses carry the C/R bit.
    Bytes v { (u8)((dlci << 2) | (response ? 2 : 0) | 1), control };
    u32 n = (u32)info.size();
    if (n < 128) v.push_back((u8)((n << 1) | 1));
    else { v.push_back((u8)(n << 1)); v.push_back((u8)(n >> 7)); }
    // the checksum leaves out the length in data frames
    u8 fcs = FCS(v.data(), (control & ~PF) == UIH ? 2 : (u32)v.size());
    if (credits >= 0) v.push_back((u8)credits);
    v.insert(v.end(), info.begin(), info.end());
    v.push_back(fcs);
    SendL2CAP(RFCOMMRemoteCID, v);
}

void BTSerialPeer::HandleRFCOMM(const u8* data, u32 len)
{
    if (len < 4) return;
    const u8 dlci = data[0] >> 2;
    const u8 control = data[1];
    u32 pos = 3, n = data[2] >> 1;
    if (!(data[2] & 1)) { n |= data[3] << 7; pos = 4; }

    switch (control & ~PF)
    {
    case SABM:
        if (dlci == 0 || (dlci >> 1) == SerialChannel)
        {
            SendRFCOMM(dlci, UA | PF, true, {});
            if (dlci) DataDLCI = dlci;
        }
        else SendRFCOMM(dlci, DM | PF, true, {});
        return;

    case DISC:
        SendRFCOMM(dlci, UA | PF, true, {});
        ClosePort();
        return;

    case UIH:
        {
            bool grant = dlci && (control & PF);
            u32 add = 0;
            if (grant) { if (pos >= len) return; add = data[pos++]; }
            if (pos + n + 1 > len) return;
            if (dlci == 0) { HandleMux(&data[pos], n); return; }
            if (dlci != DataDLCI) return;

            TxCredits += add;
            if (n)
            {
                if (++RxSinceGrant >= CreditWindow / 2)
                {
                    SendRFCOMM(DataDLCI, UIH | PF, false, {}, (int)RxSinceGrant);
                    RxSinceGrant = 0;
                }
                Port.SerialReceived(&data[pos], n);
            }
            PumpSerial();
        }
        return;
    }
}

void BTSerialPeer::HandleMux(const u8* data, u32 len)
{
    if (len < 2) return;
    const u8 type = data[0] & ~2;
    const bool command = data[0] & 2;
    u32 n = data[1] >> 1;
    if (2 + n > len) return;
    if (!command) return;

    // the usual answer is the request again, marked as a response
    Bytes r(data, data + 2 + n);
    r[0] = type;

    switch (type)
    {
    case 0x81: // Parameter Negotiation: DLCI, flow control, priority, timer, frame size, retries, credits
        if (n < 8) return;
        FrameSize = std::max<u32>(23, std::min<u32>(Get16(&data[6]), MaxFrameSize));
        TxCredits = data[9] & 7;
        r[3] = 0xE0;                                        // credits: yes
        r[6] = (u8)FrameSize;
        r[7] = (u8)(FrameSize >> 8);
        r[9] = CreditWindow;
        break;

    case 0xE1: // Modem Status: the last step of opening a port
        SendRFCOMM(0, UIH, false, r);
        if (n >= 2 && (data[2] >> 2) == DataDLCI && !PortOpen)
        {
            SendRFCOMM(0, UIH, false, { 0xE3, 0x05, data[2], 0x8D });
            PortOpen = true;
            Port.SerialOpened();
            PumpSerial();
        }
        return;

    case 0x91: // Remote Port Negotiation: baud rates mean nothing here
    case 0x51: // Remote Line Status
    case 0x21: // Test
        break;

    default:
        r = { 0x11, 0x03, data[0] };                        // not supported
        break;
    }
    SendRFCOMM(0, UIH, false, r);
}

void BTSerialPeer::ClosePort()
{
    bool wasopen = PortOpen;
    PortOpen = false;
    DataDLCI = 0;
    TxCredits = 0;
    RxSinceGrant = 0;
    SerialQueue.clear();
    if (wasopen) Port.SerialClosed();
}

void BTSerialPeer::SerialSend(const u8* data, u32 len)
{
    if (!SerialIsOpen()) return;
    SerialQueue.insert(SerialQueue.end(), data, data + len);
    PumpSerial();
}

void BTSerialPeer::PumpSerial()
{
    size_t sent = 0;
    while (PortOpen && TxCredits && sent < SerialQueue.size())
    {
        size_t n = std::min<size_t>(FrameSize, SerialQueue.size() - sent);
        SendRFCOMM(DataDLCI, UIH, false, Bytes(SerialQueue.begin() + sent, SerialQueue.begin() + sent + n));
        sent += n;
        TxCredits--;
    }
    SerialQueue.erase(SerialQueue.begin(), SerialQueue.begin() + sent);
}

}

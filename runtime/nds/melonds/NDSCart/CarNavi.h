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

#ifndef NDSCART_CARNAVI_H
#define NDSCART_CARNAVI_H

#include <string>
#include <vector>

#include "BTSerialPeer.h"

namespace melonDS::NDSCart
{

/// Where the car is, as a GPS receiver would tell it (WGS 84).
struct NaviPosition
{
    double Latitude = 35.681236;    // Tokyo Station
    double Longitude = 139.767125;
    u32 Heading = 0;                // degrees clockwise from north
    u32 Speed = 0;                  // km/h
};

/// What the navigation unit needs from the outside world. Called on the emulation thread.
class NaviHost
{
public:
    virtual ~NaviHost() {}

    /// Start drawing a map around a point, for one of a few slots. A newer request for a
    /// slot replaces the one before it.
    virtual void RequestMap(u32 slot, double latitude, double longitude) = 0;

    /// Collect that map once it is finished: CarNavi::MapSize squared, colours from
    /// CarNavi::NearestColor(), laid out as CarNavi::MapPixelPosition() says.
    virtual bool TakeMap(u32 slot, std::vector<u8>& pixels) = 0;

    /// Sound for the car's speakers, mono.
    virtual void PlaySound(const s16* samples, u32 count, u32 rate) = 0;

    /// Whatever is still playing should stop.
    virtual void StopSound() = 0;
};

// The car navigation unit: the far end of Kuruma de DS's serial port.
//
// The protocol was worked out from the game (see the notes in CarNavi.cpp); nothing about
// it was documented. The game asks and the unit answers, except for the position, which
// the unit sends on its own and which the game needs in order to stay connected.
class CarNavi : public BTSerialPeer::SerialPort
{
public:
    static constexpr u32 TicksPerSecond = 10;
    static constexpr u32 MapSize = 1024;

    explicit CarNavi(BTSerialPeer& radio) : Radio(radio) {}

    void Reset();
    void DoSavestate(Savestate* file);

    /// A tenth of a second has passed. True once every two seconds.
    bool Tick();

    /// Put the car somewhere. From there it drives on by itself, at its speed and heading.
    void SetPosition(const NaviPosition& position) { Position = position; }
    [[nodiscard]] const NaviPosition& GetPosition() const { return Position; }
    void SetHost(NaviHost* host) { Host = host; }

    /// Read the game's table of Japan's towns out of its ROM, to tell which one the car is in.
    void LoadTowns(const u8* rom, u32 romlen);

    /// The number Japan gives the town nearest to a point: prefecture * 1000 + town.
    [[nodiscard]] u32 TownAt(s32 lat, s32 lon) const;

    // The game's coordinates: 1/921600 of a degree, on the Tokyo Datum that Japanese maps
    // used before 2002. It lies some 450 m from what GPS gives.
    static void ToMap(double latitude, double longitude, s32& lat, s32& lon);
    static void FromMap(double lat, double lon, double& latitude, double& longitude);

    /// The point a pixel of a map shows, given the point the map was asked for.
    static void MapPixelPosition(double centerlat, double centerlon, int x, int y, double& latitude, double& longitude);

    /// The closest colour in the palette the game shows maps with.
    static u8 NearestColor(u8 r, u8 g, u8 b);

    /// Compress an image the way the game expects maps. One too busy to fit in limit bytes
    /// loses its finest details.
    static std::vector<u8> EncodeImage(const u8* pixels, u32 stride, u32 width, u32 height, u32 limit);

    /// A whole map as a file, for the game to keep on its card.
    static std::vector<u8> BuildMapFile(const std::vector<u8>& pixels, s32 lat, s32 lon);

    void SerialOpened() override;
    void SerialClosed() override;
    void SerialReceived(const u8* data, u32 len) override;

private:
    using Bytes = std::vector<u8>;

    void HandleRequest(const std::string& code, u16 sequence, const u8* body, u32 len);
    void Send(const char* code, u16 sequence, const Bytes& body);
    void SendStatus();
    void Drive();

    void PrepareMap(u32 slot, u16 sequence, const u8* body, u32 len);
    void DownloadMap(u16 sequence, const u8* body, u32 len);
    void FetchMaps(u16 sequence, const u8* body, u32 len);
    void FinishMaps();
    void PlayStream(const u8* body, u32 len);

    BTSerialPeer& Radio;
    NaviHost* Host = nullptr;
    NaviPosition Position;

    struct Town { s32 Lat, Lon; u32 Code; };
    std::vector<Town> Towns;

    bool Started = false;           // between the game's Initialize and Finalize
    u32 TickCount = 0;
    Bytes Received;

    struct Map
    {
        s32 Lat = 0, Lon = 0;
        u16 Sequence = 0;           // of the request that waits for this map
        u32 TicksLeft = 0;          // until it is answered without one, 0 if none waits
        bool Wanted = false;
        Bytes Pixels;               // empty until drawn; not in savestates
    };
    static constexpr u32 NumMaps = 4;
    static constexpr u32 SaveSlot = 3;      // the game itself uses 0 and 1
    Map Maps[NumMaps];
    Bytes MapFile;                  // from the last SaveMap, for DownLoadMap

    // the ADPCM decoder's state carries on from one packet to the next
    s32 SoundLevel = 0;
    s32 SoundStep = 0;
    static constexpr u32 StreamRate = 11025;
    u8 StreamTrack = 0xFF;
    bool HoldStream = false;
    std::vector<s16> HeldStream;
};

}

#endif // NDSCART_CARNAVI_H

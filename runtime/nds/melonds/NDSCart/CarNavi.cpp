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
// From github.com/Flankrat/melonDS (branch kuruma-de-ds, commit 57516c68), a fork of melonDS. Modified for RecompArch (Dec 2026): two map colours instead of twenty.

#include <algorithm>
#include <cmath>
#include <cstring>

#include "CarNavi.h"
#include "../Platform.h"

// How the game and the navigation unit talk
// -----------------------------------------
// Every message has a 16-byte header. Numbers are big-endian, and signed ones have a sign
// bit rather than being two's complement.
//
//   0  version, 1            6  sequence number; an answer repeats the request's
//   1  command, 2 letters    8  1, 1
//   3  'n', 'n'             10  length of the body that follows
//   5  4                    12  result, 0
//                           14  CRC-16/XMODEM of the 14 bytes before it
//
// An answer has the command of its request. The game knows these (its own names for them
// are still in its RTTI, as mcl::MCL_REQPARAM__*):
//
//   in  Initialize          py  PlaySound            rt  Route
//   fi  Finalize            ls  LoadSound            rp  GetTourPoint
//   ps  periodic status     os  OperationSound       pi  PoiSearch
//   ns  GetNaviStatus       ts  TxStream             pl  PoiGetList
//   gs  GetScaleList        tp  SetTrackProp         pd  PoiGetDetail
//   pm  PrepareMap          cs  ChangeSoundSetting   pc  PoiCancel
//   fm  FetchMap            ca  ChangeAmpSetting     pp  progress of a PoiSearch
//   mm  FetchMapMulti       mh  GetHomeInfo          as  ArdSrch
//   ol  GetOverlay          sv  SaveMap              ad  ArdGetDtl
//   ar  GetAreaInformation  dl  DownLoadMap          ai  ArdGetIcon
//
// "ps" is not asked for. The game gives up on a unit that doesn't tell it a position and a
// town within ten seconds of Initialize, or that goes quiet for thirty.

namespace melonDS::NDSCart
{

using Platform::Log;
using Platform::LogLevel;

namespace
{

using Bytes = std::vector<u8>;

constexpr double UnitsPerDegree = 921600.0;

// a map pixel, in the game's units
constexpr double UnitsPerPixelX = 20.0;
constexpr double UnitsPerPixelY = 16.5;

void Put8(Bytes& v, u32 x) { v.push_back((u8)x); }
void Put16(Bytes& v, u32 x) { v.push_back((u8)(x >> 8)); v.push_back((u8)x); }
void Put32(Bytes& v, u32 x) { Put16(v, x >> 16); Put16(v, x & 0xFFFF); }
u32 Get16(const u8* p) { return (p[0] << 8) | p[1]; }
u32 Get32(const u8* p) { return (Get16(p) << 16) | Get16(p + 2); }
u32 Get16LE(const u8* p) { return p[0] | (p[1] << 8); }
u32 Get32LE(const u8* p) { return Get16LE(p) | (Get16LE(p + 2) << 16); }

u16 HeaderCRC(const u8* p)
{
    u16 crc = 0;
    for (int i = 0; i < 14; i++)
    {
        crc ^= (u16)(p[i] << 8);
        for (int b = 0; b < 8; b++) crc = (u16)((crc & 0x8000) ? (crc << 1) ^ 0x1021 : crc << 1);
    }
    return crc;
}

}

void CarNavi::Reset()
{
    Started = false;
    TickCount = 0;
    Received.clear();
    for (Map& m : Maps) m = {};
    MapFile.clear();
    SoundLevel = SoundStep = 0;
    HoldStream = false;
    HeldStream.clear();
}

void CarNavi::DoSavestate(Savestate* file)
{
    file->VarBool(&Started);
    file->Var32(&TickCount);

    for (Bytes* v : { &Received, &MapFile })
    {
        u32 n = (u32)v->size();
        file->Var32(&n);
        if (!file->Saving)
        {
            if (n > 0x200000) { file->Error = true; return; }
            v->resize(n);
        }
        if (n) file->VarArray(v->data(), n);
    }

    for (Map& m : Maps)
    {
        file->Var32((u32*)&m.Lat);
        file->Var32((u32*)&m.Lon);
        file->Var16(&m.Sequence);
        file->Var32(&m.TicksLeft);
        file->VarBool(&m.Wanted);
        if (!file->Saving)
        {
            // drawn again rather than stored
            m.Pixels.clear();
            if (m.Lat && m.Lon) m.Wanted = true;
        }
    }

    file->Var32((u32*)&SoundLevel);
    file->Var32((u32*)&SoundStep);
    SoundStep = std::clamp(SoundStep, 0, 88);
    if (!file->Saving) { HoldStream = false; HeldStream.clear(); }
}

// ---- where things are

void CarNavi::ToMap(double latitude, double longitude, s32& lat, s32& lon)
{
    // the usual approximation, good to a few metres anywhere in Japan
    double la = latitude * 1.000106961 - longitude * 0.000017467 - 0.004602017;
    double lo = longitude * 1.000083049 + latitude * 0.000046047 - 0.010041046;
    lat = (s32)std::lround(la * UnitsPerDegree);
    lon = (s32)std::lround(lo * UnitsPerDegree);
}

void CarNavi::FromMap(double lat, double lon, double& latitude, double& longitude)
{
    double la = lat / UnitsPerDegree, lo = lon / UnitsPerDegree;
    latitude = la - la * 0.00010695 + lo * 0.000017464 + 0.0046017;
    longitude = lo - la * 0.000046038 - lo * 0.000083043 + 0.010040;
}

void CarNavi::MapPixelPosition(double centerlat, double centerlon, int x, int y, double& latitude, double& longitude)
{
    s32 lat, lon;
    ToMap(centerlat, centerlon, lat, lon);
    FromMap(lat - (y - (int)MapSize / 2) * UnitsPerPixelY,
            lon + (x - (int)MapSize / 2) * UnitsPerPixelX, latitude, longitude);
}

void CarNavi::LoadTowns(const u8* rom, u32 romlen)
{
    // the game's own table, /navi/MapLocalCode2Location.bin
    Towns.clear();
    if (romlen < 0x200) return;
    const u32 fnt = Get32LE(&rom[0x40]), fntlen = Get32LE(&rom[0x44]);
    const u32 fat = Get32LE(&rom[0x48]), fatlen = Get32LE(&rom[0x4C]);
    if (fntlen < 8 || (u64)fnt + fntlen > romlen || (u64)fat + fatlen > romlen) return;

    // find a name in a directory: its ID, or -1
    auto find = [&](u32 dir, const char* name) -> int
    {
        if ((dir & 0xFFF) * 8 + 8 > fntlen) return -1;
        const u8* entry = &rom[fnt + (dir & 0xFFF) * 8];
        u32 pos = Get32LE(entry), file = Get16LE(entry + 4);
        while (pos < fntlen)
        {
            u8 type = rom[fnt + pos++];
            u32 n = type & 0x7F;
            if (type == 0 || pos + n + 2 > fntlen) break;
            bool match = n == strlen(name) && !memcmp(&rom[fnt + pos], name, n);
            pos += n;
            if (type & 0x80)
            {
                if (match) return (int)Get16LE(&rom[fnt + pos]);
                pos += 2;
            }
            else
            {
                if (match) return (int)file;
                file++;
            }
        }
        return -1;
    };

    int dir = find(0xF000, "navi");
    int file = (dir < 0) ? -1 : find((u32)dir, "MapLocalCode2Location.bin");
    if (file < 0 || (u32)file * 8 + 8 > fatlen)
    {
        Log(LogLevel::Warn, "Kuruma de DS: no town table in this ROM\n");
        return;
    }
    const u32 start = Get32LE(&rom[fat + file * 8]), end = Get32LE(&rom[fat + file * 8 + 4]);
    if (end > romlen || start > end || end - start < 48 * 8) return;

    // for each prefecture: where its towns are, and how many; each a code and a position
    const u8* t = &rom[start];
    for (u32 p = 1; p < 48; p++)
    {
        u32 pos = Get32LE(&t[p * 8]), count = Get32LE(&t[p * 8 + 4]);
        if (count > 4096 || (u64)pos + count * 12 > end - start) continue;
        for (u32 i = 0; i < count; i++, pos += 12)
        {
            Town town { (s32)Get32LE(&t[pos + 4]), (s32)Get32LE(&t[pos + 8]), Get32LE(&t[pos]) };
            // a code ending in 000 stands for the prefecture as a whole
            if (town.Code % 1000) Towns.push_back(town);
        }
    }
}

u32 CarNavi::TownAt(s32 lat, s32 lon) const
{
    u32 best = 13101;               // Chiyoda, Tokyo
    double bestdist = 1e300;
    for (const Town& t : Towns)
    {
        double dy = (double)(t.Lat - lat) / UnitsPerPixelY;
        double dx = (double)(t.Lon - lon) / UnitsPerPixelX;
        double dist = dx * dx + dy * dy;
        if (dist < bestdist) { bestdist = dist; best = t.Code; }
    }
    return best;
}

// ---- messages

void CarNavi::SerialOpened()
{
    Received.clear();
}

void CarNavi::SerialClosed()
{
    Received.clear();
    Started = false;
    for (Map& m : Maps) m.TicksLeft = 0;
    if (Host) Host->StopSound();
}

void CarNavi::SerialReceived(const u8* data, u32 len)
{
    Received.insert(Received.end(), data, data + len);

    size_t pos = 0;
    while (Received.size() - pos >= 16)
    {
        const u8* h = &Received[pos];
        if (HeaderCRC(h) != Get16(&h[14])) { pos++; continue; }
        const u32 n = Get16(&h[10]);
        if (Received.size() - pos < 16 + n) break;
        HandleRequest(std::string((const char*)&h[1], 2), (u16)Get16(&h[6]), &h[16], n);
        pos += 16 + n;
    }
    Received.erase(Received.begin(), Received.begin() + pos);
}

void CarNavi::Send(const char* code, u16 sequence, const Bytes& body)
{
    Bytes m { 0x01, (u8)code[0], (u8)code[1], 'n', 'n', 0x04 };
    Put16(m, sequence);
    Put16(m, 0x0101);
    Put16(m, (u32)body.size());
    Put16(m, 0);
    Put16(m, HeaderCRC(m.data()));
    m.insert(m.end(), body.begin(), body.end());
    Radio.SerialSend(m.data(), (u32)m.size());
}

void CarNavi::SendStatus()
{
    s32 lat, lon;
    ToMap(Position.Latitude, Position.Longitude, lat, lon);

    Bytes b;
    Put32(b, (u32)lat);
    Put32(b, (u32)lon);
    const u32 town = TownAt(lat, lon);
    Put16(b, town / 1000 * 1000);
    Put16(b, town);
    Put32(b, 0);
    Put32(b, 0);
    Put16(b, Position.Heading % 360);
    Put16(b, std::min(Position.Speed, 300u));   // the game takes 12 and less for standing still
    Put8(b, 0);                     // not 0: busy, don't ask for anything
    Put8(b, 0);
    Put8(b, 0);                     // not 0: guiding along a route
    Put8(b, 0);
    Put16(b, 0);
    Put16(b, 0);                    // map scale
    Put32(b, 0);                    // the destination
    Put32(b, 0);
    Put32(b, 0);                    // lengths of two names that would follow
    Put32(b, 0);
    Send("ps", 0, b);
}

void CarNavi::Drive()
{
    if (Position.Speed == 0) return;
    constexpr double radians = 3.14159265358979 / 180, metresperdegree = 111320;
    const double degrees = Position.Speed / 3.6 / TicksPerSecond / metresperdegree;
    Position.Latitude += degrees * std::cos(Position.Heading * radians);
    Position.Longitude += degrees * std::sin(Position.Heading * radians) / std::cos(Position.Latitude * radians);
    // not off the game's map
    Position.Latitude = std::clamp(Position.Latitude, 20.0, 46.0);
    Position.Longitude = std::clamp(Position.Longitude, 122.0, 154.0);
}

bool CarNavi::Tick()
{
    TickCount++;
    Drive();
    if (Started && TickCount % (TicksPerSecond / 2) == 0) SendStatus();
    FinishMaps();
    return TickCount % (2 * TicksPerSecond) == 0;
}

void CarNavi::HandleRequest(const std::string& code, u16 sequence, const u8* body, u32 len)
{
    if (code != "ts")
        Log(LogLevel::Debug, "Kuruma de DS: navi asked for %s, %u bytes\n", code.c_str(), len);

    if (code == "pm" && len >= 12 && body[0] < SaveSlot) { PrepareMap(body[0], sequence, body, len); return; }
    if (code == "sv") { PrepareMap(SaveSlot, sequence, body, len); return; }
    if (code == "dl") { DownloadMap(sequence, body, len); return; }
    if (code == "mm") { FetchMaps(sequence, body, len); return; }

    Bytes b;
    if (code == "in") Started = true;
    else if (code == "fi")
    {
        Started = false;
        if (Host) Host->StopSound();
    }
    else if (code == "tp" && len >= 5 && body[4] == 3) 
    {
        // A stream begins. The game sends its first second ahead of asking for it to play.
        SoundLevel = SoundStep = 0;
        StreamTrack = body[0];
        HoldStream = true;
        HeldStream.clear();
    }
    else if (code == "py" && len >= 2 && body[0] == StreamTrack)
    {
        HoldStream = false;
        if (Host && body[1] == 1) Host->PlaySound(HeldStream.data(), (u32)HeldStream.size(), StreamRate);
        else if (Host) Host->StopSound();
        HeldStream.clear();
    }
    else if (code == "ts") PlayStream(body, len);
    else if (code == "mh")
    {
        // home is wherever the car is when the game asks, there being nothing else to go by
        s32 lat, lon;
        ToMap(Position.Latitude, Position.Longitude, lat, lon);
        Put32(b, 0);                // found
        Put32(b, (u32)lat);
        Put32(b, (u32)lon);
    }
    else if (code == "ar" && len >= 8)
    {
        const u8* where = &body[len - 8];
        b.assign(where, where + 8);
        const u32 town = TownAt((s32)Get32(where), (s32)Get32(where + 4));
        Put16(b, town / 1000 * 1000);
        Put16(b, town);
    }

    // The game reads fixed fields without looking at the length, so an answer with nothing
    // to say still has to be long enough: zeros mean success, and nothing found.
    // The sound commands' answers have no fields at all.
    static const char* const bare[] = { "in", "fi", "ls", "os", "py", "ts", "tp", "cs", "ca", "pc" };
    const bool empty = std::find(std::begin(bare), std::end(bare), code) != std::end(bare);
    if (!empty && b.size() < 64) b.resize(64);
    Send(code.c_str(), sequence, b);
}

// ---- maps

void CarNavi::PrepareMap(u32 slot, u16 sequence, const u8* body, u32 len)
{
    // slot, scale, 2 unused, position of the centre
    if (len < 12) return;
    Map& m = Maps[slot];
    m.Lat = (s32)Get32(&body[4]);
    m.Lon = (s32)Get32(&body[8]);
    m.Sequence = sequence;
    // the game waits three seconds for a map to save, and four for one to show
    m.TicksLeft = (slot == SaveSlot ? 24 : 35) * TicksPerSecond / 10;
    m.Wanted = true;
    m.Pixels.clear();
    FinishMaps();
}

static Bytes BlankMap()
{
    // land, with a line every 64 pixels to see it move by
    Bytes v(CarNavi::MapSize * CarNavi::MapSize, CarNavi::NearestColor(255, 246, 222));
    const u8 line = CarNavi::NearestColor(205, 189, 238);
    for (u32 i = 0; i < CarNavi::MapSize; i++)
        for (u32 j = 32; j < CarNavi::MapSize; j += 64)
            v[i * CarNavi::MapSize + j] = v[j * CarNavi::MapSize + i] = line;
    return v;
}

void CarNavi::FinishMaps()
{
    for (u32 i = 0; i < NumMaps; i++)
    {
        Map& m = Maps[i];
        if (m.Wanted && Host)
        {
            double latitude, longitude;
            FromMap(m.Lat, m.Lon, latitude, longitude);
            Host->RequestMap(i, latitude, longitude);
            m.Wanted = false;
        }

        if (Host && m.Pixels.empty() && m.Lat && Host->TakeMap(i, m.Pixels) && m.Pixels.size() != MapSize * MapSize)
            m.Pixels.clear();

        if (m.TicksLeft == 0) continue;
        if (--m.TicksLeft && Host && m.Pixels.empty()) continue;

        m.TicksLeft = 0;
        if (m.Pixels.empty()) m.Pixels = BlankMap();
        Bytes b(4);                 // success
        if (i == SaveSlot)
        {
            MapFile = BuildMapFile(m.Pixels, m.Lat, m.Lon);
            Put32(b, (u32)MapFile.size());
        }
        Send((i == SaveSlot) ? "sv" : "pm", m.Sequence, b);
    }
}

void CarNavi::DownloadMap(u16 sequence, const u8* body, u32 len)
{
    // offset, length
    if (len < 8) return;
    const size_t start = std::min<size_t>(Get32(body), MapFile.size());
    const size_t n = std::min<size_t>({ Get32(&body[4]), MapFile.size() - start, 0x8000 });
    Bytes b;
    Put32(b, (u32)n);
    b.insert(b.end(), MapFile.begin() + start, MapFile.begin() + start + n);
    Send("dl", sequence, b);
}

std::vector<u8> CarNavi::BuildMapFile(const std::vector<u8>& pixels, s32 lat, s32 lon)
{
    // A header; where each tile is; how long each tile is; the tiles.
    constexpr u32 tile = 16, across = MapSize / tile, count = across * across, header = 0x40;

    // The game takes files up to 256 KB. The length of a tile has to fit in a byte, too.
    constexpr u32 maxsize = 0x40000;

    Bytes offsets, lengths, tiles;
    for (u32 limit = 255; limit >= 20; limit = limit * 4 / 5)
    {
        offsets.clear();
        lengths.clear();
        tiles.clear();
        for (u32 i = 0; i < count; i++)
        {
            const u8* p = &pixels[(i / across) * tile * MapSize + (i % across) * tile];
            const Bytes image = EncodeImage(p, MapSize, tile, tile, limit);
            Put32(offsets, header + count * 5 + (u32)tiles.size());
            lengths.push_back((u8)image.size());
            tiles.insert(tiles.end(), image.begin(), image.end());
        }
        if (header + count * 5 + tiles.size() <= maxsize) break;
    }

    Bytes f(8);
    Put32(f, header + count * 5 + (u32)tiles.size());
    Put32(f, (u32)lon);
    Put32(f, (u32)lat);
    Put16(f, MapSize);
    Put16(f, MapSize);
    Put32(f, tile << 16);
    Put32(f, header);
    Put32(f, header + count * 4);
    f.resize(header);
    f.insert(f.end(), offsets.begin(), offsets.end());
    f.insert(f.end(), lengths.begin(), lengths.end());
    f.insert(f.end(), tiles.begin(), tiles.end());
    return f;
}

void CarNavi::FetchMaps(u16 sequence, const u8* body, u32 len)
{
    // count, 3 unused; for each: slot, 3 unused, x, y, width, height
    const u32 count = (len >= 4) ? std::min<u32>(body[0], (len - 4) / 12) : 0;
    Bytes b { (u8)count, 0, 0, 0 };

    for (u32 i = 0; i < count; i++)
    {
        const u8* p = &body[4 + i * 12];
        const u32 x = Get16(&p[4]), y = Get16(&p[6]), w = Get16(&p[8]), h = Get16(&p[10]);
        if (p[0] >= NumMaps || w == 0 || h == 0 || x + w > MapSize || y + h > MapSize) return;

        // Nothing yet, after loading a savestate: the game asks again if left waiting.
        const Map& m = Maps[p[0]];
        if (m.Pixels.empty()) return;

        // the game unpacks strips of a map from buffers of 8 KB
        const Bytes image = EncodeImage(&m.Pixels[y * MapSize + x], MapSize, w, h, 8000);
        const s32 left = m.Lon + (s32)(((s32)x - (s32)MapSize / 2) * UnitsPerPixelX);
        const s32 top = m.Lat - (s32)(((s32)y - (s32)MapSize / 2) * UnitsPerPixelY);
        Put8(b, p[0]);
        Put8(b, 0);
        Put16(b, 0);
        Put32(b, (u32)top);
        Put32(b, (u32)left);
        Put32(b, (u32)(top - (s32)(h * UnitsPerPixelY)));
        Put32(b, (u32)(left + (s32)(w * UnitsPerPixelX)));
        Put16(b, x);
        Put16(b, y);
        Put16(b, w);
        Put16(b, h);
        Put32(b, (u32)image.size());
        b.insert(b.end(), image.begin(), image.end());
    }
    Send("mm", sequence, b);
}

// RecompArch draws no map pictures, only a plain sheet with lines: it needs two numbers of the game's map colours,
// land and streets. (The fork has twenty, and picks the closest one to a map's.)
u8 CarNavi::NearestColor(u8 r, u8 g, u8 b)
{
    return (u32)r + g + b < 700 ? 11 : 4;
}

// The game's image format, "CCRL" in its source file names: runs of a colour, where a new
// colour may come with a chain that marks where it starts again on the rows below, so that
// a line down the image costs two bits a row. A run goes on through such marks, changing
// colour at each.
//
//   length: n ones, a zero, then n + 1 bits; the value plus 2^(n+1) - 1
//   image:  length 1, then until every pixel is set:
//           colour (8 bits), chain (0, or 1 and its steps), length of the run
//   steps, each one row down and across by:
//           10 0,  11 +1,  01 -1,  0011 +2,  0010 -2,  000 end
std::vector<u8> CarNavi::EncodeImage(const u8* pixels, u32 stride, u32 width, u32 height, u32 limit)
{
    const int w = (int)width, total = (int)(width * height);
    Bytes image(total);
    for (u32 y = 0; y < height; y++) memcpy(&image[y * width], &pixels[y * stride], width);

    for (int smooth = 1;; smooth++)
    {
        Bytes out;
        u32 acc = 0;
        int nacc = 0;
        auto bits = [&](u32 v, int n)
        {
            while (n--)
            {
                acc = (acc << 1) | ((v >> n) & 1);
                if (++nacc == 8) { out.push_back((u8)acc); acc = 0; nacc = 0; }
            }
        };
        auto length = [&](u32 v)
        {
            int n = 1;
            while (v >= (2u << n) - 1) n++;
            for (int i = 1; i < n; i++) bits(1, 1);
            bits(0, 1);
            bits(v - ((1u << n) - 1), n);
        };

        std::vector<bool> marked(total);
        length(1);
        for (int pos = 0; pos < total;)
        {
            const u8 color = image[pos];
            bits(color, 8);

            // follow this edge down for as long as the colour starts anew within two pixels
            // (RecompArch: not in an image one or two pixels wide, where "two to the left, a row down" isn't further on)
            bool chain = false;
            for (int q = pos + w; w > 2; q += w)
            {
                static const struct { s8 DX; u8 Code, Bits; } steps[] =
                    { {0, 2, 2}, {1, 3, 2}, {-1, 1, 2}, {2, 3, 4}, {-2, 2, 4} };
                bool found = false;
                for (const auto& s : steps)
                {
                    const int t = q + s.DX;
                    if (t >= total || image[t] != color || image[t - 1] == color || marked[t]) continue;
                    if (!chain) { bits(1, 1); chain = true; }
                    bits(s.Code, s.Bits);
                    marked[t] = true;
                    q = t;
                    found = true;
                    break;
                }
                if (!found) break;
            }
            bits(0, chain ? 3 : 1);

            u8 current = color;
            int n = 0;
            while (pos < total && (marked[pos] || image[pos] == current))
            {
                current = image[pos++];
                n++;
            }
            length((u32)n);
        }
        if (nacc) out.push_back((u8)(acc << (8 - nacc)));

        if (out.size() <= limit || smooth > w) return out;

        // Too busy to fit: swallow the shortest runs, longer ones each time around.
        for (int y = 0; y < (int)height; y++)
        {
            u8* row = &image[y * w];
            for (int x = 1; x < w;)
            {
                int end = x;
                while (end < w && row[end] == row[x]) end++;
                const int next = end;
                if (end - x <= smooth) while (end-- > x) row[end] = row[x - 1];
                x = next;
            }
        }
    }
}

// ---- sound

// The voices of the people in the game, as IMA ADPCM. The unit has sounds of its own too,
// which the game starts by name (ls, py); those were never in the game and are left out.
void CarNavi::PlayStream(const u8* body, u32 len)
{
    if (len < 8 || !Host) return;
    const u32 n = std::min(len - 8, Get32(&body[4]));

    static const s16 steps[89] =
    {
        7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97,
        107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796,
        876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871,
        5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623,
        27086, 29794, 32767
    };
    static const s8 adjust[8] = { -1, -1, -1, -1, 2, 4, 6, 8 };

    std::vector<s16> samples;
    samples.reserve(n * 2);
    for (u32 i = 0; i < n * 2; i++)
    {
        const u8 code = (body[8 + i / 2] >> ((i & 1) ? 0 : 4)) & 0xF;
        const s32 step = steps[SoundStep];
        s32 diff = step >> 3;
        if (code & 1) diff += step >> 2;
        if (code & 2) diff += step >> 1;
        if (code & 4) diff += step;
        SoundLevel = std::clamp(SoundLevel + ((code & 8) ? -diff : diff), -32768, 32767);
        SoundStep = std::clamp(SoundStep + adjust[code & 7], 0, 88);
        samples.push_back((s16)SoundLevel);
    }
    if (HoldStream) HeldStream.insert(HeldStream.end(), samples.begin(), samples.end());
    else Host->PlaySound(samples.data(), (u32)samples.size(), StreamRate);
}

}

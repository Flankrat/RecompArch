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
// Modified for RecompArch (Dec 2026).
// navi_test.cpp: Kuruma de DS's cartridge and the car navigation unit it talks to (runtime/nds/melonds/NDSCart/CartRetailNavi, CarNavi,
// BTSerialPeer), without the game: the bytes a console sends, and what has to come back. From github.com/Flankrat/melonDS,
// tests/kuruma/main.cpp (branch kuruma-de-ds, commit 57516c68); without its patches, with RecompArch's way of counting.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "NDSCart.h"
#include "NDSCart/CartRetailNavi.h"
#include "Savestate.h"

using namespace melonDS;
using namespace melonDS::NDSCart;

static int s_checks = 0, s_failed = 0;
static void Check(bool right, const char* what, int line)
{
    s_checks++;
    if (!right) s_failed++, std::printf("  navi_test.cpp:%d: %s\n", line, what);
}
#define CHECK(...) Check((__VA_ARGS__), #__VA_ARGS__, __LINE__)
#define CHECK_EQ(a, b) Check((long long)(a) == (long long)(b), #a " == " #b, __LINE__)

static std::unique_ptr<CartCommon> Parse(const char* code, std::unique_ptr<u8[]> save = nullptr, u32 savelen = 0)
{
    // through ParseROM, so that recognising the game and its save size are tested too
    constexpr u32 len = 0x20000;
    auto rom = std::make_unique<u8[]>(len);
    memcpy(&rom[0x0C], code, 4);
    auto put = [&](u32 at, u32 v) { memcpy(&rom[at], &v, 4); };
    put(0x20, 0x4000); put(0x24, 0x02000000); put(0x28, 0x02000000); put(0x2C, 0x200);
    put(0x30, 0x8000); put(0x34, 0x02380000); put(0x38, 0x02380000); put(0x3C, 0x200);
    put(0x84, 0x4000);
    NDSCartArgs args {};
    args.SRAM = std::move(save);
    args.SRAMLength = savelen;
    return ParseROM(std::move(rom), len, nullptr, std::move(args));
}

static std::vector<u8> Session(CartRetailNavi& cart, const std::vector<u8>& bytes)
{
    std::vector<u8> out;
    cart.SPISelect();
    for (u8 b : bytes) out.push_back(cart.SPITransmitReceive(b));
    cart.SPIRelease();
    return out;
}

static void Command(CartRetailNavi& cart, u16 op, const std::vector<u8>& params)
{
    u32 n = 4 + (u32)params.size();
    std::vector<u8> f { 0x01, 0x00, (u8)(n >> 8), (u8)n, 0x01, (u8)op, (u8)(op >> 8), (u8)params.size() };
    f.insert(f.end(), params.begin(), params.end());
    Session(cart, f);
}

// one packet from the controller without the cart's framing, empty if none is waiting
static std::vector<u8> Reply(CartRetailNavi& cart)
{
    std::vector<u8> raw = Session(cart, std::vector<u8>(300, 0x02));
    if (raw[0] != 0x01) return {};
    u32 n = (raw[2] << 8) | raw[3];
    return std::vector<u8>(raw.begin() + 4, raw.begin() + 4 + n);
}

static void TestCart()
{
    auto parsed = Parse("UZCJ");
    CHECK(parsed && parsed->Type() == CartType::RetailNavi);
    if (!parsed || parsed->Type() != CartType::RetailNavi) return;
    auto& cart = static_cast<CartRetailNavi&>(*parsed);
    cart.Reset();
    CHECK_EQ(cart.GetSaveMemoryLength(), 0x2000000);

    // a new chip is blank all through, or the game won't format it
    Command(cart, 0xFCED, { 0x00, 0xF0, 0x00, 0x00, 8 });
    CHECK((Reply(cart) == std::vector<u8>{ 0x04, 0x0E, 0x0C, 0x01, 0xED, 0xFC, 0x00,
                                           0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF }));

    // write, read back, erase
    Command(cart, 0xFCEC, { 0x10, 0x10, 0x01, 0x00, 0xDE, 0xAD });
    CHECK(Reply(cart).size() == 7);
    CHECK_EQ(cart.GetSaveMemory()[0x11010], 0xDE);
    CHECK_EQ(cart.GetSaveMemory()[0x11011], 0xAD);
    Command(cart, 0xFCEE, { 0x00, 0x10, 0x01, 0x00 });
    CHECK(Reply(cart).size() == 7);
    CHECK_EQ(cart.GetSaveMemory()[0x11010], 0xFF);

    // the far end of the chip, and past it
    Command(cart, 0xFCEC, { 0xFF, 0xFF, 0xFF, 0x01, 0x42, 0x43 });
    Reply(cart);
    CHECK_EQ(cart.GetSaveMemory()[0x1FFFFFF], 0x42);
    Command(cart, 0xFCED, { 0xFF, 0xFF, 0xFF, 0x01, 2 });
    CHECK((Reply(cart) == std::vector<u8>{ 0x04, 0x0E, 0x06, 0x01, 0xED, 0xFC, 0x00, 0x42, 0xFF }));

    // with the unit switched off there is nobody to call
    Command(cart, 0x0405, std::vector<u8>(13, 0x11));
    CHECK(Reply(cart)[1] == 0x0F);
    auto conn = Reply(cart);
    CHECK(conn.size() == 14 && conn[1] == 0x03 && conn[3] == 0x04);
}

static std::vector<u8> Hex(const char* text)
{
    std::vector<u8> v;
    for (; text[0] && text[1]; text += 2) v.push_back((u8)std::stoul(std::string(text, 2), nullptr, 16));
    return v;
}

// a packet to the controller, and everything it has to say to that
static std::vector<std::vector<u8>> Exchange(CartRetailNavi& cart, const char* hex)
{
    std::vector<u8> pkt = Hex(hex), f { 0x01, 0x00, (u8)(pkt.size() >> 8), (u8)pkt.size() };
    f.insert(f.end(), pkt.begin(), pkt.end());
    Session(cart, f);
    std::vector<std::vector<u8>> out;
    for (auto r = Reply(cart); !r.empty(); r = Reply(cart)) out.push_back(r);
    return out;
}

static bool Contains(const std::vector<std::vector<u8>>& replies, const char* hex)
{
    const auto what = Hex(hex);
    for (auto& r : replies)
        if (std::search(r.begin(), r.end(), what.begin(), what.end()) != r.end()) return true;
    return false;
}

struct TestHost : NaviHost
{
    std::vector<s16> Sound;
    int Asked = 0;
    void RequestMap(u32, double, double) override { Asked++; }
    bool TakeMap(u32, std::vector<u8>&) override { return false; }
    void PlaySound(const s16* samples, u32 count, u32) override { Sound.insert(Sound.end(), samples, samples + count); }
    void StopSound() override { Sound.clear(); }
};

// The game's own way from a silent radio to a talking navigation unit.
static void OpenPort(CartRetailNavi& cart)
{
    NaviPosition tokyo;
    cart.SetNavi(true, tokyo);
    CHECK(Contains(Exchange(cart, "0105040D015A4E3B260018000100000001"), "04030B00"));     // connection complete: no error
    auto l2cap = Exchange(cart, "0242000C00080001000206040003004000");
    CHECK(Contains(l2cap, "0306"));
    CHECK(Contains(l2cap, "0102C003"));         // its channel takes 960 bytes, which the game counts on
    Exchange(cart, "02420010000C00010004070800400000000102C003");
    Exchange(cart, "0242000E000A00010005010600400000000000");
    CHECK(Contains(Exchange(cart, "024200080004004000033F011C"), "0373"));               // the multiplexer opens
    // the game sends frames of 935 bytes (A703) whatever the answer, so the answer must agree
    CHECK(Contains(Exchange(cart, "02420012000E00400003EF15831102F00000A703000770"), "811102E00000A7030007"));
    Exchange(cart, "0242000800040040000B3F0159");
    Exchange(cart, "0242000C000800400003EF09E3050B8D70");
}

static void TestNavi()
{
    auto parsed = Parse("UZCJ");
    auto& cart = static_cast<CartRetailNavi&>(*parsed);
    TestHost host;
    cart.Reset();
    cart.SetNaviHost(&host);
    OpenPort(cart);

    // Initialize: the answer carries the request's sequence number, and no body
    CHECK(Contains(Exchange(cart, "0242001D00190040000BFF290101696E6E6E040001010100040000391F0130000086"), "01696E6E6E04000101010000"));

    // it then says where it is without being asked
    bool status = false;
    for (int i = 0; i < 10; i++)
    {
        cart.OnTimer(0);
        for (auto r = Reply(cart); !r.empty(); r = Reply(cart)) status |= Contains({ r }, "0170736E6E04");
    }
    CHECK(status);

    // the state of all this survives a savestate, into a cartridge that knows nothing
    Savestate out;
    cart.DoSavestate(&out);
    out.Finish();
    CHECK(!out.Error);
    auto other = Parse("UZCJ");
    auto& copy = static_cast<CartRetailNavi&>(*other);
    copy.Reset();
    copy.SetNavi(true, {});
    Savestate in(out.Buffer(), out.Length(), false);
    CHECK(!in.Error);
    copy.DoSavestate(&in);
    CHECK(Contains(Exchange(copy, "0242001900150040000BFF2101016D686E6E04000201010000000033CE86"), "016D686E6E040002"));

    // the same with the unit switched off: the link is lost at once
    auto third = Parse("UZCJ");
    auto& off = static_cast<CartRetailNavi&>(*third);
    off.Reset();
    Savestate again(out.Buffer(), out.Length(), false);
    off.DoSavestate(&again);
    std::vector<std::vector<u8>> left;
    for (int i = 0; i < 16; i++)
        left.push_back(Reply(off));
    CHECK(Contains(left, "0405"));      // disconnection complete
}

// What the game is told about the unit's services (SDP). A UUID has 2, 4 or 16 bytes; one that says it has a single byte is refused, not read past its end
static void TestServices()
{
    auto parsed = Parse("UZCJ");
    auto& cart = static_cast<CartRetailNavi&>(*parsed);
    cart.Reset();
    cart.SetNavi(true, {});
    Exchange(cart, "0105040D015A4E3B260018000100000001");
    CHECK(Contains(Exchange(cart, "0242000C00080001000206040001004100"), "0306"));
    CHECK(Contains(Exchange(cart, "0242001100" "0D00" "4000" "020001" "0008" "3503191101" "000A" "00"), "0300010009" "0001000100010001"));     // the serial port: there is one
    CHECK(Contains(Exchange(cart, "0242001000" "0C00" "4000" "020002" "0007" "35021811" "000A" "00"), "0100020002" "0003"));
}

// Unpacks what EncodeImage made (its comment says how that is laid out). Every step of a chain has to lead further on in the image
static std::vector<u8> Unpack(const std::vector<u8>& in, int w, int h)
{
    size_t at = 0;
    const auto bit = [&]() -> int { const int b = at / 8 < in.size() ? in[at / 8] >> (7 - at % 8) & 1 : 0; at++; return b; };
    const auto bits = [&](int n) { int v = 0; while (n--) v = v << 1 | bit(); return v; };
    const auto length = [&] { int n = 1; while (n < 30 && bit()) n++; return bits(n) + (1 << n) - 1; };
    const int total = w * h;
    std::vector<int> mark(total, -1);
    std::vector<u8> out;
    if (length() != 1) return out;
    while ((int)out.size() < total && at < in.size() * 8)
    {
        const int pos = (int)out.size(), color = bits(8);
        if (bit())
            for (int q = pos;;)
            {
                int dx;
                if (bit()) dx = bit();
                else if (bit()) dx = -1;
                else if (bit()) dx = bit() ? 2 : -2;
                else break;
                q += w + dx;
                if (q <= pos || q >= total) return {};
                mark[q] = color;
            }
        int now = color;
        for (int n = length(); n > 0 && (int)out.size() < total; n--)
        {
            if (mark[out.size()] >= 0) now = mark[out.size()];
            out.push_back((u8)now);
        }
    }
    return out;
}

static void TestImages()
{
    u32 r = 1;
    for (u32 w : { 1, 2, 3, 4, 16, 33 })
    {
        int wrong = 0;
        for (int round = 0; round < 50; round++)
        {
            const u32 h = 1 + round % 20;
            std::vector<u8> pixels(w * h);
            for (u8& p : pixels) r = r * 1103515245 + 12345, p = (u8)(1 + (r >> 20) % (2 + round % 3));
            wrong += Unpack(CarNavi::EncodeImage(pixels.data(), w, w, h, 1 << 20), (int)w, (int)h) != pixels;
        }
        if (wrong) std::printf("  images %u wide: %d of 50 come back wrong\n", w, wrong);
        CHECK(wrong == 0);
    }
}

static void TestPlaces()
{
    // the datum shift there and back, to a fraction of a metre
    for (auto [lat, lon] : { std::pair(35.681236, 139.767125), std::pair(43.0687, 141.3508), std::pair(26.2124, 127.6792) })
    {
        s32 y, x;
        double lat2, lon2;
        CarNavi::ToMap(lat, lon, y, x);
        CarNavi::FromMap(y, x, lat2, lon2);
        CHECK(std::abs(lat - lat2) < 3e-6 && std::abs(lon - lon2) < 3e-6);
        CarNavi::MapPixelPosition(lat, lon, CarNavi::MapSize / 2, CarNavi::MapSize / 2, lat2, lon2);
        CHECK(std::abs(lat - lat2) < 3e-5 && std::abs(lon - lon2) < 3e-5);
    }
}

static void TestSaveKept()
{
    auto save = std::make_unique<u8[]>(0x2000000);
    memset(save.get(), 0x5A, 0x2000000);
    auto cart = Parse("UZCJ", std::move(save), 0x2000000);
    CHECK_EQ(cart->GetSaveMemory()[0xF000], 0x5A);
    CHECK_EQ(cart->GetSaveMemory()[0x1FFFFFF], 0x5A);

    // Typing Adventure is as it was
    CHECK(Parse("UZPJ")->Type() == CartType::RetailBT);
}

int NdsNavi_Test(int& checks)
{
    TestCart();
    // (the others speak to that cartridge as what it is)
    if (Parse("UZCJ")->Type() == CartType::RetailNavi)
    {
        TestNavi();
        TestServices();
        TestImages();
        TestPlaces();
        TestSaveKept();
    }
    checks += s_checks;
    return s_failed;
}

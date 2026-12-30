// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_platform_test: checks the platform layer's small pieces that no other test reaches,
// without a window, a controller or a network:
//  * runtime/platform/sdl_gamepad.h (the SDL pad -> XInput-style PadState mapping, used by Linux and by
//    Windows for non-XInput pads), through stand-ins for the three SDL calls it makes (the real SDL
//    headers, our own definitions of SDL_GetGamepadButton / Axis / Type): every SDL button alone, all
//    buttons, every axis over its whole range (sticks pass through, left/right Y are flipped with
//    -1 - v, triggers are scaled with v * 255 / 32767 and clipped at 0), and the Sony pad types;
//  * which player slot each PC controller has (ports_test.cpp: the system's own input.cpp on made-up controllers);
//  * the SHA-1 / MD5 wrappers (platform/sha1.h, md5.h; Windows: CNG, Linux: portable code and
//    rcheevos' MD5) against the FIPS 180-4 and RFC 1321 example digests, pieces of every size, zero-length
//    updates, files around the 1 MiB read buffer, and the files that cannot be hashed (missing, a folder);
//  * Linux only (on Windows these are the real MSVC functions): compat.h's stand-ins for the MSVC
//    functions (bounded string copies, rotate, byte swaps, fopen_s / _wfopen and friends including the
//    narrow mode string _wfopen passes on, 64-bit seeks, time functions) and keys.h's VK_ values. Their
//    answers are recorded in compat_golden.inc, keys_golden.inc and wfopen_golden.inc (the answers of the
//    program's stand-ins when they were recorded; they equal the earlier stand-ins' answers). To record
//    new text after a change on purpose, run with PLATFORM_TEST_SAVE_COMPAT / _WFOPEN / _KEYS set to a
//    file name and copy that file's text into the .inc file (between R"golden( and )golden").
//  * macos/app_bundle.h, on every system: which folders count as an app bundle's;
// The Windows CNG failure paths (create / hash / finish failing) are in recomparch_cng_test.
// Usage: recomparch_platform_test (no arguments). Prints each failed check; exits non-zero if any failed.
#include "platform/macos/app_bundle.h"
#include "platform/md5.h"
#include "platform/sdl_gamepad.h"
#include "platform/sha1.h"

#ifndef _WIN32
#include "platform/keys.h"
#endif

#include "../test_harness/test_harness.h"

#include <algorithm>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <string>
#include <type_traits>
#include <vector>

namespace fs = std::filesystem;

// ---- SDL: stand-ins for the three calls sdl_gamepad.h makes
static bool g_buttons[SDL_GAMEPAD_BUTTON_COUNT];
static Sint16 g_axes[SDL_GAMEPAD_AXIS_COUNT];
static SDL_GamepadType g_type = SDL_GAMEPAD_TYPE_UNKNOWN;

extern "C"
{
bool SDLCALL SDL_GetGamepadButton(SDL_Gamepad*, SDL_GamepadButton b)
{
    return b >= 0 && b < SDL_GAMEPAD_BUTTON_COUNT && g_buttons[b];
}
Sint16 SDLCALL SDL_GetGamepadAxis(SDL_Gamepad*, SDL_GamepadAxis a)
{
    return (a >= 0 && a < SDL_GAMEPAD_AXIS_COUNT) ? g_axes[a] : 0;
}
SDL_GamepadType SDLCALL SDL_GetGamepadType(SDL_Gamepad*)
{
    return g_type;
}
}

static SDL_Gamepad* Pad() { return reinterpret_cast<SDL_Gamepad*>(0x1000); }
static void ClearPad()
{
    for (auto& b : g_buttons) b = false;
    for (auto& a : g_axes) a = 0;
}
// the PAD bit each SDL button must give (0 = none), written out here independently of the header's table
static uint16_t ExpectedBit(int button)
{
    switch (button)
    {
    case SDL_GAMEPAD_BUTTON_SOUTH: return PAD_A;
    case SDL_GAMEPAD_BUTTON_EAST: return PAD_B;
    case SDL_GAMEPAD_BUTTON_WEST: return PAD_X;
    case SDL_GAMEPAD_BUTTON_NORTH: return PAD_Y;
    case SDL_GAMEPAD_BUTTON_BACK: return PAD_BACK;
    case SDL_GAMEPAD_BUTTON_GUIDE: return PAD_HOME;
    case SDL_GAMEPAD_BUTTON_START: return PAD_START;
    case SDL_GAMEPAD_BUTTON_LEFT_STICK: return PAD_LTHUMB;
    case SDL_GAMEPAD_BUTTON_RIGHT_STICK: return PAD_RTHUMB;
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: return PAD_LB;
    case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return PAD_RB;
    case SDL_GAMEPAD_BUTTON_DPAD_UP: return PAD_DPAD_UP;
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return PAD_DPAD_DOWN;
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return PAD_DPAD_LEFT;
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return PAD_DPAD_RIGHT;
    case SDL_GAMEPAD_BUTTON_TOUCHPAD: return PAD_BACK;   // (the touchpad press shares Back's bit)
    default: return 0;
    }
}
static void SdlGamepadTests()
{
    PadState s;
    // every SDL button alone; a button the pad layer has no bit for gives nothing, and stale content is cleared
    for (int b = 0; b < SDL_GAMEPAD_BUTTON_COUNT; b++)
    {
        ClearPad();
        g_buttons[b] = true;
        s.buttons = 0xFFFF;
        s.lx = 99;
        s.lt = 77;
        SdlGamepad_Read(Pad(), s);
        const bool same = s.buttons == ExpectedBit(b) && s.lx == 0 && s.lt == 0;
        if (!same) std::printf("SDL button %d: buttons %04x (want %04x), lx %d, lt %u\n", b, s.buttons, ExpectedBit(b), s.lx, s.lt);
        CHECK(same);
    }
    // all buttons together: the OR of every bit
    ClearPad();
    uint16_t all = 0;
    for (int b = 0; b < SDL_GAMEPAD_BUTTON_COUNT; b++)
    {
        g_buttons[b] = true;
        all = static_cast<uint16_t>(all | ExpectedBit(b));
    }
    SdlGamepad_Read(Pad(), s);
    CHECK(s.buttons == all);
    // nothing pressed, sticks at rest: Y reads -1 (SDL's 0 flipped with -1 - v)
    ClearPad();
    SdlGamepad_Read(Pad(), s);
    CHECK(s.buttons == 0 && s.lx == 0 && s.ly == -1 && s.rx == 0 && s.ry == -1 && s.lt == 0 && s.rt == 0);
    // every axis over its whole range, with every other axis and button at rest
    for (int a = 0; a < SDL_GAMEPAD_AXIS_COUNT; a++)
    {
        int bad = 0;
        for (int v = -32768; v <= 32767; v++)
        {
            ClearPad();
            g_axes[a] = static_cast<Sint16>(v);
            SdlGamepad_Read(Pad(), s);
            // what each field must be: sticks as read (Y flipped with -1 - v), triggers 0..255 from the positive half
            const int trig = v <= 0 ? 0 : v * 255 / 32767;
            const int lx = a == SDL_GAMEPAD_AXIS_LEFTX ? v : 0;
            const int ly = -1 - (a == SDL_GAMEPAD_AXIS_LEFTY ? v : 0);
            const int rx = a == SDL_GAMEPAD_AXIS_RIGHTX ? v : 0;
            const int ry = -1 - (a == SDL_GAMEPAD_AXIS_RIGHTY ? v : 0);
            const int lt = a == SDL_GAMEPAD_AXIS_LEFT_TRIGGER ? trig : 0;
            const int rt = a == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER ? trig : 0;
            if (s.buttons != 0 || s.lx != lx || s.ly != ly || s.rx != rx || s.ry != ry || s.lt != lt || s.rt != rt)
            {
                if (bad++ < 3)
                    std::printf("SDL axis %d value %d: lx %d ly %d rx %d ry %d lt %u rt %u (want %d %d %d %d %d %d)\n", a, v, s.lx,
                                s.ly, s.rx, s.ry, s.lt, s.rt, lx, ly, rx, ry, lt, rt);
            }
        }
        CHECK(bad == 0);
    }
    // two points of the trigger scale, checked as numbers: 129 -> 1 (128 -> 0), 32767 -> 255
    ClearPad();
    g_axes[SDL_GAMEPAD_AXIS_LEFT_TRIGGER] = 129;
    g_axes[SDL_GAMEPAD_AXIS_RIGHT_TRIGGER] = 32767;
    SdlGamepad_Read(Pad(), s);
    CHECK(s.lt == 1 && s.rt == 255);
    // the brand check: PS3, PS4 and PS5 are Sony, everything else is not
    for (int t = 0; t < SDL_GAMEPAD_TYPE_COUNT; t++)
    {
        g_type = static_cast<SDL_GamepadType>(t);
        const bool sony = t == SDL_GAMEPAD_TYPE_PS3 || t == SDL_GAMEPAD_TYPE_PS4 || t == SDL_GAMEPAD_TYPE_PS5;
        CHECK(SdlGamepad_PlayStation(Pad()) == sony);
    }
}

// ---- SHA-1 and MD5
static std::string Hex(const uint8_t* p, size_t n)
{
    static const char* d = "0123456789abcdef";
    std::string s;
    for (size_t i = 0; i < n; i++)
    {
        s += d[p[i] >> 4];
        s += d[p[i] & 15];
    }
    return s;
}
// SHA-1 through the object, in pieces of growing size (pieceCycle 0 = one piece)
static std::string Sha1Object(const void* d, size_t n, size_t pieceCycle)
{
    Sha1 h;
    CHECK(h.Ok());
    const uint8_t* p = static_cast<const uint8_t*>(d);
    size_t step = 1;
    while (n)
    {
        const size_t k = pieceCycle ? (step < n ? step : n) : n;
        h.Update(p, k);
        p += k;
        n -= k;
        if (pieceCycle) step = step % pieceCycle + 1;
    }
    uint8_t out[20];
    h.Final(out);
    return Hex(out, 20);
}
static std::string Sha1OneShot(const void* d, size_t n)
{
    uint8_t out[20];
    CHECK(Sha1_Hash(d, n, out));
    return Hex(out, 20);
}
static std::string Md5Memory(const void* d, size_t n)
{
    uint8_t out[16];
    CHECK(Md5_Hash(d, n, out));
    return Hex(out, 16);
}
static std::string Md5OfFile(const fs::path& f, bool* ok)
{
    uint8_t out[16] = {};
    *ok = Md5_File(f, out);
    return Hex(out, 16);
}
static std::vector<uint8_t> Pattern(size_t n)   // byte i = i % 251
{
    std::vector<uint8_t> v(n);
    for (size_t i = 0; i < n; i++) v[i] = static_cast<uint8_t>(i % 251);
    return v;
}
static void HashTests(const fs::path& w)
{
    // FIPS 180-4 examples
    const char* m448 = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    CHECK(Sha1Object("", 0, 0) == "da39a3ee5e6b4b0d3255bfef95601890afd80709");
    CHECK(Sha1OneShot("", 0) == "da39a3ee5e6b4b0d3255bfef95601890afd80709");
    CHECK(Sha1Object("abc", 3, 0) == "a9993e364706816aba3e25717850c26c9cd0d89d");
    CHECK(Sha1OneShot("abc", 3) == "a9993e364706816aba3e25717850c26c9cd0d89d");
    CHECK(Sha1Object(m448, 56, 0) == "84983e441c3bd26ebaae4aa1f95129e5e54670f1");
    CHECK(Sha1Object(m448, 56, 7) == "84983e441c3bd26ebaae4aa1f95129e5e54670f1");
    CHECK(Sha1OneShot(m448, 56) == "84983e441c3bd26ebaae4aa1f95129e5e54670f1");
    const std::vector<uint8_t> million(1000000, 'a');
    CHECK(Sha1Object(million.data(), million.size(), 0) == "34aa973cd4c4daa4f61eeb2bdbad27316534016f");
    CHECK(Sha1Object(million.data(), million.size(), 997) == "34aa973cd4c4daa4f61eeb2bdbad27316534016f");
    CHECK(Sha1OneShot(million.data(), million.size()) == "34aa973cd4c4daa4f61eeb2bdbad27316534016f");
    {   // a Final without an Update, two objects alive at once
        Sha1 a, b;
        CHECK(a.Ok() && b.Ok());
        a.Update("abc", 3);
        uint8_t oa[20], ob[20];
        a.Final(oa);
        b.Final(ob);
        CHECK(Hex(oa, 20) == "a9993e364706816aba3e25717850c26c9cd0d89d");
        CHECK(Hex(ob, 20) == "da39a3ee5e6b4b0d3255bfef95601890afd80709");
    }
    {   // zero-length updates in between (one with a null pointer), and a one-shot hash of nothing from null
        Sha1 h;
        h.Update("ab", 2);
        h.Update(nullptr, 0);
        h.Update("c", 1);
        uint8_t out[20];
        h.Final(out);
        CHECK(Hex(out, 20) == "a9993e364706816aba3e25717850c26c9cd0d89d");
        uint8_t o2[20];
        CHECK(Sha1_Hash(nullptr, 0, o2));
        CHECK(Hex(o2, 20) == "da39a3ee5e6b4b0d3255bfef95601890afd80709");
    }
    // RFC 1321 examples, from memory and from a file
    struct { const char* s; const char* d; } rfc[] = {
        {"", "d41d8cd98f00b204e9800998ecf8427e"},
        {"a", "0cc175b9c0f1b6a831c399e269772661"},
        {"abc", "900150983cd24fb0d6963f7d28e17f72"},
        {"message digest", "f96b697d7cb7938d525a2f31aaf161d0"},
        {"abcdefghijklmnopqrstuvwxyz", "c3fcd3d76192e4007dfb496cca67e13b"},
        {"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789", "d174ab98d277d9f5a5611c2c9f419d9f"},
        {"12345678901234567890123456789012345678901234567890123456789012345678901234567890", "57edf4a22be3c955ac49da2e2107b67a"},
    };
    for (int i = 0; i < 7; i++)
    {
        CHECK(Md5Memory(rfc[i].s, std::strlen(rfc[i].s)) == rfc[i].d);
        const fs::path f = w / ("rfc" + std::to_string(i + 1) + ".txt");
        WriteHostFile(f, rfc[i].s);
        bool ok = false;
        CHECK(Md5OfFile(f, &ok) == rfc[i].d);
        CHECK(ok);
    }
    // files around the 1 MiB read buffer: exactly 1 MiB, one byte more, 3 MiB + 123 (4 reads, the last short)
    for (size_t n : {size_t(1) << 20, (size_t(1) << 20) + 1, (size_t(3) << 20) + 123})
    {
        const std::vector<uint8_t> v = Pattern(n);
        const fs::path f = w / ("big" + std::to_string(n) + ".bin");
        WriteHostFile(f, std::string_view(reinterpret_cast<const char*>(v.data()), v.size()));
        bool ok = false;
        const std::string mem = Md5Memory(v.data(), v.size());
        CHECK(Md5OfFile(f, &ok) == mem);
        CHECK(ok);
        if (n == (size_t(3) << 20) + 123) CHECK(mem == "946edc6cb15349e11955113166ec97e2");
    }
    {   // SHA-1 of the same 3 MiB + 123 bytes, in one piece and in 1 MiB pieces
        const std::vector<uint8_t> v = Pattern((size_t(3) << 20) + 123);
        CHECK(Sha1OneShot(v.data(), v.size()) == "fb58109e98570faaa520ee08f7d7c8a243e73034");
        Sha1 h;
        for (size_t o = 0; o < v.size(); o += (1u << 20)) h.Update(v.data() + o, std::min<size_t>(1u << 20, v.size() - o));
        uint8_t out[20];
        h.Final(out);
        CHECK(Hex(out, 20) == "fb58109e98570faaa520ee08f7d7c8a243e73034");
    }
    {   // files that cannot be hashed: an empty file is fine (the digest of nothing), a missing file and a folder are not
        bool ok = false;
        WriteHostFile(w / "empty.bin", "");
        CHECK(Md5OfFile(w / "empty.bin", &ok) == "d41d8cd98f00b204e9800998ecf8427e");
        CHECK(ok);
        Md5OfFile(w / "does-not-exist.bin", &ok);
        CHECK(!ok);
        std::error_code ec;
        fs::create_directories(w / "a-directory", ec);
        Md5OfFile(w / "a-directory", &ok);   // (Linux opens a folder and then fails to read it)
        CHECK(!ok);
    }
}

#ifndef _WIN32
// ---- text the Linux checks produce, compared with the recorded text
static std::string s_text;
#if defined(__GNUC__)
__attribute__((format(printf, 1, 2)))
#endif
static void Out(const char* fmt, ...)
{
    char t[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(t, sizeof t, fmt, ap);
    va_end(ap);
    s_text += t;
}
// Compares what Out collected with the recorded text (saving it first when the named variable holds a file name)
static void FinishText(const char* what, const char* want, const char* saveVariable)
{
    if (const char* save = std::getenv(saveVariable))
    {
        std::ofstream f(save, std::ios::binary);
        f << s_text;
    }
    CheckGoldenLines(what, want, s_text);
    s_text.clear();
}

// ---- compat.h's stand-ins for MSVC functions (the program builds with compat.h forced in on Linux)
// _wfopen / _wfopen_s hand fopen a narrow copy of the mode; this stand-in for fopen (-Wl,--wrap=fopen) records it
static bool g_recordFopenModes = false;
#ifndef __APPLE__   // (macOS's linker has no --wrap: the modes aren't recorded there, and WfopenTests is left out)
extern "C" FILE* __real_fopen(const char* path, const char* mode);
extern "C" FILE* __wrap_fopen(const char* path, const char* mode)
{
    if (g_recordFopenModes)
    {
        size_t n = 0;
        while (n < 32 && mode[n] != '\0') n++;
        Out("  fopen mode len=%zu bytes=", n);
        for (size_t i = 0; i <= n && i < 32; i++) Out("%02x", static_cast<unsigned char>(mode[i]));
        Out("\n");
    }
    return __real_fopen(path, mode);
}
#endif

static void Bytes(const char* name, const char* buf, size_t n, int rc)
{
    Out("%s rc=%d bytes=", name, rc);
    for (size_t i = 0; i < n; i++) Out("%02x", static_cast<unsigned char>(buf[i]));
    Out("\n");
}

static_assert(_countof("abcd") == 5, "_countof of a const char array");
static int s_arr[7];
static_assert(_countof(s_arr) == 7, "_countof of a non-const array");
static __forceinline int Twice(int v) { return v * 2; }

static void CompatTests(const std::string& w)
{
    Out("countof ok, forceinline %d\n", Twice(21));
    YieldProcessor();
    for (int s : {0, 1, 4, 31, 32, 33, 63, 64, -1, -31, -32})
        Out("rotl(0x80000001,%d)=%08x rotl(0x12345678,%d)=%08x\n", s, _rotl(0x80000001u, s), s, _rotl(0x12345678u, s));
    Out("bswap16 %04x %04x %04x\n", _byteswap_ushort(0x1234), _byteswap_ushort(0x00FF), _byteswap_ushort(0xFF00));
    Out("bswap32 %08x %08x\n", _byteswap_ulong(0x12345678u), _byteswap_ulong(0xFF000001u));
    Out("bswap64 %016llx %016llx\n", static_cast<unsigned long long>(_byteswap_uint64(0x0123456789ABCDEFull)),
        static_cast<unsigned long long>(_byteswap_uint64(0xFF00000000000001ull)));
    // bounded copies: the whole buffer is shown (0xAA = untouched)
    char b[8];
    int rc;
    std::memset(b, 0xAA, 8); rc = strcpy_s(b, 8, "abc"); Bytes("strcpy_s fit", b, 8, rc);
    std::memset(b, 0xAA, 8); rc = strcpy_s(b, 8, "abcdefghijk"); Bytes("strcpy_s trunc", b, 8, rc);
    std::memset(b, 0xAA, 8); rc = strcpy_s(b, 8, nullptr); Bytes("strcpy_s nullsrc", b, 8, rc);
    std::memset(b, 0xAA, 8); rc = strcpy_s(b, 0, "abc"); Bytes("strcpy_s size0", b, 8, rc);
    rc = strcpy_s(static_cast<char*>(nullptr), 8, "abc"); Out("strcpy_s nulldst rc=%d\n", rc);
    std::memset(b, 0xAA, 8); rc = strcpy_s(b, "xy"); Bytes("strcpy_s array", b, 8, rc);
    std::memset(b, 0xAA, 8); rc = strcpy_s(b, 1, "abc"); Bytes("strcpy_s size1", b, 8, rc);
    std::memset(b, 0xAA, 8); rc = strncpy_s(b, 8, "abcdef", 3); Bytes("strncpy_s count3", b, 8, rc);
    std::memset(b, 0xAA, 8); rc = strncpy_s(b, 8, "abcdefghijk", 20); Bytes("strncpy_s trunc", b, 8, rc);
    std::memset(b, 0xAA, 8); rc = strncpy_s(b, 8, "ab", 0); Bytes("strncpy_s count0", b, 8, rc);
    std::memset(b, 0xAA, 8); rc = strncpy_s(b, 8, nullptr, 3); Bytes("strncpy_s nullsrc", b, 8, rc);
    std::memset(b, 0xAA, 8); rc = strncpy_s(b, 0, "ab", 3); Bytes("strncpy_s size0", b, 8, rc);
    rc = strncpy_s(static_cast<char*>(nullptr), 8, "ab", 3); Out("strncpy_s nulldst rc=%d\n", rc);
    const auto sign = [](int v) { return v < 0 ? -1 : v > 0 ? 1 : 0; };
    Out("stricmp %d %d %d strnicmp %d %d\n", sign(_stricmp("Hello", "hELLO")), sign(_stricmp("a", "B")), sign(_stricmp("b", "A")),
        sign(_strnicmp("HELLOx", "helloy", 5)), sign(_strnicmp("HELLOx", "helloy", 6)));
    // opening files
    const std::string f = w + "/compat_file.txt";
    FILE* fp = nullptr;
    rc = fopen_s(&fp, f.c_str(), "wb"); Out("fopen_s write rc=%d file=%d\n", rc, fp != nullptr);
    if (fp) { std::fputs("hello", fp); std::fclose(fp); }
    fp = reinterpret_cast<FILE*>(1); rc = fopen_s(&fp, (w + "/missing/none.txt").c_str(), "rb"); Out("fopen_s missing rc=%d file=%d\n", rc, fp != nullptr);
    fp = _wfopen(f.c_str(), L"rb"); Out("_wfopen rb %d\n", fp != nullptr); if (fp) std::fclose(fp);
    fp = _wfopen(f.c_str(), L"rbXXXXXXXXXXXX"); Out("_wfopen long mode %d\n", fp != nullptr); if (fp) std::fclose(fp);
    fp = _wfopen(f.c_str(), L"r+b"); Out("_wfopen r+b %d\n", fp != nullptr); if (fp) std::fclose(fp);
    fp = reinterpret_cast<FILE*>(1); rc = _wfopen_s(&fp, f.c_str(), L"rb"); Out("_wfopen_s rc=%d file=%d\n", rc, fp != nullptr); if (fp) std::fclose(fp);
    fp = reinterpret_cast<FILE*>(1); rc = _wfopen_s(&fp, (w + "/missing/x").c_str(), L"rb"); Out("_wfopen_s missing rc=%d file=%d\n", rc, fp != nullptr);
    fp = _fsopen(f.c_str(), "rb", _SH_DENYWR); Out("_fsopen %d share=%d\n", fp != nullptr, _SH_DENYWR);
    if (fp)
    {   // 64-bit positions past 4 GiB (seeking past the end of a read-only stream is allowed)
        const int s1 = _fseeki64(fp, 5000000000LL, SEEK_SET);
        const long long t1 = static_cast<long long>(_ftelli64(fp));
        const int s2 = _fseeki64(fp, -1, SEEK_END);
        const long long t2 = static_cast<long long>(_ftelli64(fp));
        Out("fseeki64 %d tell %lld; end-1 %d tell %lld\n", s1, t1, s2, t2);
        std::fclose(fp);
    }
    time_t t = 1700000000;
    struct tm a {}, g {};
    const int r1 = gmtime_s(&g, &t), r2 = localtime_s(&a, &t);
    Out("gmtime_s %d %04d-%02d-%02d %02d:%02d:%02d localtime_s %d\n", r1, g.tm_year + 1900, g.tm_mon + 1, g.tm_mday, g.tm_hour,
        g.tm_min, g.tm_sec, r2);
    Out("mkgmtime %lld\n", static_cast<long long>(_mkgmtime(&g)));
}
static const char kCompatGolden[] =
#include "compat_golden.inc"
    ;

// the narrow mode string _wfopen / _wfopen_s hand to fopen, for wide modes of 0..12 characters, an embedded
// terminator and wide characters above 0x7F / 0xFF, on a stack pre-filled with 0xAA before every call (a
// missing terminator would show as extra bytes)
__attribute__((noinline)) static void Poison()
{
    volatile unsigned char junk[4096];
    for (size_t i = 0; i < sizeof(junk); i++) junk[i] = 0xAA;
}
static void WfopenCase(const char* name, const std::string& f, const wchar_t* mode)
{
    Out("%s\n", name);
    Poison();
    FILE* fp = _wfopen(f.c_str(), mode);
    Out("  _wfopen file=%d\n", fp != nullptr);
    if (fp) std::fclose(fp);
    Poison();
    fp = reinterpret_cast<FILE*>(1);
    const int rc = _wfopen_s(&fp, f.c_str(), mode);
    Out("  _wfopen_s rc=%d file=%d\n", rc, fp != nullptr);
    if (fp) std::fclose(fp);
}
static void WfopenTests(const std::string& w)
{
    const std::string f = w + "/wfopen_file.txt";
    WriteHostFile(f, "x");
    const wchar_t* modes[] = {L"", L"r", L"rb", L"r+b", L"rb+e", L"rb,cc", L"rb,ccs", L"rb,ccs=", L"rb,ccs=U",
                              L"rb,ccs=UT", L"rb,ccs=UTF", L"rbXXXXXXXXXXXX", L"abcdefghijkl"};
    g_recordFopenModes = true;
    for (const wchar_t* m : modes)
    {
        char label[64];
        std::snprintf(label, sizeof(label), "mode of %zu wide chars", std::wcslen(m));
        WfopenCase(label, f, m);
    }
    const wchar_t embedded[] = {L'r', L'b', L'\0', L'X', L'X', L'X', L'X', L'X', L'X', L'\0'};
    WfopenCase("embedded terminator after 2", f, embedded);
    const wchar_t high[] = {L'r', static_cast<wchar_t>(0x00E9), static_cast<wchar_t>(0x0162), static_cast<wchar_t>(0x1F600), L'b', L'\0'};
    WfopenCase("wide chars above 0x7F", f, high);
    const wchar_t ten[] = {L'r', L'b', L'1', L'2', L'3', L'4', L'5', L'6', L'7', L'8', L'\0'};
    WfopenCase("ten chars, limit 7", f, ten);
    g_recordFopenModes = false;
}
static const char kWfopenGolden[] =
#include "wfopen_golden.inc"
    ;

// ---- keys.h: every VK_ value and the uses shared code makes of them (case labels, int conversion,
// overload choice, template deduction, a const int copy's address, arithmetic)
#define K(n) {#n, n}
struct KeyEntry { const char* name; int value; };
static const KeyEntry kAllKeys[] = {
    K(VK_LBUTTON), K(VK_RBUTTON), K(VK_MBUTTON), K(VK_XBUTTON1), K(VK_XBUTTON2), K(VK_BACK), K(VK_TAB),
    K(VK_RETURN), K(VK_ESCAPE), K(VK_SPACE), K(VK_PRIOR), K(VK_NEXT), K(VK_END), K(VK_HOME), K(VK_LEFT),
    K(VK_UP), K(VK_RIGHT), K(VK_DOWN), K(VK_INSERT), K(VK_DELETE), K(VK_NUMPAD0), K(VK_NUMPAD1),
    K(VK_NUMPAD2), K(VK_NUMPAD3), K(VK_NUMPAD4), K(VK_NUMPAD5), K(VK_NUMPAD6), K(VK_NUMPAD7), K(VK_NUMPAD8),
    K(VK_NUMPAD9), K(VK_F1), K(VK_F2), K(VK_F3), K(VK_F4), K(VK_F5), K(VK_F6), K(VK_F7), K(VK_F8), K(VK_F9),
    K(VK_F10), K(VK_F11), K(VK_F12), K(VK_LSHIFT), K(VK_RSHIFT), K(VK_LCONTROL), K(VK_RCONTROL), K(VK_LMENU),
    K(VK_RMENU),
};
#undef K
static const char* KeyOverload(int) { return "int"; }
static const char* KeyOverload(long) { return "long"; }
static const char* KeyOverload(unsigned) { return "unsigned"; }
template <typename T> static const char* KeyKind(T) { return std::is_enum_v<T> ? "enum" : std::is_same_v<T, int> ? "int" : "other"; }
static int KeyByRef(const int& v) { return v; }
static const char* KeySwitch(int k)
{
    switch (k)
    {
    case VK_F1: return "F1";
    case VK_ESCAPE: return "Esc";
    case VK_NUMPAD9: return "Num9";
    case VK_LMENU: return "LAlt";
    default: return "-";
    }
}
static void KeysTests()
{
    Out("count %zu\n", sizeof(kAllKeys) / sizeof(kAllKeys[0]));
    for (const KeyEntry& e : kAllKeys) Out("%s=0x%02X\n", e.name, e.value);
    Out("overload %s kind %s sizeof %zu underlying-int %d\n", KeyOverload(VK_F1), KeyKind(VK_F1), sizeof(VK_F1),
        static_cast<int>(std::is_same_v<std::underlying_type_t<decltype(VK_F1)>, int>));
    Out("same type F1/LBUTTON %d\n", static_cast<int>(std::is_same_v<decltype(VK_F1), decltype(VK_LBUTTON)>));
    Out("switch %s %s %s %s %s\n", KeySwitch(0x70), KeySwitch(0x1B), KeySwitch(0x69), KeySwitch(0xA4), KeySwitch(0x99));
    Out("arith %d %d byref %d\n", VK_F1 + 3, VK_NUMPAD0 + 9 == VK_NUMPAD9, KeyByRef(VK_F12));
}
static const char kKeysGolden[] =
#include "keys_golden.inc"
    ;
#endif   // !_WIN32

// Which program folders are an app bundle's, and where its files are then
static void AppBundleTests()
{
    CHECK(AppBundle_Resources("/Applications/RecompArch.app/Contents/MacOS") == fs::path("/Applications/RecompArch.app/Contents/Resources"));
    CHECK(AppBundle_Resources("/Users/a b/My Copy.app/Contents/MacOS") == fs::path("/Users/a b/My Copy.app/Contents/Resources"));
    CHECK(AppBundle_Frameworks("/Applications/RecompArch.app/Contents/MacOS") == fs::path("/Applications/RecompArch.app/Contents/Frameworks"));
    // a plain folder, a build folder, a folder that only looks a little like one, a place deeper inside
    for (const char* no : { "/home/me/RecompArch", "/src/out", "", "/", "MacOS", "/x/Contents/MacOS", "/x/RecompArch/Contents/MacOS",
                            "/x/RecompArch.app/MacOS", "/x/RecompArch.app/Contents/Resources", "/x/RecompArch.app/Contents/MacOS/sub" })
        CHECK(AppBundle_Resources(no).empty());
}

void PortsTests(void (*check)(bool, int, const char*));   // ports_test.cpp

int main()
{
    const fs::path base = FreshTestRoot("recomparch_platform_test");
    SdlGamepadTests();
    AppBundleTests();
    PortsTests(test_harness_detail::Check);
    HashTests(base / "hash");
#ifndef _WIN32
    const std::string w = (base / "compat").string();
    fs::create_directories(w);
    CompatTests(w);
    FinishText("compat.h", kCompatGolden, "PLATFORM_TEST_SAVE_COMPAT");
#ifdef __APPLE__
    (void)WfopenTests, (void)kWfopenGolden;
#else
    WfopenTests(w);
    FinishText("compat.h _wfopen modes", kWfopenGolden, "PLATFORM_TEST_SAVE_WFOPEN");
#endif
    KeysTests();
    FinishText("keys.h", kKeysGolden, "PLATFORM_TEST_SAVE_KEYS");
#endif
    std::error_code ec;
    fs::remove_all(base, ec);
    return TestSummary();
}

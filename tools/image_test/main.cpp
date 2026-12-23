// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_image_test: the PNG files the program writes (screenshots, texture dumps) and reads
// (texture packs) hold the right colours. Image_SavePNG and Image_LoadPNG of the system this is built
// for (runtime/platform/image.h; Windows: WIC, Linux: SDL3) run on real files.
//
// The reader is checked first, against a PNG whose every byte is written out below; the writer is then
// checked through that reader. A writer and a reader that both swapped red and blue would agree with
// each other, so a round trip alone would prove nothing.
// Usage: recomparch_image_test (no arguments). Prints each failed check; exits non-zero if any failed.
#include "platform/image.h"

#include "../test_harness/test_harness.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>
#ifndef _WIN32
#include <csignal>
#include <sys/resource.h>
#endif

namespace fs = std::filesystem;

// The whole file as bytes ("" if it can't be read)
static std::string ReadWholeFile(const fs::path& file)
{
    std::ifstream in(file, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

// 4 x 1 pixels: red, green, blue, and 10 20 30 at half opacity (R, G, B, A bytes, as PNG stores them;
// the data block holds them uncompressed: ff 00 00 ff, 00 ff 00 ff, 00 00 ff ff, 10 20 30 80)
static const unsigned char kKnownPng[] = {
    0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A,
    0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x01,
    0x08, 0x06, 0x00, 0x00, 0x00, 0xF9, 0x3C, 0x0F, 0xCD,
    0x00, 0x00, 0x00, 0x1C, 0x49, 0x44, 0x41, 0x54, 0x78, 0x01, 0x01, 0x11, 0x00, 0xEE, 0xFF, 0x00,
    0xFF, 0x00, 0x00, 0xFF, 0x00, 0xFF, 0x00, 0xFF, 0x00, 0x00, 0xFF, 0xFF, 0x10, 0x20, 0x30, 0x80,
    0x3D, 0x55, 0x06, 0xDB, 0x09, 0x60, 0xDF, 0x7E,
    0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82};
static const std::vector<uint8_t> kKnownPixels = {0xFF, 0x00, 0x00, 0xFF, 0x00, 0xFF, 0x00, 0xFF,
                                                  0x00, 0x00, 0xFF, 0xFF, 0x10, 0x20, 0x30, 0x80};

// Prints the first pixel that differs, both as R G B A
static void ShowDifference(const char* what, const std::vector<uint8_t>& want, const std::vector<uint8_t>& got)
{
    for (size_t i = 0; i + 4 <= want.size() && i + 4 <= got.size(); i += 4)
        if (!std::equal(want.begin() + i, want.begin() + i + 4, got.begin() + i))
        {
            std::printf("%s, pixel %zu: want %02x %02x %02x %02x, got %02x %02x %02x %02x\n", what, i / 4, want[i],
                        want[i + 1], want[i + 2], want[i + 3], got[i], got[i + 1], got[i + 2], got[i + 3]);
            return;
        }
}

// Saves `pixels` (R, G, B, A bytes), reads the file again and compares every byte
static void RoundTrip(const char* what, const fs::path& file, uint32_t w, uint32_t h, const std::vector<uint8_t>& pixels)
{
    std::vector<uint32_t> words((size_t)w * h);   // (the callers' form: red in the lowest byte)
    for (size_t i = 0; i < words.size(); i++)
        words[i] = (uint32_t)pixels[i * 4] | (uint32_t)pixels[i * 4 + 1] << 8 | (uint32_t)pixels[i * 4 + 2] << 16 |
                   (uint32_t)pixels[i * 4 + 3] << 24;
    const std::vector<uint32_t> before = words;
    CHECK(Image_SavePNG(file, w, h, words.data()));
    CHECK(words == before);   // the caller's picture is left alone
    uint32_t gotW = 0, gotH = 0;
    std::vector<uint8_t> got;
    CHECK(Image_LoadPNG(file, gotW, gotH, got));
    CHECK(gotW == w && gotH == h);
    CHECK(got == pixels);
    if (got != pixels) ShowDifference(what, pixels, got);
}

int main()
{
    const fs::path base = FreshTestRoot("recomparch_image_test");
    Image_Init();

    // the reader, against the bytes above
    uint32_t w = 0, h = 0;
    std::vector<uint8_t> got;
    WriteHostFile(base / "known.png", std::string(reinterpret_cast<const char*>(kKnownPng), sizeof(kKnownPng)));
    CHECK(Image_LoadPNG(base / "known.png", w, h, got));
    CHECK(w == 4 && h == 1);
    CHECK(got == kKnownPixels);
    if (got != kKnownPixels) ShowDifference("the known file", kKnownPixels, got);

    // the writer: the same four colours, a single pixel, and a picture with an odd width in which all
    // pixels differ, from opaque to see-through (a texture dump keeps the colour under alpha 0)
    RoundTrip("four colours", base / "four.png", 4, 1, kKnownPixels);
    RoundTrip("one pixel", base / "one.png", 1, 1, {0xC8, 0x64, 0x0A, 0xFF});
    std::vector<uint8_t> many;
    for (int y = 0; y < 5; y++)
        for (int x = 0; x < 7; x++)
            many.insert(many.end(), {(uint8_t)(200 + x), (uint8_t)(100 + y), (uint8_t)(x * 5 + y), (uint8_t)(x * 42)});
    RoundTrip("7 x 5", base / "many.png", 7, 5, many);
    // over a bigger file that is already there
    RoundTrip("written again", base / "many.png", 1, 1, {0x01, 0x02, 0x03, 0x04});

    // a file that can't be made
    const uint32_t pixel = 0xFF0000FFu;
    CHECK(!Image_SavePNG(base / "no such folder" / "x.png", 1, 1, &pixel));
    CHECK(!fs::exists(base / "no such folder"));

    // the file is written under "<name>.part" and renamed at the end: none is left after a good save
    CHECK(!fs::exists(base / "many.png.part"));
    // a save that is written out but can't take the name (a folder has it) fails and leaves nothing behind
    fs::create_directories(base / "taken.png");
    CHECK(!Image_SavePNG(base / "taken.png", 1, 1, &pixel));
    CHECK(fs::is_directory(base / "taken.png"));
    CHECK(!fs::exists(base / "taken.png.part"));

    // the point of the ".part" file: a save that fails leaves the older file whole. A folder holds the
    // ".part" name, so the new file can't be written; a writer that writes straight to the name would
    // spoil "KEEP"
    WriteHostFile(base / "f.png", "KEEP");
    fs::create_directories(base / "f.png.part");
    WriteHostFile(base / "f.png.part" / "inside", "x");
    CHECK(!Image_SavePNG(base / "f.png", 1, 1, &pixel));
    CHECK(ReadWholeFile(base / "f.png") == "KEEP");
    CHECK(ReadWholeFile(base / "f.png.part" / "inside") == "x");

#ifndef _WIN32
    // a full disk: the PNG (about 4 MB of noise) can only be written in part. The file-size limit gives the
    // write the same error as a full disk (EFBIG instead of ENOSPC); SIGXFSZ, which would end the program,
    // is ignored for this. The save must fail, and the older file must keep its bytes.
    {
        const uint32_t side = 1024;
        std::vector<uint32_t> noise((size_t)side * side);
        uint32_t seed = 12345;
        for (uint32_t& word : noise) word = seed = seed * 1664525u + 1013904223u;   // noise doesn't compress
        WriteHostFile(base / "big.png", "KEEP");
        rlimit old{};
        getrlimit(RLIMIT_FSIZE, &old);
        rlimit small = old;
        small.rlim_cur = 1 << 20;   // 1 MB
        if (old.rlim_cur != RLIM_INFINITY && old.rlim_cur < small.rlim_cur) small.rlim_cur = old.rlim_cur;
        void (*oldHandler)(int) = std::signal(SIGXFSZ, SIG_IGN);
        CHECK(setrlimit(RLIMIT_FSIZE, &small) == 0);
        const bool saved = Image_SavePNG(base / "big.png", side, side, noise.data());
        setrlimit(RLIMIT_FSIZE, &old);
        std::signal(SIGXFSZ, oldHandler);
        CHECK(!saved);
        CHECK(ReadWholeFile(base / "big.png") == "KEEP");
        CHECK(!fs::exists(base / "big.png.part"));
    }
    // a full disk that only shows at the close: a small PNG (16 x 16 noise, about 1.1 KB) sits whole in
    // stdio's buffer, so every fwrite succeeds and the bytes only reach the file at fclose, which then
    // fails (200-byte limit). A writer that ignores fclose's result would rename a cut-off file over "KEEP".
    {
        const uint32_t side = 16;
        std::vector<uint32_t> noise((size_t)side * side);
        uint32_t seed = 54321;
        for (uint32_t& word : noise) word = seed = seed * 1664525u + 1013904223u;   // noise doesn't compress
        WriteHostFile(base / "small.png", "KEEP");
        rlimit old{};
        getrlimit(RLIMIT_FSIZE, &old);
        rlimit tiny = old;
        tiny.rlim_cur = 200;   // 200 bytes: less than the PNG, which is less than stdio's buffer
        void (*oldHandler)(int) = std::signal(SIGXFSZ, SIG_IGN);
        const bool limited = setrlimit(RLIMIT_FSIZE, &tiny) == 0;
        const bool saved = Image_SavePNG(base / "small.png", side, side, noise.data());
        setrlimit(RLIMIT_FSIZE, &old);   // both back before any CHECK, which may write
        std::signal(SIGXFSZ, oldHandler);
        CHECK(limited);
        CHECK(!saved);
        CHECK(ReadWholeFile(base / "small.png") == "KEEP");
        CHECK(!fs::exists(base / "small.png.part"));
    }
#endif

    std::error_code ec;
    fs::remove_all(base, ec);
    return TestSummary();
}

// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_cng_test (Windows only): the SHA-1 / MD5 wrappers' failure paths (runtime/platform/win32/
// sha1.cpp and md5.cpp), with the system's CNG hash calls replaced by ones that can fail on demand
// (cng_fake.cpp, cng_fault.h: BCryptCreateHash failing, the first or second BCryptHashData failing,
// BCryptFinishHash failing) and count the handles they create and destroy. For each of the five modes it
// runs the Sha1 object, Sha1_Hash, Md5_Hash and Md5_File on a 3 MiB + 123 byte file, an empty file and a
// missing file, and prints one line per call: what it returned, what it left in the digest buffer (0xAA
// bytes = untouched) and the counters. The text is compared with cng_golden.inc (the answers recorded from
// the wrappers when this test was written; they equal the earlier wrappers' answers). What it pins: a
// failure is returned (never reported as success), the digest buffer is not written on failure, and every
// created handle is destroyed (creates == destroys on every line). To record new text after a change on
// purpose, run with CNG_TEST_SAVE_GOLDEN set to a file name and copy that file's text into cng_golden.inc.
// Usage: recomparch_cng_test (no arguments). Prints each failed check; exits non-zero if any failed.
#include "cng_fault.h"
#include "platform/md5.h"
#include "platform/sha1.h"

#include "../test_harness/test_harness.h"

#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

static const char kCngGolden[] =
#include "cng_golden.inc"
    ;

static std::string s_text;
static void Line(const char* fmt, ...)
{
    char t[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(t, sizeof t, fmt, ap);
    va_end(ap);
    s_text += t;
}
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
static void Reset(bool create, int hashAt, bool finish)
{
    g_cng = CngFaultState{};
    g_cng.failCreate = create;
    g_cng.failHashAtCall = hashAt;
    g_cng.failFinish = finish;
}
static void Counters(const char* tag)
{
    Line("  %s: creates=%d destroys=%d hashCalls=%d finishes=%d\n", tag, g_cng.creates, g_cng.destroys, g_cng.hashCalls,
         g_cng.finishes);
    CHECK(g_cng.creates == g_cng.destroys);   // (every created handle is destroyed, whichever way the call ended)
}
struct Mode
{
    const char* name;
    bool create;
    int hashAt;
    bool finish;
};
static const Mode kModes[] = {
    {"none", false, 0, false}, {"create", true, 0, false}, {"hash1", false, 1, false},
    {"hash2", false, 2, false}, {"finish", false, 0, true},
};

int main()
{
    const fs::path w = FreshTestRoot("recomparch_cng_test");
    std::vector<uint8_t> big((size_t(3) << 20) + 123);
    for (size_t i = 0; i < big.size(); i++) big[i] = static_cast<uint8_t>(i % 251);
    WriteHostFile(w / "big.bin", std::string_view(reinterpret_cast<const char*>(big.data()), big.size()));
    WriteHostFile(w / "empty.bin", "");
    for (const Mode& m : kModes)
    {
        Line("mode %s\n", m.name);
        {   // the Sha1 object: Update ignores failures, Final does not write when finishing failed
            Reset(m.create, m.hashAt, m.finish);
            uint8_t out[20];
            for (auto& b : out) b = 0xAA;
            {
                Sha1 h;
                Line(" sha1-obj ok=%d", h.Ok() ? 1 : 0);
                h.Update("abc", 3);
                h.Update(big.data(), big.size());
                h.Final(out);
            }
            Line(" out=%s\n", Hex(out, 20).c_str());
            Counters("sha1-obj");
        }
        {
            Reset(m.create, m.hashAt, m.finish);
            uint8_t out[20];
            for (auto& b : out) b = 0xAA;
            const bool ok = Sha1_Hash(big.data(), big.size(), out);
            Line(" sha1-hash ret=%d out=%s\n", ok ? 1 : 0, Hex(out, 20).c_str());
            Counters("sha1-hash");
        }
        {
            Reset(m.create, m.hashAt, m.finish);
            uint8_t out[16];
            for (auto& b : out) b = 0xAA;
            const bool ok = Md5_Hash(big.data(), big.size(), out);
            Line(" md5-hash ret=%d out=%s\n", ok ? 1 : 0, Hex(out, 16).c_str());
            Counters("md5-hash");
        }
        for (const char* file : {"big.bin", "empty.bin", "missing.bin"})
        {
            Reset(m.create, m.hashAt, m.finish);
            uint8_t out[16];
            for (auto& b : out) b = 0xAA;
            const bool ok = Md5_File(w / file, out);
            Line(" md5-file %s ret=%d out=%s\n", file, ok ? 1 : 0, Hex(out, 16).c_str());
            Counters("md5-file");
        }
    }
    if (const char* save = std::getenv("CNG_TEST_SAVE_GOLDEN"))
    {
        std::ofstream f(save, std::ios::binary);
        f << s_text;
    }
    CheckGoldenLines("CNG failure paths", kCngGolden, s_text);
    std::error_code ec;
    fs::remove_all(w, ec);
    return TestSummary();
}

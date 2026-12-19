// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_patch: applies (or makes) the binary patches mods bring, with the same code the
// program uses (runtime/mods/patch_apply.cpp). tools/patches.py runs it for xdelta patches
// it can't read itself.
//
//   recomparch_patch apply PATCH SOURCE OUT      BPS, UPS, IPS or xdelta/VCDIFF (by extension)
//   recomparch_patch make-vcdiff SOURCE TARGET OUT [none|djw|fgk|lzma]
//   recomparch_patch --help
#include "mods/patch_apply.h"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

static bool ReadFile(const char* path, std::vector<uint8_t>& out)
{
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return true;
}

static bool WriteFile(const char* path, const std::vector<uint8_t>& data)
{
    std::ofstream f(path, std::ios::binary);
    f.write((const char*)data.data(), (std::streamsize)data.size());
    return (bool)f;
}

static int Usage()
{
    printf("recomparch_patch apply PATCH SOURCE OUT\n"
           "    applies a .bps, .ups, .ips or .xdelta/.vcdiff patch (chosen by its extension)\n"
           "recomparch_patch make-vcdiff SOURCE TARGET OUT [none|djw|fgk|lzma]\n"
           "    makes an xdelta (VCDIFF) patch with the given secondary compression (default none)\n");
    return 2;
}

int main(int argc, char** argv)
{
    if (argc < 2 || !strcmp(argv[1], "--help") || !strcmp(argv[1], "-h")) return Usage();
    std::string cmd = argv[1];
    if (cmd == "apply" && argc == 5)
    {
        std::vector<uint8_t> patch, source, out;
        if (!ReadFile(argv[2], patch) || !ReadFile(argv[3], source))
        {
            fprintf(stderr, "cannot read %s or %s\n", argv[2], argv[3]);
            return 1;
        }
        PatchFormat fmt = Patch_FormatOf(argv[2]);
        std::string err;
        if (fmt == PatchFormat::None)
        {
            fprintf(stderr, "%s: not a patch this program reads (.bps, .ups, .ips, .xdelta, .vcdiff)\n", argv[2]);
            return 1;
        }
        if (!Patch_Apply(fmt, patch, source, out, err))
        {
            fprintf(stderr, "%s: %s\n", argv[2], err.c_str());
            return 1;
        }
        if (!WriteFile(argv[4], out))
        {
            fprintf(stderr, "cannot write %s\n", argv[4]);
            return 1;
        }
        printf("%s: %zu -> %zu bytes\n", argv[2], source.size(), out.size());
        return 0;
    }
    if (cmd == "make-vcdiff" && (argc == 5 || argc == 6))
    {
        std::vector<uint8_t> source, target, out;
        if (!ReadFile(argv[2], source) || !ReadFile(argv[3], target))
        {
            fprintf(stderr, "cannot read %s or %s\n", argv[2], argv[3]);
            return 1;
        }
        std::string err;
        if (!Patch_MakeVcdiff(source, target, argc == 6 ? argv[5] : "none", out, err) || !WriteFile(argv[4], out))
        {
            fprintf(stderr, "%s\n", err.empty() ? "cannot write the patch" : err.c_str());
            return 1;
        }
        printf("%s: %zu bytes\n", argv[4], out.size());
        return 0;
    }
    return Usage();
}

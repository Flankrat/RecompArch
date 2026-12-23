// SPDX-License-Identifier: GPL-3.0-or-later
// The mod installer (runtime/mods/mod_install.cpp, with libarchive) on damaged archives
#include "fuzz.h"
#include "mods/mod_install.h"

#include <archive.h>
#include <archive_entry.h>

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>

namespace fs = std::filesystem;

namespace
{
void Run(const uint8_t* data, size_t size)
{
    const fs::path dir = FuzzDir() / "archive";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir / "box", ec);
    const fs::path file = FuzzDir() / "mod.zip";
    std::ofstream(file, std::ios::binary | std::ios::trunc).write((const char*)data, (std::streamsize)size);
    InstallTargets t;
    t.modsDir = dir / "box" / "mods";
    t.texturesDir = dir / "box" / "textures";
    t.gameId = "GZZE01";
    t.discFiles = { "a.bin", "dir/b.bin", "rel/c.rel" };
    t.recycle = false;
    InstallSource source;
    source.modId = 7;
    source.name = "Fuzz";
    ModInstall_Archive(file, source, t);
    // nothing outside the two folders it was given
    for (const auto& e : fs::directory_iterator(dir, ec))
        if (e.path().filename() != "box") { std::printf("written outside: %s\n", e.path().string().c_str()); std::abort(); }
    for (const auto& e : fs::directory_iterator(dir / "box", ec))
        if (e.path().filename() != "mods" && e.path().filename() != "textures")
        {
            std::printf("written outside: %s\n", e.path().string().c_str());
            std::abort();
        }
}

FuzzBytes Make(bool seven, const std::vector<std::pair<std::string, std::string>>& files)
{
    FuzzBytes out(1 << 20);
    size_t used = 0;
    archive* a = archive_write_new();
    if (seven) archive_write_set_format_7zip(a);
    else archive_write_set_format_zip(a);
    archive_write_open_memory(a, out.data(), out.size(), &used);
    for (const auto& [name, text] : files)
    {
        archive_entry* e = archive_entry_new();
        archive_entry_set_pathname(e, name.c_str());
        archive_entry_set_filetype(e, AE_IFREG);
        archive_entry_set_perm(e, 0644);
        archive_entry_set_size(e, (la_int64_t)text.size());
        archive_write_header(a, e);
        archive_write_data(a, text.data(), text.size());
        archive_entry_free(e);
    }
    archive_write_close(a);
    archive_write_free(a);
    out.resize(used);
    return out;
}

std::vector<FuzzBytes> Seeds()
{
    const std::vector<std::pair<std::string, std::string>> files = {
        { "Mod/files/a.bin", "hello" }, { "Mod/files/dir/b.bin", std::string(300, 'b') }, { "Mod/mod.ini", "name = x\nauthor = y\n" },
        { "Mod/tex1_8x8_0123456789abcdef_1.png", "png" }, { "Mod/patches/c.rel.ips", "PATCHEOF" },
        { "Mod/hooks/x.cpp", "//" }, { "../up/a.bin", "x" }, { "C:/a.bin", "x" } };
    return { Make(false, files), Make(true, files), Make(false, { { "a.bin", "1" } }),
             // names that aren't UTF-8 (many Japanese and older archives), and one that is
             Make(false, { { "Mod/files/a.bin", "1" }, { "Mod/files/\x82\x93\x82\x94.bin", "2" }, { "Mod/files/caf\xE9.bin", "3" },
                           { "Mod/files/\xE3\x82\xB2.bin", "4" } }) };
}
}   // namespace

const FuzzTarget kArchiveTarget = { "archive", Run, Seeds };

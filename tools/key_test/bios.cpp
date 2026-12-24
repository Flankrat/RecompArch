// SPDX-License-Identifier: GPL-3.0-or-later
// The player's PlayStation BIOS file (install/player_bios.h), with files made up here: no real one is ever used or needed.
#include "install/player_bios.h"
#include "install/player_key.h"

#include <cstdio>
#include <fstream>

namespace fs = std::filesystem;

int PlayerBios_Test(const fs::path& dir)
{
    int failed = 0;
    const auto check = [&](bool ok, const char* what) {
        if (!ok) failed++;
        std::printf("%s BIOS file: %s\n", ok ? "PASS" : "FAIL", what);
    };
    const auto put = [&](const char* name, const std::vector<uint8_t>& b) {
        std::ofstream(dir / name, std::ios::binary).write((const char*)b.data(), (std::streamsize)b.size());
        return dir / name;
    };
    fs::create_directories(dir);
    PlayerKey_SetFolder(dir / "program");
    std::string said;
    std::vector<uint8_t> got;
    check(PlayerBios_Have().empty() && !PlayerBios_Load("SCEA", got, said) && said.empty(), "none is there at first, and nothing is said");

    std::vector<uint8_t> good(kPlayerBiosBytes);   // (sixteen times "lui t0,1", then nothing)
    for (size_t i = 0; i < 64; i += 4) good[i] = 1, good[i + 2] = 8, good[i + 3] = 0x3C;
    std::vector<uint8_t> small(good.begin(), good.end() - 1), large = good, text(kPlayerBiosBytes, 'n'), late = good;
    large.push_back(0);
    late[63] = 0xFF;   // (the 16th instruction is none)
    check(!PlayerBios_Add(put("small", small), said) && said.find("524287") != std::string::npos, "one byte short is refused, with its size");
    check(!PlayerBios_Add(put("large", large), said) && said.find("524289") != std::string::npos, "one byte long is refused");
    check(!PlayerBios_Add(put("empty", {}), said) && !PlayerBios_Add(dir / "nothing here", said) && !PlayerBios_Add(dir, said), "nothing, no file and a folder are refused");
    for (const auto& b : { std::vector<uint8_t>(kPlayerBiosBytes), std::vector<uint8_t>(kPlayerBiosBytes, 0xFF), text, late })
        check(!PlayerBios_Add(put("other", b), said) && said.find("right size") != std::string::npos, "the right size without a program is refused");
    check(PlayerBios_Have().empty(), "nothing refused is kept");

    check(PlayerBios_Add(put("good", good), said) && said == "Added (region not given).", "any other is taken");
    check(PlayerBios_Have().size() == 1 && PlayerBios_Have()[0].region == BiosRegion::Other && fs::file_size(PlayerBios_Path(BiosRegion::Other)) == kPlayerBiosBytes, "and kept");
    for (const char* letters : { "SCEA", "SCEE", "SCEI" })
        check(PlayerBios_Load(letters, got, said) && got == good && said.find("region not given") != std::string::npos, "it is used for every region");
    good[1000] = 7;
    check(PlayerBios_Add(put("good", good), said) && PlayerBios_Load("SCEA", got, said) && got == good, "a second one takes its place");
    // damaged afterwards, or put there by hand: not used, and the reason is there for the log
    std::ofstream(PlayerBios_Path(BiosRegion::Other), std::ios::binary | std::ios::trunc) << "cut off";
    check(PlayerBios_Have().empty() && !PlayerBios_Load("SCEA", got, said) && said.find("isn't used") != std::string::npos, "a damaged copy isn't used");
    // the region from the line that names the version, wherever it lies; the disc's region goes first
    fs::remove(PlayerBios_Path(BiosRegion::Other));
    const auto named = [&](const std::string& line) {
        std::vector<uint8_t> b = good;
        std::copy(line.begin(), line.end(), b.begin() + 5000);
        return b;
    };
    const std::string text_line = "System ROM Version ";
    check(PlayerBios_Add(put("a", named(text_line + "9.1 01/01/99 A")), said) && said == "Added (America, version 9.1).", "America's by its version line");
    check(PlayerBios_Add(put("e", named(text_line + "9.2 01/01/99 E")), said) && said == "Added (Europe, version 9.2).", "Europe's");
    check(PlayerBios_Have().size() == 2, "one of each region stays");
    check(PlayerBios_Load("SCEE", got, said) && said.find("Europe") != std::string::npos && PlayerBios_Load("SCEA", got, said) && said.find("America") != std::string::npos, "the disc's region goes first");
    check(PlayerBios_Load("SCEI", got, said) && said.find("not the disc's region") != std::string::npos, "else any");
    check(PlayerBios_Add(put("x", named(text_line + "9.3 01/01/99 X")), said) && said == "Added (region not given).", "a letter nobody knows is no fault");
    // the question at Play
    check(PlayerBios_Ask("SCEA", false, "auto", "1") && PlayerBios_Ask("SCEI", false, "", ""), "Play on a bought disc without a BIOS file asks");
    check(!PlayerBios_Ask("SCEA", true, "auto", "1"), "not when one is there");
    check(!PlayerBios_Ask("", false, "auto", "1"), "not for homebrew");
    check(!PlayerBios_Ask("SCEA", false, "never", "1") && !PlayerBios_Ask("SCEA", false, "auto", "0"), "not when it is turned off, or not to be asked again");
    PlayerKey_SetFolder({});
    return failed;
}

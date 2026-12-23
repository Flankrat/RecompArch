// SPDX-License-Identifier: GPL-3.0-or-later
// Runs a recompiled Wii U program without the rest of RecompArch: no window, no sound. For test programs
// (tools/tests/test_cafe_game.py links it with one's generated code) until the Wii U part is in the
// program itself.
// Usage: <program> <cafe_image.bin> [--parallel] [--seed=n] [--realtime] [--content=<folder>] [--save=<folder>] [--card=<folder>]
//                  [--leave-after=<ms of guest time>] [--pictures=<path, for the last picture of each screen>]
// Prints the game's own text, then "end: ..." and how the threads went ("decisions: <n> <hash>", the
// same for two runs that went the same way). The exit status is 0 when the game ended itself.
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "cafe/cafe_loader.h"
#include "cafe/cafe_screen.h"

extern "C" void (*g_cafeMissing)(PPCContext&, uint8_t*, uint32_t);

// -- what the shared code needs from the rest of the program --
[[noreturn]] void Fatal(const std::string& text)
{
    std::printf("fatal: %s\n", text.c_str());
    std::fflush(stdout);
    std::_Exit(3);
}
void Log_Write(int level, const std::string& text)
{
    if (level > 0) std::printf("%s%s\n", level > 2 ? "error: " : level > 1 ? "warning: " : "", text.c_str());
}
int main(int argc, char** argv)
{
    cafe::GameSetup setup;
    std::string pictures;
    setup.code = { g_cafeFunctions, g_cafeFunctionCount, g_cafeImportNames, g_cafeImports, g_cafeImportCount, &g_cafeMissing };
    setup.threads.realTime = false;
    for (int i = 1; i < argc; i++)
    {
        const std::string option = argv[i];
        if (option == "--parallel") setup.threads.sideBySide = true;
        else if (option == "--realtime") setup.threads.realTime = true;
        else if (option.starts_with("--seed=")) setup.threads.seed = std::strtoull(argv[i] + 7, nullptr, 0);
        else if (option.starts_with("--content=")) setup.content = option.substr(10);
        else if (option.starts_with("--save=")) setup.save = option.substr(7);
        else if (option.starts_with("--card=")) setup.card = option.substr(7);
        else if (option.starts_with("--leave-after=")) setup.leaveAfter = std::strtoull(argv[i] + 14, nullptr, 0);
        else if (option.starts_with("--pictures=")) pictures = option.substr(11);
        else setup.image = option;
    }
    setup.threads = cafe::SettingsFromEnvironment(setup.threads);
    const cafe::GameEnd end = cafe::RunGame(setup);
    if (end.how == cafe::GameEnd::Left) std::printf("end: the game left with %d\n", end.code);
    else if (end.how == cafe::GameEnd::Waits) std::printf("end: every thread waits for good\n");
    else std::printf("end: %s\n", end.text.c_str());
    for (int k = 0; k < 2 && !pictures.empty(); k++)
    {
        cafe::Picture picture;
        if (!cafe::TakePicture((cafe::Screen)k, picture)) continue;
        std::printf("%s: %u x %u, picture %llu\n", k ? "GamePad" : "television", picture.width, picture.height, (unsigned long long)picture.number);
        if (FILE* file = std::fopen((pictures + (k ? "-gamepad.ppm" : "-tv.ppm")).c_str(), "wb"))
        {
            std::fprintf(file, "P6 %u %u 255\n", picture.width, picture.height);
            for (size_t i = 0; i < picture.pixels.size(); i += 4) std::fwrite(&picture.pixels[i], 1, 3, file);
            std::fclose(file);
        }
    }
    std::printf("decisions: %llu %016llx\n", (unsigned long long)cafe::DecisionCount(), (unsigned long long)cafe::DecisionHash());
    return end.how == cafe::GameEnd::Left ? 0 : 1;
}

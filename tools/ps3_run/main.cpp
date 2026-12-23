// SPDX-License-Identifier: GPL-3.0-or-later
// ps3_run: runs a PlayStation 3 program without a window. For tests and for trying things out.
//   ps3_run PROGRAM.elf [--folder /dev_hdd0=FOLDER]...
//   ps3_run --game GAME-FOLDER [PROGRAM] [the same options]
// --game: a disc's folder (with PS3_GAME/PARAM.SFO; it becomes /dev_bdvd) or a game's folder from the console's disk
// (with PARAM.SFO; it becomes /dev_hdd0/game/<its name>); the program is then its USRDIR/EBOOT.BIN unless one is named.
// It must be readable as it is: a locked one is refused. A game's folder needs a name: the top of a drive has none.
// [--pads SCRIPT] [--sound FILE] [--pictures FOLDER] [--seed N] [--most-work N] [--until SECONDS] [--real-time] [--interpret] [-- ARGUMENTS]
// --until: stops the program at that time of its own clock, so that two runs of one that never ends can be compared.
// --pads: lines "milliseconds buttons left-x left-y right-x right-y [exit]" (buttons in hex, as lv2::Pad has them): the first
// controller from that moment on. --sound: what is played, as raw 32-bit floats, left and right. --pictures: every picture shown, as 0.ppm, 1.ppm and so on.
// What the program prints goes to stdout; a last line on stderr says how it ended, so that two runs can be compared:
//   ended exited code 0 hash 0123456789ABCDEF guest 0.123456 interpreted 0
// --code LIBRARY: the program's compiled code (tools/ps3/build_game.py); without it, it is interpreted.
// Built with PS3_TRANSLATED and a program's translated code (tools/ps3/ppu_translate.py), it uses that.
#include "../../runtime/platform/utf8_path.h"
#include "../../runtime/ps3/lv2/lv2.h"
#include "../../runtime/ps3/rsx/rsx.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

#ifdef PS3_TRANSLATED
extern const ps3::PpuFunctionEntry g_translated[];
extern const size_t g_translated_count;
#endif

// what runtime/platform/fiber.cpp calls when all is lost (in the hub: runtime/log.cpp)
[[noreturn]] void Fatal(const std::string& text)
{
    std::fprintf(stderr, "%s\n", text.c_str());
    std::abort();
}

int main(int argc, char** argv)
{
#ifdef _WIN32
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    using namespace ps3;
    lv2::Options o;
    std::string game, code;
    std::filesystem::path program; // (a path, not a text: on Windows a name may not fit the system's code page)
    bool interpret = false, rest = false;
    struct Moment
    {
        double at;
        lv2::Pad pad;
        bool exit;
    };
    static std::vector<Moment> pads;
    static std::FILE* sound = nullptr;
    for (int k = 1; k < argc; k++)
    {
        const std::string a = argv[k];
        if (rest) o.arguments.push_back(a);
        else if (a == "--") rest = true;
        else if (a == "--interpret") interpret = true;
        else if (a == "--real-time") o.real_time = true;
        else if (a == "--seed" && k + 1 < argc) o.seed = std::strtoull(argv[++k], nullptr, 10);
        else if (a == "--most-work" && k + 1 < argc) rsx::g_most_work = std::strtoull(argv[++k], nullptr, 10); // for the test that a drawing is ended
        else if (a == "--until" && k + 1 < argc) o.until = std::atof(argv[++k]);
        else if (a == "--sound" && k + 1 < argc)
        {
            sound = std::fopen(argv[++k], "wb");
            o.sound = [](const float* v, int frames) { if (sound) std::fwrite(v, 8, size_t(frames), sound); };
        }
        else if (a == "--pictures" && k + 1 < argc)
        {
            static std::string folder = argv[++k];
            static int number = 0;
            o.picture = [](const uint8_t* pixels, int width, int height, int pitch) {
                const std::string name = folder + "/" + std::to_string(number++) + ".ppm";
                std::FILE* const f = std::fopen(name.c_str(), "wb");
                if (!f) return;
                std::fprintf(f, "P6\n%d %d\n255\n", width, height);
                for (int y = 0; y < height; y++)
                    for (int x = 0; x < width; x++) std::fwrite(pixels + size_t(y) * size_t(pitch) + size_t(x) * 4 + 1, 1, 3, f);
                std::fclose(f);
            };
        }
        else if (a == "--pads" && k + 1 < argc)
        {
            std::ifstream script(argv[++k]);
            for (std::string line; std::getline(script, line);)
            {
                Moment m{};
                unsigned b = 0, v[4] = { 128, 128, 128, 128 };
                if (std::sscanf(line.c_str(), "%lf %x %u %u %u %u", &m.at, &b, v, v + 1, v + 2, v + 3) < 2) continue;
                m.pad.buttons = uint16_t(b);
                m.pad.left_x = uint8_t(v[0]), m.pad.left_y = uint8_t(v[1]), m.pad.right_x = uint8_t(v[2]), m.pad.right_y = uint8_t(v[3]);
                m.exit = line.find("exit") != std::string::npos;
                pads.push_back(m);
            }
            o.pad = [](int port, lv2::Pad& pad) {
                if (port != 0) return false;
                const double now = double(lv2::Now()) * 1000 / double(lv2::kUnitsPerSecond);
                for (Moment& m : pads)
                    if (m.at <= now)
                    {
                        pad = m.pad;
                        if (m.exit) m.exit = false, lv2::RequestExit();
                    }
                return true;
            };
            o.rumble = [](int port, bool small, uint8_t large) { std::fprintf(stderr, "rumble %d: %d %d\n", port, small, large); };
        }
        else if (a == "--folder" && k + 1 < argc)
        {
            const std::string f = argv[++k];
            const size_t at = f.find('=');
            if (at == std::string::npos) return std::fprintf(stderr, "--folder needs /console/folder=FOLDER\n"), 2;
            o.folders.emplace_back(f.substr(0, at), f.substr(at + 1));
        }
        else if (a == "--game" && k + 1 < argc) game = argv[++k];
        else if (a == "--code" && k + 1 < argc) code = argv[++k];
        else if (program.empty() && a[0] != '-') program = a;
        else return std::fprintf(stderr, "usage: ps3_run PROGRAM.elf [--folder /dev_hdd0=FOLDER]... [--pads SCRIPT] [--sound FILE] [--seed N] [--most-work N] [--real-time] [--interpret] [-- ARGUMENTS]\n"), 2;
    }
    std::string self = "/app_home/program.self"; // argv[0], as the program sees it
    if (!game.empty())
    {
        namespace fs = std::filesystem;
        fs::path g = fs::absolute(fs::path(game)).lexically_normal();
        if (g.filename().empty()) g = g.parent_path(); // "folder/"
        std::error_code e;
        if (fs::is_regular_file(g / "PS3_GAME" / "PARAM.SFO", e))
        {
            o.game_type = 1;
            o.folders.emplace_back("/dev_bdvd", g);
            o.folders.emplace_back("/app_home", g / "PS3_GAME" / "USRDIR");
            self = "/dev_bdvd/PS3_GAME/USRDIR/EBOOT.BIN";
            if (program.empty()) program = g / "PS3_GAME" / "USRDIR" / "EBOOT.BIN";
        }
        else if (fs::is_regular_file(g / "PARAM.SFO", e))
        {
            // without a name it would become /dev_hdd0/game itself, and its USRDIR a folder there that can be deleted
            if (g.filename().empty()) return std::fprintf(stderr, "%s is the top of a drive: a game's folder needs a name, as on the console\n", PathShown(g).c_str()), 2;
            o.game_type = 2;
            o.game_folder = PathShown(g.filename());
            o.folders.emplace_back("/dev_hdd0/game/" + o.game_folder, g);
            o.folders.emplace_back("/app_home", g / "USRDIR");
            self = "/dev_hdd0/game/" + o.game_folder + "/USRDIR/EBOOT.BIN";
            if (program.empty()) program = g / "USRDIR" / "EBOOT.BIN";
        }
        else return std::fprintf(stderr, "%s is no game's folder: neither PS3_GAME/PARAM.SFO nor PARAM.SFO is in it\n", game.c_str()), 2;
    }
    std::ifstream f(program, std::ios::binary);
    if (!f) return std::fprintf(stderr, "can't open %s\n", PathShown(program).c_str()), 2;
    const std::vector<uint8_t> file((std::istreambuf_iterator<char>(f)), {});
    o.arguments.insert(o.arguments.begin(), self);
    o.print = [](int, const char* text, size_t size) { std::fwrite(text, 1, size, stdout); };
    o.log = [](const std::string& text) { std::fprintf(stderr, "%s\n", text.c_str()); };
#ifdef PS3_TRANSLATED
    if (!interpret) AddPpuFunctions(g_translated, g_translated_count);
#else
    (void)interpret;
#endif
    if (std::string why; !code.empty() && !lv2::LoadCode(code, file, why)) return std::fprintf(stderr, "%s\n", why.c_str()), 2;
    const lv2::Outcome r = lv2::RunProgram(file, o);
    std::fflush(stdout);
    if (sound) std::fclose(sound);
    static const char* const kEnds[] = { "exited", "not-readable", "stuck", "fault" };
    if (!r.message.empty()) std::fprintf(stderr, "%s\n", r.message.c_str());
    std::fprintf(stderr, "ended %s code %d hash %016llX guest %.6f interpreted %llu\n", kEnds[int(r.end)], r.code, (unsigned long long)r.hash, r.guest_seconds,
                 (unsigned long long)g_ppu_interpreted.load());
    std::fflush(stderr);
    // (threads of the program may be in the middle of something; nothing of theirs is worth cleaning up)
    std::_Exit(r.end == lv2::End::Exited ? r.code & 255 : 100 + int(r.end));
}

// SPDX-License-Identifier: GPL-3.0-or-later
// ps3_run: runs a PlayStation 3 program without a window. For tests and for trying things out.
//   ps3_run PROGRAM.elf [--folder /dev_hdd0=FOLDER]...
//   ps3_run --game GAME-FOLDER [PROGRAM] [the same options]
// --game: a disc's folder (with PS3_GAME/PARAM.SFO; it becomes /dev_bdvd) or a game's folder from the console's disk
// (with PARAM.SFO; it becomes /dev_hdd0/game/<its name>); the program is then its USRDIR/EBOOT.BIN unless one is named.
// --behind /console/folder=FOLDER: what isn't in that console folder is looked for in here, and nothing in here is changed (lv2::Options::behind).
// It must be readable as it is: a locked one is refused. A game's folder needs a name: the top of a drive has none.
// [--pads SCRIPT] [--sound FILE] [--pictures FOLDER] [--seed N] [--most-work N] [--until SECONDS] [--real-time] [--interpret] [--card] [--card-each] [--card-check] [-- ARGUMENTS]
// --fail-write NAME: writing files whose name begins so "fails" at the end, as on a full disk (only what goes through SaveFile_Replace).
// --until: stops the program at that time of its own clock, so that two runs of one that never ends can be compared.
// --pads: lines "milliseconds buttons left-x left-y right-x right-y [exit]" (buttons in hex, as lv2::Pad has them): the first
// controller from that moment on. --sound: what is played, as raw 32-bit floats, left and right. --pictures: every picture shown, as 0.ppm, 1.ppm and so on.
// What the program prints goes to stdout; a last line on stderr says how it ended, so that two runs can be compared:
//   ended exited code 0 hash 0123456789ABCDEF guest 0.123456 interpreted 0
// --code LIBRARY: the program's compiled code (tools/ps3/build_game.py); without it, it is interpreted.
// Built with PS3_CARD (recomparch_ps3_card_run): --card draws triangles with the graphics card, --card-each too, but
// brings the pictures there and back for every single drawing, --card-check does that and draws with the processor as well, and says on stderr
// how far apart they are ("card-check 3 colour: ..." for each drawing, "card-check all: ..." at the end). What programs see is the processor's then.
// --card-fails N: the card "fails" at the Nth list it is given, for the test that the processor goes on.
// Built with PS3_TRANSLATED and a program's translated code (tools/ps3/ppu_translate.py), it uses that.
#include "../../runtime/platform/save_file.h"
#include "../../runtime/platform/utf8_path.h"
#include "../../runtime/ps3/lv2/lv2.h"
#include "../../runtime/ps3/rsx/rsx.h"

#ifdef PS3_CARD
#include "../../runtime/ps3/rsx/card/card.h"
#endif

#include <algorithm>
#include <cmath>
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

#ifdef PS3_CARD
namespace
{
uint64_t s_drawings = 0, s_by_processor = 0, s_looked_at = 0, s_off_by_one = 0, s_further = 0, s_depth_further = 0;
// Areas outside the target and numbers that are none: Vulkan doesn't say what comes of them, so what this PC's card makes of them proves nothing
void Proper(const ps3::rsx::CardDrawing& c)
{
    const auto numbers = [](auto... v) { return (std::isfinite(v) && ...); };
    if (!(c.area.left < c.area.right && c.area.right <= c.width && c.area.top < c.area.bottom && c.area.bottom <= c.height))
        std::fprintf(stderr, "card-check: an area no card may get: %u to %u, %u to %u of %u x %u\n", c.area.left, c.area.right, c.area.top, c.area.bottom, c.width, c.height);
    if (!numbers(c.point_size, c.near_, c.far_, c.stretch[0], c.stretch[1], c.stretch[2], c.move[0], c.move[1], c.move[2]) || (c.push && !numbers(c.push_slope, c.push_steps))
        || c.point_size < 1 || (c.clamp_depth && (c.near_ < 0 || c.far_ > 1)))
        std::fprintf(stderr, "card-check: numbers no card may get: points of %g, depths from %g to %g, pushed by %g and %g\n", c.point_size, c.near_, c.far_, c.push_slope, c.push_steps);
}
bool Card(ps3::rsx::CardDrawing& c)
{
    s_drawings++;
    Proper(c);
    const bool drawn = ps3::rsx::card::Draw(c);
    if (!drawn) s_by_processor++, std::fprintf(stderr, "card-check %llu: drawn by the processor only\n", (unsigned long long)s_drawings);
    return drawn;
}
// (those that can't stay on the card come to Card next)
bool CardKept(ps3::rsx::CardDrawing& c) { return Proper(c), ps3::rsx::card::Keep()->draw(c) && ++s_drawings; }
bool ClearKept(const ps3::rsx::CardDrawing& c, uint32_t colour, uint32_t depth, bool clear_depth, bool clear_stencil)
{
    return Proper(c), ps3::rsx::card::Keep()->clear(c, colour, depth, clear_depth, clear_stencil);
}
void Check(const ps3::rsx::CardDrawing& card, const ps3::rsx::CardDrawing& processor)
{
    const auto at = [&](size_t k) { return std::to_string(k % card.width) + " " + std::to_string(k / card.width); };
    for (int t = 0; t < card.colours; t++) // (the fourth byte of a target without alpha means nothing)
    {
        uint64_t one = 0, more = 0;
        int worst = 0;
        size_t where = 0;
        for (uint32_t y = card.area.top; y < card.area.bottom; y++)
            for (uint32_t x = card.area.left; x < card.area.right; x++)
            {
                const size_t k = size_t(y) * card.width + x;
                const uint32_t a = card.colour[t].pixels[k], b = processor.colour[t].pixels[k];
                int most = 0;
                static constexpr struct { int low; uint32_t part; } kSmall[4] = { { 11, 31 }, { 5, 63 }, { 0, 31 }, { 0, 0 } }, kParts[4] = { { 0, 255 }, { 8, 255 }, { 16, 255 }, { 24, 255 } };
                for (const auto& p : card.small ? kSmall : kParts)
                    if (p.low < 24 || !card.solid) most = std::max(most, std::abs(int(a >> p.low & p.part) - int(b >> p.low & p.part)));
                one += most == 1, more += most > 1;
                if (most > worst) worst = most, where = k;
            }
        s_looked_at += uint64_t(card.area.right - card.area.left) * (card.area.bottom - card.area.top), s_off_by_one += one, s_further += more;
        if (more)
            std::fprintf(stderr, "card-check %llu colour %d: %llu pixels off by one, %llu by more, the worst by %d at %s: %08X, the processor's %08X\n", (unsigned long long)s_drawings, t, (unsigned long long)one,
                         (unsigned long long)more, worst, at(where).c_str(), card.colour[t].pixels[where], processor.colour[t].pixels[where]);
    }
    // depth: corners are rounded to 1/256 of a pixel, each side in its own way, and on a steep triangle that moves the depth. A step of 16 bits is allowed; stencil has to be the same
    uint64_t off = 0;
    size_t where = 0;
    for (size_t k = 0; k < card.depth.size(); k++)
    {
        const uint32_t a = card.depth[k], b = processor.depth[k];
        const int64_t apart = card.deep ? int64_t(a >> 8) - int64_t(b >> 8) : int64_t(a) - int64_t(b);
        if (std::abs(apart) > (card.deep ? 256 : 1) || (card.deep && (a ^ b) & 255)) off++, where = k;
    }
    s_depth_further += off;
    if (off) std::fprintf(stderr, "card-check %llu depth: %llu pixels too far off, the last at %s: %08X, the processor's %08X\n", (unsigned long long)s_drawings, (unsigned long long)off, at(where).c_str(), card.depth[where], processor.depth[where]);
}
} // namespace
#endif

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
        else if (a == "--fail-write" && k + 1 < argc)
        {
            static std::string name = argv[++k];
            g_saveFileFailClose = [](const std::filesystem::path& file) { return PathToUtf8(file.filename()).rfind(name, 0) == 0; };
        }
#ifdef PS3_CARD
        else if (a == "--card-fails" && k + 1 < argc)
        {
            rsx::card::g_fail_after = std::atoi(argv[++k]);
            rsx::card::g_lost = [] { std::fprintf(stderr, "the card is given up\n"); };
        }
        else if (a == "--card" || a == "--card-each" || a == "--card-check")
        {
            std::string what;
            const bool there = rsx::card::Start(what);
            std::fprintf(stderr, "card: %s\n", what.c_str());
            if (!there) return 3;
            std::fprintf(stderr, "card-check: a small program may have %u numbers of its own\n", rsx::card::MostNumbers());
            rsx::g_card = Card;
            static rsx::CardKeep keep;
            keep = *rsx::card::Keep(), keep.draw = CardKept, keep.clear = ClearKept;
            if (a == "--card") rsx::g_keep = &keep;
            if (a == "--card-check") rsx::g_card_check = Check;
        }
#endif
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
        else if (a == "--behind" && k + 1 < argc)
        {
            const std::string f = argv[++k];
            const size_t at = f.find('=');
            if (at == std::string::npos) return std::fprintf(stderr, "--behind needs /console/folder=FOLDER\n"), 2;
            o.behind.emplace_back(f.substr(0, at), f.substr(at + 1));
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
            o.discs = { "/dev_bdvd" };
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
#ifdef PS3_CARD
    if (rsx::g_card)
        std::fprintf(stderr, "card-check all: %llu drawings, %llu of them by the processor only; %llu pixels, %llu off by one, %llu by more, %llu depths too far off\n", (unsigned long long)s_drawings, (unsigned long long)s_by_processor,
                     (unsigned long long)s_looked_at, (unsigned long long)s_off_by_one, (unsigned long long)s_further, (unsigned long long)s_depth_further);
#endif
    static const char* const kEnds[] = { "exited", "not-readable", "stuck", "fault" };
    if (!r.message.empty()) std::fprintf(stderr, "%s\n", r.message.c_str());
    std::fprintf(stderr, "ended %s code %d hash %016llX guest %.6f interpreted %llu\n", kEnds[int(r.end)], r.code, (unsigned long long)r.hash, r.guest_seconds,
                 (unsigned long long)g_ppu_interpreted.load());
    std::fflush(stderr);
    // (threads of the program may be in the middle of something; nothing of theirs is worth cleaning up)
    std::_Exit(r.end == lv2::End::Exited ? r.code & 255 : 100 + int(r.end));
}

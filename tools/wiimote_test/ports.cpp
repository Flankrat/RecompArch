// SPDX-License-Identifier: GPL-3.0-or-later
// Which player each real Wii Remote is, with the real wiimote_real.cpp on made-up remotes (a HID layer that answers
// its set-up): the first remote found is the first such player's, and then the player stays: nobody moves up when
// another remote goes, and one that comes back is the same player again.
#include "input/wiimote_real.cpp"

#include <deque>
#include <map>

struct HidDevice
{
    std::string path;
    std::mutex m;
    std::deque<std::vector<uint8_t>> answers;
};

namespace
{
std::mutex s_air;                       // guards the two below
std::vector<std::string> s_there;       // the remotes that are on, in the order the system lists them
std::map<std::string, int> s_leds;      // by path: the player its lights show (1 to 4)
std::atomic<int> s_types[4];            // PadType of each player
}   // namespace

uint8_t* g_base = nullptr;
Config g_config;
PadType Gamepad_Type(int c) { return (PadType)s_types[c & 3].load(); }
bool WPAD_PointerOn(int) { return false; }
BtScanResult Bt_ScanWiimotes(bool) { return {}; }
void Log_Write(int, const std::string&) {}
[[noreturn]] void Fatal(const std::string&) { std::abort(); }

std::vector<HidDeviceInfo> Hid_Enumerate(uint16_t, uint16_t)
{
    std::lock_guard g(s_air);
    std::vector<HidDeviceInfo> out;
    for (const std::string& p : s_there) out.push_back({ p, 0x057E, 0x0306, "made up" });
    return out;
}
HidDevice* Hid_Open(const std::string& path)
{
    auto* d = new HidDevice;
    d->path = path;
    return d;
}
void Hid_Close(HidDevice* d) { delete d; }
static bool There(const HidDevice* d)
{
    std::lock_guard g(s_air);
    return std::find(s_there.begin(), s_there.end(), d->path) != s_there.end();
}
bool Hid_Write(HidDevice* d, const uint8_t* data, size_t)
{
    if (!There(d)) return false;
    std::vector<uint8_t> a(22);
    if (data[0] == 0x11)                // its lights: one of the upper four bits
    {
        std::lock_guard g(s_air);
        s_leds[d->path] = std::countr_zero((unsigned)data[1] >> 4 | 16) + 1;
    }
    else if (data[0] == 0x15) a[0] = 0x20, a[6] = 200;                                                   // "how are you"
    else if (data[0] == 0x16) a[0] = 0x22, a[3] = 0x16;                                                  // written
    else if (data[0] == 0x17) a[0] = 0x21, a[3] = (uint8_t)((data[6] - 1) << 4), a[4] = data[4], a[5] = data[5];   // read: zeros
    if (a[0])
    {
        std::lock_guard g(d->m);
        d->answers.push_back(a);
    }
    return true;
}
int Hid_Read(HidDevice* d, uint8_t* data, size_t size, int timeoutMs)
{
    if (!There(d)) return -1;
    {
        std::lock_guard g(d->m);
        if (!d->answers.empty())
        {
            const size_t n = std::min(size, d->answers.front().size());
            memcpy(data, d->answers.front().data(), n);
            d->answers.pop_front();
            return (int)n;
        }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(timeoutMs < 5 ? timeoutMs : 5));
    return 0;
}

int PortsTest(void (*check)(bool, const char*))
{
    const auto air = [](std::vector<std::string> there) {
        std::lock_guard g(s_air);
        s_there = std::move(there);
        s_leds.clear();
    };
    // who is connected, a bit per player, once it is `want` (or not within ten seconds)
    const auto players = [](unsigned want) {
        unsigned now = 0;
        for (int i = 0; i < 1000; i++)
        {
            now = 0;
            for (int c = 0; c < 4; c++) now |= (unsigned)WiimoteReal_IsConnected(c) << c;
            if (now == want) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1500));   // (the manager looks once a second: does it stay so?)
        now = 0;
        for (int c = 0; c < 4; c++) now |= (unsigned)WiimoteReal_IsConnected(c) << c;
        return now == want;
    };
    const auto lights = [](const char* path) {
        std::lock_guard g(s_air);
        return s_leds.count(path) ? s_leds[path] : 0;
    };
    const auto types = [](PadType a, PadType b, PadType c, PadType d) { s_types[0] = (int)a, s_types[1] = (int)b, s_types[2] = (int)c, s_types[3] = (int)d; };
    constexpr PadType REAL = PadType::RealWiiRemote, NONE = PadType::None;

    types(REAL, REAL, REAL, NONE);
    air({ "a", "b", "c" });
    check(players(0b0111), "real remotes: three for players 1 to 3");
    check(lights("a") == 1 && lights("b") == 2 && lights("c") == 3, "real remotes: in the order they were found, and their lights say so");
    air({ "b", "c" });
    check(players(0b0110), "real remotes: player 1's goes, 2 and 3 stay who they are");
    check(lights("b") == 0 && lights("c") == 0, "real remotes: their lights don't change");
    air({ "c", "b", "a" });
    check(players(0b0111) && lights("a") == 1, "real remotes: player 1's comes back as player 1");
    air({});
    check(players(0), "real remotes: all are gone");
    air({ "b" });
    check(players(0b0010) && lights("b") == 2, "real remotes: player 2's comes back alone, as player 2");
    air({});
    check(players(0), "real remotes: all are gone again");
    types(NONE, REAL, NONE, REAL);
    air({ "d" });
    check(players(0b0010) && lights("d") == 2, "real remotes: only players 2 and 4 use one: the first is player 2's");
    types(NONE, NONE, NONE, REAL);
    check(players(0b1000) && lights("d") == 4, "real remotes: player 2 doesn't any more: it is player 4's now");

    // a game of its own: with the hub's numbers, and without
    types(REAL, REAL, NONE, NONE);
    air({});
    check(players(0), "real remotes: the hub begins");
    PadPorts_TakeOver("");
    air({ "a", "b" });
    check(players(0b0011), "real remotes: the hub has two");
    air({ "b" });
    check(players(0b0010), "real remotes: the hub has player 2's only");
    const std::string hub = PadPorts_HandOver();
    air({});
    check(players(0), "real remotes: the game begins");
    PadPorts_TakeOver(hub);
    air({ "b" });
    check(players(0b0010) && lights("b") == 2, "real remotes: it is player 2 in the game too, and nobody is player 1");
    air({});
    check(players(0), "real remotes: a game without the hub begins");
    PadPorts_TakeOver("");
    air({ "b" });
    check(players(0b0001) && lights("b") == 1, "real remotes: there one alone is player 1");

    // a new one isn't one of those that left, though it is the same model
    air({ "b", "a" });
    check(players(0b0011) && lights("a") == 2, "real remotes: a second one is player 2");
    air({});
    check(players(0), "real remotes: both are gone");
    air({ "new" });
    check(players(0b0001) && lights("new") == 1, "real remotes: another one is player 1, not the one who left last");

    // another remote is switched on while the game starts, and the system lists it first
    air({});
    check(players(0), "real remotes: the hub begins again");
    PadPorts_TakeOver("");
    air({ "b" });
    check(players(0b0001), "real remotes: the hub has one, player 1");
    const std::string one = PadPorts_HandOver();
    air({});
    check(players(0), "real remotes: its game begins");
    PadPorts::s_waitMs = 1000000000;        // (the test says when it has waited long enough)
    PadPorts_TakeOver(one);
    air({ "a", "b" });
    check(players(0b0011) && lights("b") == 1 && lights("a") == 2, "real remotes: the hub's stays player 1, the new one is player 2");
    air({});
    check(players(0), "real remotes: a game for one player begins");
    types(REAL, NONE, NONE, NONE);
    PadPorts_TakeOver(one);
    air({ "a", "b" });
    check(players(0b0001) && lights("b") == 1 && lights("a") == 0, "real remotes: with one player it is the hub's remote, not the new one");
    air({});
    check(players(0), "real remotes: such a game begins again");
    PadPorts_TakeOver(one);
    air({ "a" });
    check(players(0), "real remotes: only the new one answers yet: it waits");
    air({ "a", "b" });
    check(players(0b0001) && lights("b") == 1 && lights("a") == 0, "real remotes: the hub's comes a little later and is player 1 all the same");
    air({});
    check(players(0), "real remotes: a game begins, and the hub's remote went meanwhile");
    PadPorts_TakeOver(one);
    air({ "a" });
    check(players(0), "real remotes: the new one waits, as the other may still come");
    PadPorts::s_waitMs = 0;
    check(players(0b0001) && lights("a") == 1, "real remotes: then the new one is player 1");

    // the hub lets go of its remotes for its game, and has the game's numbers afterwards
    types(REAL, REAL, REAL, NONE);
    air({});
    check(players(0), "real remotes: the hub begins once more");
    PadPorts_TakeOver("");
    WiimoteReal_SetHubMode();
    air({ "a" });
    check(players(0b0001), "real remotes: the hub's first");
    air({ "a", "b" });
    check(players(0b0011), "real remotes: the hub's second");
    const std::string both = PadPorts_HandOver();
    WiimoteReal_HubRelease(true);
    check(PadPorts_HandOver() == both, "real remotes: those the hub lets go of are still there for the next game");
    PadPorts::s_waitMs = 1000000000;
    PadPorts game;                          // player 1's went while it played, and two others came
    game.Take(g_remotePorts.Text());
    game.Arrive("Wii Remote\n\na"), game.Arrive("Wii Remote\n\nb");
    game.Leave("Wii Remote\n\na");
    game.Arrive("Wii Remote\n\nd"), game.Arrive("Wii Remote\n\nc");
    g_remotePorts.Take(game.Text());
    air({ "c", "b", "d" });
    WiimoteReal_HubRelease(false);
    check(players(0b0111) && lights("d") == 1 && lights("b") == 2 && lights("c") == 3, "real remotes: the hub has its game's numbers");
    return 0;
}

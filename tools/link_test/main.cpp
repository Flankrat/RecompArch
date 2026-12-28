// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_link_test: what comes in over the network, with a made-up one: motion servers
// (runtime/input/dsu_client.cpp) that send broken, endless or no data, and the RetroAchievements account
// (runtime/achievements/account.cpp): its file, and its name kept out of the log.
// Usage: recomparch_link_test (no arguments). Exits non-zero if a check failed.
#include "achievements/achievements.h"
#include "input/dsu_client.h"
#include "platform/net.h"
#include "platform/platform.h"
#include "../test_harness/test_harness.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>
#include <functional>
#include <limits>
#include <mutex>
#include <thread>

namespace fs = std::filesystem;

static fs::path s_root;
fs::path Platform_UserDir() { return s_root; }

// ---- the made-up network: every server sends what lies in s_mail; s_broken: no socket works
struct UdpSocket { int nr; };
static std::mutex s_lock;
static std::deque<std::vector<uint8_t>> s_mail;
static std::vector<uint8_t> s_flood;   // sent by the first server without an end
static std::atomic<bool> s_broken{ false };
static std::atomic<int> s_asked{ 0 }, s_opened{ 0 };
UdpSocket* Udp_Open() { return s_broken ? nullptr : new UdpSocket{ s_opened++ }; }
void Udp_Close(UdpSocket* s) { delete s; }
bool Udp_SendTo(UdpSocket*, const std::string&, uint16_t, const void*, size_t) { return true; }
int Udp_Recv(UdpSocket* s, void* buf, size_t size, int timeoutMs, std::string*)
{
    s_asked++;
    if (!s) return -1;
    std::vector<uint8_t> m;
    {
        std::lock_guard g(s_lock);
        if (!s_mail.empty()) m = s_mail.front(), s_mail.pop_front();
        else if (s->nr == 0) m = s_flood;
    }
    if (m.empty())
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(timeoutMs));
        return 0;
    }
    const size_t n = std::min(size, m.size());
    std::memcpy(buf, m.data(), n);
    return (int)n;
}

static uint32_t Crc(const std::vector<uint8_t>& d, size_t n)
{
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++)
    {
        c ^= d[i];
        for (int k = 0; k < 8; k++) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
    }
    return c ^ 0xFFFFFFFFu;
}

// A controller's data (100 bytes); announced: the length its header gives, of which the CRC is made
static std::vector<uint8_t> PadData(uint8_t slot, uint8_t buttons, float accelY, float gyroX, uint16_t announced = 84)
{
    std::vector<uint8_t> d(100, 0);
    const uint16_t version = 1001;
    const uint32_t type = 0x100002;
    std::memcpy(&d[0], "DSUS", 4);
    std::memcpy(&d[4], &version, 2);
    std::memcpy(&d[6], &announced, 2);
    std::memcpy(&d[16], &type, 4);
    d[20] = slot, d[21] = 2, d[36] = buttons;
    std::memcpy(&d[80], &accelY, 4);
    std::memcpy(&d[88], &gyroX, 4);
    const uint32_t crc = Crc(d, std::min<size_t>(16 + announced, d.size()));
    std::memcpy(&d[8], &crc, 4);
    return d;
}

static bool Wait(const std::function<bool()>& done)   // (up to a minute: a busy computer)
{
    for (int i = 0; i < 6000 && !done(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    return done();
}

static bool Buttons(int slot, uint8_t want)
{
    DsuPad p;
    return DsuClient_Pad(slot, p) && p.buttons1 == want;
}

static void Motion()
{
    const auto send = [](std::vector<uint8_t> m) {
        std::lock_guard g(s_lock);
        s_mail.push_back(std::move(m));
    };
    std::printf("DSU: a controller's data\n");
    DsuClient_Configure(true, "192.168.7.31:26760");
    CHECK(Wait([] { return DsuClient_Slots() == 4; }));
    send(PadData(0, 1, 1.0f, 0.0f));
    CHECK(Wait([] { return Buttons(0, 1); }));

    std::printf("DSU: numbers that are none stay out of the motion\n");
    send(PadData(0, 2, std::numeric_limits<float>::quiet_NaN(), 0.0f));
    send(PadData(0, 3, 1.0f, std::numeric_limits<float>::infinity()));
    send(PadData(1, 9, 1.0f, 0.0f));   // (after them: once it is here, they were looked at)
    CHECK(Wait([] { return Buttons(1, 9); }));
    DsuPad p;
    CHECK(DsuClient_Pad(0, p) && p.buttons1 == 1 && std::isfinite(p.accel[1]) && std::isfinite(p.gyro[0]));

    std::printf("DSU: a message counts as long as it says it is, not what lies behind it\n");
    send(PadData(0, 4, 1.0f, 0.0f, 8));
    send(PadData(0, 5, 1.0f, 0.0f, 0));
    send(PadData(1, 10, 1.0f, 0.0f));
    CHECK(Wait([] { return Buttons(1, 10); }));
    CHECK(Buttons(0, 1));

    std::printf("DSU: a server that sends without a rest doesn't keep the others waiting, nor a change of the settings\n");
    {
        std::lock_guard g(s_lock);
        s_opened = 0;
        s_flood = PadData(0, 6, 1.0f, 0.0f);
    }
    DsuClient_Configure(true, "192.168.7.31:26760;192.168.7.32:26760");
    CHECK(Wait([] { return DsuClient_Slots() == 8 && Buttons(0, 6); }));
    DsuClient_Configure(true, "192.168.7.33:26760");
    CHECK(Wait([] { return DsuClient_Slots() == 4; }));
    {
        std::lock_guard g(s_lock);
        s_flood.clear();
    }

    std::printf("DSU: without a working socket the thread rests\n");
    s_broken = true;
    DsuClient_Configure(true, "192.168.7.34:26760");
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    s_asked = 0;
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    CHECK(s_asked <= 30);
    DsuClient_Configure(false, "");
    CHECK(Wait([] { return DsuClient_Slots() == 0; }));
    CHECK(LogContains("DSU: listening to 2 server(s)") && !LogContains("192.168.7"));
}

static void Account()
{
    std::printf("RetroAchievements: the account's file\n");
    const fs::path file = s_root / "retroachievements.ini";
    CHECK(Achievements_KeepLogin("Quimbert", "tok\nuser = Mallory"));
    RaAccount a = Achievements_Account();
    CHECK(a.enabled && a.user == "Quimbert" && a.token == "tok");
#ifndef _WIN32
    CHECK((fs::status(file).permissions() & (fs::perms::group_all | fs::perms::others_all)) == fs::perms::none);
#endif
    Achievements_SetEnabled(false);
    a = Achievements_Account();
    CHECK(!a.enabled && a.user == "Quimbert" && a.token == "tok");

    std::printf("RetroAchievements: a login while the setting is switched is kept\n");
    std::atomic<bool> end{ false };
    std::thread player([&] { for (bool on = false; !end; on = !on) Achievements_SetEnabled(on); });
    int lost = 0;
    for (int i = 0; i < 200; i++)
    {
        const std::string token = "token" + std::to_string(i);
        CHECK(Achievements_KeepLogin("Quimbert", token));
        std::this_thread::yield();
        lost += Achievements_Account().token != token;
    }
    end = true;
    player.join();
    CHECK(lost == 0);
    Achievements_Logout();
    CHECK(Achievements_Account().token.empty() && Achievements_Account().user == "Quimbert");
    int files = 0;
    for (auto& e : fs::directory_iterator(s_root)) files += e.is_regular_file();
    CHECK(files == 1);   // (nothing left beside it)

    std::printf("RetroAchievements: no name in the log\n");
    CHECK(Achievements_WithoutName("Attempting to log in Quimbert (with token)", nullptr) == "Attempting to log in <user> (with token)");
    CHECK(Achievements_WithoutName("Sir Quim logged in successfully", nullptr) == "<user> logged in successfully");
    CHECK(Achievements_WithoutName("Logging Sir Quim out", "Sir Quim") == "Logging <user> out");
    CHECK(Achievements_WithoutName("Quimbert (Sir Quim) has 3 points", "Sir Quim") == "<user> (<user>) has 3 points");
    CHECK(Achievements_WithoutName("Loading game 1234", "Sir Quim") == "Loading game 1234");
    CHECK(!LogContains("Quim"));
}

int main()
{
    s_root = FreshTestRoot("link_test");
    Motion();
    Account();
    return TestSummary();
}

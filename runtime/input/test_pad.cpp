// SPDX-License-Identifier: GPL-3.0-or-later
// Test pads (test_pad.h). Moved here from the pad bridge (runtime/external.cpp) when the bridge
// was retired (batch 8), with the same file format and behaviour.
#include "input/test_pad.h"
#include "log.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <vector>

namespace
{
// the new name, else the pad bridge's
const char* Env(const char* name, const char* oldName)
{
    const char* v = std::getenv(name);
    return v ? v : std::getenv(oldName);
}

// A line may go on with "<rx> <ry> <rt>" (the right stick and trigger; batch 9's Kinect tests
// reach and use items with them).
struct ScriptStep
{
    long long ms;
    unsigned buttons;
    int lx, ly, lt, rx, ry, rt;
    bool unplugged;   // ("<ms> -")
};

const std::chrono::steady_clock::time_point& Start()
{
    static const auto start = std::chrono::steady_clock::now();
    return start;
}

std::vector<ScriptStep> ReadScript(const char* path)
{
    std::vector<ScriptStep> v;
    if (FILE* f = std::fopen(path, "r"))
    {
        char line[256];
        while (std::fgets(line, sizeof(line), f))
        {
            ScriptStep st{};
            if (line[0] == '#') continue;
            char dash = 0;
            st.unplugged = std::sscanf(line, "%lld %c", &st.ms, &dash) == 2 && dash == '-';
            if (st.unplugged || std::sscanf(line, "%lld %x %d %d %d %d %d %d", &st.ms, &st.buttons, &st.lx, &st.ly, &st.lt, &st.rx, &st.ry,
                                            &st.rt) >= 2)
                v.push_back(st);
        }
        std::fclose(f);
    }
    LOG_INFO("test pad script {}: {} steps", path, v.size());
    return v;
}

// RECOMP_TEST_PAD_SCRIPT drives port 1; RECOMP_TEST_PAD_SCRIPT2 (if set) drives port 2 the same
// way, a second player (batch 9: two Kinect players); otherwise the other ports are empty.
bool ScriptPad(int port, XboxPadState& s)
{
    static const char* path = Env("RECOMP_TEST_PAD_SCRIPT", "RECOMP_BRIDGE_SCRIPT");
    if (!path) return false;
    static const char* path2 = Env("RECOMP_TEST_PAD_SCRIPT2", "RECOMP_BRIDGE_SCRIPT2");
    static std::vector<ScriptStep> steps = ReadScript(path);
    static std::vector<ScriptStep> steps2 = path2 ? ReadScript(path2) : std::vector<ScriptStep>{};
    s = XboxPadState{};
    if (port != 0 && !(port == 1 && path2)) return true;
    const long long now =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - Start()).count();
    s.connected = true;
    for (const ScriptStep& st : port == 0 ? steps : steps2)
    {
        if (st.ms > now) break;
        s.connected = !st.unplugged;
        s.buttons = (uint16_t)st.buttons;
        s.lx = (int16_t)st.lx;
        s.ly = (int16_t)st.ly;
        s.lt = (uint8_t)st.lt;
        s.rx = (int16_t)st.rx;
        s.ry = (int16_t)st.ry;
        s.rt = (uint8_t)st.rt;
    }
    return true;
}
// RECOMP_TEST_PAD_LIVE=<file>: ports 1 and 2 follow lines ADDED to the file while the game runs
// ("<port 1|2> <hold ms> <buttons hex> [<lx> <ly> <lt> <rx> <ry> <rt>]"): each port plays its own
// lines one after another, each held that long, and lets go when it has none left. For a test
// that looks at the game's picture before it decides the next press. Port 2 is connected from its
// first line on.
bool LivePad(int port, XboxPadState& s)
{
    static const char* path = std::getenv("RECOMP_TEST_PAD_LIVE");
    if (!path) return false;
    using clock = std::chrono::steady_clock;
    struct Port
    {
        std::deque<ScriptStep> waiting;   // (ms: how long it is held)
        ScriptStep now{};
        clock::time_point until{};
        bool connected = false;
    };
    static std::mutex lock;
    static Port ports[2];
    static long readTo = 0;
    static clock::time_point nextLook{};
    s = XboxPadState{};
    if (port < 0 || port > 1) return true;
    std::lock_guard guard(lock);
    const auto now = clock::now();
    if (now >= nextLook)
    {
        nextLook = now + std::chrono::milliseconds(100);
        if (FILE* f = std::fopen(path, "rb"))
        {
            std::fseek(f, readTo, SEEK_SET);
            char line[256];
            while (std::fgets(line, sizeof(line), f))
            {
                if (!std::strchr(line, '\n')) break;   // (still being written)
                readTo = std::ftell(f);
                int to = 0;
                ScriptStep st{};
                if (line[0] == '#' || std::sscanf(line, "%d %lld %x %d %d %d %d %d %d", &to, &st.ms, &st.buttons, &st.lx, &st.ly,
                                                  &st.lt, &st.rx, &st.ry, &st.rt) < 3 || to < 1 || to > 2)
                    continue;
                ports[to - 1].waiting.push_back(st);
                ports[to - 1].connected = true;
            }
            std::fclose(f);
        }
    }
    Port& p = ports[port];
    if (now >= p.until)
    {
        p.now = ScriptStep{};
        if (!p.waiting.empty())
        {
            p.now = p.waiting.front();
            p.waiting.pop_front();
            p.until = now + std::chrono::milliseconds(p.now.ms);
        }
    }
    s.connected = port == 0 || p.connected;
    s.buttons = (uint16_t)p.now.buttons;
    s.lx = (int16_t)p.now.lx, s.ly = (int16_t)p.now.ly, s.lt = (uint8_t)p.now.lt;
    s.rx = (int16_t)p.now.rx, s.ry = (int16_t)p.now.ry, s.rt = (uint8_t)p.now.rt;
    return true;
}
}  // namespace

bool TestPad_Fixed() { return Env("RECOMP_TEST_PAD", "RECOMP_BRIDGE_TEST") != nullptr; }

void TestPad_Start() { (void)Start(); }

bool TestPad_Read(int port, XboxPadState& s)
{
    if (LivePad(port, s)) return true;
    if (ScriptPad(port, s)) return true;
    const char* t = Env("RECOMP_TEST_PAD", "RECOMP_BRIDGE_TEST");
    if (!t) return false;
    s = XboxPadState{};
    if (port == 0)
    {
        unsigned buttons = 0;
        int lx = 0, ly = 0, lt = 0;
        std::sscanf(t, "%x:%d:%d:%d", &buttons, &lx, &ly, &lt);
        s.connected = true;
        s.buttons = (uint16_t)buttons;
        s.lx = (int16_t)lx;
        s.ly = (int16_t)ly;
        s.lt = (uint8_t)lt;
    }
    return true;
}

bool TestPointer_Scripted()
{
    static const char* path = std::getenv("RECOMP_TEST_POINTER_SCRIPT");
    return path && *path;
}

bool TestPointer_Read(float& x, float& y, uint32_t& buttons)
{
    struct Step
    {
        long long ms;
        bool there;
        float x, y;
        unsigned buttons;
    };
    static const std::vector<Step> steps = [] {
        std::vector<Step> v;
        const char* path = std::getenv("RECOMP_TEST_POINTER_SCRIPT");
        if (FILE* f = std::fopen(path, "r"))
        {
            char line[256];
            while (std::fgets(line, sizeof(line), f))
            {
                Step s{};
                if (line[0] == '#') continue;
                const int n = std::sscanf(line, "%lld %f %f %u", &s.ms, &s.x, &s.y, &s.buttons);
                s.there = n == 4;
                if (s.there || (n == 1 && std::strchr(line, '-'))) v.push_back(s);
            }
            std::fclose(f);
        }
        LOG_INFO("test pointer script {}: {} steps", path, v.size());
        return v;
    }();
    const long long now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - Start()).count();
    const Step* at = nullptr;
    for (const Step& s : steps)
        if (s.ms <= now) at = &s;
    if (!at || !at->there) return false;
    x = at->x, y = at->y, buttons = at->buttons;
    return true;
}

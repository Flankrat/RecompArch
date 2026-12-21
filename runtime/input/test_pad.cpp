// SPDX-License-Identifier: GPL-3.0-or-later
// Test pads (test_pad.h). Moved here from the pad bridge (runtime/external.cpp) when the bridge
// was retired (batch 8), with the same file format and behaviour.
#include "input/test_pad.h"
#include "log.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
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
            if (std::sscanf(line, "%lld %x %d %d %d %d %d %d", &st.ms, &st.buttons, &st.lx, &st.ly, &st.lt, &st.rx, &st.ry,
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
}  // namespace

bool TestPad_Fixed() { return Env("RECOMP_TEST_PAD", "RECOMP_BRIDGE_TEST") != nullptr; }

void TestPad_Start() { (void)Start(); }

bool TestPad_Read(int port, XboxPadState& s)
{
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

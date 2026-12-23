// SPDX-License-Identifier: GPL-3.0-or-later
// Controller mappings: keeping, loading, saving and reading them (mapping.h).
#include "mapping.h"
#include "devices.h"
#include "gamepad.h"
#include "../log.h"
#include "../platform/platform.h"
#include "../platform/utf8_path.h"
#include "../config.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <mutex>

namespace fs = std::filesystem;

namespace
{
std::recursive_mutex s_mutex;
// every kind's four ports, loaded the first time they are asked for
struct Ports { std::array<Mapping, 4> port; std::array<bool, 4> loaded{}; };
std::map<std::string, Ports> s_ports;
// profiles a game uses (Mapping_InUse), by "<kind>/<name>/<port>", loaded once each
std::map<std::string, Mapping> s_inUse;

fs::path PortFile(const ControllerKind& k, int port) { return Platform_UserDir() / "controllers" / std::format("{}{}.ini", k.id, port + 1); }
fs::path ProfileDir(const ControllerKind& k) { return Platform_UserDir() / "profiles" / k.id; }

// The text without blanks around it (and without a line's trailing carriage return)
std::string Trim(std::string s)
{
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.pop_back();
    size_t first = 0;
    while (first < s.size() && (s[first] == ' ' || s[first] == '\t')) first++;
    return s.substr(first);
}

// "A | Keyboard:SPACE" <-> the list of alternatives
std::vector<std::string> SplitBinds(const std::string& v)
{
    std::vector<std::string> out;
    size_t start = 0;
    while (start <= v.size())
    {
        size_t bar = v.find('|', start);
        std::string one = Trim(v.substr(start, bar == std::string::npos ? std::string::npos : bar - start));
        if (!one.empty()) out.push_back(one);
        if (bar == std::string::npos) break;
        start = bar + 1;
    }
    return out;
}

std::string JoinBinds(const std::vector<std::string>& b)
{
    std::string s;
    for (const std::string& one : b) s += (s.empty() ? "" : " | ") + one;
    return s;
}

std::string Text(const ControllerKind& k, const Mapping& m, const std::string& title)
{
    std::string s = std::format("; {} (Options > Controllers). Each control: inputs of the device below\n"
                                "; (or Device:Input of another one: Pad 1-4, Keyboard), alternatives separated by |,\n"
                                "; inputs held together joined with &.\n",
                                title);
    s += std::format("custom = {}\ndevice = {}\n", m.custom ? "true" : "false", m.device);
    for (const MapSetting& st : k.settings) s += std::format("{} = {}\n", st.key, Mapping_Setting(k, m, st.key));
    for (size_t i = 0; i < k.controls.size(); i++) s += std::format("{} = {}\n", k.controls[i].key, JoinBinds(m.bind[i]));
    for (const auto& [c, mode] : m.press)
        if (c >= 0 && c < (int)k.controls.size() && mode != PressMode::Normal)
            s += std::format("{}.press = {}\n", k.controls[c].key, mode == PressMode::Repeat ? "repeat" : "keep");
    return s;
}

// Reads a mapping file's "key = value" lines into m (false: the file can't be opened)
bool Parse(const ControllerKind& k, const fs::path& file, Mapping& m)
{
    std::ifstream in(file);
    if (!in) return false;
    std::string line;
    while (std::getline(in, line))
    {
        line = Trim(line);
        if (line.empty() || line[0] == ';') continue;
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = Trim(line.substr(0, eq));
        std::string value = Trim(line.substr(eq + 1));
        if (key == "custom") { m.custom = value == "true" || value == "1"; continue; }
        if (key == "device") { m.device = value; continue; }
        // a number setting (kept inside its range), else the controls with this key
        bool isSetting = false;
        for (const MapSetting& st : k.settings)
        {
            if (key != st.key) continue;
            m.setting[st.key] = std::clamp(atoi(value.c_str()), st.min, st.max);
            isSetting = true;
        }
        if (isSetting) continue;
        for (size_t i = 0; i < k.controls.size(); i++)
            if (key == std::string(k.controls[i].key) + ".press")
            {
                if (value == "repeat") m.press[(int)i] = PressMode::Repeat;
                else if (value == "keep") m.press[(int)i] = PressMode::Keep;
                else m.press.erase((int)i);
            }
            else if (key == k.controls[i].key)
            {
                if (m.bind.size() <= i) m.bind.resize(k.controls.size());
                m.bind[i] = SplitBinds(value);
            }
    }
    return true;
}

// Saves text as a file: written to "<file>.tmp" first, then renamed over the file, so a crash
// halfway never leaves a cut-off mapping
bool Write(const fs::path& file, const std::string& text)
{
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    fs::path tmp = file;
    tmp += ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        out.write(text.data(), (std::streamsize)text.size());
        if (!out) return false;
    }
    fs::rename(tmp, file, ec);
    if (ec)
    {
        LOG_WARN("controllers: could not save {}: {}", PathToUtf8(file), ec.message());
        return false;
    }
    return true;
}

// a profile's file name: the name with characters a file name can't have left out
fs::path ProfileFile(const ControllerKind& k, const std::string& name)
{
    std::string safe;
    for (char c : name)
        if (!strchr("\\/:*?\"<>|", c)) safe += c;
    return ProfileDir(k) / (Trim(safe) + ".ini");
}

// One input of a binding: "Input" on the mapping's device, or "Device:Input"
float InputValue(const Mapping& m, const std::string& one)
{
    size_t colon = one.find(':');
    if (colon == std::string::npos) return Devices_Read(m.device, one);
    return Devices_Read(Trim(one.substr(0, colon)), Trim(one.substr(colon + 1)));
}
}   // namespace

Mapping Mapping_Default(const ControllerKind& k, int port, const std::string& device)
{
    Mapping m;
    m.device = !device.empty() ? device : k.defaultDevice ? std::string(k.defaultDevice) : std::format("Pad {}", port + 1);
    m.bind.assign(k.controls.size(), {});
    for (const MapSetting& st : k.settings) m.setting[st.key] = st.def;
    if (k.defaults) k.defaults(m, port);
    return m;
}

Mapping& Mapping_Port(const ControllerKind& k, int port)
{
    port &= 3;
    std::lock_guard lk(s_mutex);
    Ports& ps = s_ports[k.id];
    if (!ps.loaded[port])
    {
        ps.loaded[port] = true;
        Mapping m = Mapping_Default(k, port);
        Parse(k, PortFile(k, port), m);
        if (m.device.empty()) m.device = k.defaultDevice ? k.defaultDevice : std::format("Pad {}", port + 1);   // (a file without a device line)
        LOG_INFO("controllers: {} {} {}", k.title, port + 1, m.custom ? "has its own mapping" : "uses the built-in controls");
        ps.port[port] = m;
    }
    return ps.port[port];
}

namespace
{
std::string* GameProfileSetting(const ControllerKind& k, int port)
{
    if (!strcmp(k.id, "GCPad")) return &g_config.padProfile[port & 3];
    if (!strcmp(k.id, "Wiimote") || !strcmp(k.id, "Classic")) return &g_config.wiimoteProfile[port & 3];
    if (!strcmp(k.id, "XboxPad")) return &g_config.xboxProfile[port & 3];
    return nullptr;
}
}   // namespace

std::string Mapping_GameProfile(const ControllerKind& k, int port)
{
    std::lock_guard lk(s_mutex);
    const std::string* s = GameProfileSetting(k, port);
    return s ? *s : std::string();
}

void Mapping_SetGameProfile(const ControllerKind& k, int port, const std::string& name)
{
    std::lock_guard lk(s_mutex);
    if (std::string* s = GameProfileSetting(k, port)) *s = name;
}

Mapping Mapping_InUse(const ControllerKind& k, int port)
{
    port &= 3;
    std::lock_guard lk(s_mutex);
    const std::string* name = GameProfileSetting(k, port);
    if (!name || name->empty()) return Mapping_Port(k, port);
    std::string key = std::format("{}/{}/{}", k.id, *name, port);
    auto it = s_inUse.find(key);
    if (it == s_inUse.end())
    {
        Mapping m = Mapping_Default(k, port);
        if (Parse(k, ProfileFile(k, *name), m))
        {
            m.custom = true;
            if (m.device.empty()) m.device = std::format("Pad {}", port + 1);
            LOG_INFO("controllers: {} {} uses the profile \"{}\"", k.title, port + 1, *name);
        }
        else
        {
            // no such profile (a Wii Remote profile saved before Classic Controllers had one,
            // or a deleted one): the port's own mapping
            m = Mapping_Port(k, port);
            if (strcmp(k.id, "Classic")) LOG_WARN("controllers: no {} profile \"{}\"; {} {} uses its own mapping", k.title, *name, k.title, port + 1);
        }
        it = s_inUse.emplace(key, m).first;
    }
    return it->second;
}

namespace
{
void (*s_savedHook)() = nullptr;
}

void Mapping_SetSavedHook(void (*hook)()) { s_savedHook = hook; }

bool Mapping_Save(const ControllerKind& k, int port)
{
    port &= 3;
    bool ok;
    {
        std::lock_guard lk(s_mutex);
        Mapping& m = Mapping_Port(k, port);
        ok = Write(PortFile(k, port), Text(k, m, std::format("{} {} mapping", k.title, port + 1)));
    }
    if (s_savedHook) s_savedHook();
    return ok;
}

void Mapping_ReloadAll()
{
    std::lock_guard lk(s_mutex);
    for (auto& [id, ps] : s_ports) ps.loaded = {};   // (read again from their files when next asked for)
    s_inUse.clear();
    LOG_INFO("controllers: mappings reloaded");
}

std::vector<std::string> Mapping_Profiles(const ControllerKind& k)
{
    std::vector<std::string> out;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(ProfileDir(k), ec))
        if (e.path().extension() == ".ini") out.push_back(e.path().stem().string());
    std::sort(out.begin(), out.end());
    return out;
}

bool Mapping_SaveProfile(const ControllerKind& k, int port, const std::string& name)
{
    if (Trim(name).empty()) return false;
    {
        std::lock_guard lk(s_mutex);
        s_inUse.clear();   // (a game using this profile reads the new one)
    }
    return Write(ProfileFile(k, name), Text(k, Mapping_Port(k, port), std::format("{} profile \"{}\"", k.title, name)));
}

bool Mapping_LoadProfile(const ControllerKind& k, int port, const std::string& name)
{
    Mapping m = Mapping_Default(k, port);
    if (!Parse(k, ProfileFile(k, name), m)) return false;
    m.custom = true;   // (loading a profile into a port is mapping that port)
    Mapping_Port(k, port) = m;
    return Mapping_Save(k, port);
}

int Mapping_Control(const ControllerKind& k, const char* key)
{
    for (size_t i = 0; i < k.controls.size(); i++)
        if (!strcmp(k.controls[i].key, key)) return (int)i;
    return -1;
}

float Mapping_Value(const Mapping& m, int control)
{
    if (control < 0 || control >= (int)m.bind.size()) return 0.0f;
    // the strongest alternative; a combination ("LB & A") counts as its weakest input
    float v = 0.0f;
    for (const std::string& alt : m.bind[control])
    {
        float combo = 1.0f;
        size_t start = 0;
        while (true)
        {
            size_t amp = alt.find('&', start);
            combo = std::min(combo, InputValue(m, Trim(alt.substr(start, amp == std::string::npos ? std::string::npos : amp - start))));
            if (amp == std::string::npos) break;
            start = amp + 1;
        }
        v = std::max(v, combo);
    }
    auto mode = m.press.find(control);
    if (mode == m.press.end()) return v;
    // (one of its alternatives can be read: all inputs of a combination, each on its own device)
    bool reachable = false;
    for (const std::string& alt : m.bind[control])
    {
        bool all = true;
        for (size_t start = 0; start != std::string::npos;)
        {
            const size_t amp = alt.find('&', start);
            const std::string one = Trim(alt.substr(start, amp == std::string::npos ? std::string::npos : amp - start));
            const size_t colon = one.find(':');
            all &= Devices_Reachable(colon == std::string::npos ? m.device : Trim(one.substr(0, colon)));
            start = amp == std::string::npos ? amp : amp + 1;
        }
        reachable |= all;
    }
    const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    std::lock_guard lk(s_mutex);
    return PressMode_Apply(mode->second, (*m.pressed)[control], v, now, reachable);
}

float Mapping_Value(const ControllerKind& k, const Mapping& m, const char* key) { return Mapping_Value(m, Mapping_Control(k, key)); }

int Mapping_Setting(const ControllerKind& k, const Mapping& m, const char* key)
{
    auto it = m.setting.find(key);
    if (it != m.setting.end()) return it->second;
    for (const MapSetting& st : k.settings)
        if (!strcmp(st.key, key)) return st.def;
    return 0;
}

void Mapping_Stick(const ControllerKind& k, const Mapping& m, const char* group, int deadZone, float& x, float& y)
{
    auto dir = [&](const char* name) {
        for (size_t i = 0; i < k.controls.size(); i++)
            if (!strcmp(k.controls[i].group, group) && !strcmp(k.controls[i].name, name)) return Mapping_Value(m, (int)i);
        return 0.0f;
    };
    x = dir("Right") - dir("Left");
    y = dir("Up") + dir("Forward") - dir("Down") - dir("Backward");   // (Tilt: Forward / Backward)
    float mag = std::sqrt(x * x + y * y);
    float dz = deadZone / 100.0f;
    if (mag <= dz || mag == 0.0f)
    {
        x = y = 0.0f;
        return;
    }
    float scale = std::min(1.0f, (mag - dz) / (1.0f - dz)) / mag;
    x *= scale;
    y *= scale;
}

bool Mapping_InputActive() { return !Gamepad_Scripted(); }

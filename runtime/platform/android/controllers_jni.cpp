// SPDX-License-Identifier: GPL-3.0-or-later
// The app's Controllers screen (ControllersActivity, the app's main process): the same
// controller mappings as the desktop hub's Options > Controllers (input/mapping.h): the
// GameCube controllers, the Wii Remotes with their Classic Controllers, and the hotkeys, each
// port's device, bindings (pressed to bind, as Dolphin's), settings and profiles. Mappings are
// files in the app's folder (controllers/, profiles/), read by the game when it starts and
// again when the game menu's Controllers closes (hub_link.h reload-controllers).
#include "android.h"
#include "../../input/classic_mapping.h"
#include "../../input/devices.h"
#include "../../input/gba_mapping.h"
#include "../../input/gc_mapping.h"
#include "../../input/hotkeys.h"
#include "../../input/mapping.h"
#include "../../input/wii_mapping.h"

#include <jni.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <format>
#include <string>
#include <vector>

namespace
{
std::string Str(JNIEnv* env, jstring s)
{
    if (!s) return {};
    const char* c = env->GetStringUTFChars(s, nullptr);
    std::string out = c ? c : "";
    if (c) env->ReleaseStringUTFChars(s, c);
    return out;
}

jobjectArray Strings(JNIEnv* env, const std::vector<std::string>& rows)
{
    jobjectArray out = env->NewObjectArray((jsize)rows.size(), env->FindClass("java/lang/String"), nullptr);
    for (jsize i = 0; i < (jsize)rows.size(); i++)
    {
        jstring s = Android_NewString(env, rows[i].c_str());
        env->SetObjectArrayElement(out, i, s);
        env->DeleteLocalRef(s);
    }
    return out;
}

// the kinds the screen offers, by their file id
const ControllerKind* Kind(const std::string& id)
{
    for (const ControllerKind* k : { &GcPad_Kind(), &Wiimote_Kind(), &Classic_Kind(), &GbaPad_Kind(), &Hotkeys_Kind() })
        if (id == k->id) return k;
    return nullptr;
}

// (tabs and line breaks would split the rows)
std::string Clean(std::string s)
{
    for (char& c : s)
        if (c == '\t' || c == '\n') c = ' ';
    return s;
}

// press-to-bind (Devices_DetectStart / Poll): the binding being detected and when it gives up
int s_detectControl = -1;
bool s_detectAdd = false;
std::chrono::steady_clock::time_point s_detectUntil;
}   // namespace

#define NATIVE(ret, name) extern "C" JNIEXPORT ret JNICALL Java_io_github_flankrat_recomparch_NativeLibrary_##name

// The kinds: "<id>\t<title>\t<ports>"
NATIVE(jobjectArray, mapKinds)(JNIEnv* env, jclass)
{
    std::vector<std::string> rows;
    for (const ControllerKind* k : { &GcPad_Kind(), &Wiimote_Kind(), &Classic_Kind(), &GbaPad_Kind(), &Hotkeys_Kind() })
        rows.push_back(std::format("{}\t{}\t{}", k->id, k->title, k->ports));
    return Strings(env, rows);
}

// One port's mapping, a row each:
//   "port\t<1 if used (custom or always)>\t<device>\t<device as shown>\t<1 if always used>"
//   "control\t<index>\t<group>\t<name>\t<alternatives, \n-free, ' | ' between>"
//   "setting\t<key>\t<group>\t<label>\t<value>\t<min>\t<max>\t<format>\t<choices, '|' between>"
//   "column\t<groups, '|' between>"
NATIVE(jobjectArray, mapGet)(JNIEnv* env, jclass, jstring kind, jint port)
{
    const ControllerKind* k = Kind(Str(env, kind));
    if (!k) return Strings(env, {});
    Devices_Update();
    Mapping& m = Mapping_Port(*k, port);
    std::vector<std::string> rows;
    rows.push_back(std::format("port\t{}\t{}\t{}\t{}", m.custom || k->alwaysUsed ? 1 : 0, Clean(m.device),
                               Clean(Devices_Describe(m.device)), k->alwaysUsed ? 1 : 0));
    for (size_t i = 0; i < k->controls.size(); i++)
    {
        std::string alts;
        if (i < m.bind.size())
            for (const std::string& a : m.bind[i]) alts += (alts.empty() ? "" : " | ") + a;
        rows.push_back(std::format("control\t{}\t{}\t{}\t{}", i, k->controls[i].group, k->controls[i].name, Clean(alts)));
    }
    for (const MapSetting& s : k->settings)
    {
        std::string choices;
        if (s.choices)
            for (const char* c = s.choices; *c; c += strlen(c) + 1) choices += (choices.empty() ? "" : "|") + std::string(c);
        rows.push_back(std::format("setting\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}", s.key, s.group, s.label, Mapping_Setting(*k, m, s.key),
                                   s.min, s.max, s.format ? s.format : "", choices));
    }
    for (const auto& col : k->columns)
    {
        std::string groups;
        for (const char* g : col) groups += (groups.empty() ? "" : "|") + std::string(g);
        rows.push_back("column\t" + groups);
    }
    return Strings(env, rows);
}

// A control's binding as typed ("A", "LB & A", "Phone:Accel Up"; alternatives with '|'
// between; empty: none), saved at once
NATIVE(void, mapSetBind)(JNIEnv* env, jclass, jstring kind, jint port, jint control, jstring text)
{
    const ControllerKind* k = Kind(Str(env, kind));
    if (!k) return;
    Mapping& m = Mapping_Port(*k, port);
    if (control < 0 || control >= (int)m.bind.size()) return;
    std::vector<std::string> alts;
    std::string t = Str(env, text);
    size_t start = 0;
    while (start <= t.size())
    {
        size_t bar = t.find('|', start);
        std::string a = t.substr(start, bar == std::string::npos ? std::string::npos : bar - start);
        a.erase(0, a.find_first_not_of(' '));
        a.erase(a.find_last_not_of(' ') + 1);
        if (!a.empty()) alts.push_back(a);
        if (bar == std::string::npos) break;
        start = bar + 1;
    }
    m.bind[control] = alts;
    if (!alts.empty()) m.custom = true;
    Mapping_Save(*k, port);
}

// "Use this mapping" (off: the built-in controls)
NATIVE(void, mapSetUsed)(JNIEnv* env, jclass, jstring kind, jint port, jboolean used)
{
    const ControllerKind* k = Kind(Str(env, kind));
    if (!k) return;
    Mapping_Port(*k, port).custom = used;
    Mapping_Save(*k, port);
}

NATIVE(void, mapSetDevice)(JNIEnv* env, jclass, jstring kind, jint port, jstring device)
{
    const ControllerKind* k = Kind(Str(env, kind));
    if (!k) return;
    Mapping_Port(*k, port).device = Str(env, device);
    Mapping_Save(*k, port);
}

NATIVE(void, mapSetSetting)(JNIEnv* env, jclass, jstring kind, jint port, jstring key, jint value)
{
    const ControllerKind* k = Kind(Str(env, kind));
    if (!k) return;
    Mapping_Port(*k, port).setting[Str(env, key)] = value;
    Mapping_Save(*k, port);
}

// Default: the device's default layout (the drop-down choices, the Extension, stay), as the
// desktop's button
NATIVE(void, mapDefault)(JNIEnv* env, jclass, jstring kind, jint port)
{
    const ControllerKind* k = Kind(Str(env, kind));
    if (!k) return;
    Mapping& m = Mapping_Port(*k, port);
    Mapping d = Mapping_Default(*k, port, m.device);
    d.custom = m.custom;
    for (const MapSetting& st : k->settings)
        if (st.choices) d.setting[st.key] = Mapping_Setting(*k, m, st.key);
    m = d;
    Mapping_Save(*k, port);
}

NATIVE(void, mapClear)(JNIEnv* env, jclass, jstring kind, jint port)
{
    const ControllerKind* k = Kind(Str(env, kind));
    if (!k) return;
    Mapping& m = Mapping_Port(*k, port);
    for (auto& b : m.bind) b.clear();
    Mapping_Save(*k, port);
}

// The devices connected now: "<device>\t<as shown>"
NATIVE(jobjectArray, mapDevices)(JNIEnv* env, jclass)
{
    Devices_Update();
    std::vector<std::string> rows;
    for (const std::string& d : Devices_List())
    {
        rows.push_back(Clean(d) + "\t" + Clean(Devices_Describe(d)));
    }
    return Strings(env, rows);
}

// Profiles: saved copies of a mapping (a Wii Remote's holds its Classic Controller too, under
// the same name, as on the desktop)
NATIVE(jobjectArray, mapProfiles)(JNIEnv* env, jclass, jstring kind)
{
    const ControllerKind* k = Kind(Str(env, kind));
    return Strings(env, k ? Mapping_Profiles(*k) : std::vector<std::string>{});
}

NATIVE(jboolean, mapSaveProfile)(JNIEnv* env, jclass, jstring kind, jint port, jstring name)
{
    const ControllerKind* k = Kind(Str(env, kind));
    std::string n = Str(env, name);
    if (!k || n.empty()) return false;
    bool ok = Mapping_SaveProfile(*k, port, n);
    if (k == &Wiimote_Kind()) Mapping_SaveProfile(Classic_Kind(), port, n);
    return ok;
}

NATIVE(jboolean, mapLoadProfile)(JNIEnv* env, jclass, jstring kind, jint port, jstring name)
{
    const ControllerKind* k = Kind(Str(env, kind));
    std::string n = Str(env, name);
    if (!k || n.empty()) return false;
    bool ok = Mapping_LoadProfile(*k, port, n);
    if (k == &Wiimote_Kind()) Mapping_LoadProfile(Classic_Kind(), port, n);
    return ok;
}

// Press to bind: listens to the port's device (or every device) for the control; add: one
// more alternative instead of replacing the binding
NATIVE(void, mapDetectStart)(JNIEnv* env, jclass, jstring kind, jint port, jint control, jboolean allDevices, jboolean add)
{
    const ControllerKind* k = Kind(Str(env, kind));
    if (!k) return;
    Devices_Update();
    Mapping& m = Mapping_Port(*k, port);
    Devices_DetectStart(allDevices ? Devices_List() : std::vector<std::string>{ m.device });
    s_detectControl = control;
    s_detectAdd = add;
    s_detectUntil = std::chrono::steady_clock::now() + std::chrono::seconds(5);
}

// While detecting, every few frames: "" still waiting, "-" gave up (5 seconds), else the
// binding made (saved)
NATIVE(jstring, mapDetectPoll)(JNIEnv* env, jclass, jstring kind, jint port)
{
    const ControllerKind* k = Kind(Str(env, kind));
    if (!k || s_detectControl < 0) return Android_NewString(env, "-");
    if (std::chrono::steady_clock::now() > s_detectUntil)
    {
        s_detectControl = -1;
        return Android_NewString(env, "-");
    }
    Devices_Update();
    std::vector<DetectedInput> found;
    if (!Devices_DetectPoll(found)) return Android_NewString(env, "");
    Mapping& m = Mapping_Port(*k, port);
    std::string alt;
    for (const DetectedInput& x : found)
        alt += (alt.empty() ? "" : " & ") + (x.device == m.device ? x.input : x.device + ":" + x.input);
    auto& b = m.bind[s_detectControl];
    if (!s_detectAdd) b.clear();
    if (std::find(b.begin(), b.end(), alt) == b.end()) b.push_back(alt);
    m.custom = true;
    Mapping_Save(*k, port);
    s_detectControl = -1;
    return Android_NewString(env, alt.c_str());
}

// What each control of the port reads now, 0..1 (the screen's live bars), in control order
NATIVE(jfloatArray, mapValues)(JNIEnv* env, jclass, jstring kind, jint port)
{
    const ControllerKind* k = Kind(Str(env, kind));
    size_t n = k ? k->controls.size() : 0;
    std::vector<float> v(n);
    if (k)
    {
        Devices_Update();
        Mapping& m = Mapping_Port(*k, port);
        for (size_t i = 0; i < n; i++) v[i] = std::clamp(Mapping_Value(m, (int)i), 0.0f, 1.0f);
    }
    jfloatArray a = env->NewFloatArray((jsize)n);
    env->SetFloatArrayRegion(a, 0, (jsize)n, v.data());
    return a;
}

// The mapping screens are shown: a keyboard connected to the phone counts (devices.h)
NATIVE(void, mapFocus)(JNIEnv*, jclass, jboolean shown) { Devices_SetLauncherFocused(shown); }

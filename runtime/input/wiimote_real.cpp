// SPDX-License-Identifier: GPL-3.0-or-later
// Real Wii Remotes over HID. See wiimote_real.h; report layouts in wiimote_report.cpp.
//
// A manager thread (started the first time a player is set to Real Wii Remote) looks for
// remotes once a second while fewer are open than such players, and opens new ones. With
// Continuous Scanning on it also has the PC look for remotes in pairing mode meanwhile
// (platform/bluetooth.h); Pair Up / Refresh do one such scan. Each
// open remote gets a thread that sets it up and then reads its reports, keeping the latest
// sample; the game's WPADRead (wpad_hle.cpp) copies that sample. Rumble and the player
// LEDs are sent from the remote's thread when they change.
#include "wiimote_real.h"
#include "wiimote_report.h"
#include "gamepad.h"
#include "motion.h"
#include "pad_ports.h"
#include "../kernel/memory.h"
#include "../log.h"
#include "../config.h"
#include "../platform/bluetooth.h"
#include "../platform/hid.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstring>
#include <format>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

using namespace wiimote;

namespace
{
struct Remote
{
    std::string path, serial;
    HidDevice* dev = nullptr;
    std::thread thread;
    std::atomic<bool> ready{ false };   // set up and reporting
    std::atomic<bool> dead{ false };    // stopped answering: the manager drops it
    std::atomic<int> player{ -1 };      // assigned player (LEDs), -1 none
    std::atomic<bool> rumble{ false };
    std::atomic<int> ext{ (int)RealExt::None };
    std::atomic<int> battery{ -1 };     // percent, from the last status report
    // last sample and calibration (read by the game thread)
    std::mutex m;
    Sample sample;
    Calibration cal;
    NunchukCalibration ncal;
    // sent state (remote thread only)
    int sentPlayer = -2;
    bool sentRumble = false;
};

// The hub (WiimoteReal_SetHubMode): it holds the remotes itself while no game plays, as
// Dolphin does from the moment one connects (its player LED lit, so it stays connected), and
// lets go of them while its game plays (WiimoteReal_HubRelease), when the game's process
// drives them and the hub shows what the game reports about them, per player.
std::atomic<bool> s_hubMode{ false };
std::atomic<bool> s_hubReleased{ false };
std::atomic<int> s_reportedBattery[4] = { -1, -1, -1, -1 }, s_reportedExt[4] = {};
bool HubReleased() { return s_hubMode && s_hubReleased; }

std::mutex s_lock;                                  // guards s_remotes
std::mutex s_openLock;   // held while the manager opens remotes (the hub's release waits for it)
std::vector<std::shared_ptr<Remote>> s_remotes;     // in the order they were found
std::once_flag s_started;

// Bluetooth scans (Pair Up / Refresh / Continuous Scanning)
std::atomic<bool> s_scanning{ false };
std::mutex s_scanLock;             // guards s_scanMessage
std::string s_scanMessage;
std::atomic<int64_t> s_lastScanMs{ 0 };    // when the last scan ended (steady clock, ms)

int64_t NowMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// Percent from a status report's battery byte (about 200 when full, as WiiBrew)
int BatteryPercent(uint8_t b) { return std::min(100, b * 100 / 200); }

void ScanThread(bool pair, bool quiet)
{
    BtScanResult r = Bt_ScanWiimotes(pair);
    std::string msg;
    if (!r.error.empty()) msg = r.error + ".";
    else if (r.found == 0) msg = "No Wii Remote found. Press 1+2 on it (or the red sync button) and try again.";
    else
    {
        msg = std::format("Found {} Wii Remote{}", r.found, r.found == 1 ? "" : "s");
        if (r.connected) msg += std::format(", connected {}", r.connected);
        if (r.paired) msg += std::format(", paired {} for good", r.paired);
        msg += ".";
    }
    // continuous scanning says only what changed (it runs every few seconds)
    if (!quiet || r.connected)
    {
        std::lock_guard<std::mutex> g(s_scanLock);
        s_scanMessage = msg;
    }
    s_lastScanMs = NowMs();
    s_scanning = false;
}

void StartScan(bool pair, bool quiet)
{
    bool expected = false;
    if (!s_scanning.compare_exchange_strong(expected, true)) return;   // one at a time
    std::thread(ScanThread, pair, quiet).detach();
}

// ---------------------------------------------------------------- remote thread
bool Send(Remote& r, const uint8_t* data, size_t len)
{
    if (Hid_Write(r.dev, data, len)) return true;
    r.dead = true;
    return false;
}

void Handle(Remote& r, const uint8_t* rep, int len);

// Sends a report and waits (up to 1 s) for the reply of type `want`, handling the data
// reports that arrive meanwhile. `reply` gets the reply (22 bytes).
bool Request(Remote& r, const uint8_t* out, size_t len, uint8_t want, uint8_t* reply)
{
    if (!Send(r, out, len)) return false;
    auto end = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    uint8_t buf[32];
    while (std::chrono::steady_clock::now() < end)
    {
        int n = Hid_Read(r.dev, buf, sizeof(buf), 100);
        if (n < 0) { r.dead = true; return false; }
        if (n == 0) continue;
        if (buf[0] == want)
        {
            if (reply) memcpy(reply, buf, std::min<size_t>(n, 22));
            return true;
        }
        Handle(r, buf, n);
    }
    return false;
}

bool WriteMem(Remote& r, uint8_t space, uint32_t addr, std::initializer_list<uint8_t> data)
{
    uint8_t out[22], ack[22];
    std::vector<uint8_t> d(data);
    size_t len = BuildWrite(out, space, addr, d.data(), (uint8_t)d.size(), r.rumble);
    return Request(r, out, len, IN_ACK, ack) && ack[4] == 0;   // byte 4: error code
}

bool ReadMem(Remote& r, uint8_t space, uint32_t addr, uint16_t size, uint8_t* data)
{
    uint8_t out[8], reply[22];
    size_t len = BuildRead(out, space, addr, size, r.rumble);
    if (!Request(r, out, len, IN_READ_DATA, reply)) return false;
    if (reply[3] & 0x0F) return false;   // error nibble (7: no such memory, 8: no extension)
    memcpy(data, reply + 6, size);
    return true;
}

// Sets the extension up unencrypted and reads which one it is and its calibration.
void SetUpExtension(Remote& r)
{
    r.ext = (int)RealExt::None;
    if (!WriteMem(r, SPACE_REGISTER, 0xA400F0, { 0x55 }) || !WriteMem(r, SPACE_REGISTER, 0xA400FB, { 0x00 }))
        return;
    uint8_t id[6];
    if (!ReadMem(r, SPACE_REGISTER, 0xA400FA, 6, id)) return;
    Ext e = ParseExtensionId(id);
    if (e == Ext::Nunchuk)
    {
        uint8_t c[16];
        if (ReadMem(r, SPACE_REGISTER, 0xA40020, 16, c))
        {
            std::lock_guard<std::mutex> g(r.m);
            r.ncal = ParseNunchukCalibration(c);
        }
        r.ext = (int)RealExt::Nunchuk;
        LOG_INFO("Wii Remote: Nunchuk connected");
    }
    else if (e == Ext::Classic)
    {
        // data format 1 (the default, 6 bytes; WiiBrew "Classic Controller"); its sticks are
        // centred by the game itself, as on a Wii, so no calibration is read
        r.ext = (int)RealExt::Classic;
        LOG_INFO("Wii Remote: Classic Controller connected");
    }
    else if (e != Ext::None)
    {
        r.ext = (int)RealExt::Other;
        LOG_INFO("Wii Remote: extension {:02x}{:02x} connected (not supported yet; reported as no extension)", id[4], id[5]);
    }
}

void SetReportMode(Remote& r)
{
    uint8_t out[4];
    Send(r, out, BuildReportMode(out, IN_CORE_ACC_IR10_EXT6, r.rumble));
}

// The remote's set-up, as a Wii does it.
bool SetUp(Remote& r)
{
    uint8_t out[22], rep[22];
    // status: whether an extension is plugged in
    if (!Request(r, out, BuildStatusRequest(out, false), IN_STATUS, rep)) return false;
    bool ext = false;
    uint8_t battery = 0;
    ParseStatus(rep, 22, ext, battery);
    r.battery = BatteryPercent(battery);
    // accelerometer calibration from the EEPROM
    uint8_t eeprom[10];
    if (ReadMem(r, SPACE_EEPROM, 0x0016, 10, eeprom))
    {
        std::lock_guard<std::mutex> g(r.m);
        r.cal = ParseCalibration(eeprom);
    }
    // IR camera: pixel clock and logic on, then the register sequence from WiiBrew with
    // the Wii's sensitivity level 3 and basic mode (the one report 0x37 carries)
    Send(r, out, BuildEnable(out, OUT_IR_PIXEL_CLOCK, true, false));
    Send(r, out, BuildEnable(out, OUT_IR_LOGIC, true, false));
    bool ir = WriteMem(r, SPACE_REGISTER, 0xB00030, { 0x08 }) &&
              WriteMem(r, SPACE_REGISTER, 0xB00000, { 0x02, 0x00, 0x00, 0x71, 0x01, 0x00, 0xAA, 0x00, 0x64 }) &&
              WriteMem(r, SPACE_REGISTER, 0xB0001A, { 0x63, 0x03 }) && WriteMem(r, SPACE_REGISTER, 0xB00033, { 0x01 }) &&
              WriteMem(r, SPACE_REGISTER, 0xB00030, { 0x08 });
    if (!ir) LOG_WARN("Wii Remote: IR camera set-up failed; pointing won't work");
    if (ext) SetUpExtension(r);
    SetReportMode(r);
    LOG_INFO("Wii Remote ready (battery {}%)", battery * 100 / 200);
    return !r.dead;
}

void Handle(Remote& r, const uint8_t* rep, int len)
{
    if (rep[0] == IN_STATUS)
    {
        // an extension was plugged in or pulled out; the remote also stops its data
        // reports until the mode is set again
        // (also the answer to the battery check below: then nothing else changed, and an
        // extension still plugged in is still there: only one that is gone is dropped)
        bool ext = false;
        uint8_t battery = 0;
        if (ParseStatus(rep, (size_t)len, ext, battery))
        {
            r.battery = BatteryPercent(battery);
            if (ext && r.ext == (int)RealExt::None) SetUpExtension(r);
            else if (!ext && r.ext != (int)RealExt::None)
            {
                r.ext = (int)RealExt::None;
                LOG_INFO("Wii Remote: extension removed");
            }
            SetReportMode(r);
        }
        return;
    }
    Sample s;
    if (ParseData(rep, (size_t)len, s))
    {
        std::lock_guard<std::mutex> g(r.m);
        r.sample = s;
    }
}

void RemoteThread(std::shared_ptr<Remote> rp)
{
    Remote& r = *rp;
    if (!SetUp(r))
    {
        LOG_WARN("Wii Remote at {} didn't answer the set-up", r.path);
        r.dead = true;
        return;
    }
    r.ready = true;
    uint8_t buf[32], out[4];
    auto nextStatus = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (!r.dead)
    {
        // the battery, every 30 s (the remote only reports it when asked)
        if (std::chrono::steady_clock::now() > nextStatus)
        {
            nextStatus += std::chrono::seconds(30);
            Send(r, out, BuildStatusRequest(out, r.rumble));
        }
        int n = Hid_Read(r.dev, buf, sizeof(buf), 50);
        if (n < 0) break;
        if (n > 0) Handle(r, buf, n);
        // LEDs show the player number; rumble rides along in every report
        int p = r.player;
        bool rumble = r.rumble;
        if (p != r.sentPlayer)
        {
            r.sentPlayer = p;
            Send(r, out, BuildLeds(out, p < 0 ? 0 : p, rumble));
            r.sentRumble = rumble;
        }
        if (rumble != r.sentRumble)
        {
            r.sentRumble = rumble;
            Send(r, out, BuildRumble(out, rumble));
        }
    }
    r.ready = false;
    r.dead = true;
    LOG_INFO("Wii Remote disconnected");
}

// ---------------------------------------------------------------- manager
// The players set to Real Wii Remote, a bit each
unsigned RealPlayers()
{
    unsigned players = 0;
    for (int c = 0; c < 4; c++)
        if (Gamepad_Type(c) == PadType::RealWiiRemote) players |= 1u << c;
    return players;
}

std::string PortId(const std::string& serial, const std::string& path) { return "Wii Remote\n" + serial + "\n" + path; }
std::string PortId(const Remote& r) { return PortId(r.serial, r.path); }

// Gives every remote without a player one of `players` (s_lock held; input/pad_ports.h). It keeps that one until it goes,
// or until the player is set to something else: the first remote found is the first such player's, and nobody moves up later.
void GivePlayers(unsigned players)
{
    for (auto& r : s_remotes)
        if (r->player >= 0 && !(players >> r->player & 1)) g_remotePorts.Leave(PortId(*r)), r->player = -1;
    for (auto& r : s_remotes)
        if (r->player < 0) r->player = g_remotePorts.Arrive(PortId(*r), players);
}

void ManagerThread()
{
    std::set<std::string> failed;   // paths that didn't answer, retried after a while
    int tick = 0;
    for (;;)
    {
        // (the hub while a game plays: the game drives the remotes, the hub opens none)
        const unsigned players = HubReleased() ? 0 : RealPlayers();
        const int wanted = std::popcount(players);
        // drop remotes that stopped answering: taken off the list under the lock, their threads
        // joined and devices closed after it. The game's input reads the list every frame
        // (RemoteFor), and a remote thread can still be in a write to a remote that went away
        // (HidD_SetOutputReport on Windows blocks for seconds), so joining under the lock froze
        // the game's controls meanwhile (Dec 5 bug scan).
        std::vector<std::shared_ptr<Remote>> gone;
        {
            std::lock_guard<std::mutex> g(s_lock);
            for (auto it = s_remotes.begin(); it != s_remotes.end();)
            {
                if ((*it)->dead)
                {
                    g_remotePorts.Leave(PortId(**it));
                    gone.push_back(*it);
                    it = s_remotes.erase(it);
                }
                else ++it;
            }
            GivePlayers(players);
        }
        for (auto& r : gone)
        {
            if (r->thread.joinable()) r->thread.join();
            Hid_Close(r->dev);
        }
        if (++tick % 10 == 0) failed.clear();
        size_t open;
        {
            std::lock_guard<std::mutex> g(s_lock);
            open = s_remotes.size();
            // (one that waits for its number doesn't fill a place: who it waits for is still to be opened)
            if (!g_remotePorts.Settled()) open = (size_t)std::count_if(s_remotes.begin(), s_remotes.end(), [](auto& r) { return r->player >= 0; });
        }
        // Continuous Scanning: the PC looks for remotes in pairing mode every few seconds while
        // a player still has none (a scan slows the connected remotes' reports, so only then)
        if ((int)open < wanted && g_config.wiimoteScan && !s_scanning &&
            NowMs() - s_lastScanMs > 3000)
            StartScan(false, true);
        if ((int)open < wanted)
        {
            std::lock_guard<std::mutex> opening(s_openLock);
            // (no more are opened than needed: those that have a number first)
            std::vector<HidDeviceInfo> there = Hid_Enumerate(kVendor, 0);
            std::stable_partition(there.begin(), there.end(), [](const HidDeviceInfo& d) { return g_remotePorts.Knows(PortId(d.serial, d.path)); });
            for (const HidDeviceInfo& d : there)
            {
                if (d.product != kProductOld && d.product != kProductTR) continue;
                if (failed.count(d.path)) continue;
                bool known = false;
                {
                    std::lock_guard<std::mutex> g(s_lock);
                    for (auto& r : s_remotes) known |= r->path == d.path;
                }
                if (known) continue;
                if (HubReleased()) break;   // (the hub let go of them meanwhile)
                HidDevice* dev = Hid_Open(d.path);
                if (!dev)
                {
                    failed.insert(d.path);
                    continue;
                }
                auto r = std::make_shared<Remote>();
                r->path = d.path;
                r->serial = d.serial;
                r->dev = dev;
                LOG_INFO("Wii Remote found: {} ({:04x}:{:04x})", d.name.empty() ? "unnamed" : d.name, d.vendor, d.product);
                std::lock_guard<std::mutex> g(s_lock);
                r->thread = std::thread(RemoteThread, r);
                s_remotes.push_back(r);
                GivePlayers(players);
                if ((int)s_remotes.size() >= wanted) break;
            }
        }
        if (players && !HubReleased()) g_remotePorts.Looked();
        std::this_thread::sleep_for(std::chrono::seconds(1));
    }
}

void EnsureStarted()
{
    std::call_once(s_started, [] { std::thread(ManagerThread).detach(); });
}

// The remote assigned to a player, if connected and set up.
std::shared_ptr<Remote> RemoteFor(int chan)
{
    EnsureStarted();
    if (chan < 0 || chan > 3 || Gamepad_Type(chan) != PadType::RealWiiRemote) return nullptr;
    std::lock_guard<std::mutex> g(s_lock);
    for (auto& r : s_remotes)
        if (r->player == chan) return r->ready && !r->dead ? r : nullptr;
    return nullptr;
}
}   // namespace

bool WiimoteReal_IsConnected(int chan) { return RemoteFor(chan) != nullptr; }

RealExt WiimoteReal_Extension(int chan)
{
    if (HubReleased()) return (RealExt)s_reportedExt[chan & 3].load();
    auto r = RemoteFor(chan);
    return r ? (RealExt)r->ext.load() : RealExt::None;
}

void WiimoteReal_SetRumble(int chan, bool on)
{
    if (auto r = RemoteFor(chan)) r->rumble = on;
}

void WiimoteReal_SetHubMode()
{
    s_hubMode = true;
    EnsureStarted();   // (remotes paired before, or connected by a scan, are opened at once)
}

void WiimoteReal_HubRelease(bool release)
{
    if (!s_hubMode) return;
    s_hubReleased = release;
    if (!release) return;
    // closed now, before the game's process starts and opens them: one program at a time
    // drives a remote (its reports go to one reader, and two would fight over its LEDs)
    std::lock_guard<std::mutex> opening(s_openLock);   // (no remote half-opened meanwhile)
    std::vector<std::shared_ptr<Remote>> held;
    {
        std::lock_guard<std::mutex> g(s_lock);
        for (auto& r : s_remotes) g_remotePorts.Leave(PortId(*r), true);
        held.swap(s_remotes);
    }
    for (auto& r : held) r->dead = true;
    for (auto& r : held)
    {
        if (r->thread.joinable()) r->thread.join();   // (its read returns within 50 ms)
        Hid_Close(r->dev);
    }
    if (!held.empty()) LOG_INFO("Wii Remote: the hub lets go of {} remote(s) for its game", held.size());
}

void WiimoteReal_SetReported(int chan, int battery, int ext)
{
    s_reportedBattery[chan & 3] = battery;
    s_reportedExt[chan & 3] = ext;
}

int WiimoteReal_Battery(int chan)
{
    if (HubReleased()) return s_reportedBattery[chan & 3];
    auto r = RemoteFor(chan);
    return r ? r->battery.load() : -1;
}

void WiimoteReal_Scan(bool pair)
{
    EnsureStarted();
    StartScan(pair, false);
}

bool WiimoteReal_Scanning() { return s_scanning; }

std::string WiimoteReal_ScanMessage()
{
    std::lock_guard<std::mutex> g(s_scanLock);
    return s_scanMessage;
}

int WiimoteReal_Count()
{
    if (HubReleased())
    {
        int n = 0;
        for (auto& b : s_reportedBattery) n += b >= 0;
        return n;
    }
    EnsureStarted();
    std::lock_guard<std::mutex> g(s_lock);
    int n = 0;
    for (auto& r : s_remotes) n += r->ready ? 1 : 0;
    return n;
}

void WiimoteReal_FillStatus(int chan, uint32_t st, int gravityUnit)
{
    auto r = RemoteFor(chan);
    memset(GuestPtr(st), 0, 0x36);
    if (!r)
    {
        Write8(st + 0x28, 253);           // WPAD_DEV_NOT_FOUND
        Write8(st + 0x29, (uint8_t)-1);   // WPAD_ERR_NO_CONTROLLER
        return;
    }
    Sample s;
    Calibration cal;
    NunchukCalibration ncal;
    {
        std::lock_guard<std::mutex> g(r->m);
        s = r->sample;
        cal = r->cal;
        ncal = r->ncal;
    }
    bool nunchuk = r->ext == (int)RealExt::Nunchuk && s.hasExtData;
    bool classic = r->ext == (int)RealExt::Classic && s.hasExtData;
    uint16_t buttons = s.buttons | (nunchuk ? NunchukButtons(s.ext) : 0);
    Write16(st + 0x00, buttons);
    int16_t acc[3];
    ToWpadAcc(s.acc, cal.zero, cal.one, gravityUnit, acc);
    for (int i = 0; i < 3; i++) Write16(st + 0x02 + 2 * i, (uint16_t)acc[i]);
    // IR dots in camera counts, like WPAD; the ones the camera doesn't see stay zero, and all
    // of them while the game has the camera off (WPADControlDpd), as on a console
    for (int i = 0; i < 4; i++)
        if (s.ir[i].Valid() && WPAD_PointerOn(chan))
        {
            uint32_t o = st + 0x08 + i * 8;
            Write16(o + 0, s.ir[i].x);
            Write16(o + 2, s.ir[i].y);
            Write16(o + 4, 3);   // size: basic mode doesn't report one
            Write8(o + 6, (uint8_t)i);
        }
    Write8(st + 0x28, nunchuk ? 1 : classic ? 2 : 0);   // WPAD_DEV_FREESTYLE / CLASSIC / CORE
    Write8(st + 0x29, 0);                 // WPAD_ERR_NONE
    if (classic)
    {
        // the Classic Controller's report (format 1): buttons active low in bytes 4-5 (their
        // bits are WPAD's), left stick 6 bits, right stick and triggers 5 bits, spread over
        // bytes 0-3; scaled as the SDK does (classic_mapping.h)
        const uint8_t* e = s.ext;
        uint16_t buttons = (uint16_t)~((e[4] << 8) | e[5]) & 0xFEFF;
        int lx = e[0] & 0x3F, ly = e[1] & 0x3F;
        int rx = ((e[0] >> 6) << 3) | ((e[1] >> 6) << 1) | (e[2] >> 7), ry = e[2] & 0x1F;
        int lt = ((e[2] >> 5) & 3) << 3 | (e[3] >> 5), rt = e[3] & 0x1F;
        Write16(st + 0x2A, buttons);
        Write16(st + 0x2C, (uint16_t)(int16_t)((lx << 4) - 512));
        Write16(st + 0x2E, (uint16_t)(int16_t)((ly << 4) - 512));
        Write16(st + 0x30, (uint16_t)(int16_t)((rx << 5) - 512));
        Write16(st + 0x32, (uint16_t)(int16_t)((ry << 5) - 512));
        Write8(st + 0x34, (uint8_t)(lt << 3));
        Write8(st + 0x35, (uint8_t)(rt << 3));
    }
    if (nunchuk)
    {
        uint16_t raw[3];
        NunchukAcc(s.ext, raw);
        int16_t nacc[3];
        ToWpadAcc(raw, ncal.zero, ncal.one, gravityUnit, nacc);
        for (int i = 0; i < 3; i++) Write16(st + 0x2A + 2 * i, (uint16_t)nacc[i]);
        int8_t stick[2];
        NunchukStick(s.ext, ncal, stick);
        Write8(st + 0x30, (uint8_t)stick[0]);
        Write8(st + 0x31, (uint8_t)stick[1]);
    }
}

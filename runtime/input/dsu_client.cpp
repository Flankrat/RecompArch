// SPDX-License-Identifier: GPL-3.0-or-later
// DSU client (dsu_client.h). The protocol is cemuhook's, as Dolphin speaks it
// (DualShockUDPClient/DualShockUDPProto.h): every message starts with a 16-byte header
// ("DSUC" from a client, "DSUS" from a server; protocol version 1001; the message's length
// after the header; a CRC32 of the whole message taken with that field zeroed; the sender's
// ID), then a u32 message type. Little-endian throughout.
//   0x100001 ListPorts: we ask about slots 0-3; the server answers one PortInfo per slot.
//   0x100002 PadDataRequest: we register for all slots; the server then sends PadData for
//            each connected controller with every new sample, for a few seconds. So both
//            requests are sent again every second (Dolphin's SERVER_REREGISTER_INTERVAL).
#include "dsu_client.h"
#include "../log.h"
#include "../platform/net.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <mutex>
#include <random>
#include <thread>
#include <vector>

namespace
{
constexpr uint16_t kProtocol = 1001;
constexpr uint32_t kMsgPortInfo = 0x100001, kMsgPadData = 0x100002;
constexpr size_t kHeader = 16;

struct Slot
{
    bool connected = false;
    DsuPad pad;
    std::chrono::steady_clock::time_point last;   // last PadData
};
struct Server
{
    std::string host;
    uint16_t port = 26760;
    UdpSocket* sock = nullptr;
    bool answered = false;        // anything came back since it was set up
    std::chrono::steady_clock::time_point lastAnswer;
    Slot slot[4];
};

std::mutex s_lock;
std::vector<Server> s_servers;   // under s_lock (the socket only on the thread)
bool s_enabled = false;
std::string s_serversText;
std::atomic<bool> s_changed{ false };
uint32_t s_clientId = 0;

// CRC-32 (the zlib one Dolphin's Common::ComputeCRC32 is)
uint32_t Crc32(const uint8_t* p, size_t n)
{
    static uint32_t table[256];
    static bool made = [] {
        for (uint32_t i = 0; i < 256; i++)
        {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
        return true;
    }();
    (void)made;
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) c = table[(c ^ p[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

void Put16(uint8_t* p, uint16_t v) { memcpy(p, &v, 2); }
void Put32(uint8_t* p, uint32_t v) { memcpy(p, &v, 4); }
uint32_t Get32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return v; }
float GetF(const uint8_t* p) { float v; memcpy(&v, p, 4); return v; }

// A message with its header filled in and its CRC computed (body: from the message type on)
std::vector<uint8_t> Message(const std::vector<uint8_t>& body)
{
    std::vector<uint8_t> m(kHeader + body.size());
    memcpy(m.data(), "DSUC", 4);
    Put16(&m[4], kProtocol);
    Put16(&m[6], (uint16_t)body.size());
    Put32(&m[12], s_clientId);
    memcpy(&m[kHeader], body.data(), body.size());
    Put32(&m[8], Crc32(m.data(), m.size()));   // (the CRC field is still zero here)
    return m;
}

void SendRequests(Server& sv)
{
    // ListPorts: 4 slots, ids 0..3
    std::vector<uint8_t> list(12, 0);
    Put32(&list[0], kMsgPortInfo);
    Put32(&list[4], 4);
    for (int i = 0; i < 4; i++) list[8 + i] = (uint8_t)i;
    // PadDataRequest: flags 0 = every slot
    std::vector<uint8_t> req(12, 0);
    Put32(&req[0], kMsgPadData);
    auto a = Message(list), b = Message(req);
    Udp_SendTo(sv.sock, sv.host, sv.port, a.data(), a.size());
    Udp_SendTo(sv.sock, sv.host, sv.port, b.data(), b.size());
}

// One datagram from a server: checked as Dolphin's CheckAndCastTo (magic, version, length,
// CRC), then stored
void Handle(Server& sv, uint8_t* d, int n)
{
    if (n < (int)kHeader + 4 || memcmp(d, "DSUS", 4) != 0) return;
    uint16_t version, len;
    memcpy(&version, d + 4, 2);
    memcpy(&len, d + 6, 2);
    if (version > kProtocol || kHeader + len > (size_t)n) return;
    n = (int)(kHeader + len);   // (what follows the message isn't part of it, nor covered by its CRC)
    if (n < (int)kHeader + 4) return;
    uint32_t crc = Get32(d + 8);
    Put32(d + 8, 0);
    if (Crc32(d, kHeader + len) != crc) return;
    uint32_t type = Get32(d + 16);
    auto now = std::chrono::steady_clock::now();
    std::lock_guard g(s_lock);
    sv.answered = true;
    sv.lastAnswer = now;
    if (type == kMsgPortInfo && n >= 32)
    {
        int id = d[20];
        if (id < 4 && d[21] != 2) sv.slot[id].connected = false;   // 2: connected
    }
    else if (type == kMsgPadData && n >= 100)
    {
        int id = d[20];
        if (id >= 4) return;
        Slot& s = sv.slot[id];
        if (d[21] != 2) { s.connected = false; return; }
        // (a number that is none, or endless, would stay in the motion that is added up from these: a pointer
        // that never moves again. The whole sample is left out)
        for (int i = 0; i < 6; i++)
            if (!std::isfinite(GetF(d + 76 + 4 * i))) return;
        DsuPad& p = s.pad;
        p.model = d[22];
        p.battery = d[30];
        p.buttons1 = d[36];
        p.buttons2 = d[37];
        p.ps = d[38];
        p.touch = d[39];
        p.lx = d[40]; p.ly = d[41]; p.rx = d[42]; p.ry = d[43];
        p.r2 = d[54];
        p.l2 = d[55];
        for (int i = 0; i < 3; i++) p.accel[i] = GetF(d + 76 + 4 * i);   // x, y, z
        for (int i = 0; i < 3; i++) p.gyro[i] = GetF(d + 88 + 4 * i);    // pitch, yaw, roll
        if (!s.connected) LOG_INFO("DSU: controller in slot {} of server {}", id + 1, &sv - s_servers.data() + 1);
        s.connected = true;
        s.last = now;
    }
}

// "a:1;b:2" -> servers
std::vector<Server> Parse(const std::string& text)
{
    std::vector<Server> out;
    size_t start = 0;
    while (start <= text.size())
    {
        size_t end = text.find(';', start);
        std::string e = text.substr(start, end == std::string::npos ? std::string::npos : end - start);
        // (Dolphin's entries are "description:address:port": the last two parts count)
        while (!e.empty() && e.back() == ' ') e.pop_back();
        while (!e.empty() && e.front() == ' ') e.erase(0, 1);
        size_t colon = e.rfind(':');
        if (!e.empty())
        {
            Server sv;
            sv.host = colon == std::string::npos ? e : e.substr(0, colon);
            if (colon != std::string::npos) sv.port = (uint16_t)atoi(e.c_str() + colon + 1);
            size_t c2 = sv.host.rfind(':');
            if (c2 != std::string::npos) sv.host = sv.host.substr(c2 + 1);
            if (!sv.host.empty() && sv.port) out.push_back(sv);
        }
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return out;
}

void Thread()
{
    using clock = std::chrono::steady_clock;
    s_clientId = std::random_device{}();
    clock::time_point nextRequest{};
    for (;;)
    {
        if (s_changed.exchange(false))
        {
            std::lock_guard g(s_lock);
            for (Server& sv : s_servers) Udp_Close(sv.sock);
            s_servers = s_enabled ? Parse(s_serversText) : std::vector<Server>{};
            for (Server& sv : s_servers) sv.sock = Udp_Open();
            nextRequest = {};
            // (not which: the log goes into crash reports, and these are addresses in the player's network)
            if (s_enabled) LOG_INFO("DSU: listening to {} server(s)", s_servers.size());
        }
        if (s_servers.empty())
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
            continue;
        }
        auto now = clock::now();
        if (now >= nextRequest)
        {
            nextRequest = now + std::chrono::seconds(1);
            for (Server& sv : s_servers) SendRequests(sv);
            // a slot with no data for a second has gone (Dolphin's unresponsive interval)
            std::lock_guard g(s_lock);
            for (Server& sv : s_servers)
                for (Slot& s : sv.slot)
                    if (s.connected && now - s.last > std::chrono::seconds(1)) s.connected = false;
        }
        // read what came, waiting a little on each socket
        int wait = s_servers.size() == 1 ? 10 : 3;
        size_t failed = 0;
        for (Server& sv : s_servers)
        {
            uint8_t buf[256];
            int n = 0;
            // (100 at a time at most, or a server that sends without a rest would keep the others, and a
            // change of the settings, waiting for ever)
            for (int i = 0; i < 100 && (n = Udp_Recv(sv.sock, buf, sizeof(buf), wait)) > 0; i++)
            {
                Handle(sv, buf, n);
                wait = 0;
            }
            failed += n < 0;
        }
        // a socket that couldn't be made, or no longer works, doesn't wait: without a rest here the loop
        // would take a whole processor core
        if (failed == s_servers.size()) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
}
}   // namespace

void DsuClient_Configure(bool enabled, const std::string& servers)
{
    {
        std::lock_guard g(s_lock);
        if (enabled == s_enabled && servers == s_serversText) return;
        s_enabled = enabled;
        s_serversText = servers;
    }
    s_changed = true;
    if (enabled)
    {
        static std::once_flag once;
        std::call_once(once, [] { std::thread(Thread).detach(); });
    }
}

int DsuClient_Slots()
{
    std::lock_guard g(s_lock);
    return (int)s_servers.size() * 4;
}

bool DsuClient_Pad(int slot, DsuPad& out)
{
    std::lock_guard g(s_lock);
    if (slot < 0 || slot >= (int)s_servers.size() * 4) return false;
    const Slot& s = s_servers[slot / 4].slot[slot % 4];
    if (!s.connected) return false;
    out = s.pad;
    return true;
}

std::string DsuClient_Status()
{
    std::lock_guard g(s_lock);
    if (!s_enabled) return "Off";
    if (s_servers.empty()) return "No server set";
    int pads = 0;
    std::string silent;
    auto now = std::chrono::steady_clock::now();
    for (const Server& sv : s_servers)
    {
        for (const Slot& s : sv.slot) pads += s.connected;
        if (!sv.answered || now - sv.lastAnswer > std::chrono::seconds(3))
            silent += (silent.empty() ? "" : ", ") + sv.host + ":" + std::to_string(sv.port);
    }
    std::string st = pads == 1 ? "1 controller" : std::to_string(pads) + " controllers";
    if (!silent.empty()) st += "; no answer from " + silent;
    return st;
}

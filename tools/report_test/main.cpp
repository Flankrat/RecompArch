// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_report_test: what really leaves the computer when a player sends a crash report
// (runtime/report_send.cpp), caught and searched for the player's names. Nothing goes to Sentry: the
// program's own address is left out of this test, and the report goes to a small server in here (Windows,
// where Sentry's library sends) or to this file's Http_Post (elsewhere, where the program sends itself).
//  * A report whose files name the player in every way an older version could have left in: the names are in
//    the folder before, and nowhere in what is sent nor in the folder after. The player's own note goes as typed.
//  * No ID of this installation, and nothing that an older version had left behind to be sent.
//  * A minidump or a text that can't be cleaned stays here; the call chain goes instead of the minidump.
// Usage: recomparch_report_test (no arguments). Exits non-zero if a check failed.
#ifdef _WIN32
#include <winsock2.h>
#include <windows.h>
#endif
#include "crash_report.h"
#include "minidump_private.h"
#include "report_send.h"
#include "version.h"
#include "platform/platform.h"

#include "../test_harness/test_harness.h"

#include <array>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>

namespace fs = std::filesystem;

// ---------------------------------------------------------------- what report_send.cpp uses of the program
const char g_version[] = "v0.0.0-test";
static fs::path s_userDir;
fs::path Platform_UserDir() { return s_userDir; }
void CrashReport_SetGame(const GameRelease&, const std::string&) {}
fs::path CrashReport_Write(const char*, const std::string&, void*) { return {}; }

// ---------------------------------------------------------------- where the report goes
static std::mutex s_mutex;
static std::vector<std::string> s_sent;   // each envelope's bytes

#ifdef _WIN32
// A server for one request after the other, on this computer only
static std::string Request(SOCKET c)
{
    std::string all;
    char buf[65536];
    size_t head = std::string::npos, length = 0;
    while (head == std::string::npos || all.size() < head + 4 + length)
    {
        const int n = recv(c, buf, sizeof(buf), 0);
        if (n <= 0) break;
        all.append(buf, n);
        if (head == std::string::npos && (head = all.find("\r\n\r\n")) != std::string::npos)
        {
            std::string h = all.substr(0, head);
            for (char& x : h) x = (char)std::tolower((unsigned char)x);
            const size_t at = h.find("content-length:");
            if (at != std::string::npos) length = std::strtoull(h.c_str() + at + 15, nullptr, 10);
        }
    }
    return head == std::string::npos ? std::string() : all.substr(head + 4);
}

static std::string StartServer()
{
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    const SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int size = sizeof(a);
    CHECK(bind(s, (sockaddr*)&a, size) == 0 && listen(s, 8) == 0 && getsockname(s, (sockaddr*)&a, &size) == 0);
    std::thread([s] {
        for (SOCKET c; (c = accept(s, nullptr, nullptr)) != INVALID_SOCKET; closesocket(c))
        {
            std::string body = Request(c);
            {
                std::lock_guard lk(s_mutex);
                s_sent.push_back(std::move(body));
            }
            const char answer[] = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\n{}";
            send(c, answer, sizeof(answer) - 1, 0);
            shutdown(c, SD_SEND);
        }
    }).detach();
    return "http://0123456789abcdef0123456789abcdef@127.0.0.1:" + std::to_string(ntohs(a.sin_port)) + "/1";
}
#else
bool Http_Post(const std::string& url, const std::vector<std::string>&, const void* body, size_t size, long& status, std::string&)
{
    CHECK(url == "https://127.0.0.1/api/1/envelope/");
    std::lock_guard lk(s_mutex);
    s_sent.emplace_back((const char*)body, size);
    status = 200;
    return true;
}
static std::string StartServer() { return "https://0123456789abcdef0123456789abcdef@127.0.0.1/1"; }
#endif

static void SetEnv(const char* name, const fs::path& value)
{
#ifdef _WIN32
    _wputenv_s(fs::path(name).c_str(), value.c_str());
#else
    setenv(name, value.c_str(), 1);
#endif
}

// ---------------------------------------------------------------- an envelope's items
struct Item
{
    std::string head, data;
    bool Is(const std::string& file) const { return head.find("\"filename\":\"" + file + "\"") != std::string::npos; }
};

static std::vector<Item> Items(const std::string& body)
{
    std::vector<Item> out;
    size_t at = body.find('\n');   // (the envelope's own line)
    while (at != std::string::npos && ++at < body.size())
    {
        const size_t end = body.find('\n', at);
        if (end == std::string::npos) break;
        if (end == at) { at = end; continue; }
        Item i{ body.substr(at, end - at), {} };
        const size_t l = i.head.find("\"length\":");
        CHECK(l != std::string::npos);
        const size_t length = l == std::string::npos ? 0 : std::strtoull(i.head.c_str() + l + 9, nullptr, 10);
        CHECK(length <= body.size() - end - 1);
        i.data = body.substr(end + 1, length);
        out.push_back(std::move(i));
        at = body.find('\n', end + 1 + length);
    }
    return out;
}

static std::string Of(const std::vector<Item>& items, const std::string& file)
{
    for (const Item& i : items)
        if (i.Is(file)) return i.data;
    return "(not sent)";
}

// ---------------------------------------------------------------- a made-up player
static const std::string kName = "Quimbert", kOther = "Zolnay", kComputer = "QUIMPC01";

static const std::string kPlayersNote = "Ask me: /home/miles is my folder";

static std::string Wide(const std::string& ascii)
{
    std::string out;
    for (char c : ascii) out += c, out += '\0';
    return out;
}

static std::vector<std::string> NamesIn(std::string data)
{
    auto lower = [](std::string s) {
        for (char& c : s) c = (char)std::tolower((unsigned char)c);
        return s;
    };
    data = lower(data);
    std::vector<std::string> found;
    for (const std::string& n : { kName, kOther, kComputer })
        for (const std::string& form : { n, Wide(n) })
            if (data.find(lower(form)) != std::string::npos) found.push_back(n);
    return found;
}

static std::string Dump()   // (a header, a directory of one entry, an empty list of files, then a stack)
{
    std::string d = "MDMP";
    for (uint32_t v : { 0xA793u, 1u, 32u, 0u, 0u, 0u, 0u, 4u, 4u, 44u, 0u }) d.append((const char*)&v, 4);
    return d + Wide("C:\\Users\\" + kName + "\\Games\\RecompArch.exe") + "D:\\Users\\" + kOther + "\\x" + std::string(3, '\0');
}

static std::string HomeText() { const auto u = s_userDir.parent_path().u8string(); return std::string(u.begin(), u.end()); }

static fs::path Report(const std::string& name, const std::string& dump)
{
    const fs::path dir = s_userDir / "crash_reports" / ("RecompArch_2026-12-22_10-00-00_" + name);
    WriteHostFile(dir / "report.txt", "RecompArch crash report (crash)\nWhat happened: can't open " + HomeText() +
                                          "/x.iso\nProgram:       RecompArch v0.0.0-test (x)\nGame:          D:\\Users\\" + kOther +
                                          "\\Game (GTST01 USA, recipe x)\n");
    WriteHostFile(dir / "RecompArch.log", "open " + HomeText() + "/RecompArch/a.log\nopen C:\\Users\\" + kName +
                                              "\\b\nUSERNAME=" + kName + "\nopen \\Device\\HarddiskVolume3\\Users\\" + kOther +
                                              "\\c\nopen \\\\PC\\Users\\" + kOther + "\\d\nmax 8 threads\n");
    WriteHostFile(dir / "game.log", "file:///C%3A%5CUsers%5C" + kOther + "%5Cx\n/c/Users/" + kOther + "/y\n");
    WriteHostFile(dir / "config.ini", "[folders]\ngames=C:\\Users\\" + kName + "ine\\Games\nvolume=80\n");
    WriteHostFile(dir / "recipe" / "game.txt", "# made in /home/" + kOther + "/r\n");
    WriteHostFile(dir / "stack.txt", "image pe 7ff600000000 100000 - - - RecompArch.exe\nframe 7ff600001234 RecompArch.exe+1234 = " +
                                         kName + "\n");
    WriteHostFile(dir / "minidump.dmp", dump);
    return dir;
}

static std::vector<Item> Send(const fs::path& dir, const std::string& note = {})
{
    {
        std::lock_guard lk(s_mutex);
        s_sent.clear();
    }
    std::string result;
    CHECK(ReportSend_Send(dir, note, result));
    std::printf("%s: %s\n", dir.filename().string().c_str(), result.c_str());
    std::lock_guard lk(s_mutex);
    CHECK(s_sent.size() == 1);   // (this report, nothing else)
    return s_sent.empty() ? std::vector<Item>() : Items(s_sent[0]);
}

static std::string EventOf(const std::vector<Item>& items)
{
    for (const Item& i : items)
        if (i.head.find("\"type\":\"event\"") != std::string::npos) return i.data;
    return {};
}

int main()
{
    const fs::path home = FreshTestRoot("report_test") / kName;
    s_userDir = home / "RecompArch";
    for (const char* var : { "USERPROFILE", "HOME" }) SetEnv(var, home);
    for (const char* var : { "USERNAME", "USER", "LOGNAME" }) SetEnv(var, kName);
    SetEnv("COMPUTERNAME", kComputer);
    SetEnv("SENTRY_DSN", StartServer());

    // what a version before v0.1.55 left when a send didn't finish: not cleaned, so it must not go along
    WriteHostFile(s_userDir / "crash_reports" / ".sentry" / "aaaa.run" / "x.envelope", "{}\n{\"type\":\"event\",\"length\":2}\n{}\n");

    // everything that can be cleaned
    fs::path dir = Report("crash", Dump());
#ifdef _WIN32   // (elsewhere the computer's name can't be made up)
    WriteHostFile(dir / "build.log", "on " + kComputer + "\n");
#endif
    for (const char* f : { "report.txt", "RecompArch.log", "game.log", "config.ini", "recipe/game.txt", "stack.txt", "minidump.dmp" })
        CHECK(!NamesIn(ReadHostFile(dir / f)).empty());   // (else this shows nothing)
    std::vector<Item> sent = Send(dir, kPlayersNote);
    CHECK(!fs::exists(s_userDir / "crash_reports" / ".sentry"));
    CHECK(sent.size() >= 9);
    for (const Item& i : sent)
        for (const std::string& n : NamesIn(i.head + i.data)) std::printf("%s is in %s\n", n.c_str(), i.head.c_str()), CHECK(!"a name is sent");
    for (auto& e : fs::recursive_directory_iterator(dir))
        if (e.is_regular_file()) CHECK(NamesIn(ReadHostFile(e.path())).empty());
    CHECK(Of(sent, "RecompArch.log") == "open ~/RecompArch/a.log\nopen C:\\Users\\<user>\\b\nUSERNAME=<user>\n"
                                        "open \\Device\\HarddiskVolume3\\Users\\<user>\\c\nopen \\\\PC\\Users\\<user>\\d\nmax 8 threads\n");
    CHECK(Of(sent, "config.ini") == "[folders]\ngames=C:\\Users\\<user>\\Games\nvolume=80\n");
    CHECK(Of(sent, "minidump.dmp").size() == Dump().size());
    std::string event = EventOf(sent);
    CHECK(event.find("can't open ~/x.iso") != std::string::npos && event.find("GTST01") != std::string::npos);
    CHECK(event.find("\"user\":") == std::string::npos && event.find("\"server_name\":") == std::string::npos);
    CHECK(event.find(kPlayersNote) != std::string::npos && Of(sent, "note.txt") == kPlayersNote + "\n");
    CHECK(fs::exists(dir / "sent.txt"));

    CHECK(event.find("\"game_id\":\"GTST01\"") != std::string::npos);

    // a cartridge's ID is longer than a disc's and goes along whole; the launcher's own reports keep their group
    for (const auto& [name, game, id] : { std::array<std::string, 3>{ "crash_3", "Made (Up) Game, Game Boy (GB758D6336 World)", "GB758D6336" },
                                          { "crash_4", "Xbox Game (4D530064 USA, recipe xb)", "4D530064" },
                                          { "crash_5", "(none yet: launcher)", "none y" } })
    {
        dir = Report(name, Dump());
        WriteHostFile(dir / "report.txt", "RecompArch crash report (crash)\nWhat happened: x\nGame:          " + game + "\n");
        CHECK(EventOf(Send(dir)).find("\"game_id\":\"" + id + "\"") != std::string::npos);
    }

    // a minidump and texts that can't be cleaned: what the event quotes from those is
    dir = Report("crash_2", "MDMP" + Dump().substr(4, 30) + kName);
    for (const char* f : { "RecompArch.log.part", "report.txt.part", "stack.txt.part" })
        fs::create_directories(dir / f);   // (in the way of the cleaned file)
    sent = Send(dir);
    for (const char* f : { "minidump.dmp", "RecompArch.log", "report.txt", "stack.txt" }) CHECK(Of(sent, f) == "(not sent)");
    CHECK(Of(sent, "config.ini") != "(not sent)");
    event = EventOf(sent);
    CHECK(event.find("\"stacktrace\"") != std::string::npos && event.find("game: <user>") != std::string::npos);
    CHECK(event.find("can't open ~/x.iso") != std::string::npos);
    for (const Item& i : sent) CHECK(NamesIn(i.head + i.data).empty());
    return TestSummary();
}

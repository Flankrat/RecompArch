// SPDX-License-Identifier: GPL-3.0-or-later
// Sending a report the player chose to send (report_send.h).
#include "report_send.h"
#include "app_info.h"
#include "crash_report.h"
#include "game.h"
#include "log.h"
#include "minidump_private.h"
#include "version.h"
#include "install/releases.h"
#include "platform/platform.h"
#ifndef _WIN32
#include "platform/http.h"
#endif

#include <sentry.h>

#include <algorithm>
#include <chrono>
#include <format>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace fs = std::filesystem;

namespace
{
constexpr const char* kSent = "sent.txt";            // the report was sent (its Sentry event ID)
constexpr const char* kDeclined = "declined.txt";    // the player chose not to send it
constexpr const char* kNote = "note.txt";            // what the player wrote with it
constexpr const char* kOutdated = "outdated.txt";    // written by an older version: not offered
constexpr const char* kMinidump = "minidump.dmp";    // a Windows crash's: sent as Sentry's minidump

std::string ReadText(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    return f ? std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>()) : std::string();
}

bool WriteText(const fs::path& p, const std::string& s)
{
    std::ofstream f(p, std::ios::binary);
    return f && f.write(s.data(), (std::streamsize)s.size());
}

std::string Utf8(const fs::path& p)
{
    auto u = p.u8string();
    return std::string(u.begin(), u.end());
}

// "Label:   value" from report.txt (crash_report.cpp ReportText), or ""
std::string Field(const std::string& text, const std::string& label)
{
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line))
        if (line.rfind(label + ":", 0) == 0)
        {
            std::string v = line.substr(label.size() + 1);
            v.erase(0, v.find_first_not_of(' '));
            while (!v.empty() && (v.back() == '\r' || v.back() == ' ')) v.pop_back();
            return v;
        }
    return {};
}

// The kind from the folder name: <program>_<date>_<time>_<kind>[_<n>]
std::string KindOf(const fs::path& dir)
{
    std::string n = Utf8(dir.filename());
    for (const char* k : { "crash", "fatal", "hang", "unclean", "build", "version", "report" })
        if (n.find(std::string("_") + k) != std::string::npos) return k;
    return "report";
}

fs::path ReportsDir() { return Platform_UserDir() / "crash_reports"; }

// The program version that wrote a report: report.txt's "Program: RecompArch v0.1.4 (...)",
// or for a session that ended without a clean exit, its marker's "version=" line; "" if it
// doesn't say
std::string ReportVersion(const std::string& text)
{
    std::string program = Field(text, "Program");
    if (size_t sp = program.find(' '); sp != std::string::npos)
    {
        std::string v = program.substr(sp + 1);   // "v0.1.4 (RecompArch)"
        return v.substr(0, v.find(' '));
    }
    size_t at = text.find("\nversion=");
    if (at == std::string::npos) return {};
    size_t end = text.find_first_of("\r\n", at + 9);
    return text.substr(at + 9, end == std::string::npos ? std::string::npos : end - at - 9);
}

std::string Dsn()
{
    // SENTRY_DSN: another project, for a test; else the one the program was built with
    if (const char* env = std::getenv("SENTRY_DSN"); env && *env) return env;
    return RECOMP_SENTRY_DSN;
}

// The game ID inside report.txt's "Game: Title (GGTE01 USA, recipe xggte)" or "Title, Game Boy (GB758D6336 World)"
std::string GameIdOf(const std::string& game)
{
    size_t open = game.rfind('(');
    if (open == std::string::npos || game.size() < open + 7) return {};
    // (at least six characters: the launcher's "(none yet: launcher)" keeps the group its reports have)
    const size_t end = game.find_first_of(" ,)", open + 1);
    return game.substr(open + 1, end == std::string::npos ? 6 : std::max<size_t>(end - open - 1, 6));
}

// ---------------------------------------------------------------- the stack trace
// stack.txt (crash_report.cpp StackText) as Sentry's exception with a stack trace and the
// debug_meta that says which file each address is in: Sentry looks up the program's frames in
// the debug files uploaded for its release (tools/sentry_symbols.py). Frames in the game's
// code (a library built on the player's PC, whose symbols are nowhere else) carry the game
// function the report already named. https://develop.sentry.dev/sdk/data-model/event-payloads/stacktrace/
struct StackInfo
{
    sentry_value_t images = sentry_value_new_null();   // debug_meta.images
    sentry_value_t frames = sentry_value_new_null();   // outermost first, as Sentry wants them
    sentry_value_t game = sentry_value_new_null();     // context: frame -> game function
};

std::string Hex0x(const std::string& h) { return "0x" + h; }

StackInfo ReadStack(const std::string& text)
{
    StackInfo si;
    std::vector<sentry_value_t> frames;
    std::istringstream in(text);
    std::string line;
    int n = 0;
    while (std::getline(in, line))
    {
        std::istringstream ls(line);
        std::string kind;
        ls >> kind;
        if (kind == "image")
        {
            std::string type, base, size, codeId, debugId, debugFile, name;
            if (!(ls >> type >> base >> size >> codeId >> debugId >> debugFile >> name)) continue;
            if (sentry_value_is_null(si.images)) si.images = sentry_value_new_list();
            sentry_value_t img = sentry_value_new_object();
            sentry_value_set_by_key(img, "type", sentry_value_new_string(type.c_str()));
            sentry_value_set_by_key(img, "image_addr", sentry_value_new_string(Hex0x(base).c_str()));
            sentry_value_set_by_key(img, "image_size", sentry_value_new_int64((int64_t)std::stoull(size, nullptr, 16)));
            sentry_value_set_by_key(img, "code_file", sentry_value_new_string(name.c_str()));
            if (codeId != "-") sentry_value_set_by_key(img, "code_id", sentry_value_new_string(codeId.c_str()));
            if (debugId != "-") sentry_value_set_by_key(img, "debug_id", sentry_value_new_string(debugId.c_str()));
            if (debugFile != "-") sentry_value_set_by_key(img, "debug_file", sentry_value_new_string(debugFile.c_str()));
            sentry_value_append(si.images, img);
        }
        else if (kind == "frame")
        {
            std::string addr, where, rest;
            if (!(ls >> addr >> where)) continue;
            std::getline(ls, rest);
            sentry_value_t f = sentry_value_new_object();
            sentry_value_set_by_key(f, "instruction_addr", sentry_value_new_string(Hex0x(addr).c_str()));
            if (size_t plus = where.find('+'); plus != std::string::npos && where != "?")
                sentry_value_set_by_key(f, "package", sentry_value_new_string(where.substr(0, plus).c_str()));
            if (size_t eq = rest.find("= "); eq != std::string::npos)
            {
                std::string label = rest.substr(eq + 2);
                sentry_value_set_by_key(f, "function", sentry_value_new_string(("game: " + label).c_str()));
                if (sentry_value_is_null(si.game)) si.game = sentry_value_new_object();
                sentry_value_set_by_key(si.game, std::format("frame {:02}", n).c_str(), sentry_value_new_string(label.c_str()));
            }
            frames.push_back(f);
            n++;
        }
    }
    if (!frames.empty())
    {
        si.frames = sentry_value_new_list();
        for (auto it = frames.rbegin(); it != frames.rend(); ++it) sentry_value_append(si.frames, *it);
    }
    return si;
}

// What before_send puts into the event (sentry-native fills in the debug_meta of the process
// sending it, the hub, whose files and addresses aren't the crashed program's: replaced with
// stack.txt's, or removed when a minidump carries its own)
struct SendExtras
{
    StackInfo stack;
    bool minidump = false;
    std::string kind, what;
};

sentry_value_t BeforeSend(sentry_value_t event, sentry_hint_t*, void* data)
{
    auto& x = *(SendExtras*)data;
    sentry_value_remove_by_key(event, "debug_meta");
    // sentry-native makes up an ID for this installation, keeps it and adds it to every event as its
    // user, which would tie one player's reports together: not sent
    sentry_value_remove_by_key(event, "user");
    if (!x.minidump && !sentry_value_is_null(x.stack.frames))
    {
        sentry_value_t exc = sentry_value_new_exception(x.kind.c_str(), x.what.c_str());
        sentry_value_t st = sentry_value_new_object();
        sentry_value_set_by_key(st, "frames", x.stack.frames);
        x.stack.frames = sentry_value_new_null();   // (owned by the event now)
        sentry_value_set_by_key(exc, "stacktrace", st);
        sentry_value_t mech = sentry_value_new_object();
        sentry_value_set_by_key(mech, "type", sentry_value_new_string("crash_report"));
        sentry_value_set_by_key(mech, "handled", sentry_value_new_bool(0));
        sentry_value_set_by_key(exc, "mechanism", mech);
        sentry_event_add_exception(event, exc);
        if (!sentry_value_is_null(x.stack.images))
        {
            sentry_value_t dm = sentry_value_new_object();
            sentry_value_set_by_key(dm, "images", x.stack.images);
            x.stack.images = sentry_value_new_null();
            sentry_value_set_by_key(event, "debug_meta", dm);
        }
    }
    if (!sentry_value_is_null(x.stack.game))
    {
        sentry_value_t contexts = sentry_value_get_by_key(event, "contexts");
        if (sentry_value_is_null(contexts))
        {
            contexts = sentry_value_new_object();
            sentry_value_set_by_key(event, "contexts", contexts);
        }
        sentry_value_set_by_key(contexts, "game code frames", x.stack.game);
        x.stack.game = sentry_value_new_null();
    }
    return event;
}

#ifndef _WIN32
// Linux sends through this transport, the program's own: Sentry's built-in one would link
// libcurl into the program, which then wouldn't start where libcurl is missing, and the
// program loads libcurl only when it uses the network (platform/linux/http.cpp). Sentry
// hands over each envelope (the event with its attachments); it goes, as Sentry's own
// transports send it, as one POST to the project's envelope endpoint, which the DSN names:
// https://<key>@<host>/<project>  ->  https://<host>/api/<project>/envelope/
// (https://develop.sentry.dev/sdk/data-model/envelopes/ and .../sdk/overview/#authentication)
struct EnvelopeTarget
{
    std::string url, auth;
    bool sent = false;      // the report's envelope was accepted
    std::string error;      // why it wasn't
};

bool ParseDsn(const std::string& dsn, EnvelopeTarget& t)
{
    const std::string scheme = "https://";
    size_t at = dsn.find('@'), slash = dsn.rfind('/');
    if (dsn.rfind(scheme, 0) != 0 || at == std::string::npos || slash == std::string::npos || slash < at) return false;
    std::string key = dsn.substr(scheme.size(), at - scheme.size());
    key = key.substr(0, key.find(':'));   // an old DSN's ":secret" isn't sent
    std::string host = dsn.substr(at + 1, slash - at - 1), project = dsn.substr(slash + 1);
    if (key.empty() || host.empty() || project.empty()) return false;
    t.url = scheme + host + "/api/" + project + "/envelope/";
    t.auth = "X-Sentry-Auth: Sentry sentry_version=7, sentry_key=" + key + ", sentry_client=recomparch/" + g_version;
    return true;
}

void SendEnvelope(sentry_envelope_t* envelope, void* state)
{
    auto& t = *(EnvelopeTarget*)state;
    size_t size = 0;
    char* body = sentry_envelope_serialize(envelope, &size);
    long status = 0;
    std::string error;
    if (!body) error = "the report couldn't be put together";
    else if (Http_Post(t.url, { "Content-Type: application/x-sentry-envelope", t.auth }, body, size, status, error))
        t.sent = true;
    if (!error.empty())
    {
        LOG_WARN("report: sending failed: {}", error);
        t.error = error;
    }
    sentry_free(body);
    sentry_envelope_free(envelope);   // the transport owns each envelope it is given
}
#endif
}   // namespace

bool ReportSend_Available(std::string& why)
{
    if (Dsn().empty())
    {
        why = "this build of the program has nowhere to send reports to";
        return false;
    }
    return true;
}

PendingReport ReportSend_Read(const fs::path& dir)
{
    PendingReport r;
    r.dir = dir;
    r.kind = KindOf(dir);
    std::string text = ReadText(dir / "report.txt");
    r.what = Field(text, "What happened");
    r.game = Field(text, "Game");
    r.when = Field(text, "When");
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(dir, ec); !ec && it != fs::recursive_directory_iterator();
         it.increment(ec))
    {
        if (!it->is_regular_file(ec)) continue;
        std::string rel = Utf8(fs::relative(it->path(), dir, ec));
        std::replace(rel.begin(), rel.end(), '\\', '/');
        if (rel == kSent || rel == kDeclined) continue;
        r.files.push_back(rel);
    }
    std::sort(r.files.begin(), r.files.end());
    return r;
}

std::vector<PendingReport> ReportSend_Pending()
{
    std::vector<PendingReport> out;
    std::error_code ec;
    auto oldest = fs::file_time_type::clock::now() - std::chrono::hours(24 * 14);
    for (auto& e : fs::directory_iterator(ReportsDir(), ec))
    {
        if (!e.is_directory(ec) || KindOf(e.path()) == "report") continue;
        if (fs::exists(e.path() / kSent, ec) || fs::exists(e.path() / kDeclined, ec) || fs::exists(e.path() / kOutdated, ec))
            continue;
        if (!fs::exists(e.path() / "report.txt", ec) || fs::last_write_time(e.path() / "report.txt", ec) < oldest) continue;
        // written by an older version of the program (before an update): not offered, since
        // what it reports may be fixed by now (a report of a problem fixed since came in from a
        // morning's session, sent after the update); if the problem is still there, this
        // version writes a report of its own. Marked, so it isn't looked at again; its folder
        // stays (Open the folder, crash_reports/).
        std::string version = ReportVersion(ReadText(e.path() / "report.txt"));
        if (!version.empty() && version != g_version)
        {
            WriteText(e.path() / kOutdated, "Written by " + version + "; not offered by " + g_version +
                                                " (problems may be fixed since).\n");
            LOG_INFO("report {}: written by {}, not offered (this is {})", Utf8(e.path().filename()), version,
                     (const char*)g_version);
            continue;
        }
        out.push_back(ReportSend_Read(e.path()));
    }
    // newest first (the folder names start with the program and the date and time)
    std::sort(out.begin(), out.end(), [](const PendingReport& a, const PendingReport& b) { return a.dir > b.dir; });
    return out;
}

void ReportSend_Decline(const fs::path& dir)
{
    WriteText(dir / kDeclined, "The player chose not to send this report.\n");
}

fs::path ReportSend_MakeGameReport(const GameRelease& release, const std::string& dataDir)
{
    // the report of a game being played (crash_report.cpp), written on request
    CrashReport_SetGame(release, dataDir);
    return CrashReport_Write("report", std::string("the player's report about ") +
                                           (release.gameInfo ? release.gameInfo->title : release.gameId) +
                                           (release.gameInfo && release.gameInfo->experimental ? " (experimental)" : ""));
}

fs::path ReportSend_MakeBuildReport(const GameRelease& release, const std::string& dataDir, const std::string& message)
{
    // (crash_report.cpp adds the build's log, disc.txt and layout.txt for a "build" report)
    CrashReport_SetGame(release, dataDir);
    return CrashReport_Write("build", "building the game's code failed: " + message);
}

fs::path ReportSend_MakeVersionReport(const GameRelease& release, const std::string& dataDir, const std::string& problem)
{
    CrashReport_SetGame(release, dataDir);
    return CrashReport_Write("version", "a version of the game that isn't supported yet: " + problem);
}

bool ReportSend_Send(const fs::path& dir, const std::string& note, std::string& result)
{
    if (std::string why; !ReportSend_Available(why))
    {
        result = "It can't be sent from here: " + why + ".";
        return false;
    }
    if (!note.empty()) WriteText(dir / kNote, note + "\n");
    PendingReport r = ReportSend_Read(dir);   // (with the note)
    // Whoever wrote the report (an older version knew fewer ways a name can be written): its texts are cleaned
    // now, or stay here. Not the note: the player wrote it for the developers.
    const PrivateNames names = PrivateNames_Here();
    std::erase_if(r.files, [&](const std::string& f) {
        if (f == kNote || f == kMinidump) return false;
        std::string why;
        if (Text_MakePrivateFile(dir / fs::path(std::u8string((const char8_t*)f.c_str())), names, why)) return false;
        LOG_WARN("report {}: {} isn't sent, names couldn't be taken out of it ({})", Utf8(dir.filename()), f, why);
        return true;
    });
    // what the event itself quotes from them, cleaned also when the file couldn't be replaced
    auto cleaned = [&](const char* file) { return Text_MakePrivate(ReadText(dir / file), names); };
    const std::string text = cleaned("report.txt");
    r.what = Field(text, "What happened");
    r.game = Field(text, "Game");

    // Sentry, for this one report only: no crash handler, no sessions, closed right after
    sentry_options_t* o = sentry_options_new();
    sentry_options_set_dsn(o, Dsn().c_str());
    sentry_options_set_release(o, (std::string("recomparch@") + g_version).c_str());
    sentry_options_set_environment(o, std::string(g_version).find("dirty") != std::string::npos ? "development"
                                                                                                    : "production");
    sentry_options_set_auto_session_tracking(o, 0);
    sentry_options_set_shutdown_timeout(o, 15000);
    // the stack trace and the rest of what before_send adds
    SendExtras extras;
    extras.minidump = std::find(r.files.begin(), r.files.end(), kMinidump) != r.files.end();
    // whoever wrote it (an older version left the paths in): cleaned now, or it isn't sent
    if (std::string why; extras.minidump && !Minidump_MakePrivateFile(dir / kMinidump, names, why))
    {
        LOG_WARN("report {}: minidump.dmp isn't sent, paths couldn't be taken out of it ({})", Utf8(dir.filename()), why);
        extras.minidump = false;   // (stack.txt becomes the stack trace instead)
    }
    extras.kind = r.kind;
    extras.what = r.what;
    extras.stack = ReadStack(cleaned("stack.txt"));
    sentry_options_set_before_send(o, BeforeSend, &extras);
    // sentry-native's own folder. When a send doesn't finish it leaves the report in there and sends it
    // along with the next one: the folder older versions used can hold reports not cleaned as above, so it
    // goes and another name is used.
    std::error_code gone;
    fs::remove_all(ReportsDir() / ".sentry", gone);
    const fs::path sentryDir = ReportsDir() / ".sending";
#ifdef _WIN32
    sentry_options_set_database_pathw(o, sentryDir.c_str());
    for (const std::string& f : r.files)
        if (f != kMinidump) sentry_options_add_attachmentw(o, (dir / fs::path(std::u8string((const char8_t*)f.c_str()))).c_str());
#else
    sentry_options_set_database_path(o, sentryDir.string().c_str());
    for (const std::string& f : r.files)
        if (f != kMinidump) sentry_options_add_attachment(o, (dir / f).string().c_str());
    // the program's own transport (above); it sends while sentry_capture_event runs
    EnvelopeTarget target;
    if (!ParseDsn(Dsn(), target))
    {
        sentry_options_free(o);
        result = "It can't be sent from here: the address to send it to isn't valid.";
        return false;
    }
    sentry_transport_t* transport = sentry_transport_new(SendEnvelope);
    sentry_transport_set_state(transport, &target);
    sentry_options_set_transport(o, transport);
#endif
    if (sentry_init(o) != 0)
    {
        result = "Sending couldn't start.";
        return false;
    }

    // a Windows crash's minidump as Sentry's own kind of attachment: Sentry reads the crashed
    // thread's stack from it and looks the program's frames up in its debug files
    if (extras.minidump)
    {
#ifdef _WIN32
        sentry_value_t md = sentry_attachment_from_filew((dir / kMinidump).c_str());
#else
        sentry_value_t md = sentry_attachment_from_file((dir / kMinidump).string().c_str());
#endif
        sentry_attachment_set_type(md, SENTRY_ATTACHMENT_TYPE_MINIDUMP);
        sentry_add_attachment(md);
    }

    // what happened, as the issue's title; grouped by kind, game and where in its code
    std::string gameId = GameIdOf(r.game);
    std::string where = Field(text, "  lr");
    bool crashKind = r.kind == "crash" || r.kind == "fatal";
    sentry_value_t ev = sentry_value_new_message_event(crashKind                                    ? SENTRY_LEVEL_FATAL
                                                       : r.kind == "build"                          ? SENTRY_LEVEL_ERROR
                                                       : r.kind == "report" || r.kind == "version" ? SENTRY_LEVEL_INFO
                                                                                                    : SENTRY_LEVEL_WARNING,
                                                       "report", (r.kind + ": " + r.what).c_str());
    sentry_value_t tags = sentry_value_new_object();
    sentry_value_set_by_key(tags, "kind", sentry_value_new_string(r.kind.c_str()));
    sentry_value_set_by_key(tags, "game_id", sentry_value_new_string(gameId.c_str()));
    sentry_value_set_by_key(tags, "experimental",
                            sentry_value_new_string(r.what.find("(experimental)") != std::string::npos ||
                                                            r.game.find("recipe x") != std::string::npos
                                                        ? "yes"
                                                        : "no"));
    // which version of the game's disc (disc.txt, install/verify.h Install_Fingerprint)
    std::string disc = cleaned("disc.txt");
    if (!disc.empty())
    {
        std::string supported = Field(disc, "Supported");
        sentry_value_set_by_key(tags, "disc_revision", sentry_value_new_string(Field(disc, "Revision").c_str()));
        sentry_value_set_by_key(tags, "disc_supported", sentry_value_new_string(supported.substr(0, supported.find_first_of(" ,(")).c_str()));
    }
    sentry_value_set_by_key(tags, "has_layout", sentry_value_new_string(fs::exists(dir / "layout.txt") ? "yes" : "no"));
    sentry_value_set_by_key(ev, "tags", tags);
    sentry_value_t extra = sentry_value_new_object();
    sentry_value_set_by_key(extra, "game", sentry_value_new_string(r.game.c_str()));
    if (!note.empty()) sentry_value_set_by_key(extra, "note", sentry_value_new_string(note.c_str()));
    sentry_value_set_by_key(ev, "extra", extra);
    sentry_value_t fp = sentry_value_new_list();
    sentry_value_append(fp, sentry_value_new_string(r.kind.c_str()));
    sentry_value_append(fp, sentry_value_new_string(gameId.c_str()));
    // (where in the game's code it happened; a build's or version's: which disc revision, so
    // each version of a disc is one issue)
    std::string third = r.kind == "report" ? ""
                        : r.kind == "build" || r.kind == "version" ? "revision " + Field(disc, "Revision")
                                                                   : where;
    sentry_value_append(fp, sentry_value_new_string(third.c_str()));
    sentry_value_set_by_key(ev, "fingerprint", fp);
    sentry_uuid_t id = sentry_capture_event(ev);
    char idText[37] = {};
    sentry_uuid_as_string(&id, idText);
    sentry_close();   // sends it (waits up to the shutdown timeout)
    for (sentry_value_t v : { extras.stack.images, extras.stack.frames, extras.stack.game })
        sentry_value_decref(v);   // (what before_send didn't hand to the event)

    if (sentry_uuid_is_nil(&id))
    {
        result = "It couldn't be sent.";
        return false;
    }
#ifndef _WIN32
    if (!target.sent)
    {
        result = "It couldn't be sent" + (target.error.empty() ? std::string(".") : ": " + target.error + ".");
        return false;
    }
#endif
    WriteText(dir / kSent, std::string("Sent to the developers; report ID ") + idText + "\n");
    LOG_INFO("report {} sent ({})", Utf8(dir.filename()), std::string_view(idText));   // (char array: libc++ would add its NUL)
    result = std::string("Sent. Thank you! (report ID ") + std::string(idText).substr(0, 8) + ")";
    return true;
}

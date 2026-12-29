// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_update_sign: makes the update keys and signs releases (docs/signed-updates.md).
// The project's owner runs it, on his own PC; the text below is its manual.
#include "signing.h"
#include "platform/utf8_path.h"
#include "sha256.h"

#include <archive.h>
#include <archive_entry.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#ifdef _WIN32
#include <windows.h>
#include <io.h>
#else
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace
{
constexpr const char* kHelp = R"(recomparch_update_sign: the keys for RecompArch's signed updates, and signing a release.

  new-key --out <file> [--spare]
      Makes a new key and asks for a passphrase. The file holds the private key, encrypted: keep it
      to yourself. Prints the public line for runtime/update/update_keys.inc.
  show-key --key <file>
      Prints the public line again (no passphrase needed).
  test-key --key <file>
      Asks for the passphrase and makes a trial signature: tells you a copy still works.
  sign --dir <release folder> --version v1.2.3 --notes <file.md> --key <file>
      Writes <release folder>/recomparch-update.txt, the signed update file to upload with the
      release's other files, then checks it as a player's program would. Also:
      --also-key <file>      a second signature (while keys are being changed; may be repeated)
      --minimum v1.2.0       the smallest allowed version: nothing older is offered again
      --days 400             how long it is valid
      --retire <key id>      the main key with this id is no longer valid (needs the spare key;
                             later releases need it no more)
      --previous <file>      the last release's signed file: its list of changes, its smallest
                             version and the keys it retired carry on
      --previous-key <64 hex digits>
                             the public key that file was signed with, when this version no longer
                             has it (the first release after the keys were changed)
      --commit <40 digits>   the commit it was built from
      --addresses <file>     default: tools/update_addresses.txt under the current folder
      --allow-missing        not every platform's files are there
  renew --file <recomparch-update.txt> --key <file> [--days 400]
      Signs the same release again with a new end date.
  verify --dir <release folder> [--version v1.2.3] [--commit <40 digits>]
      Checks the signed file, and every file it names in the folder, with the keys built into this
      program; with --commit, that it names the commit the release was built from. No key file
      needed. Exit code 0 only when everything is right.
)";

std::string U8(const fs::path& p) { return PathToUtf8(p); }

[[noreturn]] void Fail(const std::string& why)
{
    std::cerr << "FAILED: " << why << "\n";
    std::exit(1);
}

std::string ReadFile(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    if (!f) Fail("cannot read " + U8(p));
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

void WriteFile(const fs::path& p, const std::string& text)
{
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f << text;
    f.close();
    if (!f) Fail("cannot write " + U8(p));
}

std::string FileHash(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    if (!f) Fail("cannot read " + U8(p));
    Sha256 s;
    std::vector<char> buf(1 << 20);
    while (f)
    {
        f.read(buf.data(), (std::streamsize)buf.size());
        s.Add((const uint8_t*)buf.data(), (size_t)f.gcount());
    }
    return s.Hex();
}

// A line typed without being shown (from a pipe: read as it is, for tests)
std::string AskSecret(const std::string& question)
{
    std::cerr << question << ": " << std::flush;
    std::string s;
#ifdef _WIN32
    const HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    DWORD mode = 0;
    const bool console = _isatty(_fileno(stdin)) && GetConsoleMode(in, &mode);
    if (console)
    {
        // (read as UTF-16, kept as UTF-8, so a passphrase with accents is the same on every system)
        SetConsoleMode(in, (mode | ENABLE_LINE_INPUT | ENABLE_PROCESSED_INPUT) & ~(DWORD)ENABLE_ECHO_INPUT);
        wchar_t w[512];
        DWORD n = 0;
        const bool got = ReadConsoleW(in, w, 511, &n, nullptr);
        SetConsoleMode(in, mode);
        std::cerr << "\n";
        if (!got) Fail("nothing was typed");
        while (n && (w[n - 1] == L'\r' || w[n - 1] == L'\n')) n--;
        char u[2048];
        const int len = n ? WideCharToMultiByte(CP_UTF8, 0, w, (int)n, u, sizeof(u), nullptr, nullptr) : 0;
        SecureZeroMemory(w, sizeof(w));
        s.assign(u, (size_t)len);
        SecureZeroMemory(u, sizeof(u));
        return s;
    }
    std::getline(std::cin, s);
#else
    termios old{};
    const bool console = isatty(STDIN_FILENO) && tcgetattr(STDIN_FILENO, &old) == 0;
    if (console)
    {
        termios quiet = old;
        quiet.c_lflag &= ~(tcflag_t)ECHO;
        tcsetattr(STDIN_FILENO, TCSAFLUSH, &quiet);
    }
    std::getline(std::cin, s);
    if (console)
    {
        tcsetattr(STDIN_FILENO, TCSAFLUSH, &old);
        std::cerr << "\n";
    }
#endif
    if (!s.empty() && s.back() == '\r') s.pop_back();
    return s;
}

void Open(const fs::path& file, signing::PrivateKey& key)
{
    std::string error;
    const std::string text = ReadFile(file);
    signing::KeyFileInfo info;
    if (!signing::ReadKeyInfo(text, info, error)) Fail(U8(file) + ": " + error);
    if (!signing::OpenKeyFile(text, AskSecret("Passphrase of " + U8(file.filename())), key, error)) Fail(U8(file) + ": " + error);
}

void PrintPublic(const std::string& hex, bool spare)
{
    update::PublicKey k;
    update::KeyFromHex(hex, spare, k);
    std::cout << "The public line, for runtime/update/update_keys.inc (this one is no secret):\n\n    { \"" << hex << "\", "
              << (spare ? "true" : "false") << " },   // " << (spare ? "spare" : "main") << ", id " << k.id << "\n\n";
}

// --name value pairs; a name that isn't in `known` ends the program
struct Args
{
    std::multimap<std::string, std::string> values;
    std::set<std::string> flags;

    Args(int argc, char** argv, const std::set<std::string>& known, const std::set<std::string>& knownFlags)
    {
        for (int i = 2; i < argc; i++)
        {
            const std::string a = argv[i];
            if (knownFlags.count(a)) flags.insert(a);
            else if (known.count(a) && i + 1 < argc) values.emplace(a, argv[++i]);
            else Fail("don't know what to do with " + a + " (--help shows the manual)");
        }
    }
    std::string Get(const std::string& name, const std::string& def = "") const
    {
        auto it = values.find(name);
        return it == values.end() ? def : it->second;
    }
    std::string Need(const std::string& name) const
    {
        if (!values.count(name)) Fail(name + " is missing (--help shows the manual)");
        return Get(name);
    }
};

uint64_t Days(const Args& a)
{
    const std::string s = a.Get("--days", "400");
    const int n = s.size() <= 5 && s.find_first_not_of("0123456789") == std::string::npos ? std::atoi(s.c_str()) : 0;
    if (n < 1 || n > 3650) Fail("--days takes 1 to 3650");
    return (uint64_t)n * 24 * 3600;
}

std::vector<update::Address> ReadAddresses(const fs::path& file)
{
    std::vector<update::Address> out;
    std::istringstream in(ReadFile(file));
    std::string line;
    while (std::getline(in, line))
    {
        std::istringstream words(line);
        std::string kind, url, more;
        if (!(words >> kind) || kind[0] == '#') continue;
        if (!(words >> url) || (words >> more) || (kind != "github" && kind != "static") || !update::AddressAllowed(url))
            Fail("this line of " + U8(file) + " can't be used: " + line);
        out.push_back({ kind == "github" ? update::Address::Kind::GitHub : update::Address::Kind::Static, url });
    }
    if (out.empty()) Fail(U8(file) + " lists no address");
    return out;
}

// One of the release's own lists (tools/make_update_files.py): it must be of this version. Its
// time of packaging.
uint64_t CheckList(const fs::path& file, const std::string& version)
{
    const nlohmann::json j = nlohmann::json::parse(ReadFile(file), nullptr, false);
    if (!j.is_object() || !j.contains("version") || j.at("version") != version || !j.contains("files") || !j.at("files").is_array() ||
        j.at("files").empty())
        Fail(U8(file) + " isn't a list of files of " + version);
    if (!j.contains("built") || !j.at("built").is_number_unsigned()) Fail(U8(file) + " doesn't say when it was made (an old make_update_files.py?)");
    return j.at("built").get<uint64_t>();
}

// The updater takes the listed files out of the zip, so the zip must hold every one of them as the
// list says (a zip left from another packaging would make every player's update fail)
void CheckZip(const fs::path& zip, const fs::path& list)
{
    std::map<std::string, std::pair<uint64_t, std::string>> want;   // path -> size, SHA-256
    const nlohmann::json listed = nlohmann::json::parse(ReadFile(list));   // (CheckList has read it before)
    for (const auto& f : listed.at("files"))
        want[f.value("path", "")] = { f.value("size", (uint64_t)0), f.value("sha256", "") };
    archive* a = archive_read_new();
    archive_read_support_format_zip(a);
#ifdef _WIN32
    const int opened = archive_read_open_filename_w(a, zip.c_str(), 1 << 20);
#else
    const int opened = archive_read_open_filename(a, zip.c_str(), 1 << 20);
#endif
    if (opened != ARCHIVE_OK) Fail(U8(zip) + " can't be opened as a zip");
    archive_entry* e = nullptr;
    int r = 0;
    while ((r = archive_read_next_header(a, &e)) == ARCHIVE_OK || r == ARCHIVE_WARN)
    {
        const char* raw = archive_entry_pathname_utf8(e);
        const std::string name = raw ? raw : "";
        const size_t slash = name.find('/');
        const auto it = slash == std::string::npos ? want.end() : want.find(name.substr(slash + 1));   // (without the top folder)
        if (it == want.end()) continue;
        Sha256 s;
        uint64_t size = 0;
        std::vector<char> buf(1 << 20);
        la_ssize_t n = 0;
        while (size <= it->second.first && (n = archive_read_data(a, buf.data(), buf.size())) > 0)
        {
            s.Add((const uint8_t*)buf.data(), (size_t)n);
            size += (uint64_t)n;
        }
        if (n < 0 || size != it->second.first || s.Hex() != it->second.second)
            Fail(it->first + " in " + U8(zip.filename()) + " isn't the file in " + U8(list.filename()) + ": package the release again");
        want.erase(it);
    }
    archive_read_free(a);
    if (r != ARCHIVE_EOF) Fail(U8(zip) + " is damaged");
    if (!want.empty()) Fail(U8(zip.filename()) + " doesn't have " + want.begin()->first + " of " + U8(list.filename()) + ": package the release again");
}

// Checks a signed file with the built-in keys, and the files it names in dir ("": only itself)
update::Manifest Verify(const fs::path& signedFile, const fs::path& dir, const std::string& version)
{
    if (update::BuiltInKeys().empty()) Fail("this build has no public keys in it yet (runtime/update/update_keys.inc)");
    update::Opened o;
    update::Manifest m;
    std::string error;
    if (update::OpenSigned(ReadFile(signedFile), update::BuiltInKeys(), {}, o, error) != update::Check::Good)
        Fail(U8(signedFile) + ": " + error);
    if (!update::ParseManifest(o.payload, m, error)) Fail(U8(signedFile) + ": " + error);
    if (m.expires <= (uint64_t)std::time(nullptr)) Fail(U8(signedFile) + " is no longer valid");
    if (!version.empty() && m.version != version) Fail(U8(signedFile) + " is for " + m.version + ", not " + version);
    if (!dir.empty())
        for (const update::FileRecord& f : m.files)
        {
            std::error_code ec;
            if (fs::file_size(dir / PathFromUtf8(f.name), ec) != f.size || ec || FileHash(dir / PathFromUtf8(f.name)) != f.sha256)
                Fail(f.name + " is missing or not the file that was signed");
            std::cout << "  right: " << f.name << "\n";
        }
    std::cout << m.version << ", number " << m.sequence << ", signed by";
    for (const std::string& s : o.signers) std::cout << " " << s;
    std::cout << (o.bySpare ? " (spare)" : "") << ", smallest version " << m.minimum << ", valid for "
              << (m.expires - (uint64_t)std::time(nullptr)) / 86400 << " more days, " << m.addresses.size() << " address(es)\n";
    return m;
}

// Signs, writes and checks. Every key must be one this build knows, or players couldn't use it.
// retiring: a key is retired now, which players' programs believe only from the spare. A key an
// earlier release retired stays in the list, but they know that already.
void SignAndWrite(const update::Manifest& m, const std::vector<fs::path>& keyFiles, const fs::path& out, const fs::path& dir, bool retiring)
{
    const std::string payload = update::WriteManifest(m);
    std::string error;
    update::Manifest again;
    if (!update::ParseManifest(payload, again, error)) Fail("the update file would make no sense: " + error);
    std::vector<update::Signature> signatures;
    bool known = false, spare = false;
    for (const fs::path& f : keyFiles)
    {
        signing::PrivateKey key;
        Open(f, key);
        if (std::find(m.retired.begin(), m.retired.end(), key.Id()) != m.retired.end())
            Fail(U8(f.filename()) + " is a retired key: players' programs don't believe it any more");
        for (const update::PublicKey& k : update::BuiltInKeys())
            if (k.id == key.Id() && k.bytes == key.publicKey)
            {
                known = true;
                spare = spare || k.spare;
            }
        signatures.push_back(signing::Sign(payload, key));
    }
    if (!known)
        Fail("none of these keys is in this build (runtime/update/update_keys.inc): the release's own program "
             "wouldn't accept the file. Compare that file with show-key");
    if (retiring && !spare) Fail("--retire needs the spare key");
    if (!m.retired.empty() && !spare)
        std::cout << "  note: programs from before the main key was changed don't know the new one. While there are some, sign with\n"
                     "  the spare too (--also-key), or they are told that the update information can't be trusted.\n";
    const std::string text = update::WriteSigned(payload, signatures);
    if (text.size() > update::kMaxSignedFile) Fail("the update file would be too large: shorten the notes");
    WriteFile(out, text);
    std::cout << "written: " << U8(out) << "\n";
    Verify(out, dir, m.version);
}

int NewKey(const Args& a)
{
    const fs::path out = PathFromUtf8(a.Need("--out"));
    if (fs::exists(out)) Fail(U8(out) + " exists already: a key is never written over");
    std::cerr << "Choose a passphrase: at least 16 characters, for example five or six random words. Without it the key\n"
                 "can't be used, by nobody: write it down and keep it apart from the file.\n";
    const std::string pass = AskSecret("Passphrase");
    if (pass.size() < 16) Fail("too short: at least 16 characters");
    if (AskSecret("Once more") != pass) Fail("the two weren't the same");
    signing::PrivateKey key;
    signing::NewKey(a.flags.count("--spare") != 0, key);
    const std::string text = signing::WriteKeyFile(key, pass);
    if (text.empty()) Fail("not enough free memory (256 MB are needed)");
    WriteFile(out, text);
#ifndef _WIN32
    chmod(out.c_str(), 0600);
#endif
    signing::PrivateKey check;
    std::string error;
    if (!signing::OpenKeyFile(ReadFile(out), pass, check, error)) Fail("the file doesn't open again: " + error);
    std::cout << "\nThe private key is in " << U8(out) << ". Copy it to two USB sticks; never send it to anyone.\n\n";
    PrintPublic(update::ToHex(key.publicKey.data(), key.publicKey.size()), key.spare);
    return 0;
}

int SignRelease(const Args& a)
{
    const fs::path dir = PathFromUtf8(a.Need("--dir"));
    update::Manifest m;
    m.version = a.Need("--version");
    std::array<int, 3> v{};
    if (!update::ParseVersion(m.version, v)) Fail("--version takes a version like v1.2.3");
    if (update::BuiltInKeys().empty()) Fail("this build has no public keys in it yet (runtime/update/update_keys.inc)");
    // the number: the time, so it always grows without anyone keeping count
    m.created = m.sequence = (uint64_t)std::time(nullptr);
    m.expires = m.created + Days(a);
    m.commit = a.Get("--commit");
    m.title = "RecompArch " + m.version;
    m.page = "https://github.com/Flankrat/RecompArch/releases/tag/" + m.version;
    m.addresses = ReadAddresses(PathFromUtf8(a.Get("--addresses", "tools/update_addresses.txt")));
    m.changes.push_back({ m.version, ReadFile(PathFromUtf8(a.Need("--notes"))) });
    m.minimum = a.Get("--minimum");
    if (const std::string file = a.Get("--previous"); !file.empty())
    {
        // (its signature is checked too: what it says goes into what is signed now)
        update::Opened o;
        update::Manifest old;
        std::string error;
        std::vector<update::PublicKey> keys = update::BuiltInKeys();
        if (a.values.count("--previous-key"))
        {
            update::PublicKey k;
            if (!update::KeyFromHex(a.Get("--previous-key"), false, k)) Fail("--previous-key takes the 64 hex digits of a public key");
            keys.push_back(k);
        }
        const update::Check check = update::OpenSigned(ReadFile(PathFromUtf8(file)), keys, {}, o, error);
        if (check == update::Check::UnknownKey)
            error += ". If the keys were changed since, give the old public one with --previous-key (it is in that version's update_keys.inc)";
        if (check != update::Check::Good || !update::ParseManifest(o.payload, old, error)) Fail(file + ": " + error);
        if (old.sequence >= m.sequence) Fail("the last file was signed in the future: check this PC's date");
        if (m.minimum.empty()) m.minimum = old.minimum;
        m.retired = old.retired;
        for (const update::Change& c : old.changes)
            if (c.version != m.version && m.changes.size() < 30) m.changes.push_back(c);
    }
    if (m.minimum.empty()) m.minimum = "v0.0.0";
    for (auto [it, end] = a.values.equal_range("--retire"); it != end; ++it)
    {
        bool main = false;
        for (const update::PublicKey& k : update::BuiltInKeys()) main = main || (k.id == it->second && !k.spare);
        if (!main) Fail("--retire " + it->second + ": this build has no main key with that id (show-key prints it)");
        m.retired.push_back(it->second);
    }

    const std::string base = "RecompArch-" + m.version;
    struct
    {
        const char *platform, *kind, *suffix, *list;
    } const wanted[] = {
        { "windows-x64", "list", "-windows-x64-files.json", nullptr },
        { "windows-x64", "zip", "-windows-x64.zip", "-windows-x64-files.json" },
        { "linux-x86_64", "list", "-linux-x86_64-files.json", nullptr },
        { "linux-x86_64", "zip", "-linux-x86_64-update.zip", "-linux-x86_64-files.json" },
        { "linux-x86_64", "download", "-linux-x86_64.tar.xz", "-linux-x86_64-files.json" },
        { "android-arm64", "apk", "-android-arm64.apk", "" },
    };
    for (const auto& w : wanted)
    {
        update::FileRecord f;
        f.platform = w.platform;
        f.kind = w.kind;
        f.name = base + w.suffix;
        const fs::path p = dir / PathFromUtf8(f.name);
        std::error_code ec;
        f.size = fs::file_size(p, ec);
        if (ec)
        {
            if (!a.flags.count("--allow-missing")) Fail(U8(p) + " is missing");
            std::cout << "  not there: " << f.name << "\n";
            continue;
        }
        // (the APK has no list: Android compares its hash, no time is needed)
        const std::string list = w.list ? w.list : w.suffix;
        f.built = list.empty() ? m.created : CheckList(dir / PathFromUtf8(base + list), m.version);
        f.sha256 = FileHash(p);
        if (f.kind == "zip") CheckZip(p, dir / PathFromUtf8(base + list));
        m.files.push_back(f);
    }
    std::vector<fs::path> keys = { PathFromUtf8(a.Need("--key")) };
    for (auto [it, end] = a.values.equal_range("--also-key"); it != end; ++it) keys.push_back(PathFromUtf8(it->second));
    SignAndWrite(m, keys, dir / update::kSignedFileName, dir, a.values.count("--retire") != 0);
    return 0;
}

int Renew(const Args& a)
{
    const fs::path file = PathFromUtf8(a.Need("--file"));
    update::Opened o;
    update::Manifest m;
    std::string error;
    if (update::OpenSigned(ReadFile(file), update::BuiltInKeys(), {}, o, error) != update::Check::Good ||
        !update::ParseManifest(o.payload, m, error))
        Fail(U8(file) + ": " + error);
    const uint64_t now = (uint64_t)std::time(nullptr);
    if (now <= m.sequence) Fail("it was signed in the future: check this PC's date");
    m.sequence = m.created = now;
    m.expires = now + Days(a);
    if (a.values.count("--addresses")) m.addresses = ReadAddresses(PathFromUtf8(a.Get("--addresses")));
    std::vector<fs::path> keys = { PathFromUtf8(a.Need("--key")) };
    for (auto [it, end] = a.values.equal_range("--also-key"); it != end; ++it) keys.push_back(PathFromUtf8(it->second));
    SignAndWrite(m, keys, file, {}, false);
    return 0;
}

int ShowKey(const Args& a)
{
    signing::KeyFileInfo info;
    std::string error;
    if (!signing::ReadKeyInfo(ReadFile(PathFromUtf8(a.Need("--key"))), info, error)) Fail(error);
    PrintPublic(info.publicHex, info.spare);
    bool found = false;
    for (const update::PublicKey& k : update::BuiltInKeys())
        found = found || (update::ToHex(k.bytes.data(), k.bytes.size()) == info.publicHex && k.spare == info.spare);
    std::cout << "In this build's update_keys.inc: " << (found ? "yes" : "NO") << "\n";
    return 0;
}

int TestKey(const Args& a)
{
    signing::PrivateKey key;
    Open(PathFromUtf8(a.Need("--key")), key);
    const std::string trial = "a trial, not an update file";
    const std::string text = update::WriteSigned(trial, { signing::Sign(trial, key) });
    update::PublicKey k;
    update::KeyFromHex(update::ToHex(key.publicKey.data(), key.publicKey.size()), key.spare, k);
    update::Opened o;
    std::string error;
    if (update::OpenSigned(text, { k }, {}, o, error) != update::Check::Good) Fail("the trial signature is wrong: " + error);
    std::cout << "This copy works (" << (key.spare ? "spare" : "main") << " key, id " << k.id << ").\n";
    return 0;
}
}   // namespace

int main(int argc, char** argv)
{
    const std::string what = argc > 1 ? argv[1] : "--help";
    if (what == "--help" || what == "-h" || what == "help")
    {
        std::cout << kHelp;
        return 0;
    }
    if (what == "new-key") return NewKey(Args(argc, argv, { "--out" }, { "--spare" }));
    if (what == "show-key") return ShowKey(Args(argc, argv, { "--key" }, {}));
    if (what == "test-key") return TestKey(Args(argc, argv, { "--key" }, {}));
    if (what == "sign")
        return SignRelease(Args(argc, argv,
                                { "--dir", "--version", "--notes", "--key", "--also-key", "--minimum", "--days", "--retire", "--previous",
                                  "--previous-key",
                                  "--commit", "--addresses" },
                                { "--allow-missing" }));
    if (what == "renew") return Renew(Args(argc, argv, { "--file", "--key", "--also-key", "--days", "--addresses" }, {}));
    if (what == "verify")
    {
        const Args a(argc, argv, { "--dir", "--version", "--commit" }, {});
        const fs::path dir = PathFromUtf8(a.Need("--dir"));
        const update::Manifest m = Verify(dir / update::kSignedFileName, dir, a.Get("--version"));
        if (a.values.count("--commit") && m.commit != a.Get("--commit"))
            Fail("it was signed for the commit " + (m.commit.empty() ? "(none)" : m.commit) + ", not " + a.Get("--commit") + ": sign it again");
        return 0;
    }
    Fail("don't know \"" + what + "\" (--help shows the manual)");
}

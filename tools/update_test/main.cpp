// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_update_test: signed updates (docs/signed-updates.md) and the hub's updater behind them.
//   - the signed file: Ed25519 against RFC 8032's own test values, every way of damaging it
//   - which answer is believed (runtime/update/check.h), with made-up addresses
//   - the owner's key file (tools/update_sign/signing.h)
//   - runtime/ui/updater.cpp as it is, from the check to the files in place: a made-up internet
//     (the Http_ functions below) whose addresses can be down, cut downloads or change files, a
//     made-up installed program in a temporary folder, and the real RecompArch-Updater
//   - an update cut off after every single step, and cut off again while it is being finished: hundreds of
//     made-up ones in this process (cuts.cpp), and some with the real RecompArch-Updater
// Every key is made at the start of the run and forgotten at its end: none is in the repository.
// Usage: recomparch_update_test [path of RecompArch-Updater]   (without it that last step is left out)
#include "../update_sign/signing.h"
#include "log.h"
#include "net/http.h"
#include "platform/platform.h"
#include "ui/updater.h"
#include "update/apply.h"
#include "platform/utf8_path.h"
#include "update/check.h"
#include "version.h"

#include <monocypher-ed25519.h>

#include <chrono>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <set>
#include <thread>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;
using namespace update;

extern const char g_version[] = "v1.0.0";
extern const char g_versionCommit[] = "1111111111111111111111111111111111111111";

namespace
{
int s_failed = 0, s_checks = 0;
#define CHECK(x) Expect((x), #x, __LINE__)
bool Expect(bool ok, const char* what, int line)
{
    s_checks++;
    if (!ok)
    {
        s_failed++;
        std::printf("FAILED line %d: %s\n", line, what);
    }
    return ok;
}

std::vector<PublicKey> s_keys;   // what BuiltInKeys gives
fs::path s_root;                 // the made-up program's folder

// ---- the made-up internet
struct Page
{
    std::string body;
    bool cut = false;   // the connection ends halfway
};
std::map<std::string, Page> s_web;
std::set<std::string> s_down;             // address beginnings that don't answer
std::vector<std::string> s_asked;         // every address asked for
uint64_t s_mostAsked = 0;                 // the size limit of the last whole download

const Page* Get(const std::string& url, std::string& error)
{
    s_asked.push_back(url);
    for (const std::string& d : s_down)
        if (url.starts_with(d))
        {
            error = "cannot connect";
            return nullptr;
        }
    auto it = s_web.find(url);
    if (it == s_web.end()) error = "the server answered 404";
    return it == s_web.end() ? nullptr : &it->second;
}
bool AskedFor(const std::string& start)
{
    return std::any_of(s_asked.begin(), s_asked.end(), [&](const std::string& u) { return u.starts_with(start); });
}
}   // namespace

const std::vector<PublicKey>& update::BuiltInKeys() { return s_keys; }

// ---- what updater.cpp needs of the program
void Log_Write(int level, const std::string& text)
{
    if (level > 1 && getenv("UPDATE_TEST_LOG")) std::printf("    log: %s\n", text.c_str());
}
fs::path Platform_ExeDir() { return s_root; }
fs::path Platform_UserDir() { return s_root; }
fs::path Platform_ExePath() { return s_root / "RecompArch"; }
struct Ended {};
void Platform_ExitProcess(int) { throw Ended(); }   // (the test goes on)
std::vector<std::string> s_started;
extern update::Lock g_updateLock;   // ui/updater.cpp
std::pair<int, int> TestCuts();       // cuts.cpp
bool Platform_ExecProgram(const fs::path& target, const std::vector<std::string>& args, const fs::path&, std::string&)
{
    s_started = args;
    s_started.insert(s_started.begin(), target.string());
    for (size_t i = 0; i + 1 < s_started.size(); i++)   // (this process goes on, and the updater would wait for its end)
        if (s_started[i] == "--pid") s_started[i + 1] = "999999999";
    g_updateLock.Drop();
    return true;
}
bool Http_Get(const std::string& url, std::string& body, std::string& error, HttpProgress*)
{
    const Page* p = Get(url, error);
    if (!p) return false;
    body = p->cut ? p->body.substr(0, p->body.size() / 2) : p->body;
    if (p->cut) error = "the connection was cut";
    return !p->cut;
}
bool Http_GetRange(const std::string& url, uint64_t first, uint64_t last, std::string& body, std::string& error, HttpProgress* progress)
{
    const Page* p = Get(url, error);
    if (!p) return false;
    if (last >= p->body.size() || (p->cut && first < p->body.size() / 2))
    {
        error = "the connection was cut";
        return false;
    }
    body += p->body.substr(first, last - first + 1);
    if (progress) progress->done += last - first + 1;
    return true;
}
bool Http_Download(const std::string& url, const fs::path& file, std::string& error, HttpProgress*, uint64_t maxBytes)
{
    std::string body;
    if (!Http_Get(url, body, error, nullptr)) return false;
    s_mostAsked = maxBytes;
    if (body.size() > maxBytes)
    {
        error = "the file is too large";
        return false;
    }
    std::ofstream(file, std::ios::binary) << body;
    return true;
}

namespace
{
signing::PrivateKey s_main, s_spare, s_stranger;
const uint64_t kNow = (uint64_t)std::time(nullptr);
constexpr uint64_t kDay = 24 * 3600;
const std::string kGitHub = "https://github.com/Flankrat/RecompArch";
const std::string kGitHubApi = "https://api.github.com/repos/Flankrat/RecompArch/releases?per_page=20";
const std::string kSecond = "https://updates.example.org/recomparch";

PublicKey Public(const signing::PrivateKey& k)
{
    PublicKey p;
    KeyFromHex(ToHex(k.publicKey.data(), 32), k.spare, p);
    return p;
}

Manifest Sample(const std::string& version = "v1.1.0", uint64_t sequence = kNow - 100)
{
    Manifest m;
    m.sequence = sequence;
    m.version = version;
    m.minimum = "v0.9.0";
    m.created = kNow - kDay;
    m.expires = kNow + 300 * kDay;
    m.title = "RecompArch " + version;
    m.page = kGitHub + "/releases/tag/" + version;
    m.changes = { { version, "## New in " + version.substr(1) + "\nthings" }, { "v1.0.0", "old things" } };
    m.addresses = { { Address::Kind::GitHub, kGitHub }, { Address::Kind::Static, kSecond } };
    m.files = { { "windows-x64", "list", "a.json", 10, std::string(64, 'a'), kNow - 200 } };
    return m;
}

std::string Signed(const std::string& payload, const std::vector<const signing::PrivateKey*>& keys)
{
    std::vector<Signature> s;
    for (const auto* k : keys) s.push_back(signing::Sign(payload, *k));
    return WriteSigned(payload, s);
}
std::string Signed(const Manifest& m, const std::vector<const signing::PrivateKey*>& keys = { &s_main })
{
    return Signed(WriteManifest(m), keys);
}

std::string s_error;
Check Open(const std::string& text, const std::vector<std::string>& retired = {})
{
    Opened o;
    return OpenSigned(text, s_keys, retired, o, s_error);
}

// ---------------------------------------------------------------- the signed file
void TestEd25519()
{
    // RFC 8032, 7.1, tests 1 to 3: public key, message, signature
    const struct { const char *key, *message, *signature; } kRfc[] = {
        { "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a", "",
          "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b" },
        { "3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c", "72",
          "92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00" },
        { "fc51cd8e6218a1a38da47ed00230f0580816ed13ba3303ac5deb911548908025", "af82",
          "6291d657deec24024827e69c3abe01a30ce548a284743a445e3680d7db5ac3ac18ff9b538d16f290ae67f760984dc6594a7c15e9716ed28dc027beceea1ec40a" },
    };
    for (const auto& t : kRfc)
    {
        uint8_t key[32], sig[64], message[4];
        const size_t n = std::string(t.message).size() / 2;
        CHECK(FromHex(t.key, key, 32) && FromHex(t.signature, sig, 64) && FromHex(t.message, message, n));
        CHECK(crypto_ed25519_check(sig, key, message, n) == 0);
        sig[5] ^= 1;
        CHECK(crypto_ed25519_check(sig, key, message, n) != 0);
    }
    CHECK(Sha256Hex("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
}

void TestSignedFile()
{
    const std::string good = Signed(Sample());
    CHECK(Open(good) == Check::Good);
    // every single byte of the file matters: changed, it is never accepted
    int accepted = 0;
    for (size_t i = 0; i < good.size(); i++)
    {
        std::string bad = good;
        bad[i] ^= 1;
        accepted += Open(bad) == Check::Good;
    }
    CHECK(accepted == 0);
    // cut anywhere, or with something added
    accepted = 0;
    for (size_t i = 0; i < good.size(); i++) accepted += Open(good.substr(0, i)) == Check::Good;
    CHECK(accepted == 0);
    CHECK(Open(good + " ") == Check::WrongSignature);
    CHECK(Open("") == Check::NotSigned && Open("<html>404</html>") == Check::NotSigned);
    CHECK(Open(WriteManifest(Sample())) == Check::NotSigned);                // the manifest alone
    CHECK(Open(Signed(Sample(), {})) == Check::NotSigned);                   // no signature lines
    CHECK(Open(good + std::string(kMaxSignedFile, ' ')) == Check::NotSigned);   // too large
    // (Windows line ends: a file some tool rewrote on the way)
    std::string crlf;
    for (char c : good) crlf += c == '\n' ? "\r\n" : std::string(1, c);
    CHECK(Open(crlf) == Check::NotSigned);
    // keys
    CHECK(Open(Signed(Sample(), { &s_stranger })) == Check::UnknownKey);
    CHECK(Open(Signed(Sample(), { &s_spare })) == Check::Good);
    CHECK(Open(Signed(Sample(), { &s_stranger, &s_main })) == Check::Good);   // a key newer than this program, and ours
    CHECK(Open(good, { s_main.Id() }) == Check::UnknownKey);                  // retired
    CHECK(Open(Signed(Sample(), { &s_main, &s_spare }), { s_main.Id() }) == Check::Good);
    CHECK(Open(Signed(Sample(), { &s_main, &s_main })) == Check::NotSigned);  // the same key twice
    // a stranger's signature under our key's id
    const std::string payload = WriteManifest(Sample());
    Signature forged = signing::Sign(payload, s_stranger);
    forged.keyId = s_main.Id();
    CHECK(Open(WriteSigned(payload, { forged })) == Check::WrongSignature);
    CHECK(Open(WriteSigned(payload, { signing::Sign(payload, s_spare), forged })) == Check::WrongSignature);
    // a signature over the manifest without the fixed words in front isn't one of ours
    Signature bare;
    bare.keyId = s_main.Id();
    crypto_ed25519_sign(bare.bytes.data(), s_main.secret.data(), (const uint8_t*)payload.data(), payload.size());
    CHECK(Open(WriteSigned(payload, { bare })) == Check::WrongSignature);
}

void TestManifest()
{
    Manifest m = Sample(), back;
    std::string error;
    m.retired = { std::string(16, '0') };
    CHECK(ParseManifest(WriteManifest(m), back, error));
    CHECK(WriteManifest(back) == WriteManifest(m));
    CHECK(back.addresses == m.addresses && back.retired == m.retired && back.changes.size() == 2 && back.files.size() == 1);
    const std::function<void(Manifest&)> kBad[] = {
        [](Manifest& x) { x.sequence = 0; },
        [](Manifest& x) { x.version = "1.1.0"; },
        [](Manifest& x) { x.version = "v1.1"; },
        [](Manifest& x) { x.version = "v1.1.9999999"; },
        [](Manifest& x) { x.minimum = ""; },
        [](Manifest& x) { x.minimum = "v2.0.0"; },   // above its own version
        [](Manifest& x) { x.expires = x.created; },
        [](Manifest& x) { x.expires = ~0ull; },
        [](Manifest& x) { x.commit = "main"; },
        [](Manifest& x) { x.page = "http://example.org"; },
        [](Manifest& x) { x.files.clear(); },
        [](Manifest& x) { x.files[0].name = "../a.zip"; },
        [](Manifest& x) { x.files[0].name = "a/b.zip"; },
        [](Manifest& x) { x.files[0].name = "a b.zip"; },
        [](Manifest& x) { x.files[0].size = 0; },
        [](Manifest& x) { x.files[0].sha256 = "ab"; },
        [](Manifest& x) { x.files.push_back(x.files[0]); },
        [](Manifest& x) { x.addresses[1].url = "http://example.org/x"; },
        [](Manifest& x) { x.addresses[1].url = "file:/etc"; },
        [](Manifest& x) { x.retired = { "xyz" }; },
    };
    for (const auto& change : kBad)
    {
        Manifest x = Sample();
        change(x);
        CHECK(!ParseManifest(WriteManifest(x), back, error) && !error.empty());
    }
    for (const char* text : { "", "[]", "{", "{}", "{\"format\":2}", "{\"format\":\"1\"}", "null" }) CHECK(!ParseManifest(text, back, error));
    for (const char* url : { "https://github.com/a/b", "https://x.example.org" }) CHECK(AddressAllowed(url));
    for (const char* url : { "", "https://", "http://x.org", "https://x.org/", "https://localhost/x", "https://u@x.org", "https://x.org:8/a",
                             "https://x.org/../a", "https://x.org//a", "https://x.org/a?b", "https://x.org/a b", "HTTPS://x.org", "file:/x" })
        CHECK(!AddressAllowed(url));
}

// ---------------------------------------------------------------- which answer is believed
Answer Said(const std::string& text, const std::string& url = kSecond) { return { { Address::Kind::Static, url }, true, text, "" }; }
Answer Down(const std::string& url = kSecond) { return { { Address::Kind::Static, url }, false, "", "cannot connect" }; }

void TestDecide()
{
    const State none;
    // one good answer; what is remembered
    Decision d = Decide({ Said(Signed(Sample())) }, s_keys, none, kNow);
    CHECK(d.outcome == Outcome::Good && d.manifest.version == "v1.1.0" && d.message.empty());
    CHECK(d.state.sequence == kNow - 100 && d.state.minimum == "v0.9.0" && d.state.addresses.size() == 2);
    const State seen = d.state;
    // the same again is good; an older one is not, however well signed
    CHECK(Decide({ Said(Signed(Sample())) }, s_keys, seen, kNow).outcome == Outcome::Good);
    d = Decide({ Said(Signed(Sample("v1.0.5", kNow - 5000))) }, s_keys, seen, kNow);
    CHECK(d.outcome == Outcome::Old && d.state.sequence == seen.sequence);
    // signed later, but for a version below the smallest one allowed before
    State high = seen;
    high.minimum = "v1.1.0";
    CHECK(Decide({ Said(Signed(Sample("v1.0.9", kNow - 50))) }, s_keys, high, kNow).outcome == Outcome::Old);
    // the smallest version only ever goes up, whatever a later file says
    d = Decide({ Said(Signed(Sample("v1.2.0", kNow - 50))) }, s_keys, high, kNow);
    CHECK(d.outcome == Outcome::Good && d.state.minimum == "v1.1.0");
    // nobody there; nobody trusted; one of each
    CHECK(Decide({ Down(), Down() }, s_keys, seen, kNow).outcome == Outcome::Unreachable);
    CHECK(Decide({}, s_keys, seen, kNow).outcome == Outcome::Unreachable);
    d = Decide({ Down(), Said(Signed(Sample(), { &s_stranger })) }, s_keys, seen, kNow);
    CHECK(d.outcome == Outcome::NotTrusted && d.state.sequence == seen.sequence && d.manifest.version.empty());
    d = Decide({ Said(Signed(Sample("v9.0.0", kNow), { &s_stranger }), "https://bad.example.org"), Down(), Said(Signed(Sample())) }, s_keys, none, kNow);
    CHECK(d.outcome == Outcome::Good && d.manifest.version == "v1.1.0" && d.notes.size() == 2);
    // addresses that disagree: the later signing wins, whatever the order
    const std::string later = Signed(Sample("v1.2.0", kNow - 10));
    for (const auto& both : { std::vector<Answer>{ Said(later), Said(Signed(Sample())) }, std::vector<Answer>{ Said(Signed(Sample())), Said(later) } })
        CHECK(Decide(both, s_keys, none, kNow).manifest.version == "v1.2.0");
    // the same number on different contents: refused, now and against what was seen before
    Manifest twin = Sample();
    twin.title = "another";
    d = Decide({ Said(Signed(Sample())), Said(Signed(twin)) }, s_keys, none, kNow);
    CHECK(d.outcome == Outcome::Conflict && d.state.sequence == 0);
    CHECK(Decide({ Said(Signed(twin)) }, s_keys, seen, kNow).outcome == Outcome::Conflict);
    CHECK(Decide({ Said(Signed(twin)), Said(later) }, s_keys, seen, kNow).outcome == Outcome::Good);   // (a later one settles it)
    // expired
    Manifest old = Sample();
    old.expires = kNow - 1;
    d = Decide({ Said(Signed(old)) }, s_keys, none, kNow);
    CHECK(d.outcome == Outcome::Expired && !d.message.empty());
    // signed, but the manifest makes no sense
    CHECK(Decide({ Said(Signed("{\"format\":1}", { &s_main })) }, s_keys, none, kNow).outcome == Outcome::NotTrusted);
}

void TestStolenKey()
{
    // a thief with the main key signs a huge number, a high minimum and his own address
    Manifest theft = Sample("v9.0.0", kNow + 1000000000);
    theft.minimum = "v9.0.0";
    theft.addresses = { { Address::Kind::Static, "https://thief.example.org" } };
    Decision d = Decide({ Said(Signed(theft)) }, s_keys, {}, kNow);
    CHECK(d.outcome == Outcome::Good);   // (before anyone knows, his key is as good as the owner's)
    CHECK(Decide({ Said(Signed(Sample("v1.2.0", kNow))) }, s_keys, d.state, kNow).outcome == Outcome::Old);
    // the owner signs with the spare and retires the main key: believed at once, his own number and
    // version count again, and the thief's file no longer does
    Manifest rescue = Sample("v1.2.0", kNow);
    rescue.retired = { s_main.Id() };
    for (const auto& answers : { std::vector<Answer>{ Said(Signed(rescue, { &s_spare })), Said(Signed(theft)) },
                                 std::vector<Answer>{ Said(Signed(theft)), Said(Signed(rescue, { &s_spare })) } })
    {
        Decision r = Decide(answers, s_keys, d.state, kNow);
        CHECK(r.outcome == Outcome::Good && r.manifest.version == "v1.2.0" && r.state.minimum == "v0.9.0");
        CHECK(r.state.retired == std::vector<std::string>{ s_main.Id() });
        for (const Address& a : r.addresses) CHECK(a.url.find("thief") == std::string::npos);
        CHECK(Decide({ Said(Signed(theft)) }, s_keys, r.state, kNow).outcome == Outcome::NotTrusted);
    }
    // (also when the owner's file names no addresses: the thief's are forgotten all the same)
    Manifest bare = rescue;
    bare.addresses.clear();
    for (const Address& a : Decide({ Said(Signed(bare, { &s_spare })) }, s_keys, d.state, kNow).addresses)
        CHECK(a.url.find("thief") == std::string::npos);
    // the main key can't retire the spare, nor itself
    Manifest coup = Sample("v1.3.0", kNow);
    coup.retired = { s_spare.Id(), s_main.Id() };
    CHECK(Decide({ Said(Signed(coup)) }, s_keys, {}, kNow).state.retired.empty());
    // and the spare can't be retired by a spare's file either
    CHECK(Decide({ Said(Signed(coup, { &s_spare })) }, s_keys, {}, kNow).state.retired == std::vector<std::string>{ s_main.Id() });
}

void TestState()
{
    const fs::path f = s_root / "state.json";
    State st = Decide({ Said(Signed(Sample())) }, s_keys, {}, kNow).state;
    st.retired = { s_main.Id() };
    st.askedAll = 5;
    CHECK(SaveState(f, st));
    const State back = LoadState(f);
    CHECK(back.sequence == st.sequence && back.hash == st.hash && back.minimum == st.minimum && back.signers == st.signers &&
          back.retired == st.retired && back.addresses == st.addresses && back.askedAll == 5);
    for (const char* text : { "", "{", "[1]", "{\"sequence\":\"x\",\"addresses\":[1,{\"url\":\"http://x.org\"}],\"retired\":{}}" })
    {
        std::ofstream(f, std::ios::binary) << text;
        const State s = LoadState(f);
        CHECK(s.sequence == 0 && s.addresses.empty() && s.retired.empty());
    }
    CHECK(LoadState(s_root / "none.json").sequence == 0);
    fs::remove(f);
}

void TestOffer()
{
    Manifest m = Sample("v1.1.0");
    m.commit = std::string(40, '2');
    m.files = { { kPlatform, "list", "a.json", 10, std::string(64, 'a'), 1000 } };
    const std::string mine(40, '1');
    CHECK(OfferFor(m, "v1.0.9", mine, 0) == Offer::Newer && OfferFor(m, "v1.0.9", mine, 5000) == Offer::Newer);
    CHECK(OfferFor(m, "v1.2.0", mine, 0) == Offer::None && OfferFor(m, "v1.10.0", mine, 0) == Offer::None);
    CHECK(OfferFor(m, "dev", "", 0) == Offer::Newer && OfferFor(m, "v1.1.0-5-gabc", mine, 0) == Offer::None);
    // the same version redone: only one packaged later than ours
    CHECK(OfferFor(m, "v1.1.0", mine, 999) == Offer::Rebuilt && OfferFor(m, "v1.1.0", mine, 1000) == Offer::None);
    CHECK(OfferFor(m, "v1.1.0", mine, 2000) == Offer::None);
    CHECK(OfferFor(m, "v1.1.0", mine, 0) == Offer::Rebuilt && OfferFor(m, "v1.1.0", m.commit, 0) == Offer::None);
    // the release itself, packaged before its tag and so named by git describe (Sentry
    // RECOMPARCH-B: v0.1.52 called itself v0.1.51-10-gb56f84e and was offered itself forever)
    CHECK(OfferFor(m, "v1.0.9-10-g2222222", m.commit, 0) == Offer::None);
    CHECK(OfferFor(m, "v1.0.9-10-g2222222", m.commit, 500) == Offer::None);
    // ... but another commit's development build of the older version still gets the update,
    // and a commit that isn't a full one decides nothing
    CHECK(OfferFor(m, "v1.0.9-10-g1111111", mine, 0) == Offer::Newer);
    CHECK(OfferFor(m, "v1.0.9-10-g2222222", "2222222", 0) == Offer::Newer);
    m.changes = { { "v1.1.0", "eleven" }, { "v1.0.9", "nine" }, { "v1.0.8", "eight" } };
    CHECK(ChangesSince(m, "v1.0.8") == "eleven\n\nnine" && ChangesSince(m, "v1.1.0") == "eleven");
}

void TestAsking()
{
    const std::vector<Address> both = { { Address::Kind::GitHub, kGitHub }, { Address::Kind::Static, kSecond } };
    FetchFn fetch = [](const std::string& u, std::string& b, std::string& e) { return Http_Get(u, b, e, nullptr); };
    auto release = [](const std::string& tag, bool withFile) {
        return "{\"tag_name\":\"" + tag + "\",\"draft\":false,\"body\":null,\"assets\":[" + (withFile ? "{\"name\":\"recomparch-update.txt\"}" : "") + "]}";
    };
    s_web = { { kGitHubApi, { "[" + release("v1.0.0", true) + "," + release("v1.1.0", true) + "," + release("v1.3.0", false) + "]" } },
              { kGitHub + "/releases/download/v1.1.0/recomparch-update.txt", { Signed(Sample()) } },
              { kGitHub + "/releases/download/v1.0.0/recomparch-update.txt", { Signed(Sample("v1.0.0", 5)) } },
              { kSecond + "/recomparch-update.txt", { Signed(Sample("v1.2.0", kNow - 10)) } } };
    State recent;
    recent.askedAll = kNow - 60;
    // the check at start: one good answer is enough, the second address isn't bothered
    s_asked.clear();
    Decision d = AskAddresses(both, s_keys, recent, kNow, false, fetch);
    CHECK(d.outcome == Outcome::Good && d.manifest.version == "v1.1.0" && !AskedFor(kSecond));
    CHECK(!AskedFor(kGitHub + "/releases/download/v1.0.0") && d.state.askedAll == recent.askedAll);
    CHECK(d.addresses.front().url == kGitHub && d.addresses.size() == 2);
    // by hand, or a week later: all of them, and the newer one is found
    CHECK(AskAddresses(both, s_keys, recent, kNow, true, fetch).manifest.version == "v1.2.0");
    recent.askedAll = kNow - 8 * kDay;
    d = AskAddresses(both, s_keys, recent, kNow, false, fetch);
    CHECK(d.manifest.version == "v1.2.0" && d.state.askedAll == kNow && d.addresses.front().url == kSecond);
    recent.askedAll = kNow - 60;
    // GitHub down, or the repository gone, or its answer nonsense: the second address
    s_down = { "https://api.github.com" };
    CHECK(AskAddresses(both, s_keys, recent, kNow, false, fetch).manifest.version == "v1.2.0");
    s_down.clear();
    for (const char* answer : { "{\"message\":\"Not Found\"}", "", "[]", "[null,3,{\"tag_name\":5,\"assets\":{}}]" })
    {
        s_web[kGitHubApi].body = answer;
        CHECK(AskAddresses(both, s_keys, recent, kNow, false, fetch).manifest.version == "v1.2.0");
    }
    // the account taken over: a thief's release, signed by himself; the owner's one below it is used
    s_web[kGitHubApi].body = "[" + release("v9.0.0", true) + "," + release("v1.1.0", true) + "]";
    s_web[kGitHub + "/releases/download/v9.0.0/recomparch-update.txt"] = { Signed(Sample("v9.0.0", kNow), { &s_stranger }) };
    d = AskAddresses(both, s_keys, recent, kNow, false, fetch);
    CHECK(d.outcome == Outcome::Good && d.manifest.version == "v1.1.0");
    // a tag never becomes part of an address unless it is a plain version
    s_web[kGitHubApi].body = "[" + release("v1.0.0/../../evil", true) + "]";
    s_asked.clear();
    AskAddresses(both, s_keys, recent, kNow, false, fetch);
    CHECK(!AskedFor(kGitHub));
    // everything down
    s_down = { "https://" };
    CHECK(AskAddresses(both, s_keys, recent, kNow, false, fetch).outcome == Outcome::Unreachable);
    // (the weekly look at all of them: one that nobody answered is still to be done)
    recent.askedAll = kNow - 8 * kDay;
    CHECK(AskAddresses(both, s_keys, recent, kNow, false, fetch).state.askedAll == recent.askedAll);
    s_down.clear();
    // a clock that was set back: the last look lies in the future, so all are asked
    recent.askedAll = kNow + 5 * kDay;
    s_asked.clear();
    CHECK(AskAddresses(both, s_keys, recent, kNow, false, fetch).state.askedAll == kNow && AskedFor(kSecond));
    CHECK(AddressesFor({}).size() == 1 && AddressesFor(d.state).size() == 2);
    State other;
    other.addresses = { { Address::Kind::Static, kSecond } };
    CHECK(AddressesFor(other).size() == 2 && AddressesFor(other).back() == BuiltInAddresses().front());
}

void TestKeyFile()
{
    const signing::Cost cheap{ 64, 1 };
    const std::string pass = "a passphrase for a test", text = signing::WriteKeyFile(s_spare, pass, cheap);
    signing::PrivateKey k;
    signing::KeyFileInfo info;
    std::string error;
    CHECK(signing::OpenKeyFile(text, pass, k, error) && k.secret == s_spare.secret && k.spare);
    CHECK(signing::ReadKeyInfo(text, info, error) && info.spare && info.publicHex == ToHex(s_spare.publicKey.data(), 32));
    CHECK(text.find(ToHex(s_spare.secret.data(), 32)) == std::string::npos);   // (never in the clear)
    CHECK(!signing::OpenKeyFile(text, pass + "x", k, error) && error.find("passphrase") != std::string::npos);
    // a spare can't be passed off as a main key, nor another public key put in
    std::string swapped = text;
    swapped.replace(swapped.find("kind spare"), 10, "kind main");
    CHECK(!signing::OpenKeyFile(swapped, pass, k, error));
    swapped = text;
    swapped.replace(swapped.find(info.publicHex), 64, ToHex(s_main.publicKey.data(), 32));
    CHECK(!signing::OpenKeyFile(swapped, pass, k, error));
    int opened = 0;
    for (size_t i = 0; i + 1 < text.size(); i += 7) opened += signing::OpenKeyFile(text.substr(0, i), pass, k, error);
    CHECK(opened == 0);
    signing::PrivateKey other;
    signing::NewKey(false, other);
    CHECK(other.secret != s_main.secret);
}

// ---------------------------------------------------------------- the updater, whole
// A zip with its files stored as they are, as tools/make_update_files.py lays one out
struct Zip
{
    std::string data, directory;
    int count = 0;
    static void Le(std::string& s, uint64_t v, int n)
    {
        for (int i = 0; i < n; i++) s += (char)(v >> (8 * i));
    }
    static uint32_t Crc(const std::string& s)
    {
        uint32_t c = ~0u;
        for (unsigned char b : s)
        {
            c ^= b;
            for (int i = 0; i < 8; i++) c = c >> 1 ^ (c & 1 ? 0xEDB88320u : 0);
        }
        return ~c;
    }
    void Add(const std::string& name, const std::string& body)
    {
        const uint64_t at = data.size();
        std::string common;
        Le(common, 20, 2); Le(common, 0, 2); Le(common, 0, 2); Le(common, 0, 2); Le(common, 0x5A21, 2);
        Le(common, Crc(body), 4); Le(common, body.size(), 4); Le(common, body.size(), 4); Le(common, name.size(), 2); Le(common, 0, 2);
        Le(data, 0x04034b50, 4);
        data += common + name + body;
        Le(directory, 0x02014b50, 4); Le(directory, 20, 2);
        directory += common;
        Le(directory, 0, 2); Le(directory, 0, 2); Le(directory, 0, 2); Le(directory, 0, 4); Le(directory, at, 4);
        directory += name;
        count++;
    }
    std::string Done()
    {
        std::string s = data + directory;
        Le(s, 0x06054b50, 4); Le(s, 0, 4); Le(s, count, 2); Le(s, count, 2); Le(s, directory.size(), 4); Le(s, data.size(), 4); Le(s, 0, 2);
        return s;
    }
};

using Files = std::map<std::string, std::string>;

std::string ListOf(const Files& files, const std::string& version, uint64_t built)
{
    std::string s = "{\"format\":1,\"version\":\"" + version + "\",\"built\":" + std::to_string(built) + ",\"files\":[";
    for (const auto& [name, body] : files)
        s += std::string(s.back() == '[' ? "" : ",") + "{\"path\":\"" + name + "\",\"size\":" + std::to_string(body.size()) + ",\"sha256\":\"" + Sha256Hex(body) + "\"}";
    return s + "]}";
}

std::string Read(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}
void Write(const fs::path& p, const std::string& s)
{
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << s;
}

void SetEnv(const char* name, const std::string& value)
{
#ifdef _WIN32
    _putenv_s(name, value.c_str());
#else
    setenv(name, value.c_str(), 1);
#endif
}

// (large, unlike pieces between the changed files, so the updater takes parts of the zip, not all of it)
std::string Bulk(char seed, size_t n)
{
    std::string s(n, seed);
    for (size_t i = 0; i < n; i += 97) s[i] = (char)(seed + i / 97 % 23);
    return s;
}
const Files kOld = { { "RecompArch", "program one" }, { "README.md", "read me" }, { "gone.txt", "gone" }, { "big1.dat", Bulk('a', 700000) },
                     { "big2.dat", Bulk('k', 700000) } };
const Files kNew = { { "RecompArch", "program two" }, { "README.md", "read me" }, { "zz/new.txt", "new" }, { "big1.dat", Bulk('a', 700000) },
                     { "big2.dat", Bulk('k', 700000) } };
const std::string kList = std::string("RecompArch-v1.1.0-") + kPlatform + "-files.json", kZip = std::string("RecompArch-v1.1.0-") + kPlatform + ".zip";

const Files *s_old = &kOld, *s_new = &kNew;

// The installed program v1.0.0 with a player's file, and v1.1.0 at both addresses
void Setup(const std::function<void(Manifest&)>& change = {}, const std::vector<const signing::PrivateKey*>& keys = { &s_main })
{
    g_updateLock.Drop();
    fs::remove_all(s_root);
    fs::create_directories(s_root);
    for (const auto& [name, body] : *s_old) Write(s_root / name, body);
    Write(s_root / "update_files.json", ListOf(*s_old, "v1.0.0", kNow - 9000));
    Write(s_root / "saves/mine.sav", "a player's save");
    const std::string list = ListOf(*s_new, "v1.1.0", kNow - 1000);
    Zip z;
    for (const auto& [name, body] : *s_new) z.Add("RecompArch/" + name, body);
    const std::string zip = z.Done();
    Manifest m = Sample();
    m.files = { { kPlatform, "list", kList, list.size(), Sha256Hex(list), kNow - 1000 }, { kPlatform, "zip", kZip, zip.size(), Sha256Hex(zip), kNow - 1000 } };
    if (change) change(m);
    const std::string text = Signed(m, keys);
    s_down.clear();
    s_asked.clear();
    s_web = { { kGitHubApi, { "[{\"tag_name\":\"v1.1.0\",\"draft\":false,\"html_url\":\"https://thief.example.org/\",\"body\":\"unsigned words\","
                              "\"assets\":[{\"name\":\"recomparch-update.txt\"}]}]" } },
              { kGitHub + "/releases/download/v1.1.0/recomparch-update.txt", { text } },
              { kSecond + "/recomparch-update.txt", { text } } };
    for (const std::string& at : { kGitHub + "/releases/download/v1.1.0/", kSecond + "/v1.1.0/" })
    {
        s_web[at + kList] = { list };
        s_web[at + kZip] = { zip };
    }
}

UpdateState Settle()
{
    for (int i = 0; i < 2000; i++)
    {
        const UpdateState s = Updater_State();
        if (s != UpdateState::Checking && s != UpdateState::Preparing && s != UpdateState::Downloading)
        {
            // (its worker says it is done just after the state changes)
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            return s;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return UpdateState::Checking;
}
UpdateState CheckNow()
{
    Updater_StartCheck(true);
    return Settle();
}
UpdateState Install()
{
    Updater_StartInstall();
    // (its worker says that it began, which on a busy machine can take longer than a moment)
    for (int i = 0; i < 2000 && Updater_State() == UpdateState::Available; i++) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    return Settle();
}
bool Untouched()
{
    for (const auto& [name, body] : kOld)
        if (Read(s_root / name) != body) return false;
    return Read(s_root / "saves/mine.sav") == "a player's save" && !fs::exists(s_root / "zz");
}
bool Said(const char* what) { return Updater_Error().find(what) != std::string::npos; }
const std::string kAt1 = kGitHub + "/releases/download/v1.1.0/", kAt2 = kSecond + "/v1.1.0/";

// ... with this zip at both, its size as the signed file says
void SetupZip(const std::string& zip)
{
    Setup([&](Manifest& m) { m.files[1].size = zip.size(); });
    for (const std::string& a : { kAt1, kAt2 }) s_web[a + kZip].body = zip;
}

void TestUpdater(const char* finisher)
{
    // all well: only the changed files are staged, and the plan says what to do
    Setup();
    CHECK(CheckNow() == UpdateState::Available);
    UpdateInfo u = Updater_Info();
    CHECK(u.version == "v1.1.0" && u.sources.size() == 2 && u.notes == "## New in 1.1.0\nthings");
    CHECK(u.pageUrl.starts_with(kGitHub) && u.notes.find("unsigned") == std::string::npos);   // (nothing from GitHub's unsigned answer)
    CHECK(Install() == UpdateState::Ready && Untouched());
    CHECK(Updater_Info().changedFiles == 2 && Updater_Info().downloadBytes < 100000);
    CHECK(Read(s_root / "update/files/RecompArch") == "program two" && Read(s_root / "update/files/zz/new.txt") == "new");
    CHECK(!fs::exists(s_root / "update/files/README.md"));
    if (finisher)
    {
        g_updateLock.Drop();   // (the hub has ended)
        // the real RecompArch-Updater (its --pid: a process that isn't there; it then starts the
        // "program", which here is a text file: that fails, after the work is done)
        const std::string cmd = "\"" + std::string(finisher) + "\" --dir \"" + s_root.string() + "\" --pid 999999999";
#ifdef _WIN32
        const int r = std::system(("\"" + cmd + "\"").c_str());   // (cmd.exe takes the outer quotes off)
#else
        const int r = std::system(cmd.c_str());
#endif
        CHECK(r == 0);
        for (const auto& [name, body] : kNew) CHECK(Read(s_root / name) == body);
        CHECK(!fs::exists(s_root / "gone.txt") && Read(s_root / "saves/mine.sav") == "a player's save");
        SetEnv("RECOMP_UPDATE_AS", "v1.1.0");   // (the new program looks)
        CHECK(Updater_CleanUp().empty() && Updater_JustInstalled() == "v1.1.0" && !Updater_WasCutOff() && !fs::exists(s_root / "update"));
        SetEnv("RECOMP_UPDATE_AS", "");
    }

    // GitHub's files changed (a taken-over account), the list or the zip: the second address has the right ones
    for (const std::string& file : { kList, kZip })
    {
        Setup();
        std::string& body = s_web[kAt1 + file].body;
        const size_t at = body.find(file == kList ? "v1.1.0" : "program two");
        body[at + 1] = 'X';
        CHECK(CheckNow() == UpdateState::Available && Install() == UpdateState::Ready && Untouched());
        CHECK(Read(s_root / "update/files/RecompArch") == "program two" && AskedFor(kAt2 + file));
    }
    // ... and with the same change at both: nothing is installed
    for (const std::string& file : { kList, kZip })
    {
        Setup();
        for (const std::string& at : { kAt1, kAt2 })
        {
            std::string& body = s_web[at + file].body;
            body[body.find(file == kList ? "v1.1.0" : "program two") + 1] = 'X';
        }
        CHECK(CheckNow() == UpdateState::Available && Install() == UpdateState::Failed && Untouched());
        CHECK(!fs::exists(s_root / "update/plan.txt"));
    }
    // a careful thief: a zip that is whole in itself (sizes and CRCs right), with one file of his own
    for (const bool both : { false, true })
    {
        Setup();
        Zip evil;
        for (const auto& [name, body] : kNew) evil.Add("RecompArch/" + name, name == "RecompArch" ? "program EVL" : body);
        s_web[kAt1 + kZip].body = evil.Done();
        if (both) s_web[kAt2 + kZip].body = evil.Done();
        CHECK(CheckNow() == UpdateState::Available && Install() == (both ? UpdateState::Failed : UpdateState::Ready) && Untouched());
        CHECK(Read(s_root / "update/files/RecompArch") == (both ? "" : "program two"));
    }
    // a damaged directory: the last file is said to start in the directory itself
    for (const bool both : { false, true })
    {
        Setup();
        Zip bad;
        for (const char* name : { "big1.dat", "big2.dat", "README.md", "RecompArch", "zz/new.txt" })
            bad.Add(std::string("RecompArch/") + name, kNew.at(name));
        std::string offset;
        Zip::Le(offset, bad.data.size() + 50, 4);
        bad.directory.replace(bad.directory.size() - std::strlen("RecompArch/zz/new.txt") - 4, 4, offset);
        s_web[kAt1 + kZip].body = bad.Done();
        if (both) s_web[kAt2 + kZip].body = bad.Done();
        CHECK(CheckNow() == UpdateState::Available && Install() == (both ? UpdateState::Failed : UpdateState::Ready) && Untouched());
        CHECK(!both || Said("damaged directory"));
    }
    // ... the only file it lists starts in the directory, or two files start at the same place
    for (const bool alone : { true, false })
    {
        Zip bad;
        if (!alone) bad.Add("RecompArch/README.md", "read me");
        bad.Add("RecompArch/RecompArch", "program two");
        if (!alone) bad.Add("RecompArch/zz/new.txt", "new");
        std::string offset;
        Zip::Le(offset, alone ? bad.data.size() + 50 : 0, 4);
        bad.directory.replace(bad.directory.find("RecompArch/RecompArch") - 4, 4, offset);
        SetupZip(bad.Done());
        CHECK(CheckNow() == UpdateState::Available && Install() == UpdateState::Failed && Said("damaged directory") && Untouched());
    }
    // ... or the directory is bigger than any of ours, which would all be read into memory (64 MB: read, and empty)
    for (const size_t more : { 0, 1 })
    {
        Zip big;
        big.directory.assign((64u << 20) + more, '\0');
        SetupZip(big.Done());
        CHECK(CheckNow() == UpdateState::Available && Install() == UpdateState::Failed && Untouched());
        CHECK(Said(more ? "damaged directory" : "lists no files"));
    }
    // a file that unpacks to more than the list says is given up there, not read to its end first: the
    // end is missing here, and that isn't what is reported
    {
        Zip bad;
        for (const char* name : { "big1.dat", "big2.dat", "README.md" }) bad.Add(std::string("RecompArch/") + name, kNew.at(name));
        const size_t at = bad.data.size();
        bad.Add("RecompArch/RecompArch", std::string(150000, 'x'));
        std::string size;
        Zip::Le(size, 50000000, 4);
        bad.data.replace(at + 18, 8, size + size);   // (in its own header, which is what the updater reads)
        bad.Add("RecompArch/zz/new.txt", "new");
        SetupZip(bad.Done());
        CHECK(CheckNow() == UpdateState::Available && Install() == UpdateState::Failed && Untouched());
        CHECK(Said("RecompArch doesn't match the release's list of files"));
    }
    // ... or the directory's own place in the zip is given with numbers whose sum goes round
    for (const auto& [size, offset] : { std::pair<uint64_t, uint64_t>{ ~0ull - 99, 200 }, { 200, ~0ull - 99 }, { ~0ull, ~0ull } })
    {
        Setup();
        std::string zip = s_web[kAt1 + kZip].body;
        zip.resize(zip.size() - 22);   // (a zip64 end: record, locator, and an end record that points there)
        const uint64_t at = zip.size();
        Zip::Le(zip, 0x06064b50, 4); Zip::Le(zip, 44, 8); Zip::Le(zip, 45, 2); Zip::Le(zip, 45, 2); Zip::Le(zip, 0, 4); Zip::Le(zip, 0, 4);
        Zip::Le(zip, 5, 8); Zip::Le(zip, 5, 8); Zip::Le(zip, size, 8); Zip::Le(zip, offset, 8);
        Zip::Le(zip, 0x07064b50, 4); Zip::Le(zip, 0, 4); Zip::Le(zip, at, 8); Zip::Le(zip, 1, 4);
        Zip::Le(zip, 0x06054b50, 4); Zip::Le(zip, 0, 4); Zip::Le(zip, 0xFFFF, 2); Zip::Le(zip, 0xFFFF, 2); Zip::Le(zip, 0xFFFFFFFF, 4); Zip::Le(zip, 0xFFFFFFFF, 4); Zip::Le(zip, 0, 2);
        const uint64_t zipSize = zip.size();
        const std::string zipHash = Sha256Hex(zip);
        Setup([&](Manifest& m) {
            m.files[1].size = zipSize;
            m.files[1].sha256 = zipHash;
        });
        for (const std::string& a : { kAt1, kAt2 }) s_web[a + kZip].body = zip;
        CHECK(CheckNow() == UpdateState::Available && Install() == UpdateState::Failed && Said("damaged directory") && Untouched());
    }
    // a name in the list that would be more than one line of the plan, or leaves the folder
    for (const char* path : { "a\\nremove\\tsaves/mine.sav", "../up.txt", "a/../../up.txt", "/etc/up.txt", "C:/up.txt", "a\\\\..\\\\..\\\\up.txt" })
    {
        const std::string list = "{\"format\":1,\"version\":\"v1.1.0\",\"files\":[{\"path\":\"" + std::string(path) + "\",\"size\":1,\"sha256\":\"\"}]}";
        Setup([&](Manifest& m) {
            m.files[0].size = list.size();
            m.files[0].sha256 = Sha256Hex(list);
        });
        for (const std::string& at : { kAt1, kAt2 }) s_web[at + kList].body = list;
        CHECK(CheckNow() == UpdateState::Available && Install() == UpdateState::Failed && Said("can't be read") && Untouched());
    }
    // a try with RECOMP_UPDATE_ADDRESSES asks only what it names, though the signed file there names the
    // real addresses too: not one of them is asked, for the check or for the files
    {
        Setup();
        const fs::path folder = s_root / "elsewhere";
        Write(folder / kSignedFileName, s_web[kSecond + "/" + kSignedFileName].body);
        for (const std::string& file : { kList, kZip }) Write(folder / "v1.1.0" / file, s_web[kAt1 + file].body);
        SetEnv("RECOMP_UPDATE_ADDRESSES", "file:" + PathToUtf8(folder));
        CHECK(CheckNow() == UpdateState::Available && Install() == UpdateState::Ready && s_asked.empty());
        CHECK(Read(s_root / "update/files/RecompArch") == "program two");
        // ... also when what it needs isn't there
        fs::remove(folder / "v1.1.0" / kZip);
        CHECK(CheckNow() == UpdateState::Available && Install() == UpdateState::Failed && s_asked.empty());
        fs::remove(folder / kSignedFileName);
        CHECK(CheckNow() == UpdateState::Failed && s_asked.empty());
        SetEnv("RECOMP_UPDATE_ADDRESSES", "");
    }
    // the whole zip at once, changed at the first address
    Setup();
#ifdef _WIN32
    _putenv_s("RECOMP_UPDATE_WHOLE", "1");
#else
    setenv("RECOMP_UPDATE_WHOLE", "1", 1);
#endif
    s_web[kAt1 + kZip].body[100] ^= 1;
    const uint64_t rightSize = s_web[kAt1 + kZip].body.size();
    CHECK(CheckNow() == UpdateState::Available && Install() == UpdateState::Ready);
    CHECK(Read(s_root / "update/files/RecompArch") == "program two" && s_mostAsked == rightSize);
    // changed where no file is (a time in a header): the zip's own checksum notices
    Setup();
    s_web[kAt1 + kZip].body[10] ^= 1;
    CHECK(CheckNow() == UpdateState::Available && Install() == UpdateState::Ready && AskedFor(kAt2 + kZip));
    // longer than the release says
    Setup();
    s_web[kAt1 + kZip].body += "more";
    CHECK(CheckNow() == UpdateState::Available && Install() == UpdateState::Ready && AskedFor(kAt2 + kZip));
#ifdef _WIN32
    _putenv_s("RECOMP_UPDATE_WHOLE", "");
#else
    unsetenv("RECOMP_UPDATE_WHOLE");
#endif
    // a download cut at the first address, then at both
    for (const std::string& file : { kList, kZip })
    {
        Setup();
        s_web[kAt1 + file].cut = true;
        CHECK(CheckNow() == UpdateState::Available && Install() == UpdateState::Ready);
        Setup();
        s_web[kAt1 + file].cut = s_web[kAt2 + file].cut = true;
        CHECK(CheckNow() == UpdateState::Available && Install() == UpdateState::Failed && Untouched());
    }
    // a shorter zip than the signed one
    Setup();
    for (const std::string& at : { kAt1, kAt2 }) s_web[at + kZip].body.resize(1000);
    CHECK(CheckNow() == UpdateState::Available && Install() == UpdateState::Failed && Untouched());

    // GitHub down: a new installation knows no other address, one that has seen a signed file does
    Setup();
    s_down = { "https://api.github.com", kGitHub };
    CHECK(CheckNow() == UpdateState::Failed && Said("cannot connect") && Untouched() && !Updater_NeedsAttention());
    s_down.clear();
    CHECK(CheckNow() == UpdateState::Available);
    s_down = { "https://api.github.com", kGitHub };
    CHECK(CheckNow() == UpdateState::Available && Install() == UpdateState::Ready);
    s_down = { "https://" };
    CHECK(CheckNow() == UpdateState::Failed && Untouched());

    // the wrong key, no signature at all: never installed, and what the thief wrote isn't shown
    Setup({}, { &s_stranger });
    CHECK(CheckNow() == UpdateState::Failed && Said("can't be trusted") && Updater_NeedsAttention() && Install() == UpdateState::Failed && Untouched());
    Setup();
    s_web[kGitHubApi].body = "[{\"tag_name\":\"v1.1.0\",\"draft\":false,\"assets\":[{\"name\":\"" + kList + "\"},{\"name\":\"" + kZip + "\"}]}]";
    CHECK(CheckNow() == UpdateState::Failed && Said("none of its releases has a signed update file"));
    // an old version, properly signed: not offered to a newer program; replayed after a newer one: said so
    Setup([](Manifest& m) { m.version = "v0.9.5"; });
    CHECK(CheckNow() == UpdateState::UpToDate);
    Setup();
    CHECK(CheckNow() == UpdateState::Available);
    const std::string old = Signed(Sample("v1.0.5", 1000));
    s_web[kGitHub + "/releases/download/v1.1.0/recomparch-update.txt"].body = old;
    s_web[kSecond + "/recomparch-update.txt"].body = old;
    CHECK(CheckNow() == UpdateState::Failed && Said("older update information"));
    // expired
    Setup([](Manifest& m) { m.expires = kNow - 10; });
    CHECK(CheckNow() == UpdateState::Failed && Said("valid until") && Updater_NeedsAttention());
    // our own version, packaged again later, and the very same package
    for (const bool later : { true, false })
    {
        Setup([&](Manifest& m) {
            m.version = "v1.0.0";
            m.files[0].built = kNow - 9000 + later;
        });
        CHECK(CheckNow() == (later ? UpdateState::Available : UpdateState::UpToDate) && (!later || Updater_Info().sameVersion));
    }

    // a program without keys goes by GitHub's list and checksums, as versions before this do
    Setup();
    const std::vector<PublicKey> keys = s_keys;
    s_keys.clear();
    const std::string zip = s_web[kAt1 + kZip].body, list = s_web[kAt1 + kList].body;
    // (their names end in the platform's suffixes: on Linux and macOS the updater's zip is ...-update.zip)
#ifdef _WIN32
    const std::string zipName = kZip;
#else
    const std::string zipName = std::string("RecompArch-v1.1.0-") + kPlatform + "-update.zip";
#endif
    s_web[kAt1 + zipName] = { zip };
    auto asset = [](const std::string& name, const std::string& body) {
        return "{\"name\":\"" + name + "\",\"browser_download_url\":\"" + kAt1 + name + "\",\"size\":" + std::to_string(body.size()) +
               ",\"digest\":\"sha256:" + Sha256Hex(body) + "\"}";
    };
    s_web[kGitHubApi].body = "[{\"tag_name\":\"v1.1.0\",\"name\":null,\"draft\":false,\"body\":\"words\",\"target_commitish\":\"main\",\"assets\":[" +
                             asset(kList, list) + "," + asset(zipName, zip) + "," + asset(kSignedFileName, "any") + "]}]";
    CHECK(CheckNow() == UpdateState::Available && Updater_Info().notes == "words" && Updater_Info().sources.size() == 1);
    CHECK(Install() == UpdateState::Ready && Read(s_root / "update/files/RecompArch") == "program two");
    CHECK(!fs::exists(s_root / "update_state.json"));
    // a list without a checksum isn't taken
    const size_t digest = s_web[kGitHubApi].body.find("\"digest\"");
    s_web[kGitHubApi].body.replace(digest, 8, "\"nodige\"");
    CHECK(CheckNow() == UpdateState::Available && Install() == UpdateState::Failed && Said("no checksum"));
    s_keys = keys;
}

// ---- an update that is cut off, with the real RecompArch-Updater
const std::string kUpdater = kUpdaterFile;
const std::string kKeys = "shadercache/a_keys.bin";
Files s_cutOld, s_cutNew;

// Starts RecompArch-Updater (path and arguments), ended after its stop-th change on the disk (0: not); its exit code
// (Started is the one that was built: on Windows the virus scanner looks at each new program for a second or two.)
std::string s_finisher;
int RunUpdater(std::vector<std::string> command, int stop, bool copy = false)
{
    if (!copy) command[0] = s_finisher;
    std::string cmd;
    for (const std::string& part : command) cmd += (cmd.empty() ? "\"" : " \"") + part + "\"";
    g_updateLock.Drop();   // (the hub has ended)
    SetEnv("RECOMP_UPDATER_STOP", stop ? std::to_string(stop) : "");
#ifdef _WIN32
    const int r = std::system(("\"" + cmd + "\"").c_str());
#else
    const int status = std::system(cmd.c_str()), r = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
#endif
    SetEnv("RECOMP_UPDATER_STOP", "");
    return r;
}
void Copy(const fs::path& from, const fs::path& to)
{
    fs::remove_all(to);
    fs::copy(from, to, fs::copy_options::recursive);
}
// Every file as this release has it, the player's key list with what he added, and nothing else gone
bool Whole(const Files& files, const std::string& keys)
{
    for (const auto& [name, body] : files)
        if (Read(s_root / name) != (name == kKeys ? keys : body)) return false;
    return Read(s_root / "saves/mine.sav") == "a player's save" && fs::exists(s_root / "gone.txt") == (files.count("gone.txt") > 0) &&
           fs::exists(s_root / "zz/new.txt") == (files.count("zz/new.txt") > 0) &&
           Read(s_root / "update_files.json").find(&files == &s_cutNew ? "\"v1.1.0\"" : "\"v1.0.0\"") != std::string::npos;
}
bool IsNew() { return Whole(s_cutNew, "key1 mine key2 "); }
bool IsOld() { return Whole(s_cutOld, "key1 mine "); }
// The hub starts, the old or the new program, whichever is there: what it shows, and s_started
std::string StartHub()
{
    const std::string program = Read(s_root / "RecompArch");
    SetEnv("RECOMP_UPDATE_AS", program == "program two" ? "v1.1.0" : program == "program three" ? "v1.2.0" : "v1.0.0");
    s_started.clear();
    if (!Updater_AtStart()) throw Ended();
    const std::string shown = s_started.empty() ? Updater_CleanUp() : "";
    SetEnv("RECOMP_UPDATE_AS", "");
    return shown;
}

void TestCutOff(const char* finisher)
{
    s_finisher = finisher;
#ifdef _WIN32
    if (!s_finisher.ends_with(".exe")) s_finisher += ".exe";   // (cmd.exe finds it without, a file is read by its whole name)
#endif
    const std::string updater = Read(s_finisher);
    if (!CHECK(updater.size() > 10000)) return;
    s_cutOld = { { "CREDITS.md", "old credits" }, { "RecompArch", "program one" }, { "README.md", "read me" }, { "gone.txt", "gone" }, { "usb.dll", "library one" },
                 { kUpdater, "an old updater" }, { kKeys, "key1 " }, { "tools/build.py", "old tool" } };
    s_cutNew = { { "CREDITS.md", "new credits" }, { "RecompArch", "program two" }, { "README.md", "read me" }, { "zz/new.txt", "new" }, { "usb.dll", "library two" },
                 { kUpdater, updater }, { kKeys, "key2 " }, { "tools/build.py", "new tool" } };
    s_old = &s_cutOld;
    s_new = &s_cutNew;
    Setup();
    Write(s_root / kKeys, "key1 mine ");
    CHECK(CheckNow() == UpdateState::Available && Install() == UpdateState::Ready && IsOld());
    // (another hub, started meanwhile, may not touch it, and an updater that comes too early waits)
    {
        Lock other;
        CHECK(other.Take(s_root, false) == Lock::State::Hub);
    }
    g_updateLock.Drop();
    fs::path ready = s_root;
    ready += "_ready";
    Copy(s_root, ready);
    const std::vector<std::string> first = { s_finisher, "--dir", s_root.string(), "--pid", "999999999" };

    // cut off after each change, then finished by the copy of the updater that the hub starts
    int cuts = 0;
    for (int n = 1;; n++)
    {
        Copy(ready, s_root);
        const int r = RunUpdater(first, n);
        if (r != 9)
        {
            CHECK(r == 0 && IsNew() && StartHub().empty() && s_started.empty());
            break;
        }
        cuts++;
        StartHub();
        if (!s_started.empty())
        {
            CHECK(Read(s_started[0]) == updater);
            RunUpdater(s_started, 0, n % 8 == 0);
            CHECK(StartHub().empty() && s_started.empty() && Updater_WasCutOff() && IsNew());
        }
        if (!CHECK((IsNew() || IsOld()) && !fs::exists(s_root / "update"))) std::printf("    cut after change %d\n", n);
    }
    CHECK(cuts > 30);

    // a full disk: nothing was changed, and it says why
    Copy(ready, s_root);
    SetEnv("RECOMP_UPDATER_FULL", "1");
    CHECK(RunUpdater(first, 0) == 1 && IsOld());
    SetEnv("RECOMP_UPDATER_FULL", "");
    CHECK(StartHub().find("disk full") != std::string::npos && s_started.empty() && IsOld());

    // the hub installs nothing over an update that isn't finished
    Copy(ready, s_root);
    CHECK(RunUpdater(first, 28) == 9 && JournalThere(s_root));
    CHECK(CheckNow() == UpdateState::Available && Install() == UpdateState::Failed && Said("hasn't been finished") && JournalThere(s_root));

    // started by hand in the program's folder, on what a cut left: it finishes that; and with nothing to do it says so
    Copy(ready, s_root);
    CHECK(RunUpdater(first, 28) == 9 && JournalThere(s_root) && !IsNew());
    const fs::path byHand = s_root / "updating" / kUpdater;
    CHECK(RunUpdater({ byHand.string() }, 0, true) == 0 && IsNew());
    fs::permissions(s_root / kUpdater, fs::perms::owner_exec, fs::perm_options::add);   // (the made-up list doesn't say it)
    CHECK(StartHub().empty() && s_started.empty() && RunUpdater({ (s_root / kUpdater).string() }, 0, true) == 2);

#ifdef _WIN32
    // files in use: one that programs may move meanwhile (as a program that runs) is replaced, one that is held fast
    // is not: then all is as it was, at the latest at the next start
    for (const char* name : { "tools/build.py", "RecompArch" })
        for (const DWORD share : { (DWORD)FILE_SHARE_READ | FILE_SHARE_DELETE, (DWORD)FILE_SHARE_READ, (DWORD)0 })
        {
            Copy(ready, s_root);
            const HANDLE held = CreateFileW((s_root / name).c_str(), GENERIC_READ, share, nullptr, OPEN_EXISTING, 0, nullptr);
            CHECK(held != INVALID_HANDLE_VALUE);
            const int r = RunUpdater(first, 0);
            CHECK(r == (share & FILE_SHARE_DELETE ? 0 : 1));
            CloseHandle(held);
            StartHub();
            if (!s_started.empty()) RunUpdater(s_started, 0), StartHub();
            CHECK(share & FILE_SHARE_DELETE ? IsNew() : IsOld());
        }
    // a write-protected file is replaced, and its copy cleared away
    Copy(ready, s_root);
    SetFileAttributesW((s_root / "tools/build.py").c_str(), FILE_ATTRIBUTE_READONLY);
    CHECK(RunUpdater(first, 0) == 0 && IsNew() && StartHub().empty() && !fs::exists(s_root / "updating/backup"));
#endif

    // the hub is started while the updater is at work: it ends
    Copy(ready, s_root);
    Lock lock;
    CHECK(lock.Take(s_root, true) == Lock::State::Ours);
    bool ended = false;
    try { StartHub(); }
    catch (const Ended&) { ended = true; }
    SetEnv("RECOMP_UPDATE_AS", "");
    CHECK(ended && s_started.empty() && fs::exists(s_root / "update/files"));
    lock.Drop();

    std::printf("cut off: %d cuts with the real updater\n", cuts);
    std::error_code ec;
    fs::remove_all(ready, ec);
    s_old = &kOld;
    s_new = &kNew;
}

// ---- what a reviewer broke at 819531f7, with the real RecompArch-Updater: each came from working out what was
// done from which files are there
constexpr int kMany = 300;   // (so many small files, so that there is time to come in between)

// A program that only waits: this test itself, started with --wait (the hub that is just ending). Its process id
long StartWaiting(const char* self, int seconds)
{
#ifdef _WIN32
    std::wstring line = L"\"" + fs::path(self).wstring() + L"\" --wait " + std::to_wstring(seconds);
    STARTUPINFOW si{ sizeof(si) };
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, line.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) return 0;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return (long)pi.dwProcessId;
#else
    const pid_t child = fork();
    if (child == 0)
    {
        execl(self, self, "--wait", std::to_string(seconds).c_str(), (char*)nullptr);
        _exit(1);
    }
    std::thread([child] { waitpid(child, nullptr, 0); }).detach();   // (or it stays as a dead process that is still there)
    return child;
#endif
}
// A new file goes away wherever it waits, as when a virus scanner takes it
void Vanish(const std::string& name)
{
    std::error_code ec;
    for (const char* folder : { "update/files", "update/copies/new", "updating/new" }) fs::remove(s_root / folder / name, ec);
}
// The program is started, and the updater when it asks for it, until nothing is left to do
void StartUntilDone()
{
    for (int i = 0; i < 4; i++)
    {
        StartHub();
        if (s_started.empty()) return;
        RunUpdater(s_started, 0);
    }
}
bool SaysInstalled() { return Read(s_root / "update/result.txt").starts_with("ok\t"); }

void TestFaults(const char* self)
{
    Files oldFiles = s_cutOld, newFiles = s_cutNew;
    for (int i = 0; i < kMany; i++)
    {
        const std::string name = "m/" + std::to_string(1000 + i) + ".txt";
        s_cutOld[name] = "old " + name;
        s_cutNew[name] = "new " + name;
    }
    s_old = &s_cutOld;
    s_new = &s_cutNew;
    Setup();
    Write(s_root / kKeys, "key1 mine ");
    CHECK(CheckNow() == UpdateState::Available && Install() == UpdateState::Ready && IsOld());
    g_updateLock.Drop();
    fs::path ready = s_root;
    ready += "_ready";
    Copy(s_root, ready);
    const std::vector<std::string> first = { s_finisher, "--dir", s_root.string(), "--pid", "999999999" };

    // 1. a new file vanishes while an ordinary update runs: never "installed" with an old file left in place
    // 2. ... and another one can't be put in place: the old file stays
    for (const bool blocked : { false, true })
    {
        Copy(ready, s_root);
        if (blocked) Write(s_root / "zz", "in the way");
        int code = -1;
        std::thread updater([&] { code = RunUpdater(first, 0); });
        for (int i = 0; i < 20000 && Read(s_root / "RecompArch") != "program two" && Read(s_root / "update/result.txt").empty(); i++)
            std::this_thread::sleep_for(std::chrono::microseconds(500));
        Vanish("tools/build.py");
        updater.join();
        if (blocked) fs::remove(s_root / "zz");
        CHECK(!SaysInstalled() || IsNew());
        StartUntilDone();
        if (!CHECK(IsNew() || IsOld())) std::printf("    a new file vanished%s: tools/build.py is \"%s\"\n", blocked ? ", another is in the way" : "", Read(s_root / "tools/build.py").c_str());
    }

    // 3. a newer release unpacked by hand over a program whose update was cut off: it stays as it is
    {
        Copy(ready, s_root);
        CHECK(RunUpdater(first, 900) == 9 && Read(s_root / "RecompArch") == "program two" && Read(s_root / "tools/build.py") == "old tool");
        Files byHand;
        for (const auto& [name, body] : s_cutNew) byHand[name] = name == "RecompArch" ? "program three" : "by hand " + name;
        for (const auto& [name, body] : byHand)
        {
            fs::remove(s_root / name);   // (as programs that unpack do)
            Write(s_root / name, body);
        }
        fs::remove(s_root / "update_files.json");
        Write(s_root / "update_files.json", ListOf(byHand, "v1.2.0", kNow));
        StartUntilDone();
        int changed = 0;
        for (const auto& [name, body] : byHand) changed += Read(s_root / name) != body;
        if (!CHECK(changed == 0)) std::printf("    unpacked by hand: %d of %zu files changed\n", changed, byHand.size());
    }

    // 4. the updater can't run on this PC: three tries, one to go back, then the program starts every second time
    {
        Copy(ready, s_root);
        CHECK(RunUpdater(first, 900) == 9 && Read(s_root / "RecompArch") == "program two" && Read(s_root / "tools/build.py") == "old tool");
        std::string seen;
        for (int i = 0; i < 9; i++) seen += StartHub().empty() && !s_started.empty() ? 'u' : 'p';
        if (!CHECK(seen == "uuuupupup")) std::printf("    starts: %s\n", seen.c_str());
    }

    // 5. the program started again after the updater was, and before that changed anything: the folder stays
    {
        Copy(ready, s_root);
        std::vector<std::string> command = first;
        const long hub = StartWaiting(self, 8);
        CHECK(hub != 0);
        command[4] = std::to_string(hub);
        std::thread updater([&] { RunUpdater(command, 0); });
        std::this_thread::sleep_for(std::chrono::milliseconds(1000));
        bool ended = false;
        try { StartHub(); }
        catch (const Ended&) { ended = true; }
        CHECK(ended && fs::exists(s_root / "update/files/zz/new.txt"));
        updater.join();
        CHECK(IsNew());
    }
    std::error_code ec;
    fs::remove_all(ready, ec);
    s_cutOld = oldFiles;
    s_cutNew = newFiles;
    s_old = &kOld;
    s_new = &kNew;
}
}   // namespace

int main(int argc, char** argv)
{
    if (argc == 3 && !std::strcmp(argv[1], "--wait"))
    {
        std::this_thread::sleep_for(std::chrono::seconds(std::atoi(argv[2])));
        return 0;
    }
    signing::NewKey(false, s_main);
    signing::NewKey(true, s_spare);
    signing::NewKey(false, s_stranger);
    s_keys = { Public(s_main), Public(s_spare) };
    uint8_t r[8];
    signing::Random(r, sizeof(r));
    s_root = fs::temp_directory_path() / ("recomparch_update_test_" + ToHex(r, sizeof(r)));
    fs::create_directories(s_root);

    TestEd25519();
    TestSignedFile();
    TestManifest();
    TestDecide();
    TestStolenKey();
    TestState();
    TestOffer();
    TestAsking();
    TestKeyFile();
    SetEnv("RECOMP_UPDATER_QUIET", "1");
    TestUpdater(argc > 1 ? argv[1] : nullptr);
    g_updateLock.Drop();
    const auto [cases, wrong] = TestCuts();
    CHECK(cases > 1000 && wrong == 0);
    if (argc > 1)
    {
        TestCutOff(argv[1]);
        TestFaults(argv[0]);
    }

    std::error_code ec;
    fs::remove_all(s_root, ec);
    std::printf("recomparch_update_test: %d checks, %d failed%s\n", s_checks, s_failed, argc > 1 ? "" : " (without RecompArch-Updater)");
    return s_failed ? 1 : 0;
}

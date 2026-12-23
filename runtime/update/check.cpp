// SPDX-License-Identifier: GPL-3.0-or-later
// Finding the newest release through signed update files (check.h).
#include "check.h"
#include "../platform/utf8_path.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <ctime>
#include <fstream>
#include <iterator>

namespace fs = std::filesystem;

namespace update
{
namespace
{
constexpr uint64_t kWeek = 7 * 24 * 3600;
constexpr size_t kGitHubTries = 3;   // releases of a GitHub address looked into

template <class T>
bool Has(const std::vector<T>& list, const T& x)
{
    return std::find(list.begin(), list.end(), x) != list.end();
}

std::string Host(const std::string& url)
{
    size_t at = url.find("://");
    if (at == std::string::npos) return url;
    return url.substr(at + 3, url.find('/', at + 3) - (at + 3));
}

std::string Date(uint64_t t)
{
    std::time_t tt = (std::time_t)t;
    std::tm tm{};
#ifdef _WIN32
    gmtime_s(&tm, &tt);
#else
    gmtime_r(&tt, &tm);
#endif
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y-%m-%d", &tm);
    return buf;
}

bool Older(const std::string& a, const std::string& b)
{
    std::array<int, 3> x{}, y{};
    return ParseVersion(a, x) && ParseVersion(b, y) && x < y;
}
}   // namespace

std::vector<Address> BuiltInAddresses() { return { { Address::Kind::GitHub, "https://github.com/Flankrat/RecompArch" } }; }

// ---- what is remembered
State LoadState(const fs::path& file)
{
    State st;
    std::ifstream f(file, std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    const nlohmann::json j = nlohmann::json::parse(text, nullptr, false);
    if (!j.is_object()) return st;
    auto str = [](const nlohmann::json& o, const char* key) {
        auto it = o.find(key);
        return it != o.end() && it->is_string() ? it->get<std::string>() : std::string();
    };
    auto num = [&](const char* key) {
        auto it = j.find(key);
        return it != j.end() && it->is_number_unsigned() ? it->get<uint64_t>() : 0;
    };
    auto strings = [&](const char* key) {
        std::vector<std::string> out;
        auto it = j.find(key);
        if (it != j.end() && it->is_array())
            for (const auto& s : *it)
                if (s.is_string()) out.push_back(s.get<std::string>());
        return out;
    };
    st.sequence = num("sequence");
    st.hash = str(j, "hash");
    st.minimum = str(j, "minimum");
    st.signers = strings("signers");
    st.retired = strings("retired");
    st.askedAll = num("asked_all");
    auto list = j.find("addresses");
    if (list != j.end() && list->is_array())
        for (const auto& a : *list)
        {
            if (!a.is_object() || !AddressAllowed(str(a, "url"))) continue;
            st.addresses.push_back({ str(a, "kind") == "github" ? Address::Kind::GitHub : Address::Kind::Static, str(a, "url") });
        }
    return st;
}

bool SaveState(const fs::path& file, const State& st)
{
    nlohmann::ordered_json j;
    j["sequence"] = st.sequence;
    j["hash"] = st.hash;
    j["minimum"] = st.minimum;
    j["signers"] = st.signers;
    j["retired"] = st.retired;
    j["asked_all"] = st.askedAll;
    j["addresses"] = nlohmann::ordered_json::array();
    for (const Address& a : st.addresses)
        j["addresses"].push_back(nlohmann::ordered_json{ { "kind", a.kind == Address::Kind::GitHub ? "github" : "static" }, { "url", a.url } });
    // (written beside it and renamed, so a crash leaves the old one whole)
    fs::path part = file;
    part += ".new";
    {
        std::ofstream f(part, std::ios::binary | std::ios::trunc);
        f << j.dump(1) << '\n';
        f.close();
        if (!f) return false;
    }
    std::error_code ec;
    fs::rename(part, file, ec);
    return !ec;
}

// ---- which answer to believe
Decision Decide(const std::vector<Answer>& answers, const std::vector<PublicKey>& keys, const State& before, uint64_t now)
{
    Decision d;
    d.state = before;
    State& st = d.state;

    // First what the spare key says about the main one: it decides how the other answers are read.
    // (Also from an old or expired file: a key once retired stays so.)
    for (const Answer& a : answers)
    {
        Opened o;
        Manifest m;
        std::string error;
        if (!a.reached || OpenSigned(a.text, keys, st.retired, o, error) != Check::Good || !o.bySpare || !ParseManifest(o.payload, m, error))
            continue;
        for (const std::string& id : m.retired)
        {
            const bool main = std::any_of(keys.begin(), keys.end(), [&](const PublicKey& k) { return k.id == id && !k.spare; });
            if (!main || Has(st.retired, id)) continue;
            st.retired.push_back(id);
            d.notes.push_back("the update key " + id + " is no longer valid (the spare key says so)");
        }
    }
    // What was learned from files signed only by retired keys no longer counts: whoever has a
    // stolen key could otherwise shut out every later file with a huge number.
    if (!st.signers.empty() && std::all_of(st.signers.begin(), st.signers.end(), [&](const std::string& s) { return Has(st.retired, s); }))
    {
        st.sequence = 0;
        st.hash.clear();
        st.minimum.clear();
        st.signers.clear();
        st.addresses.clear();
    }

    struct Candidate
    {
        Manifest m;
        Opened o;
        std::string hash;
        const Answer* from;
    };
    std::vector<Candidate> good;
    std::string whyUnreached, whyUntrusted, whyOld;
    for (const Answer& a : answers)
    {
        const std::string host = Host(a.address.url);
        if (!a.reached)
        {
            if (whyUnreached.empty()) whyUnreached = host + ": " + a.error;
            d.notes.push_back(host + " wasn't reached: " + a.error);
            continue;
        }
        Candidate c;
        std::string error;
        bool ok = OpenSigned(a.text, keys, st.retired, c.o, error) == Check::Good;
        if (ok && !ParseManifest(c.o.payload, c.m, error))
        {
            error = "it is signed, but wrong inside (" + error + ")";
            ok = false;
        }
        if (!ok)
        {
            if (whyUntrusted.empty()) whyUntrusted = host + ": " + error;
            d.notes.push_back("the update file from " + host + " is not used: " + error);
            continue;
        }
        if (c.m.sequence < st.sequence || Older(c.m.version, st.minimum))
        {
            whyOld = host;
            d.notes.push_back("the update file from " + host + " is older than one already seen (" + c.m.version + ")");
            continue;
        }
        c.hash = Sha256Hex(c.o.payload);
        c.from = &a;
        good.push_back(c);
    }

    if (good.empty())
    {
        // the most telling reason first
        if (!whyUntrusted.empty())
        {
            d.outcome = Outcome::NotTrusted;
            d.message = "The update information can't be trusted (" + whyUntrusted + "). Nothing was changed.";
        }
        else if (!whyOld.empty())
        {
            d.outcome = Outcome::Old;
            d.message = whyOld + " gives older update information than this program has already seen. Nothing was changed.";
        }
        else
        {
            d.outcome = Outcome::Unreachable;
            d.message = whyUnreached.empty() ? "No update address is known." : whyUnreached;
        }
        return d;
    }

    // (stable: among equals the address asked first)
    auto best = std::max_element(good.begin(), good.end(), [](const Candidate& a, const Candidate& b) { return a.m.sequence < b.m.sequence; });
    const bool differs = std::any_of(good.begin(), good.end(), [&](const Candidate& c) { return c.m.sequence == best->m.sequence && c.hash != best->hash; });
    if (differs || (best->m.sequence == st.sequence && !st.hash.empty() && best->hash != st.hash))
    {
        d.outcome = Outcome::Conflict;
        d.message = "Two different update files are signed under the same number. That must never happen, so nothing was installed: "
                    "please report it on the project's page.";
        d.notes.push_back("two different update files with the number " + std::to_string(best->m.sequence));
        return d;
    }

    d.manifest = best->m;
    st.sequence = best->m.sequence;
    st.hash = best->hash;
    st.signers = best->o.signers;
    if (st.minimum.empty() || Older(st.minimum, best->m.minimum)) st.minimum = best->m.minimum;
    if (!best->m.addresses.empty()) st.addresses = best->m.addresses;
    if (best->m.expires <= now)
    {
        d.outcome = Outcome::Expired;
        d.message = "The update information was valid until " + Date(best->m.expires) + " only, and today is " + Date(now) +
                    " by this device's clock. If that date is right, there is no newer information yet.";
        return d;
    }
    d.outcome = Outcome::Good;
    d.addresses.push_back(best->from->address);
    for (const Address& a : AddressesFor(st))
        if (!Has(d.addresses, a)) d.addresses.push_back(a);
    return d;
}

// ---- asking
std::vector<Address> AddressesFor(const State& state)
{
    std::vector<Address> out = state.addresses;
    for (const Address& a : BuiltInAddresses())
        if (!Has(out, a)) out.push_back(a);
    return out;
}

std::string FileUrl(const Address& a, const std::string& version, const std::string& name)
{
    return a.url + (a.kind == Address::Kind::GitHub ? "/releases/download/" : "/") + version + "/" + name;
}

namespace
{
// A GitHub repository's signed files: those of its newest releases that have one. GitHub's list
// isn't signed, so only version tags are taken from it, never an address or a text.
// The next one is only fetched when the one before isn't properly signed (a release gone wrong).
std::vector<Answer> AskGitHub(const Address& address, const FetchFn& fetch, const std::function<bool(const std::string&)>& isSigned)
{
    Answer a{ address, false, {}, {} };
    std::string body;
    const std::string repo = address.url.substr(std::min(address.url.size(), std::string("https://github.com/").size()));
    if (!fetch("https://api.github.com/repos/" + repo + "/releases?per_page=20", body, a.error)) return { a };
    const nlohmann::json list = nlohmann::json::parse(body, nullptr, false);
    if (!list.is_array())
    {
        a.error = "its list of releases couldn't be read";
        return { a };
    }
    std::vector<std::pair<std::array<int, 3>, std::string>> tags;
    for (const auto& r : list)
    {
        if (!r.is_object()) continue;
        auto draft = r.find("draft"), tag = r.find("tag_name"), assets = r.find("assets");
        if ((draft != r.end() && draft->is_boolean() && draft->get<bool>()) || tag == r.end() || !tag->is_string() ||
            assets == r.end() || !assets->is_array())
            continue;
        std::array<int, 3> v{};
        if (!ParseVersion(tag->get<std::string>(), v)) continue;
        for (const auto& f : *assets)
            if (f.is_object() && f.contains("name") && f.at("name").is_string() && f.at("name").get<std::string>() == kSignedFileName)
            {
                tags.push_back({ v, tag->get<std::string>() });
                break;
            }
    }
    std::sort(tags.rbegin(), tags.rend());
    if (tags.empty())
    {
        a.error = "none of its releases has a signed update file";
        return { a };
    }
    std::vector<Answer> out;
    for (size_t i = 0; i < tags.size() && i < kGitHubTries; i++)
    {
        Answer x{ address, false, {}, {} };
        x.reached = fetch(FileUrl(address, tags[i].second, kSignedFileName), x.text, x.error);
        out.push_back(std::move(x));
        if (out.back().reached && isSigned(out.back().text)) break;
    }
    return out;
}
}   // namespace

Decision AskAddresses(const std::vector<Address>& addresses, const std::vector<PublicKey>& keys, const State& state, uint64_t now,
                      bool all, const FetchFn& fetch)
{
    // (a clock set back makes the last time lie in the future: ask all then too)
    if (state.askedAll > now || now - state.askedAll >= kWeek) all = true;
    auto isSigned = [&](const std::string& text) {
        Opened o;
        std::string error;
        return OpenSigned(text, keys, state.retired, o, error) == Check::Good;
    };
    std::vector<Answer> answers;
    size_t asked = 0;
    for (const Address& a : addresses)
    {
        asked++;
        if (a.kind == Address::Kind::GitHub)
        {
            for (Answer& x : AskGitHub(a, fetch, isSigned)) answers.push_back(std::move(x));
        }
        else
        {
            Answer x{ a, false, {}, {} };
            x.reached = fetch(a.url + "/" + kSignedFileName, x.text, x.error);
            answers.push_back(std::move(x));
        }
        if (!all && Decide(answers, keys, state, now).outcome == Outcome::Good) break;
    }
    Decision d = Decide(answers, keys, state, now);
    // (a look nobody answered, e.g. without a network, doesn't count: the next start tries again)
    if (asked == addresses.size() && std::any_of(answers.begin(), answers.end(), [](const Answer& a) { return a.reached; }))
        d.state.askedAll = now;
    return d;
}

// ---- is it newer
Offer OfferFor(const Manifest& m, const std::string& ourVersion, const std::string& ourCommit, uint64_t ourBuilt)
{
    std::array<int, 3> theirs{}, ours{};
    if (!ParseVersion(m.version, theirs)) return Offer::None;
    const bool release = ParseVersion(ourVersion, ours);
    // (a development build: "v0.1.0-5-gabc1234" counts as v0.1.0, anything else as older than all)
    if (!release && !ParseVersion(ourVersion, ours, true)) ours = { 0, 0, 0 };
    // built from the very commit the offered release names, under another version string: the
    // same program (a release packaged before its tag existed called itself by git describe,
    // v0.1.52 as "v0.1.51-10-gb56f84e", and was offered itself after every update, Sentry
    // RECOMPARCH-B). Such a build is never offered a redone release of its own commit either; a
    // redone release is only found by its packaging time below when the version strings match.
    if (theirs != ours && !m.commit.empty() && ourCommit.size() == 40 && m.commit == ourCommit) return Offer::None;
    if (theirs != ours) return theirs > ours ? Offer::Newer : Offer::None;
    if (!release) return Offer::None;
    if (ourBuilt)
    {
        for (const FileRecord& f : m.files)
            if (f.platform == kPlatform && f.kind == "list") return f.built > ourBuilt ? Offer::Rebuilt : Offer::None;
        return Offer::None;
    }
    return !m.commit.empty() && ourCommit.size() == 40 && m.commit != ourCommit ? Offer::Rebuilt : Offer::None;
}

std::string ChangesSince(const Manifest& m, const std::string& ourVersion)
{
    std::array<int, 3> ours{}, offered{};
    if (!ParseVersion(ourVersion, ours, true)) ours = { 0, 0, 0 };
    ParseVersion(m.version, offered);
    std::string out;
    for (const Change& c : m.changes)
    {
        std::array<int, 3> v{};
        // (a redone release of our own version shows that version's changes)
        if (!ParseVersion(c.version, v) || v > offered || (v <= ours && v != offered) || c.notes.empty()) continue;
        out += (out.empty() ? "" : "\n\n") + c.notes;
    }
    return out;
}
}   // namespace update

// SPDX-License-Identifier: GPL-3.0-or-later
// The signed update file (manifest.h).
#include "manifest.h"
#include "../sha256.h"

#include <monocypher-ed25519.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <string_view>

namespace update
{
namespace
{
constexpr const char* kFirstLine = "recomparch-signed-update 1";
constexpr size_t kMaxSignatures = 8;
constexpr uint64_t kMaxTime = 32503680000ull;   // the year 3000: a time after it is nonsense

bool IsHex(const std::string& s, size_t digits)
{
    return s.size() == digits && s.find_first_not_of("0123456789abcdef") == std::string::npos;
}

bool PlainByte(unsigned char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_';
}

// A file name that is safe in an address and on disk: no separators, spaces, quotes or control bytes
bool PlainName(const std::string& s)
{
    return !s.empty() && s.size() <= 200 && s[0] != '.' && std::all_of(s.begin(), s.end(), PlainByte);
}

// Reads fields by type: a missing one, or one of another type, fails the whole manifest
struct Reader
{
    bool ok = true;
    std::string why;

    void Bad(const std::string& what)
    {
        if (ok) why = what;
        ok = false;
    }
    std::string Str(const nlohmann::json& o, const char* key, size_t most, bool required = true)
    {
        auto it = o.find(key);
        if (it == o.end() && !required) return {};
        if (it == o.end() || !it->is_string() || it->get_ref<const std::string&>().size() > most)
        {
            Bad(std::string("the field ") + key);
            return {};
        }
        return it->get<std::string>();
    }
    uint64_t Num(const nlohmann::json& o, const char* key)
    {
        auto it = o.find(key);
        if (it == o.end() || !it->is_number_unsigned())
        {
            Bad(std::string("the field ") + key);
            return 0;
        }
        return it->get<uint64_t>();
    }
    // a list of at most `most` entries (an empty one when it is missing)
    const nlohmann::json& List(const nlohmann::json& o, const char* key, size_t most)
    {
        static const nlohmann::json none = nlohmann::json::array();
        auto it = o.find(key);
        if (it == o.end()) return none;
        if (!it->is_array() || it->size() > most)
        {
            Bad(std::string("the list ") + key);
            return none;
        }
        return *it;
    }
};
}   // namespace

std::string ToHex(const uint8_t* p, size_t n)
{
    static const char* const kDigits = "0123456789abcdef";
    std::string s;
    for (size_t i = 0; i < n; i++)
    {
        s += kDigits[p[i] >> 4];
        s += kDigits[p[i] & 15];
    }
    return s;
}

bool FromHex(const std::string& hex, uint8_t* out, size_t n)
{
    if (!IsHex(hex, n * 2)) return false;
    auto digit = [](char c) { return (uint8_t)(c <= '9' ? c - '0' : c - 'a' + 10); };
    for (size_t i = 0; i < n; i++) out[i] = (uint8_t)(digit(hex[2 * i]) << 4 | digit(hex[2 * i + 1]));
    return true;
}

std::string Sha256Hex(const std::string& data)
{
    Sha256 s;
    s.Add((const uint8_t*)data.data(), data.size());
    return s.Hex();
}

std::string KeyId(const std::array<uint8_t, 32>& key)
{
    return Sha256Hex(std::string((const char*)key.data(), key.size())).substr(0, 16);
}

bool KeyFromHex(const std::string& hex, bool spare, PublicKey& out)
{
    out = {};
    if (!FromHex(hex, out.bytes.data(), out.bytes.size())) return false;
    // (a value with nothing in it is no key anyone made)
    if (std::all_of(out.bytes.begin(), out.bytes.end(), [](uint8_t b) { return b == 0; })) return false;
    out.spare = spare;
    out.id = KeyId(out.bytes);
    return true;
}

bool AddressAllowed(const std::string& url)
{
    constexpr std::string_view kHttps = "https://";
    if (!url.starts_with(kHttps) || url.size() > 300 || url.back() == '/') return false;
    const std::string rest = url.substr(kHttps.size());
    const std::string host = rest.substr(0, rest.find('/'));
    // (no user@host, port or query: an address here is a plain place)
    if (host.find('.') == std::string::npos || host.front() == '.' || host.back() == '.') return false;
    if (rest.find("..") != std::string::npos || rest.find("//") != std::string::npos) return false;
    return std::all_of(rest.begin(), rest.end(), [](unsigned char c) { return c == '/' || PlainByte(c); });
}

const FileRecord* Manifest::Find(const std::string& platform, const std::string& kind) const
{
    for (const FileRecord& f : files)
        if (f.platform == platform && f.kind == kind) return &f;
    return nullptr;
}

bool ParseVersion(const std::string& v, std::array<int, 3>& out, bool prefix)
{
    if (v.empty() || v[0] != 'v') return false;
    size_t at = 1;
    for (int i = 0; i < 3; i++)
    {
        if (i > 0 && (at >= v.size() || v[at++] != '.')) return false;
        int digits = 0, n = 0;
        // (at most 6 digits: more would not fit an int and is no version of ours)
        for (; at < v.size() && v[at] >= '0' && v[at] <= '9'; at++, digits++)
        {
            if (digits == 6) return false;
            n = n * 10 + (v[at] - '0');
        }
        if (digits == 0) return false;
        out[i] = n;
    }
    return prefix || at == v.size();
}

std::string SignedBytes(const std::string& payload) { return kSignedPrefix + payload; }

std::string WriteSigned(const std::string& payload, const std::vector<Signature>& signatures)
{
    std::string s = std::string(kFirstLine) + "\n";
    for (const Signature& sig : signatures) s += "sig " + sig.keyId + " " + ToHex(sig.bytes.data(), sig.bytes.size()) + "\n";
    return s + "\n" + payload;
}

Check OpenSigned(const std::string& text, const std::vector<PublicKey>& keys, const std::vector<std::string>& retired,
                 Opened& out, std::string& error)
{
    out = {};
    error = "it isn't a signed update file";
    if (text.size() > kMaxSignedFile) return Check::NotSigned;
    // the lines up to the empty one: each ends with a plain \n, so there is one way to read them
    size_t at = 0;
    auto line = [&](std::string& l) {
        const size_t end = text.find('\n', at);
        if (end == std::string::npos || end - at > 200) return false;
        l = text.substr(at, end - at);
        at = end + 1;
        return true;
    };
    std::string l;
    if (!line(l) || l != kFirstLine) return Check::NotSigned;
    std::vector<Signature> signatures;
    for (;;)
    {
        if (!line(l)) return Check::NotSigned;
        if (l.empty()) break;
        // "sig " + 16 digits + " " + 128 digits
        Signature s;
        if (l.size() != 4 + 16 + 1 + 128 || !l.starts_with("sig ") || l[20] != ' ' || signatures.size() == kMaxSignatures ||
            !IsHex(l.substr(4, 16), 16) || !FromHex(l.substr(21), s.bytes.data(), s.bytes.size()))
            return Check::NotSigned;
        s.keyId = l.substr(4, 16);
        for (const Signature& other : signatures)
            if (other.keyId == s.keyId) return Check::NotSigned;   // (one signature per key)
        signatures.push_back(s);
    }
    if (signatures.empty()) return Check::NotSigned;

    const std::string payload = text.substr(at);
    const std::string covered = SignedBytes(payload);
    bool sawRetired = false;
    for (const Signature& s : signatures)
    {
        auto key = std::find_if(keys.begin(), keys.end(), [&](const PublicKey& k) { return k.id == s.keyId; });
        if (key == keys.end()) continue;   // (a newer key this program doesn't know yet)
        if (std::find(retired.begin(), retired.end(), s.keyId) != retired.end())
        {
            sawRetired = true;
            continue;
        }
        if (crypto_ed25519_check(s.bytes.data(), key->bytes.data(), (const uint8_t*)covered.data(), covered.size()) != 0)
        {
            out = {};
            error = "its signature is wrong: it was changed after it was signed, or damaged on the way";
            return Check::WrongSignature;
        }
        out.signers.push_back(s.keyId);
        out.bySpare = out.bySpare || key->spare;
    }
    if (out.signers.empty())
    {
        error = sawRetired ? "it is signed only with a key that is no longer valid" : "it is signed with a key this version doesn't know";
        return Check::UnknownKey;
    }
    out.payload = payload;
    error.clear();
    return Check::Good;
}

bool ParseManifest(const std::string& payload, Manifest& out, std::string& error)
{
    out = {};
    const nlohmann::json j = nlohmann::json::parse(payload, nullptr, false);
    if (!j.is_object())
    {
        error = "it can't be read";
        return false;
    }
    Reader r;
    if (r.Num(j, "format") != 1) r.Bad("its format is a newer one");
    out.sequence = r.Num(j, "sequence");
    out.version = r.Str(j, "version", 32);
    out.commit = r.Str(j, "commit", 40, false);
    out.minimum = r.Str(j, "minimum", 32);
    out.created = r.Num(j, "created");
    out.expires = r.Num(j, "expires");
    out.title = r.Str(j, "title", 200, false);
    out.page = r.Str(j, "page", 300, false);
    for (const auto& c : r.List(j, "changes", 100))
    {
        if (!c.is_object()) { r.Bad("the list changes"); break; }
        out.changes.push_back({ r.Str(c, "version", 32), r.Str(c, "notes", 64 * 1024) });
    }
    for (const auto& a : r.List(j, "addresses", 8))
    {
        if (!a.is_object()) { r.Bad("the list addresses"); break; }
        Address x;
        const std::string kind = r.Str(a, "kind", 16);
        x.url = r.Str(a, "url", 300);
        // (a kind this version doesn't know was added by a later one: left out, not an error)
        if (kind != "github" && kind != "static") continue;
        x.kind = kind == "github" ? Address::Kind::GitHub : Address::Kind::Static;
        if (!AddressAllowed(x.url)) r.Bad("an address");
        out.addresses.push_back(x);
    }
    for (const auto& f : r.List(j, "files", 64))
    {
        if (!f.is_object()) { r.Bad("the list files"); break; }
        FileRecord x;
        x.platform = r.Str(f, "platform", 40);
        x.kind = r.Str(f, "kind", 16);
        x.name = r.Str(f, "name", 200);
        x.size = r.Num(f, "size");
        x.sha256 = r.Str(f, "sha256", 64);
        x.built = r.Num(f, "built");
        if (!PlainName(x.name) || !IsHex(x.sha256, 64) || x.size == 0) r.Bad("a file's entry");
        if (out.Find(x.platform, x.kind)) r.Bad("a file listed twice");
        out.files.push_back(x);
    }
    for (const auto& k : r.List(j, "retired", 16))
    {
        if (!k.is_string() || !IsHex(k.get_ref<const std::string&>(), 16)) { r.Bad("the list retired"); break; }
        out.retired.push_back(k.get<std::string>());
    }
    // what must hold between the fields
    if (r.ok)
    {
        std::array<int, 3> version{}, minimum{};
        if (!ParseVersion(out.version, version) || !ParseVersion(out.minimum, minimum)) r.Bad("a version number");
        else if (version < minimum) r.Bad("its version is older than the smallest one it allows");
        if (out.sequence == 0) r.Bad("its number");
        if (out.created >= out.expires || out.expires > kMaxTime) r.Bad("its dates");
        if (!out.commit.empty() && !IsHex(out.commit, 40)) r.Bad("the field commit");
        if (!out.page.empty() && !out.page.starts_with("https://")) r.Bad("the field page");
        if (out.files.empty()) r.Bad("it lists no files");
    }
    error = r.why;
    return r.ok;
}

std::string WriteManifest(const Manifest& m)
{
    using J = nlohmann::ordered_json;
    J j;
    j["format"] = 1u;
    j["sequence"] = m.sequence;
    j["version"] = m.version;
    j["commit"] = m.commit;
    j["minimum"] = m.minimum;
    j["created"] = m.created;
    j["expires"] = m.expires;
    j["title"] = m.title;
    j["page"] = m.page;
    j["changes"] = J::array();
    for (const Change& c : m.changes) j["changes"].push_back(J{ { "version", c.version }, { "notes", c.notes } });
    j["addresses"] = J::array();
    for (const Address& a : m.addresses)
        j["addresses"].push_back(J{ { "kind", a.kind == Address::Kind::GitHub ? "github" : "static" }, { "url", a.url } });
    j["files"] = J::array();
    for (const FileRecord& f : m.files)
        j["files"].push_back(J{ { "platform", f.platform }, { "kind", f.kind }, { "name", f.name }, { "size", f.size },
                                { "sha256", f.sha256 }, { "built", f.built } });
    j["retired"] = m.retired;
    // (text that isn't UTF-8 is replaced, not thrown on: the notes are a file someone wrote)
    return j.dump(1, ' ', false, J::error_handler_t::replace) + "\n";
}
}   // namespace update

// SPDX-License-Identifier: GPL-3.0-or-later
// The Vita's encrypted games at install (vita_plain.h).
#include "vita_plain.h"
#include <algorithm>
#include <cstring>
#if RECOMP_PLAYER_KEYS
#include <mutex>
#include "vita_decrypt/vita_self_decrypt.h"
#endif

namespace
{
template <typename T> bool Read(const VitaBytes& f, uint64_t at, T& out)
{
    if (at > f.size() || sizeof(T) > f.size() - at) return false;
    std::memcpy(&out, f.data() + at, sizeof(T));
    return true;
}

// A content ID as it is written in a file: printable letters up to the first zero, at most `room` bytes
std::string IdAt(const VitaBytes& f, size_t at, size_t room)
{
    if (at > f.size() || room > f.size() - at) return {};
    std::string id;
    for (size_t i = 0; i < room && f[at + i]; i++)
    {
        const uint8_t c = f[at + i];
        if (c < 0x20 || c > 0x7e) return {};
        id += (char)c;
    }
    return id.size() >= 7 ? id : std::string();
}

constexpr size_t kLicenceSize = 512;                 // a Vita licence (.rif / work.bin)
constexpr size_t kLicenceIdAt = 0x10, kLicenceKeyAt = 0x50;
std::string LicenceId(const std::vector<uint8_t>& f) { return VitaPlain_LicenceContentId(f); }
}   // namespace

const GameLicenceKind kVitaLicence = { "Vita", "licence file (.rif or work.bin)", kLicenceSize, kLicenceSize, LicenceId };

bool VitaPlain_IsSelf(const VitaBytes& f)
{
    uint32_t magic = 0, version = 0;
    return Read(f, 0, magic) && magic == 0x00454353 && Read(f, 4, version) && version == 3;
}

bool VitaPlain_IsEncrypted(const VitaBytes& f)
{
    if (!VitaPlain_IsSelf(f)) return false;
    // the SELF header names the segment table (at 32 + 56) and the open ELF header its length (e_phnum at 44)
    uint64_t elf_at = 0, table = 0;
    uint16_t phnum = 0;
    if (!Read(f, 32 + 32, elf_at) || !Read(f, 32 + 56, table)) return false;
    // (both places checked against the file before an offset is added to them, so the sums can't wrap around)
    if (elf_at > f.size() || table > f.size() || !Read(f, elf_at + 44, phnum)) return false;
    for (uint16_t i = 0; i < phnum && i < 64; i++)
    {
        uint32_t plain = 0;
        if (!Read(f, table + (uint64_t)i * 32 + 24, plain)) return false;
        if (plain != 2) return true;   // 2: plain (as tools/vita/container.py reads it); anything else is encrypted
    }
    return false;
}

std::string VitaPlain_ContentId(const VitaBytes& f)
{
    if (!VitaPlain_IsSelf(f)) return {};
    uint64_t at = 0;
    if (!Read(f, 32 + 72, at)) return {};   // the control blocks: type, size (with its 16-byte head), "another follows"
    for (int n = 0; n < 8; n++)
    {
        uint32_t type = 0, size = 0;
        uint64_t more = 0;
        if (!Read(f, at, type) || !Read(f, at + 4, size) || !Read(f, at + 8, more)) return {};
        if (type == 5) return IdAt(f, at + 16 + 0x10, 0x30);   // the licence block: the content ID at 0x10 of its body
        if (!more || size < 16) return {};
        at += size;
    }
    return {};
}

std::string VitaPlain_LicenceContentId(const VitaBytes& f)
{
    if (f.size() != kLicenceSize) return {};
    return IdAt(f, kLicenceIdAt, 0x30);
}

#if RECOMP_PLAYER_KEYS
namespace
{
// One decryption at a time: the getter's list of missing names belongs to the run holding the lock
std::mutex g_lock;
struct Getter
{
    const NamedKeys* keys;
    std::vector<std::string>* missing;
};
bool Get(void* ctx, const char* name, size_t size, uint8_t* out)
{
    auto* g = (Getter*)ctx;
    auto it = g->keys->find(name);
    if (it != g->keys->end() && it->second.size() == size)
    {
        std::memcpy(out, it->second.data(), size);
        return true;
    }
    // missing, or of another size (counts as missing; the key file's own check names a wrong size when it is added)
    if (std::find(g->missing->begin(), g->missing->end(), name) == g->missing->end()) g->missing->push_back(name);
    return false;
}

// Overwrites the stack below the caller, where the decryption's frames were (noinline: its own frame lies there)
#if defined(_MSC_VER)
__declspec(noinline)
#else
__attribute__((noinline))
#endif
void ScrubStack()
{
    volatile uint8_t junk[16 * 1024];
    for (size_t i = 0; i < sizeof(junk); i++) junk[i] = 0;
}
}   // namespace
#endif

VitaDecrypt VitaPlain_Decrypt(const VitaBytes& self, const VitaBytes& licence, const NamedKeys& keys, VitaBytes& plain,
                              std::vector<std::string>& missing)
{
    plain.clear();
    missing.clear();
#if RECOMP_PLAYER_KEYS
    if (!VitaPlain_IsSelf(self)) return VitaDecrypt::Damaged;
    if (licence.size() != kLicenceSize) return VitaDecrypt::WontOpen;
    std::lock_guard<std::mutex> one_at_a_time(g_lock);
    Getter g{ &keys, &missing };
    VitaBytes work = self;
    uint8_t klic[16];
    std::memcpy(klic, licence.data() + kLicenceKeyAt, 16);
    const VitaSelfResult r = VitaSelf_Decrypt(work, klic, VitaKeyGet{ Get, &g });
    volatile uint8_t* k = klic;
    for (int i = 0; i < 16; i++) k[i] = 0;
    ScrubStack();
    switch (r)
    {
    case VitaSelfResult::Ok:
        if (VitaPlain_IsEncrypted(work)) { std::fill(work.begin(), work.end(), 0); return VitaDecrypt::Damaged; }   // (a segment left)
        plain = std::move(work);
        return VitaDecrypt::Ok;
    case VitaSelfResult::Missing: return VitaDecrypt::MissingValues;
    case VitaSelfResult::WontOpen: return VitaDecrypt::WontOpen;
    case VitaSelfResult::Damaged: return VitaDecrypt::Damaged;
    case VitaSelfResult::Unsupported: return VitaDecrypt::Unsupported;
    }
    return VitaDecrypt::Damaged;
#else
    (void)self; (void)licence; (void)keys;
    return VitaDecrypt::NotSupported;
#endif
}

std::string VitaPlain_DecryptMessage(VitaDecrypt r, const std::vector<std::string>& missing)
{
    std::string names;
    for (auto& n : missing) names += (names.empty() ? "" : ", ") + n;
    switch (r)
    {
    case VitaDecrypt::Ok: return {};
    case VitaDecrypt::MissingValues:
        return "This game needs " + std::string(missing.size() == 1 ? "a value that isn't" : "values that aren't") + " in your Vita key file: " + names + ".";
    case VitaDecrypt::WontOpen: return kGameLicenceRefused;
    case VitaDecrypt::Damaged: return "Damaged or incomplete: a program file of the game.";
    case VitaDecrypt::Unsupported: return "Needs something this version doesn't have: a kind of program that isn't a game's.";
    case VitaDecrypt::NotSupported: return "This Vita game is encrypted, which this version of the program doesn't read.";
    }
    return {};
}

std::vector<std::pair<std::string, size_t>> VitaPlain_KeyNames()
{
    std::vector<std::pair<std::string, size_t>> names;
#if RECOMP_PLAYER_KEYS
    size_t n = 0;
    const VitaKeyName* k = VitaSelf_KeyNames(&n);
    for (size_t i = 0; i < n; i++) names.push_back({ k[i].name, k[i].size });
#endif
    return names;
}

VitaOpenResult VitaPlain_Open(std::vector<VitaProgramFile>& programs, const std::string& game_name, const std::filesystem::path& picked,
                              const std::filesystem::path* chosen_licence)
{
    VitaOpenResult r;
    // Which programs are encrypted (and the game's content ID, from the first that carries one)
    std::vector<size_t> locked;
    std::string id;
    for (size_t i = 0; i < programs.size(); i++)
        if (VitaPlain_IsEncrypted(programs[i].bytes))
        {
            locked.push_back(i);
            if (id.empty()) id = VitaPlain_ContentId(programs[i].bytes);
        }
    if (locked.empty())
    {
        r.what = VitaOpen::Plain;   // already readable: no key file, no licence
        return r;
    }
    const std::string what = "This Vita game";
    // Without player keys: refused politely (nothing is asked for)
    if (!PlayerKey_Supported())
    {
        r.message = PlayerKey_NeededError(PlayerKey::Vita, what);
        return r;
    }
    // A program with no content ID can't be matched to a licence: it isn't a game as sold
    if (id.empty())
    {
        r.what = VitaOpen::Refused;
        r.message = kGameLicenceRefused;
        return r;
    }
    // Everything secret or decrypted in here is overwritten however this ends (an exception for want of memory too)
    struct Secrets
    {
        KeyBytes text;
        std::string s;
        VitaBytes licence;
        NamedKeys keys;
        std::vector<VitaBytes> plain;
        ~Secrets()
        {
            PlayerKey_Wipe(text.data(), text.size());
            PlayerKey_Wipe(s.data(), s.size());
            GameLicence_Wipe(licence);
            PlayerKey_WipeNamed(keys);
            for (VitaBytes& p : plain) PlayerKey_Wipe(p.data(), p.size());
        }
    } secret;
    // The console key file first (one file for every game), then this game's licence
    KeyBytes& text = secret.text;
    if (!PlayerKey_Load(PlayerKey::Vita, text))
    {
        PlayerKey_Wipe(text.data(), text.size());
        r.what = VitaOpen::AskKeyFile;
        r.message = PlayerKey_NeededError(PlayerKey::Vita, what);   // "... the Vita key file is needed." (PlayerKey_IsMissingError)
        return r;
    }
    VitaBytes& licence = secret.licence;
    const LicenceFind found = chosen_licence ? GameLicence_Check(kVitaLicence, *chosen_licence, id, licence)
                                             : GameLicence_Find(kVitaLicence, picked, id, licence);
    if (found != LicenceFind::Found)
    {
        PlayerKey_Wipe(text.data(), text.size());
        GameLicence_Wipe(licence);
        if (found == LicenceFind::OtherGame) r.message = kGameLicenceRefused;   // (Refused)
        else
        {
            r.what = VitaOpen::AskLicence;
            r.message = GameLicence_Question(kVitaLicence, game_name);
        }
        return r;
    }
    NamedKeys& keys = secret.keys;
    std::string error, &s = secret.s;
    s.assign((const char*)text.data(), text.size());   // (by address: see PlayerKey_ParseFile's ReadKeyText)
    const bool parsed = PlayerKey_ParseNamed(s, keys, error);   // (PlayerKey_Load checked its form already)
    PlayerKey_Wipe(s.data(), s.size());
    PlayerKey_Wipe(text.data(), text.size());
    if (!parsed)
    {
        GameLicence_Wipe(licence);
        r.what = VitaOpen::AskKeyFile;
        r.message = error;
        return r;
    }
    // Every encrypted program, each into a buffer of its own; the game's files change only when all opened
    std::vector<VitaBytes>& plain = secret.plain;
    plain.resize(locked.size());
    VitaDecrypt d = VitaDecrypt::Ok;
    size_t bad = 0;
    for (size_t n = 0; n < locked.size() && d == VitaDecrypt::Ok; n++)
    {
        d = VitaPlain_Decrypt(programs[locked[n]].bytes, licence, keys, plain[n], r.missing);
        bad = locked[n];
    }
    PlayerKey_WipeNamed(keys);
    GameLicence_Wipe(licence);
    if (d != VitaDecrypt::Ok)
    {
        for (VitaBytes& p : plain) std::fill(p.begin(), p.end(), 0);
        r.message = VitaPlain_DecryptMessage(d, r.missing);
        switch (d)
        {
        case VitaDecrypt::MissingValues: r.what = VitaOpen::AskKeyFile; break;
        case VitaDecrypt::Damaged: r.what = VitaOpen::Damaged; r.message = "Damaged or incomplete: " + programs[bad].path + "."; break;
        case VitaDecrypt::Unsupported: r.what = VitaOpen::PartMissing; break;
        default: r.what = VitaOpen::Refused; break;
        }
        return r;
    }
    for (size_t n = 0; n < locked.size(); n++) programs[locked[n]].bytes = std::move(plain[n]);
    r.what = VitaOpen::Plain;
    r.missing.clear();
    return r;
}

// The Vita key file's check before it is saved (player_key.h PlayerKey_SetValueCheck): every value whose name the
// decryption knows must have its size; vita_ names it doesn't know are kept (values for later parts).
static bool CheckVitaValues(const NamedKeys& values, std::string& error)
{
    for (auto& [name, size] : VitaPlain_KeyNames())
        if (values.count(name) && !PlayerKey_CheckNamedSize(values, name, size, error)) return false;
    return true;
}
// Set wherever this file is linked in (the slot it fills is constant-initialised, so the start order doesn't matter)
[[maybe_unused]] static const bool g_vitaValueCheckSet = (PlayerKey_SetValueCheck(PlayerKey::Vita, CheckVitaValues), true);

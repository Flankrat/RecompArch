// SPDX-License-Identifier: GPL-3.0-or-later
#include "psp_plain.h"
#include <algorithm>
#include <cstring>
#if RECOMP_PLAYER_KEYS
#include "psp_decrypt/psp_key_slots.h"
#include "psp_decrypt/psp_prx_decrypt.h"
#endif

static uint32_t Le32(const PspBytes& b, size_t at) { uint32_t v; std::memcpy(&v, b.data() + at, 4); return v; }

bool PspPlain_IsEncrypted(const PspBytes& f) { return f.size() >= 0x150 && std::memcmp(f.data(), "~PSP", 4) == 0; }
bool PspPlain_IsPlainElf(const PspBytes& f) { return f.size() >= 52 && std::memcmp(f.data(), "\x7f" "ELF", 4) == 0; }

std::string PspPlain_HeaderModuleName(const PspBytes& e)
{
    if (!PspPlain_IsEncrypted(e)) return {};
    const char* p = (const char*)e.data() + 0x0A;
    return std::string(p, strnlen(p, 28));
}
uint32_t PspPlain_HeaderPlainSize(const PspBytes& e) { return PspPlain_IsEncrypted(e) ? Le32(e, 0x28) : 0; }

bool PspPlain_UsableBootBin(const PspBytes& b) { return PspPlain_IsPlainElf(b); }

PspCopyCheck PspPlain_CheckCopy(const PspBytes& encrypted, const PspBytes& copy)
{
    if (PspPlain_IsEncrypted(copy)) return PspCopyCheck::StillEncrypted;
    if (!PspPlain_IsPlainElf(copy)) return PspCopyCheck::NotAProgram;
    // The module's own name stands in its module info inside the program: look for the header's name there
    std::string name = PspPlain_HeaderModuleName(encrypted);
    if (name.empty() || std::search(copy.begin(), copy.end(), name.begin(), name.end()) == copy.end()) return PspCopyCheck::OtherGame;
    if (copy.size() != PspPlain_HeaderPlainSize(encrypted)) return PspCopyCheck::OtherSize;
    return PspCopyCheck::Ok;
}

std::string PspPlain_CopyMessage(PspCopyCheck r, const PspBytes& encrypted)
{
    switch (r)
    {
    case PspCopyCheck::Ok: return {};
    case PspCopyCheck::OtherSize: return "This copy may be from another version of the game. Use it anyway?";
    case PspCopyCheck::StillEncrypted: return "This copy is still encrypted.";
    case PspCopyCheck::NotAProgram: return "This file is damaged.";
    case PspCopyCheck::OtherGame: return "This is the program of another game (not " + PspPlain_HeaderModuleName(encrypted) + ").";
    }
    return {};
}

#if RECOMP_PLAYER_KEYS
static std::vector<std::string>* g_missing = nullptr;     // set during one PspPlain_Decrypt (installs run one at a time)

static void ForSlots(void (*fn)(PspKeySlot&, void*), void* ctx)
{
    size_t n;
    PspKeySlot* s = psp_kirk_slots(&n);
    for (size_t i = 0; i < n; i++) fn(s[i], ctx);
    s = psp_prx_slots(&n);
    for (size_t i = 0; i < n; i++) fn(s[i], ctx);
}

extern "C" int psp_key_need(const void* p)
{
    struct Find { const void* p; PspKeySlot* hit; } f{p, nullptr};
    ForSlots([](PspKeySlot& s, void* c) { auto* f = (Find*)c; if (s.buf == f->p) f->hit = &s; }, &f);
    if (!f.hit) return 0;                                      // not one of ours: never happens, refuse rather than use it
    if (f.hit->loaded) return 1;
    if (g_missing && std::find(g_missing->begin(), g_missing->end(), f.hit->name) == g_missing->end()) g_missing->push_back(f.hit->name);
    return 0;
}

static void Wipe(PspKeySlot& s, void*) { volatile uint8_t* b = (volatile uint8_t*)s.buf; for (size_t i = 0; i < s.size; i++) b[i] = 0; s.loaded = 0; }
#endif

PspDecrypt PspPlain_Decrypt(const PspBytes& encrypted, const NamedKeys& keys, PspBytes& plain, std::vector<std::string>& missing)
{
    plain.clear();
    missing.clear();
#if RECOMP_PLAYER_KEYS
    if (!PspPlain_IsEncrypted(encrypted) || encrypted.size() > 0x7fffffff) return PspDecrypt::WrongValues;
    // Fill the buffers from the player's values (a value of the wrong size is left out and so counts as missing)
    ForSlots(Wipe, nullptr);
    ForSlots([](PspKeySlot& s, void* c) {
        auto* k = (const NamedKeys*)c;
        auto it = k->find(s.name);
        if (it != k->end() && it->second.size() == s.size) { std::memcpy(s.buf, it->second.data(), s.size); s.loaded = 1; }
    }, (void*)&keys);
    PspBytes in = encrypted;                                   // the decryption works in place on its input
    in.resize(in.size() + 0x10);
    PspBytes out(in.size());
    g_missing = &missing;
    int len = pspDecryptPRX(in.data(), out.data(), (u32)encrypted.size(), nullptr);
    g_missing = nullptr;
    ForSlots(Wipe, nullptr);                                   // no value stays in memory after this
    std::fill(in.begin(), in.end(), 0);
    if (!missing.empty()) { std::fill(out.begin(), out.end(), 0); return PspDecrypt::MissingValues; }
    // The game is the check: an ELF of exactly the length the open header states
    if (len <= 0 || (size_t)len > out.size()) return PspDecrypt::WrongValues;
    out.resize(len);
    if (!PspPlain_IsPlainElf(out) || (uint32_t)len != PspPlain_HeaderPlainSize(encrypted)) { std::fill(out.begin(), out.end(), 0); return PspDecrypt::WrongValues; }
    plain = std::move(out);
    return PspDecrypt::Ok;
#else
    (void)encrypted; (void)keys;
    return PspDecrypt::NotSupported;
#endif
}

std::string PspPlain_DecryptMessage(PspDecrypt r, const std::vector<std::string>& missing)
{
    std::string names;
    for (auto& n : missing) names += (names.empty() ? "" : ", ") + n;
    switch (r)
    {
    case PspDecrypt::Ok: return {};
    case PspDecrypt::MissingValues: return "This game needs " + std::string(missing.size() == 1 ? "a value that isn't" : "values that aren't") + " in your key file: " + names + ".";
    case PspDecrypt::WrongValues: return "These values don't open this game: one of them is wrong, or the game's file is damaged.";
    case PspDecrypt::NotSupported: return "This PSP game is encrypted, which this version of the program doesn't read.";
    }
    return {};
}

std::vector<std::pair<std::string, size_t>> PspPlain_KeyNames()
{
    std::vector<std::pair<std::string, size_t>> names;
#if RECOMP_PLAYER_KEYS
    ForSlots([](PspKeySlot& s, void* c) { ((std::vector<std::pair<std::string, size_t>>*)c)->push_back({s.name, s.size}); }, &names);
#endif
    return names;
}

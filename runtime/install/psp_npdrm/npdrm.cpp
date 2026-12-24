/*
 This file is part of jpcsp.

 Jpcsp is free software: you can redistribute it and/or modify
 it under the terms of the GNU General Public License as published by
 the Free Software Foundation, either version 3 of the License, or
 (at your option) any later version.

 Jpcsp is distributed in the hope that it will be useful,
 but WITHOUT ANY WARRANTY; without even the implied warranty of
 MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 GNU General Public License for more details.

 You should have received a copy of the GNU General Public License
 along with Jpcsp.  If not, see <http://www.gnu.org/licenses/>.
 */
/* Modified for RecompArch (Dec 2026): ported to C++ from JPCSP's src/jpcsp/crypto/AMCTRL.java, PGD.java (DecryptPGD)
   and DRM.java (GetKeyFromRif, DecryptActdat, GetConsoleKey), JPCSP commit 00ac4d6daedd89c0492093ae83fb0d3d819af414.
   Every value JPCSP takes from KeyVault.java (and DRM.java's own iv table) is read by name from the player's key file
   instead (psp_npdrm.h lists the names); KeyVault.java itself was never taken. KIRK commands 4 and 7 (AES-128-CBC with
   a KIRK row as key) are done here with libkirk's AES and the player's psp_kirk_vault_* rows instead of JPCSP's
   KIRK.java; commands 5 and 8 (the console's fuse key) are refused. The PRNG header of genMode 1 comes from the
   system's random source instead of KIRK command 14. Values are copied in when a PspAmctrl is made and wiped when it
   ends. Logging, the memory-mapped context structs and the HLE module left out. */
// SPDX-License-Identifier: GPL-3.0-or-later
#include "../psp_npdrm.h"
#include <algorithm>
#include <cstring>
#include <random>

#if RECOMP_PLAYER_KEYS
extern "C" {
#include "../psp_decrypt/ext/libkirk/AES.h"
}
#endif

namespace {
const char* const kVault[] = {"psp_kirk_vault_38", "psp_kirk_vault_39", "psp_kirk_vault_3a", "psp_kirk_vault_63"};
#if RECOMP_PLAYER_KEYS
const int kVaultSeed[] = {0x38, 0x39, 0x3A, 0x63};   // the KIRK row each kVault name is (only the decryption uses it)
#endif

void Wipe(void* p, size_t n) { volatile uint8_t* b = (volatile uint8_t*)p; while (n--) *b++ = 0; }
void Put32(uint8_t* b, int at, uint32_t v) { b[at] = (uint8_t)v; b[at + 1] = (uint8_t)(v >> 8); b[at + 2] = (uint8_t)(v >> 16); b[at + 3] = (uint8_t)(v >> 24); }
void Xor(uint8_t* dst, const uint8_t* src, int n) { for (int i = 0; i < n; i++) dst[i] ^= src[i]; }
}  // namespace

std::vector<std::pair<std::string, size_t>> PspNpdrm_KeyNames()
{
#if RECOMP_PLAYER_KEYS
    std::vector<std::pair<std::string, size_t>> n = {{"psp_npdrm_amHashKey3", 16}, {"psp_npdrm_amHashKey4", 16},
        {"psp_npdrm_amHashKey5", 16}, {"psp_npdrm_drmRifKey", 16}, {"psp_npdrm_drmActdatKey", 16}, {"psp_openpsid", 16}};
    for (auto* v : kVault) n.push_back({v, 16});
    return n;
#else
    return {};
#endif
}

// ---- the BB MAC and BB cipher (JPCSP AMCTRL.java)
struct PspAmctrl::Impl {
    uint8_t hash3[16], hash4[16], hash5[16];
    uint8_t vault[4][16];
    bool have3, have4, have5, haveVault[4];
};

PspAmctrl::PspAmctrl(const NamedKeys& keys) : impl_(new Impl{})
{
    auto take = [&](const char* name, uint8_t out[16]) {
        auto it = keys.find(name);
        if (it == keys.end() || it->second.size() != 16) return false;
        std::memcpy(out, it->second.data(), 16);
        return true;
    };
    impl_->have3 = take("psp_npdrm_amHashKey3", impl_->hash3);
    impl_->have4 = take("psp_npdrm_amHashKey4", impl_->hash4);
    impl_->have5 = take("psp_npdrm_amHashKey5", impl_->hash5);
    for (int i = 0; i < 4; i++) impl_->haveVault[i] = take(kVault[i], impl_->vault[i]);
}

PspAmctrl::~PspAmctrl()
{
    Wipe(impl_, sizeof(Impl));
    delete impl_;
}

// A value the step needs: its 16 bytes, or null with its name noted
static const uint8_t* Need(bool have, const uint8_t* v, const char* name, std::vector<std::string>& missing)
{
    if (have) return v;
    if (std::find(missing.begin(), missing.end(), name) == missing.end()) missing.push_back(name);
    return nullptr;
}

// JPCSP's ScrambleBB: a KIRK header (cbc mode, 0, 0, seed, size) in buf[0..0x14) and the data behind it, then KIRK.
// cmd 4 (encrypt): the result stays behind the header (buf + 0x14); cmd 7 (decrypt): the result goes to buf[0..size).
// cmd 5 / 8 (the console's fuse key): refused. Returns false (and notes why) when it can't run.
static bool Scramble(PspAmctrl::Impl* k, uint8_t* buf, int size, int seed, int cbc, int cmd,
                     std::vector<std::string>& missing, bool& needsConsole)
{
    Put32(buf, 0, (uint32_t)cbc); Put32(buf, 4, 0); Put32(buf, 8, 0); Put32(buf, 12, (uint32_t)seed); Put32(buf, 16, (uint32_t)size);
#if RECOMP_PLAYER_KEYS
    if (cmd == 5 || cmd == 8 || seed >= 0x80) { needsConsole = true; return false; }
    const uint8_t* key = nullptr;
    for (int i = 0; i < 4; i++)
        if (kVaultSeed[i] == seed) key = Need(k->haveVault[i], k->vault[i], kVault[i], missing);
    if (!key || size <= 0 || (size & 15)) return false;
    AES_ctx aes;
    AES_set_key(&aes, key, 128);
    if (cmd == 4) AES_cbc_encrypt(&aes, buf + 0x14, buf + 0x14, size);
    else
    {
        std::vector<uint8_t> tmp(buf + 0x14, buf + 0x14 + size);
        AES_cbc_decrypt(&aes, tmp.data(), buf, size);
        Wipe(tmp.data(), tmp.size());
    }
    Wipe(&aes, sizeof(aes));
    return true;
#else
    (void)k; (void)size; (void)seed; (void)cbc; (void)cmd; (void)missing; (void)needsConsole;
    return false;
#endif
}

static int ModeSeed(int mode) { return mode == 2 ? 0x3A : 0x38; }

int PspAmctrl::MacInit(Mac& ctx, int mode)
{
    ctx.mode = mode; ctx.padSize = 0;
    std::memset(ctx.pad, 0, 16); std::memset(ctx.key, 0, 16);
    return 0;
}

int PspAmctrl::MacUpdate(Mac& ctx, const uint8_t* data, int length)
{
    if (ctx.padSize > 0x10 || length < 0) return -1;
    if (ctx.padSize + length <= 0x10)
    {
        std::memcpy(ctx.pad + ctx.padSize, data, (size_t)length);
        ctx.padSize += length;
        return 0;
    }
    const int seed = ModeSeed(ctx.mode);
    std::vector<uint8_t> buf(0x800 + 0x14, 0);
    std::memcpy(buf.data() + 0x14, ctx.pad, (size_t)ctx.padSize);
    int kLen = (ctx.padSize + length) & 0x0F;
    if (kLen == 0) kLen = 0x10;
    int nLen = ctx.padSize;
    ctx.padSize = kLen;
    const int remaining = length - kLen;
    // (JPCSP copies the new pad from data + remaining before the loop reads data: the old pad is already in buf)
    uint8_t newPad[16];
    std::memcpy(newPad, data + remaining, (size_t)kLen);
    const int block = 0x800;
    bool ok = true;
    for (int i = 0; i < remaining && ok; i++)
    {
        if (nLen == block)
        {
            Xor(buf.data() + 0x14, ctx.key, 0x10);
            ok = Scramble(impl_, buf.data(), block, seed, 4, 4, missing_, needsConsole_);
            std::memcpy(ctx.key, buf.data() + block + 4, 0x10);
            nLen = 0;
        }
        buf[0x14 + nLen] = data[i];
        nLen++;
    }
    // nLen is a multiple of 16 here (old pad + data - new pad is), as KIRK needs
    if (ok && nLen > 0)
    {
        Xor(buf.data() + 0x14, ctx.key, 0x10);
        ok = Scramble(impl_, buf.data(), nLen, seed, 4, 4, missing_, needsConsole_);
        std::memcpy(ctx.key, buf.data() + nLen + 4, 0x10);
    }
    std::memcpy(ctx.pad, newPad, (size_t)kLen);
    Wipe(buf.data(), buf.size()); Wipe(newPad, 16);
    return ok ? 0 : -1;
}

// The CMAC-like subkey step: shift left by one bit, 0x87 into the last byte when the top bit fell out
static void ShiftKey(uint8_t k[16])
{
    const uint8_t b = (k[0] & 0x80) ? 0x87 : 0;
    for (int i = 0; i < 0xF; i++) k[i] = (uint8_t)((k[i] << 1) | (k[i + 1] >> 7));
    k[0xF] = (uint8_t)((k[0xF] << 1) ^ b);
}

int PspAmctrl::MacFinal(Mac& ctx, uint8_t hash[16], const uint8_t* key)
{
    if (ctx.padSize > 0x10) return -1;
    const int seed = ModeSeed(ctx.mode);
    uint8_t buf[0x14 + 0x10] = {}, keyBuf[16], result[16];
    int r = -1;
    do
    {
        if (!Scramble(impl_, buf, 0x10, seed, 4, 4, missing_, needsConsole_)) break;   // KIRK 4 of zeros
        std::memcpy(keyBuf, buf + 0x14, 16);
        ShiftKey(keyBuf);
        if (ctx.padSize < 0x10)
        {
            ShiftKey(keyBuf);
            ctx.pad[ctx.padSize] = 0x80;
            for (int i = ctx.padSize + 1; i < 0x10; i++) ctx.pad[i] = 0;
        }
        Xor(ctx.pad, keyBuf, 0x10);
        std::memcpy(buf + 0x14, ctx.pad, 16);
        std::memcpy(result, ctx.key, 16);
        Xor(buf + 0x14, result, 0x10);
        if (!Scramble(impl_, buf, 0x10, seed, 4, 4, missing_, needsConsole_)) break;
        std::memcpy(result, buf + 0x14, 16);
        const uint8_t* h3 = Need(impl_->have3, impl_->hash3, "psp_npdrm_amHashKey3", missing_);
        if (!h3) break;
        Xor(result, h3, 16);
        if (ctx.mode == 2) { needsConsole_ = true; break; }   // JPCSP: KIRK 5 (fuse key), then KIRK 4
        if (key)
        {
            Xor(result, key, 16);
            std::memcpy(buf + 0x14, result, 16);
            if (!Scramble(impl_, buf, 0x10, seed, 4, 4, missing_, needsConsole_)) break;
            std::memcpy(result, buf + 0x14, 16);
        }
        std::memcpy(hash, result, 16);
        r = 0;
    } while (false);
    ctx.mode = 0; ctx.padSize = 0;
    std::memset(ctx.pad, 0, 16); std::memset(ctx.key, 0, 16);
    Wipe(buf, sizeof buf); Wipe(keyBuf, 16); Wipe(result, 16);
    return r;
}

int PspAmctrl::MacFinal2(Mac& ctx, const uint8_t hash[16], const uint8_t* key)
{
    uint8_t res[16] = {}, hashBuf[16] = {};
    const int mode = ctx.mode;
    if (MacFinal(ctx, res, key) != 0) return -2;
    if ((mode & 3) == 3) { if (!DecryptBBMacKey(hash, 0x63, hashBuf)) return -2; }
    else std::memcpy(hashBuf, hash, 16);
    const bool same = std::memcmp(hashBuf, res, 16) == 0;
    Wipe(res, 16); Wipe(hashBuf, 16);
    return same ? 0 : -1;
}

int PspAmctrl::CipherInit(Cipher& ctx, int mode, int genMode, uint8_t* data, const uint8_t key[16], int seed)
{
    ctx.mode = mode;
    const bool nullKey = std::all_of(key, key + 16, [](uint8_t b) { return b == 0; });
    if (genMode == 1)
    {
        if (mode == 2) { needsConsole_ = true; return -1; }    // JPCSP: KIRK 5 (fuse key)
        ctx.seed = 1;
        uint8_t header[0x24] = {};
        // JPCSP: 20 bytes from KIRK command 14 (its generator); here the system's random source
        std::random_device rd;
        for (int i = 0; i < 0x14; i++) header[i] = (uint8_t)rd();
        std::memcpy(header + 0x14, header, 0x10);
        const uint8_t* h4 = Need(impl_->have4, impl_->hash4, "psp_npdrm_amHashKey4", missing_);
        const uint8_t* h5 = Need(impl_->have5, impl_->hash5, "psp_npdrm_amHashKey5", missing_);
        if (!h4 || !h5) return -1;
        Xor(header + 0x14, h4, 16);
        if (!Scramble(impl_, header, 0x10, 0x39, 4, 4, missing_, needsConsole_)) return -1;
        Xor(header + 0x14, h5, 16);
        std::memcpy(ctx.buf, header + 0x14, 16);
        std::memcpy(data, header + 0x14, 16);
        if (!nullKey) Xor(ctx.buf, key, 16);
        Wipe(header, sizeof header);
        return 0;
    }
    if (genMode == 2)
    {
        ctx.seed = seed + 1;
        std::memcpy(ctx.buf, data, 16);
        if (!nullKey) Xor(ctx.buf, key, 16);
        return 0;
    }
    return -1;
}

// JPCSP's cipherMember: a key stream from the context's hash, KIRK 7 over a numbered list, xored into the data
static bool CipherMember(PspAmctrl::Impl* k, PspAmctrl::Cipher& ctx, uint8_t* data, int length,
                         std::vector<std::string>& missing, bool& needsConsole)
{
    if (ctx.mode == 2) { needsConsole = true; return false; }   // JPCSP: KIRK 8 (fuse key)
    const uint8_t* h4 = Need(k->have4, k->hash4, "psp_npdrm_amHashKey4", missing);
    const uint8_t* h5 = Need(k->have5, k->hash5, "psp_npdrm_amHashKey5", missing);
    if (!h4 || !h5) return false;
    std::vector<uint8_t> buf((size_t)length + 0x14, 0);
    uint8_t keyBuf1[16] = {}, keyBuf2[16];
    std::memcpy(buf.data() + 0x14, ctx.buf, 0x10);
    Xor(buf.data() + 0x14, h5, 16);
    bool ok = Scramble(k, buf.data(), 0x10, 0x39, 5, 7, missing, needsConsole);
    if (ok)
    {
        Xor(buf.data(), h4, 16);
        std::memcpy(keyBuf2, buf.data(), 16);
        if (ctx.seed != 1)
        {
            std::memcpy(keyBuf1, keyBuf2, 0xC);
            Put32(keyBuf1, 0xC, (uint32_t)(ctx.seed - 1));
        }
        for (int i = 0x14; i < length + 0x14; i += 0x10)
        {
            std::memcpy(buf.data() + i, keyBuf2, 0xC);
            Put32(buf.data(), i + 0xC, (uint32_t)ctx.seed);
            ctx.seed++;
        }
        ok = Scramble(k, buf.data(), length, 0x63, 5, 7, missing, needsConsole);
    }
    if (ok)
    {
        Xor(buf.data(), keyBuf1, 16);
        Xor(data, buf.data(), length);
    }
    Wipe(buf.data(), buf.size()); Wipe(keyBuf1, 16); Wipe(keyBuf2, 16);
    return ok;
}

int PspAmctrl::CipherUpdate(Cipher& ctx, uint8_t* data, int length)
{
    if (length == 0) return 0;
    if ((length & 0xF) != 0 || length < 0) return -1;
    int index = 0;
    while (length >= 0x800)
    {
        if (!CipherMember(impl_, ctx, data + index, 0x800, missing_, needsConsole_)) return -1;
        index += 0x800; length -= 0x800;
    }
    if (length >= 0x10 && !CipherMember(impl_, ctx, data + index, length, missing_, needsConsole_)) return -1;
    return 0;
}

int PspAmctrl::CipherFinal(Cipher& ctx)
{
    ctx.mode = 0; ctx.seed = 0; std::memset(ctx.buf, 0, 16);
    return 0;
}

bool PspAmctrl::DecryptBBMacKey(const uint8_t key[16], int seed, uint8_t out[16])
{
    uint8_t buf[0x14 + 0x10] = {};
    std::memcpy(buf + 0x14, key, 16);
    const bool ok = Scramble(impl_, buf, 0x10, seed, 5, 7, missing_, needsConsole_);
    if (ok) std::memcpy(out, buf, 16);
    Wipe(buf, sizeof buf);
    return ok;
}

bool PspAmctrl::GetKeyFromBBMac(Mac& ctx, const uint8_t bbmac[16], uint8_t out[16])
{
    uint8_t macKey[16] = {}, decKey[16] = {}, finalKey[16] = {};
    const int mode = ctx.mode;     // (MacFinal resets it)
    bool ok = MacFinal(ctx, macKey, nullptr) == 0;
    if (ok)
    {
        if ((mode & 3) == 3) ok = DecryptBBMacKey(bbmac, 0x63, decKey);
        else std::memcpy(decKey, bbmac, 16);
    }
    if (ok) ok = DecryptBBMacKey(decKey, ModeSeed(mode), finalKey);
    if (ok) for (int i = 0; i < 16; i++) out[i] = (uint8_t)(macKey[i] ^ finalKey[i]);
    Wipe(macKey, 16); Wipe(decKey, 16); Wipe(finalKey, 16);
    return ok;
}

// ---- PGD.DecryptPGD
PspNpdrm PspPgd_Decrypt(const PspBytes& in, const uint8_t key[16], int seed, int headerMode, const NamedKeys& keys,
                        PspBytes& plain, std::vector<std::string>& missing)
{
    plain.clear(); missing.clear();
#if RECOMP_PLAYER_KEYS
    if (in.size() <= 0x10 || in.size() > (256u << 20) || !key) return PspNpdrm::BadInput;
    const int encMode = headerMode == 1 ? 1 : 2;
    if (encMode == 2) return PspNpdrm::NeedsConsole;
    const size_t aligned = (in.size() + 15) & ~(size_t)15;
    PspBytes buf(aligned, 0);
    std::memcpy(buf.data(), in.data(), in.size());
    PspBytes out(buf.begin() + 0x10, buf.end());
    PspAmctrl am(keys);
    PspAmctrl::Mac mac; PspAmctrl::Cipher cip;
    am.MacInit(mac, encMode);
    const bool ok = am.CipherInit(cip, encMode, 2, buf.data(), key, seed) == 0 &&
                    am.MacUpdate(mac, buf.data(), 0x10) == 0 &&
                    am.MacUpdate(mac, out.data(), (int)out.size()) == 0 &&
                    am.CipherUpdate(cip, out.data(), (int)out.size()) == 0;
    am.CipherFinal(cip);
    missing = am.missing();
    if (!ok || !missing.empty())
    {
        std::fill(out.begin(), out.end(), 0);
        return am.needsConsole() ? PspNpdrm::NeedsConsole : missing.empty() ? PspNpdrm::BadInput : PspNpdrm::MissingValues;
    }
    plain = std::move(out);
    return PspNpdrm::Ok;
#else
    (void)in; (void)key; (void)seed; (void)headerMode; (void)keys;
    return PspNpdrm::NotSupported;
#endif
}

// ---- DRM.java: the licence file and act.dat
static const size_t kRifSize = 0x98;
#if RECOMP_PLAYER_KEYS
static const size_t kActSize = 0x1038;   // (act.dat is only opened in builds with the player's keys)
#endif

PspNpdrm PspDrm_KeyFromRif(const PspBytes& rif, const PspBytes& actdat, const NamedKeys& keys, uint8_t out[16],
                           std::vector<std::string>& missing)
{
    missing.clear();
    std::memset(out, 0, 16);
#if RECOMP_PLAYER_KEYS
    if (rif.size() != kRifSize || actdat.size() != kActSize) return PspNpdrm::BadInput;
    auto get = [&](const char* name, uint8_t v[16]) {
        auto it = keys.find(name);
        if (it != keys.end() && it->second.size() == 16) { std::memcpy(v, it->second.data(), 16); return true; }
        missing.push_back(name);
        return false;
    };
    uint8_t rifKey[16] = {}, actKey[16] = {}, psid[16] = {};
    const bool a = get("psp_npdrm_drmRifKey", rifKey), b = get("psp_npdrm_drmActdatKey", actKey), c = get("psp_openpsid", psid);
    if (!a || !b || !c) { Wipe(rifKey, 16); Wipe(actKey, 16); Wipe(psid, 16); return PspNpdrm::MissingValues; }
    // (JPCSP passes DRM.java's iv table to these ECB calls, where it isn't used: no value for it is read)
    AES_ctx aes;
    uint8_t rifIndex[16];
    AES_set_key(&aes, rifKey, 128);
    AES_decrypt(&aes, rif.data() + 0x40, rifIndex);                      // the licence's key index
    PspNpdrm result = PspNpdrm::Ok;
    const int index = (int8_t)rifIndex[0xF];                              // (JPCSP reads it as a signed byte)
    if (index >= 0 && index < 0x80)
    {
        // DecryptActdat: the console key = AES-ECB(drmActdatKey, OpenPSID); act.dat's bytes from 0x10 opened with it.
        // ECB: each 16-byte row stands alone, so only the row this licence names is opened. JPCSP opens a 0x800-byte
        // copy of act.dat from 0x10 (0x7F0 bytes of it, then zeros): row 0x7F is all zeros there, and so here.
        uint8_t consoleKey[16], datKey[16], row[16] = {};
        AES_set_key(&aes, actKey, 128);
        AES_encrypt(&aes, psid, consoleKey);
        AES_set_key(&aes, consoleKey, 128);
        if ((size_t)index * 16 + 16 <= 0x7F0) std::memcpy(row, actdat.data() + 0x10 + (size_t)index * 16, 16);
        AES_decrypt(&aes, row, datKey);
        AES_set_key(&aes, datKey, 128);
        AES_decrypt(&aes, rif.data() + 0x50, out);                       // the licence's own key
        Wipe(consoleKey, 16); Wipe(datKey, 16); Wipe(row, 16);
    }
    else result = PspNpdrm::BadInput;                                     // JPCSP gives zeros: no key
    Wipe(&aes, sizeof aes); Wipe(rifIndex, 16); Wipe(rifKey, 16); Wipe(actKey, 16); Wipe(psid, 16);
    return result;
#else
    (void)rif; (void)actdat; (void)keys;
    return PspNpdrm::NotSupported;
#endif
}

static std::string Field(const PspBytes& b, size_t at, size_t n)
{
    if (b.size() < at + n) return "";
    size_t len = 0;
    while (len < n && b[at + len] != 0) len++;
    return std::string((const char*)b.data() + at, len);
}

std::string PspDrm_RifContentId(const PspBytes& rif) { return rif.size() == kRifSize ? Field(rif, 0x10, 0x30) : ""; }

std::string PspDrm_PbpContentId(const PspBytes& pbp)
{
    if (pbp.size() < 0x28 || std::memcmp(pbp.data(), "\0PBP", 4) != 0) return "";
    const size_t psar = (size_t)pbp[0x24] | (size_t)pbp[0x25] << 8 | (size_t)pbp[0x26] << 16 | (size_t)pbp[0x27] << 24;
    if (psar > pbp.size() || pbp.size() - psar < 0x40 || std::memcmp(pbp.data() + psar, "NPUMDIMG", 8) != 0) return "";
    return Field(pbp, psar + 0x10, 0x30);
}

bool PspDrm_RifMatchesGame(const PspBytes& rif, const PspBytes& pbp)
{
    const std::string a = PspDrm_RifContentId(rif), b = PspDrm_PbpContentId(pbp);
    return !a.empty() && a == b;
}

std::string PspNpdrm_Message(PspNpdrm r, const std::vector<std::string>& missing)
{
    std::string names;
    for (auto& n : missing) names += (names.empty() ? "" : ", ") + n;
    switch (r)
    {
    case PspNpdrm::Ok: return {};
    case PspNpdrm::MissingValues: return "This downloaded game needs " + std::string(missing.size() == 1 ? "a value that isn't" : "values that aren't") + " in your key file: " + names + ".";
    case PspNpdrm::WrongValues: return "These values don't open this downloaded game: one of them is wrong, or the file is damaged.";
    case PspNpdrm::NeedsConsole: return "This part is tied to the console it was bought on and can't be opened here.";
    case PspNpdrm::BadInput: return "This file is damaged, or it isn't the kind of file that was expected.";
    case PspNpdrm::NotSupported: return "This downloaded game is encrypted, which this version of the program doesn't read.";
    }
    return {};
}

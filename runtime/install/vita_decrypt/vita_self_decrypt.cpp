// Vita3K emulator project
// Copyright (C) 2026 Vita3K team
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation; either version 2 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License along
// with this program; if not, write to the Free Software Foundation, Inc.,
// 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
//
// Credits to TeamMolecule for their original work on this https://github.com/TeamMolecule/sceutils
// (sceutils: MIT, Copyright (c) 2018 molecule; Vita3K's port of it is under the notice above).
//
// Modified for RecompArch (Dec 2026), used under GPL-3.0-or-later. Taken from Vita3K commit 187b09e
// (vita3k/packages/src/sce_utils.cpp: get_segments, decrypt_fself; vita3k/packages/include/packages/sce_types.h:
// the header layouts and the key lookup). Changes:
//   - EVERY KEY VALUE REMOVED. Vita3K's register_keys() table and its KeyStore are gone; each value is asked for
//     by name (kNames below) from the player's own key file through VitaKeyGet. The names were made for
//     RecompArch; which value a name stands for is said by its role (kind, key revision), never by its bytes.
//   - Only games' programs (self type APP); system software (other self types, SRVK, SPKG) is refused.
//   - OpenSSL's EVP replaced by the public-domain Rijndael code PPSSPP's libkirk carries (CBC and CTR written
//     here); every key, key schedule and worked-out key is wiped after use.
//   - Every offset, size, count and index is checked against the file before it is used. The ELF header and the
//     segment table must lie inside the header (below header_length), and the segments are decrypted from the
//     offsets and sizes checked before any change, never read again from the file while it is being changed.
//   - The program is made plain IN PLACE (each encrypted segment decrypted where it lies, and marked plain in the
//     segment table) instead of being unpacked and wrapped into a new fake SELF: packed segments stay packed, and
//     RecompArch's own reader (tools/vita/container.py) reads the result as it reads homebrew.
//   - The check that the values and the licence were right (the zero padding of the decrypted metadata key
//     block, as Vita3K checks it) decides WontOpen before anything is changed.
//   - Logging removed (no message may hold a value).
#include "vita_self_decrypt.h"

#include <algorithm>
#include <cstring>

extern "C" {
#include "../psp_decrypt/ext/libkirk/AES.h"
}

namespace
{
// The values, by role. NPDRM: turns the licence's key into the key of the program's key block (one per key type:
// type 1 for key revisions 2 and up). APP: the key block's own key and IV for each key revision; revision 0 has
// two, for programs made for system versions up to 1.692 ("early") and from 1.80 on.
constexpr VitaKeyName kNames[] = {
    { "vita_npdrm_key_0", 16 }, { "vita_npdrm_iv_0", 16 }, { "vita_npdrm_key_1", 16 }, { "vita_npdrm_iv_1", 16 },
    { "vita_app_key_0_early", 32 }, { "vita_app_iv_0_early", 16 },
    { "vita_app_key_0", 32 }, { "vita_app_iv_0", 16 }, { "vita_app_key_1", 32 }, { "vita_app_iv_1", 16 },
    { "vita_app_key_2", 32 }, { "vita_app_iv_2", 16 }, { "vita_app_key_3", 32 }, { "vita_app_iv_3", 16 },
    { "vita_app_key_4", 32 }, { "vita_app_iv_4", 16 }, { "vita_app_key_5", 32 }, { "vita_app_iv_5", 16 },
};
// System versions of key revision 0's two values (Vita3K's table: up to 0x16920000000, and from 0x18000000000)
constexpr uint64_t kEarlyUpTo = 0x16920000000ull, kLateFrom = 0x18000000000ull;

constexpr uint32_t kSceMagic = 0x00454353;   // "SCE\0"
constexpr uint16_t kSceTypeSelf = 1;
constexpr uint8_t kPlatformVita = 0x40;
constexpr uint32_t kSelfTypeApp = 0x08;
constexpr size_t kSceHeaderSize = 32, kSelfHeaderSize = 88, kAppInfoSize = 32;
constexpr size_t kMetaInfoSize = 64, kMetaHeaderSize = 32, kMetaSectionSize = 48, kSegInfoSize = 32;
constexpr size_t kElfHeaderSize = 52;   // a 32-bit ELF header
constexpr uint32_t kEncAes128Ctr = 3;
constexpr uint32_t kPlainNo = 1, kPlainYes = 2;

void Wipe(void* p, size_t n)
{
    volatile uint8_t* b = (volatile uint8_t*)p;
    while (n--) *b++ = 0;
}

template <typename T> bool Read(const std::vector<uint8_t>& f, uint64_t at, T& out)
{
    if (at > f.size() || sizeof(T) > f.size() - at) return false;
    std::memcpy(&out, f.data() + at, sizeof(T));
    return true;
}

// AES with the key wiped when it goes
struct Aes
{
    rijndael_ctx ctx;
    bool ok;
    Aes(const uint8_t* key, int bits) { ok = rijndael_set_key(&ctx, key, bits) == 0; }
    ~Aes() { Wipe(&ctx, sizeof(ctx)); }
    // CBC, no padding, whole blocks (n a multiple of 16); in and out may be the same
    void CbcDecrypt(const uint8_t iv_in[16], const uint8_t* in, uint8_t* out, size_t n)
    {
        uint8_t iv[16], c[16];
        std::memcpy(iv, iv_in, 16);
        for (size_t at = 0; at + 16 <= n; at += 16)
        {
            std::memcpy(c, in + at, 16);
            rijndael_decrypt(&ctx, c, out + at);
            for (int i = 0; i < 16; i++) out[at + i] ^= iv[i];
            std::memcpy(iv, c, 16);
        }
        Wipe(iv, 16);
        Wipe(c, 16);
    }
    void CbcEncrypt(const uint8_t iv_in[16], const uint8_t* in, uint8_t* out, size_t n)
    {
        uint8_t iv[16], p[16];
        std::memcpy(iv, iv_in, 16);
        for (size_t at = 0; at + 16 <= n; at += 16)
        {
            for (int i = 0; i < 16; i++) p[i] = in[at + i] ^ iv[i];
            rijndael_encrypt(&ctx, p, out + at);
            std::memcpy(iv, out + at, 16);
        }
        Wipe(iv, 16);
        Wipe(p, 16);
    }
    // CTR as OpenSSL's AES-128-CTR: the whole 16-byte counter counts up, big-endian (both ways the same)
    void Ctr(const uint8_t iv_in[16], uint8_t* data, size_t n)
    {
        uint8_t counter[16], pad[16];
        std::memcpy(counter, iv_in, 16);
        for (size_t at = 0; at < n; at += 16)
        {
            rijndael_encrypt(&ctx, counter, pad);
            for (size_t i = 0; i < 16 && at + i < n; i++) data[at + i] ^= pad[i];
            for (int i = 15; i >= 0 && ++counter[i] == 0; i--) {}
        }
        Wipe(counter, 16);
        Wipe(pad, 16);
    }
};

// One value from the player's file into a buffer of its size
struct Value
{
    uint8_t b[32];
    size_t n;
    bool have;
    Value(const VitaKeyGet& keys, const char* name, size_t size) : n(size) { have = size <= sizeof(b) && keys.get(keys.ctx, name, size, b); }
    ~Value() { Wipe(b, sizeof(b)); }
};

// The parts of the file both directions need
struct Layout
{
    uint8_t key_revision = 0;
    uint64_t header_length = 0, meta_at = 0;   // the metadata after its 48-byte head: [meta_at, header_length)
    uint64_t seginfo_at = 0, sys_version = 0;
    uint16_t phnum = 0;
};

VitaSelfResult ReadLayout(const std::vector<uint8_t>& f, Layout& l)
{
    uint32_t magic = 0, version = 0, metadata_offset = 0;
    uint8_t platform = 0;
    uint16_t sce_type = 0;
    if (!Read(f, 0, magic) || magic != kSceMagic) return VitaSelfResult::Damaged;
    if (!Read(f, 4, version) || !Read(f, 8, platform) || !Read(f, 9, l.key_revision) || !Read(f, 10, sce_type) ||
        !Read(f, 12, metadata_offset) || !Read(f, 16, l.header_length))
        return VitaSelfResult::Damaged;
    if (version != 3) return VitaSelfResult::Damaged;
    if (sce_type != kSceTypeSelf || platform != kPlatformVita) return VitaSelfResult::Unsupported;
    if (l.header_length > f.size() || l.header_length < metadata_offset ||
        l.header_length - metadata_offset < 48 + kMetaInfoSize + kMetaHeaderSize)
        return VitaSelfResult::Damaged;
    l.meta_at = (uint64_t)metadata_offset + 48;
    uint64_t appinfo_at = 0, elf_at = 0;
    if (!Read(f, kSceHeaderSize + 24, appinfo_at) || !Read(f, kSceHeaderSize + 32, elf_at) ||
        !Read(f, kSceHeaderSize + 56, l.seginfo_at))
        return VitaSelfResult::Damaged;
    // (each place is checked against the file before a field's offset is added to it, so the sum can't wrap around)
    if (appinfo_at > f.size() || elf_at > f.size()) return VitaSelfResult::Damaged;
    uint32_t self_type = 0;
    if (!Read(f, appinfo_at + 12, self_type) || !Read(f, appinfo_at + 16, l.sys_version)) return VitaSelfResult::Damaged;
    if (self_type != kSelfTypeApp) return VitaSelfResult::Unsupported;
    // the ELF header lies open in the file; its segment count tells the segment table's length
    uint8_t ident[4] = {};
    if (!Read(f, elf_at, ident) || std::memcmp(ident, "\x7f" "ELF", 4) != 0 || !Read(f, elf_at + 44, l.phnum))
        return VitaSelfResult::Damaged;
    // The ELF header and the segment table must lie inside the header (below header_length). Segments start at or
    // after header_length, so decrypting one can never change the table or the ELF header it was read from.
    if (elf_at + kElfHeaderSize > l.header_length) return VitaSelfResult::Damaged;
    if (l.phnum == 0 || l.phnum > 64 || l.seginfo_at > l.header_length ||
        (uint64_t)l.phnum * kSegInfoSize > l.header_length - l.seginfo_at)
        return VitaSelfResult::Damaged;
    (void)kAppInfoSize; (void)kSelfHeaderSize;
    return VitaSelfResult::Ok;
}

// The names of the values this program needs: [npdrm key, npdrm iv, app key, app iv]; false: no value fits
bool NamesFor(const Layout& l, const char* names[4])
{
    const int type = l.key_revision >= 2 ? 1 : 0;   // (Vita3K get_segments: keytype from the key revision)
    names[0] = type ? "vita_npdrm_key_1" : "vita_npdrm_key_0";
    names[1] = type ? "vita_npdrm_iv_1" : "vita_npdrm_iv_0";
    static const char* const keys[] = { "vita_app_key_0", "vita_app_key_1", "vita_app_key_2", "vita_app_key_3", "vita_app_key_4", "vita_app_key_5" };
    static const char* const ivs[] = { "vita_app_iv_0", "vita_app_iv_1", "vita_app_iv_2", "vita_app_iv_3", "vita_app_iv_4", "vita_app_iv_5" };
    if (l.key_revision > 5) return false;
    if (l.key_revision == 0)
    {
        if (l.sys_version <= kEarlyUpTo) { names[2] = "vita_app_key_0_early"; names[3] = "vita_app_iv_0_early"; return true; }
        if (l.sys_version < kLateFrom) return false;   // (no value covers these system versions)
    }
    names[2] = keys[l.key_revision];
    names[3] = ivs[l.key_revision];
    return true;
}

struct Section
{
    uint64_t offset, size;
    int32_t seg_idx, key_idx, iv_idx;
    uint32_t encryption;
};
}   // namespace

const VitaKeyName* VitaSelf_KeyNames(size_t* count)
{
    *count = std::size(kNames);
    return kNames;
}

VitaSelfResult VitaSelf_Decrypt(std::vector<uint8_t>& f, const uint8_t klic[16], const VitaKeyGet& keys)
{
    Layout l;
    if (VitaSelfResult r = ReadLayout(f, l); r != VitaSelfResult::Ok) return r;
    const char* names[4];
    if (!NamesFor(l, names)) return VitaSelfResult::Unsupported;
    // all four asked for before any is used, so every missing name is told at once
    Value np_key(keys, names[0], 16), np_iv(keys, names[1], 16), app_key(keys, names[2], 32), app_iv(keys, names[3], 16);
    if (!np_key.have || !np_iv.have || !app_key.have || !app_iv.have) return VitaSelfResult::Missing;
    if (std::all_of(klic, klic + 16, [](uint8_t v) { return v == 0; })) return VitaSelfResult::WontOpen;

    // 1. The metadata key block (64 bytes): the licence's key, turned by the NPDRM value, opens the outer layer;
    //    the APP value the inner one (Vita3K get_segments)
    const size_t meta_len = (size_t)(l.header_length - l.meta_at);
    std::vector<uint8_t> meta(f.begin() + (ptrdiff_t)l.meta_at, f.begin() + (ptrdiff_t)l.header_length);
    uint8_t predec[16], info[kMetaInfoSize];
    {
        Aes a(np_key.b, 128);
        a.CbcDecrypt(np_iv.b, klic, predec, 16);
    }
    {
        Aes a(predec, 128);
        a.CbcDecrypt(np_iv.b, meta.data(), info, kMetaInfoSize);
    }
    Wipe(predec, sizeof(predec));
    {
        Aes a(app_key.b, 256);
        a.CbcDecrypt(app_iv.b, info, info, kMetaInfoSize);
    }
    // The check: bytes 16-31 and 48-63 of the block are zero only when every value and the licence were right
    const bool opened = std::all_of(info + 16, info + 32, [](uint8_t v) { return v == 0; }) &&
                        std::all_of(info + 48, info + 64, [](uint8_t v) { return v == 0; });
    if (!opened)
    {
        Wipe(info, sizeof(info));
        Wipe(meta.data(), meta.size());
        return VitaSelfResult::WontOpen;
    }
    // 2. The rest of the metadata: its head, the sections, the segments' keys (AES-128-CBC with the block's key)
    const size_t rest = (meta_len - kMetaInfoSize) & ~(size_t)15;
    {
        Aes a(info, 128);
        a.CbcDecrypt(info + 32, meta.data() + kMetaInfoSize, meta.data() + kMetaInfoSize, rest);
    }
    Wipe(info, sizeof(info));
    const uint8_t* m = meta.data() + kMetaInfoSize;
    uint32_t section_count, key_count;
    std::memcpy(&section_count, m + 12, 4);
    std::memcpy(&key_count, m + 16, 4);
    const uint64_t start = kMetaHeaderSize + (uint64_t)section_count * kMetaSectionSize;
    const uint64_t pool = (uint64_t)key_count * 16;
    auto fail = [&](VitaSelfResult r) { Wipe(meta.data(), meta.size()); return r; };
    if (start > rest || pool > rest - start) return fail(VitaSelfResult::Damaged);
    std::vector<Section> sections;
    for (uint32_t i = 0; i < section_count; i++)
    {
        const uint8_t* s = m + kMetaHeaderSize + (size_t)i * kMetaSectionSize;
        Section x;
        std::memcpy(&x.offset, s + 0, 8);
        std::memcpy(&x.size, s + 8, 8);
        std::memcpy(&x.seg_idx, s + 20, 4);
        std::memcpy(&x.encryption, s + 32, 4);
        std::memcpy(&x.key_idx, s + 36, 4);
        std::memcpy(&x.iv_idx, s + 40, 4);
        if (x.encryption != kEncAes128Ctr) continue;
        if (x.key_idx < 0 || x.iv_idx < 0 || (uint32_t)x.key_idx >= key_count || (uint32_t)x.iv_idx >= key_count ||
            x.seg_idx < 0 || x.seg_idx >= l.phnum)
            return fail(VitaSelfResult::Damaged);
        sections.push_back(x);
    }
    // 3. Every encrypted segment needs exactly one section; each lies inside the file (checked before any change)
    std::vector<int> section_of(l.phnum, -1);
    for (size_t i = 0; i < sections.size(); i++)
    {
        if (section_of[sections[i].seg_idx] >= 0) return fail(VitaSelfResult::Damaged);
        section_of[sections[i].seg_idx] = (int)i;
    }
    //    What is checked here is kept, and step 4 uses only these kept values: it never reads the table again, so
    //    nothing a decrypted segment changed could reach it (ReadLayout also keeps the table out of every segment).
    struct Todo { uint64_t offset, size; bool encrypted; };
    std::vector<Todo> todo(l.phnum, Todo{ 0, 0, false });
    for (uint16_t seg = 0; seg < l.phnum; seg++)
    {
        const uint64_t at = l.seginfo_at + (uint64_t)seg * kSegInfoSize;
        uint64_t offset, size;
        uint32_t plain;
        Read(f, at, offset);
        Read(f, at + 8, size);
        Read(f, at + 24, plain);
        if (plain == kPlainYes) continue;
        if (plain != kPlainNo || section_of[seg] < 0) return fail(VitaSelfResult::Damaged);
        if (offset > f.size() || size > f.size() - offset || offset < l.header_length) return fail(VitaSelfResult::Damaged);
        todo[seg] = Todo{ offset, size, true };
    }
    // 4. Decrypt each one where it lies (AES-128-CTR with its own key and IV from the pool) and mark it plain
    const uint8_t* pool_at = m + start;
    for (uint16_t seg = 0; seg < l.phnum; seg++)
    {
        if (!todo[seg].encrypted) continue;
        const uint64_t at = l.seginfo_at + (uint64_t)seg * kSegInfoSize;
        const Section& x = sections[section_of[seg]];
        Aes a(pool_at + (size_t)x.key_idx * 16, 128);
        a.Ctr(pool_at + (size_t)x.iv_idx * 16, f.data() + todo[seg].offset, (size_t)todo[seg].size);
        std::memcpy(f.data() + at + 24, &kPlainYes, 4);
    }
    Wipe(meta.data(), meta.size());
    return VitaSelfResult::Ok;
}

#ifdef RECOMP_VITA_KEY_TEST
// The steps backwards with made-up values (tools/vita_key_test). The SELF given must already carry the metadata in
// its plain form at [meta_at, header_length): key block (segment-table key and IV + zeros), head, sections, pool.
bool VitaSelf_TestEncrypt(std::vector<uint8_t>& f, const uint8_t klic[16], const VitaKeyGet& keys,
                          const uint8_t segment_key[16], const uint8_t segment_iv[16], const uint8_t meta_key[16], const uint8_t meta_iv[16],
                          int spoil)
{
    Layout l;
    if (ReadLayout(f, l) != VitaSelfResult::Ok) return false;
    const char* names[4];
    if (!NamesFor(l, names)) return false;
    Value np_key(keys, names[0], 16), np_iv(keys, names[1], 16), app_key(keys, names[2], 32), app_iv(keys, names[3], 16);
    if (!np_key.have || !np_iv.have || !app_key.have || !app_iv.have) return false;
    uint8_t* m = f.data() + l.meta_at;
    const size_t rest = (size_t)(l.header_length - l.meta_at - kMetaInfoSize) & ~(size_t)15;
    // segments: every one marked not plain is encrypted with the one test key/IV (CTR is its own inverse)
    for (uint16_t seg = 0; seg < l.phnum; seg++)
    {
        const uint64_t at = l.seginfo_at + (uint64_t)seg * kSegInfoSize;
        uint64_t offset, size;
        uint32_t plain;
        Read(f, at, offset);
        Read(f, at + 8, size);
        Read(f, at + 24, plain);
        if (plain != kPlainNo) continue;
        Aes a(segment_key, 128);
        a.Ctr(segment_iv, f.data() + offset, (size_t)size);
    }
    std::memset(m, 0, kMetaInfoSize);
    std::memcpy(m, meta_key, 16);
    std::memcpy(m + 32, meta_iv, 16);
    if (spoil >= 0) m[spoil] = 1;
    { Aes a(meta_key, 128); a.CbcEncrypt(meta_iv, m + kMetaInfoSize, m + kMetaInfoSize, rest); }
    { Aes a(app_key.b, 256); a.CbcEncrypt(app_iv.b, m, m, kMetaInfoSize); }
    uint8_t predec[16];
    { Aes a(np_key.b, 128); a.CbcDecrypt(np_iv.b, klic, predec, 16); }
    { Aes a(predec, 128); a.CbcEncrypt(np_iv.b, m, m, kMetaInfoSize); }
    return true;
}
void VitaSelf_TestCipher(char mode, const uint8_t* key, int bits, const uint8_t iv[16], uint8_t* data, size_t n)
{
    Aes a(key, bits);
    if (mode == 'c') a.Ctr(iv, data, n);
    else if (mode == 'd') a.CbcDecrypt(iv, data, data, n);
    else a.CbcEncrypt(iv, data, data, n);
}
#endif

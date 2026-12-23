// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_key_test: the console keys a player supplies (install/player_key.h) and Xbox 360
// executables stored decrypted (install/xex_plain.h). Every key and executable here is made up
// by the test; it holds no console's key and no game data.
//   recomparch_key_test     prints PASS/FAIL per check; exit code 1 if any failed
#include "install/key_setup.h"
#include "install/player_key.h"
#include "install/xex_plain.h"
#include "platform/sha1.h"

#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <format>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using Bytes = std::vector<uint8_t>;
using Key = std::array<uint8_t, 16>;
static KeyBytes K(const Key& k) { return KeyBytes(k.begin(), k.end()); }

static int s_failed = 0;
#define CHECK(c) do { bool ok_ = (c); printf("%s %s\n", ok_ ? "PASS" : "FAIL", #c); if (!ok_) s_failed++; } while (0)

// ---- AES-128 encryption (FIPS-197), written plainly: the opposite of what is tested
static uint8_t Mul(uint8_t a, uint8_t b)
{
    uint8_t r = 0;
    for (; b; b >>= 1, a = (uint8_t)((a << 1) ^ ((a & 0x80) ? 0x1b : 0)))
        if (b & 1) r ^= a;
    return r;
}
static uint8_t Sbox(uint8_t x)
{
    uint8_t inv = 0;
    for (int i = 1; x && i < 256; i++)
        if (Mul(x, (uint8_t)i) == 1) { inv = (uint8_t)i; break; }
    uint8_t r = 0x63;
    for (int n = 0; n < 5; n++) r ^= (uint8_t)(inv << n | inv >> (8 - n));
    return r;
}
static const std::array<uint8_t, 256>& SboxTable()
{
    static const std::array<uint8_t, 256> t = [] {
        std::array<uint8_t, 256> s{};
        for (int i = 0; i < 256; i++) s[(size_t)i] = Sbox((uint8_t)i);
        return s;
    }();
    return t;
}
static void EncryptBlock(const Key& key, uint8_t s[16])
{
    const auto& box = SboxTable();
    uint8_t w[176];
    memcpy(w, key.data(), 16);
    uint8_t rcon = 1;
    for (int i = 16; i < 176; i += 4)
    {
        uint8_t t[4];
        memcpy(t, w + i - 4, 4);
        if (i % 16 == 0)
        {
            uint8_t first = t[0];
            t[0] = (uint8_t)(box[t[1]] ^ rcon); t[1] = box[t[2]]; t[2] = box[t[3]]; t[3] = box[first];
            rcon = Mul(rcon, 2);
        }
        for (int j = 0; j < 4; j++) w[i + j] = (uint8_t)(w[i - 16 + j] ^ t[j]);
    }
    for (int i = 0; i < 16; i++) s[i] ^= w[i];
    for (int round = 1; round <= 10; round++)
    {
        uint8_t t[16];
        for (int c = 0; c < 4; c++)
            for (int r = 0; r < 4; r++) t[c * 4 + r] = box[s[((c + r) % 4) * 4 + r]];
        for (int c = 0; c < 4; c++)
            for (int r = 0; r < 4; r++)
                s[c * 4 + r] = round == 10 ? t[c * 4 + r]
                                           : (uint8_t)(Mul(t[c * 4 + r], 2) ^ Mul(t[c * 4 + (r + 1) % 4], 3) ^
                                                       t[c * 4 + (r + 2) % 4] ^ t[c * 4 + (r + 3) % 4]);
        for (int i = 0; i < 16; i++) s[i] ^= w[round * 16 + i];
    }
}
static void EncryptCbc(const Key& key, uint8_t* data, size_t size)
{
    uint8_t iv[16] = {};
    for (size_t off = 0; off + 16 <= size; off += 16)
    {
        for (int i = 0; i < 16; i++) data[off + i] ^= iv[i];
        EncryptBlock(key, data + off);
        memcpy(iv, data + off, 16);
    }
}

// ---- a made-up executable
static void Put32(Bytes& d, size_t at, uint32_t v) { for (int i = 0; i < 4; i++) d[at + i] = (uint8_t)(v >> (24 - 8 * i)); }
static void Put16(Bytes& d, size_t at, uint16_t v) { d[at] = (uint8_t)(v >> 8); d[at + 1] = (uint8_t)v; }

static constexpr size_t kFormat = 0x40, kSecurity = 0x80, kHeader = 0x200;

static Bytes PlainXex(int compression, size_t imageSize)
{
    Bytes d(kHeader + imageSize);
    memcpy(d.data(), "XEX2", 4);
    Put32(d, 0x08, kHeader);
    Put32(d, 0x10, kSecurity);
    Put32(d, 0x14, 1);
    Put32(d, 0x18, 0x3FF);
    Put32(d, 0x1C, kFormat);
    Put32(d, kFormat, 0x24);
    Put16(d, kFormat + 6, (uint16_t)compression);
    for (size_t i = 0; i < imageSize; i++) d[kHeader + i] = (uint8_t)(i * 7 + (i >> 8));
    d[kHeader] = 'M';
    d[kHeader + 1] = 'Z';
    if (compression == 2)   // the first block's size and SHA-1
    {
        const uint32_t block = (uint32_t)imageSize / 2;
        Put32(d, kFormat + 0x08, 0x8000);
        Put32(d, kFormat + 0x0C, block);
        Sha1_Hash(&d[kHeader], block, &d[kFormat + 0x10]);
    }
    return d;
}
static Bytes Encrypted(Bytes d, const Key& console, const Key& image)
{
    Put16(d, kFormat + 4, 1);
    memcpy(&d[kSecurity + 0x150], image.data(), 16);
    EncryptBlock(console, &d[kSecurity + 0x150]);
    EncryptCbc(image, &d[kHeader], (d.size() - kHeader) / 16 * 16);
    return d;
}
[[maybe_unused]] static Bytes Image(const Bytes& d) { return Bytes(d.begin() + kHeader, d.end()); }

[[maybe_unused]] static Bytes Read(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    return Bytes((std::istreambuf_iterator<char>(f)), {});
}
[[maybe_unused]] static void Write(const fs::path& p, const Bytes& d)
{
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary).write((const char*)d.data(), (std::streamsize)d.size());
}

static fs::path TestDir()
{
    return fs::temp_directory_path() /
           ("recomparch_key_test_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
}
// the key whose hash player_key.cpp's table has in this test (RECOMP_KEY_TEST)
static Key MadeUpKey()
{
    Key k;
    for (int i = 0; i < 16; i++) k[(size_t)i] = (uint8_t)(i * 29 + 5);
    return k;
}

#if !RECOMP_PLAYER_KEYS
// a build without player keys: nothing is asked for, nothing is decrypted
int main()
{
    Key console{}, image{};
    Bytes d = Encrypted(PlainXex(0, 0x1000), console, image);
    const Bytes before = d;
    std::string error;
    PlayerKey which{};
    CHECK(Xex_IsEncrypted(d.data(), d.size()));
    CHECK(!Xex_Decrypt(d, K(console), error) && d == before);
    CHECK(!PlayerKey_IsMissingError(error, &which) && !PlayerKey_IsMissingError("common key is needed", &which));
    printf("  \"%s\"\n", error.c_str());
    CHECK(PlayerKey_ShownError("a common key is needed").find("key") == std::string::npos);
    CHECK(PlayerKey_ShownError("damaged") == "damaged");
    // a right key that is stored (from another build) isn't read, and nothing asks for one
    const fs::path dir = TestDir();
    PlayerKey_SetFolder(dir);
    const Key right = MadeUpKey();
    CHECK(PlayerKey_Check(PlayerKey::Xbox360, K(right)));
    CHECK(!PlayerKey_Supported() && !PlayerKey_Save(PlayerKey::Xbox360, K(right), error) && error.find("key") == std::string::npos);
    CHECK(!fs::exists(PlayerKey_Path(PlayerKey::Xbox360)));
    Write(PlayerKey_Path(PlayerKey::Xbox360), K(right));
    CHECK(!PlayerKey_Have(PlayerKey::Xbox360));
    // the key screens show nothing, and a folder with the right key in it finds none
    CHECK(KeySetup_Rows({ { "Xbox 360", true, PlayerKey::Xbox360 } }).empty());
    std::vector<KeyBytes> found;
    CHECK(KeySetup_ScanFolder(dir, { PlayerKey::Xbox360 }, found) == 0 && found.size() == 1 && found[0].empty());
    Write(dir / "game" / "default.xex", Encrypted(PlainXex(0, 0x1000), right, image));
    CHECK(!Xex_PrepareInstall(dir / "game", error) && !PlayerKey_IsMissingError(error, &which));
    Write(dir / "game" / "default.xex", PlainXex(0, 0x1000));
    CHECK(Xex_PrepareInstall(dir / "game", error));
    std::error_code ec;
    fs::remove_all(dir, ec);   // this test's own temporary folder
    return s_failed ? 1 : 0;
}
#else
int main()
{
    // FIPS-197's example (appendix C.1) for this file's own encryption
    Key counting;
    uint8_t text[16];
    for (int i = 0; i < 16; i++) { counting[(size_t)i] = (uint8_t)i; text[i] = (uint8_t)(i * 0x11); }
    EncryptBlock(counting, text);
    CHECK(text[0] == 0x69 && text[1] == 0xC4 && text[14] == 0xC5 && text[15] == 0x5A);

    Key console = MadeUpKey(), other, image;
    for (int i = 0; i < 16; i++)
    {
        other[(size_t)i] = (uint8_t)(i * 31 + 9);
        image[(size_t)i] = (uint8_t)(i * 13 + 77);
    }

    // 1. each compression type, and a size that is no multiple of 16
    for (int compression : { 0, 1, 2 })
        for (size_t size : { (size_t)0x4000, (size_t)0x4007 })
        {
            printf("compression %d, %zu bytes\n", compression, size);
            const Bytes plain = PlainXex(compression, size);
            const Bytes locked = Encrypted(plain, console, image);
            CHECK(!Xex_IsEncrypted(plain.data(), plain.size()));
            CHECK(Xex_IsEncrypted(locked.data(), kHeader));   // the header alone tells
            Bytes d = locked;
            std::string error;
            CHECK(Xex_Decrypt(d, K(console), error));
            CHECK(Image(d) == Image(plain) && !Xex_IsEncrypted(d.data(), d.size()) && d.size() == plain.size());
            // everything but the encryption type stays as it was in the header
            d[kFormat + 5] = 1;
            CHECK(memcmp(d.data(), locked.data(), kHeader) == 0);
            // a wrong key: an error, and nothing changed
            d = locked;
            CHECK(!Xex_Decrypt(d, K(other), error) && d == locked && !error.empty());
        }

    // 2. files that are cut short or something else are refused, never read past their end
    {
        const Bytes locked = Encrypted(PlainXex(2, 0x1000), console, image);
        bool all = true;
        for (size_t n = 0; n < locked.size(); n += n < 0x240 ? 1 : 97)
        {
            Bytes d(locked.begin(), locked.begin() + (ptrdiff_t)n);
            std::string error;
            (void)Xex_IsEncrypted(d.data(), d.size());
            if (n < kHeader + 0x800 && Xex_Decrypt(d, K(console), error)) all = false;
        }
        CHECK(all);
        Bytes d = locked;
        Put32(d, 0x10, 0xFFFFFFF0);   // the security info out of the file
        std::string error;
        CHECK(!Xex_Decrypt(d, K(console), error));
        CHECK(!Xex_IsEncrypted((const uint8_t*)"XBEH", 4));
    }

    // 3. an installed game: every encrypted executable changed over, others left alone
    const fs::path dir = TestDir();
    PlayerKey_SetFolder(dir / "player");
    {
        const Bytes plain = PlainXex(2, 0x3000), dll = PlainXex(1, 0x2000);
        const Bytes data = { 'X', 'E', 'X', '2', 1, 2, 3 };
        Write(dir / "default.xex", Encrypted(plain, console, image));
        Write(dir / "bin" / "part.DLL", Encrypted(dll, console, image));
        Write(dir / "bin" / "ready.xex", plain);
        Write(dir / "data.bin", data);
        std::string error;
        // no key stored for it here: the player is to be asked, and nothing changed
        PlayerKey which = PlayerKey::Wii;
        CHECK(!Xex_PrepareInstall(dir, error) && PlayerKey_IsMissingError(error, &which) && which == PlayerKey::Xbox360);
        CHECK(!Xex_DecryptInstall(dir, K(other), error));
        CHECK(Xex_IsEncryptedFile(dir / "default.xex") && Xex_IsEncryptedFile(dir / "bin" / "part.DLL"));
        // the new file can't be written beside the old one (a folder has its name): an error, the old one untouched
        fs::create_directories(dir / "default.xex.partial");
        CHECK(!Xex_DecryptInstall(dir, K(console), error) && Read(dir / "default.xex") == Encrypted(plain, console, image));
        fs::remove(dir / "default.xex.partial");
        CHECK(Xex_DecryptInstall(dir, K(console), error));
        CHECK(Image(Read(dir / "default.xex")) == Image(plain) && Image(Read(dir / "bin" / "part.DLL")) == Image(dll));
        CHECK(Read(dir / "bin" / "ready.xex") == plain && Read(dir / "data.bin") == data);
        size_t files = 0;
        for (auto& e : fs::recursive_directory_iterator(dir)) files += e.is_regular_file();
        CHECK(files == 4);   // no half-written file left
        // ready now, without any key; and so is a folder without an Xbox 360 program
        CHECK(Xex_PrepareInstall(dir, error));
        CHECK(Xex_PrepareInstall(dir / "bin", error));
    }

    // 3b. modules besides default.xex: only default.xex decides, and the answer is the same every time
    {
        const fs::path game = dir / "game2";
        const Bytes plain = PlainXex(0, 0x2000), foreign = Encrypted(PlainXex(2, 0x1000), other, image);
        Write(game / "default.xex", Encrypted(plain, console, image));
        Write(game / "tool.xex", foreign);   // under a key the player's doesn't fit
        Write(game / "part.xex", Encrypted(plain, console, image));
        std::string error, note;
        CHECK(Xex_DecryptInstall(game, K(console), error, &note) && note.find("tool.xex") != std::string::npos &&
              note.find("part.xex") == std::string::npos);
        CHECK(Image(Read(game / "default.xex")) == Image(plain) && Image(Read(game / "part.xex")) == Image(plain));
        CHECK(Read(game / "tool.xex") == foreign);
        CHECK(Xex_DecryptInstall(game, K(console), error) && Xex_PrepareInstall(game, error));
        // a program that isn't encrypted never asks, even with an encrypted module beside it ...
        Write(game / "part.xex", Encrypted(plain, console, image));
        note.clear();
        CHECK(!PlayerKey_Have(PlayerKey::Xbox360) && Xex_PrepareInstall(game, error, &note) && Xex_IsEncryptedFile(game / "part.xex"));
        CHECK(note.find("part.xex stays encrypted") != std::string::npos);
        // ... and with the key there that module is stored decrypted too, and an old install is changed over
        CHECK(PlayerKey_Save(PlayerKey::Xbox360, K(console), error));
        CHECK(Xex_PrepareInstall(game, error) && Image(Read(game / "part.xex")) == Image(plain));
        Write(game / "default.xex", Encrypted(plain, console, image));
        CHECK(Xex_PrepareInstall(game, error) && Image(Read(game / "default.xex")) == Image(plain));
        fs::remove(PlayerKey_Path(PlayerKey::Xbox360));
        CHECK(Xex_PrepareInstall(game, error));   // (the key isn't needed again)
    }

    // 3c. headers whose parts reach past the header's end
    {
        const Bytes locked = Encrypted(PlainXex(0, 0x1000), console, image);
        std::string error;
        for (uint32_t security : { (uint32_t)kHeader - 0x15F, (uint32_t)kHeader - 0x10, (uint32_t)kHeader + 0x10 })
        {
            Bytes d = locked;
            Put32(d, 0x10, security);
            const Bytes before = d;
            CHECK(!Xex_Decrypt(d, K(console), error) && d == before);
        }
        Bytes d = locked;   // the file format header: its last bytes past the end
        memcpy(&d[kHeader - 0x20], &d[kFormat], 8);
        Put32(d, 0x1C, (uint32_t)kHeader - 0x20);
        CHECK(Xex_IsEncrypted(d.data(), d.size()) && !Xex_Decrypt(d, K(console), error));
    }

    // 4. the keys a player gives
    {
        const PlayerKey x360 = PlayerKey::Xbox360;
        KeyBytes k;
        CHECK(PlayerKey_Parse(x360, "00010203 04050607-08090A0B:0c0d0e0f\r\n", k) && k == K(counting));
        CHECK(!PlayerKey_Parse(x360, "0001020304050607", k) && !PlayerKey_Parse(x360, "not a key", k));
        Write(dir / "key.bin", K(console));
        CHECK(PlayerKey_ParseFile(x360, dir / "key.bin", k) && k == K(console));
        const std::string hex = "05223f5c7996b3d0ed0a2744617e9bb8";   // the made-up key
        CHECK(PlayerKey_Parse(x360, hex, k) && k == K(console) && PlayerKey_Parse(x360, "0x" + hex, k) && k == K(console));
        // too few, too many, half a byte, other characters
        for (const std::string& text : { hex.substr(1), hex + "0", hex + "00", hex.substr(2), hex + "x", hex + ".", std::string(), std::string("0x") })
            CHECK(!PlayerKey_Parse(x360, text, k));
        // text files: with a line end, with Notepad's UTF-8 mark, in UTF-16
        auto text = [&](const std::string& s) { Write(dir / "key.txt", Bytes(s.begin(), s.end())); return PlayerKey_ParseFile(x360, dir / "key.txt", k) && k == K(console); };
        CHECK(text(hex + "\r\n") && text("\xEF\xBB\xBF" + hex));
        std::string wide = "\xFF\xFE";
        for (char c : hex) { wide += c; wide += '\0'; }
        CHECK(text(wide));
        // not key files: a folder, a missing file, a long file that starts like a key
        CHECK(!PlayerKey_ParseFile(x360, dir, k) && !PlayerKey_ParseFile(x360, dir / "none", k));
        CHECK(!text(hex + std::string(70000, ' ')) && text(hex + std::string(60000, ' ')));
        for (PlayerKey which : { PlayerKey::Wii, x360 })
        {
            std::string error;
            CHECK(!PlayerKey_Check(which, K(other)) && !PlayerKey_Check(which, {}));
            // refused with the key's name, and without the bytes given
            CHECK(!PlayerKey_Save(which, K(other), error) && error == std::string("That isn't the ") + PlayerKey_Info(which).name + ".");
            CHECK(!fs::exists(PlayerKey_Path(which)));
        }
        // a right key: kept, read back, and found again
        std::string error;
        PlayerKey_SetFolder(dir / "player2");   // (a folder that isn't there yet)
        CHECK(PlayerKey_Check(x360, K(console)) && !PlayerKey_Have(x360));
        CHECK(PlayerKey_Save(x360, K(console), error) && PlayerKey_Have(x360) && Read(PlayerKey_Path(x360)) == K(console));
        CHECK(PlayerKey_Load(x360, k) && k == K(console) && !PlayerKey_Have(PlayerKey::Wii));
#ifndef _WIN32
        CHECK((fs::status(PlayerKey_Path(x360)).permissions() & fs::perms::all) == (fs::perms::owner_read | fs::perms::owner_write));
#endif
        // put there by hand as text
        Write(PlayerKey_Path(x360), Bytes(hex.begin(), hex.end()));
        CHECK(PlayerKey_Have(x360));
        // a folder where the file belongs, and a file where the folder belongs: said, not thrown
        fs::remove(PlayerKey_Path(x360));
        fs::create_directories(PlayerKey_Path(x360));
        CHECK(!PlayerKey_Have(x360) && !PlayerKey_Save(x360, K(console), error) && error.find("couldn't be saved") != std::string::npos);
        Write(dir / "player3" / "keys", K(other));
        PlayerKey_SetFolder(dir / "player3");
        CHECK(!PlayerKey_Have(x360) && !PlayerKey_Save(x360, K(console), error) && error.find("couldn't be saved") != std::string::npos);
        PlayerKey which = x360;
        CHECK(PlayerKey_IsMissingError("the Wii common key is needed", &which) && which == PlayerKey::Wii);
        CHECK(!PlayerKey_IsMissingError("the disc is damaged", &which));
        CHECK(PlayerKey_ShownError("some reader: a common key is needed, and more words") ==
              "This Wii game is encrypted: the Wii common key is needed.");
        CHECK(PlayerKey_IsMissingError(PlayerKey_ShownError("a common key is needed"), &which) && which == PlayerKey::Wii);
        CHECK(PlayerKey_ShownError("the disc is damaged") == "the disc is damaged");
        CHECK(PlayerKey_Path(PlayerKey::Wii).filename() == "wii_common.key" &&
              PlayerKey_Path(x360).filename() == "xbox360_executable.key");
        PlayerKey_SetFolder(dir);
        CHECK(PlayerKey_Path(x360) == dir / "keys" / "xbox360_executable.key" && !PlayerKey_Have(x360));
        // a file there that isn't the key counts as none
        Write(PlayerKey_Path(x360), K(other));
        CHECK(!PlayerKey_Have(x360) && !PlayerKey_Load(x360, k));
        PlayerKey_SetFolder({});
    }

    // 4b. the hub's key-file screens (install/key_setup.h): rows, status words, finding keys in a folder by content
    {
        const PlayerKey x360 = PlayerKey::Xbox360;
        // only consoles that need a key, one row per key, consoles sharing a key in one row
        const std::vector<KeySetupConsole> consoles = { { "GameCube", false, PlayerKey::Wii }, { "Wii", true, PlayerKey::Wii },
                                                        { "Xbox 360", true, x360 }, { "Made-up", true, x360 } };
        const std::vector<KeySetupRow> rows = KeySetup_Rows(consoles);
        CHECK(rows.size() == 2 && rows[0].key == PlayerKey::Wii && rows[0].consoles == "Wii");
        CHECK(rows.size() == 2 && rows[1].key == x360 && rows[1].consoles == "Xbox 360, Made-up");
        CHECK(KeySetup_Rows({ { "GameCube", false, PlayerKey::Wii } }).empty());
        CHECK(std::string(KeySetup_StatusText(false)) == "Missing key file" && std::string(KeySetup_StatusText(true)) == "Has key file");
        CHECK(std::string(KeySetup_ButtonText(false)) == "Add key file..." && std::string(KeySetup_ButtonText(true)) == "Replace...");
        // "missing" until the key is stored, then not
        PlayerKey_SetFolder(dir / "setup");
        const std::vector<KeySetupRow> x360Row = { { x360, "Xbox 360" } };
        CHECK(KeySetup_AnyMissing(x360Row));
        std::string saveError;
        CHECK(PlayerKey_Save(x360, K(console), saveError) && !KeySetup_AnyMissing(x360Row));
        // a folder of files: found by what they hold, whatever their names; wrong keys, empty and big files passed over
        const fs::path scan = dir / "scan";
        Write(scan / "wii_common.key", K(other));            // named like a key, but no key of the table
        Write(scan / "empty.key", Bytes{});
        Write(scan / "big.bin", Bytes(70 * 1024, 7));
        std::string hex;
        for (uint8_t b : console) hex += std::format("{:02x}", b);
        Write(scan / "sub" / "notes.txt", Bytes(hex.begin(), hex.end()));   // the hex as text, one folder down
        const std::vector<PlayerKey> both = { PlayerKey::Wii, x360 };
        std::vector<KeyBytes> found;
        CHECK(KeySetup_ScanFolder(scan, both, found) == 1 && found.size() == 2 && found[0].empty() && found[1] == K(console));
        CHECK(KeySetup_ScanText(both, found) == "Found: Xbox 360 executable key.");
        // limits: subfolders not looked into, too small a size
        KeySetupScanLimits shallow;
        shallow.depth = 0;
        CHECK(KeySetup_ScanFolder(scan, both, found, shallow) == 0 && KeySetup_ScanText(both, found) == "No key files found in that folder.");
        KeySetupScanLimits tiny;
        tiny.size = 8;
        CHECK(KeySetup_ScanFolder(scan, both, found, tiny) == 0);
        // a folder that isn't there, or no keys asked for: nothing, no error
        CHECK(KeySetup_ScanFolder(dir / "not-there", both, found) == 0 && found.size() == 2);
        CHECK(KeySetup_ScanFolder(scan, {}, found) == 0 && found.empty());
        // the files limit counts files, not keys: a folder holding only the key is found with a limit of 1, not of 0
        Write(dir / "one" / "key.txt", Bytes(hex.begin(), hex.end()));
        KeySetupScanLimits oneFile, noFile;
        oneFile.files = 1;
        noFile.files = 0;
        CHECK(KeySetup_ScanFolder(dir / "one", both, found, oneFile) == 1 && found[1] == K(console));
        CHECK(KeySetup_ScanFolder(dir / "one", both, found, noFile) == 0 && found[1].empty());
        CHECK(KeySetup_ScanFolder(scan, both, found, noFile) == 0);
        // links are not followed (from rev-hubh's review of #176): a link to the key file, and a link to a folder holding
        // it, are passed over. (Making links needs developer mode or admin rights on Windows: then the case is skipped.)
        {
            std::error_code ec, ec2;
            fs::create_directories(dir / "links");
            fs::create_symlink(scan / "sub" / "notes.txt", dir / "links" / "key.txt", ec);
            fs::create_directory_symlink(scan / "sub", dir / "links" / "dir", ec2);
            if (!ec && !ec2) CHECK(KeySetup_ScanFolder(dir / "links", both, found) == 0 && found[1].empty());
            else printf("  (links not made here: %s; that case skipped)\n", (ec ? ec : ec2).message().c_str());
        }
        // a key file removed after it was stored reads "missing" again (the screens look again, nothing is remembered)
        std::error_code rm;
        fs::remove(PlayerKey_Path(x360), rm);
        CHECK(!rm && KeySetup_AnyMissing(x360Row));
        PlayerKey_SetFolder({});
    }

    // 5. speed: a program of a usual size
    {
        Bytes big = Encrypted(PlainXex(0, 1 << 20), console, image);
        big.resize(kHeader + (16 << 20));   // (the rest decrypts to nothing useful, which is fine for "MZ")
        std::string error;
        const auto t0 = std::chrono::steady_clock::now();
        CHECK(Xex_Decrypt(big, K(console), error));
        printf("  16 MB in %.0f ms\n", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    }
    std::error_code ec;
    fs::remove_all(dir, ec);   // this test's own temporary folder
    printf(s_failed ? "%d FAILED\n" : "all passed\n", s_failed);
    return s_failed ? 1 : 0;
}
#endif

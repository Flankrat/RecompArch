// SPDX-License-Identifier: GPL-3.0-or-later
// PSP downloaded (PSN / "NPDRM") games with the player's own files (PSP-KEYS-DESIGN.md section B; owner, Dec 23:
// "use JPCSP's GPL code, every key stripped into the player's key file, and check the player's own licence files").
// The steps are JPCSP's (crypto/AMCTRL.java, PGD.java, DRM.java at 00ac4d6d; GPL-3.0-or-later), ported to C++ in
// runtime/install/psp_npdrm/npdrm.cpp. Every value JPCSP keeps in KeyVault.java is read by name from keys/psp.key for
// the one call and wiped afterwards:
//   psp_npdrm_amHashKey3/4/5   the BB MAC / BB cipher's own values        (16 bytes each)
//   psp_npdrm_drmRifKey        opens a licence file's (.rif) key index     (16)
//   psp_npdrm_drmActdatKey     makes the console key for act.dat           (16)
//   (JPCSP's DRM.java also holds a 16-byte "iv" table; the steps taken here are AES-ECB, which doesn't use it, so it
//    is neither taken nor asked for. DRM.hleNpDrmGetFixedKey, the one CBC user, is not ported yet.)
//   psp_kirk_vault_38/39/3a/63 the KIRK rows the BB MAC and cipher use     (16 each, as in #169)
//   psp_openpsid               the player's OWN console's OpenPSID          (16; ties act.dat to that console)
// The BB functions' "mode 2" needs the console's own fuse key (KIRK commands 5 and 8): refused (NeedsConsole), as
// for saves. Only with RECOMP_PLAYER_KEYS; otherwise every call answers NotSupported.
#pragma once
#include "psp_plain.h"
#include <cstdint>
#include <string>
#include <vector>

enum class PspNpdrm { Ok, MissingValues, WrongValues, NeedsConsole, BadInput, NotSupported };

// One use of the BB MAC and BB cipher (sceDrmBB* in JPCSP's AMCTRL), with the player's values. The values are copied
// out of `keys` when it is made and wiped when it ends; a value the steps need but that isn't there (or has the wrong
// size) is noted in missing() and the step fails.
class PspAmctrl {
public:
    struct Mac { int mode = 0; uint8_t key[16] = {}; uint8_t pad[16] = {}; int padSize = 0; };
    struct Cipher { int mode = 0; int seed = 0; uint8_t buf[16] = {}; };
    explicit PspAmctrl(const NamedKeys& keys);
    ~PspAmctrl();
    PspAmctrl(const PspAmctrl&) = delete;
    PspAmctrl& operator=(const PspAmctrl&) = delete;

    int MacInit(Mac& ctx, int mode);
    int MacUpdate(Mac& ctx, const uint8_t* data, int length);
    int MacFinal(Mac& ctx, uint8_t hash[16], const uint8_t* key);            // key may be null
    int MacFinal2(Mac& ctx, const uint8_t hash[16], const uint8_t* key);     // 0: the hash matches
    // genMode 1: encrypt (makes a new header into data[0..16)), 2: decrypt (header read from data[0..16))
    int CipherInit(Cipher& ctx, int mode, int genMode, uint8_t* data, const uint8_t key[16], int seed);
    int CipherUpdate(Cipher& ctx, uint8_t* data, int length);
    int CipherFinal(Cipher& ctx);
    bool DecryptBBMacKey(const uint8_t key[16], int seed, uint8_t out[16]);
    // The key a BB MAC was made with, given the MAC (JPCSP's GetKeyFromBBMac; PPSSPP's bbmac_getkey)
    bool GetKeyFromBBMac(Mac& ctx, const uint8_t bbmac[16], uint8_t out[16]);

    const std::vector<std::string>& missing() const { return missing_; }
    bool needsConsole() const { return needsConsole_; }

    struct Impl;   // the copied values (npdrm.cpp only)
private:
    Impl* impl_;
    std::vector<std::string> missing_;
    bool needsConsole_ = false;
};

// A PGD data block as JPCSP's PGD.DecryptPGD: in = 16-byte header + data (size bytes), key = the game's key,
// seed and headerMode from the PGD header. plain = the data after the header (rounded up to 16).
PspNpdrm PspPgd_Decrypt(const PspBytes& in, const uint8_t key[16], int seed, int headerMode, const NamedKeys& keys,
                        PspBytes& plain, std::vector<std::string>& missing);

// The player's licence file (.rif, 0x98 bytes) and account file (act.dat, 0x1038 bytes): the key the licence holds,
// opened with act.dat, which is tied to the player's console by psp_openpsid (JPCSP's DRM.GetKeyFromRif).
// WrongValues is NOT detectable here (no hash in these steps); the game is the check, as for programs.
PspNpdrm PspDrm_KeyFromRif(const PspBytes& rif, const PspBytes& actdat, const NamedKeys& keys, uint8_t out[16],
                           std::vector<std::string>& missing);
// The content ID a licence file names (0x30 bytes at 0x10, up to its first zero), e.g. "UP0000-NPUZ00000_00-...".
// "" if the file isn't a licence file's size. (Every build: no value needed.)
std::string PspDrm_RifContentId(const PspBytes& rif);
// The content ID a PSN package (EBOOT.PBP) names in its NPUMDIMG header (0x30 bytes at 0x10 of the DATA.PSAR part).
std::string PspDrm_PbpContentId(const PspBytes& pbp);
// Whether the player's licence file is for this package (content IDs equal, neither empty): the ownership step.
bool PspDrm_RifMatchesGame(const PspBytes& rif, const PspBytes& pbp);

// Every name the NPDRM steps read (for the setup screen's size check and the tests), with its size
std::vector<std::pair<std::string, size_t>> PspNpdrm_KeyNames();
// The sentence for the player (no key value, no word on where values come from)
std::string PspNpdrm_Message(PspNpdrm result, const std::vector<std::string>& missing);

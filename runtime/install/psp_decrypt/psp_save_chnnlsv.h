// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch: what the adapted Core/HLE/sceChnnlsv.cpp (PPSSPP's save-data cipher and MAC) offers to
// runtime/install/psp_save_crypt.cpp. In place of PPSSPP's sceChnnlsv.h.
// The two context structs (pspChnnlsvContext1/2) and the six sceSd* prototypes below are taken from PPSSPP's
// Core/HLE/sceChnnlsv.h, commit 06d5847da382336dc93a73b5e5adcd23de2f305d:
//   Copyright (c) 2012- PPSSPP Project. "This program is free software: you can redistribute it and/or modify it
//   under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.0 or
//   later versions." Used here under GPL-3.0-or-later.
// Modified for RecompArch (Dec 2026): PPSSPP's own includes and its HLE registration left out; psp_save_begin/end,
// the psp_savedata declarations (SavedataCrypt.cpp) and comments added by us.
// No key value here: the cipher's own values and the KIRK rows it uses come from the player's key file
// (psp_save_* and psp_kirk_vault_* in keys/psp.key).
#pragma once
#include "psp_prx_decrypt.h"
#include "ext/libkirk/kirk_engine.h"

typedef struct _pspChnnlsvContext1 {
	s32_le mode;        // MAC mode
	u8 result[0x10];
	u8 key[0x10];
	s32_le keyLength;
} pspChnnlsvContext1;

typedef struct _pspChnnlsvContext2 {
	s32_le mode;        // cipher mode
	s32_le unkn;        // block counter
	u8 cryptedData[0x92];
} pspChnnlsvContext2;

int sceSdMacInit(pspChnnlsvContext1& ctx, int value);
int sceSdMacUpdate(pspChnnlsvContext1& ctx, const u8* data, int length);
int sceSdCipherInit(pspChnnlsvContext2& ctx2, int mode, int uknw, u8* data, const u8* cryptkey);
int sceSdCipherUpdate(pspChnnlsvContext2& ctx, u8* data, int alignedLen);
int sceSdCipherFinal(pspChnnlsvContext2& ctx);
int sceSdMacFinal(pspChnnlsvContext1& ctx, u8* in_hash, const u8* in_key);

// RecompArch: start a run (KIRK's state set up, as PPSSPP's Register_sceChnnlsv did once) and end it (KIRK's state and
// the work buffer wiped, so no value or plain data stays in them)
void psp_save_begin(void);
void psp_save_end(void);
int psp_save_test_wiped(void);   // for the tests: KIRK's state and the work buffer all zeros
// (psp_save_slots, the names of the values this file uses: psp_key_slots.h)

// From PPSSPP's SavedataParam.cpp (Core/Dialog/SavedataCrypt.cpp here): a save's data file and its PARAM.SFO hashes
namespace psp_savedata {
int EncryptData(unsigned int mode, unsigned char *data, int *dataLen, int *alignedLen, unsigned char *hash, const u8 *cryptkey);
int DecryptData(unsigned int mode, unsigned char *data, int *dataLen, int *alignedLen, const u8 *cryptkey, const u8 *expectedHash);
// (RecompArch: own11D0, null when a save is written: see SavedataCrypt.cpp)
int UpdateHash(u8 *sfoData, int sfoSize, int sfoDataParamsOffset, int encryptmode, const u8 *own11D0 = nullptr);
int BuildHash(uint8_t *output, const uint8_t *data, unsigned int len, unsigned int alignedLen, int mode, const uint8_t *cryptkey);
}

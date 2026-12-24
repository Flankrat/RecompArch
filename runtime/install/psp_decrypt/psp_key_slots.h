// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch: the empty key buffers of the adapted PPSSPP files and their names in the player's key file.
// No value is in the program: runtime/install/psp_plain.cpp fills the buffers from the player's file before a
// decryption and wipes them afterwards. A buffer that is used while it isn't filled records its name as missing.
#pragma once
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct PspKeySlot {
	const char* name;   // the value's name in the key file: psp_kirk_*, psp_prx_* or psp_save_*
	void* buf;          // the buffer it fills
	size_t size;        // its bytes
	int loaded;         // filled from the player's file for this decryption
} PspKeySlot;
PspKeySlot* psp_kirk_slots(size_t* count);   // ext/libkirk/kirk_engine.c
PspKeySlot* psp_prx_slots(size_t* count);    // Core/ELF/PrxDecrypter.cpp
PspKeySlot* psp_save_slots(size_t* count);   // Core/HLE/sceChnnlsv.cpp (save data: psp_save_*)
// 1 if the buffer starting at p is filled; 0 (and its name noted as missing) if not
int psp_key_need(const void* p);
#ifdef __cplusplus
}
#endif

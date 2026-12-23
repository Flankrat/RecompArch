#include "psp_key_switch.h"
#if RECOMP_PLAYER_KEYS
/* Modified for RecompArch (Dec 2026): every built-in key table was removed by a script (strip2.py) and replaced by an
   empty buffer filled from the player's own key file (names in sceChnnlsv.cpp.slots.inc); checks for missing values
   added (psp_save_need_type, psp_save_need_hash); the game-facing HLE wrappers, the module tables and the "semaphore"
   KIRK calls were left out (the program calls the six sceSd* functions directly); psp_save_begin/psp_save_end take the
   place of Register_sceChnnlsv and wipe the state; own header psp_save_chnnlsv.h; see CREDITS.md. */
// Copyright (c) 2012- PPSSPP Project.

// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, version 2.0 or later versions.

// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License 2.0 for more details.

// A copy of the GPL 2.0 should have been included with the program.
// If not, see http://www.gnu.org/licenses/

// Official git repository and contact information can be found at
// https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/.

#include "psp_save_chnnlsv.h"   // RecompArch: our own header in place of PPSSPP's HLE headers and sceChnnlsv.h
#include "psp_key_slots.h"
#include <random>

static KirkState g_kirk;

static u8 dataBuf[2048+20];
static u8 *dataBuf2 = dataBuf + 20;

static u8 hash198C[16]; /* RecompArch: filled from the player's key file ("psp_save_hash198C", 16 bytes) */
static u8 hash19BC[16]; /* RecompArch: filled from the player's key file ("psp_save_hash19BC", 16 bytes) */

static u8 key19CC[16]; /* RecompArch: filled from the player's key file ("psp_save_key19CC", 16 bytes) */
static u8 key19DC[16]; /* RecompArch: filled from the player's key file ("psp_save_key19DC", 16 bytes) */
static u8 key199C[16]; /* RecompArch: filled from the player's key file ("psp_save_key199C", 16 bytes) */
static u8 key19AC[16]; /* RecompArch: filled from the player's key file ("psp_save_key19AC", 16 bytes) */

// RecompArch: the values a cipher type xors in (87: modes 3/4, 100: modes 5/6) and a MAC mode's final value must have
// come from the player's file; otherwise their names are noted as missing and the step fails (never runs on zeros).
// Single & so that every missing name of the step is noted, not only the first.
#define PSP_SAVE_MISSING (-259)
static int psp_save_need_type(int type)
{
	if (type == 87) return psp_key_need(key199C) & psp_key_need(key19AC);
	if (type == 100) return psp_key_need(key19CC) & psp_key_need(key19DC);
	return 1;
}
static int psp_save_need_hash(int mode)
{
	if (mode == 3 || mode == 4) return psp_key_need(hash198C);
	if (mode == 5 || mode == 6) return psp_key_need(hash19BC);
	return 1;
}

static void *memxor(void * dest, const void * src, size_t n)
{
	char const *s = (char const*)src;
	char *d = (char*)dest;

	for (; n > 0; n--)
		*d++ ^= *s++;

	return dest;
}

// The reason for the values from *FromMode calculations are not known.
static int numFromMode(int mode)
{
	int num = 0;
	switch(mode)
	{
	case 1:
		num = 3;
		break;
	case 2:
		num = 5;
		break;
	case 3:
		num = 12;
		break;
	case 4:
		num = 13;
		break;
	case 6:
		num = 17;
		break;
	default:
		num = 16;
		break;
	}
	return num;
}
static int numFromMode2(int mode)
{
	int num = 18;
	if (mode == 1)
		num = 4;
	else if (mode == 3)
		num = 14;
	return num;
}

static int typeFromMode(int mode)
{
	return (mode == 1 || mode == 2) ? 83 :
	      ((mode == 3 || mode == 4) ? 87 : 100);	
}

static int kirkSendCmd(KirkState *kirk, u8* data, int length, int num, bool encrypt)
{
	*(int*)(data+0) = encrypt ? KIRK_MODE_ENCRYPT_CBC : KIRK_MODE_DECRYPT_CBC;
	*(int*)(data+4) = 0;
	*(int*)(data+8) = 0;
	*(int*)(data+12) = num;
	*(int*)(data+16) = length;

	if (kirk_sceUtilsBufferCopyWithRange(kirk, data, length + 20, data, length + 20, encrypt ? KIRK_CMD_ENCRYPT_IV_0 : KIRK_CMD_DECRYPT_IV_0))
		return -257;

	return 0;
}

static int kirkSendFuseCmd(KirkState *kirk, u8* data, int length, bool encrypt)
{
	*(int*)(data+0) = encrypt ? KIRK_MODE_ENCRYPT_CBC : KIRK_MODE_DECRYPT_CBC;
	*(int*)(data+4) = 0;
	*(int*)(data+8) = 0;
	*(int*)(data+12) = 256;
	*(int*)(data+16) = length;

	// Note: CMD 5 and 8 are not available, will always return -1
	if (kirk_sceUtilsBufferCopyWithRange(kirk, data, length + 20, data, length + 20, encrypt ? KIRK_CMD_ENCRYPT_IV_FUSE : KIRK_CMD_DECRYPT_IV_FUSE))
		return -258;

	return 0;
}

static int sub_15B0(KirkState *kirk, u8* data, int alignedLen, u8* buf, int val)
{
	u8 sp0[16];
	memcpy(sp0, data+alignedLen+4, 16);

	int res = kirkSendCmd(kirk, data, alignedLen, val, false);
	if (res)
		return res;

	memxor(data, buf, 16);
	memcpy(buf, sp0, 16);
	return 0;
}

static int sub_0000(KirkState *kirk, u8* data_out, u8* data, int alignedLen, const u8* data2, int& data3, int mode)
{
	memcpy(data_out+20, data2, 16);
	// Mode 1:2 is 83, 3:4 is 87, 5:6 is 100
	int type = typeFromMode(mode);
	int res;
	if (!psp_save_need_type(type))   // RecompArch
		return PSP_SAVE_MISSING;

	if (type == 87)
		memxor(data_out+20, key19AC, 16);
	else if (type == 100)
		memxor(data_out+20, key19DC, 16);

	// Odd is Cmd, Even is FuseCmd
	switch(mode)
	{
	case 2: case 4:	case 6:	res = kirkSendFuseCmd(kirk, data_out, 16, false);
	break;
	case 1:	case 3:	default:res = kirkSendCmd(kirk, data_out, 16, numFromMode2(mode), false);
	break;
	}

	if (type == 87)
		memxor(data_out, key199C, 16);
	else if (type == 100)
		memxor(data_out, key19CC, 16);

	if (res)
		return res;

	u8 sp0[16], sp16[16];
	memcpy(sp16, data_out, 16);
	if (data3 == 1)
	{
		memset(sp0, 0, 16);
	}
	else
	{
		memcpy(sp0, sp16, 12);
		*(u32*)(sp0+12) = data3-1;
	}

	if (alignedLen > 0)
	{
		for(int i = 20; i < alignedLen + 20; i += 16)
		{
			memcpy(data_out+i, sp16, 12);
			*(u32*)(data_out+12+i) = data3;
			data3++;
		}
	}

	res = sub_15B0(kirk, data_out, alignedLen, sp0, type);
	if (res)
		return res;

	if (alignedLen > 0)
		memxor(data, data_out, alignedLen);

	return 0;
}

static int sub_1510(KirkState *kirk, u8* data, int size, u8* result , int num)
{
	memxor(data+20, result, 16);

	int res = kirkSendCmd(kirk, data, size, num, true);
	if(res)
		return res;

	memcpy(result, data+size+4, 16);
	return 0;
}

static int sub_17A8(KirkState *kirk, u8* data)
{
	if (kirk_sceUtilsBufferCopyWithRange(kirk, data, 20, 0, 0, 14) == 0)
		return 0;
	return -261;
}

int sceSdMacFinal(pspChnnlsvContext1& ctx, u8* in_hash, const u8* in_key)
{
	if(ctx.keyLength >= 17)
		return -1026;
	if (!psp_save_need_hash(ctx.mode))   // RecompArch
		return PSP_SAVE_MISSING;

	int num = numFromMode(ctx.mode);

	memset(dataBuf2, 0, 16);

	int res = kirkSendCmd(&g_kirk, dataBuf, 16, num, true);
	if(res)
		return res;

	u8 data1[16], data2[16];

	memcpy(data1, dataBuf2, 16);
	int tmp1 = (data1[0] & 0x80) ? 135 : 0;

	for(int i = 0; i < 15; i++)
	{
		u8 val1 = data1[i] << 1;
		u8 val2 = data1[i+1] >> 7;
		data1[i] = val1 | val2;
	}

	u8 tmp2 = data1[15] << 1;
	tmp2 = tmp1 ^ tmp2;
	data1[15] = tmp2;

	if(ctx.keyLength < 16)
	{
		tmp1 = 0;
		if((s8)data1[0] < 0)
		{
			tmp1 = 135;
		}
		for(int i = 0; i < 15; i++)
		{
			u8 val1 = data1[i] << 1;
			u8 val2 = data1[i+1] >> 7;
			data1[i] = val1 | val2;
		}
		u8 tmp2 = data1[15] << 1;
		tmp2 = tmp1 ^ tmp2;
		data1[15] = tmp2;

		int oldKeyLength = ctx.keyLength;
		*(s8*)(ctx.key + ctx.keyLength) = -128;
		int i = oldKeyLength + 1;
		if(i < 16)
			memset(ctx.key + i, 0, 16 - i);
	}

	memxor(ctx.key, data1, 16);
	memcpy(dataBuf2, ctx.key, 16);
	memcpy(data2, ctx.result, 16);

	int ret = sub_1510(&g_kirk, dataBuf, 16, data2, num);
	if(ret)
		return ret;

	if(ctx.mode == 3 || ctx.mode == 4)
		memxor(data2, hash198C, 16);
	else if(ctx.mode == 5 || ctx.mode == 6)
		memxor(data2, hash19BC, 16);

	int cond = ((ctx.mode ^ 0x2) < 1 || (ctx.mode ^ 0x4) < 1 || ctx.mode == 6);
	if(cond != 0)
	{
		memcpy(dataBuf2, data2, 16);
		int ret = kirkSendFuseCmd(&g_kirk, dataBuf, 16, true);
		if(ret)
			return ret;

		int res = kirkSendCmd(&g_kirk, dataBuf, 16, num, true);
		if(res)
			return res;

		memcpy(data2, dataBuf2, 16);
	}

	if(in_key != 0)
	{
		for(int i = 0; i < 16; i++)
		{
			data2[i] = in_key[i] ^ data2[i];
		}

		memcpy(dataBuf2, data2, 16);

		int res = kirkSendCmd(&g_kirk, dataBuf, 16, num, true);
		if(res)
			return res;

		memcpy(data2, dataBuf2, 16);
	}
	memcpy(in_hash, data2, 16);
	sceSdMacInit(ctx, 0);

	return 0;
}

int sceSdMacInit(pspChnnlsvContext1& ctx, int value)
{
	ctx.mode = value;
	memset(ctx.result, 0, 16);
	memset(ctx.key, 0, 16);
	ctx.keyLength = 0;
	return 0;
}

int sceSdMacUpdate(pspChnnlsvContext1& ctx, const u8* data, int length)
{
	if(ctx.keyLength >= 17)
		return -1026;

	if(ctx.keyLength + length < 17)
	{
		memcpy(ctx.key+ctx.keyLength, data, length);
		ctx.keyLength = ctx.keyLength + length;
		return 0;
	}
	int num = numFromMode(ctx.mode);

	memset(dataBuf2, 0, 2048);
	memcpy(dataBuf2, ctx.key, ctx.keyLength);

	int len = (ctx.keyLength + length) & 0xF;
	if(len == 0) len = 16;

	int newSize = ctx.keyLength;
	ctx.keyLength = len;

	int diff = length - len;
	memcpy(ctx.key, data+diff, len);
	for(int i = 0; i < diff; i++)
	{
		if(newSize == 2048)
		{
			int res = sub_1510(&g_kirk, dataBuf, 2048, ctx.result, num);
			if(res)
				return res;
			newSize = 0;
		}
		dataBuf2[newSize] = data[i];
		newSize++;
	}
	if(newSize)
		sub_1510(&g_kirk, dataBuf, newSize, ctx.result, num);
	// The RE code showed this always returning 0. I suspect it would want to return res instead.
	return 0;
}

int sceSdCipherInit(pspChnnlsvContext2& ctx2, int mode, int uknw, u8* data, const u8* cryptkey)
{
	ctx2.mode = mode;
	ctx2.unkn = 1;
	if (uknw == 2)
	{
		memcpy(ctx2.cryptedData, data, 16);
		if (cryptkey)
			memxor(ctx2.cryptedData, cryptkey, 16);

		return 0;
	}
	else if (uknw == 1)
	{
		u8 kirkHeader[37];
		u8* kirkData = kirkHeader+20;
		int res = sub_17A8(&g_kirk, kirkHeader);
		if (res)
			return res;

		memcpy(kirkHeader+20, kirkHeader, 16);
		memset(kirkHeader+32, 0, 4);

		int type = typeFromMode(mode);
		if (!psp_save_need_type(type))   // RecompArch
			return PSP_SAVE_MISSING;
		if (type == 87)
			memxor(kirkData, key199C, 16);
		else if (type == 100)
			memxor(kirkData, key19CC, 16);

		switch (mode)
		{
		case 2:	case 4:	case 6:	res = kirkSendFuseCmd(&g_kirk, kirkHeader, 16, true);
		break;
		case 1:	case 3:	default:res = kirkSendCmd(&g_kirk, kirkHeader, 16, numFromMode2(mode), true);
		break;
		}

		if (type == 87)
			memxor(kirkData, key19AC, 16);
		else if (type == 100)
			memxor(kirkData, key19DC, 16);

		if (res)
			return res;

		memcpy(ctx2.cryptedData, kirkData, 16);
		memcpy(data, kirkData, 16);
		if (cryptkey)
			memxor(ctx2.cryptedData, cryptkey, 16);
	}

	return 0;
}

int sceSdCipherUpdate(pspChnnlsvContext2& ctx, u8* data, int alignedLen)
{
	if (alignedLen == 0)
	{
		return 0;
	}
	if ((alignedLen & 0xF) != 0)
	{
		return -1025;
	}
	int i = 0;
	u8 kirkData[20+2048];
	if ((u32)alignedLen >= (u32)2048)
	{
		for(i = 0; alignedLen >= 2048; i += 2048)
		{
			int ctx_unkn = ctx.unkn;
			int res = sub_0000(&g_kirk, kirkData, data + i, 2048, ctx.cryptedData, ctx_unkn, ctx.mode);
			ctx.unkn = ctx_unkn;
			alignedLen -= 2048;
			if (res)
				return res;
		}
	}
	if (alignedLen == 0)
	{
		return 0;
	}
	int ctx_unkn = ctx.unkn;
	int res = sub_0000(&g_kirk, kirkData, data + i, alignedLen, ctx.cryptedData, ctx_unkn, ctx.mode);
	ctx.unkn = ctx_unkn;
	return res;
}

int sceSdCipherFinal(pspChnnlsvContext2& ctx)
{
	memset(ctx.cryptedData, 0, 16);
	ctx.unkn = 0;
	ctx.mode = 0;

	return 0;
}

// RecompArch: in place of Register_sceChnnlsv (which also registered the game-facing calls): KIRK's state for one run,
// and afterwards KIRK's state and the work buffer wiped. PPSSPP sets KIRK up once per session, so its random numbers
// (KIRK 14, the IV in front of every new save) go on from one save to the next. Here it is set up for every call, and
// kirk_init's seed is only the clock in seconds (kirk_init2 doesn't use the seed bytes it is given), so two saves in
// the same second got the same IV, and with it the same stream of xored blocks. So the generator's state gets 20
// bytes from the system's random source on every start.
void psp_save_begin(void)
{
	kirk_init(&g_kirk);
	std::random_device rd;
	for (size_t i = 0; i < sizeof(g_kirk.PRNG_DATA); i++)
		g_kirk.PRNG_DATA[i] ^= (u8)rd();
}
void psp_save_end(void)
{
	volatile u8* k = (volatile u8*)&g_kirk;
	for (size_t i = 0; i < sizeof(g_kirk); i++) k[i] = 0;
	volatile u8* b = dataBuf;
	for (size_t i = 0; i < sizeof(dataBuf); i++) b[i] = 0;
}
// For the tests: 1 if KIRK's state and the work buffer are all zeros (as psp_save_end leaves them)
int psp_save_test_wiped(void)
{
	const u8* k = (const u8*)&g_kirk;
	for (size_t i = 0; i < sizeof(g_kirk); i++) if (k[i]) return 0;
	for (size_t i = 0; i < sizeof(dataBuf); i++) if (dataBuf[i]) return 0;
	return 1;
}

// RecompArch: the names of the player's key-file values this file uses, and their buffers (no values)
#define PSP_KEY_SLOT(n, b, s) { n, (void*)(b), s, 0 },
static PspKeySlot psp_save_slot_table[] = {
#include "sceChnnlsv.cpp.slots.inc"
};
#undef PSP_KEY_SLOT
extern "C" PspKeySlot* psp_save_slots(size_t* count) { *count = sizeof(psp_save_slot_table) / sizeof(psp_save_slot_table[0]); return psp_save_slot_table; }
#endif // RECOMP_PLAYER_KEYS

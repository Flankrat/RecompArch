#include "psp_key_switch.h"
#if RECOMP_PLAYER_KEYS
/* Modified for RecompArch (Dec 2026): every built-in key table was removed by a script and replaced by an empty buffer
   filled from the player's own key file (names in PrxDecrypter.cpp.slots.inc); checks for missing values added; see CREDITS.md. */
#include <algorithm>
#include <array>
#include <string.h>

extern "C"
{
#include "ext/libkirk/kirk_engine.h"
#include "ext/libkirk/SHA1.h"
}
#include "psp_prx_decrypt.h"   // RecompArch: our own header and types in place of PPSSPP's Common/ and PrxDecrypter.h
#include "psp_key_slots.h"

#define ROUNDUP16(x)  (((x)+15)&~15)

// Thank you PSARDUMPER & JPCSP keys

// PRXDecrypter 16-byte tag keys.
static u8 keys260_0[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys260_0", 16 bytes) */
static u8 keys260_1[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys260_1", 16 bytes) */
static u8 keys260_2[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys260_2", 16 bytes) */
static u8 keys280_0[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys280_0", 16 bytes) */
static u8 keys280_1[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys280_1", 16 bytes) */
static u8 keys280_2[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys280_2", 16 bytes) */
static u8 keys300_0[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys300_0", 16 bytes) */
static u8 keys300_1[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys300_1", 16 bytes) */
static u8 keys300_2[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys300_2", 16 bytes) */
static u8 keys303_0[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys303_0", 16 bytes) */
static u8 keys310_0[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys310_0", 16 bytes) */
static u8 keys310_1[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys310_1", 16 bytes) */
static u8 keys310_2[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys310_2", 16 bytes) */
static u8 keys310_3[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys310_3", 16 bytes) */
static u8 keys330_0[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys330_0", 16 bytes) */
static u8 keys330_1[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys330_1", 16 bytes) */
static u8 keys330_2[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys330_2", 16 bytes) */
static u8 keys330_3[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys330_3", 16 bytes) */
static u8 keys330_4[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys330_4", 16 bytes) */
static u8 keys360_0[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys360_0", 16 bytes) */
static u8 keys360_1[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys360_1", 16 bytes) */
static u8 keys370_0[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys370_0", 16 bytes) */
static u8 keys370_1[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys370_1", 16 bytes) */
static u8 keys370_2[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys370_2", 16 bytes) */
static u8 keys390_0[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys390_0", 16 bytes) */
static u8 keys390_1[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys390_1", 16 bytes) */
static u8 keys500_0[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys500_0", 16 bytes) */
static u8 keys500_1[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys500_1", 16 bytes) */
static u8 keys500_2[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys500_2", 16 bytes) */
static u8 keys500_c[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys500_c", 16 bytes) */
static u8 keys505_a[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys505_a", 16 bytes) */
static u8 keys505_0[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys505_0", 16 bytes) */
static u8 keys505_1[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys505_1", 16 bytes) */
static u8 keys570_5k[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys570_5k", 16 bytes) */
static u8 keys600_1[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys600_1", 16 bytes) */
static u8 keys600_2[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys600_2", 16 bytes) */
static u8 keys620_0[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys620_0", 16 bytes) */
static u8 keys620_1[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys620_1", 16 bytes) */
static u8 keys620_a[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys620_a", 16 bytes) */
static u8 keys620_e[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys620_e", 16 bytes) */
static u8 keys620_5[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys620_5", 16 bytes) */
static u8 keys620_5k[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys620_5k", 16 bytes) */
static u8 keys620_5v[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys620_5v", 16 bytes) */
static u8 keys630_k1[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys630_k1", 16 bytes) */
static u8 keys630_k2[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys630_k2", 16 bytes) */
static u8 keys630_k3[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys630_k3", 16 bytes) */
static u8 keys630_k4[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys630_k4", 16 bytes) */
static u8 keys630_k5[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys630_k5", 16 bytes) */
static u8 keys630_k6[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys630_k6", 16 bytes) */
static u8 keys630_k7[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys630_k7", 16 bytes) */
static u8 keys630_k8[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys630_k8", 16 bytes) */
static u8 keys636_k1[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys636_k1", 16 bytes) */
static u8 keys636_k2[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys636_k2", 16 bytes) */
static u8 keys638_k4[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys638_k4", 16 bytes) */
static u8 keys639_k3[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys639_k3", 16 bytes) */
static u8 keys660_k1[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys660_k1", 16 bytes) */
static u8 keys660_k2[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys660_k2", 16 bytes) */
static u8 keys660_k3[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys660_k3", 16 bytes) */
static u8 keys660_v1[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys660_v1", 16 bytes) */
static u8 keys660_v2[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys660_v2", 16 bytes) */
static u8 keys660_v3[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys660_v3", 16 bytes) */
static u8 keys660_v4[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys660_v4", 16 bytes) */
static u8 keys660_v5[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys660_v5", 16 bytes) */
static u8 keys660_v6[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys660_v6", 16 bytes) */
static u8 keys660_k4[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys660_k4", 16 bytes) */
static u8 keys660_k5[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys660_k5", 16 bytes) */
static u8 keys660_k6[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys660_k6", 16 bytes) */
static u8 keys660_k7[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys660_k7", 16 bytes) */
static u8 keys660_v7[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys660_v7", 16 bytes) */
static u8 keys660_v8[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys660_v8", 16 bytes) */
static u8 keys660_k8[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys660_k8", 16 bytes) */
static u8 key_21C0[16]; /* RecompArch: filled from the player's key file ("psp_prx_key_21C0", 16 bytes) */
static u8 key_2250[16]; /* RecompArch: filled from the player's key file ("psp_prx_key_2250", 16 bytes) */
static u8 key_22E0[16]; /* RecompArch: filled from the player's key file ("psp_prx_key_22E0", 16 bytes) */
static u8 key_2D80[16]; /* RecompArch: filled from the player's key file ("psp_prx_key_2D80", 16 bytes) */
static u8 key_2D90[16]; /* RecompArch: filled from the player's key file ("psp_prx_key_2D90", 16 bytes) */
static u8 key_2DA8[16]; /* RecompArch: filled from the player's key file ("psp_prx_key_2DA8", 16 bytes) */
static u8 key_2DB8[16]; /* RecompArch: filled from the player's key file ("psp_prx_key_2DB8", 16 bytes) */
static u8 key_D91605F0[16]; /* RecompArch: filled from the player's key file ("psp_prx_key_D91605F0", 16 bytes) */
static u8 key_D91606F0[16]; /* RecompArch: filled from the player's key file ("psp_prx_key_D91606F0", 16 bytes) */
static u8 key_D91608F0[16]; /* RecompArch: filled from the player's key file ("psp_prx_key_D91608F0", 16 bytes) */
static u8 key_D91609F0[16]; /* RecompArch: filled from the player's key file ("psp_prx_key_D91609F0", 16 bytes) */
static u8 key_D9160AF0[16]; /* RecompArch: filled from the player's key file ("psp_prx_key_D9160AF0", 16 bytes) */
static u8 key_D9160BF0[16]; /* RecompArch: filled from the player's key file ("psp_prx_key_D9160BF0", 16 bytes) */
static u8 key_D91611F0[16]; /* RecompArch: filled from the player's key file ("psp_prx_key_D91611F0", 16 bytes) */
static u8 key_D91612F0[16]; /* RecompArch: filled from the player's key file ("psp_prx_key_D91612F0", 16 bytes) */
static u8 key_D91613F0[16]; /* RecompArch: filled from the player's key file ("psp_prx_key_D91613F0", 16 bytes) */
static u8 key_D91614F0[16]; /* RecompArch: filled from the player's key file ("psp_prx_key_D91614F0", 16 bytes) */
static u8 key_D91615F0[16]; /* RecompArch: filled from the player's key file ("psp_prx_key_D91615F0", 16 bytes) */
static u8 key_D91616F0[16]; /* RecompArch: filled from the player's key file ("psp_prx_key_D91616F0", 16 bytes) */
static u8 key_D91617F0[16]; /* RecompArch: filled from the player's key file ("psp_prx_key_D91617F0", 16 bytes) */
static u8 key_D91618F0[16]; /* RecompArch: filled from the player's key file ("psp_prx_key_D91618F0", 16 bytes) */
static u8 key_D91619F0[16]; /* RecompArch: filled from the player's key file ("psp_prx_key_D91619F0", 16 bytes) */
static u8 key_D9161AF0[16]; /* RecompArch: filled from the player's key file ("psp_prx_key_D9161AF0", 16 bytes) */
static u8 key_D91620F0[16]; /* RecompArch: filled from the player's key file ("psp_prx_key_D91620F0", 16 bytes) */
static u8 key_D91621F0[16]; /* RecompArch: filled from the player's key file ("psp_prx_key_D91621F0", 16 bytes) */
static u8 key_D91622F0[16]; /* RecompArch: filled from the player's key file ("psp_prx_key_D91622F0", 16 bytes) */
static u8 key_D91623F0[16]; /* RecompArch: filled from the player's key file ("psp_prx_key_D91623F0", 16 bytes) */
static u8 key_D91624F0[16]; /* RecompArch: filled from the player's key file ("psp_prx_key_D91624F0", 16 bytes) */
static u8 key_D91628F0[16]; /* RecompArch: filled from the player's key file ("psp_prx_key_D91628F0", 16 bytes) */
static u8 key_D91680F0[16]; /* RecompArch: filled from the player's key file ("psp_prx_key_D91680F0", 16 bytes) */
static u8 key_D91681F0[16]; /* RecompArch: filled from the player's key file ("psp_prx_key_D91681F0", 16 bytes) */
static u8 key_2E5E0AF0[16]; /* RecompArch: filled from the player's key file ("psp_prx_key_2E5E0AF0", 16 bytes) */
static u8 xor_2E5E0AF0[16]; /* RecompArch: filled from the player's key file ("psp_prx_xor_2E5E0AF0", 16 bytes) */
static u8 key_2E5E10F0[16]; /* RecompArch: filled from the player's key file ("psp_prx_key_2E5E10F0", 16 bytes) */
static u8 xor_2E5E10F0[16]; /* RecompArch: filled from the player's key file ("psp_prx_xor_2E5E10F0", 16 bytes) */
static u8 key_2E5E11F0[16]; /* RecompArch: filled from the player's key file ("psp_prx_key_2E5E11F0", 16 bytes) */
static u8 xor_2E5E11F0[16]; /* RecompArch: filled from the player's key file ("psp_prx_xor_2E5E11F0", 16 bytes) */
static u8 key_2E5E12F0[16]; /* RecompArch: filled from the player's key file ("psp_prx_key_2E5E12F0", 16 bytes) */
static u8 xor_2E5E12F0[16]; /* RecompArch: filled from the player's key file ("psp_prx_xor_2E5E12F0", 16 bytes) */
static u8 key_2E5E13F0[16]; /* RecompArch: filled from the player's key file ("psp_prx_key_2E5E13F0", 16 bytes) */
static u8 xor_2E5E13F0[16]; /* RecompArch: filled from the player's key file ("psp_prx_xor_2E5E13F0", 16 bytes) */
static u8 key_2E5E80F0[16]; /* RecompArch: filled from the player's key file ("psp_prx_key_2E5E80F0", 16 bytes) */
static u8 xor_2E5E80F0[16]; /* RecompArch: filled from the player's key file ("psp_prx_xor_2E5E80F0", 16 bytes) */
static u8 key_2E5E90F0[16]; /* RecompArch: filled from the player's key file ("psp_prx_key_2E5E90F0", 16 bytes) */
static u8 xor_2E5E90F0[16]; /* RecompArch: filled from the player's key file ("psp_prx_xor_2E5E90F0", 16 bytes) */
static u8 key_2FD30BF0[16]; /* RecompArch: filled from the player's key file ("psp_prx_key_2FD30BF0", 16 bytes) */
static u8 keys02G_E[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys02G_E", 16 bytes) */
static u8 keys03G_E[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys03G_E", 16 bytes) */
static u8 keys05G_E[16]; /* RecompArch: filled from the player's key file ("psp_prx_keys05G_E", 16 bytes) */
static u8 oneseg_310[16]; /* RecompArch: filled from the player's key file ("psp_prx_oneseg_310", 16 bytes) */
static u8 oneseg_300[16]; /* RecompArch: filled from the player's key file ("psp_prx_oneseg_300", 16 bytes) */
static u8 oneseg_280[16]; /* RecompArch: filled from the player's key file ("psp_prx_oneseg_280", 16 bytes) */
static u8 oneseg_260_271[16]; /* RecompArch: filled from the player's key file ("psp_prx_oneseg_260_271", 16 bytes) */
static u8 oneseg_slim[16]; /* RecompArch: filled from the player's key file ("psp_prx_oneseg_slim", 16 bytes) */
static u8 ms_app_main[16]; /* RecompArch: filled from the player's key file ("psp_prx_ms_app_main", 16 bytes) */
static u8 demokeys_280[16]; /* RecompArch: filled from the player's key file ("psp_prx_demokeys_280", 16 bytes) */
static u8 demokeys_3XX_1[16]; /* RecompArch: filled from the player's key file ("psp_prx_demokeys_3XX_1", 16 bytes) */
static u8 demokeys_3XX_2[16]; /* RecompArch: filled from the player's key file ("psp_prx_demokeys_3XX_2", 16 bytes) */
static u8 ebootbin_271_new[16]; /* RecompArch: filled from the player's key file ("psp_prx_ebootbin_271_new", 16 bytes) */
static u8 gameshare_260_271[16]; /* RecompArch: filled from the player's key file ("psp_prx_gameshare_260_271", 16 bytes) */
static u8 gameshare_280[16]; /* RecompArch: filled from the player's key file ("psp_prx_gameshare_280", 16 bytes) */
static u8 gameshare_300[16]; /* RecompArch: filled from the player's key file ("psp_prx_gameshare_300", 16 bytes) */
static u8 gameshare_310[16]; /* RecompArch: filled from the player's key file ("psp_prx_gameshare_310", 16 bytes) */
static u8 key_380210F0[16]; /* RecompArch: filled from the player's key file ("psp_prx_key_380210F0", 16 bytes) */
static u8 key_380280F0[16]; /* RecompArch: filled from the player's key file ("psp_prx_key_380280F0", 16 bytes) */
static u8 key_380283F0[16]; /* RecompArch: filled from the player's key file ("psp_prx_key_380283F0", 16 bytes) */
static u8 key_407810F0[16]; /* RecompArch: filled from the player's key file ("psp_prx_key_407810F0", 16 bytes) */
static u8 drmkeys_6XX_1[16]; /* RecompArch: filled from the player's key file ("psp_prx_drmkeys_6XX_1", 16 bytes) */
static u8 drmkeys_6XX_2[16]; /* RecompArch: filled from the player's key file ("psp_prx_drmkeys_6XX_2", 16 bytes) */
static u8 pauth_98b83b5d_1[16]; /* RecompArch: filled from the player's key file ("psp_prx_pauth_98b83b5d_1", 16 bytes) */
static u8 pauth_98b83b5d_xor[16]; /* RecompArch: filled from the player's key file ("psp_prx_pauth_98b83b5d_xor", 16 bytes) */
static u8 pauth_f7aa47f6_1[16]; /* RecompArch: filled from the player's key file ("psp_prx_pauth_f7aa47f6_1", 16 bytes) */
static u8 pauth_f7aa47f6_2[16]; /* RecompArch: filled from the player's key file ("psp_prx_pauth_f7aa47f6_2", 16 bytes) */
static u8 pauth_f7aa47f6_xor[16]; /* RecompArch: filled from the player's key file ("psp_prx_pauth_f7aa47f6_xor", 16 bytes) */

// PRXDecrypter 144-byte tag keys.
static u32 g_key0[36]; /* RecompArch: filled from the player's key file ("psp_prx_g_key0", 144 bytes) */






static u32 g_key2[36]; /* RecompArch: filled from the player's key file ("psp_prx_g_key2", 144 bytes) */






static u32 g_key3[36]; /* RecompArch: filled from the player's key file ("psp_prx_g_key3", 144 bytes) */






static u32 g_key44[36]; /* RecompArch: filled from the player's key file ("psp_prx_g_key44", 144 bytes) */






static u32 g_key20[36]; /* RecompArch: filled from the player's key file ("psp_prx_g_key20", 144 bytes) */






static u32 g_key3A[36]; /* RecompArch: filled from the player's key file ("psp_prx_g_key3A", 144 bytes) */






static u32 g_keyEBOOT1xx[36]; /* RecompArch: filled from the player's key file ("psp_prx_g_keyEBOOT1xx", 144 bytes) */






static u32 g_keyEBOOT2xx[36]; /* RecompArch: filled from the player's key file ("psp_prx_g_keyEBOOT2xx", 144 bytes) */






static u32 g_demokeys_280[36]; /* RecompArch: filled from the player's key file ("psp_prx_g_demokeys_280", 144 bytes) */





		
static u32 g_keyUPDATER[36]; /* RecompArch: filled from the player's key file ("psp_prx_g_keyUPDATER", 144 bytes) */






static u32 g_keyMEIMG250[36]; /* RecompArch: filled from the player's key file ("psp_prx_g_keyMEIMG250", 144 bytes) */






static u32 g_keyMEIMG260[36]; /* RecompArch: filled from the player's key file ("psp_prx_g_keyMEIMG260", 144 bytes) */






static u32 g_keyDEMOS27X[36]; /* RecompArch: filled from the player's key file ("psp_prx_g_keyDEMOS27X", 144 bytes) */






static u32 g_keyUNK1[36]; /* RecompArch: filled from the player's key file ("psp_prx_g_keyUNK1", 144 bytes) */






static u32 g_key_GAMESHARE1xx[36]; /* RecompArch: filled from the player's key file ("psp_prx_g_key_GAMESHARE1xx", 144 bytes) */






static u32 g_key_GAMESHARE2xx[36]; /* RecompArch: filled from the player's key file ("psp_prx_g_key_GAMESHARE2xx", 144 bytes) */






static u32 g_key_INDEXDAT1xx[36]; /* RecompArch: filled from the player's key file ("psp_prx_g_key_INDEXDAT1xx", 144 bytes) */







struct TAG_INFO
{
	u32 tag; // 4 byte value at offset 0xD0 in the PRX file
	const u32 *key; // "step1_result" use for XOR step
	u8 code;
	u8 codeExtra;
};

static const TAG_INFO g_tagInfo[] =
{
	{ 0x00000000, g_key0, 0x42 },
	{ 0x02000000, g_key2, 0x45 },
	{ 0x03000000, g_key3, 0x46 },
	{ 0x4467415d, g_key44, 0x59, 0x59 },
	{ 0x207bbf2f, g_key20, 0x5A, 0x5A },
	{ 0x3ace4dce, g_key3A, 0x5B, 0x5B },
	{ 0x07000000, g_key_INDEXDAT1xx, 0x4A },
	{ 0x08000000, g_keyEBOOT1xx, 0x4B },
	{ 0xC0CB167C, g_keyEBOOT2xx, 0x5D, 0x5D },
	{ 0x7F24BDCD, g_demokeys_280, 0x60, 0x60 },
	{ 0x0B000000, g_keyUPDATER, 0x4E },
	{ 0x0C000000, g_keyDEMOS27X, 0x4F },
	{ 0x0F000000, g_keyMEIMG250, 0x52 },
	{ 0x862648D1, g_keyMEIMG260, 0x52, 0x52 },
	{ 0x207BBF2F, g_keyUNK1, 0x5A, 0x5A },
	{ 0x09000000, g_key_GAMESHARE1xx, 0x4C },
	{ 0xBB67C59F, g_key_GAMESHARE2xx, 0x5E, 0x5E }
};

static const TAG_INFO *GetTagInfo(u32 tagFind)
{
	for (u32 iTag = 0; iTag < sizeof(g_tagInfo)/sizeof(TAG_INFO); iTag++)
		if (g_tagInfo[iTag].tag == tagFind)
			return psp_key_need(g_tagInfo[iTag].key) ? &g_tagInfo[iTag] : NULL;
	return NULL; // not found
}

////////// Decryption 2 //////////

struct TAG_INFO2
{
	u32 tag; // 4 byte value at offset 0xD0 in the PRX file
	const u8 *key; // 16 bytes keys
	u8 code; // code for scramble
	u8 type;
	const u8 *seed;
};

static const TAG_INFO2 g_tagInfo2[] =
{
	{ 0x4C9494F0, keys660_k1, 0x43 },
	{ 0x4C9495F0, keys660_k2, 0x43 },
	{ 0x4C9490F0, keys660_k3, 0x43 },
	{ 0x4C9491F0, keys660_k8, 0x43 },
	{ 0x4C9493F0, keys660_k4, 0x43 },
	{ 0x4C9497F0, keys660_k5, 0x43 },
	{ 0x4C9492F0, keys660_k6, 0x43 },
	{ 0x4C9496F0, keys660_k7, 0x43 },
	{ 0x457B90F0, keys660_v1, 0x5B },
	{ 0x457B91F0, keys660_v7, 0x5B },
	{ 0x457B92F0, keys660_v6, 0x5B },
	{ 0x457B93F0, keys660_v3, 0x5B },
	{ 0x380290F0, keys660_v2, 0x5A },
	{ 0x380291F0, keys660_v8, 0x5A },
	{ 0x380292F0, keys660_v4, 0x5A },
	{ 0x380293F0, keys660_v5, 0x5A },
	{ 0x4C948CF0, keys639_k3, 0x43 },
	{ 0x4C948DF0, keys638_k4, 0x43 },
	{ 0x4C948BF0, keys636_k2, 0x43 },
	{ 0x4C948AF0, keys636_k1, 0x43 },
	{ 0x4C9487F0, keys630_k8, 0x43 },
	{ 0x457B83F0, keys630_k7, 0x5B },
	{ 0x4C9486F0, keys630_k6, 0x43 },
	{ 0x457B82F0, keys630_k5, 0x5B },
	{ 0x457B81F0, keys630_k4, 0x5B },
	{ 0x4C9485F0, keys630_k3, 0x43 },
	{ 0x457B80F0, keys630_k2, 0x5B },
	{ 0x4C9484F0, keys630_k1, 0x43 },
	{ 0x457B28F0, keys620_e, 0x5B },
	{ 0x457B0CF0, keys620_a, 0x5B },
	{ 0x380228F0, keys620_5v, 0x5A },
	{ 0x4C942AF0, keys620_5k, 0x43 },
	{ 0x4C9428F0, keys620_5, 0x43 },
	{ 0x4C941DF0, keys620_1, 0x43 },
	{ 0x4C941CF0, keys620_0, 0x43 },
	{ 0x4C9422F0, keys600_2, 0x43 },
	{ 0x4C941EF0, keys600_1, 0x43 },
	{ 0x4C9429F0, keys570_5k, 0x43 },
	{ 0x457B0BF0, keys505_a, 0x5B },
	{ 0x4C9419F0, keys505_1, 0x43 },
	{ 0x4C9418F0, keys505_0, 0x43 },
	{ 0x457B1EF0, keys500_c, 0x5B },
	{ 0x4C941FF0, keys500_2, 0x43 },
	{ 0x4C9417F0, keys500_1, 0x43 },
	{ 0x4C9416F0, keys500_0, 0x43 },
	{ 0x4C9414F0, keys390_0, 0x43 },
	{ 0x4C9415F0, keys390_1, 0x43 },
	{ 0x4C9412F0, keys370_0, 0x43 },
	{ 0x4C9413F0, keys370_1, 0x43 },
	{ 0x457B10F0, keys370_2, 0x5B },
	{ 0x4C940DF0, keys360_0, 0x43 },
	{ 0x4C9410F0, keys360_1, 0x43 },
	{ 0x4C940BF0, keys330_0, 0x43 },
	{ 0x457B0AF0, keys330_1, 0x5B },
	{ 0x38020AF0, keys330_2, 0x5A },
	{ 0x4C940AF0, keys330_3, 0x43 },
	{ 0x4C940CF0, keys330_4, 0x43 },
	{ 0xcfef09f0, keys310_0, 0x62 },
	{ 0x457b08f0, keys310_1, 0x5B },
	{ 0x380208F0, keys310_2, 0x5A },
	{ 0xcfef08f0, keys310_3, 0x62 },
	{ 0xCFEF07F0, keys303_0, 0x62 },
	{ 0xCFEF06F0, keys300_0, 0x62 },
	{ 0x457B06F0, keys300_1, 0x5B },
	{ 0x380206F0, keys300_2, 0x5A },
	{ 0xCFEF05F0, keys280_0, 0x62 },
	{ 0x457B05F0, keys280_1, 0x5B },
	{ 0x380205F0, keys280_2, 0x5A },
	{ 0x16D59E03, keys260_0, 0x62 },
	{ 0x76202403, keys260_1, 0x5B },
	{ 0x0F037303, keys260_2, 0x5A },
	{ 0x4C940FF0, key_2DA8, 0x43 },
	{ 0x4467415D, key_22E0, 0x59 },
	{ 0x00000000, key_21C0, 0x42 },
	{ 0x01000000, key_2250, 0x43 },
	{ 0x2E5E0AF0, key_2E5E0AF0, 0x48, 5, xor_2E5E0AF0 }, //[32]6.20
	{ 0x2E5E10F0, key_2E5E10F0, 0x48, 5, xor_2E5E10F0 }, //[32]5.00 PSP-2000 (Game PSN Update 2 LBP)
	{ 0x2E5E11F0, key_2E5E11F0, 0x48, 5, xor_2E5E11F0 }, //[32]6.00
	{ 0x2E5E12F0, key_2E5E12F0, 0x48, 5, xor_2E5E12F0 },
	{ 0x2E5E13F0, key_2E5E13F0, 0x48, 5, xor_2E5E13F0 },
	{ 0x2E5E80F0, key_2E5E80F0, 0x48, 5, xor_2E5E80F0 }, //[32]6.30
	{ 0x2E5E90F0, key_2E5E90F0, 0x48, 5, xor_2E5E90F0 },
	{ 0x2FD30BF0, key_2FD30BF0, 0x47 },
	{ 0xD91605F0, key_D91605F0, 0x5D, 2},
	{ 0xD91606F0, key_D91606F0, 0x5D, 2},
	{ 0xD91608F0, key_D91608F0, 0x5D, 2},
	{ 0xD91609F0, key_D91609F0, 0x5D, 2},
	{ 0xD9160AF0, key_D9160AF0, 0x5D, 2},
	{ 0xD9160BF0, key_D9160BF0, 0x5D, 2},
	{ 0xD91611F0, key_D91611F0, 0x5D, 2},
	{ 0xD91612F0, key_D91612F0, 0x5D, 2},
	{ 0xD91613F0, key_D91613F0, 0x5D, 2},
	{ 0xD91614F0, key_D91614F0, 0x5D, 2},
	{ 0xD91615F0, key_D91615F0, 0x5D, 2},
	{ 0xD91616F0, key_D91616F0, 0x5D, 2},
	{ 0xD91617F0, key_D91617F0, 0x5D, 2},
	{ 0xD91618F0, key_D91618F0, 0x5D, 2},
	{ 0xD91619F0, key_D91619F0, 0x5D, 2},
	{ 0xD9161AF0, key_D9161AF0, 0x5D, 2},
	{ 0xD91620F0, key_D91620F0, 0x5D, 2},
	{ 0xD91621F0, key_D91621F0, 0x5D, 2},
	{ 0xD91622F0, key_D91622F0, 0x5D, 2},
	{ 0xD91623F0, key_D91623F0, 0x5D, 2},
	{ 0xD91624F0, key_D91624F0, 0x5D, 2},
	{ 0xD91628F0, key_D91628F0, 0x5D, 2},
	{ 0xD91680F0, key_D91680F0, 0x5D, 6},
	{ 0xD91681F0, key_D91681F0, 0x5D, 6},
	{ 0xD82310F0, keys02G_E, 0x51 },
	{ 0xD8231EF0, keys03G_E, 0x51 },
	{ 0xD82328F0, keys05G_E, 0x51 },
	{ 0x279D08F0, oneseg_310, 0x61 },
	{ 0x279D06F0, oneseg_300, 0x61 },
	{ 0x279D05F0, oneseg_280, 0x61 },
	{ 0xD66DF703, oneseg_260_271, 0x61 },
	{ 0x279D10F0, oneseg_slim, 0x61 },
	{ 0x3C2A08F0, ms_app_main, 0x67 },
	{ 0xADF305F0, demokeys_280, 0x60 },
	{ 0xADF306F0, demokeys_3XX_1, 0x60 },
	{ 0xADF308F0, demokeys_3XX_2, 0x60 },
	{ 0x8004FD03, ebootbin_271_new, 0x5D, 2 },
	{ 0x0A35EA03, gameshare_260_271, 0x5E },
	{ 0x7B0505F0, gameshare_280, 0x5E },
	{ 0x7B0506F0, gameshare_300, 0x5E },
	{ 0x7B0508F0, gameshare_310, 0x5E },
	{ 0x380210F0, key_380210F0, 0x5A },
	{ 0x380280F0, key_380280F0, 0x5A },
	{ 0x380283F0, key_380283F0, 0x5A },
	{ 0x407810F0, key_407810F0, 0x6A },
	{ 0xE92410F0, drmkeys_6XX_1, 0x40 },
	{ 0x692810F0, drmkeys_6XX_2, 0x40 },
	{ 0x2FD313F0, pauth_98b83b5d_1, 0x47, 5, pauth_98b83b5d_xor },
	{ 0x2FD312F0, pauth_f7aa47f6_1, 0x47, 5, pauth_f7aa47f6_xor },
	{ 0x2FD311F0, pauth_f7aa47f6_2, 0x47, 5, pauth_f7aa47f6_xor },
};

static const TAG_INFO2 *GetTagInfo2(u32 tagFind)
{
	for (u32 iTag = 0; iTag < sizeof(g_tagInfo2) / sizeof(TAG_INFO2); iTag++)
	{
		if (g_tagInfo2[iTag].tag == tagFind)
		{
			return (psp_key_need(g_tagInfo2[iTag].key) & (g_tagInfo2[iTag].seed == NULL || psp_key_need(g_tagInfo2[iTag].seed))) ? &g_tagInfo2[iTag] : NULL;
		}
	}

	return NULL; // not found
}

static std::array<u8, 0x90> expandSeed(const u8 *seed, int key, const u8 *bonusSeed = nullptr)
{
	std::array<u8, 0x90> expandedSeed;

	// perform some AES-CTR like encryption of seed
	for (auto i = 0u; i < expandedSeed.size(); i += 0x10)
{
		memcpy(expandedSeed.data()+i, seed, 0x10);
		expandedSeed[i] = i/0x10;
	}

	kirk7(expandedSeed.data(), expandedSeed.data(), expandedSeed.size(), key);

	if (bonusSeed)
	{
		for (auto i = 0u; i < expandedSeed.size(); ++i)
		{
			expandedSeed[i] ^= bonusSeed[i % 0x10];
		}
	}

	return expandedSeed;
}

template<typename It>
static void decryptKirkHeader(u8 *outbuf, const u8 *inbuf, It xorbuf, int key)
{
	for (auto i = 0; i < 0x40; ++i)
	{
		outbuf[i] = inbuf[i] ^ *xorbuf++;
	}

	kirk7(outbuf, outbuf, 0x40, key);

	for (auto i = 0; i < 0x40; ++i)
	{
		outbuf[i] = outbuf[i] ^ *xorbuf++;
	}
}

template <typename T>
static void decryptKirkHeaderType0(u8 *outbuf, const u8 *inbuf, T xorbuf, int key)
{
	for (auto i = 0; i < 0x70; ++i)
	{
		outbuf[i] = inbuf[i] ^ xorbuf[i+0x14];
	}

	kirk7(outbuf, outbuf, 0x70, key);

	for (auto i = 0; i < 0x70; ++i)
	{
		outbuf[i] = outbuf[i] ^ xorbuf[i+0x20];
	}
}

struct PRXType0
{
	explicit PRXType0(const u8 *prx)
	{
		memcpy(tag, prx+0xD0, sizeof(tag));
		memcpy(sha1, prx+0xD4, sizeof(sha1));
		memcpy(unused, prx+0xE8, sizeof(unused));
		memcpy(kirkBlock, prx+0x110, 0x40); // key data
		memcpy(kirkBlock+0x40, prx+0x80, sizeof(kirkBlock)-0x40);
		memcpy(prxHeader, prx, sizeof(prxHeader));
	}

	u8 tag[4];
	u8 sha1[0x14];
	u8 unused[0x28];
	u8 kirkBlock[0x90];
	u8 prxHeader[0x80];
};

static_assert(sizeof(PRXType0) == 0x150, "inconsistent size of PRX Type 0");

struct PRXType1
{
	explicit PRXType1(const u8 *prx)
	{
		memcpy(tag, prx+0xD0, sizeof(tag));
		memcpy(sha1, prx+0xD4, sizeof(sha1));
		memcpy(unused, prx+0xE8, sizeof(unused));
		memcpy(kirkBlock, prx+0x110, 0x40); // key data
		memcpy(kirkBlock+0x40, prx+0x80, sizeof(kirkBlock)-0x40);
		memcpy(prxHeader, prx, sizeof(prxHeader));
	}

	void decrypt(int key)
	{
		kirk7(sha1+0xC, sha1+0xC, 0xA0, key);
	}

	u8 tag[4];
	u8 sha1[0x14];
	u8 unused[0x28];
	u8 kirkBlock[0x90];
	u8 prxHeader[0x80];
};

static_assert(sizeof(PRXType1) == 0x150, "inconsistent size of PRX Type 1");

struct PRXType2
{
	explicit PRXType2(const u8 *prx)
	{
		memcpy(tag, prx+0xD0, sizeof(tag));
		memset(empty, 0, sizeof(empty));
		memcpy(id, prx+0x140, sizeof(id));
		memcpy(sha1, prx+0x12C, sizeof(sha1));
		// kirk header is split between 0x80->0xB0 and 0xC0->0xD0
		memcpy(kirkHeader, prx+0x80, sizeof(kirkHeader)-0x10);
		memcpy(kirkHeader+0x30, prx+0xC0, 0x10);
		memcpy(kirkMetadata, prx+0xB0, sizeof(kirkMetadata));
		memcpy(prxHeader, prx, sizeof(prxHeader));
	}

	void decrypt(int key)
	{
		kirk7(id, id, 0x60, key);
	}

	u8 tag[4];
	u8 empty[0x58];
	u8 id[0x10];
	u8 sha1[0x14];
	u8 kirkHeader[0x40];
	u8 kirkMetadata[0x10];
	u8 prxHeader[0x80];
};
static_assert(sizeof(PRXType2) == 0x150, "inconsistent size of PRX Type 2");

struct PRXType5
{
	explicit PRXType5(const u8 *prx)
	{
		memcpy(tag, prx+0xD0, sizeof(tag));
		memset(empty, 0, sizeof(empty));
		memcpy(id, prx+0x140, sizeof(id));
		memcpy(sha1, prx+0x12C, sizeof(sha1));
		// kirk header is split between 0x80->0xB0 and 0xC0->0xD0
		memcpy(kirkHeader, prx+0x80, sizeof(kirkHeader)-0x10);
		memcpy(kirkHeader+0x30, prx+0xC0, 0x10);
		memcpy(kirkMetadata, prx+0xB0, sizeof(kirkMetadata));
		memcpy(prxHeader, prx, sizeof(prxHeader));
	}

	void decrypt(int key, const u8 *xor1, const u8 *xor2)
	{
		// first step is to decrypt kirk header + SHA1
		u8 data[0x50];
		memcpy(data, kirkHeader, sizeof(kirkHeader));
		memcpy(data+sizeof(kirkHeader), sha1, 0x10);

		for (auto i = 0; i < 0x50; ++i)
		{
			if (xor1)
			{
				data[i] ^= xor1[i % 0x10];
			}

			if (xor2)
			{
				data[i] ^= xor2[i % 0x10];
			}
		}

		kirk7(data, data, 0x50, key);

		// copy the result back
		memcpy(kirkHeader, data, sizeof(kirkHeader));
		memcpy(sha1, data+sizeof(kirkHeader), 0x10);

		// second step is a XOR then decrypt id through to kirk header
		if (xor1)
		{
			u8 *p = id;
			for (auto i = 0; i < 0x60; ++i)
			{
				p[i] ^= xor1[i % 0x10];
			}
		}

		kirk7(id, id, 0x60, key);
	}

	u8 tag[4];
	u8 empty[0x58];
	u8 id[0x10];
	u8 sha1[0x14];
	u8 kirkHeader[0x40];
	u8 kirkMetadata[0x10];
	u8 prxHeader[0x80];
};
static_assert(sizeof(PRXType5) == 0x150, "inconsistent size of PRX Type 5");

struct PRXType6
{
	explicit PRXType6(const u8 *prx)
	{
		memcpy(tag, prx+0xD0, sizeof(tag));
		memset(empty, 0, sizeof(empty));
		memcpy(ecdsaSignatureTail, prx+0x10C, sizeof(ecdsaSignatureTail));
		memcpy(id, prx+0x140, sizeof(id));
		memcpy(sha1, prx+0x12C, sizeof(sha1));
		// kirk header is split between 0x80->0xB0 and 0xC0->0xD0
		memcpy(kirkHeader, prx+0x80, sizeof(kirkHeader)-0x10);
		memcpy(kirkHeader+0x30, prx+0xC0, 0x10);
		memcpy(kirkMetadata, prx+0xB0, sizeof(kirkMetadata));
		memcpy(prxHeader, prx, sizeof(prxHeader));
	}
	
	void decrypt(int key)
	{
		kirk7(id, id, 0x60, key);
	}

	u8 tag[4];
	u8 empty[0x38];
	u8 ecdsaSignatureTail[0x20];
	u8 id[0x10];
	u8 sha1[0x14];
	u8 kirkHeader[0x40];
	u8 kirkMetadata[0x10];
	u8 prxHeader[0x80];
};
static_assert(sizeof(PRXType6) == 0x150, "inconsistent size of PRX Type 6");

static int pspDecryptType0(KirkState *kirk, const u8 *inbuf, u8 *outbuf, u32 size, u32 outsize)
{
	INFO_LOG(Log::Loader, "Decrypting tag %02X", (u32)*(u32_le *)&inbuf[0xD0]);
	const auto decryptSize = *(s32_le*)&inbuf[0xB0];
	const auto pti = GetTagInfo((u32)*(u32_le *)&inbuf[0xD0]);

	if (!pti)
	{
		return -1;
	}

	// no need to expand seed, and no need to decrypt
	// normally this would be a kirk7 op, but we have the seed pre-decrypted
	std::array<u8, 0x90> xorbuf;
	memcpy(xorbuf.data(), reinterpret_cast<const u8 *>(pti->key), xorbuf.size());

	// construct the header format for a type 0 prx
	PRXType0 type0(inbuf);

	SHA_CTX ctx;
	SHAInit(&ctx);
	SHAUpdate(&ctx, xorbuf.data(), 0x14);
	SHAUpdate(&ctx, type0.unused, sizeof(type0.unused));
	SHAUpdate(&ctx, type0.kirkBlock, sizeof(type0.kirkBlock));
	SHAUpdate(&ctx, type0.prxHeader, sizeof(type0.prxHeader));

	u8 sha1[0x14];
	SHAFinal(sha1, &ctx);

	if (memcmp(sha1, type0.sha1, sizeof(sha1)) != 0)
	{
		return -3;
	}

	constexpr auto offset = RECOMP_PSP_HEADER_SIZE-sizeof(KIRK_CMD1_HEADER)-sizeof(type0.prxHeader);
	KIRK_CMD1_HEADER *header = reinterpret_cast<KIRK_CMD1_HEADER *>(outbuf+offset);

	if (outbuf != inbuf)
	{
		memcpy(outbuf, inbuf, size);
	}
	
	memcpy(header, type0.kirkBlock, sizeof(KIRK_CMD1_HEADER));
	memcpy(reinterpret_cast<u8*>(header)+sizeof(KIRK_CMD1_HEADER), type0.prxHeader, sizeof(type0.prxHeader));
	decryptKirkHeaderType0(reinterpret_cast<u8*>(header), type0.kirkBlock, xorbuf, pti->code);

	if (kirk_sceUtilsBufferCopyWithRange(kirk, outbuf, (int)outsize, reinterpret_cast<u8*>(header), (int)(size - offset), KIRK_CMD_DECRYPT_PRIVATE) != 0)
	{
		return -4;
	}

	return decryptSize;
}

static int pspDecryptType1(KirkState *kirk, const u8 *inbuf, u8 *outbuf, u32 size, u32 outsize)
{
	INFO_LOG(Log::Loader, "Decrypting tag %02X", (u32)*(u32_le *)&inbuf[0xD0]);
	const auto decryptSize = *(s32_le*)&inbuf[0xB0];
	const auto pti = GetTagInfo((u32)*(u32_le *)&inbuf[0xD0]);

	if (!pti)
	{
		return -1;
	}

	// no need to expand seed, and no need to decrypt
	// normally this would be a kirk7 op, but we have the seed pre-decrypted
	std::array<u8, 0x90> xorbuf;
	memcpy(xorbuf.data(), reinterpret_cast<const u8 *>(pti->key), xorbuf.size());

	// construct the header format for a type 1 prx
	PRXType1 type1(inbuf);
	type1.decrypt(pti->code);

	SHA_CTX ctx;
	SHAInit(&ctx);
	SHAUpdate(&ctx, xorbuf.data(), 0x14);
	SHAUpdate(&ctx, type1.unused, sizeof(type1.unused));
	SHAUpdate(&ctx, type1.kirkBlock, sizeof(type1.kirkBlock));
	SHAUpdate(&ctx, type1.prxHeader, sizeof(type1.prxHeader));

	u8 sha1[0x14];
	SHAFinal(sha1, &ctx);

	if (memcmp(sha1, type1.sha1, sizeof(sha1)) != 0)
	{
		return -3;
	}

	constexpr auto offset = RECOMP_PSP_HEADER_SIZE-sizeof(KIRK_CMD1_HEADER)-sizeof(type1.prxHeader);
	KIRK_CMD1_HEADER *header = reinterpret_cast<KIRK_CMD1_HEADER *>(outbuf+offset);

	if (outbuf != inbuf)
	{
		memcpy(outbuf, inbuf, size);
	}

	memcpy(header, type1.kirkBlock, sizeof(KIRK_CMD1_HEADER));
	memcpy(reinterpret_cast<u8*>(header)+sizeof(KIRK_CMD1_HEADER), type1.prxHeader, sizeof(type1.prxHeader));
	decryptKirkHeaderType0(reinterpret_cast<u8*>(header), type1.kirkBlock, xorbuf, pti->code);

	if (kirk_sceUtilsBufferCopyWithRange(kirk, outbuf, (int)outsize, reinterpret_cast<u8*>(header), (int)(size - offset), KIRK_CMD_DECRYPT_PRIVATE) != 0)
	{
		return -4;
	}

	return decryptSize;
}

static int pspDecryptType2(KirkState *kirk, const u8 *inbuf, u8 *outbuf, u32 size, u32 outsize)
{
	INFO_LOG(Log::Loader, "Decrypting tag %02X", (u32)*(u32_le *)&inbuf[0xD0]);
	const auto decryptSize = *(s32_le*)&inbuf[0xB0];
	const auto pti = GetTagInfo2((u32)*(u32_le *)&inbuf[0xD0]);

	if (!pti)
	{
		return -1;
	}

	// check if range is non-zero
	if (std::any_of(inbuf+0xD4, inbuf+0xD4+0x58, [](u8 x) { return x != 0; }))
	{
		return -2;
	}

	// expand the seed into a xor buffer
	auto xorbuf = expandSeed(pti->key, pti->code);

	// construct the header format for a type 2 prx
	PRXType2 type2(inbuf);
	type2.decrypt(pti->code);

	SHA_CTX ctx;
	SHAInit(&ctx);
	SHAUpdate(&ctx, type2.tag, sizeof(type2.tag));
	SHAUpdate(&ctx, xorbuf.data(), 0x10);
	SHAUpdate(&ctx, type2.empty, sizeof(type2.empty));
	SHAUpdate(&ctx, type2.id, sizeof(type2.id));
	SHAUpdate(&ctx, type2.kirkHeader, sizeof(type2.kirkHeader));
	SHAUpdate(&ctx, type2.kirkMetadata, sizeof(type2.kirkMetadata));
	SHAUpdate(&ctx, type2.prxHeader, sizeof(type2.prxHeader));

	u8 sha1[0x14];
	SHAFinal(sha1, &ctx);

	if (memcmp(sha1, type2.sha1, sizeof(sha1)) != 0)
	{
		return -3;
	}

	constexpr auto offset = RECOMP_PSP_HEADER_SIZE-sizeof(KIRK_CMD1_HEADER)-sizeof(type2.prxHeader);
	KIRK_CMD1_HEADER *header = reinterpret_cast<KIRK_CMD1_HEADER *>(outbuf+offset);

	if (outbuf != inbuf)
	{
		memcpy(outbuf, inbuf, size);
	}
	
	memset(header, 0, sizeof(KIRK_CMD1_HEADER));
	memcpy(reinterpret_cast<u8*>(&header->data_size), type2.kirkMetadata, sizeof(type2.kirkMetadata));
	memcpy(reinterpret_cast<u8*>(header)+sizeof(KIRK_CMD1_HEADER), type2.prxHeader, sizeof(type2.prxHeader));
	decryptKirkHeader(reinterpret_cast<u8*>(header), type2.kirkHeader, xorbuf.cbegin()+0x10, pti->code);
	header->mode = 1;

	if (kirk_sceUtilsBufferCopyWithRange(kirk, outbuf, (int)outsize, reinterpret_cast<u8*>(header), (int)(size - offset), KIRK_CMD_DECRYPT_PRIVATE) != 0)
	{
		return -4;
	}

	return decryptSize;
}

static int pspDecryptType5(KirkState *kirk, const u8 *inbuf, u8 *outbuf, u32 size, u32 outsize, const u8 *seed)
	{
	INFO_LOG(Log::Loader, "Decrypting tag %02X", (u32)*(u32_le *)&inbuf[0xD0]);
	const auto decryptSize = *(s32_le*)&inbuf[0xB0];
	const auto pti = GetTagInfo2((u32)*(u32_le *)&inbuf[0xD0]);

	if (!pti)
	{
		return -1;
	}

	// check if range is non-zero
	if (std::any_of(inbuf+0xD4+1, inbuf+0xD4+0x58, [](u8 x) { return x != 0; }))
	{
		return -2;
	}

	// expand the seed into a xor buffer
	auto xorbuf = expandSeed(pti->key, pti->code, seed);

	// construct the header format for a type 2 prx
	PRXType5 type5(inbuf);
	type5.decrypt(pti->code, pti->seed, seed);

	SHA_CTX ctx;
	SHAInit(&ctx);
	SHAUpdate(&ctx, type5.tag, sizeof(type5.tag));
	SHAUpdate(&ctx, xorbuf.data(), 0x10);
	SHAUpdate(&ctx, type5.empty, sizeof(type5.empty));
	SHAUpdate(&ctx, type5.id, sizeof(type5.id));
	SHAUpdate(&ctx, type5.kirkHeader, sizeof(type5.kirkHeader));
	SHAUpdate(&ctx, type5.kirkMetadata, sizeof(type5.kirkMetadata));
	SHAUpdate(&ctx, type5.prxHeader, sizeof(type5.prxHeader));

	u8 sha1[0x14];
	SHAFinal(sha1, &ctx);

	if (memcmp(sha1, type5.sha1, sizeof(sha1)) != 0)
	{
		return -3;
	}

	constexpr auto offset = RECOMP_PSP_HEADER_SIZE-sizeof(KIRK_CMD1_HEADER)-sizeof(type5.prxHeader);
	KIRK_CMD1_HEADER *header = reinterpret_cast<KIRK_CMD1_HEADER *>(outbuf+offset);

	if (outbuf != inbuf)
	{
		memcpy(outbuf, inbuf, size);
	}

	memset(header, 0, sizeof(KIRK_CMD1_HEADER));
	memcpy(reinterpret_cast<u8*>(&header->data_size), type5.kirkMetadata, sizeof(type5.kirkMetadata));
	memcpy(reinterpret_cast<u8*>(header)+sizeof(KIRK_CMD1_HEADER), type5.prxHeader, sizeof(type5.prxHeader));
	decryptKirkHeader(reinterpret_cast<u8*>(header), type5.kirkHeader, xorbuf.cbegin()+0x10, pti->code);
	header->mode = 1;

	if (kirk_sceUtilsBufferCopyWithRange(kirk, outbuf, (int)outsize, reinterpret_cast<u8*>(header), (int)(size - offset), KIRK_CMD_DECRYPT_PRIVATE) != 0)
	{
		return -4;
	}

	return decryptSize;
	}

static int pspDecryptType6(KirkState *kirk, const u8 *inbuf, u8 *outbuf, u32 size, u32 outsize)
{
	INFO_LOG(Log::Loader, "Decrypting tag %02X", (u32)*(u32_le *)&inbuf[0xD0]);
	const auto decryptSize = *(s32_le*)&inbuf[0xB0];
	const auto pti = GetTagInfo2((u32)*(u32_le *)&inbuf[0xD0]);

	if (!pti)
	{
		return -1;
	}

	// check if range is non-zero
	if (std::any_of(inbuf+0xD4, inbuf+0xD4+0x38, [](u8 x) { return x != 0; }))
	{
		return -2;
	}

	// expand the seed into a xor buffer
	auto xorbuf = expandSeed(pti->key, pti->code);

	// construct the header format for a type 2 prx
	PRXType6 type6(inbuf);
	type6.decrypt(pti->code);

	SHA_CTX ctx;
	SHAInit(&ctx);
	SHAUpdate(&ctx, type6.tag, sizeof(type6.tag));
	SHAUpdate(&ctx, xorbuf.data(), 0x10);
	SHAUpdate(&ctx, type6.empty, sizeof(type6.empty));
	SHAUpdate(&ctx, type6.ecdsaSignatureTail, sizeof(type6.ecdsaSignatureTail));
	SHAUpdate(&ctx, type6.id, sizeof(type6.id));
	SHAUpdate(&ctx, type6.kirkHeader, sizeof(type6.kirkHeader));
	SHAUpdate(&ctx, type6.kirkMetadata, sizeof(type6.kirkMetadata));
	SHAUpdate(&ctx, type6.prxHeader, sizeof(type6.prxHeader));

	u8 sha1[0x14];
	SHAFinal(sha1, &ctx);

	if (memcmp(sha1, type6.sha1, sizeof(sha1)) != 0)
	{
		return -3;
}

	constexpr auto offset = RECOMP_PSP_HEADER_SIZE-sizeof(KIRK_CMD1_ECDSA_HEADER)-sizeof(type6.prxHeader);
	KIRK_CMD1_ECDSA_HEADER *header = reinterpret_cast<KIRK_CMD1_ECDSA_HEADER *>(outbuf+offset);

	if (outbuf != inbuf)
	{
		memcpy(outbuf, inbuf, size);
	}

	memset(header, 0, sizeof(KIRK_CMD1_ECDSA_HEADER));
	memcpy(outbuf+offset+0x40, type6.ecdsaSignatureTail, sizeof(type6.ecdsaSignatureTail));
	memcpy(reinterpret_cast<u8*>(&header->data_size), type6.kirkMetadata, sizeof(type6.kirkMetadata));
	memcpy(reinterpret_cast<u8*>(header)+sizeof(KIRK_CMD1_ECDSA_HEADER), type6.prxHeader, sizeof(type6.prxHeader));
	decryptKirkHeader(reinterpret_cast<u8*>(header), type6.kirkHeader, xorbuf.cbegin()+0x10, pti->code);
	header->mode = 1;
	header->ecdsa_hash = 1;

	if (kirk_sceUtilsBufferCopyWithRange(kirk, outbuf, (int)outsize, reinterpret_cast<u8*>(header), (int)(size - offset), KIRK_CMD_DECRYPT_PRIVATE) != 0)
	{
		return -4;
	}

	return decryptSize;
}

// RecompArch: clears key material (KIRK's state with the KIRK 1 key's AES schedule); volatile so it isn't dropped
static void prx_wipe(void *p, size_t n)
{
	volatile u8 *b = static_cast<volatile u8 *>(p);
	while (n--) *b++ = 0;
}

int pspDecryptPRX(const u8 *inbuf, u8 *outbuf, u32 size, u32 outsize, const u8 *seed)
{
	// RecompArch: the header must be there, the output must hold the whole file (it is copied there and worked on
	// in place), and the sizes must fit KIRK's int sizes. Each type function gives KIRK the FILE's bytes as its input
	// (size - offset, as PPSSPP does) and outsize only as the output bound: a signed (type 6) block's data signature
	// covers everything KIRK is given, so bytes past the file's end would make a real program's signature fail.
	if (size < RECOMP_PSP_HEADER_SIZE || outsize < size || outsize > 0x7fffffffu)
		return -5;

	KirkState kirk{};
	kirk_init(&kirk);

	// this would be significantly better if we had a log of the tags
	// and their appropriate prx types
	// since we don't know the PRX type we attempt a decrypt using all
	auto res = pspDecryptType0(&kirk, inbuf, outbuf, size, outsize);

	if (res < 0)
		res = pspDecryptType1(&kirk, inbuf, outbuf, size, outsize);

	if (res < 0)
		res = pspDecryptType2(&kirk, inbuf, outbuf, size, outsize);

	if (res < 0)
		res = pspDecryptType5(&kirk, inbuf, outbuf, size, outsize, seed);

	if (res < 0)
		res = pspDecryptType6(&kirk, inbuf, outbuf, size, outsize);

	// RecompArch: KIRK's state holds the KIRK 1 key's expanded AES schedule: wipe it before returning
	prx_wipe(&kirk, sizeof(kirk));
	return res;
}

// RecompArch: the names of the player's key-file values this file uses, and their buffers (no values)
#define PSP_KEY_SLOT(n, b, s) { n, (void*)(b), s, 0 },
static PspKeySlot psp_prx_slot_table[] = {
#include "PrxDecrypter.cpp.slots.inc"
};
#undef PSP_KEY_SLOT
extern "C" PspKeySlot* psp_prx_slots(size_t* count) { *count = sizeof(psp_prx_slot_table) / sizeof(psp_prx_slot_table[0]); return psp_prx_slot_table; }
// For the tests: the tag of an entry of the tables (tags are the open ids at 0xD0 of every encrypted file), 0 past the end
u32 psp_prx_test_tag(int table, int i) { if (table == 1) return i < (int)(sizeof(g_tagInfo)/sizeof(g_tagInfo[0])) ? g_tagInfo[i].tag : 0;
  return i < (int)(sizeof(g_tagInfo2)/sizeof(g_tagInfo2[0])) ? g_tagInfo2[i].tag : 0; }
// For the tests: the buffer of that entry's own key-file value (the slot table maps it to its name), nullptr past the end
const void* psp_prx_test_tag_key(int table, int i) { if (table == 1) return i < (int)(sizeof(g_tagInfo)/sizeof(g_tagInfo[0])) ? (const void*)g_tagInfo[i].key : nullptr;
  return i < (int)(sizeof(g_tagInfo2)/sizeof(g_tagInfo2[0])) ? (const void*)g_tagInfo2[i].key : nullptr; }
// For the tests: that entry's KIRK key-row number (code), -1 past the end
int psp_prx_test_tag_code(int table, int i) { if (table == 1) return i < (int)(sizeof(g_tagInfo)/sizeof(g_tagInfo[0])) ? g_tagInfo[i].code : -1;
  return i < (int)(sizeof(g_tagInfo2)/sizeof(g_tagInfo2[0])) ? g_tagInfo2[i].code : -1; }
#endif // RECOMP_PLAYER_KEYS

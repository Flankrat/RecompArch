#include "psp_key_switch.h"
#if RECOMP_PLAYER_KEYS
/* Modified for RecompArch (Dec 2026): every built-in key table was removed by a script and replaced by an empty buffer
   filled from the player's own key file (names in kirk_engine.c.slots.inc); checks for missing values added; see CREDITS.md. */
/*
  Draan proudly presents:
  
  With huge help from community:
  coyotebean, Davee, hitchhikr, kgsws, liquidzigong, Mathieulh, Proxima, SilverSpring
  
  ******************** KIRK-ENGINE ********************
  An Open-Source implementation of KIRK (PSP crypto engine) algorithms and keys.
  Includes also additional routines for hash forging.
  
  ********************
  
  This program is free software: you can redistribute it and/or modify
  it under the terms of the GNU General Public License as published by
  the Free Software Foundation, either version 3 of the License, or
  (at your option) any later version.

  This program is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
  GNU General Public License for more details.

  You should have received a copy of the GNU General Public License
  along with this program.  If not, see <http://www.gnu.org/licenses/>.
*/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "kirk_engine.h"
#include "psp_key_slots.h"
#include "AES.h"
#include "SHA1.h"

/* ------------------------- KEY VAULT ------------------------- */
static u8 keyvault[128][16]; /* RecompArch: filled from the player's key file, rows psp_kirk_vault_00..7f */


































































































































static u8 kirk1_key[16]; /* RecompArch: filled from the player's key file ("psp_kirk_kirk1_key", 16 bytes) */

/* ECC Curves for Kirk 1 and Kirk 0x11 */
// Common Curve paramters p and a
static u8 ec_p[20]; /* RecompArch: filled from the player's key file ("psp_kirk_ec_p", 20 bytes) */
static u8 ec_a[20]; /* RecompArch: filled from the player's key file ("psp_kirk_ec_a", 20 bytes) */ // mon

// Kirk 0xC,0xD,0x10,0x11,(likely 0x12)- Unique curve parameters for b, N, and base point G for Kirk 0xC,0xD,0x10,0x11,(likely 0x12) service
// Since public key is variable, it is not specified here

// KIRK 1 - Unique curve parameters for b, N, and base point G
// Since public key is hard coded, it is also included

static u8 ec_b1[20]; /* RecompArch: filled from the player's key file ("psp_kirk_ec_b1", 20 bytes) */
static u8 ec_N1[21]; /* RecompArch: filled from the player's key file ("psp_kirk_ec_N1", 21 bytes) */
static u8 Gx1[20]; /* RecompArch: filled from the player's key file ("psp_kirk_Gx1", 20 bytes) */
static u8 Gy1[20]; /* RecompArch: filled from the player's key file ("psp_kirk_Gy1", 20 bytes) */

static u8 Px1[20]; /* RecompArch: filled from the player's key file ("psp_kirk_Px1", 20 bytes) */
static u8 Py1[20]; /* RecompArch: filled from the player's key file ("psp_kirk_Py1", 20 bytes) */

/* ------------------------- KEY VAULT END ------------------------- */

  // Some randomly selected data for a "key" to add to each randomization
static u8 random_data[16]; /* RecompArch: filled from the player's key file ("psp_kirk_random_data", 16 bytes) */
// Another randomly selected data for a "key" to add to each randomization
static u8 random_key[16]; /* RecompArch: filled from the player's key file ("psp_kirk_random_key", 16 bytes) */

/* ------------------------- INTERNAL STUFF ------------------------- */
typedef struct blah {
  u8 fuseid[8]; //0
  u8 mesh[0x40];  //0x8
} kirk16_data; //0x48
 
typedef struct header_keys {
  u8 AES[16];
  u8 CMAC[16];
} header_keys;  //small struct for temporary keeping AES & CMAC key from CMD1 header

/* ------------------------- INTERNAL STUFF END ------------------------- */


/* ------------------------- IMPLEMENTATION ------------------------- */

int kirk_CMD0(KirkState *kirk, u8* outbuff, const u8* inbuff, int size, int generate_trash)
{
  KIRK_CMD1_HEADER* header = (KIRK_CMD1_HEADER*)outbuff;
  header_keys *keys = (header_keys *)outbuff; //0-15 AES key, 16-31 CMAC key
  int chk_size;
  AES_ctx k1;
  AES_ctx cmac_key;
  u8 cmac_header_hash[16];
  u8 cmac_data_hash[16];
    
  if(kirk->is_kirk_initialized == 0) return KIRK_NOT_INITIALIZED;

  memcpy(outbuff, inbuff, size);
   
  if(header->mode != KIRK_MODE_CMD1) return KIRK_INVALID_MODE;
  
  //FILL PREDATA WITH RANDOM DATA
  if(generate_trash) kirk_CMD14(kirk, outbuff+sizeof(KIRK_CMD1_HEADER), header->data_offset);
  
  //Make sure data is 16 aligned
  chk_size = header->data_size;
  if(chk_size % 16) chk_size += 16 - (chk_size % 16);
  
  //ENCRYPT DATA
  AES_set_key(&k1, keys->AES, 128);
  AES_cbc_encrypt(&k1, inbuff+sizeof(KIRK_CMD1_HEADER)+header->data_offset, (u8*)outbuff+sizeof(KIRK_CMD1_HEADER)+header->data_offset, chk_size);
  
  //CMAC HASHES
  AES_set_key(&cmac_key, keys->CMAC, 128);
  AES_CMAC(&cmac_key, outbuff+0x60, 0x30, cmac_header_hash);
  AES_CMAC(&cmac_key, outbuff+0x60, 0x30 + chk_size + header->data_offset, cmac_data_hash);
  
  memcpy(header->CMAC_header_hash, cmac_header_hash, 16);
  memcpy(header->CMAC_data_hash, cmac_data_hash, 16);
  
  //ENCRYPT KEYS
  AES_cbc_encrypt(&kirk->aes_kirk1, inbuff, outbuff, 16*2);
  return KIRK_OPERATION_SUCCESS;
}

/* RecompArch: a KIRK 1 block's data size and data offset come from the file. Refuse a block whose header (0x90),
   data offset and data (rounded up to 16 bytes, as the CMAC and the decryption read it) don't fit in the buffer, so a
   cut-short or damaged file can't make them read past its end. 64-bit sums: both fields are 32-bit and could overflow. */
static int kirk_cmd1_fits(const KIRK_CMD1_HEADER* header, int size)
{
  unsigned long long need;
  if(size < 0x90 || header->data_size == 0) return 0;
  need = 0x90ull + header->data_offset + (((unsigned long long)header->data_size + 15) & ~15ull);
  return need <= (unsigned long long)size;
}

/* RecompArch: clear key material (decrypted keys, AES key schedules) before a function returns; volatile so the
   compiler can't drop the stores as dead. */
static void kirk_wipe(void* p, size_t n)
{
  volatile u8* b = (volatile u8*)p;
  while(n--) *b++ = 0;
}

// This one writes to inbuff.
int kirk_CMD1(KirkState *kirk, u8* outbuff, u8* inbuff, int size)
{
  const KIRK_CMD1_HEADER* header = (const KIRK_CMD1_HEADER*)inbuff;
  header_keys keys; //0-15 AES key, 16-31 CMAC key
  AES_ctx k1;
  int ret = KIRK_OPERATION_SUCCESS;
	
	if(size < 0x90) return KIRK_INVALID_SIZE;
  if(kirk->is_kirk_initialized == 0) return KIRK_NOT_INITIALIZED;
  if(header->mode != KIRK_MODE_CMD1) return KIRK_INVALID_MODE;
  if(header->data_size == 0) return KIRK_DATA_SIZE_ZERO;   /* RecompArch: nothing to decrypt */
  if(!kirk_cmd1_fits(header, size)) return KIRK_INVALID_SIZE;   /* RecompArch: see kirk_cmd1_fits */
  
  if(!psp_key_need(kirk1_key)) return KIRK_NOT_INITIALIZED;
  AES_cbc_decrypt(&kirk->aes_kirk1, inbuff, (u8*)&keys, 16*2); //decrypt AES & CMAC key to temp buffer
  
  if(header->ecdsa_hash == 1)
  {
  	SHA_CTX sha;
  	KIRK_CMD1_ECDSA_HEADER* eheader = (KIRK_CMD1_ECDSA_HEADER*) inbuff;
  	u8 kirk1_pub[40];
  	u8 header_hash[20];
	u8 data_hash[20];
  	if(!(psp_key_need(ec_p) & psp_key_need(ec_a) & psp_key_need(ec_b1) & psp_key_need(ec_N1) & psp_key_need(Gx1) & psp_key_need(Gy1) & psp_key_need(Px1) & psp_key_need(Py1))) { ret = KIRK_HEADER_HASH_INVALID; goto done; }
  	ecdsa_set_curve(ec_p,ec_a,ec_b1,ec_N1,Gx1,Gy1);
  	memcpy(kirk1_pub,Px1,20);
  	memcpy(kirk1_pub+20,Py1,20);
  	ecdsa_set_pub(kirk1_pub);
		//Hash the Header
		SHAInit(&sha);
		SHAUpdate(&sha, (u8*)eheader+0x60, 0x30);
		SHAFinal(header_hash, &sha);		
		
	  if(!ecdsa_verify(header_hash,eheader->header_sig_r,eheader->header_sig_s)) {
	    ret = KIRK_HEADER_HASH_INVALID; goto done;
	  }
	  SHAInit(&sha);
		SHAUpdate(&sha, (u8*)eheader+0x60, size-0x60);
		SHAFinal(data_hash, &sha);  
		
	  if(!ecdsa_verify(data_hash,eheader->data_sig_r,eheader->data_sig_s)) {
	    ret = KIRK_DATA_HASH_INVALID; goto done;
	  }

  } else  {
    ret = kirk_CMD10(kirk, inbuff, size);
    if(ret != KIRK_OPERATION_SUCCESS) goto done;
  }
  
  AES_set_key(&k1, keys.AES, 128);
  AES_cbc_decrypt(&k1, inbuff+sizeof(KIRK_CMD1_HEADER)+header->data_offset, outbuff, header->data_size);  
  
done:
  /* RecompArch: this block's own decrypted keys and AES key schedule don't stay on the stack */
  kirk_wipe(&keys, sizeof(keys));
  kirk_wipe(&k1, sizeof(k1));
  return ret;
}

int kirk_CMD4(KirkState *kirk, u8* outbuff, const u8* inbuff, int size)
{
  const KIRK_AES128CBC_HEADER *header = (const KIRK_AES128CBC_HEADER*)inbuff;
  const u8* key;
  AES_ctx aesKey;
  
  if(kirk->is_kirk_initialized == 0) return KIRK_NOT_INITIALIZED;
  if(header->mode != KIRK_MODE_ENCRYPT_CBC) return KIRK_INVALID_MODE;
  if(header->data_size == 0) return KIRK_DATA_SIZE_ZERO;
  
  key = kirk_4_7_get_key(header->keyseed);
  if(key == (u8*)KIRK_INVALID_SIZE) return KIRK_INVALID_SIZE;
  
  //Set the key
  AES_set_key(&aesKey, key, 128);
  AES_cbc_encrypt(&aesKey, inbuff+sizeof(KIRK_AES128CBC_HEADER), outbuff+sizeof(KIRK_AES128CBC_HEADER), header->data_size);
  kirk_wipe(&aesKey, sizeof(aesKey));   /* RecompArch: no key schedule left on the stack */
  
  return KIRK_OPERATION_SUCCESS;
}

void kirk4(u8* outbuff, const u8* inbuff, size_t size, int keyId)
{
  AES_ctx aesKey;
  const u8* key = kirk_4_7_get_key(keyId);
  if(key == (const u8*)KIRK_INVALID_SIZE) { memset(outbuff, 0, size); return; }
  AES_set_key(&aesKey, key, 128);
  AES_cbc_encrypt(&aesKey, inbuff, outbuff, (int)size);
  kirk_wipe(&aesKey, sizeof(aesKey));   /* RecompArch: no key schedule left on the stack */
}

int kirk_CMD7(KirkState *kirk, u8* outbuff, const u8* inbuff, int size)
{
  KIRK_AES128CBC_HEADER *header = (KIRK_AES128CBC_HEADER*)inbuff;
  const u8* key;
  AES_ctx aesKey;
  
  if(kirk->is_kirk_initialized == 0) return KIRK_NOT_INITIALIZED;
  if(header->mode != KIRK_MODE_DECRYPT_CBC) return KIRK_INVALID_MODE;
  if(header->data_size == 0) return KIRK_DATA_SIZE_ZERO;
  
  key = kirk_4_7_get_key(header->keyseed);
  if(key == (u8*)KIRK_INVALID_SIZE) return KIRK_INVALID_SIZE;
  
  //Set the key
  AES_set_key(&aesKey, key, 128);
  AES_cbc_decrypt(&aesKey, inbuff+sizeof(KIRK_AES128CBC_HEADER), outbuff, header->data_size);
  kirk_wipe(&aesKey, sizeof(aesKey));   /* RecompArch: no key schedule left on the stack */
  
  return KIRK_OPERATION_SUCCESS;
}

void kirk7(u8* outbuff, const u8* inbuff, size_t size, int keyId)
{
  AES_ctx aesKey;
  const u8* key = kirk_4_7_get_key(keyId);
  if(key == (const u8*)KIRK_INVALID_SIZE) { memset(outbuff, 0, size); return; }
  AES_set_key(&aesKey, key, 128);
  AES_cbc_decrypt(&aesKey, inbuff, outbuff, (int)size);
  kirk_wipe(&aesKey, sizeof(aesKey));   /* RecompArch: no key schedule left on the stack */
}

// This one works in-place.
int kirk_CMD10(KirkState *kirk, u8* inbuff, int insize)
{
  KIRK_CMD1_HEADER* header = (KIRK_CMD1_HEADER*)inbuff;
  header_keys keys; //0-15 AES key, 16-31 CMAC key
  u8 cmac_header_hash[16];
  u8 cmac_data_hash[16];
  AES_ctx cmac_key;
  int chk_size;
  
  if(kirk->is_kirk_initialized == 0) return KIRK_NOT_INITIALIZED;
  if(insize < 0x90) return KIRK_INVALID_SIZE;   /* RecompArch: the header itself must be in the buffer */
  if(!(header->mode == KIRK_MODE_CMD1 || header->mode == KIRK_MODE_CMD2 || header->mode == KIRK_MODE_CMD3)) return KIRK_INVALID_MODE;
  if(header->data_size == 0) return KIRK_DATA_SIZE_ZERO;
  
  if(header->mode == KIRK_MODE_CMD1)
  {
    int ret = KIRK_OPERATION_SUCCESS;
    if(!kirk_cmd1_fits(header, insize)) return KIRK_INVALID_SIZE;   /* RecompArch: callable alone, so checked here too */
    AES_cbc_decrypt(&kirk->aes_kirk1, inbuff, (u8*)&keys, 32); //decrypt AES & CMAC key to temp buffer
    AES_set_key(&cmac_key, keys.CMAC, 128);
    AES_CMAC(&cmac_key, inbuff+0x60, 0x30, cmac_header_hash);
  
    //Make sure data is 16 aligned
    chk_size = header->data_size;
    if(chk_size % 16) chk_size += 16 - (chk_size % 16);
    AES_CMAC(&cmac_key, inbuff+0x60, 0x30 + chk_size + header->data_offset, cmac_data_hash);
  
    if(memcmp(cmac_header_hash, header->CMAC_header_hash, 16) != 0) ret = KIRK_HEADER_HASH_INVALID;
    else if(memcmp(cmac_data_hash, header->CMAC_data_hash, 16) != 0) ret = KIRK_DATA_HASH_INVALID;
    /* RecompArch: the decrypted keys and the CMAC key schedule don't stay on the stack */
    kirk_wipe(&keys, sizeof(keys));
    kirk_wipe(&cmac_key, sizeof(cmac_key));
    return ret;
  }
  return KIRK_SIG_CHECK_INVALID; //Checks for cmd 2 & 3 not included right now
}

int kirk_CMD11(KirkState *kirk, u8* outbuff, const u8* inbuff, int size)
{
  KIRK_SHA1_HEADER *header = (KIRK_SHA1_HEADER *)inbuff;
  SHA_CTX sha;
  if(kirk->is_kirk_initialized == 0) return KIRK_NOT_INITIALIZED;
  if(header->data_size == 0 || size == 0) return KIRK_DATA_SIZE_ZERO;
  
	SHAInit(&sha);
	SHAUpdate(&sha, inbuff+sizeof(KIRK_SHA1_HEADER), header->data_size);
	SHAFinal(outbuff, &sha);
  return KIRK_OPERATION_SUCCESS;
}

/* RecompArch: KIRK commands 12 and 13 (second curve) were cut out here: not on the program-decryption path (only KIRK 1 and 7 are). */

int kirk_CMD14(KirkState *kirk, u8 *outbuff, int outsize) {
  u8 temp[0x104];
  // This was added to mollify valgrind.
  memset(temp, 0xAA, sizeof(temp));

  KIRK_SHA1_HEADER *header = (KIRK_SHA1_HEADER *) temp;
  
  u32 curtime;
  //if(outsize != 0x14) return KIRK_INVALID_SIZE; // Need real error code
  if(outsize <=0) return KIRK_OPERATION_SUCCESS;
    
  memcpy(temp+4, kirk->PRNG_DATA,0x14);
  // This uses the standard C time function for portability.
  curtime = (u32)time(0);
  temp[0x18] = curtime &0xFF;
  temp[0x19] = (curtime>>8) &0xFF;
  temp[0x1A] = (curtime>>16) &0xFF;
  temp[0x1B] = (curtime>>24) &0xFF;
  memcpy(&temp[0x1C], random_data, 0x10);
  
  // WARNING: These next two lines of comments are no longer accurate since I added the memset above.
  // This leaves the remainder of the 0x100 bytes in temp to whatever remains on the stack 
  // in an uninitialized state. This should add unpredicableness to the results as well
  header->data_size=0x100;
  kirk_CMD11(kirk, kirk->PRNG_DATA, temp, 0x104);
  while(outsize)
  {
    int blockrem= outsize %0x14;
    int block = outsize /0x14;
    
    if(block)
    {
      memcpy(outbuff, kirk->PRNG_DATA, 0x14);
      outbuff+=0x14;
      outsize -= 0x14;
      kirk_CMD14(kirk, outbuff, outsize);
    } else {
      if(blockrem)
      {
        memcpy(outbuff, kirk->PRNG_DATA, blockrem);
        outsize -= blockrem;
      }
    }
    
  }
  return KIRK_OPERATION_SUCCESS;
}

/* RecompArch: KIRK commands 16 and 17 (kirk16 key, second curve) were cut out here: not on the program-decryption path (only KIRK 1 and 7 are). */

int kirk_init(KirkState *kirk)
{
  return kirk_init2(kirk, (u8*)"Lazy Dev should have initialized!",33,0xBABEF00D, 0xDEADBEEF );
}

int kirk_init2(KirkState *kirk, u8 * rnd_seed, u32 seed_size, u32 fuseid_90, u32 fuseid_94) {
  u8 temp[0x104];
  memset(temp, 0xAA, sizeof(temp));
  
  KIRK_SHA1_HEADER *header = (KIRK_SHA1_HEADER *) temp;
  u32 curtime;

  //Set PRNG_DATA initially, otherwise use what ever uninitialized data is in the buffer
  if(seed_size > 0) {
    u8 * seedbuf;
    KIRK_SHA1_HEADER *seedheader;
    seedbuf=(u8*)malloc(seed_size+4);
    memset(seedbuf, 0, seed_size+4);
    seedheader = (KIRK_SHA1_HEADER *) seedbuf;
    seedheader->data_size = seed_size;
    kirk_CMD11(kirk, kirk->PRNG_DATA, seedbuf, seed_size+4);    
    free(seedbuf);
  }
  memcpy(temp+4, kirk->PRNG_DATA,0x14);
  // This uses the standard C time function for portability.
  curtime=(u32)time(0);
  temp[0x18] = curtime &0xFF;
  temp[0x19] = (curtime>>8) &0xFF;
  temp[0x1A] = (curtime>>16) &0xFF;
  temp[0x1B] = (curtime>>24) &0xFF;
  memcpy(&temp[0x1C], random_key, 0x10);
  //This leaves the remainder of the 0x100 bytes in temp to whatever remains on the stack 
  // in an uninitialized state. This should add unpredicableness to the results as well
  header->data_size=0x100;
  kirk_CMD11(kirk, kirk->PRNG_DATA, temp, 0x104);
  
  //Set Fuse ID
  kirk->g_fuse90=fuseid_90;
  kirk->g_fuse94=fuseid_94;
  
  //Set KIRK1 main key
  AES_set_key(&kirk->aes_kirk1, kirk1_key, 128);

  kirk->is_kirk_initialized = 1;
  return 0;
}

const u8* kirk_4_7_get_key(int key_type){
	if((key_type < 0) || (key_type >=0x80)) return (const u8*)KIRK_INVALID_SIZE;
	if(!psp_key_need(keyvault[key_type])) return (const u8*)KIRK_INVALID_SIZE;
	return keyvault[key_type];
}

int kirk_CMD1_ex(KirkState *kirk, u8* outbuff, u8* inbuff, int size, KIRK_CMD1_HEADER* header)
{
  u8* buffer;
  int ret;
  
  if(!kirk_cmd1_fits(header, size)) return KIRK_INVALID_SIZE;   /* RecompArch: data_size comes from the header */
  buffer = (u8*)malloc(size);
  if(!buffer) return KIRK_INVALID_SIZE;
  memcpy(buffer, header, sizeof(KIRK_CMD1_HEADER));
  memcpy(buffer+sizeof(KIRK_CMD1_HEADER), inbuff, header->data_size);
  
  ret = kirk_CMD1(kirk, outbuff, buffer, size);
  free(buffer);
  return ret;
}

int kirk_sceUtilsBufferCopyWithRange(KirkState *kirk, u8* outbuff, int outsize, u8* inbuff, int insize, int cmd)
{
  // TODO: propagate const-correctness into all these functions.
  switch(cmd)
  {
    case KIRK_CMD_DECRYPT_PRIVATE:
      /* RecompArch: the plain data (data_size, rounded up to 16) must also fit in the output buffer */
      if(insize >= 0x90 && ((((const KIRK_CMD1_HEADER*)inbuff)->data_size + 15ull) & ~15ull) > (unsigned long long)(outsize < 0 ? 0 : outsize)) return KIRK_INVALID_SIZE;
      return kirk_CMD1(kirk, outbuff, inbuff, insize); break;  // NOTE: I think this actually trashes inbuff
    case KIRK_CMD_ENCRYPT_IV_0: return kirk_CMD4(kirk, outbuff, inbuff, insize); break;
    case KIRK_CMD_DECRYPT_IV_0: return kirk_CMD7(kirk, outbuff, inbuff, insize); break;
    case KIRK_CMD_PRIV_SIGN_CHECK: return kirk_CMD10(kirk, inbuff, insize); break;
    case KIRK_CMD_SHA1_HASH: return kirk_CMD11(kirk, outbuff, inbuff, insize); break;
    case KIRK_CMD_PRNG: return kirk_CMD14(kirk, outbuff, outsize); break;
    /* RecompArch: 12, 13, 16, 17 cut out (see above): they fall through to -1 */
  }
  return -1;
}

/* RecompArch: the names of the player's key-file values this file uses, and their buffers (no values) */
#define PSP_KEY_SLOT(n, b, s) { n, (void*)(b), s, 0 },
static PspKeySlot psp_kirk_slot_table[] = {
#include "kirk_engine.c.slots.inc"
};
#undef PSP_KEY_SLOT
PspKeySlot* psp_kirk_slots(size_t* count) { *count = sizeof(psp_kirk_slot_table) / sizeof(psp_kirk_slot_table[0]); return psp_kirk_slot_table; }
#endif /* RECOMP_PLAYER_KEYS */

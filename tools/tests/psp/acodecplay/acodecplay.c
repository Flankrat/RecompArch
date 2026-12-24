/* SPDX-License-Identifier: GPL-3.0-or-later */
/* RecompArch test program (psp/audiocodec): decodes ms0:/frames.bin through the console's sceAudiocodec library the way
 * the homebrew players the role-A note describes do (zeroed 65-word block, set-up words, CheckNeedMem, GetEDRAM, Init,
 * one Decode per frame, ReleaseEDRAM), writes every frame's PCM to ms0:/pcm.raw and what the library answered to
 * ms0:/acodec.txt ("key value" lines, plus "dec FRAME ANSWER WORD7" after every Decode).
 *   Built with the pspdev toolkit and PSPSDK's headers (BSD); see Makefile. Run: psp_play EBOOT.PBP STICK DATA FRAMES
 *   frames.bin is made by psp_audiocodec_test pack (our own files only): "RAFR", codec, word 10, frame count,
 *   PCM bytes to keep per frame, then each frame as a 32-bit size and its bytes. */
#include <pspkernel.h>
#include <pspaudiocodec.h>
#include <psputility.h>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

PSP_MODULE_INFO("acodecplay", 0, 1, 0);
PSP_MAIN_THREAD_ATTR(THREAD_ATTR_USER);

static FILE *out;
static unsigned long block[65] __attribute__((aligned(64)));
static unsigned char input[8 + 8192 + 64] __attribute__((aligned(64)));
static unsigned char pcm[8192 * 2] __attribute__((aligned(64)));

static unsigned int le32(const unsigned char *p) { return p[0] | p[1] << 8 | p[2] << 16 | (unsigned int)p[3] << 24; }

static void finish(void)
{
    fprintf(out, "done 1\n");
    fclose(out);
    sceKernelExitGame();
}

int main(void)
{
    FILE *f, *raw;
    unsigned char *data;
    int size, codec, frames, keep, at, i, r, bad = 0, good = 0;
    unsigned int setup;

    out = fopen("ms0:/acodec.txt", "w");
    if (!out) sceKernelExitGame();
    fprintf(out, "load_avcodec %d\n", sceUtilityLoadModule(PSP_MODULE_AV_AVCODEC));

    f = fopen("ms0:/frames.bin", "rb");
    if (!f) { fprintf(out, "error no_file\n"); finish(); return 0; }
    fseek(f, 0, SEEK_END); size = (int)ftell(f); fseek(f, 0, SEEK_SET);
    data = (unsigned char *)malloc(size);
    if (!data || fread(data, 1, size, f) != (size_t)size || size < 20 || memcmp(data, "RAFR", 4)) {
        fprintf(out, "error bad_file\n"); finish(); return 0;
    }
    fclose(f);
    codec = (int)le32(data + 4); setup = le32(data + 8); frames = (int)le32(data + 12); keep = (int)le32(data + 16);
    if (keep <= 0 || keep > (int)sizeof(pcm)) { fprintf(out, "error keep\n"); finish(); return 0; }

    /* LightMP3 releases first, on a block that never had GetEDRAM: the note says this must be harmless */
    memset(block, 0, sizeof(block));
    fprintf(out, "release_first %d\n", sceAudiocodecReleaseEDRAM(block));

    /* set-up words before CheckNeedMem (the note's table) */
    memset(block, 0, sizeof(block));
    if (codec == PSP_CODEC_AT3PLUS) { block[5] = 1; block[12] = 1; block[14] = 1; }
    if (codec == PSP_CODEC_AT3) block[26] = 0x20;
    fprintf(out, "checkneedmem %d\n", sceAudiocodecCheckNeedMem(block, codec));
    fprintf(out, "getedram %d\n", sceAudiocodecGetEDRAM(block, codec));
    /* set-up words before Init */
    if (codec == PSP_CODEC_AT3) { block[10] = setup; block[44] = 2; }
    if (codec == PSP_CODEC_AT3PLUS || codec == PSP_CODEC_AAC) block[10] = setup;
    r = sceAudiocodecInit(block, codec);
    fprintf(out, "init %d\n", r);
    if (r < 0) { finish(); return 0; }

    raw = fopen("ms0:/pcm.raw", "wb");
    at = 20;
    for (i = 0; i < frames && at + 4 <= size; i++) {
        int len = (int)le32(data + at);
        const unsigned char *frame = data + at + 4;
        at += 4 + len;
        if (len <= 0 || len > 8192 || at > size) { fprintf(out, "error frame %d\n", i); break; }
        if (codec == PSP_CODEC_AT3) {
            memcpy(input, frame, len);
            if (len == 192) memcpy(input + 192, frame, 192);   /* 192-byte frames go in twice */
        } else if (codec == PSP_CODEC_AT3PLUS) {
            input[0] = 0x0F; input[1] = 0xD0; input[2] = setup & 0xFF; input[3] = (setup >> 8) & 0xFF;
            input[4] = input[5] = input[6] = input[7] = 0;
            memcpy(input + 8, frame, len);
        } else {
            memcpy(input, frame, len);
            block[7] = len;
            block[9] = codec == PSP_CODEC_MP3 ? 1152 * 4 : 0x1000;
            if (codec == PSP_CODEC_MP3) block[10] = len;
        }
        block[6] = (unsigned long)input;
        block[8] = (unsigned long)pcm;
        r = sceAudiocodecDecode(block, codec);
        /* every Decode's answer and word 7 afterwards ("dec frame answer word7"; the check script reads them) */
        fprintf(out, "dec %d %d %lu\n", i, r, block[7]);
        if (r < 0) { if (bad++ < 3) fprintf(out, "decode_error %08x at_frame %d\n", (unsigned)r, i); continue; }
        if (codec == PSP_CODEC_AT3 && i == 0) fprintf(out, "word7 %lu\n", block[7]);
        if (raw) fwrite(pcm, 1, keep, raw);
        good++;
    }
    if (raw) fclose(raw);
    fprintf(out, "frames %d\ndecoded %d\nbad %d\n", frames, good, bad);
    fprintf(out, "release %d\n", sceAudiocodecReleaseEDRAM(block));
    fprintf(out, "decode_after_release_negative %d\n", sceAudiocodecDecode(block, codec) < 0);
    finish();
    return 0;
}

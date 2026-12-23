/* SPDX-License-Identifier: GPL-3.0-or-later */
/* RecompArch test program (psp/atrac3): plays ms0:/tone.at3 through the console's ATRAC library (sceAtrac3plus), the
 * way a game plays its music, and writes what the library said to ms0:/at3play.txt.
 *   Built with the pspdev toolkit and PSPSDK's headers (BSD); see Makefile. Run: psp_play EBOOT.PBP STICK DATA FRAMES wav=OUT.wav
 *   The stick folder holds tone.at3 (our own file: atracdenc on a generated tone, never a game file) and, for the loop test,
 *   loops.txt with the number of loops to ask for (sceAtracSetLoopNum; the file needs a loop chunk).
 * at3play.txt: one "key value" line each: id, bitrate, channels, maxsample, endsample, loopstart, loopend, remain, and
 * at the end: calls, samples (all decoded samples per channel), end (the library's end flag), done. */
#include <pspkernel.h>
#include <pspaudio.h>
#include <pspatrac3.h>
#include <psputility.h>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

PSP_MODULE_INFO("at3play", 0, 1, 0);
PSP_MAIN_THREAD_ATTR(THREAD_ATTR_USER);

static FILE *out;

/* the whole file into memory (a test file is small) */
static unsigned char *read_file(const char *name, int *size)
{
    FILE *f = fopen(name, "rb");
    unsigned char *data;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    *size = (int)ftell(f);
    fseek(f, 0, SEEK_SET);
    data = (unsigned char *)memalign(64, *size);
    if (data && fread(data, 1, *size, f) != (size_t)*size) { free(data); data = NULL; }
    fclose(f);
    return data;
}

static void finish(void)
{
    fprintf(out, "done 1\n");
    fclose(out);
    sceKernelExitGame();
}

int main(void)
{
    static short pcm[2048 * 2] __attribute__((aligned(64)));
    int size = 0, id, value = 0, end = 0, remain = 0, n = 0, calls = 0, channel = -1, loops = 0, result = 0;
    int endSample = 0, loopStart = 0, loopEnd = 0, bitrate = 0;
    long long samples = 0;
    u32 channels = 0;
    unsigned char *data;
    FILE *loopFile;

    out = fopen("ms0:/at3play.txt", "w");
    if (!out) sceKernelExitGame();
    /* the codec modules a game loads first (errors are fine: some systems have them built in) */
    fprintf(out, "load_avcodec %d\n", sceUtilityLoadModule(PSP_MODULE_AV_AVCODEC));
    fprintf(out, "load_atrac %d\n", sceUtilityLoadModule(PSP_MODULE_AV_ATRAC3PLUS));

    data = read_file("ms0:/tone.at3", &size);
    if (!data) { fprintf(out, "error no_file\n"); finish(); return 0; }
    loopFile = fopen("ms0:/loops.txt", "r");
    if (loopFile) { if (fscanf(loopFile, "%d", &loops) != 1) loops = 0; fclose(loopFile); }

    /* hand the whole file to the library: it reads the RIFF header and gives back a context number */
    id = sceAtracSetDataAndGetID(data, size);
    fprintf(out, "id %d\n", id);
    if (id < 0) { fprintf(out, "error setdata\n"); finish(); return 0; }
    fprintf(out, "setloopnum %d %d\n", loops, sceAtracSetLoopNum(id, loops));
    sceAtracGetBitrate(id, &bitrate);  fprintf(out, "bitrate %d\n", bitrate);
    sceAtracGetChannel(id, &channels); fprintf(out, "channels %u\n", (unsigned)channels);
    sceAtracGetMaxSample(id, &value);  fprintf(out, "maxsample %d\n", value);
    sceAtracGetSoundSample(id, &endSample, &loopStart, &loopEnd);
    fprintf(out, "endsample %d\nloopstart %d\nloopend %d\n", endSample, loopStart, loopEnd);
    sceAtracGetRemainFrame(id, &remain); fprintf(out, "remain %d\n", remain);

    /* one sound channel of the frame size the library hands out (1024 samples ATRAC3, 2048 ATRAC3+) */
    if (value <= 0 || value > 2048) { fprintf(out, "error maxsample\n"); finish(); return 0; }
    channel = sceAudioChReserve(PSP_AUDIO_NEXT_CHANNEL, value, PSP_AUDIO_FORMAT_STEREO);
    fprintf(out, "audio_channel %d\n", channel);

    /* decode and play until the library says it is at the end (with loops: after the last loop); at most 20,000 calls */
    while (!end && calls < 20000) {
        n = 0;
        result = sceAtracDecodeData(id, (u16 *)pcm, &n, &end, &remain);
        calls++;
        if (result < 0) { fprintf(out, "decode_error %08x at_call %d\n", (unsigned)result, calls); break; }
        if (n > 0) {
            if (n < value) memset(pcm + 2 * n, 0, (value - n) * 4);   /* a short last frame: the rest is silence */
            if (channel >= 0) sceAudioOutputBlocking(channel, PSP_AUDIO_VOLUME_MAX, pcm);
            samples += n;
        }
    }
    fprintf(out, "calls %d\nsamples %lld\nend %d\n", calls, samples, end);
    sceAtracReleaseAtracID(id);
    if (channel >= 0) sceAudioChRelease(channel);
    finish();
    return 0;
}

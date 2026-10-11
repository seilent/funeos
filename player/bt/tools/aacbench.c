#include <fdk-aac/aacdecoder_lib.h>
#include <fdk-aac/aacenc_lib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static long long cpu_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts);
    return ts.tv_sec * 1000000LL + ts.tv_nsec / 1000;
}

int main(int argc, char **argv) {
    int seconds = argc > 1 ? atoi(argv[1]) : 30;
    int rate = 44100, frames = rate * seconds;
    HANDLE_AACENCODER enc;
    if (aacEncOpen(&enc, 0, 2) != AACENC_OK) {
        return 1;
    }
    aacEncoder_SetParam(enc, AACENC_AOT, 2);
    aacEncoder_SetParam(enc, AACENC_SAMPLERATE, rate);
    aacEncoder_SetParam(enc, AACENC_CHANNELMODE, MODE_2);
    aacEncoder_SetParam(enc, AACENC_BITRATE, 256000);
    aacEncoder_SetParam(enc, AACENC_TRANSMUX, TT_MP4_ADTS);
    if (aacEncEncode(enc, NULL, NULL, NULL, NULL) != AACENC_OK) {
        return 1;
    }
    size_t cap = (size_t)seconds * 40000 + 65536, len = 0;
    unsigned char *aac = malloc(cap);
    short pcm[2048];
    unsigned seed = 1;
    int phase = 0;
    for (int done = 0; done < frames + 4096;) {
        for (int i = 0; i < 1024; i++) {
            seed = seed * 1103515245u + 12345u;
            int noise = (int)((seed >> 16) & 0x7fff) - 16384;
            phase = (phase + 40 + (done / 4410)) & 0xffff;
            int tri = phase < 0x8000 ? phase - 0x4000 : 0xc000 - phase;
            pcm[2 * i] = (short)(tri / 2 + noise / 8);
            pcm[2 * i + 1] = (short)(tri / 3 - noise / 8);
        }
        void *ib = pcm, *ob = aac + len;
        int iid = IN_AUDIO_DATA, oid = OUT_BITSTREAM_DATA, isz = sizeof pcm, osz = (int)(cap - len), ies = 2, oes = 1;
        AACENC_BufDesc in = {1, &ib, &iid, &isz, &ies}, out = {1, &ob, &oid, &osz, &oes};
        AACENC_InArgs ia = {2048, 0};
        AACENC_OutArgs oa;
        memset(&oa, 0, sizeof oa);
        if (aacEncEncode(enc, &in, &out, &ia, &oa) != AACENC_OK) {
            return 1;
        }
        len += (size_t)oa.numOutBytes;
        done += 1024;
        if (cap - len < 8192) {
            break;
        }
    }
    aacEncClose(&enc);
    HANDLE_AACDECODER dec = aacDecoder_Open(TT_MP4_ADTS, 1);
    INT_PCM out[8192];
    UCHAR *p = aac;
    UINT left = (UINT)len;
    long long decoded = 0, t0 = cpu_us();
    for (;;) {
        UINT size = left, valid = left;
        if (left) {
            aacDecoder_Fill(dec, &p, &size, &valid);
            p += left - valid;
            left = valid;
        }
        AAC_DECODER_ERROR e = aacDecoder_DecodeFrame(dec, out, 8192, 0);
        if (e == AAC_DEC_NOT_ENOUGH_BITS) {
            if (!left) {
                break;
            }
            continue;
        }
        if (e != AAC_DEC_OK) {
            break;
        }
        decoded += aacDecoder_GetStreamInfo(dec)->frameSize;
    }
    long long us = cpu_us() - t0;
    aacDecoder_Close(dec);
    long long audio_us = decoded * 1000000LL / rate;
    long long pct100 = audio_us ? us * 10000LL / audio_us : 0;
    printf("RESULT aacbench bytes %zu frames %lld cpu %lld us realtime %lld.%02lld%%\n", len, decoded, us,
           pct100 / 100, pct100 % 100);
    return 0;
}

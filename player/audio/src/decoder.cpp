#include "decoder.h"
#include <cstring>

namespace fa {

static bool is_mp3_sync(const uint8_t* b)
{
    return b[0] == 0xff && (b[1] & 0xe0) == 0xe0 && (b[1] & 0x06) == 0x02;
}

std::unique_ptr<Decoder> make_decoder(Source* src, std::string& err)
{
    uint8_t h[64] = {};
    if (src->pread(h, sizeof h, 0) < 4) {
        err = "short file";
        return nullptr;
    }
    std::unique_ptr<Decoder> d;
    if (!memcmp(h, "fLaC", 4))
        d = make_flac();
    else if ((!memcmp(h, "RIFF", 4) || !memcmp(h, "RF64", 4)) && !memcmp(h + 8, "WAVE", 4))
        d = make_wav();
    else if (!memcmp(h + 4, "ftyp", 4))
        d = make_mp4();
    else if (!memcmp(h, "OggS", 4) && 27u + h[26] + 8 <= sizeof h) {
        const uint8_t* p = h + 27 + h[26];
        if (!memcmp(p, "\x01vorbis", 7))
            d = make_vorbis();
        else if (!memcmp(p, "OpusHead", 8))
            d = make_opus();
    }
    else if (!memcmp(h, "ID3", 3) || is_mp3_sync(h))
        d = make_mp3();
    if (!d) {
        err = "unknown format";
        return nullptr;
    }
    src->seek(0);
    if (!d->open(src, err))
        return nullptr;
    if (d->format().channels < 1 || d->format().channels > 2) {
        err = "unsupported channel count";
        return nullptr;
    }
    return d;
}

}

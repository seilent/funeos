#include <algorithm>
#include <cstring>
#include <vector>
#include "aacdecoder_lib.h"
#include "decoder.h"

namespace fa {

namespace {

constexpr uint32_t kAdtsHeader = 7;
constexpr uint32_t kAdtsMax = 8191;

class AdtsDecoder : public Decoder {
public:
    ~AdtsDecoder() override
    {
        if (aac_)
            aacDecoder_Close(aac_);
    }

    bool open(Source* src, std::string& err) override
    {
        src_ = src;
        StreamSource* ss = dynamic_cast<StreamSource*>(src);
        if (!ss || !ss->timed() || !ss->length_frames()) {
            err = "format not declared";
            return false;
        }
        uint64_t start = ss->start_frame(), delay = ss->delay_frames();
        length_ = ss->length_frames();
        aac_ = aacDecoder_Open(TT_MP4_ADTS, 1);
        if (!aac_) {
            err = "aac open failed";
            return false;
        }
        aacDecoder_SetParam(aac_, AAC_PCM_MAX_OUTPUT_CHANNELS, 2);
        aacDecoder_SetParam(aac_, AAC_PCM_LIMITER_ENABLE, 0);
        aacDecoder_SetParam(aac_, AAC_CONCEAL_METHOD, 1);
        frame_.resize(kAdtsMax);
        pcm_.resize(2048 * 8);
        if (!decode_frame()) {
            err = err_;
            return false;
        }
        CStreamInfo* si = aacDecoder_GetStreamInfo(aac_);
        if (si->aot != AOT_AAC_LC) {
            err = "aac profile is not lc";
            return false;
        }
        fmt_.rate = uint32_t(si->sampleRate);
        fmt_.channels = uint8_t(si->numChannels);
        fmt_.bits = 16;
        fmt_.bytes = 2;
        if (delay >= length_ || delay > uint64_t(kTimedSlackMs) * fmt_.rate / 1000) {
            err = "adts delay out of range";
            return false;
        }
        skip_left_ = start ? 0 : delay;
        out_left_ = length_ > start ? length_ - start : 0;
        return true;
    }

    int64_t read(void* dst, uint32_t frames) override
    {
        uint8_t* out = static_cast<uint8_t*>(dst);
        uint32_t fb = frame_bytes(fmt_);
        uint32_t done = 0;
        while (done < frames && out_left_ > 0 && !failed_) {
            if (pend_pos_ >= pend_frames_) {
                failed_ = !decode_frame();
                continue;
            }
            uint32_t avail = pend_frames_ - pend_pos_;
            if (skip_left_) {
                uint32_t s = uint32_t(std::min<uint64_t>(avail, skip_left_));
                skip_left_ -= s;
                pend_pos_ += s;
                continue;
            }
            uint32_t n = uint32_t(std::min<uint64_t>(std::min(avail, frames - done), out_left_));
            memcpy(out + size_t(done) * fb, pcm_.data() + size_t(pend_pos_) * fb, size_t(n) * fb);
            pend_pos_ += n;
            done += n;
            out_left_ -= n;
        }
        return done || !failed_ ? int64_t(done) : -1;
    }

    bool seek(uint64_t) override { return false; }

private:
    bool decode_frame()
    {
        uint8_t* h = frame_.data();
        int64_t got = src_->read(h, kAdtsHeader);
        if (got != int64_t(kAdtsHeader)) {
            err_ = got == 0 ? "adts stream ends early" : "adts frame cut";
            return false;
        }
        if (h[0] != 0xff || (h[1] & 0xf6) != 0xf0) {
            err_ = "adts sync lost";
            return false;
        }
        if (!(h[1] & 1)) {
            err_ = "adts crc frame";
            return false;
        }
        uint32_t asc = uint32_t(h[2] & 0xfd) << 2 | h[3] >> 6;
        uint32_t len = uint32_t(h[3] & 3) << 11 | uint32_t(h[4]) << 3 | h[5] >> 5;
        if ((h[6] & 3) || len <= kAdtsHeader) {
            err_ = "adts frame header bad";
            return false;
        }
        if (asc_ != UINT32_MAX && asc != asc_) {
            err_ = "adts config changed";
            return false;
        }
        asc_ = asc;
        if (src_->read(h + kAdtsHeader, len - kAdtsHeader) != int64_t(len - kAdtsHeader)) {
            err_ = "adts frame cut";
            return false;
        }
        UCHAR* buf = h;
        UINT size = len, valid = len;
        if (aacDecoder_Fill(aac_, &buf, &size, &valid) != AAC_DEC_OK || valid) {
            err_ = "aac fill failed";
            return false;
        }
        AAC_DECODER_ERROR e = aacDecoder_DecodeFrame(aac_, reinterpret_cast<INT_PCM*>(pcm_.data()),
                                                     INT(pcm_.size() / sizeof(INT_PCM)), 0);
        if (e != AAC_DEC_OK) {
            err_ = "aac frame failed";
            return false;
        }
        CStreamInfo* si = aacDecoder_GetStreamInfo(aac_);
        if (fmt_.channels && (si->numChannels != fmt_.channels || uint32_t(si->sampleRate) != fmt_.rate)) {
            err_ = "adts config changed";
            return false;
        }
        pend_frames_ = uint32_t(si->frameSize);
        pend_pos_ = 0;
        return true;
    }

    Source* src_ = nullptr;
    HANDLE_AACDECODER aac_ = nullptr;
    std::vector<uint8_t> frame_;
    std::vector<uint8_t> pcm_;
    uint32_t asc_ = UINT32_MAX;
    uint32_t pend_frames_ = 0;
    uint32_t pend_pos_ = 0;
    uint64_t skip_left_ = 0;
    uint64_t out_left_ = 0;
    bool failed_ = false;
};

}

std::unique_ptr<Decoder> make_adts()
{
    return std::unique_ptr<Decoder>(new AdtsDecoder());
}

}

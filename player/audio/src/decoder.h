#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include "format.h"
#include "source.h"

namespace fa {

class Decoder {
public:
    virtual ~Decoder() {}
    virtual bool open(Source* src, std::string& err) = 0;
    virtual int64_t read(void* dst, uint32_t frames) = 0;
    virtual bool seek(uint64_t frame) = 0;
    const PcmFormat& format() const { return fmt_; }
    uint64_t length() const { return length_; }

protected:
    PcmFormat fmt_;
    uint64_t length_ = 0;
};

std::unique_ptr<Decoder> make_decoder(Source* src, std::string& err);

std::unique_ptr<Decoder> make_flac();
std::unique_ptr<Decoder> make_wav();
std::unique_ptr<Decoder> make_mp3();
std::unique_ptr<Decoder> make_mp4();
std::unique_ptr<Decoder> make_vorbis();
std::unique_ptr<Decoder> make_opus();

}

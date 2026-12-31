#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include "dsdrate.h"
#include "eq.h"
#include "format.h"
#include "source.h"

namespace fa {

constexpr int64_t kReadAgain = -2;
constexpr double kDecodeAhead = 1.6;
constexpr uint32_t kMaxRate = 768000;
constexpr uint32_t kTimedSlackMs = 10000;
inline constexpr char kTimedChanged[] = "timed seek changed the stream";

struct SeekData;

enum class LossyKind : int8_t { None = -1, Mp3 = 2, Aac = 3, Vorbis = 11 };

struct Lossy {
    LossyKind kind = LossyKind::None;
    uint32_t kbps = 0;
};

class Decoder {
public:
    virtual ~Decoder() {}
    virtual bool open(Source* src, std::string& err) = 0;
    virtual int64_t read(void* dst, uint32_t frames) = 0;
    virtual bool seek(uint64_t frame) = 0;
    const PcmFormat& format() const { return fmt_; }
    uint64_t length() const { return length_; }
    virtual const std::string& error() const { return err_; }
    virtual uint64_t end_slack() const { return 0; }
    virtual void fade_out() {}
    virtual void fade_back() {}
    virtual bool route(bool, PipeCodec) { return true; }
    virtual double eq_load() const { return 0; }
    virtual int64_t next_ns() const { return 0; }
    virtual uint32_t held() const { return 0; }
    virtual DecLoad dec_load() const { return DecLoad::Usual; }
    virtual Lossy lossy() const { return {}; }
    bool dsd() const { return dsd_; }
    uint8_t dsd_mode() const { return dsd_ ? mode_ : 0; }
    void set_mode(uint8_t mode) { mode_ = mode; }
    void set_seek(SeekData* data, bool exact)
    {
        seek_ = data;
        exact_ = exact;
    }

protected:
    PcmFormat fmt_;
    uint64_t length_ = 0;
    bool dsd_ = false;
    uint8_t mode_ = 0;
    std::string err_;
    SeekData* seek_ = nullptr;
    bool exact_ = false;
};

constexpr uint8_t dsd_mode_of(bool dop, DsdPcm pcm)
{
    return dop ? 2 : pcm == DsdPcm::Full ? 1 : pcm == DsdPcm::Mix ? 3 : 4;
}

std::unique_ptr<Decoder> make_decoder(Source* src, std::string& err, bool dop = false, SeekData* seek = nullptr,
                                      bool exact = false, DsdPcm pcm = DsdPcm::Full, bool limited = true);
bool dop_file(const std::string& path);
uint32_t dsd_pcm_file_rate(const std::string& path);

std::unique_ptr<Decoder> make_flac(int64_t at = 0);
std::unique_ptr<Decoder> make_wav();
std::unique_ptr<Decoder> make_mp3(int64_t start);
void set_mp3_toc_floor(uint32_t bytes);
std::unique_ptr<Decoder> make_mp4();
std::unique_ptr<Decoder> make_adts();
std::unique_ptr<Decoder> make_caf();
std::unique_ptr<Decoder> make_vorbis();
std::unique_ptr<Decoder> make_opus();
std::unique_ptr<Decoder> make_ape(bool any_level = false);
std::unique_ptr<Decoder> make_wavpack(bool dop, DsdPcm pcm, int64_t at = 0);

class DsdProbe {
public:
    virtual ~DsdProbe() {}
    virtual void frames(const int32_t* l, const int32_t* r, uint32_t n) = 0;
};

std::unique_ptr<Decoder> make_dsd(bool dop, DsdPcm pcm, DsdProbe* probe = nullptr);
std::unique_ptr<Decoder> make_dsd_stream(bool dop, DsdPcm pcm, uint32_t channels, uint32_t dsd_rate, uint64_t bytes);


}

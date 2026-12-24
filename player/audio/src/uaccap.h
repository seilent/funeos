#pragma once
#include <cstdint>
#include <string>

#include "../../sys/uac.h"

struct mixer;
struct mixer_ctl;
struct pcm;

namespace fa {

class GadgetUacDev : public fd::UacDev {
public:
    explicit GadgetUacDev(const std::string& root);
    ~GadgetUacDev() override;
    bool exists() const override;
    bool open() override;
    void close() override;
    int prepare(int& ready) override;
    int info(fd::UacInfo& out) override;
    ssize_t read(void* buf, size_t n) override;
    int queued() override;
    int capacity() const override;
    uint32_t overruns() const override { return overruns_; }
    bool pitch_range(int& lo, int& hi) const override;
    bool steer(int pitch) override;
    int wait_fd() const override;

private:
    int host_rate() const;
    int card_rate() const;
    void close_pcm();
    int start_at(int rate);
    bool restart();
    bool overrun();
    int fail(const char* what, int e);
    void drop();
    void check_speed() const;

    std::string root_;
    unsigned card_ = 0;
    struct mixer* mixer_ = nullptr;
    struct mixer_ctl* rate_ctl_ = nullptr;
    struct mixer_ctl* pitch_ctl_ = nullptr;
    struct pcm* pcm_ = nullptr;
    int rate_ = 0, said_ = 0;
    uint32_t overruns_ = 0, dropped_ = 0;
    bool drop_said_ = false;
};

}

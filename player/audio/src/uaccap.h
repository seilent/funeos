#pragma once
#include <cstdint>
#include <string>

#include "../../sys/uac.h"

struct mixer;
struct mixer_ctl;
struct pcm;

namespace fa {

class UacCapture : public fd::UacDev {
public:
    ~UacCapture() override { close_pcm(); }
    bool exists() const override;
    int info(fd::UacInfo& out) override;
    int queued() override;
    int capacity() const override;
    uint32_t overruns() const override { return overruns_; }

protected:
    UacCapture(const std::string& root, unsigned periods) : root_(root), periods_(periods) {}
    bool find();
    int card_rate() const;
    void close_pcm();
    int start_at(int rate);
    int check_pcm();
    bool restart();
    bool overrun();
    int fail(const char* what, int e);
    void check_speed() const;

    std::string root_;
    unsigned card_ = 0;
    struct pcm* pcm_ = nullptr;
    int rate_ = 0;

private:
    unsigned periods_;
    int said_ = 0;
    uint32_t overruns_ = 0;
};

class GadgetUacDev : public UacCapture {
public:
    explicit GadgetUacDev(const std::string& root) : UacCapture(root, 16) {}
    ~GadgetUacDev() override { close(); }
    bool open() override;
    void close() override;
    int prepare(int& ready) override;
    ssize_t read(void* buf, size_t n) override;
    bool pitch_range(int& lo, int& hi) const override;
    bool steer(int pitch) override;
    int wait_fd() const override;

private:
    int host_rate() const;
    void drop();

    struct mixer* mixer_ = nullptr;
    struct mixer_ctl* rate_ctl_ = nullptr;
    struct mixer_ctl* pitch_ctl_ = nullptr;
    uint32_t dropped_ = 0;
    bool drop_said_ = false;
};

class SonyUacDev : public UacCapture {
public:
    explicit SonyUacDev(const std::string& root)
        : UacCapture(root, 32), tune_(root + "/sys/class/android_usb/android0/f_audio_func/")
    {
    }
    ~SonyUacDev() override;
    bool open() override;
    void close() override;
    int prepare(int& ready) override;
    int info(fd::UacInfo& out) override;
    ssize_t read(void* buf, size_t n) override;
    int queued() override;
    bool pitch_range(int& lo, int& hi) const override;
    bool steer(int pitch) override;
    int wait_fd() const override;

private:
    enum class Host { Stopped, Pcm, Dsd };
    void events();
    void event(const std::string& text);
    void stop_pcm();
    bool tune(const char* name, int v) const;

    std::string tune_;
    int sock_ = -1, want_ = 0, dop_ = 0;
    Host host_ = Host::Stopped;
    bool dsd_ = false, broke_ = false, lost_said_ = false;
};

}

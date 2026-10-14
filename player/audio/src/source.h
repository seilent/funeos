#pragma once
#include <atomic>
#include <cstdint>
#include <string>

namespace fa {

class Source {
public:
    virtual ~Source() {}
    virtual int64_t read(void* dst, int64_t n) = 0;
    virtual bool seek(int64_t pos) = 0;
    virtual int64_t tell() const = 0;
    virtual int64_t size() const = 0;
    virtual int64_t pread(void* dst, int64_t n, int64_t off) = 0;
};

class ReadAhead {
public:
    explicit ReadAhead(uint32_t capacity = 1u << 20, uint32_t chunk = 256u << 10);
    ~ReadAhead();
    ReadAhead(const ReadAhead&) = delete;
    ReadAhead& operator=(const ReadAhead&) = delete;

    static std::atomic<int> inject_fail;

    bool ok() const { return buf_ != nullptr; }
    bool open_current(const std::string& path);
    bool open_next(const std::string& path);
    bool has_next() const { return slot_[1].fd >= 0; }
    bool rotate();
    void close_all();
    bool pump();
    Source* current() { return &stream_; }
    uint64_t bytes_read() const { return bytes_read_; }
    uint64_t reads() const { return reads_; }

private:
    struct Slot {
        int fd = -1;
        int64_t size = 0;
        int64_t pos = 0;
        int64_t file_lo = 0;
        int64_t file_hi = 0;
        uint64_t ring_lo = 0;
        bool started = false;
    };
    class Stream : public Source {
    public:
        explicit Stream(ReadAhead* ra) : ra_(ra) {}
        int64_t read(void* dst, int64_t n) override;
        bool seek(int64_t pos) override;
        int64_t tell() const override;
        int64_t size() const override;
        int64_t pread(void* dst, int64_t n, int64_t off) override;

    private:
        ReadAhead* ra_;
    };

    static void close_slot(Slot& s);
    uint64_t end_abs() const;
    void reclaim();
    bool fill(Slot& s, uint64_t at);
    void reset_at(int64_t pos);

    uint8_t* buf_;
    uint32_t cap_;
    uint32_t chunk_;
    Slot slot_[2];
    Stream stream_;
    uint64_t bytes_read_ = 0;
    uint64_t reads_ = 0;
};

}

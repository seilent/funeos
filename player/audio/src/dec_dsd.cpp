#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>
#include "decoder.h"

namespace fa {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr uint32_t kChunk = 4096;
constexpr uint8_t kSilence = kDsdIdle;
constexpr uint32_t kBlock = 256;
constexpr uint32_t kIdleRun = 4;
constexpr int32_t kCeil = (1 << 23) - 1;
constexpr int32_t kUnity = 1 << 30;
constexpr uint32_t kAhead = kBlock;
constexpr uint32_t kQueue = 8192;
const int32_t kQuiet[kAhead] = {};

uint32_t le32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }
uint64_t le64(const uint8_t* p) { return uint64_t(le32(p)) | uint64_t(le32(p + 4)) << 32; }
uint32_t be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }
uint64_t be64(const uint8_t* p) { return uint64_t(be32(p)) << 32 | be32(p + 4); }
uint16_t be16(const uint8_t* p) { return uint16_t(p[0] << 8 | p[1]); }

uint8_t reverse(uint8_t b)
{
    b = uint8_t((b & 0xf0) >> 4 | (b & 0x0f) << 4);
    b = uint8_t((b & 0xcc) >> 2 | (b & 0x33) << 2);
    return uint8_t((b & 0xaa) >> 1 | (b & 0x55) << 1);
}

uint32_t table_bytes(uint32_t k, uint32_t d)
{
    if (d >= 2)
        return k >= 8 ? 160 : k >= 4 ? 80 : k >= 2 ? 40 : 24;
    return k >= 8 ? 64 : k >= 4 ? 48 : k >= 2 ? 32 : 24;
}

class DsdDecoder : public Decoder {
public:
    DsdDecoder(bool dop, DsdProbe* probe) : probe_(probe), want_dop_(dop) {}
    bool open(Source* src, std::string& err) override
    {
        src_ = src;
        uint8_t h[4] = {};
        if (src->pread(h, 4, 0) != 4)
            return fail(err, "dsd header");
        bool ok = !memcmp(h, "DSD ", 4) ? open_dsf(err) : !memcmp(h, "FRM8", 4) ? open_dff(err) : fail(err, "dsd header");
        if (!ok)
            return false;
        k_ = dsd_rate_ratio(dsd_rate_);
        if (!k_ || !channels_ || channels_ > 2)
            return fail(err, "dsd rate or channels");
        dop_ = want_dop_ && dop_rate(dsd_rate_);
        uint32_t d = dop_ ? 1 : dsd_decim(dsd_rate_);
        step_ = dop_ ? 2 : k_ * d;
        fmt_.rate = dop_ ? dop_rate(dsd_rate_) : dsd_pcm_rate(dsd_rate_);
        fmt_.channels = uint8_t(channels_);
        fmt_.bytes = 4;
        fmt_.bits = 24;
        fmt_.pad = dop_ ? kDopFlag : uint8_t((k_ == 1 ? 1 : k_ == 2 ? 2 : k_ == 4 ? 3 : 4) << kDsdShift);
        dsd_ = true;
        length_ = bytes_ / step_;
        taps_ = dop_ ? 1 : table_bytes(k_, d);
        if (!dop_) {
            design();
            limit_setup();
        }
        for (uint32_t c = 0; c < 2; c++) {
            w_[c].assign(taps_ - 1 + kChunk, kSilence);
            r_[c].assign(taps_ - 1 + kChunk, rev_[kSilence]);
        }
        if (!start(0))
            return fail(err, "dsd seek");
        return true;
    }
    int64_t read(void* dst, uint32_t frames) override
    {
        int32_t* o = static_cast<int32_t*>(dst);
        if (dop_)
            return read_dop(o, frames);
        uint32_t done = 0;
        while (done < frames) {
            if (oat_ < on_) {
                uint32_t n = std::min(frames - done, on_ - oat_);
                memcpy(o + size_t(done) * channels_, ob_ + size_t(oat_) * channels_,
                       size_t(n) * channels_ * sizeof(int32_t));
                oat_ += n;
                done += n;
                out_ += n;
                continue;
            }
            if (!ready())
                break;
            uint32_t s = uint32_t(eb_) & 1, n = pn_[s];
            eb_++;
            if (!drop_ && frames - done >= n) {
                emit(s, o + size_t(done) * channels_);
                done += n;
                out_ += n;
                continue;
            }
            emit(s, ob_);
            on_ = n;
            oat_ = uint32_t(std::min<uint64_t>(drop_, n));
            drop_ -= oat_;
        }
        return int64_t(done);
    }
    bool seek(uint64_t frame) override
    {
        if (frame > length_)
            return false;
        uint64_t f0 = dop_ ? frame : frame > roll_ ? frame - roll_ : 0;
        uint64_t p = f0 * step_;
        uint64_t from = p > taps_ - 1 ? p - (taps_ - 1) : 0;
        for (uint32_t c = 0; c < 2; c++) {
            std::fill(w_[c].begin(), w_[c].end(), kSilence);
            std::fill(r_[c].begin(), r_[c].end(), rev_[kSilence]);
        }
        if (!start(from))
            return false;
        skip_ = uint32_t(p - from);
        out_ = frame;
        prod_ = f0;
        drop_ = frame - f0;
        return true;
    }

private:
    static bool fail(std::string& err, const char* why)
    {
        err = why;
        return false;
    }
    bool open_dsf(std::string& err)
    {
        uint8_t d[28 + 52 + 12];
        if (src_->pread(d, sizeof d, 0) != int64_t(sizeof d) || le64(d + 4) != 28 || memcmp(d + 28, "fmt ", 4) ||
            le64(d + 32) != 52)
            return fail(err, "dsf header");
        const uint8_t* f = d + 40;
        if (le32(f) != 1 || le32(f + 4) != 0)
            return fail(err, "dsf format");
        uint32_t bits = le32(f + 20);
        if (bits != 1 && bits != 8)
            return fail(err, "dsf bits");
        lsb_ = bits == 1;
        channels_ = le32(f + 12);
        dsd_rate_ = le32(f + 16);
        uint64_t samples = le64(f + 24);
        block_ = le32(f + 32);
        if (memcmp(d + 80, "data", 4) || !block_ || block_ > 1u << 20)
            return fail(err, "dsf data");
        data_ = 92;
        uint64_t data_len = le64(d + 84) - 12;
        bytes_ = samples / 8;
        if (channels_ && bytes_ > data_len / channels_)
            bytes_ = data_len / channels_;
        dsf_ = true;
        return true;
    }
    bool open_dff(std::string& err)
    {
        uint8_t h[16];
        if (src_->pread(h, 16, 0) != 16 || memcmp(h + 12, "DSD ", 4))
            return fail(err, "dff header");
        int64_t end = std::min<int64_t>(int64_t(12 + be64(h + 4)), src_->size());
        int64_t pos = 16;
        bool cmpr = false;
        while (pos + 12 <= end) {
            uint8_t c[12];
            if (src_->pread(c, 12, pos) != 12)
                break;
            uint64_t len = be64(c + 4);
            int64_t body = pos + 12;
            if (len > uint64_t(end - body))
                return fail(err, "dff chunk length");
            if (!memcmp(c, "PROP", 4)) {
                if (!prop(body, body + int64_t(len), cmpr))
                    return fail(err, "dff prop");
            } else if (!memcmp(c, "DSD ", 4)) {
                data_ = uint64_t(body);
                if (channels_)
                    bytes_ = len / channels_;
                break;
            } else if (!memcmp(c, "DST ", 4)) {
                return fail(err, "dff dst");
            }
            pos = body + int64_t(len + (len & 1));
        }
        if (!cmpr || !data_)
            return fail(err, "dff data");
        return true;
    }
    bool prop(int64_t pos, int64_t end, bool& cmpr)
    {
        uint8_t s[4];
        if (src_->pread(s, 4, pos) != 4 || memcmp(s, "SND ", 4))
            return false;
        pos += 4;
        while (pos + 12 <= end) {
            uint8_t c[12 + 6] = {};
            if (src_->pread(c, sizeof c, pos) < 12)
                return false;
            uint64_t len = be64(c + 4);
            if (len > uint64_t(end - pos - 12))
                return false;
            if (!memcmp(c, "FS  ", 4))
                dsd_rate_ = be32(c + 12);
            else if (!memcmp(c, "CHNL", 4))
                channels_ = be16(c + 12);
            else if (!memcmp(c, "CMPR", 4))
                cmpr = !memcmp(c + 12, "DSD ", 4);
            pos += 12 + int64_t(len + (len & 1));
        }
        return true;
    }
    void design()
    {
        uint32_t n = taps_ * 8;
        double fs = double(dsd_rate_);
        double fc = (20000.0 + 3.0 * fs / n) / fs;
        std::vector<double> h(n);
        double c = (n - 1) / 2.0, sum = 0;
        for (uint32_t t = 0; t < n; t++) {
            double x = t - c;
            double s = x == 0 ? 2 * fc : sin(2 * kPi * fc * x) / (kPi * x);
            double a = 2 * kPi * (t + 0.5) / n;
            double w = 0.35875 - 0.48829 * cos(a) + 0.14128 * cos(2 * a) - 0.01168 * cos(3 * a);
            h[t] = s * w;
            sum += h[t];
        }
        table_.resize(size_t(taps_ / 2) * 256);
        for (uint32_t j = 0; j < taps_ / 2; j++)
            for (uint32_t b = 0; b < 256; b++) {
                double v = 0;
                for (uint32_t i = 0; i < 8; i++)
                    v += (b >> i & 1 ? h[8 * j + i] : -h[8 * j + i]) / sum;
                table_[size_t(j) * 256 + b] = int32_t(lrint(v * double(1 << 29)));
            }
    }
    int32_t filter(const uint8_t* q, const uint8_t* r, uint32_t n, int32_t* d)
    {
        int32_t* acc = acc_;
        memset(acc, 0, n * sizeof(int32_t));
        const int32_t* t = table_.data();
        const uint32_t step = step_;
        for (uint32_t j = 0; j < taps_ / 2; j += 2, q -= 2, r += 2, t += 512) {
            const uint8_t* a = q;
            const uint8_t* b = r;
            for (uint32_t i = 0; i < n; i++, a += step, b += step)
                acc[i] += t[a[0]] + t[b[0]] + t[256 + a[-1]] + t[256 + b[1]];
        }
        int32_t peak = 0;
        for (uint32_t i = 0; i < n; i++) {
            int32_t v = (acc[i] + 16) >> 5;
            d[i] = v;
            peak = std::max(peak, std::abs(v));
        }
        return peak;
    }
    int64_t read_dop(int32_t* o, uint32_t frames)
    {
        uint32_t done = 0;
        while (done < frames && out_ < length_) {
            if (skip_ && at_ < fill_) {
                uint32_t s = std::min(skip_, fill_ - at_);
                at_ += s;
                skip_ -= s;
                continue;
            }
            if (skip_ || at_ + step_ > fill_) {
                if (!refill())
                    break;
                continue;
            }
            uint32_t n = uint32_t(std::min<uint64_t>(std::min<uint64_t>(frames - done, kBlock),
                                                     std::min<uint64_t>((fill_ - at_) / step_, length_ - out_)));
            for (uint32_t c = 0; c < channels_; c++)
                pack(w_[c].data() + at_, n, o + size_t(done) * channels_ + c);
            at_ += n * step_;
            done += n;
            out_ += n;
        }
        return int64_t(done);
    }
    void limit_setup()
    {
        uint32_t rate = fmt_.rate;
        hold_ = rate / 50;
        rise_ = int32_t(kUnity / (rate / 5));
        uint64_t k = (uint64_t(kUnity) + uint64_t(rise_) - 1) / uint64_t(rise_);
        roll_ = hold_ + 2 * kAhead + k;
        qi_.assign(kQueue, 0);
        qv_.assign(kQueue, 0);
    }
    void limit_reset()
    {
        qh_ = qn_ = 0;
        std::fill(m_, m_ + kAhead, kUnity);
        msum_ = int64_t(kAhead) * kUnity;
        g_ = kUnity;
        fed_ = 0;
        kb_ = eb_ = 0;
        pf_ = 0;
        on_ = oat_ = 0;
        end_ = false;
        lim_[0] = lim_[1] = 0;
        bpeak_[0] = bpeak_[1] = 0;
        mp_ = 0;
        mg_ = kUnity;
        run(kQuiet, kQuiet, kAhead - 1);
    }
    bool clean() const { return g_ == kUnity && msum_ == int64_t(kAhead) * kUnity && (!qn_ || !qv_[qh_]); }
    void run(const int32_t* l, const int32_t* r, uint32_t n)
    {
        const uint32_t ready = 2 * kAhead - 1, hold = hold_;
        uint32_t i = uint32_t(fed_), qh = qh_, qn = qn_;
        uint32_t seen = fed_ < ready ? uint32_t(fed_) : ready;
        int32_t g = g_, mp = mp_, mg = mg_;
        const int32_t rise = rise_;
        int64_t msum = msum_;
        uint32_t* qi = qi_.data();
        int32_t* qv = qv_.data();
        int32_t* m = m_;
        uint32_t* lim = lim_;
        for (uint32_t t = 0; t < n; t++, i++) {
            int32_t p = std::max(std::abs(l[t]), std::abs(r[t]));
            p = p > kCeil ? p : 0;
            while (qn && qv[(qh + qn - 1) & (kQueue - 1)] <= p)
                qn--;
            uint32_t at = (qh + qn) & (kQueue - 1);
            qi[at] = i;
            qv[at] = p;
            qn++;
            seen += seen < ready;
            if (seen < kAhead)
                continue;
            uint32_t j = i - (kAhead - 1);
            while (int32_t(j - qi[qh]) > int32_t(hold)) {
                qh = (qh + 1) & (kQueue - 1);
                qn--;
            }
            if (qv[qh] != mp) {
                mp = qv[qh];
                mg = mp ? int32_t((int64_t(kCeil) << 30) / mp) : kUnity;
            }
            int32_t& slot = m[j & (kAhead - 1)];
            msum += mg - slot;
            slot = mg;
            g = std::min(int32_t(msum >> 8), g + rise);
            if (seen == ready) {
                uint32_t f = i - (2 * kAhead - 2), b = (f / kBlock) & 1;
                pg_[b][f % kBlock] = g;
                lim[b] += g != kUnity;
            }
        }
        fed_ += n;
        qh_ = qh;
        qn_ = qn;
        g_ = g;
        mp_ = mp;
        mg_ = mg;
        msum_ = msum;
    }
    void feed(uint32_t s, uint32_t n)
    {
        const int32_t* l = px_[s][0];
        const int32_t* r = px_[s][channels_ > 1];
        if (bpeak_[s] <= kCeil && clean()) {
            uint64_t from = std::max<uint64_t>(fed_, 2 * kAhead - 2) - (2 * kAhead - 2);
            fed_ += n;
            for (uint64_t j = from, end = std::max<uint64_t>(fed_, 2 * kAhead - 2) - (2 * kAhead - 2); j < end;) {
                uint64_t stop = std::min<uint64_t>(end, (j / kBlock + 1) * kBlock);
                std::fill(pg_[(j / kBlock) & 1] + j % kBlock, pg_[(j / kBlock) & 1] + (stop - 1) % kBlock + 1, kUnity);
                j = stop;
            }
            qn_ = 0;
            return;
        }
        run(l, r, n);
    }
    void produce()
    {
        uint32_t s = uint32_t(kb_) & 1;
        if (!pf_)
            lim_[s] = bpeak_[s] = 0;
        bool more = true;
        while (pf_ < kBlock) {
            if (prod_ >= length_) {
                more = false;
                break;
            }
            if (skip_ && at_ < fill_) {
                uint32_t k = std::min(skip_, fill_ - at_);
                at_ += k;
                skip_ -= k;
                continue;
            }
            if (skip_ || at_ + step_ > fill_) {
                if (!refill()) {
                    more = false;
                    break;
                }
                continue;
            }
            uint32_t n = uint32_t(std::min<uint64_t>(std::min<uint64_t>(kBlock - pf_, (fill_ - at_) / step_),
                                                     length_ - prod_));
            for (uint32_t c = 0; c < channels_; c++)
                bpeak_[s] = std::max(bpeak_[s], filter(w_[c].data() + at_ + step_ - 1,
                                                       r_[c].data() + at_ + step_ - taps_, n, px_[s][c] + pf_));
            if (probe_)
                probe_->frames(px_[s][0] + pf_, px_[s][channels_ > 1] + pf_, n);
            at_ += n * step_;
            pf_ += n;
            prod_ += n;
        }
        if (pf_ == kBlock || (!more && pf_)) {
            feed(s, pf_);
            pn_[s] = pf_;
            kb_++;
            pf_ = 0;
        }
        if (!more) {
            run(kQuiet, kQuiet, kAhead - 1);
            end_ = true;
        }
    }
    bool ready()
    {
        for (;;) {
            if (eb_ + 1 < kb_ || (end_ && eb_ < kb_))
                return true;
            if (end_)
                return false;
            produce();
        }
    }
    void emit(uint32_t s, int32_t* d)
    {
        uint32_t n = pn_[s], ch = channels_;
        if (!lim_[s]) {
            for (uint32_t c = 0; c < ch; c++) {
                const int32_t* x = px_[s][c];
                for (uint32_t i = 0; i < n; i++)
                    d[size_t(i) * ch + c] = int32_t(uint32_t(x[i]) << 8);
            }
            return;
        }
        const int32_t* g = pg_[s];
        for (uint32_t c = 0; c < ch; c++) {
            const int32_t* x = px_[s][c];
            for (uint32_t i = 0; i < n; i++) {
                d[size_t(i) * ch + c] = int32_t(uint32_t(int32_t((int64_t(x[i]) * g[i]) >> 30)) << 8);
            }
        }
    }
    void pack(const uint8_t* q, uint32_t n, int32_t* d)
    {
        for (uint32_t i = 0; i < n; i++, q += 2, d += channels_)
            *d = int32_t(uint32_t(q[0]) << 16 | uint32_t(q[1]) << 8);
    }
    bool start(uint64_t byte)
    {
        pos_ = byte;
        fill_ = at_ = taps_ - 1;
        skip_ = 0;
        out_ = 0;
        prod_ = 0;
        drop_ = 0;
        if (!dop_)
            limit_reset();
        blk_ok_ = false;
        run_[0] = run_[1] = 0;
        runv_[0] = runv_[1] = kSilence;
        if (dsf_) {
            uint64_t set = byte / block_;
            within_ = uint32_t(byte % block_);
            return src_->seek(int64_t(data_ + set * block_ * channels_));
        }
        return src_->seek(int64_t(data_ + byte * channels_));
    }
    bool refill()
    {
        uint32_t keep = taps_ - 1;
        uint32_t used = at_ - keep;
        for (uint32_t c = 0; c < 2; c++) {
            memmove(w_[c].data(), w_[c].data() + used, keep + (fill_ - at_));
            memmove(r_[c].data(), r_[c].data() + used, keep + (fill_ - at_));
        }
        fill_ -= used;
        at_ = keep;
        uint64_t left = bytes_ > pos_ ? bytes_ - pos_ : 0;
        if (!left)
            return false;
        uint32_t room = uint32_t(w_[0].size()) - fill_;
        uint32_t m = 0;
        if (dsf_) {
            if (blk_.size() != size_t(block_) * channels_)
                blk_.resize(size_t(block_) * channels_);
            if (blk_at_ >= block_ || !blk_ok_) {
                int64_t want = int64_t(blk_.size()), got = 0;
                while (got < want) {
                    int64_t r = src_->read(blk_.data() + got, want - got);
                    if (r <= 0)
                        break;
                    got += r;
                }
                if (got < int64_t(block_) * (channels_ - 1) + 1)
                    return false;
                blk_at_ = within_;
                within_ = 0;
                blk_ok_ = true;
            }
            m = uint32_t(std::min<uint64_t>(std::min<uint64_t>(room, block_ - blk_at_), left));
            for (uint32_t c = 0; c < channels_; c++) {
                const uint8_t* s = blk_.data() + size_t(c) * block_ + blk_at_;
                uint8_t* d = (lsb_ ? r_ : w_)[c].data() + fill_;
                uint8_t* e = (lsb_ ? w_ : r_)[c].data() + fill_;
                for (uint32_t i = 0; i < m; i++) {
                    d[i] = s[i];
                    e[i] = rev_[s[i]];
                }
            }
            blk_at_ += m;
        } else {
            m = uint32_t(std::min<uint64_t>(room, left));
            raw_.resize(size_t(m) * channels_);
            int64_t got = 0, want = int64_t(raw_.size());
            while (got < want) {
                int64_t r = src_->read(raw_.data() + got, want - got);
                if (r <= 0)
                    break;
                got += r;
            }
            m = uint32_t(got / channels_);
            if (!m)
                return false;
            for (uint32_t c = 0; c < channels_; c++)
                for (uint32_t i = 0; i < m; i++) {
                    uint8_t v = raw_[size_t(i) * channels_ + c];
                    w_[c][fill_ + i] = v;
                    r_[c][fill_ + i] = rev_[v];
                }
        }
        for (uint32_t c = 0; c < channels_; c++)
            idle(c, fill_, m);
        fill_ += m;
        pos_ += m;
        return true;
    }
    void idle(uint32_t c, uint32_t at, uint32_t m)
    {
        uint8_t* w = w_[c].data() + at;
        uint8_t* r = r_[c].data() + at;
        for (uint32_t i = 0; i < m; i++) {
            uint8_t v = w[i];
            bool flat = v == 0x00 || v == 0xff;
            run_[c] = flat && v == runv_[c] ? run_[c] + 1 : flat;
            runv_[c] = v;
            if (run_[c] >= kIdleRun) {
                w[i] = kSilence;
                r[i] = rev_[kSilence];
            }
        }
    }

    Source* src_ = nullptr;
    DsdProbe* probe_ = nullptr;
    bool dsf_ = false, lsb_ = false, blk_ok_ = false, want_dop_ = false, dop_ = false;
    uint32_t channels_ = 0, dsd_rate_ = 0, block_ = 0, k_ = 0, step_ = 0, taps_ = 0;
    uint64_t data_ = 0, bytes_ = 0, pos_ = 0, out_ = 0;
    uint32_t fill_ = 0, at_ = 0, skip_ = 0, within_ = 0, blk_at_ = 0, run_[2] = {0, 0};
    uint8_t runv_[2] = {kSilence, kSilence};
    std::vector<int32_t> table_;
    int32_t acc_[kBlock];
    int32_t px_[2][2][kBlock], pg_[2][kBlock], m_[kAhead], ob_[2 * kBlock];
    uint32_t pn_[2] = {0, 0}, lim_[2] = {0, 0}, pf_ = 0, on_ = 0, oat_ = 0, hold_ = 0, qh_ = 0, qn_ = 0;
    int32_t rise_ = 0, g_ = kUnity, bpeak_[2] = {0, 0}, mp_ = 0, mg_ = kUnity;
    int64_t msum_ = 0;
    uint64_t prod_ = 0, drop_ = 0, roll_ = 0, fed_ = 0, kb_ = 0, eb_ = 0;
    bool end_ = false;
    std::vector<uint32_t> qi_;
    std::vector<int32_t> qv_;
    std::vector<uint8_t> w_[2], r_[2], blk_, raw_;
    struct Rev {
        uint8_t v[256];
        Rev()
        {
            for (int i = 0; i < 256; i++)
                v[i] = reverse(uint8_t(i));
        }
        uint8_t operator[](uint8_t i) const { return v[i]; }
    } rev_;
};

}

std::unique_ptr<Decoder> make_dsd(bool dop, DsdProbe* probe)
{
    return std::unique_ptr<Decoder>(new DsdDecoder(dop, probe));
}

}

#include "eqstore.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <iterator>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>
#include <unordered_set>

#include "../board/board.h"
#include "../core/log.h"
#include "../core/logevent.h"
#include "../lib/chglog.h"
#include "../lib/persist.h"
#include "../lib/scan.h"
#include "../lib/taken.h"
#include "../lib/took.h"
#include "../lib/util.h"
#include "prefs.h"
#include "tokens.h"

namespace fd {

namespace {

constexpr size_t kTakenOver = 1u << 16;

bool eq_logged(const std::string& rel)
{
    size_t dot = rel.rfind('.');
    bool old = dot != std::string::npos && dot >= 4 && rel.compare(dot - 4, 4, ".old") == 0;
    return !old && rel != "eqear.ini" && rel.compare(0, 7, "eq-ear/") != 0;
}

bool file_is(const std::string& path, const void* data, size_t n)
{
    std::vector<uint8_t> b;
    return read_file(path, b, n + 1) && b.size() == n && (!n || memcmp(b.data(), data, n) == 0);
}

bool refuse(EqRefusal* why, EqRefusal r)
{
    if (why)
        *why = r;
    return false;
}

constexpr int kPreampMin = (tok::eq_preampMin * 10) >> 16, kPreampMax = (tok::eq_preampMax * 10) >> 16;
constexpr int kGainMin = kEqGainMin10, kGainMax = kEqGainMax10;
constexpr int kQMin = (tok::eq_qMin * 100 + 32768) >> 16, kQMax = (tok::eq_qMax * 100) >> 16;
constexpr int64_t kDelay = tok::settings_writeDelay >> 16;
const char* kOutNames[kEqOutputs] = {"headphones", "bluetooth"};
const fa::BandType kTypes[] = {fa::BandType::Off, fa::BandType::Peak, fa::BandType::LowShelf, fa::BandType::HighShelf};
const char* kTypeKeys[] = {"off", "peak", "lowshelf", "highshelf"};
const char* kPresets[] = {"off", "flat", "custom"};
constexpr int kGraphicQ = 92;

std::string lower(std::string s)
{
    for (char& c : s)
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
    return s;
}

int type_index(fa::BandType t)
{
    for (int i = 0; i < 4; i++)
        if (kTypes[i] == t)
            return i;
    return 0;
}

int snap(int v, int step, int delta)
{
    int base = v >= 0 ? v / step : -((-v + step - 1) / step);
    if (delta > 0)
        return (base + 1) * step;
    int up = v >= 0 ? (v + step - 1) / step : -((-v) / step);
    return (up - 1) * step;
}

bool parse_fixed(const std::string& s, int digits, int64_t& out)
{
    size_t i = 0;
    bool neg = false;
    if (i < s.size() && (s[i] == '-' || s[i] == '+'))
        neg = s[i++] == '-';
    int64_t v = 0;
    int frac = -1;
    bool any = false;
    for (; i < s.size(); i++) {
        char c = s[i];
        if (c == '.' && frac < 0) {
            frac = 0;
            continue;
        }
        if (c < '0' || c > '9')
            return false;
        any = true;
        if (frac >= digits) {
            if (frac == digits && c >= '5')
                v++;
            frac++;
            continue;
        }
        v = v * 10 + (c - '0');
        if (frac >= 0)
            frac++;
    }
    if (!any || v > (int64_t)1 << 40)
        return false;
    for (int k = frac < 0 ? 0 : std::min(frac, digits); k < digits; k++)
        v *= 10;
    out = neg ? -v : v;
    return true;
}

std::string fixed_text(int64_t v, int digits)
{
    bool neg = v < 0;
    int64_t a = neg ? -v : v;
    int64_t div = 1;
    for (int i = 0; i < digits; i++)
        div *= 10;
    std::string f = std::to_string(a % div);
    while ((int)f.size() < digits)
        f = "0" + f;
    return (neg ? "-" : "") + std::to_string(a / div) + (digits ? "." + f : "");
}

bool digit(char c) { return c >= '0' && c <= '9'; }

char fold(char c) { return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c; }

std::string name_key(const std::string& n)
{
    std::string out;
    for (size_t i = 0; i < n.size();) {
        if (!digit(n[i])) {
            out += fold(n[i++]);
            continue;
        }
        size_t e = i;
        while (e < n.size() && digit(n[e]))
            e++;
        while (i + 1 < e && n[i] == '0')
            i++;
        out.append(n, i, e - i);
        i = e;
    }
    return out;
}

std::string strip_ext(const std::string& path, const char* ext)
{
    std::string n = base_of(path);
    size_t k = strlen(ext);
    if (n.size() > k && lower(n.substr(n.size() - k)) == ext)
        n.resize(n.size() - k);
    return n;
}

std::vector<std::string> sorted_names(const std::string& dir, const char* ext)
{
    std::vector<std::string> names;
    if (DIR* dp = opendir(dir.c_str())) {
        while (dirent* e = readdir(dp)) {
            std::string n = e->d_name;
            if (n[0] != '.' && n.size() > 4 && lower(n.substr(n.size() - 4)) == ext)
                names.push_back(n);
        }
        closedir(dp);
    }
    std::sort(names.begin(), names.end(), eq_name_less);
    return names;
}

int grid_near(int32_t milli_hz, int delta)
{
    if (delta > 0) {
        for (int g = 0; g < kEqGrid; g++)
            if (eq_grid_milli_hz(g) > milli_hz)
                return g;
        return kEqGrid - 1;
    }
    for (int g = kEqGrid - 1; g >= 0; g--)
        if (eq_grid_milli_hz(g) < milli_hz)
            return g;
    return 0;
}

std::string rate_text(uint32_t rate)
{
    std::string s = std::to_string(rate / 1000);
    if (rate % 1000)
        s += "." + std::to_string(rate % 1000 / 100);
    return s + " khz";
}

std::string eq_cap_text(uint32_t cap)
{
    if (int d = fa::eq_cap_dsd(cap))
        return "dsd" + std::to_string(32 << d);
    return rate_text(fa::eq_cap_rate(cap));
}

}

int32_t eq_grid_milli_hz(int index)
{
    static const int64_t kSixth[6] = {65536, 73562, 82570, 92682, 104032, 116772};
    if (index <= 0)
        return (int32_t)((int64_t)tok::eq_freqMin * 1000 >> 16);
    if (index >= kEqGrid - 1)
        return (int32_t)((int64_t)tok::eq_freqMax * 1000 >> 16);
    int k = index - 34;
    int oct = k >= 0 ? k / 6 : -((-k + 5) / 6);
    int64_t v = 1000000LL * kSixth[k - oct * 6];
    v = oct >= 0 ? v << oct : (v + ((int64_t)1 << (-oct - 1))) >> -oct;
    return (int32_t)((v + 32768) >> 16);
}

bool EqProfileI::operator==(const EqProfileI& o) const
{
    if (preamp10 != o.preamp10 || count != o.count)
        return false;
    for (int i = 0; i < count; i++) {
        const EqBandI &x = bands[i], &y = o.bands[i];
        if (x.type != y.type || x.grid != y.grid || x.milli_hz != y.milli_hz || x.gain10 != y.gain10 || x.q100 != y.q100)
            return false;
    }
    return true;
}

EqProfileI eq_flat()
{
    EqProfileI p;
    for (int i = 0; i < fa::kEqStageBands; i++) {
        p.bands[i].type = fa::BandType::Peak;
        p.bands[i].grid = 4 + 6 * i;
        p.bands[i].milli_hz = eq_grid_milli_hz(p.bands[i].grid);
        p.bands[i].gain10 = 0;
        p.bands[i].q100 = 140;
    }
    return p;
}

EqProfileI eq_fresh()
{
    EqProfileI p = eq_flat();
    p.bands[0].grid = 34;
    p.bands[0].milli_hz = eq_grid_milli_hz(34);
    p.count = 1;
    return p;
}

bool eq_same_sound(const EqProfileI& a, const EqProfileI& b)
{
    fa::EqProfile x = eq_to(a), y = eq_to(b);
    if (x.preamp != y.preamp || x.auto_preamp != y.auto_preamp)
        return false;
    for (int i = 0; i < fa::kEqStageBands; i++) {
        const fa::EqBand &u = x.bands[i], &v = y.bands[i];
        if (u.type != v.type || (u.type != fa::BandType::Off && (u.freq != v.freq || u.gain != v.gain || u.q != v.q)))
            return false;
    }
    return true;
}

bool eq_in_range(const EqProfileI& p)
{
    if (p.preamp10 < kPreampMin || p.preamp10 > kPreampMax || p.count < 1 || p.count > fa::kEqStageBands)
        return false;
    for (int i = 0; i < p.count; i++) {
        const EqBandI& b = p.bands[i];
        if (b.grid < -1 || b.grid >= kEqGrid || b.milli_hz < eq_grid_milli_hz(0) ||
            b.milli_hz > eq_grid_milli_hz(kEqGrid - 1) || (b.grid >= 0 && b.milli_hz != eq_grid_milli_hz(b.grid)) ||
            b.gain10 < kGainMin || b.gain10 > kGainMax || b.q100 < kQMin || b.q100 > kQMax)
            return false;
    }
    return true;
}

bool eq_graphic_in_range(const int gains[fa::kEqStageBands])
{
    return std::all_of(gains, gains + fa::kEqStageBands, [](int g) { return g >= kGainMin && g <= kGainMax; });
}

const char* eq_output_key(int out) { return kOutNames[out]; }

EqProfileI eq_from(const fa::EqProfile& p)
{
    EqProfileI out;
    auto r = [](double v, double k) { return (int)(v * k + (v < 0 ? -0.5 : 0.5)); };
    out.preamp10 = std::clamp(r(p.preamp, 10), kPreampMin, kPreampMax);
    for (int i = 0; i < fa::kEqStageBands; i++) {
        const fa::EqBand& b = p.bands[i];
        EqBandI& o = out.bands[i];
        o.type = b.type;
        o.grid = -1;
        o.milli_hz = (int32_t)std::clamp<int64_t>((int64_t)(b.freq * 1000 + 0.5), eq_grid_milli_hz(0),
                                                    eq_grid_milli_hz(kEqGrid - 1));
        o.gain10 = std::clamp(r(b.gain, 10), kGainMin, kGainMax);
        o.q100 = std::clamp(r(b.q, 100), kQMin, kQMax);
    }
    out.count = std::clamp(p.count, 1, fa::kEqStageBands);
    out.auto_preamp = p.auto_preamp;
    return out;
}

fa::EqProfile eq_to(const EqProfileI& p)
{
    fa::EqProfile out;
    out.preamp = p.preamp10 / 10.0;
    out.auto_preamp = p.auto_preamp;
    for (int i = 0; i < fa::kEqStageBands; i++) {
        const EqBandI& b = p.bands[i];
        out.bands[i].type = i < p.count ? b.type : fa::BandType::Off;
        out.bands[i].freq = b.milli_hz / 1000.0;
        out.bands[i].gain = b.gain10 / 10.0;
        out.bands[i].q = b.q100 / 100.0;
    }
    return out;
}

std::string eq_custom_text(const EqProfileI& p)
{
    std::string s = "[General]\npreamp=" + fixed_text(p.preamp10, 1) + "\nbands=" + std::to_string(p.count) + "\n";
    for (int i = 0; i < p.count; i++) {
        const EqBandI& b = p.bands[i];
        s += "[band" + std::to_string(i + 1) + "]\ntype=" + kTypeKeys[type_index(b.type)] + "\n";
        s += b.grid >= 0 ? "freqIndex=" + std::to_string(b.grid) + "\n" : "freq=" + fixed_text(b.milli_hz, 3) + "\n";
        s += "gain=" + fixed_text(b.gain10, 1) + "\nq=" + fixed_text(b.q100, 2) + "\n";
    }
    return s;
}

std::string eq_autoeq_text(const EqProfileI& p)
{
    static const char* kKinds[] = {"", "PK", "LSC", "HSC"};
    std::string s = "Preamp: " + fixed_text(p.preamp10, 1) + " dB\n";
    for (int i = 0; i < p.count; i++) {
        const EqBandI& b = p.bands[i];
        s += "Filter " + std::to_string(i + 1) + ": ";
        if (b.type == fa::BandType::Off)
            s += "OFF\n";
        else
            s += std::string("ON ") + kKinds[type_index(b.type)] + " Fc " + fixed_text(b.milli_hz, 3) + " Hz Gain " +
                 fixed_text(b.gain10, 1) + " dB Q " + fixed_text(b.q100, 2) + "\n";
    }
    return s;
}

bool eq_name_ok(const std::string& name)
{
    if (name.empty() || name.size() > 64 || !utf8_valid(name.data(), name.size()) || name.front() == ' ' ||
        name.back() == ' ' || name.front() == '.')
        return false;
    for (unsigned char c : name)
        if (c < 0x20 || c == 0x7f || c == '/')
            return false;
    for (const std::string& tail : {std::string(" ParametricEQ"), std::string(" GraphicEQ")})
        if (name.size() >= tail.size() && name.compare(name.size() - tail.size(), tail.size(), tail) == 0)
            return false;
    std::string l = lower(name);
    return l != "off" && l != "flat" && l != "custom";
}

bool eq_name_less(const std::string& a, const std::string& b)
{
    size_t i = 0, j = 0;
    while (i < a.size() && j < b.size()) {
        if (digit(a[i]) && digit(b[j])) {
            size_t ie = i, je = j;
            while (ie < a.size() && digit(a[ie]))
                ie++;
            while (je < b.size() && digit(b[je]))
                je++;
            while (i + 1 < ie && a[i] == '0')
                i++;
            while (j + 1 < je && b[j] == '0')
                j++;
            if (ie - i != je - j)
                return ie - i < je - j;
            int c = a.compare(i, ie - i, b, j, je - j);
            if (c)
                return c < 0;
            i = ie;
            j = je;
            continue;
        }
        char x = fold(a[i]), y = fold(b[j]);
        if (x != y)
            return (unsigned char)x < (unsigned char)y;
        i++;
        j++;
    }
    if (a.size() - i != b.size() - j)
        return a.size() - i < b.size() - j;
    return a < b;
}

bool eq_parse_custom(const std::string& text, EqProfileI& out)
{
    EqProfileI p = eq_flat();
    int band = -2, count = 0;
    bool any = false;
    size_t a = 0;
    while (a < text.size()) {
        size_t b = text.find('\n', a);
        std::string line = trim(std::string_view(text).substr(a, b == std::string::npos ? std::string::npos : b - a));
        a = b == std::string::npos ? text.size() : b + 1;
        if (line.empty())
            continue;
        if (line[0] == '[') {
            std::string sec = lower(line);
            band = sec == "[general]" ? -1 : -2;
            if (sec.compare(0, 5, "[band") == 0) {
                int n = atoi(sec.c_str() + 5);
                band = n >= 1 && n <= fa::kEqStageBands ? n - 1 : -2;
            }
            continue;
        }
        size_t eq = line.find('=');
        if (eq == std::string::npos || band == -2)
            continue;
        std::string k = lower(trim(std::string_view(line).substr(0, eq))), v = trim(std::string_view(line).substr(eq + 1));
        int64_t n;
        if (band == -1) {
            if (k == "preamp" && parse_fixed(v, 1, n)) {
                p.preamp10 = (int)std::clamp<int64_t>(n, kPreampMin, kPreampMax);
                any = true;
            } else if (k == "bands" && parse_fixed(v, 0, n) && n >= 1 && n <= fa::kEqStageBands) {
                count = (int)n;
            }
            continue;
        }
        EqBandI& bd = p.bands[band];
        if (k == "type") {
            for (int i = 0; i < 4; i++)
                if (lower(v) == kTypeKeys[i])
                    bd.type = kTypes[i];
        } else if (k == "freqindex" && parse_fixed(v, 0, n) && n >= 0 && n < kEqGrid) {
            bd.grid = (int)n;
            bd.milli_hz = eq_grid_milli_hz(bd.grid);
        } else if (k == "freq" && parse_fixed(v, 3, n)) {
            bd.grid = -1;
            bd.milli_hz = (int32_t)std::clamp<int64_t>(n, eq_grid_milli_hz(0), eq_grid_milli_hz(kEqGrid - 1));
        } else if (k == "gain" && parse_fixed(v, 1, n)) {
            bd.gain10 = (int)std::clamp<int64_t>(n, kGainMin, kGainMax);
        } else if (k == "q" && parse_fixed(v, 2, n)) {
            bd.q100 = (int)std::clamp<int64_t>(n, kQMin, kQMax);
        } else {
            continue;
        }
        any = true;
    }
    if (!any)
        return false;
    if (!count) {
        count = 1;
        for (int i = 0; i < fa::kEqStageBands; i++)
            if (p.bands[i].type != fa::BandType::Off && p.bands[i].gain10 != 0)
                count = i + 1;
    }
    p.count = count;
    out = p;
    return true;
}

std::string eq_freq_text(int32_t milli_hz, int grid)
{
    int64_t hz = ((int64_t)milli_hz + 500) / 1000;
    if (hz < 1000 || (grid < 0 && hz % 100))
        return std::to_string(hz) + " hz";
    int64_t d = ((int64_t)milli_hz + 50000) / 100000;
    return std::to_string(d / 10) + (d % 10 ? "." + std::to_string(d % 10) : "") + " khz";
}

std::string eq_entry_text(EqField f, int value)
{
    if (f == EqField::Freq)
        return std::to_string(((int64_t)value + 500) / 1000);
    return fixed_text(value, f == EqField::Q ? 2 : 1);
}

bool eq_parse(EqField f, bool preamp, const std::string& text, int& value)
{
    int digits = f == EqField::Q ? 2 : f == EqField::Gain ? 1 : 0;
    size_t dot = text.find('.');
    int64_t v = 0;
    if (f == EqField::Type || text.empty() || text[0] == '+' || (text[0] == '-' && f != EqField::Gain) ||
        (dot != std::string::npos && (int)(text.size() - dot - 1) > digits) || !parse_fixed(text, digits, v))
        return false;
    int64_t lo = f == EqField::Freq ? eq_grid_milli_hz(0) / 1000 : f == EqField::Q ? kQMin : preamp ? kPreampMin : kGainMin;
    int64_t hi = f == EqField::Freq ? eq_grid_milli_hz(kEqGrid - 1) / 1000
                 : f == EqField::Q  ? kQMax
                 : preamp           ? kPreampMax
                                    : kGainMax;
    if (v < lo || v > hi)
        return false;
    value = (int)(f == EqField::Freq ? v * 1000 : v);
    return true;
}

std::string eq_range_text(EqField f, bool preamp)
{
    auto num = [](int64_t v, int digits) {
        std::string s = fixed_text(v, digits);
        if (digits) {
            while (s.back() == '0')
                s.pop_back();
            if (s.back() == '.')
                s.pop_back();
        }
        return s;
    };
    if (f == EqField::Freq)
        return num(eq_grid_milli_hz(0) / 1000, 0) + " to " + num(eq_grid_milli_hz(kEqGrid - 1) / 1000, 0) + " hz";
    if (f == EqField::Q)
        return num(kQMin, 2) + " to " + num(kQMax, 2);
    int lo = preamp ? kPreampMin : kGainMin, hi = preamp ? kPreampMax : kGainMax;
    return num(lo, 1) + " to " + (hi > 0 ? "+" : "") + num(hi, 1) + " db";
}

bool eq_at_end(EqField f, bool preamp, int value, int dir)
{
    int lo = 0, hi = 0;
    if (f == EqField::Freq) {
        lo = eq_grid_milli_hz(0);
        hi = eq_grid_milli_hz(kEqGrid - 1);
    } else if (f == EqField::Q) {
        lo = kQMin;
        hi = kQMax;
    } else {
        lo = preamp ? kPreampMin : kGainMin;
        hi = preamp ? kPreampMax : kGainMax;
    }
    return dir > 0 ? value >= hi : value <= lo;
}

int eq_units(EqField f, bool preamp, int value, int n)
{
    if (!n)
        return value;
    int d = n > 0 ? 1 : -1, a = n * d;
    if (f == EqField::Freq) {
        int g = -1;
        for (int i = 0; i < kEqGrid && g < 0; i++)
            if (eq_grid_milli_hz(i) == value)
                g = i;
        if (g < 0) {
            g = grid_near(value, d);
            a--;
        }
        return eq_grid_milli_hz(std::clamp(g + d * a, 0, kEqGrid - 1));
    }
    int step = f == EqField::Q ? 10 : 1;
    int lo = f == EqField::Q ? kQMin : preamp ? kPreampMin : kGainMin;
    int hi = f == EqField::Q ? kQMax : preamp ? kPreampMax : kGainMax;
    return std::clamp(snap(value, step, d) + d * (a - 1) * step, lo, hi);
}

std::string eq_gain_text(int gain10, bool plus) { return (plus && gain10 > 0 ? "+" : "") + fixed_text(gain10, 1) + " db"; }

std::string eq_q_text(int q100) { return fixed_text(q100, 2); }

std::string eq_type_text(fa::BandType t, bool shortform)
{
    static const char* kShort[] = {"off", "pk", "ls", "hs"};
    static const char* kLong[] = {"off", "peak", "low shelf", "high shelf"};
    return (shortform ? kShort : kLong)[type_index(t)];
}

std::string eq_band_text(const EqBandI& b)
{
    if (b.type == fa::BandType::Off)
        return "off";
    return eq_type_text(b.type, true) + " " + eq_freq_text(b.milli_hz, b.grid) + " " + eq_gain_text(b.gain10, true) + " q " +
           eq_q_text(b.q100);
}

std::string eq_source_name(const std::string& path)
{
    std::string n = base_of(path);
    if (n.size() > 4 && lower(n.substr(n.size() - 4)) == ".txt")
        n.resize(n.size() - 4);
    const std::string tail = " ParametricEQ";
    if (n.size() > tail.size() && n.compare(n.size() - tail.size(), tail.size(), tail) == 0)
        n.resize(n.size() - tail.size());
    return n;
}

std::string eq_import_name(const std::string& path)
{
    std::string n = base_of(path);
    if (n.size() > 4 && lower(n.substr(n.size() - 4)) == ".txt")
        n.resize(n.size() - 4);
    const std::string tail = " GraphicEQ";
    if (n.size() > tail.size() && n.compare(n.size() - tail.size(), tail.size(), tail) == 0)
        n.resize(n.size() - tail.size());
    return n;
}

EqProfileI eq_graphic(const int gains[fa::kEqStageBands])
{
    EqProfileI p = eq_flat();
    for (int i = 0; i < fa::kEqStageBands; i++) {
        p.bands[i].type = fa::BandType::MatchedPeak;
        p.bands[i].q100 = kGraphicQ;
        p.bands[i].gain10 = gains[i];
    }
    double peak = fa::eq_boost_peak(eq_to(p));
    p.preamp10 = peak > 0 ? -(int)std::ceil((peak + 0.05) * 10) : 0;
    p.auto_preamp = true;
    return p;
}

std::string eq_graphic_text(const int gains[fa::kEqStageBands])
{
    std::string s = "[General]\n";
    for (int i = 0; i < fa::kEqStageBands; i++)
        s += "gain" + std::to_string(i + 1) + "=" + fixed_text(gains[i], 1) + "\n";
    return s;
}

bool eq_parse_graphic(const std::string& text, int out[fa::kEqStageBands])
{
    int g[fa::kEqStageBands] = {};
    bool general = false, any = false;
    size_t a = 0;
    while (a < text.size()) {
        size_t b = text.find('\n', a);
        std::string line = trim(std::string_view(text).substr(a, b == std::string::npos ? std::string::npos : b - a));
        a = b == std::string::npos ? text.size() : b + 1;
        if (line.empty())
            continue;
        if (line[0] == '[') {
            general = lower(line) == "[general]";
            continue;
        }
        size_t eq = line.find('=');
        if (eq == std::string::npos || !general)
            continue;
        std::string k = lower(trim(std::string_view(line).substr(0, eq))), v = trim(std::string_view(line).substr(eq + 1));
        int n = k.compare(0, 4, "gain") == 0 ? atoi(k.c_str() + 4) : 0;
        int64_t x;
        if (n >= 1 && n <= fa::kEqStageBands && k == "gain" + std::to_string(n) && parse_fixed(v, 1, x)) {
            g[n - 1] = (int)std::clamp<int64_t>(x, kGainMin, kGainMax);
            any = true;
        }
    }
    if (!any)
        return false;
    std::copy(g, g + fa::kEqStageBands, out);
    return true;
}

uint64_t EqStore::put_file(const std::string& path, std::vector<uint8_t> b, LogBy by)
{
    uint64_t size = b.size();
    uint32_t crc = crc32(b.data(), b.size());
    uint64_t seq = persist_->write(path, std::move(b), "", board::kDataMode);
    log_file(path, false, size, crc, by);
    return seq;
}

uint64_t EqStore::drop_file(const std::string& path, const std::string& keep, LogBy by)
{
    uint64_t seq = persist_->remove(path, keep);
    log_file(path, true, 0, 0, by);
    return seq;
}

void EqStore::log_file(const std::string& path, bool gone, uint64_t size, uint32_t crc, LogBy by)
{
    if (!log_ || path.compare(0, dir_.size() + 1, dir_ + "/") != 0 || !eq_logged(path.substr(dir_.size() + 1)))
        return;
    LogItem it;
    it.name = path.substr(dir_.size() + 1);
    it.flags = gone ? kLogGone : 0;
    it.size = size;
    it.crc = crc;
    LogKind kind = it.name.compare(0, 3, "eq/") == 0 ? LogKind::Preset : LogKind::EqFile;
    ChgLog* log = log_;
    persist_->call(path, [log, kind, it, path, by, gone] {
        struct stat st;
        std::vector<uint8_t> b;
        if (gone) {
            LogRec cur;
            LogEntry e;
            if (lstat(path.c_str(), &st) == 0 || errno != ENOENT || !log->find(0, kind, hash64(it.name), cur) ||
                cur.tomb || !log_parse(cur.entry, e) || (e.item.flags & kLogGone))
                return;
        } else if (!read_file(path, b, it.size + 1) || b.size() != it.size || crc32(b.data(), b.size()) != it.crc) {
            return;
        }
        LogProv pv;
        pv.by_kind = by;
        log->change(0, kind, hash64(it.name), it, pv);
    }, {});
}

void eq_finds(ChgLog& log, const std::string& data_dir)
{
    std::vector<std::pair<LogKind, std::string>> files;
    bool listed[2] = {true, true}, compared[2] = {true, true};
    auto at = [](LogKind kind) { return kind == LogKind::Preset ? 0 : 1; };
    auto list = [&](LogKind kind, const std::string& rel, bool top) {
        DIR* d = opendir((data_dir + (rel.empty() ? "" : "/" + rel)).c_str());
        if (!d) {
            if (errno != ENOENT)
                listed[at(kind)] = false;
            return;
        }
        errno = 0;
        while (dirent* e = readdir(d)) {
            std::string n = e->d_name;
            bool ini = n.size() > 4 && n.compare(n.size() - 4, 4, ".ini") == 0;
            bool txt = n.size() > 4 && n.compare(n.size() - 4, 4, ".txt") == 0;
            std::string r = rel.empty() ? n : rel + "/" + n;
            bool want = top ? n.compare(0, 2, "eq") == 0 && ini : ini || (txt && kind == LogKind::Preset);
            if (n[0] == '.' || !want || !eq_logged(r))
                continue;
            files.push_back({kind, r});
            errno = 0;
        }
        if (errno)
            listed[at(kind)] = false;
        closedir(d);
    };
    list(LogKind::EqFile, "", true);
    list(LogKind::Preset, "eq", false);
    list(LogKind::Preset, "eq/graphic", false);
    std::unordered_set<uint64_t> seen;
    for (const auto& f : files) {
        std::vector<uint8_t> b;
        struct stat st;
        std::string path = data_dir + "/" + f.second;
        seen.insert(hash64(f.second));
        if (stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode) || !read_file(path, b, 1u << 20)) {
            compared[at(f.first)] = false;
            continue;
        }
        LogItem it;
        it.name = f.second;
        it.size = b.size();
        it.crc = crc32(b.data(), b.size());
        it.mtime = st.st_mtime;
        LogProv pv;
        pv.at = (int64_t)st.st_mtime * 1000;
        LogPut r = log.found(0, f.first, hash64(f.second), it, pv);
        if (r == LogPut::Full || r == LogPut::NotReady)
            compared[at(f.first)] = false;
    }
    for (LogKind kind : {LogKind::Preset, LogKind::EqFile}) {
        if (!listed[at(kind)])
            continue;
        std::vector<LogRec> gone;
        bool ok = log.scan(0, kind, [&](const LogRec& x) {
            LogEntry e;
            struct stat st;
            if (!seen.count(x.key) && !x.tomb && log_parse(x.entry, e) && !(e.item.flags & kLogGone) &&
                eq_logged(e.item.name) && lstat((data_dir + "/" + e.item.name).c_str(), &st) != 0 && errno == ENOENT)
                gone.push_back(x);
            return true;
        });
        LogItem it;
        it.flags = kLogGone;
        for (const LogRec& x : gone) {
            LogPut r = log.found(0, kind, x.key, it, LogProv{}, &x);
            if (r == LogPut::Full || r == LogPut::NotReady)
                compared[at(kind)] = false;
        }
        if (ok && compared[at(kind)])
            log.walked(0, kind);
    }
}

void EqStore::attach(Persist* p, const std::string& data_dir, const std::string& root)
{
    persist_ = p;
    dir_ = data_dir;
    root_ = root;
}

std::string EqStore::store_path(int out) const
{
    if (out < kEqOutputs)
        return dir_ + "/eq-" + kOutNames[out] + ".ini";
    if (own(out))
        return dir_ + "/eq-ear/" + headset_ + ".ini";
    return dir_ + "/eq-ear-" + kOutNames[out - kEqOutputs] + ".ini";
}

std::string EqStore::graphic_path(int out) const
{
    if (out < kEqOutputs)
        return dir_ + "/eq-graphic-" + kOutNames[out] + ".ini";
    if (own(out))
        return dir_ + "/eq-ear/" + headset_ + "-graphic.ini";
    return dir_ + "/eq-graphic-ear-" + kOutNames[out - kEqOutputs] + ".ini";
}

std::string eq_headset_id(const std::string& addr)
{
    std::string id;
    for (char c : addr) {
        if (c >= 'A' && c <= 'F')
            c = (char)(c - 'A' + 'a');
        if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))
            id += c;
        else if (c != ':')
            return "";
    }
    return id.size() == 12 ? id : "";
}

namespace {

bool read_custom(const std::string& path, EqProfileI& out)
{
    std::vector<uint8_t> in;
    if (read_file(path, in, 1u << 16) && eq_parse_custom(std::string(in.begin(), in.end()), out))
        return true;
    out = eq_fresh();
    return false;
}

void read_gains(const std::string& path, int out[fa::kEqStageBands])
{
    std::vector<uint8_t> in;
    if (!read_file(path, in, 1u << 16) || !eq_parse_graphic(std::string(in.begin(), in.end()), out))
        std::fill(out, out + fa::kEqStageBands, 0);
}

}

std::vector<std::pair<std::string, EqEar>> eq_parse_ear(const std::string& text)
{
    std::vector<std::pair<std::string, EqEar>> out;
    size_t at = 0;
    while (at < text.size()) {
        size_t nl = text.find('\n', at);
        std::string line = trim(std::string_view(text).substr(at, nl == std::string::npos ? std::string::npos : nl - at));
        at = nl == std::string::npos ? text.size() : nl + 1;
        if (line.size() > 2 && line.front() == '[' && line.back() == ']') {
            std::string name = line.substr(1, line.size() - 2);
            if (name == kOutNames[0] || name == kOutNames[1] || eq_headset_id(name) == name)
                out.push_back({name, EqEar{}});
            continue;
        }
        size_t eq = line.find('=');
        if (out.empty() || eq == std::string::npos)
            continue;
        std::string k = trim(std::string_view(line).substr(0, eq)), v = trim(std::string_view(line).substr(eq + 1));
        EqEar& e = out.back().second;
        if (k == "on" && (v == "on" || v == "off"))
            e.on = v == "on";
        else if (k == "mode" && (v == "graphic" || v == "parametric"))
            e.graphic = v == "graphic";
        else if (k == "key" && !v.empty())
            e.key = v;
        else if (k == "graphic" && !v.empty())
            e.preset = v;
    }
    return out;
}

std::string eq_ear_text(const std::vector<std::pair<std::string, EqEar>>& lines)
{
    std::string t;
    for (const auto& [name, e] : lines)
        t += "[" + name + "]\non=" + (e.on ? "on" : "off") + "\nmode=" + (e.graphic ? "graphic" : "parametric") +
             "\nkey=" + e.key + "\ngraphic=" + e.preset + "\n";
    return t;
}

void EqStore::load_ear()
{
    std::vector<uint8_t> in;
    std::vector<std::pair<std::string, EqEar>> lines;
    if (read_file(dir_ + "/eqear.ini", in, 1u << 16))
        lines = eq_parse_ear(std::string(in.begin(), in.end()));
    auto entry = [&](const std::string& name) {
        EqEar e;
        for (const auto& l : lines)
            if (l.first == name)
                e = l.second;
        bool ok = false;
        for (const char* k : kPresets)
            ok = ok || e.preset == k;
        if (!ok && e.preset.compare(0, dir_.size() + 12, dir_ + "/eq/graphic/") != 0)
            e.preset = "off";
        bool id = name != kOutNames[0] && name != kOutNames[1];
        read_custom(id ? dir_ + "/eq-ear/" + name + ".ini" : dir_ + "/eq-ear-" + name + ".ini", e.custom);
        read_gains(id ? dir_ + "/eq-ear/" + name + "-graphic.ini" : dir_ + "/eq-graphic-ear-" + name + ".ini", e.gains);
        return e;
    };
    put_ear(eq_correction_slot(0), entry(kOutNames[0]));
    bt_default_ = entry(kOutNames[1]);
    owns_.clear();
    for (const auto& l : lines)
        if (l.first != kOutNames[0] && l.first != kOutNames[1])
            owns_[l.first] = entry(l.first);
    headset_.clear();
    follow_ = false;
    put_ear(kEqSlots - 1, bt_default_);
    ear_dirty_ = false;
}

EqEar EqStore::ear_line(const std::string& name) const
{
    int bt = kEqSlots - 1;
    if (name == kOutNames[0])
        return ear_of(eq_correction_slot(0));
    if (name == kOutNames[1])
        return headset_.empty() ? ear_of(bt) : bt_default_;
    if (name == headset_ && own(bt))
        return ear_of(bt);
    auto it = owns_.find(name);
    return it != owns_.end() ? it->second : headset_.empty() ? ear_of(bt) : bt_default_;
}

void EqStore::apply_ear(const std::string& name, const EqEar& e, int64_t now)
{
    int bt = kEqSlots - 1, slot = -1;
    if (name == kOutNames[0]) {
        slot = eq_correction_slot(0);
    } else if (name == kOutNames[1]) {
        if (headset_.empty()) {
            slot = bt;
        } else {
            bt_default_ = e;
            if (persist_) {
                std::string a = eq_custom_text(e.custom), b = eq_graphic_text(e.gains);
                put_file(dir_ + "/eq-ear-bluetooth.ini", std::vector<uint8_t>(a.begin(), a.end()));
                put_file(dir_ + "/eq-graphic-ear-bluetooth.ini", std::vector<uint8_t>(b.begin(), b.end()));
            }
            if (following(bt))
                put_ear(bt, e);
        }
    } else if (name == headset_) {
        slot = bt;
        follow_ = false;
    } else {
        owns_[name] = e;
        if (persist_) {
            std::string a = eq_custom_text(e.custom), b = eq_graphic_text(e.gains);
            put_file(dir_ + "/eq-ear/" + name + ".ini", std::vector<uint8_t>(a.begin(), a.end()));
            put_file(dir_ + "/eq-ear/" + name + "-graphic.ini", std::vector<uint8_t>(b.begin(), b.end()));
        }
    }
    if (slot >= 0) {
        put_ear(slot, e);
        dirty_[slot] = gdirty_[slot] = true;
        dirty_by_[slot] = gdirty_by_[slot] = by_;
        changed_[slot] = gchanged_[slot] = now;
    }
    ear_changed(now);
    rev_++;
}

bool EqStore::ear_profile(const EqEar& e, EqProfileI& out) const
{
    if (e.graphic) {
        if (e.preset == "off")
            return false;
        int g[fa::kEqStageBands] = {};
        if (e.preset == "custom")
            std::copy(e.gains, e.gains + fa::kEqStageBands, g);
        else if (const EqGraphicSource* s = graphic_source(e.preset))
            std::copy(s->gains, s->gains + fa::kEqStageBands, g);
        else if (e.preset != "flat")
            return false;
        out = eq_graphic(g);
        return true;
    }
    if (e.key == "custom") {
        out = e.custom;
        return true;
    }
    const EqSource* s = source(e.key);
    if (!s)
        return false;
    out = s->profile;
    return true;
}

EqEar EqStore::ear_of(int out) const
{
    EqEar e;
    e.key = keys_[out];
    e.preset = presets_[out];
    e.graphic = graphic_[out];
    e.on = on_[out];
    e.custom = custom_[out];
    std::copy(gains_[out], gains_[out] + fa::kEqStageBands, e.gains);
    return e;
}

void EqStore::put_ear(int out, const EqEar& e)
{
    keys_[out] = e.key;
    presets_[out] = e.preset;
    graphic_[out] = e.graphic;
    on_[out] = e.on;
    custom_[out] = e.custom;
    std::copy(e.gains, e.gains + fa::kEqStageBands, gains_[out]);
    origin_[out].clear();
    gorigin_[out].clear();
    dirty_[out] = gdirty_[out] = false;
    forks_[out]++;
    regraph(out);
    rev_++;
}

std::string EqStore::ear_text() const { return eq_ear_text(ear_entries()); }

std::vector<std::pair<std::string, EqEar>> EqStore::ear_entries() const
{
    int bt = kEqSlots - 1;
    std::vector<std::pair<std::string, EqEar>> out{{kOutNames[0], ear_of(eq_correction_slot(0))},
                                                   {kOutNames[1], headset_.empty() ? ear_of(bt) : bt_default_}};
    std::map<std::string, EqEar> all = owns_;
    if (own(bt))
        all[headset_] = ear_of(bt);
    for (const auto& kv : all)
        out.push_back(kv);
    return out;
}

void EqStore::ear_changed(int64_t now)
{
    if (!ear_dirty_)
        ear_at_ = now;
    ear_dirty_ = true;
}

void EqStore::save_slot(int out)
{
    if (dirty_[out] && persist_ && (keep_seq(out, false) || stashed(out, false))) {
        park(out, false, store_path(out), false);
    } else if (dirty_[out] && persist_) {
        std::string t = eq_custom_text(custom_[out]);
        put_file(store_path(out), std::vector<uint8_t>(t.begin(), t.end()));
    }
    if (gdirty_[out] && persist_ && (keep_seq(out, true) || stashed(out, true))) {
        park(out, true, graphic_path(out), false);
    } else if (gdirty_[out] && persist_) {
        std::string t = eq_graphic_text(gains_[out]);
        put_file(graphic_path(out), std::vector<uint8_t>(t.begin(), t.end()));
    }
    dirty_[out] = gdirty_[out] = false;
}

void EqStore::set_headset(const std::string& addr, int64_t now)
{
    std::string id = eq_headset_id(addr);
    int bt = kEqSlots - 1;
    if (id == headset_)
        return;
    save_slot(bt);
    target_++;
    if (!fit_path_.empty() && fit_out_ == bt)
        fit_out_ = -1;
    if (headset_.empty())
        bt_default_ = ear_of(bt);
    else if (!follow_)
        owns_[headset_] = ear_of(bt);
    headset_ = id;
    auto it = owns_.find(id);
    if (!id.empty() && it != owns_.end()) {
        put_ear(bt, it->second);
        owns_.erase(it);
        follow_ = false;
    } else {
        put_ear(bt, bt_default_);
        follow_ = !id.empty();
    }
    changed(bt, false, now);
}

void EqStore::touch(int out, int64_t now)
{
    if (!following(out) || headset_.empty())
        return;
    follow_ = false;
    ear_changed(now);
    dirty_[out] = gdirty_[out] = true;
    dirty_by_[out] = gdirty_by_[out] = by_;
    changed_[out] = gchanged_[out] = now;
}

void EqStore::unfork(int64_t now)
{
    int bt = kEqSlots - 1;
    if (!own(bt))
        return;
    for (int g = 0; g < 2 && persist_; g++) {
        std::string path = g ? graphic_path(bt) : store_path(bt);
        unpark(path);
        if (keep_seq(bt, g))
            park(bt, g, path, true);
        else
            drop_file(path, dir_ + "/eq-ear");
    }
    follow_ = true;
    put_ear(bt, bt_default_);
    ear_changed(now);
    changed(bt, false, now);
}

void EqStore::forget_headset(const std::string& addr, int64_t now)
{
    std::string id = eq_headset_id(addr);
    if (id.empty())
        return;
    if (id == headset_) {
        unfork(now);
        return;
    }
    if (!owns_.erase(id))
        return;
    unpark(dir_ + "/eq-ear/" + id + ".ini");
    unpark(dir_ + "/eq-ear/" + id + "-graphic.ini");
    if (persist_) {
        drop_file(dir_ + "/eq-ear/" + id + ".ini", dir_ + "/eq-ear");
        drop_file(dir_ + "/eq-ear/" + id + "-graphic.ini", dir_ + "/eq-ear");
    }
    ear_changed(now);
    rev_++;
}

void EqStore::repath(const std::string& from, const std::string& to, bool graphic)
{
    auto fix = [&](EqEar& e) {
        std::string& v = graphic ? e.preset : e.key;
        if (v != from)
            return false;
        v = to;
        return true;
    };
    bool any = fix(bt_default_);
    for (auto& kv : owns_)
        any = fix(kv.second) || any;
    if (any)
        ear_changed(ear_at_);
}

void EqStore::set_peaks(int out, const fa::EqPeaks& set, const fa::EqPeaks& alone)
{
    peaks_[out] = set;
    alone_[out] = alone;
    levels_rev_++;
}

EqLevels EqStore::levels(int out, bool alone) const
{
    int c = eq_correction_slot(out);
    const EqProfileI* u = !alone && on_[out] ? active(out) : nullptr;
    const EqProfileI* e = on_[c] ? active(c) : nullptr;
    fa::EqProfile a, b, set;
    if (u)
        a = eq_to(*u);
    if (e)
        b = eq_to(*e);
    fa::EqStages s = fa::eq_merge(e ? &b : nullptr, u ? &a : nullptr, set);
    const fa::EqPeaks& pk = alone ? alone_[out] : peaks_[out];
    EqLevels& last = alone ? last_alone_[out] : last_[out];
    bool hit = pk.fits(set, s.two());
    if (s.two() && !hit)
        return last;
    fa::EqLevel v = fa::eq_level(s, hit ? pk.tp : 0, hit ? pk.pp : 0);
    last.has_preamp = true;
    last.preamp10 = (int)std::lround(v.preamp * 10);
    if (hit) {
        last.has_peak = true;
        last.peak10 = fa::eq_tenths_up(v.peak);
    }
    return last;
}

bool EqStore::set_on(int out, bool on, int64_t now)
{
    if (on_[out] == on)
        return false;
    touch(out, now);
    on_[out] = on;
    changed(out, false, now);
    return true;
}

std::string EqStore::default_text() const
{
    EqEar e = headset_.empty() ? ear_of(kEqSlots - 1) : bt_default_;
    if (e.graphic) {
        if (e.preset.find('/') == std::string::npos)
            return e.preset == "off" ? "off" : "graphic " + e.preset;
        const EqGraphicSource* g = graphic_source(e.preset);
        return "graphic " + (g ? g->name : strip_ext(e.preset, ".ini") + " (missing)");
    }
    if (e.key == "off" || e.key == "custom")
        return e.key;
    const EqSource* src = source(e.key);
    return src ? src->name : eq_source_name(e.key) + " (missing)";
}

void EqStore::load(const std::string keys[kEqOutputs], const bool graphic[kEqOutputs], const std::string presets[kEqOutputs],
                   const bool on[kEqOutputs])
{
    listed_once_ = false;
    for (int o = 0; o < kEqOutputs; o++) {
        on_[o] = !on || on[o];
        keys_[o] = keys[o].empty() ? "off" : keys[o];
        origin_[o].clear();
        gorigin_[o].clear();
        std::vector<uint8_t> in;
        if (!read_file(store_path(o), in, 1u << 16) || !eq_parse_custom(std::string(in.begin(), in.end()), custom_[o]))
            custom_[o] = eq_fresh();
        dirty_[o] = false;
        graphic_[o] = graphic && graphic[o];
        presets_[o] = "off";
        for (const char* k : kPresets)
            if (presets && presets[o] == k)
                presets_[o] = k;
        if (presets && presets[o].compare(0, dir_.size() + 12, dir_ + "/eq/graphic/") == 0)
            presets_[o] = presets[o];
        in.clear();
        if (!read_file(graphic_path(o), in, 1u << 16) || !eq_parse_graphic(std::string(in.begin(), in.end()), gains_[o]))
            std::fill(gains_[o], gains_[o] + fa::kEqStageBands, 0);
        gdirty_[o] = false;
        regraph(o);
    }
    load_ear();
}

void EqStore::regraph(int out)
{
    int g[fa::kEqStageBands];
    for (int i = 0; i < fa::kEqStageBands; i++)
        g[i] = gain(out, i);
    graphic_p_[out] = eq_graphic(g);
    stale_[out] = false;
    graphs_++;
}

bool EqStore::settle()
{
    bool any = false;
    for (int o = 0; o < kEqSlots; o++)
        if (stale_[o]) {
            regraph(o);
            rev_++;
            any = true;
        }
    return any;
}

std::vector<EqSource> eq_list(const std::string& data_dir, const std::string& root, bool card,
                              const std::atomic<bool>* cancel, std::vector<EqImport>* imports)
{
    std::vector<EqSource> out;
    size_t cap = (size_t)(tok::eq_profilesMax >> 16), bytes = (size_t)(tok::eq_fileMaxKib >> 16) << 10;
    for (const std::string& n : sorted_names(data_dir + "/eq", ".txt")) {
        if (cancel && cancel->load())
            return out;
        if (out.size() >= cap)
            break;
        std::string path = data_dir + "/eq/" + n;
        std::vector<uint8_t> raw;
        fa::EqProfile p;
        if (read_file(path, raw, bytes) && fa::parse_autoeq(std::string(raw.begin(), raw.end()), p, nullptr))
            out.push_back({path, eq_source_name(path), eq_from(p)});
    }
    if (card && imports && !(cancel && cancel->load()))
        *imports = eq_list_card(root, cancel);
    return out;
}

std::vector<EqImport> eq_list_card(const std::string& root, const std::atomic<bool>* cancel)
{
    std::vector<EqImport> out;
    size_t cap = (size_t)(tok::eq_importsMax >> 16), bytes = (size_t)(tok::eq_fileMaxKib >> 16) << 10;
    size_t para = 0, graph = 0;
    std::string d = root + "/EQ";
    std::vector<std::string> names = sorted_names(d, ".txt"), inis = sorted_names(d, ".ini");
    names.insert(names.end(), inis.begin(), inis.end());
    std::sort(names.begin(), names.end(), eq_name_less);
    for (const std::string& n : names) {
        if ((para >= cap && graph >= cap) || (cancel && cancel->load()))
            return out;
        bool ini = lower(n.substr(n.size() - 4)) == ".ini";
        if (ini ? graph >= cap : para >= cap)
            continue;
        EqImport m;
        m.path = d + "/" + n;
        std::vector<uint8_t> raw;
        if (!read_file(m.path, raw, bytes))
            continue;
        std::string text(raw.begin(), raw.end());
        fa::EqProfile p;
        std::vector<double> fq, gn;
        if (ini) {
            if (!eq_parse_graphic(text, m.gains))
                continue;
            m.kind = EqFile::Graphic;
            m.name = strip_ext(m.path, ".ini");
            graph++;
            out.push_back(m);
            continue;
        }
        if (fa::parse_autoeq(text, p, nullptr)) {
            m.kind = EqFile::Parametric;
            m.name = eq_source_name(m.path);
            m.profile = eq_from(p);
        } else if (fa::parse_graphiceq(text, fq, gn, nullptr)) {
            m.kind = EqFile::GraphicEq;
            m.name = eq_import_name(m.path);
        } else {
            continue;
        }
        para++;
        out.push_back(m);
    }
    return out;
}

std::vector<EqFound> eq_found(const std::vector<std::string>& paths)
{
    std::vector<EqFound> out;
    for (uint32_t i = 0; i < paths.size(); i++) {
        const std::string& p = paths[i];
        if (p.find('/') == 2 && p.find('/', 3) == std::string::npos && lower(p.substr(0, 2)) == "eq")
            continue;
        int k = eq_file_kind(base_of(p).c_str());
        if (k)
            out.push_back({i, k == 1 ? EqFile::Parametric : EqFile::GraphicEq,
                           k == 1 ? eq_source_name(p) : eq_import_name(p)});
    }
    return out;
}

std::vector<EqRow> eq_import_rows(const std::vector<EqImport>& imports, const std::vector<EqFound>& found,
                                  const std::vector<std::string>& paths, bool graphic)
{
    std::vector<EqRow> out;
    std::unordered_set<std::string> named;
    for (uint32_t i = 0; i < imports.size(); i++) {
        const EqImport& m = imports[i];
        if (m.graphic() == graphic &&
            !(m.kind == EqFile::GraphicEq && std::any_of(imports.begin(), imports.end(), [&](const EqImport& o) {
                  return o.kind == EqFile::Parametric && o.name == m.name;
              }))) {
            out.push_back({false, i, m.name});
            named.insert(name_key(m.name));
        }
    }
    if (!graphic && !found.empty()) {
        std::vector<uint32_t> order(found.size());
        for (uint32_t i = 0; i < order.size(); i++)
            order[i] = i;
        std::vector<std::string> keys(found.size());
        for (uint32_t i = 0; i < keys.size(); i++)
            keys[i] = name_key(found[i].name);
        std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) {
            const EqFound &x = found[a], &y = found[b];
            if (keys[a] != keys[b])
                return eq_name_less(keys[a], keys[b]);
            if (x.kind != y.kind)
                return x.kind == EqFile::Parametric;
            return eq_name_less(paths[x.path], paths[y.path]);
        });
        for (uint32_t i : order)
            if (named.insert(keys[i]).second)
                out.push_back({true, i, found[i].name});
    }
    size_t cap = (size_t)(tok::eq_importsMax >> 16);
    if (out.size() > cap)
        out.resize(cap);
    return out;
}

std::pair<std::string, std::string> eq_card_note(int err, bool unfinished)
{
    if (err == EROFS)
        return {"card read only", "check it on a computer"};
    if (err == ENOSPC)
        return {"card full", ""};
    return {unfinished ? "format not finished" : "card not available", ""};
}

std::string eq_export_base(const std::string& name)
{
    std::string out = name;
    for (char& c : out)
        if (strchr("\\:*?\"<>|", c))
            c = '_';
    return out;
}

std::vector<EqBackup> eq_list_backups(const std::string& root, const std::atomic<bool>* cancel)
{
    std::vector<EqBackup> out;
    size_t cap = (size_t)(tok::settings_backupsMax >> 16);
    std::string d = root + "/Backup";
    std::vector<std::string> names;
    if (DIR* dp = opendir(d.c_str())) {
        while (dirent* e = readdir(dp)) {
            std::string n = e->d_name;
            if (n[0] != '.' && !(n.size() > 4 && n.compare(n.size() - 4, 4, ".tmp") == 0))
                names.push_back(n);
        }
        closedir(dp);
    }
    std::sort(names.begin(), names.end(), eq_name_less);
    for (const std::string& n : names) {
        if (cancel && cancel->load())
            break;
        std::vector<uint8_t> raw;
        if (!read_file(d + "/" + n + "/backup.ini", raw, 4096))
            continue;
        std::map<std::string, std::string> head = ini_map(std::string(raw.begin(), raw.end()));
        if (!head.count("format"))
            continue;
        out.push_back({n, atoll(head["seq"].c_str())});
    }
    std::stable_sort(out.begin(), out.end(), [](const EqBackup& a, const EqBackup& b) {
        return a.seq != b.seq ? a.seq > b.seq : eq_name_less(b.name, a.name);
    });
    if (out.size() > cap)
        out.resize(cap);
    return out;
}

EqBackupRead eq_read_backup(const std::string& root, const std::string& name, const std::atomic<bool>* cancel)
{
    EqBackupRead r;
    r.name = name;
    if (name.empty() || name.find('/') != std::string::npos || name == "." || name == "..")
        return r;
    size_t cap = (size_t)(tok::eq_profilesMax >> 16), bytes = (size_t)(tok::eq_fileMaxKib >> 16) << 10;
    std::string d = root + "/Backup/" + name;
    std::vector<std::string> rels{"backup.ini", "settings.ini"};
    for (int o = 0; o < kEqOutputs; o++) {
        rels.push_back(std::string("eq-") + eq_output_key(o) + ".ini");
        rels.push_back(std::string("eq-graphic-") + eq_output_key(o) + ".ini");
        rels.push_back(std::string("eq-ear-") + eq_output_key(o) + ".ini");
        rels.push_back(std::string("eq-graphic-ear-") + eq_output_key(o) + ".ini");
    }
    rels.push_back("eqear.ini");
    std::vector<std::string> ears = sorted_names(d + "/eq-ear", ".ini");
    for (size_t i = 0; i < ears.size() && i < 2 * cap; i++)
        rels.push_back("eq-ear/" + ears[i]);
    std::vector<std::string> txt = sorted_names(d + "/eq", ".txt"), ini = sorted_names(d + "/eq/graphic", ".ini");
    for (size_t i = 0; i < txt.size() && i < cap; i++)
        rels.push_back("eq/" + txt[i]);
    for (size_t i = 0; i < ini.size() && i < cap; i++)
        rels.push_back("eq/graphic/" + ini[i]);
    size_t total = 0, most = (size_t)(tok::settings_backupMaxKib >> 16) << 10;
    for (const std::string& rel : rels) {
        if (cancel && cancel->load())
            break;
        std::vector<uint8_t> raw;
        if (!read_file(d + "/" + rel, raw, bytes))
            continue;
        total += raw.size();
        if (total > most) {
            r.files.clear();
            break;
        }
        r.files[rel] = std::string(raw.begin(), raw.end());
    }
    return r;
}

std::vector<EqGraphicSource> eq_list_graphic(const std::string& data_dir, const std::atomic<bool>* cancel)
{
    std::vector<EqGraphicSource> out;
    size_t cap = (size_t)(tok::eq_profilesMax >> 16), bytes = (size_t)(tok::eq_fileMaxKib >> 16) << 10;
    std::string d = data_dir + "/eq/graphic";
    for (const std::string& n : sorted_names(d, ".ini")) {
        if (out.size() >= cap || (cancel && cancel->load()))
            return out;
        EqGraphicSource g;
        g.path = d + "/" + n;
        g.name = strip_ext(g.path, ".ini");
        std::vector<uint8_t> raw;
        if (read_file(g.path, raw, bytes) && eq_parse_graphic(std::string(raw.begin(), raw.end()), g.gains))
            out.push_back(g);
    }
    return out;
}

EqStore::EqStore()
{
    fit_opts_.budget_ms = tok::eq_importMs >> 16;
    auto set = std::make_shared<EqRowSet>();
    set->imports = std::make_shared<const std::vector<EqImport>>();
    set->paths = std::make_shared<const std::vector<std::string>>();
    rows_ = std::move(set);
}

EqStore::~EqStore()
{
    {
        std::lock_guard<std::mutex> l(mu_);
        quit_ = true;
        cancel_ = true;
    }
    cv_.notify_all();
    if (th_.joinable())
        th_.join();
}

void EqStore::start_thread()
{
    if (!th_.joinable()) {
        th_ = std::thread([this] { run(); });
        pthread_setname_np(th_.native_handle(), "fd-eqstore");
    }
    cv_.notify_all();
}

void EqStore::relist(bool card)
{
    {
        std::lock_guard<std::mutex> l(mu_);
        want_ = true;
        card_ = card;
    }
    start_thread();
}

bool EqStore::read_backup(const std::string& name)
{
    {
        std::lock_guard<std::mutex> l(mu_);
        if (held_ || !backup_want_.empty() || backup_done_)
            return false;
        backup_want_ = name;
    }
    start_thread();
    return true;
}

bool EqStore::take_backup(EqBackupRead& out)
{
    if (!backup_have_)
        return false;
    backup_have_ = false;
    out = std::move(backup_ready_);
    return true;
}

void EqStore::run()
{
    tid_ = self_tid();
    lower_priority(10, true);
    std::unique_lock<std::mutex> l(mu_);
    for (;;) {
        cv_.wait(l, [this] { return quit_ || want_ || rows_want_ || !fit_want_.empty() || !backup_want_.empty(); });
        if (quit_)
            return;
        if (!want_ && rows_want_) {
            rows_busy_ = true;
            if (!rows(l, rows_imports_) && !quit_)
                rows_want_ = true;
            rows_busy_ = false;
            acknowledge();
            cv_.notify_all();
            continue;
        }
        if (!want_) {
            if (!fit_want_.empty())
                fit(l);
            else
                read(l);
            continue;
        }
        want_ = false;
        busy_ = true;
        bool card = card_ && !held_;
        l.unlock();
        EqListing list;
        list.card = card;
        list.below = persist_ ? persist_->done_below() : 0;
        list.sources = eq_list(dir_, root_, card, &cancel_, &list.imports);
        list.graphics = eq_list_graphic(dir_, &cancel_);
        if (card)
            list.backups = eq_list_backups(root_, &cancel_);
        l.lock();
        auto imports = std::make_shared<const std::vector<EqImport>>(list.imports);
        bool built = !cancel_.load() && rows(l, imports);
        busy_ = false;
        if (!built || cancel_.load()) {
            if (held_)
                again_ = true;
            else
                want_ = true;
        } else {
            rows_imports_ = std::move(imports);
            ready_ = std::move(list);
            have_ = true;
        }
        acknowledge();
        cv_.notify_all();
    }
}

void EqStore::fit(std::unique_lock<std::mutex>& l)
{
    std::string path = std::move(fit_want_);
    fit_want_.clear();
    bool any = fit_any_;
    busy_ = true;
    fa::EqFitOptions opt = fit_opts_;
    opt.cancel = &cancel_;
    l.unlock();
    std::vector<uint8_t> raw;
    std::vector<double> fq, gn;
    std::vector<std::string> log;
    fa::EqProfile p;
    bool got = read_file(path, raw, (size_t)(tok::eq_fileMaxKib >> 16) << 10);
    std::string text(raw.begin(), raw.end());
    bool parsed = got && any && fa::parse_autoeq(text, p, nullptr);
    bool read = parsed || (got && fa::parse_graphiceq(text, fq, gn, &log));
    fa::EqFitStats st;
    auto t0 = std::chrono::steady_clock::now();
    fa::EqFitEnd end = parsed ? fa::EqFitEnd::Done : read ? fa::fit_graphiceq(fq, gn, p, opt, &st) : fa::EqFitEnd::Cancelled;
    long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    for (const std::string& m : log)
        log_event("funeos: eq import %s: %s\n", path.c_str(), m.c_str());
    if (read && !parsed)
        log_event("funeos: eq import %s: %d iterations, %d trials, %lld ms, %.2f db rms, end %d\n", path.c_str(),
                  st.iterations, st.trials, ms, st.rms, (int)end);
    l.lock();
    busy_ = false;
    fit_done_ = true;
    fit_read_ = read;
    fit_parsed_ = parsed;
    fit_end_ = end;
    fit_result_ = p;
    acknowledge();
    cv_.notify_all();
}

void EqStore::read(std::unique_lock<std::mutex>& l)
{
    std::string name = std::move(backup_want_);
    backup_want_.clear();
    busy_ = true;
    bool card = card_ && !held_;
    l.unlock();
    EqBackupRead r;
    if (card)
        r = eq_read_backup(root_, name, &cancel_);
    r.name = name;
    l.lock();
    busy_ = false;
    r.held = !card || cancel_.load();
    backup_got_ = std::move(r);
    backup_done_ = true;
    acknowledge();
    cv_.notify_all();
}

void EqStore::hold(bool on)
{
    if (found_held_ != on) {
        found_held_ = on;
        if (rows_->rows[0].size() != rows_->own[0].size())
            rev_++;
    }
    std::lock_guard<std::mutex> l(mu_);
    held_ = on;
    holding_ = on;
    if (!on) {
        if (again_) {
            again_ = false;
            want_ = true;
            cv_.notify_all();
        }
        return;
    }
    gen_++;
    if (!fit_want_.empty()) {
        fit_want_.clear();
        fit_done_ = true;
        fit_read_ = false;
        fit_parsed_ = false;
    }
    if (!backup_want_.empty()) {
        backup_got_ = EqBackupRead{};
        backup_got_.name = backup_want_;
        backup_got_.held = true;
        backup_want_.clear();
        backup_done_ = true;
    }
    if (busy_)
        cancel_ = true;
    else
        ack_ = gen_.load();
}

void EqStore::acknowledge()
{
    if (!quit_)
        cancel_ = false;
    if (held_)
        ack_ = gen_.load();
}

bool EqStore::listing() const
{
    std::lock_guard<std::mutex> l(mu_);
    return want_ || busy_ || have_ || rows_want_ || rows_busy_ || rows_have_ || !fit_want_.empty() || fit_done_ ||
           !backup_want_.empty() || backup_done_;
}

bool EqStore::poll()
{
    EqListing list;
    std::shared_ptr<const EqRowSet> rows;
    bool listed = false, done = false, read = false, parsed = false;
    fa::EqFitEnd end = fa::EqFitEnd::Done;
    fa::EqProfile p;
    {
        std::lock_guard<std::mutex> l(mu_);
        if (have_) {
            have_ = false;
            listed = true;
            list = std::move(ready_);
        }
        if (rows_have_) {
            rows_have_ = false;
            rows = std::move(rows_ready_);
        }
        if (fit_done_) {
            fit_done_ = false;
            done = true;
            read = fit_read_;
            parsed = fit_parsed_;
            end = fit_end_;
            p = fit_result_;
        }
        if (backup_done_) {
            backup_done_ = false;
            backup_have_ = true;
            backup_ready_ = std::move(backup_got_);
        }
    }
    if (listed)
        land(std::move(list));
    bool landed = rows != nullptr;
    if (landed) {
        rows_ = std::move(rows);
        rev_++;
    }
    if (done)
        imported(read, parsed, end, p);
    return listed || landed || done || backup_have_;
}

void EqStore::set_sources(std::vector<EqSource> list)
{
    land({std::move(list), glisted_, 0, imports_, listed_card_, backups_});
}

void EqStore::land(EqListing l)
{
    listed_once_ = true;
    listed_ = std::move(l.sources);
    glisted_ = std::move(l.graphics);
    imports_ = std::move(l.imports);
    backups_ = std::move(l.backups);
    if (!l.card)
        full_noted_ = false;
    for (auto it = pending_.begin(); it != pending_.end();)
        it = it->second.seq < l.below && it->second.keep_slot < 0 ? pending_.erase(it) : std::next(it);
    merge();
    migrate();
    std::vector<Stash> stash;
    stash.swap(stash_);
    for (const Stash& k : stash) {
        bool need = unsaved(k.out, k.graphic, k.profile, k.gains);
        bool kept = need && keep_curve(k.out, k.graphic, k.profile, k.gains, k.from, k.origin, k.fork, 0);
        if (need && !kept && forks_[k.out] == k.fork)
            undo_fork(k.out, k.graphic, k.profile, k.gains, k.from, k.origin, 0);
        uint64_t seq = kept ? keep_seq(k.out, k.graphic) : 0;
        for (auto h = parked_.begin(); h != parked_.end();) {
            if (!h->stash || h->out != k.out || h->graphic != k.graphic) {
                ++h;
            } else if (need && !kept) {
                h = parked_.erase(h);
            } else {
                h->stash = false;
                h->seq = seq;
                ++h;
            }
        }
    }
    for (int o = 0; o < kEqSlots; o++)
        if (presets_[o].find('/') != std::string::npos)
            stale_[o] = true;
    listed_card_ = l.card;
    rev_++;
}

void EqStore::set_found(std::vector<std::string> paths)
{
    {
        std::lock_guard<std::mutex> l(mu_);
        found_want_ = std::make_shared<const std::vector<std::string>>(std::move(paths));
        rows_want_ = true;
    }
    start_thread();
    cv_.notify_all();
}

bool EqStore::rows(std::unique_lock<std::mutex>& l, std::shared_ptr<const std::vector<EqImport>> imports)
{
    rows_want_ = false;
    std::shared_ptr<const std::vector<std::string>> paths = found_want_;
    l.unlock();
    if (rows_hook_)
        rows_hook_();
    auto t0 = std::chrono::steady_clock::now();
    auto set = std::make_shared<EqRowSet>();
    set->imports = imports ? imports : std::make_shared<const std::vector<EqImport>>();
    set->paths = paths ? paths : std::make_shared<const std::vector<std::string>>();
    set->found = eq_found(*set->paths);
    static const std::vector<EqFound> none;
    for (int g = 0; g < 2 && !cancel_.load(); g++) {
        set->rows[g] = eq_import_rows(*set->imports, set->found, *set->paths, g == 1);
        if (!cancel_.load())
            set->own[g] = eq_import_rows(*set->imports, none, *set->paths, g == 1);
    }
    row_tid_ = self_tid();
    row_builds_++;
    long long us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count();
    log_info("funeos: eq rows %zu in %lld.%03lld ms\n", set->rows[0].size() + set->rows[1].size(), us / 1000, us % 1000);
    l.lock();
    if (cancel_.load())
        return false;
    rows_ready_ = std::move(set);
    rows_have_ = true;
    return true;
}

bool EqStore::card_key(const std::string& key) const
{
    std::string d = root_ + "/EQ/";
    return key.compare(0, d.size(), d) == 0;
}

void EqStore::migrate()
{
    for (int o = 0; o < kEqSlots; o++) {
        std::string key = keys_[o];
        if (!card_key(key) || source(key))
            continue;
        auto m = std::find_if(imports_.begin(), imports_.end(),
                              [&](const EqImport& i) { return i.path == key && i.kind == EqFile::Parametric; });
        if (m == imports_.end())
            continue;
        std::string to = adopt(false, m->name, m->profile, nullptr, key, 0);
        if (to.empty()) {
            if (!full_noted_)
                notes_.push_back(presets_full(false) ? std::make_pair(std::string("too many presets"), std::string())
                                                     : std::make_pair(std::string("import failed"), m->name));
            full_noted_ = true;
            continue;
        }
        for (int p = 0; p < kEqSlots; p++)
            if (keys_[p] == key)
                keys_[p] = to;
        repath(key, to, false);
        log_event("funeos: eq %s imported as %s\n", key.c_str(), to.c_str());
        rev_++;
    }
}

bool EqStore::device(const std::string& path) const
{
    std::string d = dir_ + "/eq/";
    return path.compare(0, d.size(), d) == 0;
}

bool EqStore::graphic_dir(const std::string& path) const
{
    std::string d = dir_ + "/eq/graphic/";
    return path.compare(0, d.size(), d) == 0;
}

std::string EqStore::preset_file(bool graphic, const std::string& name) const
{
    return dir_ + (graphic ? "/eq/graphic/" + name + ".ini" : "/eq/" + name + ".txt");
}

void EqStore::merge()
{
    sources_.clear();
    graphics_.clear();
    for (const EqSource& s : listed_)
        if (!pending_.count(s.path))
            sources_.push_back(s);
    for (const EqGraphicSource& g : glisted_)
        if (!pending_.count(g.path))
            graphics_.push_back(g);
    for (const auto& [path, p] : pending_) {
        if (!p.save)
            continue;
        if (p.graphic) {
            EqGraphicSource g;
            g.path = path;
            g.name = p.name;
            std::copy(p.gains, p.gains + fa::kEqStageBands, g.gains);
            graphics_.push_back(g);
        } else {
            sources_.push_back({path, p.name, p.profile});
        }
    }
    std::stable_sort(sources_.begin(), sources_.end(), [this](const EqSource& a, const EqSource& b) {
        bool x = device(a.path), y = device(b.path);
        return x != y ? x : x && eq_name_less(base_of(a.path), base_of(b.path));
    });
    std::stable_sort(graphics_.begin(), graphics_.end(),
                     [](const EqGraphicSource& a, const EqGraphicSource& b) { return eq_name_less(base_of(a.path), base_of(b.path)); });
}

const EqSource* EqStore::source(const std::string& path) const
{
    for (const EqSource& s : sources_)
        if (s.path == path)
            return &s;
    return nullptr;
}

const EqGraphicSource* EqStore::graphic_source(const std::string& path) const
{
    for (const EqGraphicSource& g : graphics_)
        if (g.path == path)
            return &g;
    return nullptr;
}

int EqStore::gain(int out, int band) const
{
    if (presets_[out] == "custom")
        return gains_[out][band];
    const EqGraphicSource* g = graphic_source(presets_[out]);
    return g ? g->gains[band] : 0;
}

bool EqStore::preset_missing(int out) const { return presets_[out].find('/') != std::string::npos && !graphic_source(presets_[out]); }

std::string EqStore::preset_text(int out) const
{
    if (following(out))
        return "default (" + default_text() + ")";
    const std::string& p = presets_[out];
    if (p.find('/') == std::string::npos)
        return p;
    const EqGraphicSource* g = graphic_source(p);
    return g ? g->name : strip_ext(p, ".ini") + " (missing)";
}

bool EqStore::device_preset(int out) const
{
    if (graphic_[out])
        return graphic_source(presets_[out]) != nullptr;
    return device(keys_[out]) && source(keys_[out]);
}

std::string EqStore::preset_path(int out) const
{
    if (!device_preset(out))
        return "";
    return graphic_[out] ? presets_[out] : keys_[out];
}

std::string EqStore::next_name(bool graphic) const
{
    std::vector<std::string> taken;
    if (graphic)
        for (const EqGraphicSource& g : graphics_)
            taken.push_back(lower(g.name));
    else
        for (const EqSource& s : sources_)
            taken.push_back(lower(s.name));
    for (int n = 1;; n++) {
        std::string name = "Preset " + std::to_string(n);
        std::string path = preset_file(graphic, name);
        auto p = pending_.find(path);
        bool gone = p != pending_.end() ? !p->second.save : access(path.c_str(), F_OK) != 0;
        if (std::find(taken.begin(), taken.end(), lower(name)) == taken.end() && gone)
            return name;
    }
}

std::string EqStore::find_equal(bool g, const EqProfileI& p, const int gains[fa::kEqStageBands]) const
{
    if (g) {
        for (const EqGraphicSource& s : graphics_)
            if (std::equal(gains, gains + fa::kEqStageBands, s.gains))
                return s.path;
        return "";
    }
    fa::EqProfile f;
    if (!fa::parse_autoeq(eq_autoeq_text(p), f, nullptr))
        return "";
    EqProfileI norm = eq_from(f);
    for (const EqSource& s : sources_)
        if (device(s.path) && s.profile == norm)
            return s.path;
    return "";
}

bool EqStore::snap_profile(const EqSnap& s, EqProfileI& out) const
{
    if (s.graphic) {
        if (s.preset == "off")
            return false;
        int g[fa::kEqStageBands] = {};
        if (s.preset == "custom") {
            std::copy(s.gains, s.gains + fa::kEqStageBands, g);
        } else if (s.preset != "flat") {
            const EqGraphicSource* gs = graphic_source(s.preset);
            if (!gs)
                return false;
            std::copy(gs->gains, gs->gains + fa::kEqStageBands, g);
        }
        out = eq_graphic(g);
        return true;
    }
    if (s.key == "off")
        return false;
    if (s.key == "custom") {
        out = s.custom;
        return true;
    }
    const EqSource* p = source(s.key);
    if (p)
        out = p->profile;
    return p != nullptr;
}

int EqStore::preset_room(bool graphic) const
{
    int n = 0;
    if (graphic)
        n = (int)graphics_.size();
    else
        for (const EqSource& s : sources_)
            n += device(s.path);
    return std::max(0, (int)(tok::eq_profilesMax >> 16) - n);
}

bool EqStore::presets_full(bool graphic) const
{
    size_t n = 0;
    if (graphic)
        n = graphics_.size();
    else
        for (const EqSource& s : sources_)
            n += device(s.path);
    return n >= (size_t)(tok::eq_profilesMax >> 16);
}

std::string EqStore::preset_taken(bool graphic, const std::string& name, const std::string& except) const
{
    std::string l = lower(name);
    if (graphic) {
        for (const EqGraphicSource& s : graphics_)
            if (s.path != except && lower(s.name) == l)
                return s.path;
    } else {
        for (const EqSource& s : sources_)
            if (s.path != except && lower(s.name) == l)
                return s.path;
    }
    std::string to = preset_file(graphic, name);
    auto p = pending_.find(to);
    if (to != except && (p != pending_.end() ? p->second.save : access(to.c_str(), F_OK) == 0))
        return to;
    return "";
}

void EqStore::store_preset(int out, bool g, const std::string& path, const std::string& name, const EqProfileI& p,
                           const int gains[fa::kEqStageBands], int64_t now)
{
    std::string text = g ? eq_graphic_text(gains) : eq_autoeq_text(p);
    Pending e;
    e.save = true;
    e.graphic = g;
    e.saver = out;
    e.name = name;
    if (g) {
        std::copy(gains, gains + fa::kEqStageBands, e.gains);
    } else {
        fa::EqProfile f;
        fa::parse_autoeq(text, f, nullptr);
        e.profile = eq_from(f);
    }
    for (int o = 0; o < kEqSlots; o++)
        if ((g ? presets_[o] : keys_[o]) == path)
            e.kept |= 1 << o;
    auto was = pending_.find(path);
    if (was != pending_.end() && was->second.save)
        e.prior = std::make_shared<const Pending>(was->second);
    e.seq = persist_ ? put_file(path, std::vector<uint8_t>(text.begin(), text.end())) : 0;
    pending_[path] = e;
    merge();
    if (out < 0) {
        rev_++;
        return;
    }
    touch(out, now);
    forks_[out]++;
    if (g) {
        presets_[out] = path;
        stale_[out] = true;
    } else {
        keys_[out] = path;
    }
    changed(out, false, now);
}

bool EqStore::save_preset(int out, int64_t now)
{
    bool g = graphic_[out];
    if (!listed_once_ || (g ? presets_[out] : keys_[out]) != "custom")
        return false;
    if (presets_full(g)) {
        notes_.push_back({"too many presets", ""});
        return false;
    }
    std::string name = next_name(g);
    if (!eq_name_ok(name))
        return false;
    store_preset(out, g, preset_file(g, name), name, custom_[out], gains_[out], now);
    return true;
}

bool EqStore::save_preset(int out, const EqProfileI& p, const std::string& name, bool replace, int64_t now,
                          EqRefusal* why)
{
    if (!listed_once_)
        return refuse(why, EqRefusal::Busy);
    std::string n = name.empty() ? next_name(false) : name;
    if (!eq_name_ok(n))
        return refuse(why, EqRefusal::Name);
    if (!eq_in_range(p))
        return refuse(why, EqRefusal::Profile);
    std::string clash = preset_taken(false, n, "");
    if (!clash.empty() && (!replace || !device(clash)))
        return refuse(why, EqRefusal::Exists);
    if (clash.empty() && presets_full(false))
        return refuse(why, EqRefusal::Full);
    std::string shown = preset_name(clash), path = clash.empty() ? preset_file(false, n) : clash;
    int mode = graphic_[out];
    graphic_[out] = false;
    store_preset(out, false, path, shown.empty() ? n : shown, p, gains_[out], now);
    pending_[path].mode = mode;
    return true;
}

bool EqStore::save_graphic(int out, const int gains[fa::kEqStageBands], const std::string& name, bool replace, int64_t now,
                           EqRefusal* why)
{
    if (!listed_once_)
        return refuse(why, EqRefusal::Busy);
    std::string n = name.empty() ? next_name(true) : name;
    if (!eq_name_ok(n))
        return refuse(why, EqRefusal::Name);
    if (!eq_graphic_in_range(gains))
        return refuse(why, EqRefusal::Profile);
    std::string clash = preset_taken(true, n, "");
    if (!clash.empty() && (!replace || !device(clash)))
        return refuse(why, EqRefusal::Exists);
    if (clash.empty() && presets_full(true))
        return refuse(why, EqRefusal::Full);
    std::string shown = preset_name(clash), path = clash.empty() ? preset_file(true, n) : clash, back = presets_[out];
    int mode = graphic_[out];
    graphic_[out] = true;
    store_preset(out, true, path, shown.empty() ? n : shown, custom_[out], gains, now);
    pending_[path].back = back;
    pending_[path].mode = mode;
    return true;
}

std::vector<std::pair<std::string, std::string>> EqStore::take_notes()
{
    std::vector<std::pair<std::string, std::string>> out;
    out.swap(notes_);
    return out;
}

void EqStore::turn_off(const std::string& path, bool g, int64_t now)
{
    for (int o = 0; o < kEqSlots; o++) {
        if (keys_[o] == path)
            keys_[o] = "off";
        if (presets_[o] == path) {
            presets_[o] = "off";
            stale_[o] = true;
        }
        if (origin_[o] == path)
            origin_[o].clear();
        if (gorigin_[o] == path)
            gorigin_[o].clear();
        changed(o, false, now);
    }
    repath(path, "off", g);
}

bool EqStore::delete_preset(const std::string& path, int64_t now, EqRefusal* why)
{
    bool g = graphic_dir(path);
    const EqGraphicSource* gs = g ? graphic_source(path) : nullptr;
    const EqSource* ps = g ? nullptr : source(path);
    if (!(gs || ps))
        return refuse(why, EqRefusal::NotFound);
    if (!device(path))
        return refuse(why, EqRefusal::ReadOnly);
    Pending p;
    p.graphic = g;
    p.name = gs ? gs->name : ps->name;
    auto was = pending_.find(path);
    if (was != pending_.end() && was->second.save)
        p.prior = std::make_shared<const Pending>(was->second);
    p.by = by_;
    p.seq = persist_ ? drop_file(path, g ? dir_ + "/eq/graphic" : dir_ + "/eq") : 0;
    pending_[path] = p;
    merge();
    turn_off(path, g, now);
    return true;
}

std::string EqStore::import_path(const EqRow& r) const
{
    return r.found ? root_ + "/" + (*rows_->paths)[rows_->found[r.at].path] : (*rows_->imports)[r.at].path;
}

const EqFound* EqStore::found_entry(const std::string& path) const
{
    if (!listed_card_ || found_held_ || path.compare(0, root_.size() + 1, root_ + "/") != 0)
        return nullptr;
    for (const EqFound& f : rows_->found)
        if (path.compare(root_.size() + 1, std::string::npos, (*rows_->paths)[f.path]) == 0)
            return &f;
    return nullptr;
}

std::string EqStore::adopt(bool g, const std::string& name, const EqProfileI& p, const int gains[fa::kEqStageBands],
                           const std::string& back, int64_t now)
{
    std::string clash = preset_taken(g, name, "");
    EqProfileI norm;
    fa::EqProfile f;
    if (!g && fa::parse_autoeq(eq_autoeq_text(p), f, nullptr))
        norm = eq_from(f);
    const EqGraphicSource* gs = g && !clash.empty() ? graphic_source(clash) : nullptr;
    const EqSource* ps = !g && !clash.empty() ? source(clash) : nullptr;
    if ((gs && std::equal(gains, gains + fa::kEqStageBands, gs->gains)) || (ps && ps->profile == norm))
        return clash;
    if (presets_full(g))
        return "";
    std::string n = import_name(name, g);
    if (n.empty())
        return "";
    std::string path = preset_file(g, n);
    store_preset(-1, g, path, n, p, gains ? gains : gains_[0], now);
    pending_[path].back = back;
    return path;
}

bool EqStore::keep_old(bool g, std::string name, const EqProfileI& p, const int gains[fa::kEqStageBands], int64_t now,
                       Old& old)
{
    if (name.size() > 60) {
        name.resize(60);
        while (!name.empty() && ((unsigned char)name.back() & 0xc0) == 0x80)
            name.pop_back();
        if (!name.empty() && (unsigned char)name.back() >= 0xc0)
            name.pop_back();
    }
    name += ".old";
    std::string path = preset_file(g, name);
    if (preset_name(path).empty() && presets_full(g))
        return false;
    store_preset(-1, g, path, name, p, gains, now);
    renewed(path, now);
    old = {path, g ? eq_graphic_text(gains) : eq_autoeq_text(p)};
    return true;
}

void EqStore::renewed(const std::string& path, int64_t now)
{
    for (int o = 0; o < kEqSlots; o++) {
        if (keys_[o] != path && presets_[o] != path)
            continue;
        stale_[o] = stale_[o] || presets_[o] == path;
        changed(o, false, now);
    }
}

std::shared_ptr<Took> EqStore::put_taken(const std::string& path, const std::string& text, const LogEntry& e,
                                         bool own, uint64_t seen, const Old& old, uint64_t& seq)
{
    auto t = std::make_shared<Took>();
    auto end = [t](const char* no) {
        if (no)
            t->no.push_back({"", no});
        t->took = !no;
        t->done = true;
    };
    seq = persist_->call(path, [log = log_, path, text, e, own, seen, old, end] {
        std::vector<uint8_t> was;
        struct stat st;
        if (mine_later(*log, 0, e.kind, e.key, {e.key, e.hlc, e.origin}, own, seen))
            return end("changed");
        bool had = read_file(path, was, kTakenOver), there = had || stat(path.c_str(), &st) == 0 || errno != ENOENT;
        if (had != there || (!old.path.empty() && !file_is(old.path, old.text.data(), old.text.size())))
            return end("not written");
        LogPut r = LogPut::NotReady;
        if (mkdirs(dir_of(path), dir_mode(board::kDataMode)) &&
            write_atomic(path, text.data(), text.size(), "", board::kDataMode) &&
            file_is(path, text.data(), text.size()))
            r = take_entry(*log, 0, e, own);
        if (r == LogPut::Stored)
            return end(nullptr);
        bool back = had ? file_is(path, was.data(), was.size()) ||
                              write_atomic(path, was.data(), was.size(), "", board::kDataMode)
                        : unlink(path.c_str()) == 0 || errno == ENOENT;
        if (!back)
            fprintf(stderr, "funeos: sync: %s not put back: %s\n", path.c_str(), strerror(errno));
        end(r == LogPut::Older ? "changed" : "not written");
    }, [end] { end("not written"); });
    return t;
}

std::shared_ptr<Took> EqStore::drop_taken(const std::string& path, const LogEntry& e, int64_t now, bool own,
                                          uint64_t seen, std::string& why)
{
    const bool g = graphic_dir(path);
    const EqGraphicSource* gs = g ? graphic_source(path) : nullptr;
    const EqSource* ps = g ? nullptr : source(path);
    Old old;
    Pending q;
    q.graphic = g;
    q.by = by_;
    if (gs || ps) {
        EqProfileI profile = ps ? ps->profile : EqProfileI();
        int bands[fa::kEqStageBands] = {};
        if (gs)
            std::copy(gs->gains, gs->gains + fa::kEqStageBands, bands);
        q.name = gs ? gs->name : ps->name;
        if (!keep_old(g, q.name, profile, bands, now, old)) {
            why = "too many presets";
            return nullptr;
        }
    }
    auto t = std::make_shared<Took>();
    auto end = [t](const char* no) {
        if (no)
            t->no.push_back({"", no});
        t->took = !no;
        t->done = true;
    };
    q.seq = persist_->call(path, [log = log_, path, e, own, seen, old, end] {
        std::vector<uint8_t> was;
        if (mine_later(*log, 0, e.kind, e.key, {e.key, e.hlc, e.origin}, own, seen))
            return end("changed");
        const bool had = read_file(path, was, kTakenOver);
        if ((!had && errno != ENOENT) ||
            (!old.path.empty() && !file_is(old.path, old.text.data(), old.text.size())) ||
            (had && (unlink(path.c_str()) != 0 || !fsync_dir(dir_of(path)))))
            return end("not written");
        LogEntry gone = e;
        gone.item.size = 0;
        gone.item.crc = 0;
        LogPut r = take_entry(*log, 0, gone, own);
        if (r == LogPut::Stored)
            return end(nullptr);
        if (had && !write_atomic(path, was.data(), was.size(), "", board::kDataMode))
            fprintf(stderr, "funeos: sync: %s not put back: %s\n", path.c_str(), strerror(errno));
        end(r == LogPut::Older ? "changed" : "not written");
    }, [end] { end("not written"); });
    if (!gs && !ps)
        return t;
    int keys = 0, presets = 0;
    for (int o = 0; o < kEqSlots; o++) {
        keys |= (keys_[o] == path) << o;
        presets |= (presets_[o] == path) << o;
    }
    auto had = pending_.find(path);
    if (had != pending_.end() && had->second.save)
        q.prior = std::make_shared<const Pending>(had->second);
    t->end = [this, t = t.get(), seq = q.seq, path, keys, presets] {
        if (t->took)
            return;
        (t->no.front().second == "changed" ? later_ : lost_).push_back(seq);
        for (int o = 0; o < kEqSlots; o++) {
            if (keys >> o & 1 && keys_[o] == "off")
                keys_[o] = path;
            if (presets >> o & 1 && presets_[o] == "off") {
                presets_[o] = path;
                stale_[o] = true;
            }
            if ((keys | presets) >> o & 1)
                changed(o, false, 0);
        }
    };
    pending_[path] = q;
    merge();
    rev_++;
    turn_off(path, g, now);
    return t;
}

std::shared_ptr<Took> EqStore::take(const LogEntry& e, const std::string& text, int64_t now, bool own, uint64_t seen,
                                    std::string& why, bool& held)
{
    auto no = [&why](const char* t) {
        why = t;
        return std::shared_ptr<Took>();
    };
    auto wait = [&] {
        held = true;
        return no("in use");
    };
    const std::string &rel = e.item.name, path = dir_ + "/" + rel;
    bool preset = e.kind == LogKind::Preset, g = graphic_dir(path) || rel.compare(0, 11, "eq-graphic-") == 0;
    if (!persist_ || !log_)
        return no("not written");
    if (!listed_once_)
        return wait();
    if (!eq_logged(rel) || preset != device(path))
        return no("refused");
    if (e.item.flags & kLogGone) {
        auto was = pending_.find(path);
        if (!preset)
            return no("refused");
        if (was != pending_.end() && (was->second.wait || was->second.keep_slot >= 0 || was->second.seq >= persist_->done_below()))
            return wait();
        return drop_taken(path, e, now, own, seen, why);
    }
    EqProfileI p;
    fa::EqProfile f;
    int gains[fa::kEqStageBands] = {};
    if (g ? !eq_parse_graphic(text, gains) : preset ? !fa::parse_autoeq(text, f, nullptr) : !eq_parse_custom(text, p))
        return no("not readable");
    Old old;
    uint64_t seq = 0;
    if (!preset) {
        int o = 0;
        while (o < kEqOutputs && path != (g ? graphic_path(o) : store_path(o)))
            o++;
        if (o == kEqOutputs)
            return no("refused");
        if ((g ? gdirty_[o] : dirty_[o]) || store_held(o, g))
            return wait();
        if (unsaved(o, g, custom_[o], gains_[o]) && !keep_old(g, kOutNames[o], custom_[o], gains_[o], now, old))
            return no("too many presets");
        Curve was;
        was.custom = custom_[o];
        std::copy(gains_[o], gains_[o] + fa::kEqStageBands, was.gains);
        std::string& origin = (g ? gorigin_ : origin_)[o];
        was.origin = std::exchange(origin, "");
        if (g) {
            std::copy(gains, gains + fa::kEqStageBands, gains_[o]);
            stale_[o] = true;
        } else {
            custom_[o] = p;
        }
        was.fork = ++forks_[o];
        changed(o, false, now);
        std::shared_ptr<Took> t = put_taken(path, text, e, own, seen, old, seq);
        t->end = [this, t = t.get(), o, g, was] {
            if (!t->took)
                curve_back(o, g, was);
        };
        return t;
    }
    std::string name = g ? strip_ext(path, ".ini") : eq_source_name(path);
    auto was = pending_.find(path);
    if (was != pending_.end() &&
        (was->second.wait || was->second.keep_slot >= 0 || was->second.seq >= persist_->done_below()))
        return wait();
    if (!eq_name_ok(name))
        return no("not a preset name");
    if (!preset_taken(g, name, path).empty())
        return no("a preset of that name is here");
    const EqGraphicSource* gs = g ? graphic_source(path) : nullptr;
    const EqSource* ps = g ? nullptr : source(path);
    if (gs || ps) {
        EqProfileI profile = ps ? ps->profile : EqProfileI();
        int bands[fa::kEqStageBands] = {};
        if (gs)
            std::copy(gs->gains, gs->gains + fa::kEqStageBands, bands);
        if (!keep_old(g, name, profile, bands, now, old))
            return no("too many presets");
        was = pending_.find(path);
    } else if (presets_full(g)) {
        return no("too many presets");
    }
    Pending q;
    q.save = true;
    q.graphic = g;
    q.name = name;
    q.by = by_;
    if (was != pending_.end() && was->second.save)
        q.prior = std::make_shared<const Pending>(was->second);
    if (g)
        std::copy(gains, gains + fa::kEqStageBands, q.gains);
    else
        q.profile = eq_from(f);
    for (int o = 0; o < kEqSlots; o++)
        if ((g ? presets_[o] : keys_[o]) == path)
            q.kept |= 1 << o;
    std::shared_ptr<Took> t = put_taken(path, text, e, own, seen, old, seq);
    t->end = [this, t = t.get(), seq] {
        if (!t->took)
            (t->no.front().second == "changed" ? later_ : lost_).push_back(seq);
    };
    q.seq = seq;
    pending_[path] = q;
    merge();
    rev_++;
    renewed(path, now);
    return t;
}

void EqStore::curve_back(int o, bool g, const Curve& was)
{
    if (forks_[o] != was.fork || (g ? gdirty_[o] : dirty_[o]))
        return;
    if (g) {
        std::copy(was.gains, was.gains + fa::kEqStageBands, gains_[o]);
        stale_[o] = true;
    } else {
        custom_[o] = was.custom;
    }
    (g ? gorigin_ : origin_)[o] = was.origin;
    forks_[o]++;
    changed(o, false, 0);
}

bool EqStore::import(int out, const std::string& path, int64_t now)
{
    auto m = std::find_if(imports_.begin(), imports_.end(), [&](const EqImport& i) { return i.path == path; });
    const EqFound* f = m == imports_.end() ? found_entry(path) : nullptr;
    if (!fit_path_.empty() || (m == imports_.end() && !f) || (f ? graphic_[out] : m->graphic() != graphic_[out]))
        return false;
    bool g = !f && m->graphic();
    if (f || m->kind == EqFile::GraphicEq) {
        if ((f ? f->kind : m->kind) == EqFile::GraphicEq && presets_full(false)) {
            notes_.push_back({"too many presets", ""});
            return false;
        }
        {
            std::lock_guard<std::mutex> l(mu_);
            if (held_)
                return false;
            fit_want_ = path;
            fit_any_ = f != nullptr;
        }
        start_thread();
        fit_path_ = path;
        fit_name_ = f ? f->name : m->name;
        fit_out_ = out;
        fit_key_ = keys_[out];
        fit_graphic_ = graphic_[out];
        changed(out, false, now);
        return true;
    }
    std::string to = adopt(g, m->name, m->profile, m->gains, g ? presets_[out] : keys_[out], now);
    if (to.empty()) {
        notes_.push_back(presets_full(g) ? std::make_pair(std::string("too many presets"), std::string())
                                         : std::make_pair(std::string("import failed"), m->name));
        return false;
    }
    touch(out, now);
    if (g) {
        presets_[out] = to;
        stale_[out] = true;
    } else {
        keys_[out] = to;
    }
    changed(out, false, now);
    notes_.push_back({"imported", preset_name(to)});
    return true;
}

std::string EqStore::import_name(const std::string& base, bool graphic) const
{
    size_t cap = (size_t)(tok::eq_profilesMax >> 16);
    for (size_t n = 1; n <= cap + 1; n++) {
        std::string tail = n == 1 ? "" : " " + std::to_string(n), b = base;
        if (b.size() + tail.size() > 64) {
            b.resize(64 - tail.size());
            while (!b.empty() && ((unsigned char)b.back() & 0xc0) == 0x80)
                b.pop_back();
            if (!b.empty() && (unsigned char)b.back() >= 0xc0)
                b.pop_back();
        }
        while (!b.empty() && b.back() == ' ')
            b.pop_back();
        std::string name = b + tail;
        if (eq_name_ok(name) && preset_taken(graphic, name, "").empty())
            return name;
    }
    return "";
}

uint64_t EqStore::export_preset(int out)
{
    std::string path = preset_path(out);
    if (path.empty() || !persist_)
        return 0;
    bool g = graphic_dir(path);
    std::string text, name = preset_name(path);
    if (g)
        text = eq_graphic_text(graphic_source(path)->gains);
    else
        text = eq_autoeq_text(source(path)->profile);
    exports_.push_back(persist_->write_new(root_ + "/EQ", eq_export_base(name), g ? ".ini" : " ParametricEQ.txt",
                                           std::vector<uint8_t>(text.begin(), text.end())));
    return exports_.back();
}

std::vector<PersistMade> EqStore::take_exported()
{
    std::vector<PersistMade> out;
    out.swap(exported_);
    return out;
}

void EqStore::imported(bool read, bool parsed, fa::EqFitEnd end, const fa::EqProfile& p)
{
    std::string name = fit_name_;
    int out = fit_out_;
    fit_path_.clear();
    rev_++;
    if (!read || end == fa::EqFitEnd::Cancelled) {
        notes_.push_back({"import failed", name});
        return;
    }
    if (parsed) {
        std::string to = adopt(false, name, eq_from(p), nullptr, fit_key_, 0);
        if (to.empty()) {
            notes_.push_back(presets_full(false) ? std::make_pair(std::string("too many presets"), std::string())
                                                 : std::make_pair(std::string("import failed"), name));
            return;
        }
        if (out >= 0 && keys_[out] == fit_key_ && graphic_[out] == fit_graphic_) {
            touch(out, 0);
            keys_[out] = to;
            changed(out, false, 0);
        }
        notes_.push_back({"imported", preset_name(to)});
        return;
    }
    if (end == fa::EqFitEnd::Boost) {
        notes_.push_back({"import failed", "boost over 24 db"});
        return;
    }
    if (presets_full(false)) {
        notes_.push_back({"too many presets", ""});
        return;
    }
    std::string n = import_name(name);
    if (n.empty()) {
        notes_.push_back({"import failed", name});
        return;
    }
    std::string path = preset_file(false, n);
    if (out < 0) {
        store_preset(-1, false, path, n, eq_from(p), gains_[0], 0);
        notes_.push_back({"imported", n});
        return;
    }
    std::string was = keys_[out];
    bool moved = was == fit_key_ && graphic_[out] == fit_graphic_;
    store_preset(out, false, path, n, eq_from(p), gains_[out], 0);
    if (moved)
        pending_[path].back = fit_key_;
    else
        keys_[out] = was;
    notes_.push_back({"imported", n});
}

std::string EqStore::preset_name(const std::string& path) const
{
    const EqGraphicSource* gs = graphic_dir(path) ? graphic_source(path) : nullptr;
    const EqSource* ps = graphic_dir(path) ? nullptr : source(path);
    return gs ? gs->name : ps ? ps->name : "";
}

std::string EqStore::rename_refusal(const std::string& path, const std::string& name) const
{
    if (name == preset_name(path))
        return "";
    if (!eq_name_ok(name))
        return "name not allowed";
    return preset_taken(graphic_dir(path), name, path).empty() ? "" : "name taken";
}

bool EqStore::rename_preset(const std::string& path, const std::string& name, int64_t now, bool replace,
                            EqRefusal* why)
{
    std::string was = preset_name(path), refusal = rename_refusal(path, name);
    if (was.empty())
        return refuse(why, EqRefusal::NotFound);
    if (!device(path))
        return refuse(why, EqRefusal::ReadOnly);
    if (refusal == "name not allowed")
        return refuse(why, EqRefusal::Name);
    if (!refusal.empty() && !replace)
        return refuse(why, EqRefusal::Exists);
    if (name == was)
        return true;
    bool g = graphic_dir(path);
    std::string to = preset_file(g, name), clash = preset_taken(g, name, path), text;
    if (!clash.empty() && !device(clash))
        return refuse(why, EqRefusal::Exists);
    std::string shown = preset_name(clash);
    if (!clash.empty())
        to = clash;
    Pending n;
    n.save = true;
    n.graphic = g;
    n.name = shown.empty() ? name : shown;
    n.from = path;
    for (int o = 0; o < kEqSlots; o++)
        if ((g ? presets_[o] : keys_[o]) == to)
            n.kept |= 1 << o;
    if (g) {
        const EqGraphicSource* gs = graphic_source(path);
        std::copy(gs->gains, gs->gains + fa::kEqStageBands, n.gains);
        text = eq_graphic_text(n.gains);
    } else {
        text = eq_autoeq_text(source(path)->profile);
        fa::EqProfile e;
        fa::parse_autoeq(text, e, nullptr);
        n.profile = eq_from(e);
    }
    Pending old;
    old.graphic = g;
    old.name = was;
    old.to = to;
    auto it = pending_.find(path);
    if (it != pending_.end() && it->second.save)
        old.prior = std::make_shared<const Pending>(it->second);
    auto prev = pending_.find(to);
    if (prev != pending_.end() && prev->second.save)
        n.prior = std::make_shared<const Pending>(prev->second);
    n.seq = persist_ ? put_file(to, std::vector<uint8_t>(text.begin(), text.end())) : 0;
    old.wait = persist_ ? n.seq : 0;
    old.by = by_;
    old.seq = persist_ ? UINT64_MAX : 0;
    pending_[to] = n;
    pending_[path] = old;
    merge();
    for (int o = 0; o < kEqSlots; o++) {
        if (keys_[o] == path)
            keys_[o] = to;
        if (presets_[o] == path) {
            presets_[o] = to;
            stale_[o] = true;
        }
        if (origin_[o] == path)
            origin_[o] = to;
        if (gorigin_[o] == path)
            gorigin_[o] = to;
        changed(o, false, now);
    }
    repath(path, to, g);
    return true;
}

bool EqStore::renaming() const
{
    return std::any_of(pending_.begin(), pending_.end(), [](const auto& e) { return e.second.wait != 0; });
}

bool EqStore::missing(int out) const { return keys_[out] != "off" && keys_[out] != "custom" && !source(keys_[out]); }

bool EqStore::listed(int out) const { return keys_[out] != "off" && !missing(out); }

std::string EqStore::profile_text(int out) const
{
    if (following(out))
        return "default (" + default_text() + ")";
    if (graphic_[out])
        return presets_[out] == "off" ? "off" : "graphic " + preset_text(out);
    const std::string& k = keys_[out];
    if (k == "off" || k == "custom")
        return k;
    const EqSource* s = source(k);
    return s ? s->name : eq_source_name(k) + " (missing)";
}

const EqProfileI* EqStore::active(int out) const
{
    if (graphic_[out])
        return presets_[out] == "off" || preset_missing(out) ? nullptr : &graphic_p_[out];
    if (keys_[out] == "custom")
        return &custom_[out];
    const EqSource* s = source(keys_[out]);
    return s ? &s->profile : nullptr;
}

const EqProfileI& EqStore::shown(int out) const
{
    const EqProfileI* p = active(out);
    return p ? *p : custom_[out];
}

void EqStore::changed(int out, bool store, int64_t now)
{
    rev_++;
    if (out >= kEqOutputs)
        ear_changed(now);
    if (store) {
        dirty_[out] = true;
        dirty_by_[out] = by_;
        changed_[out] = now;
    }
}

bool EqStore::unsaved(int out, bool g, const EqProfileI& p, const int gains[fa::kEqStageBands]) const
{
    if (g) {
        if (std::all_of(gains, gains + fa::kEqStageBands, [](int v) { return v == 0; }) ||
            !find_equal(true, p, gains).empty())
            return false;
    } else {
        bool silent = p.preamp10 == 0;
        for (int i = 0; i < p.count && silent; i++)
            silent = p.bands[i].type == fa::BandType::Off || p.bands[i].gain10 == 0;
        if (silent || !find_equal(false, p, gains).empty())
            return false;
    }
    if (out == kEqSlots - 1 && !headset_.empty())
        return g ? !std::equal(gains, gains + fa::kEqStageBands, bt_default_.gains) : !(p == bt_default_.custom);
    return true;
}

bool EqStore::keep_curve(int out, bool g, const EqProfileI& p, const int gains[fa::kEqStageBands],
                         const std::string& from, const std::string& origin, uint32_t fork, int64_t now)
{
    if (presets_full(g)) {
        notes_.push_back({"too many presets", ""});
        return false;
    }
    std::string name = next_name(g), path = preset_file(g, name);
    store_preset(-1, g, path, name, p, gains, now);
    Pending& e = pending_[path];
    e.keep_slot = out;
    e.keep_fork = fork ? fork : ++forks_[out];
    if (!fork)
        kept_now_.push_back(path);
    e.keep_from = from;
    e.keep_origin = origin;
    e.keep_profile = p;
    std::copy(gains, gains + fa::kEqStageBands, e.keep_gains);
    notes_.push_back({"custom saved", name});
    return true;
}

bool EqStore::keep_custom(int out, bool g, int64_t now)
{
    if (!unsaved(out, g, custom_[out], gains_[out]))
        return true;
    std::string from = g ? presets_[out] : keys_[out], origin = g ? gorigin_[out] : origin_[out];
    if (listed_once_)
        return keep_curve(out, g, custom_[out], gains_[out], from, origin, 0, now);
    Stash k;
    k.out = out;
    k.graphic = g;
    k.fork = ++forks_[out];
    k.from = from;
    k.origin = origin;
    k.profile = custom_[out];
    std::copy(gains_[out], gains_[out] + fa::kEqStageBands, k.gains);
    stash_now_.push_back(stash_.size());
    stash_.push_back(k);
    return true;
}

bool EqStore::keep_pair(int out, int64_t now)
{
    bool p = unsaved(out, false, custom_[out], gains_[out]), g = unsaved(out, true, custom_[out], gains_[out]);
    if (!listed_once_)
        return !p && !g;
    if ((p && presets_full(false)) || (g && presets_full(true))) {
        notes_.push_back({"too many presets", ""});
        return false;
    }
    return keep_custom(out, false, now) && keep_custom(out, true, now);
}

void EqStore::keep_stamp(int out)
{
    for (const std::string& path : kept_now_) {
        auto it = pending_.find(path);
        if (it != pending_.end() && it->second.keep_slot == out)
            it->second.keep_fork = forks_[out];
    }
    for (size_t i : stash_now_)
        if (i < stash_.size() && stash_[i].out == out)
            stash_[i].fork = forks_[out];
    kept_now_.clear();
    stash_now_.clear();
}

bool EqStore::pick_default(int out, int64_t now)
{
    if (!own(out))
        return false;
    EqEar was = ear_of(out);
    kept_now_.clear();
    stash_now_.clear();
    if (!keep_pair(out, now))
        return false;
    for (const std::string& path : kept_now_) {
        auto it = pending_.find(path);
        if (it != pending_.end()) {
            it->second.keep_id = headset_;
            it->second.keep_ear = was;
        }
    }
    unfork(now);
    keep_stamp(out);
    return true;
}

void EqStore::undo_fork(int out, bool g, const EqProfileI& p, const int gains[fa::kEqStageBands],
                        const std::string& from, const std::string& origin, int64_t now)
{
    if (g) {
        std::copy(gains, gains + fa::kEqStageBands, gains_[out]);
        presets_[out] = from;
        gorigin_[out] = origin;
        stale_[out] = true;
        gdirty_[out] = true;
        gdirty_by_[out] = by_;
        gchanged_[out] = now;
        changed(out, false, now);
    } else {
        custom_[out] = p;
        keys_[out] = from;
        origin_[out] = origin;
        changed(out, true, now);
    }
}

std::string EqStore::origin(int out) const
{
    bool g = graphic_[out];
    const std::string& o = g ? gorigin_[out] : origin_[out];
    if (!listed_once_ || (g ? presets_[out] : keys_[out]) != "custom" || o.empty() || !device(o))
        return "";
    return (g ? graphic_source(o) != nullptr : source(o) != nullptr) ? o : "";
}

bool EqStore::reset_custom(int out, int64_t now)
{
    if (graphic_[out] || keys_[out] != "custom")
        return false;
    touch(out, now);
    custom_[out] = eq_fresh();
    origin_[out].clear();
    forks_[out]++;
    changed(out, true, now);
    return true;
}

bool EqStore::update_preset(int out, bool g, const std::string& path, const std::string& name, int64_t now,
                            EqRefusal* why)
{
    bool ok = graphic_[out] == g && !path.empty() && origin(out) == path && preset_name(path) == name &&
              preset_taken(g, name, "") == path &&
              (g ? save_graphic(out, gains_[out], name, true, now, why)
                 : save_preset(out, custom_[out], name, true, now, why));
    if (!ok)
        notes_.push_back({"preset not saved", name});
    return ok;
}

uint64_t EqStore::keep_seq(int out, bool g) const
{
    uint64_t seq = 0;
    for (const auto& e : pending_)
        if (persist_ && e.second.keep_slot == out && e.second.graphic == g)
            seq = std::max(seq, e.second.seq);
    return seq;
}

bool EqStore::stashed(int out, bool g) const
{
    return std::any_of(stash_.begin(), stash_.end(), [&](const Stash& k) { return k.out == out && k.graphic == g; });
}

bool EqStore::store_held(int out, bool g) const { return stashed(out, g) || (!flushing_ && keep_seq(out, g)); }

bool EqStore::writes_held() const
{
    if (!parked_.empty())
        return true;
    for (int o = 0; o < kEqSlots; o++)
        if ((dirty_[o] && store_held(o, false)) || (gdirty_[o] && store_held(o, true)))
            return true;
    return false;
}

void EqStore::park(int out, bool g, const std::string& path, bool unlink)
{
    unpark(path);
    Parked h;
    h.path = path;
    h.unlink = unlink;
    h.out = out;
    h.graphic = g;
    h.seq = keep_seq(out, g);
    h.stash = !h.seq && stashed(out, g);
    if (unlink) {
        h.keep = dir_ + "/eq-ear";
    } else {
        std::string t = g ? eq_graphic_text(gains_[out]) : eq_custom_text(custom_[out]);
        h.data.assign(t.begin(), t.end());
    }
    parked_.push_back(std::move(h));
}

void EqStore::unpark(const std::string& path)
{
    parked_.erase(std::remove_if(parked_.begin(), parked_.end(), [&](const Parked& h) { return h.path == path; }),
                  parked_.end());
}

std::vector<std::pair<std::string, std::string>> EqStore::profile_choices(int slot) const
{
    std::vector<std::pair<std::string, std::string>> out{{"off", "off"}};
    if (slot == kEqSlots - 1 && !headset_.empty())
        out.insert(out.begin(), {"default", "default (" + default_text() + ")"});
    for (const EqSource& s : sources_)
        out.push_back({s.path, s.name});
    out.push_back({"custom", "custom"});
    return out;
}

std::vector<std::pair<std::string, std::string>> EqStore::preset_choices(int slot) const
{
    std::vector<std::pair<std::string, std::string>> out{{"off", "off"}, {"flat", "flat"}};
    if (slot == kEqSlots - 1 && !headset_.empty())
        out.insert(out.begin(), {"default", "default (" + default_text() + ")"});
    for (const EqGraphicSource& g : graphics_)
        out.push_back({g.path, g.name});
    out.push_back({"custom", "custom"});
    return out;
}

bool EqStore::set_profile(int out, const std::string& key, int64_t now)
{
    if (key == "default")
        return pick_default(out, now);
    if (key == keys_[out] && !following(out))
        return false;
    touch(out, now);
    keys_[out] = key;
    forks_[out]++;
    changed(out, false, now);
    return true;
}

bool EqStore::set_preset(int out, const std::string& key, int64_t now)
{
    if (key == "default")
        return pick_default(out, now);
    if (key == presets_[out] && !following(out))
        return false;
    touch(out, now);
    presets_[out] = key;
    forks_[out]++;
    stale_[out] = true;
    changed(out, false, now);
    return true;
}

bool EqStore::set_mode(int out, bool graphic, int64_t now)
{
    if (graphic == graphic_[out])
        return false;
    return cycle_mode(out, now);
}

EqProfileI* EqStore::editable(int out, int64_t now)
{
    if (keys_[out] != "custom" && !keep_custom(out, false, now))
        return nullptr;
    keep_stamp(out);
    touch(out, now);
    if (keys_[out] != "custom") {
        origin_[out] = device(keys_[out]) && source(keys_[out]) ? keys_[out] : "";
        if (const EqSource* s = source(keys_[out])) {
            custom_[out] = s->profile;
            custom_[out].auto_preamp = false;
        }
        keys_[out] = "custom";
        changed(out, true, now);
    }
    return &custom_[out];
}

bool EqStore::step_preamp(int out, int delta, bool coarse, int64_t now)
{
    if (!listed(out))
        return false;
    return set_preamp(out, snap(shown(out).preamp10, coarse ? 10 : 1, delta), now);
}

bool EqStore::set_preamp(int out, int preamp10, int64_t now)
{
    if (!listed(out))
        return false;
    int v = std::clamp(preamp10, kPreampMin, kPreampMax);
    if (v == shown(out).preamp10)
        return false;
    EqProfileI* p = editable(out, now);
    if (!p)
        return false;
    p->preamp10 = v;
    changed(out, true, now);
    return true;
}

bool EqStore::step_band(int out, int band, EqField f, int delta, bool coarse, int64_t now)
{
    if (!listed(out) || band < 0 || band >= shown(out).count)
        return false;
    const EqBandI& b = shown(out).bands[band];
    switch (f) {
    case EqField::Type:
        return set_band(out, band, f, ((type_index(b.type) + delta) % 4 + 4) % 4, now);
    case EqField::Freq: {
        int n = coarse ? 6 : 1;
        int g = b.grid;
        if (g < 0) {
            g = grid_near(b.milli_hz, delta);
            n--;
        }
        return set_band(out, band, f, eq_grid_milli_hz(std::clamp(g + (delta > 0 ? n : -n), 0, kEqGrid - 1)), now);
    }
    case EqField::Gain:
        return set_band(out, band, f, snap(b.gain10, coarse ? 10 : 1, delta), now);
    case EqField::Q:
        return set_band(out, band, f, snap(b.q100, coarse ? 100 : 10, delta), now);
    }
    return false;
}

bool EqStore::set_band(int out, int band, EqField f, int value, int64_t now)
{
    if (!listed(out) || band < 0 || band >= shown(out).count)
        return false;
    EqBandI b = shown(out).bands[band];
    switch (f) {
    case EqField::Type:
        b.type = kTypes[std::clamp(value, 0, 3)];
        break;
    case EqField::Freq:
        b.milli_hz = std::clamp(value, eq_grid_milli_hz(0), eq_grid_milli_hz(kEqGrid - 1));
        b.grid = -1;
        for (int g = 0; g < kEqGrid; g++)
            if (eq_grid_milli_hz(g) == b.milli_hz)
                b.grid = g;
        break;
    case EqField::Gain:
        b.gain10 = std::clamp(value, kGainMin, kGainMax);
        break;
    case EqField::Q:
        b.q100 = std::clamp(value, kQMin, kQMax);
        break;
    }
    const EqBandI& was = shown(out).bands[band];
    if (b.type == was.type && b.grid == was.grid && b.milli_hz == was.milli_hz && b.gain10 == was.gain10 &&
        b.q100 == was.q100)
        return false;
    EqProfileI* p = editable(out, now);
    if (!p)
        return false;
    p->bands[band] = b;
    changed(out, true, now);
    return true;
}

bool EqStore::add_band(int out, int64_t now)
{
    if (!listed(out) || shown(out).count >= fa::kEqStageBands)
        return false;
    EqProfileI* p = editable(out, now);
    if (!p)
        return false;
    p->bands[p->count++] = eq_fresh().bands[0];
    changed(out, true, now);
    return true;
}

bool EqStore::remove_band(int out, int64_t now)
{
    if (!listed(out) || shown(out).count <= 1)
        return false;
    EqProfileI* p = editable(out, now);
    if (!p)
        return false;
    p->count--;
    changed(out, true, now);
    return true;
}

bool EqStore::remove_band(int out, int band, int64_t now)
{
    if (!listed(out) || shown(out).count <= 1 || band < 0 || band >= shown(out).count)
        return false;
    EqProfileI* p = editable(out, now);
    if (!p)
        return false;
    std::copy(p->bands + band + 1, p->bands + p->count, p->bands + band);
    p->count--;
    changed(out, true, now);
    return true;
}

bool EqStore::cycle_mode(int out, int64_t now)
{
    touch(out, now);
    graphic_[out] = !graphic_[out];
    forks_[out]++;
    changed(out, false, now);
    return true;
}

bool EqStore::step_gain(int out, int band, int delta, bool coarse, int64_t now)
{
    if (!graphic_[out] || presets_[out] == "off" || preset_missing(out) || band < 0 || band >= fa::kEqStageBands)
        return false;
    return set_gain(out, band, snap(gain(out, band), coarse ? 10 : 1, delta), now);
}

bool EqStore::set_gain(int out, int band, int gain10, int64_t now)
{
    if (!graphic_[out] || presets_[out] == "off" || preset_missing(out) || band < 0 || band >= fa::kEqStageBands)
        return false;
    int v = std::clamp(gain10, kGainMin, kGainMax);
    if (v == gain(out, band))
        return false;
    if (presets_[out] != "custom" && !keep_custom(out, true, now))
        return false;
    keep_stamp(out);
    touch(out, now);
    if (presets_[out] != "custom") {
        gorigin_[out] = device(presets_[out]) && graphic_source(presets_[out]) ? presets_[out] : "";
        int base[fa::kEqStageBands];
        for (int i = 0; i < fa::kEqStageBands; i++)
            base[i] = gain(out, i);
        std::copy(base, base + fa::kEqStageBands, gains_[out]);
        presets_[out] = "custom";
    }
    gains_[out][band] = v;
    stale_[out] = true;
    changed(out, false, now);
    gdirty_[out] = true;
    gdirty_by_[out] = by_;
    gchanged_[out] = now;
    return true;
}

EqSnap EqStore::snapshot(int out) const
{
    EqSnap s;
    s.key = keys_[out];
    s.preset = presets_[out];
    s.origin = origin_[out];
    s.gorigin = gorigin_[out];
    s.custom = custom_[out];
    s.graphic = graphic_[out];
    s.on = on_[out];
    s.follow = following(out);
    s.headset = out == kEqSlots - 1 ? headset_ : std::string();
    std::copy(gains_[out], gains_[out] + fa::kEqStageBands, s.gains);
    return s;
}

void EqStore::restore(int out, const EqSnap& s, int64_t now)
{
    if (out == kEqSlots - 1 && s.headset != headset_)
        return;
    if (s.follow && own(out)) {
        unfork(now);
        return;
    }
    if (!s.follow)
        touch(out, now);
    on_[out] = s.on;
    bool peq = !(custom_[out] == s.custom), geq = !std::equal(s.gains, s.gains + fa::kEqStageBands, gains_[out]);
    keys_[out] = s.key;
    custom_[out] = s.custom;
    graphic_[out] = s.graphic;
    presets_[out] = s.preset;
    origin_[out] = s.origin;
    gorigin_[out] = s.gorigin;
    std::copy(s.gains, s.gains + fa::kEqStageBands, gains_[out]);
    stale_[out] = true;
    forks_[out]++;
    changed(out, peq, now);
    if (geq) {
        gdirty_[out] = true;
        gdirty_by_[out] = by_;
        gchanged_[out] = now;
    }
}

int64_t EqStore::due() const
{
    int64_t d = -1;
    if (ear_dirty_ && (d < 0 || ear_at_ + kDelay < d))
        d = ear_at_ + kDelay;
    for (int o = 0; o < kEqSlots; o++) {
        if (dirty_[o] && !store_held(o, false) && (d < 0 || changed_[o] + kDelay < d))
            d = changed_[o] + kDelay;
        if (gdirty_[o] && !store_held(o, true) && (d < 0 || gchanged_[o] + kDelay < d))
            d = gchanged_[o] + kDelay;
        if (stale_[o])
            d = 0;
    }
    return d;
}

bool EqStore::tick(int64_t now)
{
    bool wrote = false;
    uint64_t below = persist_ ? persist_->done_below() : 0;
    if (persist_ && !exports_.empty()) {
        bool made = false;
        for (const PersistMade& m : persist_->take_made(exports_)) {
            exports_.erase(std::remove(exports_.begin(), exports_.end(), m.seq), exports_.end());
            std::string n = m.name;
            for (const std::string& tail : {std::string(" ParametricEQ.txt"), std::string(".ini")})
                if (n.size() > tail.size() && n.compare(n.size() - tail.size(), tail.size(), tail) == 0)
                    n.resize(n.size() - tail.size());
            notes_.push_back(m.err ? eq_card_note(m.err, unfinished_) : std::make_pair(std::string("exported"), n));
            made = made || !m.err;
            exported_.push_back(m);
        }
        for (uint64_t q : exports_)
            if (q < below)
                exported_.push_back({q, "", ECANCELED});
        exports_.erase(std::remove_if(exports_.begin(), exports_.end(), [below](uint64_t q) { return q < below; }),
                       exports_.end());
        if (made) {
            bool card;
            {
                std::lock_guard<std::mutex> l(mu_);
                card = card_;
            }
            relist(card);
        }
    }
    std::vector<uint64_t> mine;
    for (const auto& e : pending_) {
        mine.push_back(e.second.seq);
        if (e.second.wait)
            mine.push_back(e.second.wait);
    }
    std::vector<uint64_t> failed = persist_ && !mine.empty() ? persist_->take_failed(mine) : std::vector<uint64_t>();
    failed.insert(failed.end(), lost_.begin(), lost_.end());
    failed.insert(failed.end(), later_.begin(), later_.end());
    lost_.clear();
    for (uint64_t f : failed) {
        std::string old_path, new_path, old_name;
        for (auto w = pending_.begin(); w != pending_.end();) {
            if (w->second.wait != f) {
                ++w;
                continue;
            }
            old_path = w->first;
            new_path = w->second.to;
            old_name = w->second.name;
            if (w->second.prior) {
                Pending back = *w->second.prior;
                w->second = back;
                ++w;
            } else {
                w = pending_.erase(w);
            }
            merge();
            rev_++;
        }
        auto it = std::find_if(pending_.begin(), pending_.end(), [f](const auto& e) { return e.second.seq == f; });
        if (it == pending_.end()) {
            if (old_path.empty())
                continue;
            for (int o = 0; o < kEqSlots; o++) {
                if (keys_[o] == new_path)
                    keys_[o] = old_path;
                if (presets_[o] == new_path) {
                    presets_[o] = old_path;
                    stale_[o] = true;
                }
                if (origin_[o] == new_path)
                    origin_[o] = old_path;
                if (gorigin_[o] == new_path)
                    gorigin_[o] = old_path;
            }
            repath(new_path, old_path, graphic_dir(old_path));
            notes_.push_back({"preset not renamed", old_name});
            continue;
        }
        const Pending& p = it->second;
        if (p.keep_slot >= 0) {
            parked_.erase(std::remove_if(parked_.begin(), parked_.end(),
                                         [&](const Parked& h) { return h.unlink && h.seq == p.seq; }),
                          parked_.end());
            if (forks_[p.keep_slot] == p.keep_fork && p.keep_id.empty()) {
                undo_fork(p.keep_slot, p.graphic, p.keep_profile, p.keep_gains, p.keep_from, p.keep_origin, now);
            } else if (forks_[p.keep_slot] == p.keep_fork && p.keep_id == headset_) {
                follow_ = false;
                put_ear(p.keep_slot, p.keep_ear);
                (p.graphic ? gorigin_ : origin_)[p.keep_slot] = p.keep_origin;
                dirty_[p.keep_slot] = gdirty_[p.keep_slot] = true;
                dirty_by_[p.keep_slot] = gdirty_by_[p.keep_slot] = p.by;
                changed_[p.keep_slot] = gchanged_[p.keep_slot] = now;
                ear_changed(now);
            }
        }
        std::string to = !p.from.empty() ? p.from : p.back.empty() ? "custom" : p.back, path = it->first;
        bool stays = p.from.empty() &&
                     (p.prior || (p.graphic ? std::any_of(glisted_.begin(), glisted_.end(),
                                                          [&](const EqGraphicSource& g) { return g.path == path; })
                                            : std::any_of(listed_.begin(), listed_.end(),
                                                          [&](const EqSource& e) { return e.path == path; })));
        if (p.save && !stays)
            repath(it->first, to, p.graphic);
        for (int o = 0; o < kEqSlots && !p.from.empty(); o++) {
            if (origin_[o] == it->first)
                origin_[o] = p.from;
            if (gorigin_[o] == it->first)
                gorigin_[o] = p.from;
        }
        for (int o = 0; o < kEqSlots && p.save; o++) {
            if (((p.kept >> o) & 1) || (stays && o != p.saver))
                continue;
            bool moved = keys_[o] == it->first || presets_[o] == it->first;
            if (moved && !stays && (to == "custom" || to == "off")) {
                origin_[o].clear();
                gorigin_[o].clear();
            }
            if (keys_[o] == it->first)
                keys_[o] = to;
            if (presets_[o] == it->first) {
                presets_[o] = to;
                stale_[o] = true;
            }
            if (moved && o == p.saver && p.mode >= 0)
                graphic_[o] = p.mode != 0;
        }
        std::string was = p.from.empty() ? "" : preset_name(p.from);
        if (!p.from.empty())
            notes_.push_back({"preset not renamed", was.empty() ? p.name : was});
        else if (std::find(later_.begin(), later_.end(), f) == later_.end())
            notes_.push_back({p.save ? "preset not saved" : "preset not deleted", p.name});
        if (p.prior) {
            Pending back = *p.prior;
            it->second = back;
        } else {
            pending_.erase(it);
        }
        merge();
        rev_++;
    }
    later_.clear();
    for (auto& e : pending_) {
        if (e.second.wait && e.second.wait < below) {
            e.second.seq = drop_file(e.first, e.second.graphic ? dir_ + "/eq/graphic" : dir_ + "/eq", e.second.by);
            e.second.wait = 0;
        }
        if (e.second.keep_slot >= 0 && (!persist_ || e.second.seq < below))
            e.second.keep_slot = -1;
    }
    if (ear_dirty_ && now - ear_at_ >= kDelay) {
        ear_dirty_ = false;
        wrote = true;
        if (persist_) {
            std::string t = ear_text();
            put_file(dir_ + "/eqear.ini", std::vector<uint8_t>(t.begin(), t.end()));
        }
    }
    for (auto h = parked_.begin(); h != parked_.end();) {
        bool newer = false;
        for (int o = 0; o < kEqSlots; o++)
            newer = newer || (dirty_[o] && store_path(o) == h->path) || (gdirty_[o] && graphic_path(o) == h->path);
        uint64_t seq = h->seq;
        if (!newer && (h->stash || (!flushing_ && std::any_of(pending_.begin(), pending_.end(), [seq](const auto& e) {
                                        return e.second.keep_slot >= 0 && e.second.seq == seq;
                                    })))) {
            ++h;
            continue;
        }
        if (!newer && persist_) {
            wrote = true;
            if (h->unlink)
                drop_file(h->path, h->keep);
            else
                put_file(h->path, h->data);
        }
        h = parked_.erase(h);
    }
    for (int o = 0; o < kEqSlots; o++) {
        if (dirty_[o] && now - changed_[o] >= kDelay && !store_held(o, false)) {
            dirty_[o] = false;
            wrote = true;
            if (persist_) {
                std::string s = eq_custom_text(custom_[o]);
                put_file(store_path(o), std::vector<uint8_t>(s.begin(), s.end()), dirty_by_[o]);
            }
        }
        if (gdirty_[o] && now - gchanged_[o] >= kDelay && !store_held(o, true)) {
            gdirty_[o] = false;
            wrote = true;
            if (persist_) {
                std::string s = eq_graphic_text(gains_[o]);
                put_file(graphic_path(o), std::vector<uint8_t>(s.begin(), s.end()), gdirty_by_[o]);
            }
        }
    }
    return wrote;
}

void EqStore::flush()
{
    if (ear_dirty_)
        ear_at_ = INT64_MIN / 2;
    for (int o = 0; o < kEqSlots; o++) {
        if (dirty_[o])
            changed_[o] = INT64_MIN / 2;
        if (gdirty_[o])
            gchanged_[o] = INT64_MIN / 2;
    }
    flushing_ = true;
    tick(0);
    flushing_ = false;
}

EqPaneRows eq_pane_rows(const EqStore& s, int out)
{
    EqPaneRows r;
    int base = out % kEqOutputs, c = eq_correction_slot(base);
    uint32_t cap = s.cap(base), level = cap & 3;
    EqLevels lv = s.levels(base), one = s.levels(base, true);
    bool dop = s.dop(base);
    int trim10 = -5 * s.trim(base);
    r.capped = level == 2 || (level == 1 && out < kEqOutputs);
    r.total = r.capped || level == 1 || (s.on(c) && s.active(c)) || (dop && s.on(out) && s.active(out));
    if (r.capped) {
        r.corrects = level == 1 && s.on(c) && s.active(c);
        r.total_off = (r.corrects ? "correction eq only at " : "eq off at ") + eq_cap_text(cap);
    } else if (dop && r.total) {
        r.total_off = "eq off for dop";
    } else if (level == 1 || (r.total && lv.has_preamp)) {
        r.has_total = true;
        r.total10 = level == 1 ? s.shown(c).preamp10 + trim10 : lv.preamp10;
    }
    bool graphic = s.graphic(out);
    r.peak = !graphic && s.on(out) && s.listed(out);
    r.has_peak = level == 2 || (level == 1 ? one.has_peak : dop || lv.has_peak);
    if (r.has_peak)
        r.peak10 = level == 1 ? one.peak10 + trim10 : dop || level == 2 ? trim10 : lv.peak10;
    if (s.listed_once() && (graphic ? s.preset(out) : s.key(out)) == "custom") {
        r.acts.push_back(EqAct::Save);
        r.origin = s.origin(out);
        if (!r.origin.empty())
            r.acts.push_back(EqAct::Update);
        if (!graphic)
            r.acts.push_back(EqAct::Reset);
    } else if (s.device_preset(out)) {
        r.acts.push_back(EqAct::Delete);
        r.acts.push_back(EqAct::Rename);
        if (!board::kHosted)
            r.acts.push_back(EqAct::Export);
    }
    return r;
}

}

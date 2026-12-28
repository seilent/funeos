#include "wpactl.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <string_view>

#include "../lib/seal.h"
#include "../lib/util.h"

namespace fd {

namespace {

int hexv(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

bool printable(std::string_view s)
{
    for (unsigned char c : s)
        if (c < 0x20 || c > 0x7e)
            return false;
    return true;
}

bool number(const std::string& s)
{
    if (s.empty())
        return false;
    for (char c : s)
        if (c < '0' || c > '9')
            return false;
    return true;
}

std::vector<std::string_view> views(std::string_view s, char sep)
{
    std::vector<std::string_view> out;
    out.reserve((size_t)std::count(s.begin(), s.end(), sep) + 1);
    size_t at = 0;
    for (;;) {
        size_t e = s.find(sep, at);
        out.push_back(s.substr(at, e == std::string_view::npos ? std::string_view::npos : e - at));
        if (e == std::string_view::npos)
            return out;
        at = e + 1;
    }
}

std::vector<std::string> fields(const std::string& s, char sep)
{
    std::vector<std::string_view> v = views(s, sep);
    return std::vector<std::string>(v.begin(), v.end());
}

std::string last_word(const std::string& line, const char* key)
{
    std::string k = std::string(" ") + key + "=";
    size_t at = line.rfind(k);
    if (at == std::string::npos)
        return "";
    size_t s = at + k.size(), e = line.find(' ', s);
    return line.substr(s, e == std::string::npos ? std::string::npos : e - s);
}

std::string unquote(std::string_view v)
{
    return std::string(v.size() >= 2 && v.front() == '"' && v.back() == '"' ? v.substr(1, v.size() - 2) : v);
}

constexpr size_t kPskHex = 64;
constexpr size_t kPskBytes = 32;
constexpr unsigned kPskRounds = 4096;

void put_hex(std::string& out, std::string_view bytes)
{
    static const char d[] = "0123456789abcdef";
    for (unsigned char c : bytes) {
        out += d[c >> 4];
        out += d[c & 15];
    }
}

bool put_key(std::string& out, [[maybe_unused]] const std::string& ssid, std::string_view psk)
{
    if (!wpa_psk_ok(psk))
        return false;
    if (psk.size() == kPskHex) {
        out.append(psk);
        return true;
    }
#if FD_NET
    uint8_t k[kPskBytes];
    bool good = seal_pbkdf2_sha1(psk, ssid, kPskRounds, k, sizeof k);
    if (good)
        put_hex(out, std::string_view((const char*)k, sizeof k));
    explicit_bzero(k, sizeof k);
    return good;
#else
    return false;
#endif
}

bool conf_ssid(const std::string& v, std::string& out)
{
    out.clear();
    if (v.size() >= 2 && v[0] == '"') {
        size_t e = v.rfind('"');
        if (e == 0)
            return false;
        out = v.substr(1, e - 1);
        return true;
    }
    if (v.size() >= 3 && v[0] == 'P' && v[1] == '"' && v.back() == '"')
        return wpa_unescape(v.substr(2, v.size() - 3), out);
    if (v.empty() || v.size() % 2)
        return false;
    for (size_t i = 0; i < v.size(); i += 2) {
        int a = hexv(v[i]), b = hexv(v[i + 1]);
        if (a < 0 || b < 0)
            return false;
        out += (char)(a * 16 + b);
    }
    return true;
}

std::string word(const std::string& line, const char* key)
{
    std::string k = std::string(key) + "=";
    size_t at = 0;
    while ((at = line.find(k, at)) != std::string::npos) {
        if (at == 0 || line[at - 1] == ' ' || line[at - 1] == '[') {
            size_t s = at + k.size(), e = line.find_first_of(" ]", s);
            return line.substr(s, e == std::string::npos ? std::string::npos : e - s);
        }
        at += k.size();
    }
    return "";
}

constexpr std::string_view kPskKey = "\tpsk=";

struct ConfBlock {
    size_t psk = std::string::npos, ssid_at = std::string::npos, end = 0;
    std::string ssid;
    bool open = false, ok = false;
};

std::vector<std::string_view> conf_lines(const std::string& conf)
{
    std::vector<std::string_view> lines = views(conf, '\n');
    if (lines.back().empty())
        lines.pop_back();
    return lines;
}

std::string_view conf_strip(std::string_view l)
{
    size_t end = l.find('#'), s = 0;
    while (end != std::string_view::npos) {
        size_t q = l.find('"', s);
        if (q == std::string_view::npos || q > end)
            break;
        q = l.find('"', q + 1);
        if (q == std::string_view::npos)
            break;
        s = q + 1;
        if (s > end)
            end = l.find('#', s);
    }
    return trim_view(l.substr(0, end));
}

std::vector<ConfBlock> conf_blocks(const std::vector<std::string_view>& lines)
{
    std::vector<ConfBlock> blocks;
    bool in = false;
    for (size_t i = 0; i < lines.size(); i++) {
        std::string_view l = conf_strip(lines[i]);
        if (!in && l == "network={") {
            in = true;
            blocks.push_back({});
        } else if (in && l == "}") {
            in = false;
            blocks.back().end = i;
        } else if (in && l.compare(0, 5, "ssid=") == 0) {
            blocks.back().ok = conf_ssid(std::string(trim_view(lines[i]).substr(5)), blocks.back().ssid);
            blocks.back().ssid_at = i;
        } else if (in && l == "key_mgmt=NONE") {
            blocks.back().open = true;
        } else if (in && l.compare(0, 4, "psk=") == 0) {
            blocks.back().psk = i;
        }
    }
    if (in)
        blocks.pop_back();
    return blocks;
}

void conf_text(const std::vector<std::string_view>& lines, std::string& out)
{
    size_t total = 0;
    for (std::string_view l : lines)
        total += l.size() + 1;
    out.clear();
    out.reserve(total);
    for (std::string_view l : lines)
        out.append(l).push_back('\n');
}

void wipe_all(std::deque<std::string>& own)
{
    for (std::string& s : own)
        wipe_text(s);
}

}

bool wpa_unescape(const std::string& in, std::string& out)
{
    out.clear();
    for (size_t i = 0; i < in.size(); i++) {
        char c = in[i];
        if (c != '\\') {
            out += c;
            continue;
        }
        if (++i >= in.size())
            return false;
        switch (in[i]) {
        case '\\':
            out += '\\';
            break;
        case '"':
            out += '"';
            break;
        case 'n':
            out += '\n';
            break;
        case 'r':
            out += '\r';
            break;
        case 't':
            out += '\t';
            break;
        case 'e':
            out += '\x1b';
            break;
        case 'x': {
            int a = i + 1 < in.size() ? hexv(in[i + 1]) : -1, b = i + 2 < in.size() ? hexv(in[i + 2]) : -1;
            if (a < 0 || b < 0)
                return false;
            out += (char)(a * 16 + b);
            i += 2;
            break;
        }
        default:
            return false;
        }
    }
    return true;
}

std::string wpa_kv(const std::string& reply, const char* key)
{
    size_t k = strlen(key), at = 0;
    while (at < reply.size()) {
        size_t e = reply.find('\n', at);
        if (e == std::string::npos)
            e = reply.size();
        if (e - at > k && reply.compare(at, k, key) == 0 && reply[at + k] == '=')
            return reply.substr(at + k + 1, e - at - k - 1);
        at = e + 1;
    }
    return "";
}

bool wpa_bss(const std::string& reply, WpaBss& out)
{
    out = WpaBss{};
    std::string id = wpa_kv(reply, "id");
    if (!number(id))
        return false;
    out.id = atoi(id.c_str());
    out.bssid = wpa_kv(reply, "bssid");
    out.freq = atoi(wpa_kv(reply, "freq").c_str());
    out.level = atoi(wpa_kv(reply, "level").c_str());
    out.flags = wpa_kv(reply, "flags");
    return wpa_unescape(wpa_kv(reply, "ssid"), out.ssid);
}

std::vector<WpaNet> wpa_networks(const std::string& reply)
{
    std::vector<WpaNet> out;
    bool head = true;
    for (const std::string& line : fields(reply, '\n')) {
        if (head) {
            head = false;
            continue;
        }
        std::vector<std::string> f = fields(line, '\t');
        if (f.size() < 4 || !number(f[0]))
            continue;
        WpaNet n;
        n.id = atoi(f[0].c_str());
        if (!wpa_unescape(f[1], n.ssid))
            continue;
        n.current = f[3].find("[CURRENT]") != std::string::npos;
        n.disabled = f[3].find("[DISABLED]") != std::string::npos;
        n.temp = f[3].find("[TEMP-DISABLED]") != std::string::npos;
        out.push_back(n);
    }
    return out;
}

bool wpa_only_24(const std::string& reply)
{
    int n = 0;
    for (const std::string& line : fields(reply, '\n')) {
        std::vector<std::string> f = fields(line, ' ');
        if (f.size() < 5 || !f[0].empty() || !number(f[1]) || f[2] != "=" || !number(f[3]) || f[4] != "MHz")
            continue;
        if (atoi(f[3].c_str()) >= 2500)
            return false;
        n++;
    }
    return n > 0;
}

WpaEvent wpa_event(const std::string& line)
{
    WpaEvent e;
    size_t at = 0;
    if (!line.empty() && line[0] == '<') {
        at = line.find('>');
        if (at == std::string::npos)
            return e;
        at++;
    }
    std::string s = line.substr(at);
    while (!s.empty() && (s.back() == '\n' || s.back() == ' '))
        s.pop_back();
    auto is = [&](const char* name) { return s.compare(0, strlen(name), name) == 0; };
    auto id = [&]() {
        std::string v = word(s, "id");
        return number(v) ? atoi(v.c_str()) : -1;
    };
    if (is("CTRL-EVENT-SCAN-RESULTS")) {
        e.type = WpaEvent::ScanResults;
    } else if (is("CTRL-EVENT-SCAN-FAILED")) {
        e.type = WpaEvent::ScanFailed;
    } else if (is("CTRL-EVENT-CONNECTED")) {
        e.type = WpaEvent::Connected;
        e.id = id();
        size_t to = s.find("Connection to ");
        if (to != std::string::npos)
            e.bssid = s.substr(to + 14, 17);
    } else if (is("CTRL-EVENT-DISCONNECTED") || is("CTRL-EVENT-ASSOC-REJECT")) {
        e.type = WpaEvent::Disconnected;
        e.bssid = word(s, "bssid");
        e.reason = last_word(s, "reason");
    } else if (is("CTRL-EVENT-SSID-TEMP-DISABLED")) {
        e.type = WpaEvent::TempDisabled;
        e.id = id();
        e.reason = last_word(s, "reason");
    } else if (is("CTRL-EVENT-NETWORK-NOT-FOUND")) {
        e.type = WpaEvent::NotFound;
    } else if (is("CTRL-EVENT-TERMINATING")) {
        e.type = WpaEvent::Terminating;
    }
    return e;
}

WifiSec wpa_security(const std::string& flags)
{
    bool psk = false, other = false;
    size_t at = 0;
    while ((at = flags.find('[', at)) != std::string::npos) {
        size_t e = flags.find(']', at);
        if (e == std::string::npos)
            break;
        std::string f = flags.substr(at + 1, e - at - 1);
        at = e;
        if (f == "WEP") {
            other = true;
            continue;
        }
        size_t dash = f.find('-');
        std::string proto = f.substr(0, dash);
        if (dash == std::string::npos || (proto != "WPA" && proto != "WPA2" && proto != "RSN" && proto != "OSEN"))
            continue;
        std::string km = f.substr(dash + 1);
        if (km.size() > 8 && km.compare(km.size() - 8, 8, "-preauth") == 0)
            km.resize(km.size() - 8);
        size_t last = km.rfind('-');
        if (last != std::string::npos)
            km.resize(last);
        for (const std::string& k : fields(km, '+'))
            (k == "PSK" ? psk : other) = true;
    }
    return psk ? WifiSec::Psk : other ? WifiSec::Unsupported : WifiSec::Open;
}

bool wpa_hidden(const std::string& ssid)
{
    for (char c : ssid)
        if (c)
            return false;
    return true;
}

std::string wpa_hex(const std::string& bytes)
{
    std::string out;
    out.reserve(bytes.size() * 2);
    put_hex(out, bytes);
    return out;
}

std::string wpa_ssid_arg(const std::string& ssid)
{
    if (printable(ssid) && ssid.find('"') == std::string::npos)
        return "\"" + ssid + "\"";
    return wpa_hex(ssid);
}

bool wpa_psk_ok(std::string_view psk)
{
    if (psk.size() == 64) {
        for (char c : psk)
            if (hexv(c) < 0)
                return false;
        return true;
    }
    return psk.size() >= 8 && psk.size() <= 63 && printable(psk);
}

bool wpa_psk_cmd(const std::string& id, const std::string& ssid, const std::string& psk, std::string& cmd)
{
    constexpr std::string_view kSet = "SET_NETWORK ", kPsk = " psk ";
    cmd.reserve(kSet.size() + id.size() + kPsk.size() + kPskHex);
    cmd.append(kSet).append(id).append(kPsk);
    if (put_key(cmd, ssid, psk))
        return true;
    wipe_text(cmd);
    return false;
}

std::string wpa_redact(const std::string& cmd)
{
    size_t a = cmd.find(' ');
    if (cmd.compare(0, a, "SET_NETWORK") == 0) {
        size_t b = a == std::string::npos ? a : cmd.find(' ', a + 1);
        size_t c = b == std::string::npos ? b : cmd.find(' ', b + 1);
        return c == std::string::npos ? cmd : cmd.substr(0, c) + " <redacted>";
    }
    std::vector<std::string> f = fields(cmd, ' ');
    std::string out = f[0];
    for (size_t i = 1; i < f.size(); i++) {
        if (!number(f[i]) && f[i] != "all" && f[i].compare(0, 5, "MASK=") != 0 && f[i].compare(0, 5, "NEXT-") != 0 &&
            f[i] != "FIRST" && f[i] != "LAST")
            break;
        out += " " + f[i];
    }
    return out;
}

int wpa_conf_networks(const std::string& conf)
{
    int n = 0;
    size_t at = 0;
    for (;;) {
        size_t e = conf.find('\n', at);
        std::string_view line(conf.data() + at, (e == std::string::npos ? conf.size() : e) - at);
        if (trim_view(line) == "network={")
            n++;
        if (e == std::string::npos)
            return n;
        at = e + 1;
    }
}

std::string wifi_shown(const std::string& ssid)
{
    std::string out;
    const char* s = ssid.data();
    const char* end = s + ssid.size();
    while (s < end) {
        uint32_t c = utf8_next(s, end);
        if (c == 0xFFFD || c < 0x20 || c == 0x7f)
            out += '?';
        else
            utf8_put(out, c);
    }
    return out;
}

int wifi_txt(const std::string& text, std::vector<WifiTxtNet>& out)
{
    out.clear();
    std::vector<std::string_view> lines = views(text, '\n');
    if (lines[0].substr(0, 3) == "\xef\xbb\xbf")
        lines[0].remove_prefix(3);
    size_t nets = 0;
    for (std::string_view l : lines)
        if (l.substr(0, 5) == "ssid=")
            nets++;
    out.reserve(nets);
    bool open = false, pass = false;
    for (size_t i = 0; i < lines.size(); i++) {
        std::string_view l = lines[i];
        if (!l.empty() && l.back() == '\r')
            l.remove_suffix(1);
        int n = (int)i + 1;
        if (trim_view(l).empty()) {
            open = false;
            continue;
        }
        if (l.substr(0, 5) == "ssid=") {
            std::string v = unquote(l.substr(5));
            if (v.empty() || v.size() > 32)
                return n;
            out.push_back({v, ""});
            open = true;
            pass = false;
        } else if (l.substr(0, 9) == "password=") {
            std::string v = unquote(l.substr(9));
            bool bad = !open || pass || (!v.empty() && !wpa_psk_ok(v));
            if (!bad)
                out.back().psk.swap(v);
            wipe_text(v);
            if (bad)
                return n;
            pass = true;
        } else {
            return n;
        }
    }
    return out.empty() ? 1 : 0;
}

bool wpa_conf_add(const std::string& conf, const std::vector<WifiTxtNet>& nets, const std::string& run,
                  std::string& out)
{
    constexpr std::string_view kEnd = "\n}";
    std::deque<std::string> own;
    std::vector<std::string_view> lines = conf_lines(conf);
    if (lines.empty()) {
        own.push_back("ctrl_interface=" + run + "/ctrl");
        own.push_back("update_config=1");
        lines = {own[0], own[1]};
    }
    std::vector<ConfBlock> blocks = conf_blocks(lines);
    for (const WifiTxtNet& n : nets) {
        bool open = n.psk.empty();
        auto it = blocks.begin();
        for (; it != blocks.end(); ++it)
            if (it->ok && it->ssid == n.ssid && it->open == open)
                break;
        bool found = it != blocks.end();
        std::string_view psk;
        if (!open) {
            own.emplace_back();
            std::string& p = own.back();
            p.reserve(kPskKey.size() + kPskHex + kEnd.size());
            p.append(kPskKey);
            if (!put_key(p, n.ssid, n.psk)) {
                wipe_all(own);
                return false;
            }
            if (found && it->psk == std::string::npos)
                p.append(kEnd);
            psk = p;
        }
        if (found) {
            if (!open)
                lines[it->psk != std::string::npos ? it->psk : it->end] = psk;
            continue;
        }
        ConfBlock b;
        b.ssid = n.ssid;
        b.open = open;
        b.ok = true;
        lines.push_back("");
        lines.push_back("network={");
        own.push_back("\tssid=" + wpa_ssid_arg(n.ssid));
        lines.push_back(own.back());
        lines.push_back(open ? std::string_view("\tkey_mgmt=NONE") : psk);
        b.psk = open ? std::string::npos : lines.size() - 1;
        lines.push_back("}");
        b.end = lines.size() - 1;
        blocks.push_back(b);
    }
    conf_text(lines, out);
    wipe_all(own);
    return true;
}

int wpa_conf_mend(const std::string& conf, std::string& out, std::vector<int>& kept)
{
    kept.clear();
    std::deque<std::string> own;
    std::vector<std::string_view> lines = conf_lines(conf);
    std::vector<ConfBlock> blocks = conf_blocks(lines);
    int done = 0;
    for (size_t i = 0; i < blocks.size(); i++) {
        const ConfBlock& b = blocks[i];
        if (b.ok && b.ssid_at != std::string::npos && b.ssid.find('"') != std::string::npos) {
            std::string_view s = trim_view(lines[b.ssid_at]).substr(5);
            if (s.size() >= 2 && s.front() == '"' && s.back() == '"') {
                own.push_back("\tssid=" + wpa_hex(b.ssid));
                lines[b.ssid_at] = own.back();
                done++;
            }
        }
        if (b.psk == std::string::npos)
            continue;
        std::string_view v = trim_view(lines[b.psk]).substr(4);
        if (v.size() < 2 || v.front() != '"' || v.back() != '"')
            continue;
        std::string_view pass = v.substr(1, v.size() - 2);
        own.emplace_back();
        std::string& p = own.back();
        p.reserve(kPskKey.size() + kPskHex);
        p.append(kPskKey);
        if (!b.ok || pass.size() == kPskHex || !put_key(p, b.ssid, pass)) {
            kept.push_back((int)i + 1);
            continue;
        }
        lines[b.psk] = p;
        done++;
    }
    if (done)
        conf_text(lines, out);
    wipe_all(own);
    return done;
}

}

#include "wpactl.h"

#include <cstdlib>
#include <cstring>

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

bool printable(const std::string& s)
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

std::vector<std::string> fields(const std::string& s, char sep)
{
    std::vector<std::string> out;
    size_t at = 0;
    for (;;) {
        size_t e = s.find(sep, at);
        out.push_back(s.substr(at, e == std::string::npos ? std::string::npos : e - at));
        if (e == std::string::npos)
            return out;
        at = e + 1;
    }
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

std::string unquote(const std::string& v)
{
    return v.size() >= 2 && v.front() == '"' && v.back() == '"' ? v.substr(1, v.size() - 2) : v;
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
    } else if (is("CTRL-EVENT-DISCONNECTED")) {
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
    static const char d[] = "0123456789abcdef";
    std::string out;
    for (unsigned char c : bytes) {
        out += d[c >> 4];
        out += d[c & 15];
    }
    return out;
}

std::string wpa_ssid_arg(const std::string& ssid)
{
    if (printable(ssid) && ssid.find('"') == std::string::npos)
        return "\"" + ssid + "\"";
    return wpa_hex(ssid);
}

bool wpa_psk_ok(const std::string& psk)
{
    if (psk.size() == 64) {
        for (char c : psk)
            if (hexv(c) < 0)
                return false;
        return true;
    }
    return psk.size() >= 8 && psk.size() <= 63 && printable(psk);
}

std::string wpa_psk_arg(const std::string& psk) { return psk.size() == 64 ? psk : "\"" + psk + "\""; }

std::string wpa_redact(const std::string& cmd)
{
    std::vector<std::string> f = fields(cmd, ' ');
    std::string out = f[0];
    if (f[0] == "SET_NETWORK") {
        if (f.size() > 1)
            out += " " + f[1];
        if (f.size() > 2)
            out += " " + f[2];
        if (f.size() > 3)
            out += " <redacted>";
        return out;
    }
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
    for (const std::string& line : fields(conf, '\n'))
        if (trim(line) == "network={")
            n++;
    return n;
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
    std::string t = text.compare(0, 3, "\xef\xbb\xbf") == 0 ? text.substr(3) : text;
    std::vector<std::string> lines = fields(t, '\n');
    bool open = false, pass = false;
    for (size_t i = 0; i < lines.size(); i++) {
        std::string l = lines[i];
        if (!l.empty() && l.back() == '\r')
            l.pop_back();
        int n = (int)i + 1;
        if (trim(l).empty()) {
            open = false;
            continue;
        }
        if (l.compare(0, 5, "ssid=") == 0) {
            std::string v = unquote(l.substr(5));
            if (v.empty() || v.size() > 32)
                return n;
            out.push_back({v, ""});
            open = true;
            pass = false;
        } else if (l.compare(0, 9, "password=") == 0) {
            std::string v = unquote(l.substr(9));
            if (!open || pass || (!v.empty() && !wpa_psk_ok(v)))
                return n;
            out.back().psk = v;
            pass = true;
        } else {
            return n;
        }
    }
    return out.empty() ? 1 : 0;
}

std::string wpa_conf_add(const std::string& conf, const std::vector<WifiTxtNet>& nets, const std::string& run)
{
    struct Block {
        size_t psk = std::string::npos, end = 0;
        std::string ssid;
        bool open = false, ok = false;
    };
    std::vector<std::string> lines = fields(conf, '\n');
    if (!lines.empty() && lines.back().empty())
        lines.pop_back();
    if (lines.empty())
        lines = {"ctrl_interface=" + run + "/ctrl", "update_config=1"};
    std::vector<Block> blocks;
    bool in = false;
    for (size_t i = 0; i < lines.size(); i++) {
        std::string l = trim(lines[i]);
        if (!in && l == "network={") {
            in = true;
            blocks.push_back({});
        } else if (in && l == "}") {
            in = false;
            blocks.back().end = i;
        } else if (in && l.compare(0, 5, "ssid=") == 0) {
            blocks.back().ok = conf_ssid(l.substr(5), blocks.back().ssid);
        } else if (in && l == "key_mgmt=NONE") {
            blocks.back().open = true;
        } else if (in && l.compare(0, 4, "psk=") == 0) {
            blocks.back().psk = i;
        }
    }
    if (in)
        blocks.pop_back();
    for (const WifiTxtNet& n : nets) {
        bool open = n.psk.empty();
        std::string psk = "\tpsk=" + wpa_psk_arg(n.psk);
        auto it = blocks.begin();
        for (; it != blocks.end(); ++it)
            if (it->ok && it->ssid == n.ssid && it->open == open)
                break;
        if (it != blocks.end()) {
            if (!open && it->psk != std::string::npos)
                lines[it->psk] = psk;
            else if (!open)
                lines[it->end] = psk + "\n}";
            continue;
        }
        Block b;
        b.ssid = n.ssid;
        b.open = open;
        b.ok = true;
        lines.push_back("");
        lines.push_back("network={");
        lines.push_back("\tssid=" + wpa_ssid_arg(n.ssid));
        lines.push_back(open ? "\tkey_mgmt=NONE" : psk);
        b.psk = open ? std::string::npos : lines.size() - 1;
        lines.push_back("}");
        b.end = lines.size() - 1;
        blocks.push_back(b);
    }
    std::string out;
    for (const std::string& l : lines)
        out += l + "\n";
    return out;
}

}

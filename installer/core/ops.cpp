#include "ops.h"

#include <algorithm>

#include "../../player/sys/ext4.h"
#include "slots.h"

namespace fd::inst {

bool ext_path(Ext4& x, const std::string& path, uint64_t max, std::string& out)
{
    uint32_t ino = 2;
    for (size_t at = 1; ino && at <= path.size();) {
        size_t end = std::min(path.find('/', at), path.size());
        if (!ext_find(x, ino, path.substr(at, end - at), ino))
            return false;
        at = end + 1;
    }
    std::vector<uint8_t> node;
    return ino && ext_inode(x, ino, node) && ext_kind(x, node, 0x8000, "a path that is no regular file") &&
           ext_file(x, node, max, out);
}

std::string run_file(const std::string& name) { return std::string(kRunDir) + "/" + name; }

std::string trimmed(std::string s)
{
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ' || s.back() == '\t'))
        s.pop_back();
    size_t at = 0;
    while (at < s.size() && (s[at] == ' ' || s[at] == '\t'))
        at++;
    return s.substr(at);
}

std::string upper_first(std::string s)
{
    if (!s.empty() && s[0] >= 'a' && s[0] <= 'z')
        s[0] = (char)(s[0] - 'a' + 'A');
    return s;
}

std::string head_word(const std::string& s) { return s.substr(0, s.find(' ')); }

std::vector<std::string> lines_of(const std::string& text)
{
    std::vector<std::string> out;
    size_t at = 0;
    while (at < text.size()) {
        size_t end = text.find('\n', at);
        std::string l = text.substr(at, end == std::string::npos ? std::string::npos : end - at);
        if (!l.empty() && l.back() == '\r')
            l.pop_back();
        out.push_back(l);
        if (end == std::string::npos)
            break;
        at = end + 1;
    }
    return out;
}

int battery_level(const std::string& v)
{
    std::string s = trimmed(v);
    if (s.empty() || s.size() > 3 || s.find_first_not_of("0123456789") != std::string::npos)
        return -1;
    int n = std::stoi(s);
    return n <= 100 ? n : -1;
}

bool dx160_props(Adb& a, std::vector<std::string>& props)
{
    std::string out;
    int rc = -1;
    bool ok = sh(a, "getprop ro.product.model; getprop ro.product.brand; getprop ro.board.platform; getprop "
                    "ro.product.firmware; getprop ro.build.display.id; getprop ro.debuggable; getprop ro.serialno",
                 out, rc) && rc == 0;
    props = lines_of(out);
    props.resize(7);
    for (std::string& p : props)
        p = trimmed(p);
    return ok;
}

bool dx160_model(const std::vector<std::string>& props)
{
    return props.size() == 7 && props[0] == "DX160" && props[1] == "iBasso" && props[2] == "rk3368";
}

std::string dx160_board(Adb& a) { return sh_text(a, "cat /etc/funeos/board"); }

std::string quoted(const std::string& s)
{
    std::string q = "'";
    for (char c : s)
        q += c == '\'' ? std::string("'\\''") : std::string(1, c);
    return q + "'";
}

bool sh(Adb& a, const std::string& cmd, std::string& out, int& rc, uint64_t idle_ms)
{
    return a.run(cmd, out, rc, idle_ms);
}

bool sh_ok(Adb& a, const std::string& cmd, uint64_t idle_ms)
{
    std::string out;
    int rc = -1;
    return a.run(cmd, out, rc, idle_ms) && rc == 0;
}

std::string sh_text(Adb& a, const std::string& cmd, uint64_t idle_ms)
{
    std::string out;
    int rc = -1;
    return a.run(cmd, out, rc, idle_ms) && rc == 0 ? trimmed(out) : "";
}

bool sh_cat(Adb& a, const std::string& path, std::string& out)
{
    int rc = -1;
    out.clear();
    return a.run("cat " + path, out, rc) && rc == 0;
}

bool put_text(Adb& a, const std::string& path, const std::vector<std::string>& lines, std::string* why)
{
    std::string cmd = "printf '%s\\n'", out;
    for (const std::string& l : lines)
        cmd += " " + quoted(l);
    int rc = -1;
    bool ran = a.run(cmd + " > " + path + ".tmp && mv " + path + ".tmp " + path, out, rc);
    if ((!ran || rc != 0) && why)
        *why = !ran ? a.error() : "exit " + std::to_string(rc);
    return ran && rc == 0;
}

std::string loader_word(Adb& a)
{
    const char* cmd =
        "umask 077; [ \"$(find /tmp/funeos -maxdepth 0 -type d -user 0 ! -perm /022 2> /dev/null)\" = /tmp/funeos ] || "
        "{ echo step nodir; exit 0; }; echo step loader && echo loader > /tmp/funeos/funeos.rebootcmd && reboot || "
        "{ rm -f /tmp/funeos/funeos.rebootcmd; echo failed; }";
    std::string text, out, got = "not sent";
    int rc = -1;
    bool ran = a.exec(adb_wrap(cmd), [&](const uint8_t* p, size_t n) {
        if (n > kAdbTextMax - text.size())
            return false;
        text.append((const char*)p, n);
        return true;
    }, kAdbMsgMs, "", kAdbTextMs);
    bool read = ran && adb_unwrap(text, out, rc);
    for (const std::string& l : lines_of(read ? out : text)) {
        std::string t = trimmed(l);
        if (t == "step loader" && got == "not sent")
            got = "sent";
        if (t == "failed" || t == "step nodir")
            got = t == "failed" ? "failed" : "nodir";
    }
    return got;
}

std::string fb_var(Fastboot& fb, const std::string& name, bool& ok)
{
    FbReply r = fb.getvar(name);
    ok = r.ok();
    return ok ? r.text : "";
}

SlotVars slot_vars(Fastboot& fb, int index)
{
    SlotVars v;
    std::string l = slot_letter(index), t;
    auto var = [&](const std::string& name, std::string& out) {
        FbReply r = fb.getvar(name);
        if (r.ok())
            out = r.text;
        else if (v.why.empty())
            v.why = name + ": " + fb_reply_text(r);
        return r.ok();
    };
    bool a = var("slot-successful:" + l, v.successful), b = var("slot-unbootable:" + l, v.unbootable),
         c = var("slot-retry-count:" + l, t);
    uint64_t n = 0;
    if (c && fb_number(t, n))
        v.tries = (int)n;
    else if (c && v.why.empty())
        v.why = "slot-retry-count:" + l + ": " + t;
    v.ok = a && b && c && v.tries >= 0;
    return v;
}

bool part_bytes(Fastboot& fb, const std::string& name, uint64_t& bytes)
{
    bool ok = false;
    std::string t = fb_var(fb, "partition-size:" + name, ok);
    return ok && fb_number(t, bytes);
}

std::string md5_cmd(const std::string& name, uint64_t bytes)
{
    return "funeos-abrefill md5 " + name + (bytes ? " " + std::to_string(bytes) : std::string());
}

std::string dump_cmd(const std::string& name)
{
    return "funeos-abrefill dump " + name + " " + kDumpMd5 + " 2>/dev/null";
}

std::string dump_disk_cmd(uint64_t offset, uint64_t bytes)
{
    return "funeos-abrefill dump disk " + std::to_string(offset) + " " + std::to_string(bytes) + " " + kDumpMd5 +
           " 2>/dev/null";
}

bool parse_sum(const std::string& line, std::string& md5, uint64_t& bytes)
{
    size_t sp = line.find(' ');
    if (sp != 32)
        return false;
    md5 = line.substr(0, 32);
    for (char c : md5)
        if (!(c >= '0' && c <= '9') && !(c >= 'a' && c <= 'f'))
            return false;
    std::string n = trimmed(line.substr(33));
    if (n.empty() || n.find_first_not_of("0123456789") != std::string::npos || n.size() > 19)
        return false;
    bytes = std::stoull(n);
    return true;
}

bool unit_md5(Adb& a, const std::string& name, uint64_t bytes, std::string& md5, uint64_t idle_ms, const Stop& stop,
              std::string* why)
{
    std::string out, e;
    int rc = -1;
    uint64_t got = 0;
    bool ran = a.run(md5_cmd(name, bytes), out, rc, idle_ms, kAdbTextMax, 0, stop);
    std::string text = trimmed(out), head = text.substr(0, text.find('\n'));
    if (!ran)
        e = a.error();
    else if (rc != 0)
        e = "exit " + std::to_string(rc) + (head.empty() ? "" : ": " + head);
    else if (!parse_sum(text, md5, got))
        e = "'" + head + "'";
    else if (bytes != 0 && got != bytes)
        e = std::to_string(got) + " bytes, want " + std::to_string(bytes);
    if (why)
        *why = e;
    return e.empty();
}

}

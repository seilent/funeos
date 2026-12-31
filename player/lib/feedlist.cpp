#include "feedlist.h"

#include <algorithm>

#include "../core/json.h"
#include "../sig/sig.h"
#include "hex.h"

namespace fd {

namespace {

constexpr const char* kNames = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._+-";
constexpr size_t kChannelMax = 32, kShownMax = 80;
constexpr int kListDepth = 64;

struct Node {
    JsonTok t = JsonTok::Null;
    std::string text;
    std::vector<std::string> keys;
    std::vector<Node> kids;

    const Node* at(const char* key) const
    {
        for (size_t i = 0; i < keys.size(); i++)
            if (keys[i] == key)
                return &kids[i];
        return nullptr;
    }
};

bool whole(const Node* n, uint64_t max, uint64_t& v)
{
    if (!n || n->t != JsonTok::Number || n->text.empty() || n->text.size() > 19 ||
        n->text.find_first_not_of("0123456789") != std::string::npos)
        return false;
    v = std::stoull(n->text);
    return v <= max;
}

bool text_of(const Node* n, std::string& v)
{
    if (!n || n->t != JsonTok::String)
        return false;
    v = n->text;
    return true;
}

bool notes_ok(const Node* n)
{
    if (!n || n->t != JsonTok::ArrBegin || n->kids.empty() || n->kids.size() > sig::kChangeLines)
        return false;
    for (const Node& l : n->kids) {
        if (l.t != JsonTok::String || l.text.empty() || l.text.size() > sig::kChangeText || l.text.front() == ' ' ||
            l.text.back() == ' ')
            return false;
        for (char c : l.text)
            if ((unsigned char)c < 0x20 || (unsigned char)c > 0x7e)
                return false;
    }
    return true;
}

bool sig_of(const Node& f, bool carried, FeedRow& row)
{
    const Node* n = f.at("sig");
    std::string hex;
    if (n && (!text_of(n, hex) || hex.empty() || hex.size() > 2 * sig::kFwStatementMax || hex.size() % 2 ||
              !hex_form(hex, hex.size())))
        return false;
    for (size_t i = 0; i < hex.size(); i += 2)
        row.sig += (char)std::stoi(hex.substr(i, 2), nullptr, 16);
    if (!carried)
        return whole(f.at("sigSize"), INT64_MAX, row.sig_size) && text_of(f.at("sigSha256"), row.sig_sha) &&
               hex_form(row.sig_sha, 64);
    uint8_t h[sig::kShaLen];
    sig::sha256(row.sig.data(), row.sig.size(), h);
    row.sig_size = row.sig.size();
    row.sig_sha = hex_str(h, sizeof h);
    return n != nullptr;
}

bool board_key(const std::string& k)
{
    if (k.empty() || k.size() > sig::kPlBoardMax)
        return false;
    for (char c : k)
        if ((unsigned char)c < 0x21 || (unsigned char)c > 0x7e)
            return false;
    return true;
}

const char* tree(JsonReader& r, JsonTok t, Node& n)
{
    n.t = t;
    if (t == JsonTok::String || t == JsonTok::Number) {
        n.text = r.text();
        return nullptr;
    }
    if (t == JsonTok::True || t == JsonTok::False || t == JsonTok::Null)
        return nullptr;
    if (t != JsonTok::ObjBegin && t != JsonTok::ArrBegin)
        return *r.error() ? r.error() : "a value is missing";
    for (;;) {
        JsonTok k = r.next();
        if (k == JsonTok::ObjEnd || k == JsonTok::ArrEnd)
            return nullptr;
        if (t == JsonTok::ObjBegin) {
            if (k != JsonTok::Key)
                return *r.error() ? r.error() : "want a key";
            if (std::find(n.keys.begin(), n.keys.end(), r.text()) != n.keys.end())
                return "one key twice";
            n.keys.push_back(r.text());
            k = r.next();
        }
        n.kids.emplace_back();
        if (const char* why = tree(r, k, n.kids.back()))
            return why;
    }
}

std::string entry_rules(const Node& n, bool dev, bool carried, FeedShown shown, FeedRow& e, std::vector<FeedRow>& rows,
                        std::vector<uint64_t>& players, std::vector<uint64_t>& images)
{
    std::string kind;
    uint64_t seq = 0;
    if (n.t != JsonTok::ObjBegin || !text_of(n.at("version"), e.version) || !whole(n.at("seq"), 0xffffffffull, seq) ||
        !text_of(n.at("kind"), kind) || (kind != "image" && kind != "player"))
        return "an entry without its version, seq or kind";
    std::string v = shown(e.version);
    e.seq = (uint32_t)seq;
    e.image = kind == "image";
    if (!seq && !(dev && e.image && build_name(e.version)))
        return "seq 0 for " + v;
    if (seq && sig::fwseq(e.version) != seq)
        return "seq " + std::to_string(seq) + " for " + v;
    text_of(n.at("published"), e.published);
    if (!notes_ok(n.at("notes")))
        return "the notes of " + v;
    for (const Node& l : n.at("notes")->kids)
        e.notes.push_back(l.text);
    const Node* b = n.at("boards");
    if (!b || b->t != JsonTok::ObjBegin)
        return "the boards of " + v;
    for (size_t i = 0; i < b->kids.size(); i++) {
        const Node& f = b->kids[i];
        FeedRow row = e;
        row.board = b->keys[i];
        bool ok = board_key(row.board) && f.t == JsonTok::ObjBegin && whole(f.at("size"), INT64_MAX, row.size) &&
                  text_of(f.at("sha256"), row.sha) && hex_form(row.sha, 64) && sig_of(f, carried, row);
        if (ok && !e.image) {
            uint32_t is = text_of(f.at("image"), row.pin_version) ? sig::fwseq(row.pin_version) : 0;
            ok = text_of(f.at("pin"), row.pin) && hex_form(row.pin, 32) && is && is < seq &&
                 is / 1000000 == seq / 1000000;
        }
        if (!ok)
            return "the board " + shown(row.board) + " of " + v;
        rows.push_back(row);
    }
    (e.image ? images : players).push_back(seq / 1000000);
    return "";
}

std::string list_rules(const Node& top, bool dev, FeedShown shown, FeedList& out)
{
    std::string format;
    if (top.t != JsonTok::ObjBegin || !text_of(top.at("format"), format) || format != "player-1")
        return "its format is not player-1";
    if (!text_of(top.at("built"), out.built) || stamp_s(out.built) < 0)
        return "its built time";
    std::vector<uint64_t> players, images;
    std::vector<std::string> seen;
    size_t count[2] = {};
    const Node* box = top.at("signed");
    if (box && box->t != JsonTok::ObjBegin)
        return "signed is not an object";
    for (int at = 0; at < (box ? 4 : 2); at++) {
        const bool early = at % 2, carried = at > 1;
        const Node* list = (carried ? *box : top).at(early ? "early" : "release");
        if (!list)
            continue;
        if (list->t != JsonTok::ArrBegin)
            return std::string(early ? "early" : "release") + " is not a list";
        count[early] += list->kids.size();
        for (const Node& item : list->kids) {
            FeedRow e;
            std::vector<FeedRow> rows;
            std::string why = entry_rules(item, dev, carried, shown, e, rows, players, images);
            if (!why.empty())
                return why;
            if (std::find(seen.begin(), seen.end(), e.version) != seen.end())
                return shown(e.version) + " twice";
            seen.push_back(e.version);
            out.all.insert(out.all.end(), rows.begin(), rows.end());
            if (!early)
                out.release.insert(out.release.end(), rows.begin(), rows.end());
        }
    }
    std::sort(players.begin(), players.end());
    players.erase(std::unique(players.begin(), players.end()), players.end());
    if (count[0] > kChannelMax + players.size() || count[1] > 1 + players.size())
        return "more entries than a list holds";
    for (uint64_t line : players)
        if (std::find(images.begin(), images.end(), line) == images.end())
            return "a player update with no image of its line";
    return "";
}

}

bool hex_form(const std::string& s, size_t n)
{
    return s.size() == n && s.find_first_not_of("0123456789abcdef") == std::string::npos;
}

bool build_name(const std::string& v)
{
    return !v.empty() && v.size() <= sig::kVersionMax && v.find_first_not_of(kNames) == std::string::npos &&
           v.find_first_not_of('.') != std::string::npos;
}

int64_t stamp_s(const std::string& v)
{
    static const char form[] = "dddd-dd-ddTdd:dd:ddZ";
    if (v.size() != sizeof form - 1)
        return -1;
    for (size_t i = 0; i < v.size(); i++)
        if (form[i] == 'd' ? v[i] < '0' || v[i] > '9' : v[i] != form[i])
            return -1;
    auto num = [&](size_t at, size_t n) { return (int64_t)std::stoll(v.substr(at, n)); };
    int64_t y = num(0, 4), m = num(5, 2), d = num(8, 2), hour = num(11, 2), min = num(14, 2), sec = num(17, 2);
    bool leap = y % 4 == 0 && (y % 100 != 0 || y % 400 == 0);
    int64_t last = m == 2 ? (leap ? 29 : 28) : 30 + (m + m / 8) % 2;
    if (y < 1970 || m < 1 || m > 12 || d < 1 || d > last || hour > 23 || min > 59 || sec > 59)
        return -1;
    y -= m <= 2;
    int64_t era = y / 400, yoe = y - era * 400, doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int64_t days = era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
    return days * 86400 + hour * 3600 + min * 60 + sec;
}

std::string feed_shown(const std::string& text)
{
    std::string s;
    for (char c : text)
        if (s.size() < kShownMax && (unsigned char)c >= 0x20 && (unsigned char)c <= 0x7e)
            s += c;
    return s;
}

std::string feed_parse(const std::string& raw, bool dev, FeedList& out, FeedShown shown)
{
    out = FeedList();
    Node top;
    JsonReader r(kListMax, kListDepth);
    r.feed(raw.data(), raw.size());
    r.finish();
    const char* bad = tree(r, r.next(), top);
    if (!bad && r.next() != JsonTok::End)
        bad = r.error();
    std::string why = bad ? std::string(bad) : list_rules(top, dev, shown, out);
    const Node* min = why.empty() ? top.at("minInstaller") : nullptr;
    if (min) {
        out.min_listed = true;
        out.min_installer = min->text;
    }
    return why;
}

const FeedRow* feed_pick(const FeedList& list, const std::string& board, uint32_t above, uint32_t left)
{
    const FeedRow* best = nullptr;
    for (const FeedRow& r : list.release)
        if (r.image && r.board == board && r.seq > above && r.seq != left && (!best || r.seq > best->seq))
            best = &r;
    return best;
}

}

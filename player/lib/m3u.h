#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace fd {

struct M3uItem {
    std::string text, rel;
    bool entry = false;
    uint32_t ref = 0xFFFFFFFFu;
    uint16_t cue = 0;
    uint32_t run = 1, at = 0;
};

struct M3u {
    std::string bom, eol = "\n";
    std::vector<M3uItem> items;
};

struct M3uMove {
    std::string from, to;
    bool page = false;
};

class M3uRoute {
public:
    using There = std::function<bool(const std::string&)>;
    M3uRoute(const std::vector<M3uMove>& moved, bool fold, There there = {});
    void add(const M3uMove& m);
    bool go(std::string& rel, bool inside = false, size_t at = 0) const;
    size_t after(const std::string& list) const;
    bool area() const { return area_; }

private:
    using Froms = std::unordered_map<std::string, std::vector<uint32_t>>;
    bool walk(const Froms& from, std::string& rel, bool form, bool inside, size_t at) const;

    bool fold_, area_ = false, wide_ = false;
    There there_;
    std::vector<std::string> to_;
    Froms from_, forms_;
    std::unordered_map<std::string, size_t> written_;
};

class M3uMoves {
public:
    explicit M3uMoves(std::string area = {}) : area_root_(std::move(area)) {}
    void add(const std::string& root, const std::vector<M3uMove>& moved, bool fold);
    void clear();
    std::string now(std::string rel) const;
    const std::string& root() const { return root_; }
    const std::string& area_root() const { return area_root_; }
    void wait(const std::string& root, uint32_t moves, uint32_t area);
    uint32_t waiting(bool area) const { return area ? area_waiting_ : waiting_; }

private:
    std::string root_, area_root_;
    std::vector<M3uMove> moves_;
    M3uRoute route_{{}, true};
    bool fold_ = true;
    uint32_t waiting_ = 0, area_waiting_ = 0;
};

constexpr const char* kCueDirective = "#FUNEOS-CUE:";
constexpr const char* kRadioDir = "Radio";

std::string m3u_fold(std::string s);
std::string m3u_name_key(const std::string& path);
bool m3u_there(const std::string& path);
bool m3u_web_line(std::string_view line);
bool m3u_in_radio(std::string_view rel);
bool m3u_stations(std::string_view rel, const std::vector<uint8_t>& raw);
bool m3u_is_lost(std::string_view rel);
bool m3u_can_lose(const std::string& path);
std::string m3u_lost(const std::string& path);
int m3u_cue(const std::string& line);
std::string clean_rel(const std::string& path);
std::string m3u_rel(std::string line, const std::string& dir, const std::string& root);
std::string m3u_tail(const std::string& text);
M3u m3u_parse(const std::vector<uint8_t>& raw, const std::string& dir, const std::string& root);
std::vector<std::string> m3u_rows(const M3u& m);
std::vector<uint8_t> m3u_bytes(const M3u& m);
size_t m3u_size(const M3u& m);
std::string m3u_relative(const std::string& rel, const std::string& dir);
size_t m3u_insert(M3u& m, size_t before, const std::string& rel, const std::string& dir, int cue = 0);
size_t m3u_unit(const M3u& m, size_t i);
void m3u_erase(M3u& m, size_t i);
size_t m3u_remove(M3u& m, const std::string& rel);
void m3u_swap(M3u& m, size_t a, size_t b);
void m3u_split(M3u& m, size_t i, const std::vector<int>& cues);
bool m3u_relink(M3u& m, const std::string& dir, const M3uRoute& route, size_t at = 0);

}

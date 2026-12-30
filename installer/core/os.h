#pragma once
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

namespace fd::inst {

enum class Found { Keep, Own, Strict, Fresh };
enum class Link { Refuse, Follow };

std::string data_dir();
std::string path_join(const std::string& a, const std::string& b);
std::string dir_of(const std::string& path);
bool make_dirs(const std::string& path, bool owner_only = false, Found found = Found::Keep, bool* refused = nullptr);
std::string modeless_folder();
bool file_exists(const std::string& path);
bool path_missing(const std::string& path);
bool file_size(const std::string& path, uint64_t& size);
constexpr uint64_t kReadMax = 1 << 20, kRecordMax = 64ull << 20;
bool read_file(const std::string& path, std::string& out, uint64_t max = kReadMax, Link link = Link::Refuse);
FILE* open_read(const std::string& path, uint64_t max = UINT64_MAX, Link link = Link::Refuse);
bool read_line(FILE* f, std::string& l);
bool write_file(const std::string& path, const std::string& data, bool owner_only = false);
bool append_sync(const std::string& path, const std::string& data);
FILE* open_append(const std::string& path);
bool remove_file(const std::string& path);
bool remove_dir(const std::string& path);
bool is_link(const std::string& path);
bool rename_file(const std::string& from, const std::string& to, bool* synced = nullptr);
bool seek_file(FILE* f, uint64_t at);
bool flush_file(FILE* f);
bool free_space(const std::string& dir, uint64_t& out, std::string* why = nullptr);
std::string home_dir();
std::string current_dir();
std::string absolute_path(const std::string& path);
bool list_dir(const std::string& dir, std::vector<std::string>& out, std::string* why = nullptr);
FILE* open_file(const std::string& path, const char* mode);
FILE* open_owner(const std::string& path);
bool random_bytes(void* out, size_t n);
std::string random_hex(size_t bytes);
bool running_as_root();
bool running_elevated();
std::string os_error(bool crt = false);

struct HttpAsk {
    uint64_t from = 0;
    std::string tag;
};

struct HttpGot {
    int status = 0;
    bool fits = false, sized = false, lost = false;
    uint64_t start = 0, bytes = 0;
    std::string why, detail, note, tag, after;
};

using HttpSink = std::function<bool(const uint8_t*, size_t)>;

FILE* open_new(const std::string& path, bool owner_only = false);
bool empty_file(FILE* f);
bool http_get(const std::string& url, const std::string& agent, uint64_t stall_ms, const HttpAsk& ask,
              const HttpSink& sink, const std::function<bool()>& cancelled, HttpGot& got);

#ifdef _WIN32
std::string token_type();
bool admin_token();
bool other_user(bool& shell);
std::string desktop_dir();
std::wstring wide(const std::string& s);
std::wstring wpath(const std::string& path);
std::string narrow(const wchar_t* s);
#endif

}

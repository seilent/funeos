#pragma once
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace fd::inst {

std::string data_dir();
std::string path_join(const std::string& a, const std::string& b);
std::string dir_of(const std::string& path);
bool make_dirs(const std::string& path);
bool file_exists(const std::string& path);
bool file_size(const std::string& path, uint64_t& size);
bool read_file(const std::string& path, std::string& out);
bool write_file(const std::string& path, const std::string& data, bool owner_only = false);
bool append_sync(const std::string& path, const std::string& data);
FILE* open_append(const std::string& path);
bool remove_file(const std::string& path);
bool remove_dir(const std::string& path);
bool is_link(const std::string& path);
bool rename_file(const std::string& from, const std::string& to);
bool flush_file(FILE* f);
bool free_space(const std::string& dir, uint64_t& out, std::string* why = nullptr);
std::string home_dir();
bool list_dir(const std::string& dir, std::vector<std::string>& out, std::string* why = nullptr);
FILE* open_file(const std::string& path, const char* mode);
bool random_bytes(void* out, size_t n);
std::string random_hex(size_t bytes);
std::string host_name();
bool running_as_root();
bool running_elevated();
std::string exe_dir(std::string* why = nullptr);

#ifdef _WIN32
std::wstring wide(const std::string& s);
std::wstring wpath(const std::string& path);
std::string narrow(const wchar_t* s);
#endif

}

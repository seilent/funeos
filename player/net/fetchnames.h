#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace fd {

std::u32string uni_cps(const std::string& s);
std::string uni_utf8(const std::u32string& s);
std::u32string uni_nfkc(const std::u32string& s);
std::u32string uni_nfc(const std::u32string& s);
std::u32string uni_lower(const std::u32string& s);
bool uni_blank(const std::string& s);

struct LyricClean {
    std::string title, artist;
    bool has_artist = false;
    std::vector<std::string> tags;
};

bool lyric_split(const std::string& title, const std::string& artist, std::string& left, std::string& right);
LyricClean lyric_clean(const std::string& title, const std::string& artist);
std::string lyric_artist_key(const std::string& s);
std::string lyric_fold(const std::string& s);
std::string lyric_tails(const std::string& s);

std::string names_fold(const std::string& s);
std::string names_kana(const std::string& s);
std::vector<std::string> names_variants(const std::string& name);
bool names_bare(const std::string& s, std::string& out);

std::string netease_core(const std::string& s);
bool netease_text(const std::string& raw, std::string& out, bool& synced);

enum class NeMixWhy : uint8_t { Ok, Lang, Translation, Furigana, Han };
NeMixWhy nemix_check(const std::string& text, bool japanese);

}

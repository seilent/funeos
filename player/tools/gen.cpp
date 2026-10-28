#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <sys/stat.h>
#include <vector>

#include "../lib/section.h"

namespace {

const char* kLatin[] = {"au", "ro", "ra", "va", "le", "mi", "ko", "sa", "ne", "li", "dor", "an", "el", "is", "ta",
    "ven", "ma", "ri", "so", "lu", "ka", "ze", "no", "bel", "fi"};
const char* kKana[] = {"ア", "カ", "サ", "タ", "ナ", "ハ", "マ", "ヤ", "ラ", "ワ", "キ", "シ", "ミ", "リ", "ソ", "ト"};
const char* kKanji[] = {"夜", "空", "海", "花", "月", "星", "風", "雪", "光", "影"};
const char* kHangul[] = {"하", "늘", "바", "다", "별", "꽃", "달", "빛"};
const char* kGenres[] = {"Pop", "Rock", "Jazz", "Electronic", "Classical", "Ambient", "Folk", "J-Pop"};

uint32_t rnd(uint32_t& s)
{
    s = s * 1664525u + 1013904223u;
    return s >> 8;
}

std::string word(uint32_t& s, int parts)
{
    std::string w;
    for (int i = 0; i < parts; i++)
        w += kLatin[rnd(s) % 25];
    w[0] = (char)(w[0] - 32);
    return w;
}

std::string name(uint32_t seed, int kind)
{
    uint32_t s = seed * 2654435761u + 7;
    switch (kind % 13) {
    case 3: {
        std::string n;
        for (int i = 0; i < 4; i++)
            n += kKana[rnd(s) % 16];
        return n;
    }
    case 6: {
        std::string n;
        for (int i = 0; i < 2; i++)
            n += kKanji[rnd(s) % 10];
        return n;
    }
    case 9: {
        std::string n;
        for (int i = 0; i < 2; i++)
            n += kHangul[rnd(s) % 8];
        return n;
    }
    case 11:
        return "The " + word(s, 2) + " " + word(s, 2);
    case 12:
        return std::to_string(10 + rnd(s) % 90) + " " + word(s, 2);
    default:
        return word(s, 2 + (int)(rnd(s) % 2)) + " " + word(s, 2);
    }
}

void le32(std::string& b, uint32_t v)
{
    for (int i = 0; i < 4; i++)
        b += (char)(v >> (8 * i) & 0xFF);
}

void be32(std::string& b, uint32_t v)
{
    for (int i = 3; i >= 0; i--)
        b += (char)(v >> (8 * i) & 0xFF);
}

void be24(std::string& b, uint32_t v)
{
    for (int i = 2; i >= 0; i--)
        b += (char)(v >> (8 * i) & 0xFF);
}

struct Meta {
    std::string title, artist, album, genre;
    int track, year;
};

std::string vorbis(const Meta& m)
{
    std::string vc;
    std::string vendor = "funeos-gen";
    le32(vc, (uint32_t)vendor.size());
    vc += vendor;
    std::vector<std::string> c = {"TITLE=" + m.title, "ARTIST=" + m.artist, "ALBUM=" + m.album,
                                  "TRACKNUMBER=" + std::to_string(m.track), "DATE=" + std::to_string(m.year),
                                  "GENRE=" + m.genre};
    le32(vc, (uint32_t)c.size());
    for (const std::string& kv : c) {
        le32(vc, (uint32_t)kv.size());
        vc += kv;
    }
    return vc;
}

std::string flac(const Meta& m)
{
    std::string b = "fLaC";
    b += (char)0;
    be24(b, 34);
    std::string si(34, '\0');
    si[0] = 0x10;
    si[2] = 0x10;
    uint32_t rate = 44100, total = rate * 180;
    si[10] = (char)(rate >> 12);
    si[11] = (char)(rate >> 4);
    si[12] = (char)((rate & 0xF) << 4 | (1 << 1) | 0);
    si[13] = (char)(15 << 4);
    si[14] = (char)(total >> 24);
    si[15] = (char)(total >> 16);
    si[16] = (char)(total >> 8);
    si[17] = (char)total;
    b += si;
    std::string vc = vorbis(m);
    b += (char)4;
    be24(b, (uint32_t)vc.size());
    b += vc;
    b += (char)0x81;
    be24(b, 128);
    b += std::string(128, '\0');
    return b;
}

std::string utf16(const std::string& s)
{
    std::string out = "\xFF\xFE";
    const unsigned char* p = (const unsigned char*)s.c_str();
    while (*p) {
        uint32_t c = *p++;
        int n = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
        c &= n == 3 ? 0x07 : n == 2 ? 0x0F : n == 1 ? 0x1F : 0x7F;
        for (; n > 0 && *p; n--)
            c = c << 6 | (*p++ & 0x3F);
        if (c >= 0x10000) {
            uint32_t v = c - 0x10000, hi = 0xD800 + (v >> 10), lo = 0xDC00 + (v & 0x3FF);
            out += (char)(hi & 0xFF);
            out += (char)(hi >> 8);
            c = lo;
        }
        out += (char)(c & 0xFF);
        out += (char)(c >> 8);
    }
    return out;
}

void frame(std::string& b, const char* id, const std::string& text)
{
    bool ascii = true;
    for (unsigned char c : text)
        ascii = ascii && c < 0x80;
    std::string body = ascii ? std::string(1, '\0') + text : std::string(1, '\1') + utf16(text);
    b += id;
    be32(b, (uint32_t)body.size());
    b += std::string(2, '\0');
    b += body;
}

std::string mp3(const Meta& m)
{
    std::string f;
    frame(f, "TIT2", m.title);
    frame(f, "TPE1", m.artist);
    frame(f, "TALB", m.album);
    frame(f, "TRCK", std::to_string(m.track));
    frame(f, "TYER", std::to_string(m.year));
    frame(f, "TCON", m.genre);
    std::string b = "ID3";
    b += (char)3;
    b += (char)0;
    b += (char)0;
    uint32_t n = (uint32_t)f.size();
    b += (char)(n >> 21 & 0x7F);
    b += (char)(n >> 14 & 0x7F);
    b += (char)(n >> 7 & 0x7F);
    b += (char)(n & 0x7F);
    b += f;
    std::string fr(417, '\0');
    fr[0] = (char)0xFF;
    fr[1] = (char)0xFB;
    fr[2] = (char)0x90;
    fr[3] = (char)0x00;
    memcpy(&fr[36], "Xing", 4);
    fr[43] = 1;
    uint32_t frames = 180 * 44100 / 1152;
    fr[44] = (char)(frames >> 24);
    fr[45] = (char)(frames >> 16);
    fr[46] = (char)(frames >> 8);
    fr[47] = (char)frames;
    b += fr;
    return b;
}

bool put(const std::string& path, const std::string& data)
{
    FILE* f = fopen(path.c_str(), "wb");
    if (!f)
        return false;
    bool ok = fwrite(data.data(), 1, data.size(), f) == data.size();
    return fclose(f) == 0 && ok;
}

bool mkdir_p(const std::string& p) { return mkdir(p.c_str(), 0755) == 0 || errno == EEXIST; }

bool slurp(const char* path, std::string& out)
{
    FILE* f = fopen(path, "rb");
    if (!f)
        return false;
    char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0)
        out.append(buf, n);
    return fclose(f) == 0;
}

bool retag(const std::string& in, const std::string& path, const Meta& m)
{
    if (in.compare(0, 4, "fLaC") != 0)
        return false;
    std::vector<std::string> blocks;
    size_t at = 4;
    for (bool last = false; !last;) {
        if (at + 4 > in.size())
            return false;
        uint8_t head = (uint8_t)in[at];
        size_t len = (size_t)(uint8_t)in[at + 1] << 16 | (size_t)(uint8_t)in[at + 2] << 8 | (uint8_t)in[at + 3];
        if (at + 4 + len > in.size())
            return false;
        last = head & 0x80;
        if ((head & 0x7F) != 4 && (head & 0x7F) != 6)
            blocks.push_back(in.substr(at, 4 + len));
        at += 4 + len;
    }
    std::string vc = vorbis(m), b(1, (char)4);
    be24(b, (uint32_t)vc.size());
    blocks.push_back(b + vc);
    std::string out = "fLaC";
    for (size_t i = 0; i < blocks.size(); i++) {
        blocks[i][0] = (char)(((uint8_t)blocks[i][0] & 0x7F) | (i + 1 == blocks.size() ? 0x80 : 0));
        out += blocks[i];
    }
    out.append(in, at, std::string::npos);
    return put(path, out);
}

bool photo(const std::string& art, const std::string& name, const std::string& jpg)
{
    uint64_t key = fd::artist_key(name);
    char sub[8], base[24];
    snprintf(sub, sizeof sub, "%02x", (unsigned)(key & 0xFF));
    snprintf(base, sizeof base, "%016llx.jpg", (unsigned long long)key);
    std::string dir = art + "/artist/" + sub;
    return mkdir_p(art) && mkdir_p(art + "/artist") && mkdir_p(dir) && put(dir + "/" + base, jpg);
}

std::string safe(std::string s)
{
    for (char& c : s)
        if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|')
            c = '_';
    return s;
}

}

int main(int argc, char** argv)
{
    bool mixed = false;
    std::string art, pic, queue;
    for (;;) {
        if (argc > 1 && strcmp(argv[1], "--mixed") == 0) {
            mixed = true;
            argc--;
            argv++;
        } else if (argc > 3 && strcmp(argv[1], "--photos") == 0) {
            art = argv[2];
            if (!slurp(argv[3], pic)) {
                perror(argv[3]);
                return 1;
            }
            argc -= 3;
            argv += 3;
        } else if (argc > 2 && strcmp(argv[1], "--queue") == 0) {
            if (!slurp(argv[2], queue)) {
                perror(argv[2]);
                return 1;
            }
            argc -= 2;
            argv += 2;
        } else {
            break;
        }
    }
    if (argc < 5) {
        fprintf(stderr, "usage: funeos-gen [--mixed] [--photos ART PHOTO] [--queue FLAC] ROOT ARTISTS ALBUMS TRACKS "
                        "[COVER]\n");
        return 2;
    }
    std::string root = argv[1];
    int artists = atoi(argv[2]), albums = atoi(argv[3]), tracks = atoi(argv[4]);
    if (!queue.empty() && (artists < 2 || albums < 1)) {
        fprintf(stderr, "funeos-gen: --queue needs two artists with an album each\n");
        return 2;
    }
    std::string cover;
    if (argc > 5 && !slurp(argv[5], cover)) {
        perror(argv[5]);
        return 1;
    }
    if (!mkdir_p(root)) {
        perror(root.c_str());
        return 1;
    }
    long files = 0, photos = 0;
    std::string played[2];
    for (int a = 0; a < artists; a++) {
        std::string an = name((uint32_t)a, a);
        std::string ad = root + "/" + safe(an) + " " + std::to_string(a);
        if (!mkdir_p(ad)) {
            perror(ad.c_str());
            return 1;
        }
        if (!art.empty()) {
            if (!photo(art, an, pic)) {
                perror(art.c_str());
                return 1;
            }
            photos++;
        }
        for (int b = 0; b < albums; b++) {
            int k = a * albums + b;
            std::string bn = name((uint32_t)(100000 + k), k / 3);
            std::string bd = ad + "/" + safe(bn) + " " + std::to_string(b);
            if (!mkdir_p(bd) || (!cover.empty() && !put(bd + "/cover.jpg", cover))) {
                perror(bd.c_str());
                return 1;
            }
            for (int t = 0; t < tracks; t++) {
                int id = k * tracks + t;
                int ta = mixed && k % 4 == 3 ? (a + t % 3) % artists : a;
                Meta m{name((uint32_t)(5000000 + id), id / 2), ta == a ? an : name((uint32_t)ta, ta), bn,
                       kGenres[(a + b) % 8], t + 1, 1980 + (k % 45)};
                char num[16];
                snprintf(num, sizeof num, "%02d", t + 1);
                bool as_mp3 = t % 5 == 4;
                std::string path = bd + "/" + num + " " + safe(m.title) + (as_mp3 ? ".mp3" : ".flac");
                if (!put(path, as_mp3 ? mp3(m) : flac(m))) {
                    perror(path.c_str());
                    return 1;
                }
                files++;
            }
            if (!queue.empty() && a < 2 && b == 0) {
                Meta m{a ? "Stress B" : "Stress A", an, bn, kGenres[a % 8], tracks + 1, 1980 + (k % 45)};
                played[a] = bd + (a ? "/b.flac" : "/a.flac");
                if (!retag(queue, played[a], m)) {
                    fprintf(stderr, "funeos-gen: %s: not a FLAC to retag\n", played[a].c_str());
                    return 1;
                }
                files++;
            }
        }
    }
    printf("funeos-gen: %ld tracks in %s\n", files, root.c_str());
    if (!art.empty())
        printf("funeos-gen: %ld artist photos, %ld bytes in %s/artist\n", photos, photos * (long)pic.size(),
               art.c_str());
    if (!queue.empty())
        printf("funeos-gen: queue %s:%s\n", played[0].c_str(), played[1].c_str());
    return 0;
}

#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "fat.h"

namespace fd {

struct CardPart {
    unsigned n = 0;
    uint64_t start = 0, sectors = 0;
};

struct CardLayout {
    std::string fs = "none", node;
    unsigned part = 0;
    uint64_t start = 0, sectors = 0;
    std::string foreign;
};

std::vector<CardPart> card_parts(const std::string& block, const std::string& disk);
int card_gpt_read(FatReader& r, uint64_t lba, uint64_t lbs, uint64_t last, std::vector<uint8_t>* ents,
                  uint32_t* count);
int card_layout(FatReader& r, const std::string& block, const std::string& disk, CardLayout* out, std::string* why,
                int64_t prefer = -1, const std::function<bool(const std::string& node)>& music = nullptr);
int card_layout(FatReader& r, const std::vector<CardPart>& parts, uint64_t total, uint64_t lbs, const std::string& disk,
                CardLayout* out, std::string* why, int64_t prefer = -1,
                const std::function<bool(const std::string& node)>& music = nullptr);
bool card_recovery_reads(FatReader& r, const std::vector<CardPart>& parts, const CardLayout& l,
                         bool* covered = nullptr);
bool card_recovery_reads(FatReader& r, const std::string& block, const std::string& disk, const CardLayout& l,
                         bool* covered = nullptr);
const char* card_mount_type(const std::string& fs);
const char* card_foreign(FatReader& r, uint64_t start);
std::string card_layout_line(const CardLayout& l);

}

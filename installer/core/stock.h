#pragma once
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace fd::inst {

constexpr uint64_t kM4osBytes = 40960, kVendorBytes = 209715200;
constexpr int kStockPartRows = 28;

struct StockImage {
    std::string md5;
    uint64_t bytes = 0;
};

struct StockRelock {
    std::string name;
    uint64_t bytes = 0;
    std::string md5;
};

struct StockPart {
    std::string name;
    uint64_t start = 0, size = 0;
};

struct StockSet {
    std::string version, vbmeta, m4_os, vendor;
};

struct StockModel {
    std::string id, version;
    StockImage m4_os, vendor;
    std::vector<StockSet> also;
    std::vector<StockRelock> relock;
    std::vector<StockPart> parts;
    std::vector<std::pair<std::string, std::string>> bootb;
    const StockRelock* relock_row(const std::string& name) const;
    const StockPart* part(const std::string& name) const;
    bool has(const std::string& version) const;
};

struct StockTable {
    std::vector<StockModel> models;
    const StockModel* find(const std::string& id) const;
};

bool model_known(const std::string& id);
bool model_tested(const std::string& id);
std::string stock_parse(const std::string& text, StockTable& out);
const StockTable& stock_builtin(std::string* why = nullptr);
bool version_ok(const std::string& v);
int version_cmp(const std::string& a, const std::string& b);
std::string model_note(const std::string& id);

}

#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace fd {

struct AppsRow {
    std::string id, name, word, file, account;
    std::shared_ptr<const std::string> icon;
    uint8_t kind = 0;
    bool installed = true, update = false, fits = true, pages = false, removable = false, installing = false;
    bool removing = false, update_pending = false, prefs_bad = false;
    uint32_t version = 0, order = 0;
    uint64_t size = 0;
    std::vector<uint8_t> sha;
    bool operator==(const AppsRow& o) const
    {
        return id == o.id && name == o.name && word == o.word && file == o.file && account == o.account &&
               kind == o.kind && installed == o.installed && update == o.update && fits == o.fits &&
               pages == o.pages && removable == o.removable && installing == o.installing &&
               removing == o.removing && update_pending == o.update_pending && prefs_bad == o.prefs_bad &&
               version == o.version && order == o.order && size == o.size && sha == o.sha &&
               (icon ? icon->size() : 0) == (o.icon ? o.icon->size() : 0) && (!icon || !o.icon || *icon == *o.icon);
    }
    bool operator!=(const AppsRow& o) const { return !(*this == o); }
};

struct AppsAsk {
    std::string id, name;
    uint32_t version = 0;
    uint64_t size = 0;
    std::vector<uint8_t> sha;
    int64_t until = 0;
    bool operator==(const AppsAsk& o) const
    {
        return id == o.id && name == o.name && version == o.version && size == o.size && until == o.until &&
               sha == o.sha;
    }
    bool operator!=(const AppsAsk& o) const { return !(*this == o); }
};

struct AppsDone {
    std::string id, name, word, fit_word;
    bool ok = false, update = false, link = false;
};

struct AppsModel {
    std::vector<AppsRow> rows;
    std::vector<AppsAsk> asks;
    bool operator==(const AppsModel& o) const { return rows == o.rows && asks == o.asks; }
    bool operator!=(const AppsModel& o) const { return !(*this == o); }
};

class AppsSend {
public:
    virtual ~AppsSend() {}
    virtual std::string install(const std::string& file) = 0;
    virtual void confirm(const std::string& id, const std::vector<uint8_t>& sha, bool yes) = 0;
    virtual void remove(const std::string& id) = 0;
    virtual void restart(const std::string&) {}
};

std::string apps_home_sub(const std::vector<AppsRow>& rows, int max64,
                          const std::function<int(const std::string&)>& width64);
std::string apps_version_word(uint32_t version);
std::string apps_progress_word(uint64_t done, uint64_t total);
const char* apps_error_word(const std::string& code);

}

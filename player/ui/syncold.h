#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace fd {

class Persist;

class SyncOld {
public:
    enum class At : uint8_t { Later, Ready, No };
    struct From {
        std::string name, dir;
    };

    void attach(Persist* p, const std::string& data)
    {
        persist_ = p;
        data_ = data;
    }
    static std::string card_name(uint64_t card);
    std::string dir() const { return data_ + "/sync/old"; }
    At keep(uint64_t under, const std::vector<From>& from);
    At keep_list(const std::string& file, uint64_t card, uint64_t under, uint32_t run);
    void look(const std::vector<std::string>& lists, bool brought);
    bool any() const { return *any_; }

private:
    struct Job {
        uint64_t of = 0;
        std::shared_ptr<std::atomic<At>> at;
    };

    At run(Job& j, uint64_t of, std::function<bool()> work, const std::string& path = "");

    Persist* persist_ = nullptr;
    std::string data_;
    Job set_;
    std::map<std::string, Job> lists_;
    std::shared_ptr<std::atomic<bool>> any_ = std::make_shared<std::atomic<bool>>(false);
};

}

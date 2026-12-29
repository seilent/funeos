#pragma once
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace fd {

enum class ListenSpan : uint8_t { Month, LastMonth, Year, All };
enum class ListenTop : uint8_t { Songs, Artists, Albums };
constexpr int kListenSpans = 4, kListenTops = 3;

struct ListenRow {
    std::string title, sub;
    uint32_t plays = 0, secs = 0;
};

struct ListenSum {
    uint32_t plays = 0, secs = 0, days = 0;
    std::vector<ListenRow> top;
};

bool listen_sum(const std::string& dir, ListenSpan span, ListenTop top, int64_t local_s, size_t rows,
                const std::atomic<bool>& stop, ListenSum& out);

}

#pragma once
#include <string>

#include "../board/board.h"
#include "../lib/upt.h"

namespace fd {

constexpr char kLogsCardErrors[] = "card has errors, logs kept";
constexpr char kLogsNotChecked[] = "card not checked, logs kept";
constexpr char kLogsCardChanged[] = "card changed, try again";

#if defined(FD_BOARD_A50) || defined(FD_BOARD_A40) || defined(FD_BOARD_A30)
inline constexpr const UptBoard* kUptJoint = &kA345Board;
#else
inline constexpr const UptBoard* kUptJoint = nullptr;
#endif

inline std::string upt_file_words() { return kUptJoint ? "update file" : board::kUpdateFile; }

std::string upt_arm_text(const std::string& why);
std::string upt_result_text(const std::string& word);
std::string init_result_text(const std::string& word);

}

#pragma once
#include <cstdint>

namespace fd {

enum class LinkOp : uint8_t { refused, open, pending, account, read, sealed };

constexpr const char* kLinkNotOnWeb = "not on web";
constexpr const char* kLinkNotAuthed = "not authed";
constexpr const char* kLinkNotSealed = "not sealed";
constexpr const char* kLinkNoTrash = "no trash on this device";

LinkOp link_web_op(uint8_t type);
bool link_comp_op(uint8_t type);
const char* link_gate(bool web, uint8_t type, bool authed, bool sealed);

}

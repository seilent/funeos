#pragma once
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "blob.h"
#include "read.h"

namespace fd {

enum : uint8_t {
    kUnitEm,
    kUnitPct,
    kUnitRel,
    kUnitAbs,
    kUnitNum,
    kUnitKey,
    kUnitInherit,
    kUnitInitial
};

constexpr int16_t kDisplayNone = 3;

enum class CssProp : uint8_t {
    WritingMode,
    TextOrientation,
    TextCombine,
    Emphasis,
    TextIndent,
    MarginTop,
    MarginRight,
    MarginBottom,
    MarginLeft,
    PaddingTop,
    PaddingRight,
    PaddingBottom,
    PaddingLeft,
    LineHeight,
    LetterSpacing,
    FontFamily,
    FontSize,
    FontWeight,
    TextAlign,
    Display,
    BreakBefore,
    BreakAfter,
    Width,
    Height,
    MaxWidth,
    MaxHeight,
    Count
};

struct CssDecl {
    CssProp prop = CssProp::Count;
    uint8_t unit = kUnitEm;
    int16_t v = 0;
};

struct CssRule {
    uint32_t decl = 0;
    uint16_t ndecl = 0;
    uint16_t sheet = 0;
};

struct CssSel {
    uint32_t rule = 0;
    uint32_t part = 0;
    uint16_t spec = 0;
    uint8_t nparts = 0;
    uint8_t pad = 0;
};

struct CssPart {
    uint32_t type = 0;
    uint32_t cls = 0;
    uint16_t ncls = 0;
    uint16_t pad = 0;
};

struct CssKey {
    uint32_t key = 0;
    uint32_t sel = 0;
};

struct CssCount {
    uint32_t rules = 0, sels = 0;
};

constexpr uint32_t kCssDeclsMax = kCssRuleDecls * 4;

struct CssNeed {
    uint32_t decls = 0, rules = 0, sels = 0, parts = 0, cls = 0;
};

class CssSet {
public:
    ReadStatus add(ReadJob& j, Arena& a, CssCount& c, char* s, uint32_t n, uint16_t sheet);
    bool reserve(Arena& a);
    void seal();

    ReadVec<CssDecl> decls;
    ReadVec<CssRule> rules;
    ReadVec<CssSel> sels;
    ReadVec<CssPart> parts;
    ReadVec<uint32_t> cls;
    ReadVec<CssKey> keys;
    uint32_t sheets = 0;
    bool count_only = false;
    CssNeed need;
};

ReadStatus css_inline(ReadJob& j, char* s, uint32_t n, CssDecl* out, uint32_t& k);
bool css_media_ok(std::string_view media);
bool css_number(std::string_view v, size_t& i, double& out);

struct CssElem {
    uint32_t type = 0;
    uint32_t cls[kClassAttrMax] = {};
    uint8_t ncls = 0;
};

class Cascade {
public:
    bool init(Arena& a, const CssSet* book, const int16_t* book_pos, const CssSet* doc, const int16_t* doc_pos);
    ReadStatus style(ReadJob& j, const CssElem* stack, uint32_t at, const CssDecl* ua, uint32_t nua,
                     const CssDecl* inl, uint32_t ninl, const BlobStyle& parent, BlobStyle& out, bool& hidden);

private:
    struct Hit {
        uint64_t order;
        uint32_t rule;
        uint16_t spec;
        uint8_t set;
        uint8_t pad;
    };

    const CssSet* set_[2] = {nullptr, nullptr};
    const int16_t* pos_[2] = {nullptr, nullptr};
    Hit* hits_ = nullptr;
    uint32_t cap_ = 0;
};

}

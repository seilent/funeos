#pragma once
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "read.h"
#include "text.h"

namespace fd {

enum class XmlTok : uint8_t { Start, End, Empty, Text, More, Done, Bad };

class Xml {
public:
    bool init(Arena& a);
    void begin();
    void feed(const uint8_t* p, size_t n);
    void finish() { last_ = true; }
    XmlTok next();

    std::string_view name() const { return std::string_view(name_, name_n_); }
    std::string_view local() const;
    uint32_t attrs() const { return na_; }
    std::string_view attr_name(uint32_t i) const;
    std::string_view attr_value(uint32_t i) const;
    bool attr(std::string_view qname, std::string_view& v) const;
    bool attr_local(std::string_view lname, std::string_view& v) const;
    std::string_view text() const { return std::string_view(text_, text_n_); }
    uint64_t at() const { return at_; }
    uint32_t depth() const { return depth_; }
    ReadWhy why() const { return why_; }

private:
    enum class S : uint8_t {
        Bom0,
        Bom1,
        Bom2,
        Text,
        Ref,
        Open,
        SName,
        InTag,
        AName,
        AEq,
        AQ,
        AVal,
        AAfter,
        Slash,
        EName,
        EWs,
        Bang,
        Comment,
        CData,
        Pi,
        Doctype
    };

    XmlTok bad(ReadWhy w);
    bool text_cp(uint32_t c);
    bool text_byte(uint8_t b);
    bool value_cp(uint32_t c);
    bool value_byte(uint8_t b);
    bool ref_end();
    bool ref_raw();
    bool name_ok(const char* s, uint32_t n) const;
    bool pi_end();
    XmlTok emit_text();
    XmlTok emit_start(bool empty);
    XmlTok emit_end();

    Arena* arena_ = nullptr;
    const uint8_t* in_ = nullptr;
    size_t in_n_ = 0, in_i_ = 0;
    uint64_t base_ = 0, at_ = 0, tag_at_ = 0, text_at_ = 0;
    bool last_ = false, flush_ = false, started_ = false, seen_ = false, cr_ = false;
    S s_ = S::Bom0, ref_back_ = S::Text;
    ReadWhy why_ = ReadWhy::None;

    char name_[kXmlName];
    uint32_t name_n_ = 0;
    char* stack_ = nullptr;
    uint8_t stack_n_[kXmlDepth];
    uint32_t depth_ = 0;

    char* anames_ = nullptr;
    uint8_t an_n_[kXmlAttrs];
    uint32_t av_off_[kXmlAttrs], av_n_[kXmlAttrs];
    uint32_t na_ = 0;
    ReadVec<char> vals_;
    uint8_t quote_ = 0;

    char* text_ = nullptr;
    uint32_t text_n_ = 0;
    Utf8Step u_;

    char ref_[16];
    uint32_t ref_n_ = 0;

    char bang_[8];
    uint32_t bang_n_ = 0;
    uint8_t tail_[2] = {0, 0};
    uint32_t cdata_close_ = 0;

    char pi_[256];
    uint32_t pi_n_ = 0;
    bool pi_over_ = false;
};

}

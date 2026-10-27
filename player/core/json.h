#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace fd {

enum class JsonTok : uint8_t { Need, ObjBegin, ObjEnd, ArrBegin, ArrEnd, Key, String, Number, True, False, Null, End, Error };

class JsonReader {
public:
    explicit JsonReader(size_t cap = 512 * 1024, int max_depth = 64) : cap_(cap), max_depth_(max_depth) {}
    void feed(const char* p, size_t n);
    void finish() { done_ = true; }
    JsonTok next();
    JsonTok skip(int& level);
    const std::string& text() const { return text_; }
    bool int64(int64_t& v) const;
    bool dbl(double& v) const;
    int depth() const { return (int)stack_.size(); }
    const char* error() const { return error_; }
    size_t fed() const { return fed_; }
    void wipe();

private:
    enum class St : uint8_t { Value, ArrFirst, ObjFirst, ObjKey, Colon, After, Done, Error };
    JsonTok fail(const char* why);
    JsonTok value();
    JsonTok after_value(JsonTok t);
    int string(std::string& out);
    int number();
    int literal(const char* word, size_t n);

    size_t cap_;
    int max_depth_;
    std::string buf_, text_;
    size_t at_ = 0, fed_ = 0;
    bool done_ = false;
    St st_ = St::Value;
    std::vector<char> stack_;
    const char* error_ = "";
};

}

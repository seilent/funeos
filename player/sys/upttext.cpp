#include "upttext.h"

#include <utility>

#include "../board/board.h"

namespace fd {

std::string upt_arm_text(const std::string& why)
{
    if constexpr (board::kUpdateKind == board::UpdateKind::RkRec) {
        if (why.rfind("logo entry ", 0) == 0)
            return "install it from a computer";
    }
    if constexpr (board::card_stage(board::kUpdateKind)) {
        if (why.rfind("heads: ", 0) == 0) {
            bool unknown = why.find(" has no boot row") != std::string::npos;
            return unknown || why == "heads: the unit's parts match no funeos row"
                       ? "installed firmware unknown, use a computer"
                       : upt_file_words() + " failed the check";
        }
    }
    std::string f = upt_file_words();
    if (why.find(" boot tries left, want ") != std::string::npos)
        return "too few boot tries are left";
    if (why == "unsigned, statement key")
        return f + " is signed with an unknown key";
    if (why == "unsigned, statement board")
        return f + " is not for this model";
    if (why == "unsigned, statement size")
        return f + " failed the check";
    if (why.rfind("unsigned", 0) == 0)
        return f + " is not signed";
    if (why == "older")
        return f + " is older";
    if (why.rfind("model:", 0) == 0)
        return "model unknown, use a computer";
    if (why.rfind("layout: the loader ", 0) == 0 || why.rfind("layout: start bits ", 0) == 0 ||
        why.rfind("layout: sony's recovery ", 0) == 0)
        return "install it from a computer";
    if (why.rfind("layout: ", 0) == 0)
        return "installed firmware unknown, use a computer";
    if (why.rfind("loader not read", 0) == 0)
        return "installed firmware unreadable";
    if (why == "no file" || why.rfind("file not in ", 0) == 0)
        return f + " not found";
    if (why.rfind("container: ", 0) == 0 || why.rfind("statement seq ", 0) == 0 || why == "another version" ||
        why.find(" above its partition") != std::string::npos)
        return f + " failed the check";
    if (why == "no room")
        return "not enough room on the dap";
    if (why == "the player update was not removed")
        return "player update not removed";
    if (why.rfind("tee entry ", 0) == 0 || why == "no writer")
        return "install it from a computer";
    return "it did not start";
}

std::string upt_result_text(const std::string& word)
{
    if constexpr (board::card_stage(board::kUpdateKind)) {
        if (word == "held")
            return board::kUpdateKind == board::UpdateKind::RkRec ? "it did not finish, install it from recovery"
                                                                  : "it did not finish, use a computer";
        if (word == "heads")
            return "installed firmware unknown, use a computer";
        if (word == "model")
            return "model unknown, use a computer";
        if (word == "tee")
            return "install it from a computer";
    }
    static const std::pair<const char*, const char*> words[] = {
        {"interrupted", "stopped before it began"},
        {"battery", "battery low, plug it in and try again"},
        {"nofile", " not found"},
        {"badsig", " is not signed"},
        {"seq", " is older"},
        {"size", " failed the check"},
        {"stale", "fune was installed again"},
        {"tries", "it failed 3 times"},
        {"write", "could not write the update"},
        {"arm", "it did not start"},
    };
    if (word.empty() || word == "ok")
        return "";
    if (word.rfind("arm ", 0) == 0)
        return upt_arm_text(word.substr(4));
    for (const auto& w : words)
        if (word == w.first)
            return w.second[0] == ' ' ? upt_file_words() + w.second : w.second;
    return word;
}

std::string init_result_text(const std::string& word)
{
    if (word == "file" || word == "statement" || word == "record")
        return upt_file_words() + " failed the check";
    if (word == "slot" || word == "node" || word == "unpack")
        return upt_result_text("write");
    if (word == "part")
        return "the update could not be written, try again";
    if (word == "space")
        return "not enough room on the player";
    if (word == "busy")
        return "try again in a minute";
    if (word == "tries")
        return "the update did not finish";
    return upt_result_text(word);
}

}

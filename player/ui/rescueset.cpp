#include "rescueset.h"

#include "../board/board.h"
#include "../core/fx.h"
#include "../lib/util.h"
#include "steps.h"

namespace fd {

const std::vector<SetSpec>& rescueset_specs()
{
    static const std::vector<SetSpec> specs = [] {
        std::vector<SetSpec> v;
        if (board::kHosted)
            return v;
        v.push_back({"brightness", "brightness", tok::settings_brightnessSteps,
                     (int)(tok::settings_brightnessDefault >> kFxBits), SetRule::Any, SetWords::Percent});
        v.push_back({"screenOffSeconds", "screen off after", tok::settings_screenOffSteps,
                     (int)(tok::settings_screenOffDefault >> kFxBits), SetRule::Any, SetWords::Minutes});
        v.back().wrap = true;
        SetSpec m{"maxVolume", "max volume", tok::settings_maxVolumeSteps,
                  (int)(tok::settings_maxVolumeDefault >> kFxBits), SetRule::Lower, SetWords::Number};
        if (board::kVolumeCurve) {
            m.law_key = "volumeLaw";
            m.law_value = "steps";
            m.covered = {"maxVolume", "powerOnVolume"};
        }
        v.push_back(m);
        return v;
    }();
    return specs;
}

const SetSpec* rescueset_spec(const std::string& key)
{
    for (const SetSpec& s : rescueset_specs())
        if (key == s.key)
            return &s;
    return nullptr;
}

std::vector<int> rescueset_steps(const SetSpec& s) { return token_steps(s.steps); }

SetRead rescueset_read(const std::string& text, const SetSpec& s)
{
    SetRead r;
    r.value = s.def;
    r.law = s.law_key ? SetLaw::Old : SetLaw::None;
    if (text.size() > kSetFileMax)
        return r;
    bool has = false;
    int last = 0;
    size_t at = 0;
    while (at < text.size()) {
        size_t nl = text.find('\n', at);
        std::string_view line = std::string_view(text).substr(at, nl == std::string::npos ? std::string::npos : nl - at);
        at = nl == std::string::npos ? text.size() : nl + 1;
        size_t eq = line.find('=');
        if (eq == std::string::npos)
            continue;
        std::string k = trim(line.substr(0, eq)), v = trim(line.substr(eq + 1));
        int n;
        if (k == s.key && parse_int(v, n)) {
            has = true;
            last = n;
        }
        if (s.law_key && k == s.law_key)
            r.law = v == s.law_value ? SetLaw::Ok : SetLaw::Old;
        for (const char* c : s.covered)
            if (k == c)
                r.covered = true;
    }
    if (has)
        r.value = step_nearest(rescueset_steps(s), last);
    return r;
}

std::string rescueset_load(const std::string& path)
{
    std::vector<uint8_t> in;
    return read_file(path, in, kSetFileMax) ? std::string(in.begin(), in.end()) : std::string();
}

std::string rescueset_word(const SetSpec& s, int v)
{
    switch (s.words) {
    case SetWords::Percent:
        return percent_word(v);
    case SetWords::Minutes:
        return row_upper(row_minutes(v));
    case SetWords::Number:
        break;
    }
    return std::to_string(v);
}

const char* rescueset_rule_word(SetRule r) { return r == SetRule::Lower ? "lower" : "any"; }

std::string rescueset_line(const SetSpec& s)
{
    std::string o = std::string("set ") + s.key + " " + rescueset_rule_word(s.rule) + " " + std::to_string(s.def) + " ";
    std::vector<int> steps = rescueset_steps(s);
    for (size_t i = 0; i < steps.size(); i++)
        o += (i ? "," : "") + std::to_string(steps[i]);
    if (s.law_key) {
        o += std::string(" law ") + s.law_key + "=" + s.law_value;
        for (const char* c : s.covered)
            o += std::string(" ") + c;
    }
    return o;
}

}

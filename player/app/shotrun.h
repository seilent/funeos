#pragma once
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <unistd.h>
#include <vector>

#include "../gfx/font.h"

namespace fd {

inline int shot_run(const std::vector<std::string>& f)
{
    for (const std::string& s : f)
        if (s.size() > 3 && s.compare(0, 3, "run") == 0 && std::isdigit((unsigned char)s[3]))
            return std::max(1, atoi(s.c_str() + 3));
    return 0;
}

inline int shot_frame_at(int k, int fps) { return (int)(((int64_t)k * 1000 + fps / 2) / fps); }

inline int shot_frame_next(int from, int k, int fps, int t)
{
    while (from + shot_frame_at(k, fps) <= t)
        k++;
    return from + shot_frame_at(k, fps);
}

inline int shot_frame_step(int from, int k, int fps, int t, int step)
{
    return std::min(step, shot_frame_next(from, k, fps, t) - t);
}

inline int shot_run_at(int k) { return shot_frame_at(k, 60); }

inline int shot_run_first(int at)
{
    int k = (int)((int64_t)at * 60 / 1000);
    while (k > 0 && shot_run_at(k - 1) >= at)
        k--;
    while (shot_run_at(k) < at)
        k++;
    return k;
}

inline int shot_run_next(int t)
{
    int k = shot_run_first(t);
    return shot_run_at(k) > t ? shot_run_at(k) : shot_run_at(k + 1);
}

inline void shot_run_settle(Fonts& f)
{
    for (int i = 0; i < 16 && f.queued() > 0; i++)
        usleep(1000);
}

}

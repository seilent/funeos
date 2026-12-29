#pragma once
#include <string>
#include <vector>

namespace fd {

bool parse_int(const std::string& s, int& out);
int step_nearest(const std::vector<int>& steps, int v);
std::vector<int> token_steps(const char* list);
int step_in(const std::vector<int>& steps, int value, int delta, bool wrap = false);
std::string row_upper(std::string s);
std::string row_minutes(int s);
std::string wait_word(int s);
std::string percent_word(int v);

}

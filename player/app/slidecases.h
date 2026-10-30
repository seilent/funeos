#pragma once
#include <map>
#include <string>
#include <utility>
#include <vector>

inline std::vector<std::pair<int, std::string>> slide_case(const std::string& how, int gap, bool large, int& from)
{
    std::vector<std::pair<int, std::string>> v;
    std::string four = "We held on dancing towards the rain until the mill flares were low";
    std::string five = four + " and the evening came slow over the still grove where nothing was lost";
    from = 2;
    if (how == "short")
        v = {{0, "Frost on the glade"}, {2000, "Every wave sings once more"}, {4000, "Sparks off"},
             {6000, "Sew my head again"}, {6000 + gap, "Under a broad dome"}, {7000 + gap, "Behind the still grove"},
             {8000 + gap, "Nothing lost to rest"}};
    else if (how == "ar")
        v = {{0, "صقيع على المرج"}, {2000, "كل موجة تغني مرة أخرى"}, {4000, "انطفأت الأقباس"},
             {6000, "خط رأسي مرة أخرى"}, {6000 + gap, "تحت قبة رحبة جدا"}, {7000 + gap, "خلف أيك هادئ"},
             {8000 + gap, "لا ضياع لنرتاح"}};
    else if (how == "long4")
        v = {{0, "Frost on the glade"}, {2000, "Every wave sings once more"}, {4000, "Under a broad dome"},
             {6000, large ? "We held on dancing towards the" : four}, {9000, "Sparks off"},
             {10000, "Behind the still grove"}};
    else if (how == "fromlong")
        v = {{0, "Frost on the glade"}, {2000, "Every wave sings once more"}, {4000, four},
             {6000, "Under a broad dome"}, {9000, "Sparks off"}, {10000, "Behind the still grove"}};
    else if (how == "cjk")
        v = {{0, "夜明けの空"}, {2000, "君の声が聞こえる"}, {4000, "丸屋根の下で"},
             {6000, "水車小屋の炎が低くなるまで、僕らは雨の方へ踊り続けた"}, {9000, "もう一度頭を縫い直す"},
             {12000, "静かな木立"}};
    else if (how == "first") {
        v = {{6000, "Frost on the glade"}, {8000, "Every wave sings once more"}, {10000, "Hang on until the evening"},
             {12000, "Under a broad dome"}};
        from = -1;
    } else if (how == "empty")
        v = {{0, "Frost on the glade"}, {2000, "Every wave sings once more"}, {4000, "Under a broad dome"},
             {6000, ""}, {8000, "Sew my head again"}, {10000, "Behind the still grove"}};
    else if (how == "prevhide")
        v = {{0, "Frost on the glade"}, {2000, "Every wave sings once more"}, {4000, "Under a broad dome"},
             {6000, five}, {9000, "Sparks off"}, {10000, "Behind the still grove"}};
    else if (how == "last")
        v = {{0, "Frost on the glade"}, {2000, "Every wave sings once more"}, {4000, "Under a broad dome"},
             {6000, "Nothing lost to rest"}};
    else if (how == "oneto1" || how == "oneto2" || how == "line01" || how == "twoto1" || how == "twoto2" ||
             how == "first2" || how == "partfit") {
        static const std::map<char, std::vector<std::string>> std_pool = {
            {'a', {"Frost on the glade", "Sparks off", "Sew my head again", "Nothing lost to rest", "Under the last glint",
                   "Hang on", "Broad dome", "Still grove", "Hum with us", "One more step"}},
            {'b', {"Every wave sings once more", "Under a broad dome", "Behind the still grove", "Hang on until the evening"}},
            {'c', {"We were proud and the shore was kind", "We held on dancing towards the rain"}},
            {'d', {"Frost on the glade, we were proud and the shore was kind", "Under a broad dome, behind the still grove"}},
            {'e', {four, "Every wave sings once more, hang on until the evening comes"}},
            {'f', {"When the stone falls to glass and the last ferry leaves the bank, I will find you at the gate"}},
            {'g', {"We held on dancing towards the rain until the mill flares were low and the evening came slow"}}};
        static const std::map<char, std::vector<std::string>> large_pool = {
            {'a', {"Sparks off", "Hang on", "Sew my head", "Broad dome", "Still grove", "Nothing lost", "Hum with us",
                   "One more step", "Every wave", "Once more"}},
            {'b', {"Frost on the glade", "Sew my head again", "Under a broad dome", "Nothing lost to rest"}},
            {'c', {"Every wave sings once more", "Sew my head again, say it slow"}},
            {'d', {"Hang on until the evening comes", "We were proud and the shore was kind"}},
            {'e', {"We held on dancing towards the rain", "Frost on the glade, we were proud and the shore was kind"}},
            {'f', {"When the stone falls to glass and the last ferry leaves the bank"}},
            {'g', {four, "Every wave sings once more, hang on until the evening comes"}}};
        const std::map<std::string, std::string> codes = {
            {"oneto1", "aaaaaaaaa"}, {"oneto2", "aaabaaaaa"}, {"line01", "abaaaaaa"}, {"twoto1", "aabaaaaaa"},
            {"twoto2", "aabbaaaaa"}, {"first2", "baaaaaaa"}, {"partfit", large ? "aabcdabdacag" : "aabcaaebeaac"}};
        std::string code = codes.at(how);
        const auto& pool = large ? large_pool : std_pool;
        from = how == "line01" ? 0 : how == "first2" ? -1 : 2;
        std::map<char, size_t> used;
        int t = from < 0 ? 6000 : 0;
        for (int k = 0; k < (int)code.size(); k++) {
            const std::vector<std::string>& p = pool.at(code[(size_t)k]);
            v.push_back({t, p[used[code[(size_t)k]]++ % p.size()]});
            t += k == from + 1 ? gap : k > from + 1 ? 1000 : 2000;
        }
    }
    return v;
}

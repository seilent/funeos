#include <cstdio>
#include <string>

#include "../ui/datatable.h"

int main(int argc, char**)
{
    if (argc != 1) {
        fprintf(stderr, "usage: funeos-datatable\n");
        return 2;
    }
    std::string t = fd::data_table_text();
    return fwrite(t.data(), 1, t.size(), stdout) == t.size() && fflush(stdout) == 0 ? 0 : 1;
}

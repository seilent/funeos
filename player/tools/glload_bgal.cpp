#include "glload.h"

#include "../gfx/bgal.h"

namespace glc {

bool gl_open(const char* path, std::string& why)
{
    if (!bgal::open_lib(path)) {
        why = bgal::last_error();
        return false;
    }
    return true;
}

void gl_ready()
{
    bgal::run_init();
    bgal::thread_init();
}

void* gl_sym(const char* name) { return bgal::sym(name); }

}

#pragma once

#include <string>

namespace glc {

struct Egl;
struct Gl;

bool gl_open(const char* path, std::string& why);
void gl_ready();
void* gl_sym(const char* name);
bool gl_load(Egl& egl, Gl& gl, std::string& why);

}

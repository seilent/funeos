#include "glcommon.h"

#include <cstdlib>
#include <string>

#define B(api, pre, n) ok &= glc::bind(api.n, pre #n)
#define O(api, pre, n) glc::bind(api.n, pre #n)

namespace glc {

GLenum drain(Gl& gl)
{
    GLenum first = GL_NO_ERROR;
    for (int i = 0; i < 16; i++) {
        GLenum e = gl.GetError();
        if (e == GL_NO_ERROR)
            break;
        first = first == GL_NO_ERROR ? e : first;
    }
    return first;
}

bool gl_load(Egl& egl, Gl& gl, std::string& why)
{
    const char* dir = getenv("FUNEOS_GL_LIBS");
    if (!dir || !*dir)
        dir = fd::board::kGlLibDir;
    for (const char* l : fd::board::kGlLibs) {
        char path[256];
        snprintf(path, sizeof path, "%s/%s", dir, l);
        if (!gl_open(path, why)) {
            why = std::string(l) + ": " + why;
            return false;
        }
    }
    gl_ready();
    if (!bind_api(egl, gl)) {
        why = "missing entry points";
        return false;
    }
    return true;
}

bool bind_api(Egl& egl, Gl& gl)
{
    bool ok = true;
    B(egl, "egl", GetDisplay);
    B(egl, "egl", Initialize);
    B(egl, "egl", QueryString);
    B(egl, "egl", ChooseConfig);
    B(egl, "egl", CreatePbufferSurface);
    B(egl, "egl", CreateContext);
    B(egl, "egl", MakeCurrent);
    B(egl, "egl", GetError);
    B(egl, "egl", Terminate);
    if constexpr (fd::board::kGlProcAddr) {
        ok &= glc::bind_proc(egl.CreateImageKHR, "eglCreateImageKHR");
        ok &= glc::bind_proc(egl.DestroyImageKHR, "eglDestroyImageKHR");
        ok &= glc::bind_proc(gl.EGLImageTargetTexture2DOES, "glEGLImageTargetTexture2DOES");
    } else {
        B(egl, "egl", CreateImageKHR);
        B(egl, "egl", DestroyImageKHR);
        B(gl, "gl", EGLImageTargetTexture2DOES);
    }
    B(gl, "gl", ActiveTexture);
    B(gl, "gl", AttachShader);
    B(gl, "gl", BindFramebuffer);
    B(gl, "gl", BindTexture);
    B(gl, "gl", BlendFunc);
    B(gl, "gl", CheckFramebufferStatus);
    B(gl, "gl", Clear);
    B(gl, "gl", ClearColor);
    B(gl, "gl", CompileShader);
    B(gl, "gl", CreateProgram);
    B(gl, "gl", CreateShader);
    B(gl, "gl", Disable);
    B(gl, "gl", DrawArrays);
    B(gl, "gl", Enable);
    B(gl, "gl", EnableVertexAttribArray);
    B(gl, "gl", Finish);
    B(gl, "gl", FramebufferTexture2D);
    B(gl, "gl", GenFramebuffers);
    B(gl, "gl", GenTextures);
    B(gl, "gl", GetAttribLocation);
    B(gl, "gl", GetError);
    B(gl, "gl", GetIntegerv);
    B(gl, "gl", GetProgramInfoLog);
    B(gl, "gl", GetProgramiv);
    B(gl, "gl", GetShaderInfoLog);
    B(gl, "gl", GetShaderiv);
    B(gl, "gl", GetString);
    B(gl, "gl", GetUniformLocation);
    B(gl, "gl", LinkProgram);
    B(gl, "gl", ReadPixels);
    B(gl, "gl", ShaderSource);
    B(gl, "gl", TexImage2D);
    B(gl, "gl", TexParameteri);
    B(gl, "gl", TexSubImage2D);
    B(gl, "gl", Uniform1i);
    B(gl, "gl", UniformMatrix4fv);
    B(gl, "gl", UseProgram);
    B(gl, "gl", VertexAttribPointer);
    B(gl, "gl", Viewport);
    if (!ok)
        return false;
    O(egl, "egl", DestroyContext);
    if constexpr (fd::board::kGlProcAddr) {
        glc::bind_proc(egl.CreateSyncKHR, "eglCreateSyncKHR");
        glc::bind_proc(egl.DestroySyncKHR, "eglDestroySyncKHR");
        glc::bind_proc(egl.DupNativeFenceFDANDROID, "eglDupNativeFenceFDANDROID");
    } else {
        O(egl, "egl", CreateSyncKHR);
        O(egl, "egl", DestroySyncKHR);
        O(egl, "egl", DupNativeFenceFDANDROID);
    }
    O(gl, "gl", ColorMask);
    O(gl, "gl", DeleteFramebuffers);
    O(gl, "gl", DeleteProgram);
    O(gl, "gl", DeleteTextures);
    O(gl, "gl", Flush);
    O(gl, "gl", GenerateMipmap);
    O(gl, "gl", BlendFuncSeparate);
    O(gl, "gl", Uniform1f);
    O(gl, "gl", Uniform4f);
    O(gl, "gl", Scissor);
    return true;
}

}

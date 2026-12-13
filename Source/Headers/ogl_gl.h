//
// ogl_gl.h
// Cross-platform OpenGL ES 3.0 / Desktop OpenGL 3.3+ Core header and loader.
//

#pragma once

#include <SDL3/SDL.h>

#if defined(__ANDROID__) || defined(__IOS__) || defined(__TVOS__) || defined(CMR_USE_GLES3)
#define CMR_GLES3 1
#else
#define CMR_GLES3 0
#endif

#if CMR_GLES3
  #define CMR_USE_GL_LOADER 0
  #if defined(CMR_IOS_ANGLE)
    #include <GLES3/gl3.h>
  #elif defined(__IOS__) || defined(__TVOS__)
    #include <OpenGLES/ES3/gl.h>
  #else
    #include <GLES3/gl3.h>
  #endif
#elif defined(__APPLE__)
  #define CMR_USE_GL_LOADER 0
  #include <OpenGL/gl3.h>
#else
  #define CMR_USE_GL_LOADER 1
  #include <SDL3/SDL_opengl.h>
#endif

// Legacy OpenGL texture format constants that appear in on-disk BG3D and
// terrain asset headers. OpenGL ES 3.0 headers omit them, so define the exact
// Khronos enum values here for validation and CPU upload conversion.
#ifndef GL_BGR
#define GL_BGR 0x80E0
#endif
#ifndef GL_BGRA
#define GL_BGRA 0x80E1
#endif
#ifndef GL_RGB5
#define GL_RGB5 0x8050
#endif
#ifndef GL_UNSIGNED_SHORT_1_5_5_5_REV
#define GL_UNSIGNED_SHORT_1_5_5_5_REV 0x8366
#endif

#if CMR_USE_GL_LOADER

// GL 1.3 - 3.3 core entry points loaded dynamically via SDL_GL_GetProcAddress
// (required on Windows where opengl32.dll only exports GL 1.1, and also used
// on Linux desktop for clean GLX/EGL portability).
#define CMR_GL_PROC_LIST(X)                                                    \
  X(PFNGLACTIVETEXTUREPROC, glActiveTexture)                                   \
  X(PFNGLGENBUFFERSPROC, glGenBuffers)                                         \
  X(PFNGLDELETEBUFFERSPROC, glDeleteBuffers)                                   \
  X(PFNGLBINDBUFFERPROC, glBindBuffer)                                         \
  X(PFNGLBUFFERDATAPROC, glBufferData)                                         \
  X(PFNGLBUFFERSUBDATAPROC, glBufferSubData)                                   \
  X(PFNGLGENVERTEXARRAYSPROC, glGenVertexArrays)                               \
  X(PFNGLDELETEVERTEXARRAYSPROC, glDeleteVertexArrays)                         \
  X(PFNGLBINDVERTEXARRAYPROC, glBindVertexArray)                               \
  X(PFNGLENABLEVERTEXATTRIBARRAYPROC, glEnableVertexAttribArray)               \
  X(PFNGLDISABLEVERTEXATTRIBARRAYPROC, glDisableVertexAttribArray)             \
  X(PFNGLVERTEXATTRIBPOINTERPROC, glVertexAttribPointer)                       \
  X(PFNGLVERTEXATTRIB2FPROC, glVertexAttrib2f)                                 \
  X(PFNGLVERTEXATTRIB3FPROC, glVertexAttrib3f)                                 \
  X(PFNGLVERTEXATTRIB4FPROC, glVertexAttrib4f)                                 \
  X(PFNGLCREATESHADERPROC, glCreateShader)                                     \
  X(PFNGLDELETESHADERPROC, glDeleteShader)                                     \
  X(PFNGLSHADERSOURCEPROC, glShaderSource)                                     \
  X(PFNGLCOMPILESHADERPROC, glCompileShader)                                   \
  X(PFNGLGETSHADERIVPROC, glGetShaderiv)                                       \
  X(PFNGLGETSHADERINFOLOGPROC, glGetShaderInfoLog)                             \
  X(PFNGLCREATEPROGRAMPROC, glCreateProgram)                                   \
  X(PFNGLDELETEPROGRAMPROC, glDeleteProgram)                                   \
  X(PFNGLATTACHSHADERPROC, glAttachShader)                                     \
  X(PFNGLLINKPROGRAMPROC, glLinkProgram)                                       \
  X(PFNGLUSEPROGRAMPROC, glUseProgram)                                         \
  X(PFNGLGETPROGRAMIVPROC, glGetProgramiv)                                     \
  X(PFNGLGETPROGRAMINFOLOGPROC, glGetProgramInfoLog)                           \
  X(PFNGLGETUNIFORMLOCATIONPROC, glGetUniformLocation)                         \
  X(PFNGLUNIFORM1IPROC, glUniform1i)                                           \
  X(PFNGLUNIFORM1FPROC, glUniform1f)                                           \
  X(PFNGLUNIFORM3FVPROC, glUniform3fv)                                         \
  X(PFNGLUNIFORM4FVPROC, glUniform4fv)                                         \
  X(PFNGLUNIFORMMATRIX3FVPROC, glUniformMatrix3fv)                             \
  X(PFNGLUNIFORMMATRIX4FVPROC, glUniformMatrix4fv)

#ifdef __cplusplus
extern "C" {
#endif

#define CMR_GL_DECLARE_PROC(type, name) extern type cmr_##name;
CMR_GL_PROC_LIST(CMR_GL_DECLARE_PROC)
#undef CMR_GL_DECLARE_PROC

#ifdef __cplusplus
}
#endif

#define glActiveTexture cmr_glActiveTexture
#define glGenBuffers cmr_glGenBuffers
#define glDeleteBuffers cmr_glDeleteBuffers
#define glBindBuffer cmr_glBindBuffer
#define glBufferData cmr_glBufferData
#define glBufferSubData cmr_glBufferSubData
#define glGenVertexArrays cmr_glGenVertexArrays
#define glDeleteVertexArrays cmr_glDeleteVertexArrays
#define glBindVertexArray cmr_glBindVertexArray
#define glEnableVertexAttribArray cmr_glEnableVertexAttribArray
#define glDisableVertexAttribArray cmr_glDisableVertexAttribArray
#define glVertexAttribPointer cmr_glVertexAttribPointer
#define glVertexAttrib2f cmr_glVertexAttrib2f
#define glVertexAttrib3f cmr_glVertexAttrib3f
#define glVertexAttrib4f cmr_glVertexAttrib4f
#define glCreateShader cmr_glCreateShader
#define glDeleteShader cmr_glDeleteShader
#define glShaderSource cmr_glShaderSource
#define glCompileShader cmr_glCompileShader
#define glGetShaderiv cmr_glGetShaderiv
#define glGetShaderInfoLog cmr_glGetShaderInfoLog
#define glCreateProgram cmr_glCreateProgram
#define glDeleteProgram cmr_glDeleteProgram
#define glAttachShader cmr_glAttachShader
#define glLinkProgram cmr_glLinkProgram
#define glUseProgram cmr_glUseProgram
#define glGetProgramiv cmr_glGetProgramiv
#define glGetProgramInfoLog cmr_glGetProgramInfoLog
#define glGetUniformLocation cmr_glGetUniformLocation
#define glUniform1i cmr_glUniform1i
#define glUniform1f cmr_glUniform1f
#define glUniform3fv cmr_glUniform3fv
#define glUniform4fv cmr_glUniform4fv
#define glUniformMatrix3fv cmr_glUniformMatrix3fv
#define glUniformMatrix4fv cmr_glUniformMatrix4fv

#endif // CMR_USE_GL_LOADER

#ifdef __cplusplus
extern "C" {
#endif

bool OGL_LoadFunctions(void);

#ifdef __cplusplus
}
#endif

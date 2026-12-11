//
// OGL_GL.c
// Dynamic OpenGL 3.3 Core function loader for desktop platforms that do not
// export post-1.1 entry points directly (Windows, Linux).
//

#include "ogl_gl.h"

#if CMR_USE_GL_LOADER

#define CMR_GL_DEFINE_PROC(type, name) type cmr_##name = NULL;
CMR_GL_PROC_LIST(CMR_GL_DEFINE_PROC)
#undef CMR_GL_DEFINE_PROC

bool OGL_LoadFunctions(void) {
  bool ok = true;

#define CMR_GL_LOAD_PROC(type, name)                                           \
  do {                                                                         \
    SDL_FunctionPointer proc = SDL_GL_GetProcAddress(#name);                   \
    if (!proc) {                                                               \
      SDL_LogError(SDL_LOG_CATEGORY_RENDER,                                    \
                   "OGL_LoadFunctions: missing OpenGL symbol %s", #name);      \
      ok = false;                                                              \
    }                                                                          \
    cmr_##name = (type)proc;                                                   \
  } while (0);

  CMR_GL_PROC_LIST(CMR_GL_LOAD_PROC)
#undef CMR_GL_LOAD_PROC

  return ok;
}

#else

bool OGL_LoadFunctions(void) { return true; }

#endif

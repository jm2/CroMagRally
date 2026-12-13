//
// ogl_context_ios_angle.h
// iOS OpenGL ES 3.0 context over ANGLE (Metal backend) with ProMotion
// CADisplayLink pacing, backgrounding safety, and achieved refresh-rate reporting.
//

#pragma once

#include <SDL3/SDL.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// Creates the SDL_MetalView, ANGLE Metal EGLDisplay/EGLSurface/EGLContext, and
// starts the ProMotion CADisplayLink pacing thread. Updates *inOutAntialiasingLevel
// if MSAA had to fall back to a lower sample count supported by ANGLE Metal.
bool OGL_Context_ANGLE_Create(SDL_Window *window, int *inOutAntialiasingLevel);

// Stops pacing, destroys EGL objects, and destroys the SDL_MetalView.
void OGL_Context_ANGLE_Destroy(void);

// Makes the ANGLE EGL context current on the calling thread.
bool OGL_Context_ANGLE_MakeCurrent(void);

// Applies swap interval (best-effort on iOS; ProMotion pacing is driven by CADisplayLink).
void OGL_Context_ANGLE_SetSwapInterval(int interval);

// Presents the current frame via eglSwapBuffers and waits for the next display-link tick.
void OGL_Context_ANGLE_SwapWindow(void);

// Lifecycle hooks called from SDL_EVENT_WILL_ENTER_BACKGROUND / DID_ENTER_FOREGROUND.
// WillEnterBackground drains in-flight GPU work once with glFinish() and pauses
// CADisplayLink so OGL_DrawScene() and swap/presentation stop submitting frames
// while backgrounded (GL uploads outside OGL_DrawScene, such as asset loading,
// are not individually gated).
void OGL_Context_ANGLE_WillEnterBackground(void);
void OGL_Context_ANGLE_DidEnterForeground(void);
bool OGL_Context_ANGLE_IsBackgrounded(void);

// Pins CADisplayLink to a specific target refresh rate (e.g. a negotiated
// netplay lockstep clock such as 60 Hz) for even vsync pacing and power savings.
// Pass <= 0 to restore the panel's maximum ProMotion range.
void OGL_Context_ANGLE_SetTargetFrameRate(int hz);

// Returns the achieved/OS-granted display refresh rate in Hz (e.g. 120 on
// ProMotion, 60 in Low Power Mode / Limit Frame Rate / 60 Hz panels).
// Note: netplay lobby callers sample this in menus before pinning target rate.
int OGL_Context_ANGLE_GetRefreshRate(void);

#ifdef __cplusplus
}
#endif

//
// ogl_renderer_math.h
// Pure CPU math and texture conversion helpers for the OpenGL ES 3.0 / Core GL
// renderer (kept GL-context-free so unit tests can exercise them directly).
//

#pragma once

#include "ogl_support.h"

#ifdef __cplusplus
extern "C" {
#endif

// Build a column-major orthographic projection matrix matching glOrtho().
void OGL_BuildOrthoMatrix(OGLMatrix4x4 *out, float left, float right,
                          float bottom, float top, float nearVal, float farVal);

// Compute column-major 3x3 normal matrix = inverse(transpose(upper3x3(mv))).
// Falls back to upper3x3(mv) if singular.
void OGL_ComputeNormalMatrix(const OGLMatrix4x4 *mv, float out3x3[9]);

// Multiply C = C * M in standard OpenGL column-vector convention (matches glMultMatrixf).
void OGL_Matrix_PostMultiply(OGLMatrix4x4 *current, const OGLMatrix4x4 *m);

// Transform a directional vector (w=0) by upper 3x3 of mv and normalize if non-zero.
void OGL_TransformDirectionEye(const OGLMatrix4x4 *mv, const OGLVector3D *dir,
                               float out3[3]);

// Render interpolation between two simulation ticks (draw only, never fed back to the
// simulation). Writes into *out the transform `alpha` (0..1) of the way from *prev to
// *cur and returns true; or, when the two can't be blended sensibly, writes *cur and
// returns false: when the origin moved more than maxTranslation (a respawn, a teleport),
// when any axis turned more than 45 degrees in the tick (spinning wheels), or when
// either matrix isn't finite. The translation is lerped; each axis of the 3x3 part is
// normalised, lerped, renormalised and given the lerped length, so a turning object
// keeps its size and a turn about one axis passes through the exact halfway turn (axes
// stay orthogonal to within a few thousandths for the small per-tick turns this sees,
// so they aren't re-orthonormalised).
bool OGL_InterpolateTransform(const OGLMatrix4x4 *prev, const OGLMatrix4x4 *cur,
                              float alpha, float maxTranslation,
                              OGLMatrix4x4 *out);

// The same for a camera: location and point of interest are lerped, the up vector is
// lerped and renormalised. Snaps to *cur (returning false) if the location or point of
// interest moved more than maxTranslation (camera mode change, rear view), if the look
// direction (point of interest - location) turned more than 45 degrees (rear view in the
// first-person camera, whose point of interest is 1 unit ahead) or the blended one
// collapses, or if anything isn't finite.
bool OGL_InterpolateCameraPlacement(const OGLCameraPlacement *prev,
                                    const OGLCameraPlacement *cur, float alpha,
                                    float maxTranslation,
                                    OGLCameraPlacement *out);

// Build the gamma lookup tables (gamma = 1.5).
void OGL_InitGammaTables(uint8_t ramp8[256], uint16_t ramp5[32],
                         float rampF[256], double gamma);

// Convert any supported game texture upload format into tightly packed RGBA8
// suitable for both OpenGL ES 3.0 and Desktop Core GL 3.3+ (GL_RGBA8 / GL_RGBA /
// GL_UNSIGNED_BYTE), applying the legacy 1.5 software gamma ramp unless
// noGammaFix is true. Returns true on success.
bool OGL_ConvertTextureToRGBA8(const void *srcPixels, int width, int height,
                               GLint srcFormat, GLint destFormat,
                               GLint dataType, bool noGammaFix,
                               const uint8_t gammaRamp8[256],
                               const uint16_t gammaRamp5[32],
                               uint8_t *dstRGBA8);

// Convert packed ARGB 1555 (GL_BGRA / GL_UNSIGNED_SHORT_1_5_5_5_REV, the
// terrain supertile format) to GL_UNSIGNED_SHORT_5_5_5_1 for a GL_RGB5_A1
// texture. The 5-bit gamma ramp keeps every channel in 5 bits, so this holds
// exactly the same data as OGL_ConvertTextureToRGBA8 at half the size.
bool OGL_ConvertTexture1555ToRGBA5551(const void *srcPixels, int width,
                                      int height, GLint destFormat,
                                      bool noGammaFix,
                                      const uint16_t gammaRamp5[32],
                                      uint16_t *dstRGBA5551);

// True when every texel is fully opaque: alpha byte 255 (RGBA8) or alpha bit 1
// (RGBA 5551). Such a texture samples alpha 1 under any filtering.
bool OGL_RGBA8PixelsAreOpaque(const uint8_t *rgba, size_t pixelCount);
bool OGL_RGBA5551PixelsAreOpaque(const uint16_t *pixels, size_t pixelCount);

// True when a draw's alpha test cannot discard any fragment, so the
// discard-free shader variant renders it identically. The fragment shader
// tests (vertex colour alpha, or else the current colour's alpha, clamped to
// 0..1) x (texture alpha when textured), so that is 1 whenever no per-vertex
// alpha is used, the current colour is opaque, and any bound texture is fully
// opaque. alphaMode 0 means the alpha test is off.
bool OGL_AlphaTestCannotDiscard(int alphaMode, bool useVertexColor,
                                float colorAlpha, bool textured,
                                bool textureOpaque);

// Reconcile the panel's static maximum refresh rate, the OS-granted
// CADisplayLink cadence, and the sustained swap cadence into the actual
// refresh rate to advertise to netplay (e.g. 120 Hz on ProMotion, 60 Hz in
// Low Power Mode or when presentation is capped/throttled).
int OGL_SelectAchievedRefreshRate(int displayMaxHz, int displayLinkHz,
                                  int measuredSwapHz);

#ifdef __cplusplus
}
#endif

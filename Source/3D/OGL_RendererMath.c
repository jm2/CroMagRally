//
// OGL_RendererMath.c
// Pure CPU math and texture upload conversion for the ES 3.0 / Core GL renderer.
//

#include "game.h"
#include "ogl_renderer_math.h"
#include <math.h>
#include <string.h>

void OGL_BuildOrthoMatrix(OGLMatrix4x4 *out, float left, float right,
                          float bottom, float top, float nearVal,
                          float farVal) {
  float rl = right - left;
  float tb = top - bottom;
  float fn = farVal - nearVal;

  memset(out->value, 0, sizeof(out->value));
  out->value[M00] = 2.0f / rl;
  out->value[M11] = 2.0f / tb;
  out->value[M22] = -2.0f / fn;
  out->value[M03] = -(right + left) / rl;
  out->value[M13] = -(top + bottom) / tb;
  out->value[M23] = -(farVal + nearVal) / fn;
  out->value[M33] = 1.0f;
}

void OGL_ComputeNormalMatrix(const OGLMatrix4x4 *mv, float out3x3[9]) {
  const float *m = mv->value;
  double a00 = m[M00], a01 = m[M01], a02 = m[M02];
  double a10 = m[M10], a11 = m[M11], a12 = m[M12];
  double a20 = m[M20], a21 = m[M21], a22 = m[M22];

  // Cofactor matrix C satisfies C / det(A) = inverse(transpose(A)).
  double c00 = a11 * a22 - a12 * a21;
  double c01 = a12 * a20 - a10 * a22;
  double c02 = a10 * a21 - a11 * a20;

  double c10 = a21 * a02 - a22 * a01;
  double c11 = a22 * a00 - a20 * a02;
  double c12 = a20 * a01 - a21 * a00;

  double c20 = a01 * a12 - a02 * a11;
  double c21 = a02 * a10 - a00 * a12;
  double c22 = a00 * a11 - a01 * a10;

  double maxAbs = 0.0;
  const double elems[9] = {a00, a01, a02, a10, a11, a12, a20, a21, a22};
  for (int i = 0; i < 9; i++) {
    double mag = fabs(elems[i]);
    if (mag > maxAbs)
      maxAbs = mag;
  }

  double det = a00 * c00 + a01 * c01 + a02 * c02;
  double scaleCube = maxAbs * maxAbs * maxAbs;
  if (!(maxAbs > 0.0) || !isfinite(det) || !isfinite(scaleCube) ||
      fabs(det) <= 1e-12 * scaleCube) {
    // Singular fallback: upper 3x3 column-major.
    out3x3[0] = m[M00];
    out3x3[1] = m[M10];
    out3x3[2] = m[M20];
    out3x3[3] = m[M01];
    out3x3[4] = m[M11];
    out3x3[5] = m[M21];
    out3x3[6] = m[M02];
    out3x3[7] = m[M12];
    out3x3[8] = m[M22];
    return;
  }

  double invDet = 1.0 / det;
  // Store column-major for glUniformMatrix3fv(..., GL_FALSE, ...).
  float invT[9] = {
      (float)(c00 * invDet), (float)(c10 * invDet), (float)(c20 * invDet),
      (float)(c01 * invDet), (float)(c11 * invDet), (float)(c21 * invDet),
      (float)(c02 * invDet), (float)(c12 * invDet), (float)(c22 * invDet),
  };
  for (int i = 0; i < 9; i++) {
    if (!isfinite(invT[i])) {
      out3x3[0] = m[M00];
      out3x3[1] = m[M10];
      out3x3[2] = m[M20];
      out3x3[3] = m[M01];
      out3x3[4] = m[M11];
      out3x3[5] = m[M21];
      out3x3[6] = m[M02];
      out3x3[7] = m[M12];
      out3x3[8] = m[M22];
      return;
    }
  }
  memcpy(out3x3, invT, sizeof(invT));
}

void OGL_Matrix_PostMultiply(OGLMatrix4x4 *current, const OGLMatrix4x4 *m) {
  // OGLMatrix4x4_Multiply(mA, mB, result) computes result = mB * mA in
  // column-vector notation. OpenGL glMultMatrixf(M) computes current = current * M.
  OGLMatrix4x4_Multiply(m, current, current);
}

void OGL_TransformDirectionEye(const OGLMatrix4x4 *mv, const OGLVector3D *dir,
                               float out3[3]) {
  const float *m = mv->value;
  float ex = m[M00] * dir->x + m[M01] * dir->y + m[M02] * dir->z;
  float ey = m[M10] * dir->x + m[M11] * dir->y + m[M12] * dir->z;
  float ez = m[M20] * dir->x + m[M21] * dir->y + m[M22] * dir->z;

  float lenSq = ex * ex + ey * ey + ez * ez;
  if (lenSq > 0.0f) {
    float invLen = 1.0f / sqrtf(lenSq);
    ex *= invLen;
    ey *= invLen;
    ez *= invLen;
  }
  out3[0] = ex;
  out3[1] = ey;
  out3[2] = ez;
}

void OGL_InitGammaTables(uint8_t ramp8[256], uint16_t ramp5[32],
                         float rampF[256], double gamma) {
  for (int i = 0; i < 256; i++) {
    double v = (double)i / 255.0;
    double corrected = pow(v, 1.0 / gamma);
    rampF[i] = (float)corrected;
    ramp8[i] = (uint8_t)(corrected * 255.0);
  }

  for (int i = 0; i < 32; i++) {
    double v = (double)i / 31.0;
    double corrected = pow(v, 1.0 / gamma);
    ramp5[i] = (uint16_t)(corrected * 31.0);
  }
}

static inline uint8_t Expand5To8(uint16_t v5) {
  return (uint8_t)((v5 << 3) | (v5 >> 2));
}

static inline bool ForcesOpaqueAlpha(GLint destFormat) {
  return destFormat == GL_RGB || destFormat == GL_RGB8 || destFormat == GL_RGB5;
}

// Decode one packed ARGB 1555 texel (host endian after File.c ByteswapInts):
// bit 15 = A, bits 14..10 = R, bits 9..5 = G, bits 4..0 = B. Gamma is applied
// in 5-bit space, so the result is still exactly representable in 5 bits.
static inline void Decode1555(uint16_t p, bool noGammaFix, bool forceOpaque,
                              const uint16_t gammaRamp5[32], uint16_t *r5,
                              uint16_t *g5, uint16_t *b5, uint16_t *a1) {
  *r5 = (p >> 10) & 0x1F;
  *g5 = (p >> 5) & 0x1F;
  *b5 = p & 0x1F;
  *a1 = forceOpaque ? 1 : ((p >> 15) & 0x01);
  if (!noGammaFix) {
    *r5 = gammaRamp5[*r5];
    *g5 = gammaRamp5[*g5];
    *b5 = gammaRamp5[*b5];
  }
}

bool OGL_ConvertTextureToRGBA8(const void *srcPixels, int width, int height,
                               GLint srcFormat, GLint destFormat,
                               GLint dataType, bool noGammaFix,
                               const uint8_t gammaRamp8[256],
                               const uint16_t gammaRamp5[32],
                               uint8_t *dstRGBA8) {
  if (!srcPixels || !dstRGBA8 || width <= 0 || height <= 0)
    return false;

  const size_t numPixels = (size_t)width * (size_t)height;
  const bool forceOpaqueAlpha = ForcesOpaqueAlpha(destFormat);
  const bool quantizeAlpha1Bit = (destFormat == GL_RGB5_A1);

  if (dataType == GL_UNSIGNED_BYTE) {
    const uint8_t *src = (const uint8_t *)srcPixels;
    if (srcFormat == GL_RGB) {
      for (size_t i = 0; i < numPixels; i++) {
        uint8_t r = src[i * 3 + 0];
        uint8_t g = src[i * 3 + 1];
        uint8_t b = src[i * 3 + 2];
        if (!noGammaFix) {
          r = gammaRamp8[r];
          g = gammaRamp8[g];
          b = gammaRamp8[b];
        }
        dstRGBA8[i * 4 + 0] = r;
        dstRGBA8[i * 4 + 1] = g;
        dstRGBA8[i * 4 + 2] = b;
        dstRGBA8[i * 4 + 3] = 255;
      }
      return true;
    }

    if (srcFormat == GL_BGR) {
      for (size_t i = 0; i < numPixels; i++) {
        uint8_t b = src[i * 3 + 0];
        uint8_t g = src[i * 3 + 1];
        uint8_t r = src[i * 3 + 2];
        if (!noGammaFix) {
          r = gammaRamp8[r];
          g = gammaRamp8[g];
          b = gammaRamp8[b];
        }
        dstRGBA8[i * 4 + 0] = r;
        dstRGBA8[i * 4 + 1] = g;
        dstRGBA8[i * 4 + 2] = b;
        dstRGBA8[i * 4 + 3] = 255;
      }
      return true;
    }

    if (srcFormat == GL_RGBA || srcFormat == GL_BGRA) {
      const bool swapRB = (srcFormat == GL_BGRA);
      for (size_t i = 0; i < numPixels; i++) {
        uint8_t c0 = src[i * 4 + 0];
        uint8_t g = src[i * 4 + 1];
        uint8_t c2 = src[i * 4 + 2];
        uint8_t a = src[i * 4 + 3];
        uint8_t r = swapRB ? c2 : c0;
        uint8_t b = swapRB ? c0 : c2;
        if (!noGammaFix) {
          r = gammaRamp8[r];
          g = gammaRamp8[g];
          b = gammaRamp8[b];
        }
        if (forceOpaqueAlpha) {
          a = 255;
        } else if (quantizeAlpha1Bit) {
          a = (a >= 128) ? 255 : 0;
        }
        dstRGBA8[i * 4 + 0] = r;
        dstRGBA8[i * 4 + 1] = g;
        dstRGBA8[i * 4 + 2] = b;
        dstRGBA8[i * 4 + 3] = a;
      }
      return true;
    }
    return false;
  }

  if (dataType == GL_UNSIGNED_SHORT_1_5_5_5_REV && srcFormat == GL_BGRA) {
    const uint16_t *src = (const uint16_t *)srcPixels;
    for (size_t i = 0; i < numPixels; i++) {
      uint16_t r5, g5, b5, a1;
      Decode1555(src[i], noGammaFix, forceOpaqueAlpha, gammaRamp5, &r5, &g5,
                 &b5, &a1);
      dstRGBA8[i * 4 + 0] = Expand5To8(r5);
      dstRGBA8[i * 4 + 1] = Expand5To8(g5);
      dstRGBA8[i * 4 + 2] = Expand5To8(b5);
      dstRGBA8[i * 4 + 3] = a1 ? 255 : 0;
    }
    return true;
  }

  return false;
}

bool OGL_ConvertTexture1555ToRGBA5551(const void *srcPixels, int width,
                                      int height, GLint destFormat,
                                      bool noGammaFix,
                                      const uint16_t gammaRamp5[32],
                                      uint16_t *dstRGBA5551) {
  if (!srcPixels || !dstRGBA5551 || width <= 0 || height <= 0)
    return false;

  const size_t numPixels = (size_t)width * (size_t)height;
  const bool forceOpaqueAlpha = ForcesOpaqueAlpha(destFormat);
  const uint16_t *src = (const uint16_t *)srcPixels;
  for (size_t i = 0; i < numPixels; i++) {
    uint16_t r5, g5, b5, a1;
    Decode1555(src[i], noGammaFix, forceOpaqueAlpha, gammaRamp5, &r5, &g5, &b5,
               &a1);
    // GL_UNSIGNED_SHORT_5_5_5_1: bits 15..11 = R, 10..6 = G, 5..1 = B, 0 = A.
    dstRGBA5551[i] = (uint16_t)((r5 << 11) | (g5 << 6) | (b5 << 1) | a1);
  }
  return true;
}

bool OGL_RGBA8PixelsAreOpaque(const uint8_t *rgba, size_t pixelCount) {
  if (!rgba)
    return false;
  for (size_t i = 0; i < pixelCount; i++) {
    if (rgba[i * 4 + 3] != 255)
      return false;
  }
  return true;
}

bool OGL_RGBA5551PixelsAreOpaque(const uint16_t *pixels, size_t pixelCount) {
  if (!pixels)
    return false;
  for (size_t i = 0; i < pixelCount; i++) {
    if ((pixels[i] & 1u) == 0)
      return false;
  }
  return true;
}

bool OGL_AlphaTestCannotDiscard(int alphaMode, bool useVertexColor,
                                float colorAlpha, bool textured,
                                bool textureOpaque) {
  if (alphaMode == 0)
    return true;
  return !useVertexColor && colorAlpha >= 1.0f && (!textured || textureOpaque);
}

static int SnapNearStandardRefreshTier(int hz) {
  static const int kStandardTiers[] = {30, 40, 48, 60, 72, 75, 80, 90, 120, 144, 165, 240};
  const int numTiers = (int)(sizeof(kStandardTiers) / sizeof(kStandardTiers[0]));
  int bestTier = hz;
  int bestDiff = 4; // snap only when within <= 3 Hz of the closest tier
  for (int i = 0; i < numTiers; i++) {
    int diff = hz - kStandardTiers[i];
    if (diff < 0)
      diff = -diff;
    if (diff < bestDiff) {
      bestDiff = diff;
      bestTier = kStandardTiers[i];
    }
  }
  return bestTier;
}

static int FloorToDivisorCadence(int grantedHz, int measuredHz) {
  // Floor to the highest integer divisor of grantedHz (d >= 2, e.g.
  // 120 -> 60 -> 40 -> 30; 60 -> 30; 80 -> 40; 90 -> 45 -> 30) that the
  // device sustains within a 5% measurement jitter margin, so every peer on
  // grantedHz (and 60 Hz peers when grantedHz == 120) presents evenly.
  for (int d = 2; d <= 8; d++) {
    if (grantedHz % d != 0)
      continue;
    int candidate = grantedHz / d;
    if (candidate < 30)
      break;
    if (measuredHz * 100 >= candidate * 95)
      return candidate;
  }
  return 30;
}

int OGL_SelectAchievedRefreshRate(int displayMaxHz, int displayLinkHz,
                                  int measuredSwapHz) {
  int effectiveHz = 60;
  if (displayLinkHz > 0) {
    effectiveHz = SnapNearStandardRefreshTier(displayLinkHz);
  } else if (displayMaxHz > 0) {
    effectiveHz = SnapNearStandardRefreshTier(displayMaxHz);
  }

  if (displayMaxHz > 0) {
    int snappedMax = SnapNearStandardRefreshTier(displayMaxHz);
    if (effectiveHz > snappedMax)
      effectiveHz = snappedMax;
  }

  // Allow a percentage jitter band (~7%) below the OS-granted cadence so minor
  // swap-timing noise around 113-120 Hz stays at 120 Hz without flipping. When
  // sustained presentation falls below that band, floor to an integer divisor
  // of effectiveHz (e.g. 120 -> 60 -> 40 -> 30) so the lockstep netplay clock
  // can be presented evenly on panels without irregular 1/2-refresh judder.
  if (measuredSwapHz > 0 && measuredSwapHz * 100 < effectiveHz * 93) {
    int floored = FloorToDivisorCadence(effectiveHz, measuredSwapHz);
    if (floored < effectiveHz)
      effectiveHz = floored;
  }

  return effectiveHz > 0 ? effectiveHz : 60;
}

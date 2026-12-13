#include "game.h"
#include "ogl_renderer_math.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond)                                                            \
  do {                                                                         \
    if (!(cond)) {                                                             \
      fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond); \
      exit(EXIT_FAILURE);                                                      \
    }                                                                          \
  } while (0)

#define CHECK_NEAR(a, b, eps) CHECK(fabsf((a) - (b)) <= (eps))

// Stubs referenced by 3DMath.c
OGLSetupOutputType *gGameView = NULL;
OGLMatrix4x4 gLocalToFrustumMatrix;
float gFramesPerSecondFrac = 1.0f / 60.0f;
Boolean IsPointInTriangle(float x, float z, float x1, float z1, float x2,
                          float z2, float x3, float z3) {
  (void)x; (void)z; (void)x1; (void)z1; (void)x2; (void)z2; (void)x3; (void)z3;
  return false;
}
void DoFatalAlert(const char *fmt, ...) {
  (void)fmt;
  exit(EXIT_FAILURE);
}

static void TransformPoint4(const OGLMatrix4x4 *m, float x, float y, float z,
                            float out[4]) {
  out[0] = m->value[M00] * x + m->value[M01] * y + m->value[M02] * z +
           m->value[M03];
  out[1] = m->value[M10] * x + m->value[M11] * y + m->value[M12] * z +
           m->value[M13];
  out[2] = m->value[M20] * x + m->value[M21] * y + m->value[M22] * z +
           m->value[M23];
  out[3] = m->value[M30] * x + m->value[M31] * y + m->value[M32] * z +
           m->value[M33];
}

static void TestOrthoMatrix(void) {
  OGLMatrix4x4 m;
  float p[4];

  // Matches kProjectionType2DOrthoFullRect: glOrtho(0, 640, 480, 0, 0, 1)
  OGL_BuildOrthoMatrix(&m, 0.0f, 640.0f, 480.0f, 0.0f, 0.0f, 1.0f);
  TransformPoint4(&m, 0.0f, 0.0f, 0.0f, p);
  CHECK_NEAR(p[0], -1.0f, 1e-5f);
  CHECK_NEAR(p[1], 1.0f, 1e-5f);
  CHECK_NEAR(p[2], -1.0f, 1e-5f);
  CHECK_NEAR(p[3], 1.0f, 1e-5f);

  TransformPoint4(&m, 640.0f, 480.0f, -1.0f, p);
  CHECK_NEAR(p[0], 1.0f, 1e-5f);
  CHECK_NEAR(p[1], -1.0f, 1e-5f);
  CHECK_NEAR(p[2], 1.0f, 1e-5f);

  // Matches kProjectionType2DOrthoCentered: glOrtho(-320, 320, 240, -240, 0, 1)
  OGL_BuildOrthoMatrix(&m, -320.0f, 320.0f, 240.0f, -240.0f, 0.0f, 1.0f);
  TransformPoint4(&m, 0.0f, 0.0f, 0.0f, p);
  CHECK_NEAR(p[0], 0.0f, 1e-5f);
  CHECK_NEAR(p[1], 0.0f, 1e-5f);
  CHECK_NEAR(p[2], -1.0f, 1e-5f);
}

static void TestMatrixPostMultiplyOrder(void) {
  // OpenGL glTranslatef(10, 20, 0); glScalef(2, 3, 1); glRotatef(90, 0, 0, 1);
  // Applied to point (1, 0, 0):
  //   RotateZ(90°) -> (0, 1, 0)
  //   Scale(2,3,1) -> (0, 3, 0)
  //   Translate(10,20,0) -> (10, 23, 0)
  OGLMatrix4x4 mv, t, s, r;
  OGLMatrix4x4_SetIdentity(&mv);
  OGLMatrix4x4_SetTranslate(&t, 10.0f, 20.0f, 0.0f);
  OGLMatrix4x4_SetScale(&s, 2.0f, 3.0f, 1.0f);
  OGLMatrix4x4_SetRotate_Z(&r, PI * 0.5f);

  OGL_Matrix_PostMultiply(&mv, &t);
  OGL_Matrix_PostMultiply(&mv, &s);
  OGL_Matrix_PostMultiply(&mv, &r);

  float p[4];
  TransformPoint4(&mv, 1.0f, 0.0f, 0.0f, p);
  CHECK_NEAR(p[0], 10.0f, 1e-4f);
  CHECK_NEAR(p[1], 23.0f, 1e-4f);
  CHECK_NEAR(p[2], 0.0f, 1e-4f);
  CHECK_NEAR(p[3], 1.0f, 1e-4f);
}

static void TestNormalMatrix(void) {
  // Non-uniform scale (2, 0.5, 4) -> inverse transpose is diag(0.5, 2.0, 0.25)
  OGLMatrix4x4 mv;
  OGLMatrix4x4_SetScale(&mv, 2.0f, 0.5f, 4.0f);
  float n[9];
  OGL_ComputeNormalMatrix(&mv, n);
  CHECK_NEAR(n[0], 0.5f, 1e-5f);
  CHECK_NEAR(n[4], 2.0f, 1e-5f);
  CHECK_NEAR(n[8], 0.25f, 1e-5f);
  CHECK_NEAR(n[1], 0.0f, 1e-5f);
  CHECK_NEAR(n[3], 0.0f, 1e-5f);

  // Reflection (-1, 1, 1) -> inverse transpose is (-1, 1, 1)
  OGLMatrix4x4_SetScale(&mv, -1.0f, 1.0f, 1.0f);
  OGL_ComputeNormalMatrix(&mv, n);
  CHECK_NEAR(n[0], -1.0f, 1e-5f);
  CHECK_NEAR(n[4], 1.0f, 1e-5f);
  CHECK_NEAR(n[8], 1.0f, 1e-5f);

  // Non-diagonal rotation + nonuniform scale: transformed normal must remain
  // perpendicular to transformed tangents (catches accidental transpose).
  OGLMatrix4x4 rx, rz, s;
  OGLMatrix4x4_SetIdentity(&mv);
  OGLMatrix4x4_SetRotate_X(&rx, 0.4f);
  OGLMatrix4x4_SetRotate_Z(&rz, 0.6f);
  OGLMatrix4x4_SetScale(&s, 2.0f, 0.5f, 4.0f);
  OGL_Matrix_PostMultiply(&mv, &rx);
  OGL_Matrix_PostMultiply(&mv, &rz);
  OGL_Matrix_PostMultiply(&mv, &s);
  OGL_ComputeNormalMatrix(&mv, n);

  const float n0[3] = {1.0f, 2.0f, 3.0f};
  const float tangents[2][3] = {
      {-2.0f, 1.0f, 0.0f}, // dot(n0, t0) == 0
      {0.0f, -3.0f, 2.0f}, // dot(n0, t1) == 0
  };
  // Column-major 3x3 normal transform: nOut = n * n0
  float nOut[3] = {
      n[0] * n0[0] + n[3] * n0[1] + n[6] * n0[2],
      n[1] * n0[0] + n[4] * n0[1] + n[7] * n0[2],
      n[2] * n0[0] + n[5] * n0[1] + n[8] * n0[2],
  };
  float nLenSq = nOut[0] * nOut[0] + nOut[1] * nOut[1] + nOut[2] * nOut[2];
  CHECK(nLenSq > 1e-3f);
  for (int ti = 0; ti < 2; ti++) {
    const float *t = tangents[ti];
    float tOut[3] = {
        mv.value[M00] * t[0] + mv.value[M01] * t[1] + mv.value[M02] * t[2],
        mv.value[M10] * t[0] + mv.value[M11] * t[1] + mv.value[M12] * t[2],
        mv.value[M20] * t[0] + mv.value[M21] * t[1] + mv.value[M22] * t[2],
    };
    float dot = nOut[0] * tOut[0] + nOut[1] * tOut[1] + nOut[2] * tOut[2];
    CHECK_NEAR(dot, 0.0f, 1e-4f);
  }

  // Tiny invertible nonuniform scale (det = 6e-15 < 1e-12): must invert
  // accurately instead of falling back to the forward scale.
  OGLMatrix4x4_SetScale(&mv, 1e-5f, 2e-5f, 3e-5f);
  OGL_ComputeNormalMatrix(&mv, n);
  CHECK(n[0] > 0.0f && n[4] > 0.0f && n[8] > 0.0f);
  CHECK_NEAR(n[0] / n[4], 2.0f, 1e-4f);
  CHECK_NEAR(n[0] / n[8], 3.0f, 1e-4f);

  // Singular scale (0, 1, 1) -> finite fallback, no NaN
  OGLMatrix4x4_SetScale(&mv, 0.0f, 1.0f, 1.0f);
  OGL_ComputeNormalMatrix(&mv, n);
  for (int i = 0; i < 9; i++)
    CHECK(isfinite(n[i]));
}

static void TestLightDirectionTransform(void) {
  // 90° rotation about Y maps (1, 0, 0) -> (0, 0, -1)
  OGLMatrix4x4 mv;
  OGLMatrix4x4_SetRotate_Y(&mv, PI * 0.5f);
  OGLVector3D dir = {2.0f, 0.0f, 0.0f};
  float eye[3];
  OGL_TransformDirectionEye(&mv, &dir, eye);
  CHECK_NEAR(eye[0], 0.0f, 1e-5f);
  CHECK_NEAR(eye[1], 0.0f, 1e-5f);
  CHECK_NEAR(eye[2], -1.0f, 1e-5f);
}

static void TestTextureConversion(void) {
  uint8_t ramp8[256];
  uint16_t ramp5[32];
  float rampF[256];
  OGL_InitGammaTables(ramp8, ramp5, rampF, 1.5);

  CHECK(ramp8[0] == 0);
  CHECK(ramp8[255] == 255);
  CHECK(ramp8[128] > 128); // gamma 1.5 brightens midtones
  CHECK(ramp5[0] == 0);
  CHECK(ramp5[31] == 31);
  CHECK(ramp5[16] > 16);

  // 1. GL_RGB -> RGBA8 with gamma and opaque alpha
  uint8_t rgb[3] = {64, 128, 255};
  uint8_t out[4] = {0};
  CHECK(OGL_ConvertTextureToRGBA8(rgb, 1, 1, GL_RGB, GL_RGB, GL_UNSIGNED_BYTE,
                                  false, ramp8, ramp5, out));
  CHECK(out[0] == ramp8[64] && out[1] == ramp8[128] && out[2] == 255 &&
        out[3] == 255);

  // 2. GL_BGR -> RGBA8 swaps R and B
  uint8_t bgr[3] = {10, 20, 30};
  CHECK(OGL_ConvertTextureToRGBA8(bgr, 1, 1, GL_BGR, GL_RGB, GL_UNSIGNED_BYTE,
                                  true, ramp8, ramp5, out));
  CHECK(out[0] == 30 && out[1] == 20 && out[2] == 10 && out[3] == 255);

  // 3. GL_RGBA with GL_RGB dest forces alpha = 255 (e.g. Pillarbox / BoneCollage)
  uint8_t rgba[4] = {100, 150, 200, 42};
  CHECK(OGL_ConvertTextureToRGBA8(rgba, 1, 1, GL_RGBA, GL_RGB, GL_UNSIGNED_BYTE,
                                  true, ramp8, ramp5, out));
  CHECK(out[0] == 100 && out[1] == 150 && out[2] == 200 && out[3] == 255);

  // 4. GL_RGBA with GL_RGBA dest preserves alpha
  CHECK(OGL_ConvertTextureToRGBA8(rgba, 1, 1, GL_RGBA, GL_RGBA,
                                  GL_UNSIGNED_BYTE, true, ramp8, ramp5, out));
  CHECK(out[3] == 42);

  // 5. GL_RGBA with GL_RGB5_A1 quantizes alpha to 1 bit
  CHECK(OGL_ConvertTextureToRGBA8(rgba, 1, 1, GL_RGBA, GL_RGB5_A1,
                                  GL_UNSIGNED_BYTE, true, ramp8, ramp5, out));
  CHECK(out[3] == 0);
  rgba[3] = 200;
  CHECK(OGL_ConvertTextureToRGBA8(rgba, 1, 1, GL_RGBA, GL_RGB5_A1,
                                  GL_UNSIGNED_BYTE, true, ramp8, ramp5, out));
  CHECK(out[3] == 255);

  // 6. GL_BGRA with gamma corrects R, G, B (not alpha)
  uint8_t bgra[4] = {64, 128, 192, 77};
  CHECK(OGL_ConvertTextureToRGBA8(bgra, 1, 1, GL_BGRA, GL_RGBA,
                                  GL_UNSIGNED_BYTE, false, ramp8, ramp5, out));
  CHECK(out[0] == ramp8[192] && out[1] == ramp8[128] && out[2] == ramp8[64] &&
        out[3] == 77);

  // 7. Terrain supertile 1555_REV -> RGBA8 with 5-bit gamma and opaque alpha
  uint16_t p1555 = (uint16_t)((0u << 15) | (16u << 10) | (8u << 5) | 31u);
  CHECK(OGL_ConvertTextureToRGBA8(&p1555, 1, 1, GL_BGRA, GL_RGB,
                                  GL_UNSIGNED_SHORT_1_5_5_5_REV, false, ramp8,
                                  ramp5, out));
  uint16_t gr = ramp5[16];
  uint16_t gg = ramp5[8];
  CHECK(out[0] == (uint8_t)((gr << 3) | (gr >> 2)));
  CHECK(out[1] == (uint8_t)((gg << 3) | (gg >> 2)));
  CHECK(out[2] == 255);
  CHECK(out[3] == 255);

  // 8. Unsupported combination rejected cleanly
  CHECK(!OGL_ConvertTextureToRGBA8(rgb, 1, 1, 0x9999, GL_RGBA, GL_UNSIGNED_BYTE,
                                   true, ramp8, ramp5, out));
}

// Builds an object's transform as UpdateObjectTransforms does: scale, rotate about y,
// then translate.
static void ObjectTransform(OGLMatrix4x4 *out, float scale, float rotY, float x,
                            float y, float z) {
  OGLMatrix4x4 s, r;
  OGLMatrix4x4_SetScale(&s, scale, scale, scale);
  OGLMatrix4x4_SetRotate_Y(&r, rotY);
  r.value[M03] = x;
  r.value[M13] = y;
  r.value[M23] = z;
  OGLMatrix4x4_Multiply(&s, &r, out);
}

static void CheckMatricesNear(const OGLMatrix4x4 *a, const OGLMatrix4x4 *b,
                              float eps) {
  for (int i = 0; i < 16; i++)
    CHECK_NEAR(a->value[i], b->value[i], eps);
}

static void TestTransformInterpolation(void) {
  OGLMatrix4x4 prev, cur, mid, expected, out;

  /* ENDS AND MIDPOINT OF A MOVING, TURNING, GROWING OBJECT */

  ObjectTransform(&prev, 2.0f, 0.10f, 100.0f, 10.0f, -50.0f);
  ObjectTransform(&cur, 2.2f, 0.30f, 140.0f, 12.0f, -30.0f);

  CHECK(OGL_InterpolateTransform(&prev, &cur, 0.0f, 500.0f, &out));
  CheckMatricesNear(&out, &prev, 1e-4f);
  CHECK(OGL_InterpolateTransform(&prev, &cur, 1.0f, 500.0f, &out));
  CheckMatricesNear(&out, &cur, 1e-4f);

  CHECK(OGL_InterpolateTransform(&prev, &cur, 0.5f, 500.0f, &mid));
  ObjectTransform(&expected, 2.1f, 0.20f, 120.0f, 11.0f, -40.0f);
  CHECK_NEAR(mid.value[M03], 120.0f, 1e-3f);
  CHECK_NEAR(mid.value[M13], 11.0f, 1e-3f);
  CHECK_NEAR(mid.value[M23], -40.0f, 1e-3f);
  // Lerping the axes and restoring their length gives the halfway turn and size
  // (exactly, for a turn about one axis).
  CheckMatricesNear(&mid, &expected, 1e-4f);

  /* OUT-OF-RANGE ALPHA CLAMPS */

  CHECK(OGL_InterpolateTransform(&prev, &cur, -1.0f, 500.0f, &out));
  CheckMatricesNear(&out, &prev, 1e-4f);
  CHECK(OGL_InterpolateTransform(&prev, &cur, 7.0f, 500.0f, &out));
  CheckMatricesNear(&out, &cur, 1e-4f);

  /* SNAPS TO THE CURRENT TICK: TELEPORT, FAST SPIN, NOT FINITE */

  ObjectTransform(&cur, 2.0f, 0.10f, 100.0f + 600.0f, 10.0f, -50.0f);
  CHECK(!OGL_InterpolateTransform(&prev, &cur, 0.5f, 500.0f, &out));
  CHECK(memcmp(&out, &cur, sizeof(out)) == 0);

  ObjectTransform(&cur, 2.0f, 0.10f + 1.2f, 105.0f, 10.0f, -50.0f); // a wheel
  CHECK(!OGL_InterpolateTransform(&prev, &cur, 0.5f, 500.0f, &out));
  CHECK(memcmp(&out, &cur, sizeof(out)) == 0);

  ObjectTransform(&cur, 2.0f, 0.10f, 105.0f, 10.0f, -50.0f);
  prev.value[M23] = NAN;
  CHECK(!OGL_InterpolateTransform(&prev, &cur, 0.5f, 500.0f, &out));
  CHECK(memcmp(&out, &cur, sizeof(out)) == 0);

  // Huge but finite axes: their lengths overflow to +inf (and a dot to NaN), so there
  // is no sensible blend; snap rather than write NaN.
  ObjectTransform(&prev, 1e20f, 0.10f, 100.0f, 10.0f, -50.0f);
  ObjectTransform(&cur, 1e20f, 0.12f, 105.0f, 10.0f, -50.0f);
  CHECK(!OGL_InterpolateTransform(&prev, &cur, 0.5f, 500.0f, &out));
  CHECK(memcmp(&out, &cur, sizeof(out)) == 0);
  ObjectTransform(&prev, 2.0f, 0.10f, 100.0f, 10.0f, -50.0f);
  CHECK(!OGL_InterpolateTransform(&prev, &cur, 0.5f, 500.0f, &out));
  CHECK(memcmp(&out, &cur, sizeof(out)) == 0);
  CHECK(!OGL_InterpolateTransform(&cur, &prev, 0.5f, 500.0f, &out));
  CHECK(memcmp(&out, &prev, sizeof(out)) == 0);
}

static void TestCameraInterpolation(void) {
  OGLCameraPlacement prev = {{0, 100, 0}, {0, 0, 1000}, {0, 1, 0}};
  OGLCameraPlacement cur = {{50, 110, 20}, {40, 0, 1100}, {0.6f, 0.8f, 0}};
  OGLCameraPlacement out;

  CHECK(OGL_InterpolateCameraPlacement(&prev, &cur, 0.5f, 500.0f, &out));
  CHECK_NEAR(out.cameraLocation.x, 25.0f, 1e-4f);
  CHECK_NEAR(out.cameraLocation.y, 105.0f, 1e-4f);
  CHECK_NEAR(out.cameraLocation.z, 10.0f, 1e-4f);
  CHECK_NEAR(out.pointOfInterest.x, 20.0f, 1e-4f);
  CHECK_NEAR(out.pointOfInterest.z, 1050.0f, 1e-3f);
  float upLen = sqrtf(out.upVector.x * out.upVector.x +
                      out.upVector.y * out.upVector.y +
                      out.upVector.z * out.upVector.z);
  CHECK_NEAR(upLen, 1.0f, 1e-5f);
  CHECK(out.upVector.x > 0.0f && out.upVector.x < 0.6f);

  // Rear view / camera mode change: the camera jumps, so draw where it is now.
  cur.cameraLocation.z = -2000.0f;
  CHECK(!OGL_InterpolateCameraPlacement(&prev, &cur, 0.5f, 500.0f, &out));
  CHECK(memcmp(&out, &cur, sizeof(out)) == 0);

  // Up vector flipped over within the tick: nothing sensible between them.
  cur = prev;
  cur.upVector.y = -1.0f;
  CHECK(!OGL_InterpolateCameraPlacement(&prev, &cur, 0.5f, 500.0f, &out));
  CHECK(memcmp(&out, &cur, sizeof(out)) == 0);

  /* FIRST-PERSON CAMERA: THE POINT OF INTEREST IS 1 UNIT AHEAD OF THE EYE */

  // Rear view flips it ~2 units, far under the snap distance; lerped, it would pass
  // through the eye (a degenerate look-at), so draw where it looks now.
  OGLCameraPlacement eyePrev = {{1000, 250, 2000}, {1000, 250, 2001}, {0, 1, 0}};
  OGLCameraPlacement eyeCur = {{1000, 250, 2040}, {1000, 250, 2039}, {0, 1, 0}};
  CHECK(!OGL_InterpolateCameraPlacement(&eyePrev, &eyeCur, 0.5f, 500.0f, &out));
  CHECK(memcmp(&out, &eyeCur, sizeof(out)) == 0);
  CHECK(!OGL_InterpolateCameraPlacement(&eyeCur, &eyePrev, 0.25f, 500.0f, &out));
  CHECK(memcmp(&out, &eyePrev, sizeof(out)) == 0);

  // A sharp quarter turn (more than 45 degrees in one tick) snaps too.
  eyeCur.pointOfInterest = (OGLPoint3D){1001, 250, 2040};
  CHECK(!OGL_InterpolateCameraPlacement(&eyePrev, &eyeCur, 0.5f, 500.0f, &out));
  CHECK(memcmp(&out, &eyeCur, sizeof(out)) == 0);

  // A normal small turn while driving still blends, looking between the two.
  const float turn = 0.05f; // radians in one tick
  eyeCur.pointOfInterest = (OGLPoint3D){1000 + sinf(turn), 250, 2040 + cosf(turn)};
  CHECK(OGL_InterpolateCameraPlacement(&eyePrev, &eyeCur, 0.5f, 500.0f, &out));
  CHECK_NEAR(out.cameraLocation.z, 2020.0f, 1e-3f);
  float lx = out.pointOfInterest.x - out.cameraLocation.x;
  float lz = out.pointOfInterest.z - out.cameraLocation.z;
  CHECK_NEAR(atan2f(lx, lz), turn * 0.5f, 1e-3f);
  CHECK(sqrtf(lx * lx + lz * lz) > 0.99f);

  // A zero-length look (point of interest on the eye) or one that isn't finite: snap.
  eyeCur.pointOfInterest = eyeCur.cameraLocation;
  CHECK(!OGL_InterpolateCameraPlacement(&eyePrev, &eyeCur, 0.5f, 500.0f, &out));
  CHECK(memcmp(&out, &eyeCur, sizeof(out)) == 0);
  OGLCameraPlacement farPrev = {{0, 0, 0}, {2e19f, 0, 0}, {0, 1, 0}};
  OGLCameraPlacement farCur = {{0, 0, 0}, {2e19f, 0, 1e18f}, {0, 1, 0}};
  CHECK(!OGL_InterpolateCameraPlacement(&farPrev, &farCur, 0.5f, INFINITY,
                                        &out)); // its length overflows
  CHECK(memcmp(&out, &farCur, sizeof(out)) == 0);
}

// The 16-bit terrain path must hold exactly the texels the RGBA8 path produced:
// expanding each 5551 channel back to 8 bits must reproduce the RGBA8 output
// for every possible 1555 input, with and without gamma, opaque or not.
static void TestTexture1555To5551MatchesRGBA8(void) {
  uint8_t ramp8[256];
  uint16_t ramp5[32];
  float rampF[256];
  OGL_InitGammaTables(ramp8, ramp5, rampF, 1.5);

  enum { kCount = 65536 };
  uint16_t *src = (uint16_t *)malloc(kCount * sizeof(uint16_t));
  uint16_t *packed = (uint16_t *)malloc(kCount * sizeof(uint16_t));
  uint8_t *rgba8 = (uint8_t *)malloc(kCount * 4);
  CHECK(src && packed && rgba8);
  for (int i = 0; i < kCount; i++)
    src[i] = (uint16_t)i;

  const GLint destFormats[] = {GL_RGB, GL_RGBA, GL_RGB5, GL_RGB5_A1};
  for (size_t d = 0; d < sizeof(destFormats) / sizeof(destFormats[0]); d++) {
    for (int gammaOff = 0; gammaOff <= 1; gammaOff++) {
      // 256 x 256 exercises the multi-row path as well.
      CHECK(OGL_ConvertTexture1555ToRGBA5551(src, 256, 256, destFormats[d],
                                             gammaOff != 0, ramp5, packed));
      CHECK(OGL_ConvertTextureToRGBA8(src, 256, 256, GL_BGRA, destFormats[d],
                                      GL_UNSIGNED_SHORT_1_5_5_5_REV,
                                      gammaOff != 0, ramp8, ramp5, rgba8));
      for (int i = 0; i < kCount; i++) {
        uint16_t q = packed[i];
        uint16_t r5 = (q >> 11) & 0x1F;
        uint16_t g5 = (q >> 6) & 0x1F;
        uint16_t b5 = (q >> 1) & 0x1F;
        CHECK(rgba8[i * 4 + 0] == (uint8_t)((r5 << 3) | (r5 >> 2)));
        CHECK(rgba8[i * 4 + 1] == (uint8_t)((g5 << 3) | (g5 >> 2)));
        CHECK(rgba8[i * 4 + 2] == (uint8_t)((b5 << 3) | (b5 >> 2)));
        CHECK(rgba8[i * 4 + 3] == ((q & 1) ? 255 : 0));
      }
    }
  }

  // Opaque destinations force alpha on even when the source alpha bit is 0.
  uint16_t clear = 0x7FFF;
  uint16_t out = 0;
  CHECK(OGL_ConvertTexture1555ToRGBA5551(&clear, 1, 1, GL_RGB, true, ramp5,
                                         &out));
  CHECK(out == 0xFFFF);
  CHECK(OGL_ConvertTexture1555ToRGBA5551(&clear, 1, 1, GL_RGBA, true, ramp5,
                                         &out));
  CHECK(out == 0xFFFE);
  CHECK(!OGL_ConvertTexture1555ToRGBA5551(NULL, 1, 1, GL_RGB, true, ramp5,
                                          &out));

  free(src);
  free(packed);
  free(rgba8);
}

static void TestOpaqueTextureDetection(void) {
  uint8_t rgba[4 * 3] = {1, 2, 3, 255, 4, 5, 6, 255, 7, 8, 9, 255};
  CHECK(OGL_RGBA8PixelsAreOpaque(rgba, 3));
  rgba[7] = 254;
  CHECK(!OGL_RGBA8PixelsAreOpaque(rgba, 3));
  CHECK(OGL_RGBA8PixelsAreOpaque(rgba, 1)); // only the first texel counted
  CHECK(!OGL_RGBA8PixelsAreOpaque(NULL, 1));

  uint16_t packed[3] = {0xFFFF, 0x0001, 0x8421};
  CHECK(OGL_RGBA5551PixelsAreOpaque(packed, 3));
  packed[2] = 0x8420;
  CHECK(!OGL_RGBA5551PixelsAreOpaque(packed, 3));
  CHECK(!OGL_RGBA5551PixelsAreOpaque(NULL, 1));

  // Terrain: 1555 source into a GL_RGB texture is always opaque, even where
  // the source alpha bit is clear; into GL_RGBA it keeps the cutout.
  uint8_t ramp8[256];
  uint16_t ramp5[32];
  float rampF[256];
  OGL_InitGammaTables(ramp8, ramp5, rampF, 1.0);
  uint16_t src[2] = {0x7FFF, 0xFFFF};
  uint16_t out[2];
  CHECK(OGL_ConvertTexture1555ToRGBA5551(src, 2, 1, GL_RGB, true, ramp5, out));
  CHECK(OGL_RGBA5551PixelsAreOpaque(out, 2));
  CHECK(OGL_ConvertTexture1555ToRGBA5551(src, 2, 1, GL_RGBA, true, ramp5, out));
  CHECK(!OGL_RGBA5551PixelsAreOpaque(out, 2));
}

static void TestAlphaTestCannotDiscard(void) {
  // Alpha test off: nothing to discard.
  CHECK(OGL_AlphaTestCannotDiscard(0, true, 0.0f, true, false));

  for (int mode = 1; mode <= 2; mode++) {
    // Opaque colour, opaque texture (terrain, most BG3D materials).
    CHECK(OGL_AlphaTestCannotDiscard(mode, false, 1.0f, true, true));
    // Opaque untextured colour.
    CHECK(OGL_AlphaTestCannotDiscard(mode, false, 1.0f, false, false));
    // Cutout or unknown texture (trees, foliage, sprites): may discard.
    CHECK(!OGL_AlphaTestCannotDiscard(mode, false, 1.0f, true, false));
    // Fading colour: may discard.
    CHECK(!OGL_AlphaTestCannotDiscard(mode, false, 0.5f, true, true));
    CHECK(!OGL_AlphaTestCannotDiscard(mode, false, NAN, false, false));
    // Per-vertex alpha is unknown: may discard.
    CHECK(!OGL_AlphaTestCannotDiscard(mode, true, 1.0f, false, false));
  }
}

static void TestAchievedRefreshRate(void) {
  // ProMotion 120 Hz running smoothly (minor swap jitter still reports 120)
  CHECK(OGL_SelectAchievedRefreshRate(120, 120, 118) == 120);
  CHECK(OGL_SelectAchievedRefreshRate(120, 119, 119) == 120);
  CHECK(OGL_SelectAchievedRefreshRate(120, 121, 120) == 120);

  // ProMotion 120 Hz in Low Power Mode / Limit Frame Rate (CADisplayLink grants 60)
  CHECK(OGL_SelectAchievedRefreshRate(120, 60, 60) == 60);
  CHECK(OGL_SelectAchievedRefreshRate(120, 59, 59) == 60);

  // ProMotion 120 Hz device sustaining only 60 FPS (e.g. capped or throttled)
  CHECK(OGL_SelectAchievedRefreshRate(120, 120, 60) == 60);
  CHECK(OGL_SelectAchievedRefreshRate(120, 120, 58) == 60);

  // ProMotion 120 Hz device granted 80 Hz
  CHECK(OGL_SelectAchievedRefreshRate(120, 80, 80) == 80);

  // Closely-spaced 72 / 75 / 80 Hz granted cadences snap to the nearest tier
  CHECK(OGL_SelectAchievedRefreshRate(75, 75, 75) == 75);
  CHECK(OGL_SelectAchievedRefreshRate(75, 74, 74) == 75);
  CHECK(OGL_SelectAchievedRefreshRate(80, 78, 78) == 80);

  // Sustained rates below the ~7% jitter band floor to an even divisor of the
  // granted cadence (120 -> 60 -> 40 -> 30; 80 -> 40; 60 -> 30) so lockstep
  // peers present evenly without irregular 1/2-refresh judder.
  CHECK(OGL_SelectAchievedRefreshRate(120, 120, 116) == 120);
  CHECK(OGL_SelectAchievedRefreshRate(120, 120, 112) == 120);
  CHECK(OGL_SelectAchievedRefreshRate(120, 120, 102) == 60);
  CHECK(OGL_SelectAchievedRefreshRate(120, 120, 101) == 60);
  CHECK(OGL_SelectAchievedRefreshRate(120, 120, 75) == 60);
  CHECK(OGL_SelectAchievedRefreshRate(120, 120, 72) == 60);
  CHECK(OGL_SelectAchievedRefreshRate(120, 120, 69) == 60);
  CHECK(OGL_SelectAchievedRefreshRate(120, 120, 48) == 40);
  CHECK(OGL_SelectAchievedRefreshRate(120, 120, 35) == 30);
  CHECK(OGL_SelectAchievedRefreshRate(120, 80, 50) == 40);
  CHECK(OGL_SelectAchievedRefreshRate(60, 60, 40) == 30);

  // Standard 60 Hz panel never reports above panel max
  CHECK(OGL_SelectAchievedRefreshRate(60, 120, 120) == 60);
  CHECK(OGL_SelectAchievedRefreshRate(60, 60, 60) == 60);

  // Startup before samples arrive falls back to displayMaxHz (or 60)
  CHECK(OGL_SelectAchievedRefreshRate(120, 0, 0) == 120);
  CHECK(OGL_SelectAchievedRefreshRate(60, 0, 0) == 60);
  CHECK(OGL_SelectAchievedRefreshRate(0, 0, 0) == 60);
}

int main(void) {
  TestOrthoMatrix();
  TestMatrixPostMultiplyOrder();
  TestNormalMatrix();
  TestLightDirectionTransform();
  TestTextureConversion();
  TestTransformInterpolation();
  TestCameraInterpolation();
  TestTexture1555To5551MatchesRGBA8();
  TestOpaqueTextureDetection();
  TestAlphaTestCannotDiscard();
  TestAchievedRefreshRate();
  printf("PASS: RendererTests\n");
  return 0;
}

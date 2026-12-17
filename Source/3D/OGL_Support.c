/****************************/
/*   OPENGL SUPPORT.C       */
/*   By Brian Greenstone    */
/* (c)2001 Pangea Software  */
/* (c)2022 Iliyas Jorio     */
/****************************/

/****************************/
/*    EXTERNALS             */
/****************************/

#include "game.h"
#include "netlab.h"
#include "ogl_renderer_math.h"
#include "pillarbox.h"
#include "stb_image.h"
#if defined(CMR_IOS_ANGLE)
#include "ogl_context_ios_angle.h"
#endif
#include <math.h>
#include <stddef.h>

extern SDL_Window *gSDLWindow;
extern int gCurrentAntialiasingLevel;

_Static_assert(sizeof(OGLColorBGRA16) == 2,
               "OGLColorBGRA16 must fit on 2 bytes");

/****************************/
/*    PROTOTYPES            */
/****************************/

static void InitDebugText(void);

static void OGL_CreateDrawContext(void);
static void OGL_DisposeDrawContext(void);
static void OGL_InitDrawContext(void);
static void OGL_SetStyles(OGLSetupInputType *setupDefPtr);
static void OGL_CreateLights(OGLLightDefType *lightDefPtr);
static void OGL_UpdatePaneDimensions(Byte whichPane);
static void OGL_InitRendererResources(void);
static void OGL_DisposeRendererResources(void);

/****************************/
/*    CONSTANTS             */
/****************************/

#define STATE_STACK_SIZE 20
#define GAMMA_CORRECTION 1.5
#define TEX_WRAP_CACHE_SIZE 512
#define INITIAL_STREAM_VBO_BYTES (4u * 1024u * 1024u)
#define INITIAL_STREAM_EBO_BYTES (2u * 1024u * 1024u)

enum {
  kAttribLocation_Position = 0,
  kAttribLocation_Normal = 1,
  kAttribLocation_TexCoord = 2,
  kAttribLocation_Color = 3,
};

/*********************/
/*    TYPES          */
/*********************/

typedef struct {
  OGLMatrix4x4 modelView;
  OGLMatrix4x4 projection;
  float color[4];
  GLenum blendSrc;
  GLenum blendDst;
  OGLAlphaTestMode alphaMode;
  int projectionType;
  Boolean lighting;
  Boolean cullFace;
  Boolean depthTest;
  Boolean depthMask;
  Boolean normalize;
  Boolean texturing;
  Boolean blend;
  Boolean alphaTest;
} OGLRenderState;

typedef struct {
  GLuint tex;
  GLenum wrapS;
  GLenum wrapT;
} OGLTexWrapCacheEntry;

typedef struct {
  GLuint program;
  GLint uModelView;
  GLint uProjection;
  GLint uNormalMatrix;
  GLint uLighting;
  GLint uNormalize;
  GLint uHasNormal;
  GLint uUseVertexColor;
  GLint uCurrentColor;
  GLint uSceneAmbient;
  GLint uNumLights;
  GLint uLightDirEye;
  GLint uLightDiffuse;
  GLint uTexture;
  GLint uTextured;
  GLint uAlphaMode; // -1 in the opaque variant, which has no alpha test

  // Uniform values last uploaded to this program. Uniforms are per-program
  // state, so each variant keeps its own cache.
  Boolean uniformsValid;
  int lighting;
  int normalize;
  int hasNormal;
  int useVertexColor;
  int textured;
  int alphaMode;
  float currentColor[4];
} OGLShaderProgram;

// Two programs share the vertex shader. Only the alpha-test variant's fragment
// shader contains `discard`: tile-based mobile GPUs decide per shader whether a
// fragment may be discarded, and a shader that can discard loses early depth
// testing and hidden-surface removal for every draw that uses it. Opaque draws
// therefore use a variant without it.
enum {
  kShaderVariant_Opaque = 0,
  kShaderVariant_AlphaTest = 1,
  kNumShaderVariants
};
#define kAllShaderVariants ((uint8_t)((1u << kNumShaderVariants) - 1u))

typedef struct {
  Boolean valid;
  Boolean cullFace;
  Boolean depthTest;
  Boolean depthMask;
  Boolean blend;
  GLenum blendSrc;
  GLenum blendDst;
} OGLAppliedState;

/*********************/
/*    VARIABLES      */
/*********************/

SDL_GLContext gAGLContext = nil;

OGLMatrix4x4 gViewToFrustumMatrix, gLocalToViewMatrix, gLocalToFrustumMatrix;
OGLMatrix4x4 gWorldToWindowMatrix[MAX_VIEWPORTS],
    gFrustumToWindowMatrix[MAX_VIEWPORTS];

int gCurrentSplitScreenPane = 0;
int gNumSplitScreenPanes = 1; // does NOT account for global overlay viewport
Byte gActiveSplitScreenMode =
    SPLITSCREEN_MODE_NONE; // currently active split mode
Boolean gDrawingOverlayPane = false;

static OGLRenderState gState;
static OGLRenderState gStateStack[STATE_STACK_SIZE];
int gStateStackIndex = 0;

static OGLAppliedState gApplied;
static OGLShaderProgram gShaders[kNumShaderVariants];

static GLuint gStreamVAO = 0;
static GLuint gStreamVBO = 0;
static GLuint gStreamEBO = 0;
static GLuint gQuadEBO = 0;
static GLuint gBoundVBO = 0;
static GLuint gBoundEBO = 0;
static uint32_t gGLContextGen = 0;
static size_t gStreamVBOCapacity = 0;
static size_t gStreamEBOCapacity = 0;
static size_t gStreamVBOOffset = 0;
static size_t gStreamEBOOffset = 0;
static Boolean gAttribEnabled[4] = {false, false, false, false};

static int gQuadIndexCapacity = 0;

static GLuint gBoundTexture = 0;
static OGLTexWrapCacheEntry gTexWrapCache[TEX_WRAP_CACHE_SIZE];

// Indexed by texture name: 1 when every texel of that texture is fully opaque
// (set by OGL_TextureMap_Load, the only place textures are created, and
// cleared by OGL_DeleteTextures). Unknown names read as not opaque.
static uint8_t *gTextureOpaque = NULL;
static size_t gTextureOpaqueCapacity = 0;

static float gSceneAmbient[3] = {0.3f, 0.3f, 0.3f};
static int gNumFillLights = 0;
static float gLightDirEye[MAX_FILL_LIGHTS][3];
static float gLightDiffuse[MAX_FILL_LIGHTS][3];

// One bit per shader variant: set when the value changes, cleared when that
// variant's program receives it.
static uint8_t gDirtyMatrices = kAllShaderVariants;
static uint8_t gDirtyNormalMatrix = kAllShaderVariants;
static uint8_t gDirtyLights = kAllShaderVariants;
static int gBoundShaderVariant = -1;

// Draws per shader variant since the start of the current frame (smoke runs
// log them with the frame dump, so the opaque variant can't silently go unused).
static uint32_t gShaderVariantDraws[kNumShaderVariants];

static void SetTextureOpaque(GLuint textureName, bool opaque) {
  if (textureName == 0)
    return;
  if ((size_t)textureName >= gTextureOpaqueCapacity) {
    if (!opaque)
      return; // unknown names already read as not opaque
    size_t newCapacity = gTextureOpaqueCapacity ? gTextureOpaqueCapacity : 256;
    while (newCapacity <= (size_t)textureName)
      newCapacity *= 2;
    uint8_t *grown = (uint8_t *)SDL_realloc(gTextureOpaque, newCapacity);
    if (!grown)
      return; // fall back to the alpha-test shader for this texture
    SDL_memset(grown + gTextureOpaqueCapacity, 0,
               newCapacity - gTextureOpaqueCapacity);
    gTextureOpaque = grown;
    gTextureOpaqueCapacity = newCapacity;
  }
  gTextureOpaque[textureName] = opaque ? 1 : 0;
}

static bool IsTextureOpaque(GLuint textureName) {
  return textureName != 0 && (size_t)textureName < gTextureOpaqueCapacity &&
         gTextureOpaque[textureName] != 0;
}

int gPolysThisFrame;
int gVRAMUsedThisFrame = 0;

Boolean gMyState_Lighting;
int gMyState_ProjectionType = kProjectionType3D;

int gLoadTextureFlags = 0;
static uint8_t gGammaRamp8[256];
static uint16_t gGammaRamp5[32];
static float gGammaRampF[256];

int gNumTexturesAllocated = 0;

/*********************/
/*    SHADERS        */
/*********************/

#if CMR_GLES3
#define CMR_SHADER_HEADER "#version 300 es\nprecision highp float;\n"
#else
#define CMR_SHADER_HEADER "#version 330 core\n"
#endif

static const char *const kVertexShaderSource =
    CMR_SHADER_HEADER
    "layout(location = 0) in vec3 aPosition;\n"
    "layout(location = 1) in vec3 aNormal;\n"
    "layout(location = 2) in vec2 aTexCoord;\n"
    "layout(location = 3) in vec4 aColor;\n"
    "uniform mat4 uModelView;\n"
    "uniform mat4 uProjection;\n"
    "uniform mat3 uNormalMatrix;\n"
    "uniform int uLighting;\n"
    "uniform int uNormalize;\n"
    "uniform int uHasNormal;\n"
    "uniform int uUseVertexColor;\n"
    "uniform vec4 uCurrentColor;\n"
    "uniform vec3 uSceneAmbient;\n"
    "uniform int uNumLights;\n"
    "uniform vec3 uLightDirEye[4];\n"
    "uniform vec3 uLightDiffuse[4];\n"
    "out vec4 vColor;\n"
    "out vec2 vTexCoord;\n"
    "void main() {\n"
    "  gl_Position = uProjection * (uModelView * vec4(aPosition, 1.0));\n"
    "  vTexCoord = aTexCoord;\n"
    "  vec4 baseColor = (uUseVertexColor != 0) ? aColor : uCurrentColor;\n"
    "  if (uLighting != 0) {\n"
    "    vec3 n = (uHasNormal != 0) ? aNormal : vec3(0.0, 0.0, 1.0);\n"
    "    vec3 nEye = uNormalMatrix * n;\n"
    "    if (uNormalize != 0) {\n"
    "      float lenSq = dot(nEye, nEye);\n"
    "      if (lenSq > 0.0) {\n"
    "        nEye *= inversesqrt(lenSq);\n"
    "      }\n"
    "    }\n"
    "    vec3 lightAccum = uSceneAmbient;\n"
    "    for (int i = 0; i < 4; ++i) {\n"
    "      if (i < uNumLights) {\n"
    "        float ndotl = max(dot(nEye, uLightDirEye[i]), 0.0);\n"
    "        lightAccum += uLightDiffuse[i] * ndotl;\n"
    "      }\n"
    "    }\n"
    "    vColor = vec4(clamp(baseColor.rgb * lightAccum, 0.0, 1.0),\n"
    "                  clamp(baseColor.a, 0.0, 1.0));\n"
    "  } else {\n"
    "    vColor = clamp(baseColor, 0.0, 1.0);\n"
    "  }\n"
    "}\n";

// Compiled twice, with CMR_ALPHA_TEST defined to 0 and to 1 (see the shader
// variant enum above).
static const char *const kFragmentShaderBody =
    "in vec4 vColor;\n"
    "in vec2 vTexCoord;\n"
    "uniform sampler2D uTexture;\n"
    "uniform int uTextured;\n"
    "#if CMR_ALPHA_TEST\n"
    "uniform int uAlphaMode;\n"
    "#endif\n"
    "out vec4 oFragColor;\n"
    "void main() {\n"
    "  vec4 color = vColor;\n"
    "  if (uTextured != 0) {\n"
    "    color *= texture(uTexture, vTexCoord);\n"
    "  }\n"
    "#if CMR_ALPHA_TEST\n"
    "  if (uAlphaMode == 1) {\n"
    "    if (color.a <= 0.0) {\n"
    "      discard;\n"
    "    }\n"
    "  } else if (uAlphaMode == 2) {\n"
    "    if (color.a < 0.998) {\n"
    "      discard;\n"
    "    }\n"
    "  }\n"
    "#endif\n"
    "  oFragColor = color;\n"
    "}\n";

static GLuint CompileShader(GLenum type, const char *const *sources,
                            GLsizei numSources, const char *label) {
  GLuint shader = glCreateShader(type);
  if (!shader)
    DoFatalAlert("OGL: glCreateShader failed for %s", label);

  glShaderSource(shader, numSources, (const GLchar *const *)sources, NULL);
  glCompileShader(shader);

  GLint compiled = GL_FALSE;
  glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
  if (!compiled) {
    char infoLog[1024];
    GLsizei len = 0;
    glGetShaderInfoLog(shader, (GLsizei)sizeof(infoLog) - 1, &len, infoLog);
    if (len < 0)
      len = 0;
    if (len >= (GLsizei)sizeof(infoLog))
      len = (GLsizei)sizeof(infoLog) - 1;
    infoLog[len] = '\0';
    SDL_LogError(SDL_LOG_CATEGORY_RENDER, "Shader compile error (%s): %s",
                 label, infoLog);
    glDeleteShader(shader);
    DoFatalAlert("OpenGL shader compile failed (%s): %s", label, infoLog);
  }
  return shader;
}

static void BindVBO(GLuint buf) {
  if (gBoundVBO != buf) {
    glBindBuffer(GL_ARRAY_BUFFER, buf);
    gBoundVBO = buf;
  }
}

static void BindEBO(GLuint buf) {
  if (gBoundEBO != buf) {
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buf);
    gBoundEBO = buf;
  }
}

static GLuint LinkShaderProgram(GLuint vs, GLuint fs, const char *label) {
  GLuint prog = glCreateProgram();
  if (!prog)
    DoFatalAlert("OGL: glCreateProgram failed");

  glAttachShader(prog, vs);
  glAttachShader(prog, fs);
  glLinkProgram(prog);

  GLint linked = GL_FALSE;
  glGetProgramiv(prog, GL_LINK_STATUS, &linked);
  if (!linked) {
    char infoLog[1024];
    GLsizei len = 0;
    glGetProgramInfoLog(prog, (GLsizei)sizeof(infoLog) - 1, &len, infoLog);
    if (len < 0)
      len = 0;
    if (len >= (GLsizei)sizeof(infoLog))
      len = (GLsizei)sizeof(infoLog) - 1;
    infoLog[len] = '\0';
    SDL_LogError(SDL_LOG_CATEGORY_RENDER, "Shader link error (%s): %s", label,
                 infoLog);
    glDeleteShader(vs);
    glDeleteShader(fs);
    glDeleteProgram(prog);
    DoFatalAlert("OpenGL shader link failed (%s): %s", label, infoLog);
  }

  return prog;
}

static void InitShaderProgram(OGLShaderProgram *sp, GLuint prog) {
  SDL_memset(sp, 0, sizeof(*sp));
  sp->program = prog;
  sp->uModelView = glGetUniformLocation(prog, "uModelView");
  sp->uProjection = glGetUniformLocation(prog, "uProjection");
  sp->uNormalMatrix = glGetUniformLocation(prog, "uNormalMatrix");
  sp->uLighting = glGetUniformLocation(prog, "uLighting");
  sp->uNormalize = glGetUniformLocation(prog, "uNormalize");
  sp->uHasNormal = glGetUniformLocation(prog, "uHasNormal");
  sp->uUseVertexColor = glGetUniformLocation(prog, "uUseVertexColor");
  sp->uCurrentColor = glGetUniformLocation(prog, "uCurrentColor");
  sp->uSceneAmbient = glGetUniformLocation(prog, "uSceneAmbient");
  sp->uNumLights = glGetUniformLocation(prog, "uNumLights");
  sp->uLightDirEye = glGetUniformLocation(prog, "uLightDirEye");
  sp->uLightDiffuse = glGetUniformLocation(prog, "uLightDiffuse");
  sp->uTexture = glGetUniformLocation(prog, "uTexture");
  sp->uTextured = glGetUniformLocation(prog, "uTextured");
  sp->uAlphaMode = glGetUniformLocation(prog, "uAlphaMode");

  glUseProgram(prog);
  if (sp->uTexture >= 0)
    glUniform1i(sp->uTexture, 0);
}

static void OGL_InitRendererResources(void) {
  SDL_memset(gShaders, 0, sizeof(gShaders));
  SDL_memset(&gApplied, 0, sizeof(gApplied));
  SDL_memset(gTexWrapCache, 0, sizeof(gTexWrapCache));
  gBoundTexture = 0;
  gBoundShaderVariant = -1;
  gDirtyMatrices = kAllShaderVariants;
  gDirtyNormalMatrix = kAllShaderVariants;
  gDirtyLights = kAllShaderVariants;

  const char *const vsSources[1] = {kVertexShaderSource};
  GLuint vs = CompileShader(GL_VERTEX_SHADER, vsSources, 1, "vertex");

  static const char *const kVariantDefines[kNumShaderVariants] = {
      [kShaderVariant_Opaque] = "#define CMR_ALPHA_TEST 0\n",
      [kShaderVariant_AlphaTest] = "#define CMR_ALPHA_TEST 1\n",
  };
  static const char *const kVariantLabels[kNumShaderVariants] = {
      [kShaderVariant_Opaque] = "fragment (opaque)",
      [kShaderVariant_AlphaTest] = "fragment (alpha test)",
  };

  for (int v = 0; v < kNumShaderVariants; v++) {
    const char *const fsSources[3] = {CMR_SHADER_HEADER, kVariantDefines[v],
                                      kFragmentShaderBody};
    GLuint fs = CompileShader(GL_FRAGMENT_SHADER, fsSources, 3,
                              kVariantLabels[v]);
    GLuint prog = LinkShaderProgram(vs, fs, kVariantLabels[v]);
    glDeleteShader(fs);
    InitShaderProgram(&gShaders[v], prog);
  }
  glDeleteShader(vs);

  GAME_ASSERT(gShaders[kShaderVariant_Opaque].uAlphaMode < 0);
  GAME_ASSERT(gShaders[kShaderVariant_AlphaTest].uAlphaMode >= 0);

  glUseProgram(gShaders[kShaderVariant_Opaque].program);
  gBoundShaderVariant = kShaderVariant_Opaque;

  glGenVertexArrays(1, &gStreamVAO);
  glGenBuffers(1, &gStreamVBO);
  glGenBuffers(1, &gStreamEBO);
  glBindVertexArray(gStreamVAO);

  gGLContextGen++;
  if (gGLContextGen == 0)
    gGLContextGen = 1;

  gStreamVBOCapacity = INITIAL_STREAM_VBO_BYTES;
  gStreamEBOCapacity = INITIAL_STREAM_EBO_BYTES;
  gStreamVBOOffset = 0;
  gStreamEBOOffset = 0;
  gBoundVBO = 0;
  gBoundEBO = 0;
  gQuadEBO = 0;
  gQuadIndexCapacity = 0;

  BindVBO(gStreamVBO);
  glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)gStreamVBOCapacity, NULL,
               GL_STREAM_DRAW);

  BindEBO(gStreamEBO);
  glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)gStreamEBOCapacity, NULL,
               GL_STREAM_DRAW);

  for (int i = 0; i < 4; i++)
    gAttribEnabled[i] = false;

  glVertexAttrib3f(kAttribLocation_Normal, 0.0f, 0.0f, 1.0f);
  glVertexAttrib2f(kAttribLocation_TexCoord, 0.0f, 0.0f);
  glVertexAttrib4f(kAttribLocation_Color, 1.0f, 1.0f, 1.0f, 1.0f);

  glActiveTexture(GL_TEXTURE0);
}

static void OGL_DisposeRendererResources(void) {
  gGLContextGen++;
  if (gQuadEBO) {
    glDeleteBuffers(1, &gQuadEBO);
    gQuadEBO = 0;
  }
  gQuadIndexCapacity = 0;
  if (gStreamEBO) {
    glDeleteBuffers(1, &gStreamEBO);
    gStreamEBO = 0;
  }
  if (gStreamVBO) {
    glDeleteBuffers(1, &gStreamVBO);
    gStreamVBO = 0;
  }
  if (gStreamVAO) {
    glDeleteVertexArrays(1, &gStreamVAO);
    gStreamVAO = 0;
  }
  glUseProgram(0);
  for (int v = 0; v < kNumShaderVariants; v++) {
    if (gShaders[v].program) {
      glDeleteProgram(gShaders[v].program);
      gShaders[v].program = 0;
    }
    gShaders[v].uniformsValid = false;
  }
  gBoundVBO = 0;
  gBoundEBO = 0;
  gStreamVBOCapacity = 0;
  gStreamEBOCapacity = 0;
  gStreamVBOOffset = 0;
  gStreamEBOOffset = 0;
  gBoundShaderVariant = -1;
  gBoundTexture = 0;
  SDL_memset(&gApplied, 0, sizeof(gApplied));
  SDL_memset(gTexWrapCache, 0, sizeof(gTexWrapCache));
}

static void SetAttribEnabled(int loc, Boolean enabled) {
  if (gAttribEnabled[loc] != enabled) {
    if (enabled)
      glEnableVertexAttribArray((GLuint)loc);
    else
      glDisableVertexAttribArray((GLuint)loc);
    gAttribEnabled[loc] = enabled;
  }
}

static size_t StreamUpload(GLenum target, GLuint buffer, size_t *offset,
                           size_t *capacity, const void *data, size_t bytes) {
  if (target == GL_ARRAY_BUFFER)
    BindVBO(buffer);
  else if (target == GL_ELEMENT_ARRAY_BUFFER)
    BindEBO(buffer);

  size_t aligned = (*offset + 15u) & ~((size_t)15u);
  if (aligned + bytes > *capacity) {
    if (bytes > *capacity) {
      size_t newCap = *capacity ? *capacity : 65536u;
      while (newCap < bytes)
        newCap *= 2u;
      *capacity = newCap;
    }
    glBufferData(target, (GLsizeiptr)*capacity, NULL, GL_STREAM_DRAW);
    aligned = 0;
  }
  glBufferSubData(target, (GLintptr)aligned, (GLsizeiptr)bytes, data);
  *offset = aligned + bytes;
  return aligned;
}

static void OGL_FlushDrawState(Boolean hasNormal, Boolean useVertexColor) {
  const int alphaMode = gState.alphaTest ? (int)gState.alphaMode : 0;
  // The alpha test stays enabled for nearly every draw, so choose the variant
  // by whether it could discard anything: opaque terrain, opaque materials and
  // untextured opaque colours take the discard-free shader.
  const bool cannotDiscard = OGL_AlphaTestCannotDiscard(
      alphaMode, useVertexColor, gState.color[3], gState.texturing,
      IsTextureOpaque(gBoundTexture));
  const int variant =
      cannotDiscard ? kShaderVariant_Opaque : kShaderVariant_AlphaTest;
  gShaderVariantDraws[variant]++;
  OGLShaderProgram *sp = &gShaders[variant];
  const uint8_t variantBit = (uint8_t)(1u << variant);

  if (gBoundShaderVariant != variant) {
    glUseProgram(sp->program);
    gBoundShaderVariant = variant;
  }

  if (!gApplied.valid || gApplied.cullFace != gState.cullFace) {
    if (gState.cullFace)
      glEnable(GL_CULL_FACE);
    else
      glDisable(GL_CULL_FACE);
    gApplied.cullFace = gState.cullFace;
  }

  if (!gApplied.valid || gApplied.depthTest != gState.depthTest) {
    if (gState.depthTest)
      glEnable(GL_DEPTH_TEST);
    else
      glDisable(GL_DEPTH_TEST);
    gApplied.depthTest = gState.depthTest;
  }

  if (!gApplied.valid || gApplied.depthMask != gState.depthMask) {
    glDepthMask(gState.depthMask ? GL_TRUE : GL_FALSE);
    gApplied.depthMask = gState.depthMask;
  }

  if (!gApplied.valid || gApplied.blend != gState.blend) {
    if (gState.blend)
      glEnable(GL_BLEND);
    else
      glDisable(GL_BLEND);
    gApplied.blend = gState.blend;
  }

  if (!gApplied.valid || gApplied.blendSrc != gState.blendSrc ||
      gApplied.blendDst != gState.blendDst) {
    glBlendFunc(gState.blendSrc, gState.blendDst);
    gApplied.blendSrc = gState.blendSrc;
    gApplied.blendDst = gState.blendDst;
  }

  if (gDirtyMatrices & variantBit) {
    glUniformMatrix4fv(sp->uModelView, 1, GL_FALSE, gState.modelView.value);
    glUniformMatrix4fv(sp->uProjection, 1, GL_FALSE, gState.projection.value);
    gDirtyMatrices &= (uint8_t)~variantBit;
    gDirtyNormalMatrix |= variantBit;
  }

  if (gState.lighting && (gDirtyNormalMatrix & variantBit)) {
    float normalMat[9];
    OGL_ComputeNormalMatrix(&gState.modelView, normalMat);
    glUniformMatrix3fv(sp->uNormalMatrix, 1, GL_FALSE, normalMat);
    gDirtyNormalMatrix &= (uint8_t)~variantBit;
  }

  if (gDirtyLights & variantBit) {
    glUniform3fv(sp->uSceneAmbient, 1, gSceneAmbient);
    glUniform1i(sp->uNumLights, gNumFillLights);
    if (gNumFillLights > 0) {
      glUniform3fv(sp->uLightDirEye, gNumFillLights, &gLightDirEye[0][0]);
      glUniform3fv(sp->uLightDiffuse, gNumFillLights, &gLightDiffuse[0][0]);
    }
    gDirtyLights &= (uint8_t)~variantBit;
  }

  int lighting = gState.lighting ? 1 : 0;
  int normalize = gState.normalize ? 1 : 0;
  int hasNormalInt = hasNormal ? 1 : 0;
  int useVertColorInt = useVertexColor ? 1 : 0;
  int textured = gState.texturing ? 1 : 0;

  if (!sp->uniformsValid || sp->lighting != lighting) {
    glUniform1i(sp->uLighting, lighting);
    sp->lighting = lighting;
  }
  if (!sp->uniformsValid || sp->normalize != normalize) {
    glUniform1i(sp->uNormalize, normalize);
    sp->normalize = normalize;
  }
  if (!sp->uniformsValid || sp->hasNormal != hasNormalInt) {
    glUniform1i(sp->uHasNormal, hasNormalInt);
    sp->hasNormal = hasNormalInt;
  }
  if (!sp->uniformsValid || sp->useVertexColor != useVertColorInt) {
    glUniform1i(sp->uUseVertexColor, useVertColorInt);
    sp->useVertexColor = useVertColorInt;
  }
  if (!sp->uniformsValid || sp->textured != textured) {
    glUniform1i(sp->uTextured, textured);
    sp->textured = textured;
  }
  if (sp->uAlphaMode >= 0 &&
      (!sp->uniformsValid || sp->alphaMode != alphaMode)) {
    glUniform1i(sp->uAlphaMode, alphaMode);
    sp->alphaMode = alphaMode;
  }

  if (!useVertexColor &&
      (!sp->uniformsValid || sp->currentColor[0] != gState.color[0] ||
       sp->currentColor[1] != gState.color[1] ||
       sp->currentColor[2] != gState.color[2] ||
       sp->currentColor[3] != gState.color[3])) {
    glUniform4fv(sp->uCurrentColor, 1, gState.color);
    sp->currentColor[0] = gState.color[0];
    sp->currentColor[1] = gState.color[1];
    sp->currentColor[2] = gState.color[2];
    sp->currentColor[3] = gState.color[3];
  }

  sp->uniformsValid = true;
  gApplied.valid = true;
}

/******************** OGL BOOT *****************/
//
// Initialize my OpenGL stuff.
//

void OGL_Boot(void) {
  OGL_CreateDrawContext();
  OGL_CheckError();

  OGL_InitDrawContext();
  OGL_CheckError();

  /* INITIALIZE GAMMA RAMP */

  OGL_InitGammaTables(gGammaRamp8, gGammaRamp5, gGammaRampF, GAMMA_CORRECTION);

  /***************************/
  /* GET OPENGL CAPABILITIES */
  /***************************/

  /* SEE IF SUPPORT 1024x1024 TEXTURES */

  GLint maxTexSize = 0;
  glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maxTexSize);
  if (maxTexSize < 1024)
    DoFatalAlert("Your video card cannot do 1024x1024 textures, so it is below "
                 "the game's minimum system requirements.");
}

/******************** OGL GET MONITOR REFRESH RATE *****************/
//
// Returns the refresh rate in Hz (e.g., 60, 120, 144).
// Defaults to 60 if it fails to detect.
// Note: Netplay lobby call sites (SetupNetworkHosting / PlayerBroadcastVehicleType)
// sample this while in menus, before pinning target FPS for a race; on iOS ANGLE
// the swap-rate window reflects the OS-granted cadence and menu presentation rate.
//

int OGL_GetMonitorRefreshRate(void) {
  int labHz = NetLab_DisplayHz(); // tools/netlab's emulated display, if any
  if (labHz > 0)
    return labHz;

#if defined(CMR_IOS_ANGLE)
  return OGL_Context_ANGLE_GetRefreshRate();
#else
  if (!gSDLWindow)
    return 60;

  SDL_DisplayID displayID = SDL_GetDisplayForWindow(gSDLWindow);
  if (displayID == 0)
    return 60;

  const SDL_DisplayMode *mode = SDL_GetDesktopDisplayMode(displayID);
  if (!mode)
    return 60;

  if (mode->refresh_rate <= 0.0f)
    return 60;

  return (int)roundf(mode->refresh_rate);
#endif
}

void OGL_SetTargetFrameRate(int hz) {
#if defined(CMR_IOS_ANGLE)
  OGL_Context_ANGLE_SetTargetFrameRate(hz);
#else
  (void)hz;
#endif
}

/******************** OGL APP LIFECYCLE *****************/

void OGL_OnAppWillEnterBackground(void) {
#if defined(CMR_IOS_ANGLE)
  OGL_Context_ANGLE_WillEnterBackground();
#endif
}

void OGL_OnAppDidEnterForeground(void) {
#if defined(CMR_IOS_ANGLE)
  OGL_Context_ANGLE_DidEnterForeground();
#endif
}

/******************** OGL SHUTDOWN *****************/

void OGL_Shutdown(void) { OGL_DisposeDrawContext(); }

/*********************** OGL: NEW VIEW DEF **********************/
//
// fills a view def structure with default values.
//

void OGL_NewViewDef(OGLSetupInputType *viewDef) {
  const OGLColorRGBA clearColor = {0, 0, 0, 1};
  const OGLPoint3D cameraFrom = {0, 0, 0.0};
  const OGLPoint3D cameraTo = {0, 0, -1};
  const OGLVector3D cameraUp = {0.0, 1.0, 0.0};
  const OGLColorRGBA ambientColor = {.3f, .3f, .3f, 1};
  const OGLColorRGBA fillColor = {1.0f, 1.0f, 1.0f, 1};
  static OGLVector3D fillDirection1 = {1, 0, -1};
  static OGLVector3D fillDirection2 = {-1, -.3f, -.3f};

  OGLVector3D_Normalize(&fillDirection1, &fillDirection1);
  OGLVector3D_Normalize(&fillDirection2, &fillDirection2);

  SDL_memset(viewDef, 0, sizeof(*viewDef));

  viewDef->view.clearColor = clearColor;
  viewDef->view.clip.left = 0;
  viewDef->view.clip.right = 0;
  viewDef->view.clip.top = 0;
  viewDef->view.clip.bottom = 0;
  viewDef->view.numPanes = 1; // assume only 1 pane
  viewDef->view.clearBackBuffer = true;
  viewDef->view.pillarboxRatio = PILLARBOX_RATIO_4_3;
  viewDef->view.fontName = "wallfont";

  for (int i = 0; i < MAX_VIEWPORTS; i++) {
    viewDef->camera.from[i] = cameraFrom;
    viewDef->camera.to[i] = cameraTo;
    viewDef->camera.up[i] = cameraUp;
  }
  viewDef->camera.hither = 10;
  viewDef->camera.yon = 4000;
  viewDef->camera.fov = 1.1f;

  viewDef->styles.usePhong = false;

  viewDef->styles.useFog = false;
  viewDef->styles.fogStart = viewDef->camera.yon * .5f;
  viewDef->styles.fogEnd = viewDef->camera.yon;
  viewDef->styles.fogDensity = 1.0f;
  viewDef->styles.fogMode = GL_LINEAR;

  viewDef->lights.ambientColor = ambientColor;
  viewDef->lights.numFillLights = 1;
  viewDef->lights.fillDirection[0] = fillDirection1;
  viewDef->lights.fillDirection[1] = fillDirection2;
  viewDef->lights.fillColor[0] = fillColor;
  viewDef->lights.fillColor[1] = fillColor;
}

/************** SETUP OGL WINDOW *******************/

void OGL_SetupGameView(OGLSetupInputType *setupDefPtr) {
  GAME_ASSERT_MESSAGE(gGameView == NULL, "gGameView overwritten");

  /* ALLOC MEMORY FOR OUTPUT DATA */

  gGameView = (OGLSetupOutputType *)AllocPtrClear(sizeof(OGLSetupOutputType));
  GAME_ASSERT(gGameView);

  /* SET SOME PANE INFO */

  gCurrentSplitScreenPane = 0;
  gNumSplitScreenPanes = setupDefPtr->view.numPanes;
  switch (setupDefPtr->view.numPanes) {
  case 1:
    gActiveSplitScreenMode = SPLITSCREEN_MODE_NONE;
    break;

  case 2:
    gActiveSplitScreenMode = gGamePrefs.splitScreenMode2P;
    break;

  case 3:
    gActiveSplitScreenMode = gGamePrefs.splitScreenMode3P;
    break;

  case 4:
    gActiveSplitScreenMode = SPLITSCREEN_MODE_4P_GRID;
    break;

  case 5: // For debugging
  case 6: // For debugging
    gActiveSplitScreenMode = SPLITSCREEN_MODE_6P_GRID;
    break;

  default:
    DoFatalAlert("OGL_SetupGameView: # panes not implemented");
  }

  /* UPDATE WINDOW SIZE */

  SDL_GetWindowSizeInPixels(gSDLWindow, &gGameWindowWidth, &gGameWindowHeight);

  /* SETUP */

  OGL_InitDrawContext();
  OGL_CheckError();

  OGLColorRGBA clearColor = setupDefPtr->view.clearColor;
  OGL_FixColorGamma(&clearColor);

  glClearColor(clearColor.r, clearColor.g, clearColor.b, 1.0f);
  OGL_CheckError();

  OGL_SetStyles(setupDefPtr);
  OGL_CheckError();

  OGL_CreateLights(&setupDefPtr->lights);
  OGL_CheckError();

#if defined(CMR_IOS_ANGLE)
  OGL_Context_ANGLE_SetSwapInterval(1);
#else
  SDL_GL_SetSwapInterval(1);
#endif

  /* PASS BACK INFO */

  gGameView->clip = setupDefPtr->view.clip;
  gGameView->hither = setupDefPtr->camera.hither; // remember hither/yon
  gGameView->yon = setupDefPtr->camera.yon;
  gGameView->useFog = setupDefPtr->styles.useFog;
  gGameView->clearBackBuffer = setupDefPtr->view.clearBackBuffer;
  gGameView->pillarboxRatio = setupDefPtr->view.pillarboxRatio;
  gGameView->fadePillarbox = false;
  gGameView->fadeInDuration = .25f;
  gGameView->fadeOutDuration = .15f;

  gGameView->lightList = setupDefPtr->lights; // copy lights

  for (int i = 0; i < MAX_VIEWPORTS; i++) {
    gGameView->fov[i] =
        setupDefPtr->camera.fov; // each camera will have its own fov so we can
                                 // change it for special effects
    OGL_UpdateCameraFromTo(&setupDefPtr->camera.from[i],
                           &setupDefPtr->camera.to[i], i);

    // Prime pane dimensions. That's updated on each frame, but computing it now
    // lets us create 2D objects in fixed-AR screens before the 1st frame is
    // shown.
    OGL_UpdatePaneDimensions(i);
  }

  /* LOAD FONT */

  LoadSpriteGroup(SPRITE_GROUP_FONT, setupDefPtr->view.fontName,
                  kAtlasLoadFont);
  InitDebugText();

  /* PRIME PILLARBOX */

  InitPillarbox();
}

/***************** OGL_DisposeGameView ***********************/

void OGL_DisposeGameView(void) {
  GAME_ASSERT(gGameView); // see if this setup exists

  /* FREE MEMORY & NIL POINTER */

  SafeDisposePtr((Ptr)gGameView);
  gGameView = nil;
}

/**************** OGL: CREATE DRAW CONTEXT *********************/

#if !defined(CMR_IOS_ANGLE)
static void ReportMissingGLContext(const char *origErr) {
#if !CMR_GLES3 && !defined(__APPLE__)
  char probeInfo[256] = {0};
  // Probe a default/lower-version context on a hidden window so older Windows
  // or Linux GPUs (e.g. GL 3.1 Intel HD 2000/3000) report their detected GPU
  // and OpenGL version alongside the OpenGL 3.3 requirement.
  SDL_GL_ResetAttributes();
  SDL_Window *probeWin = SDL_CreateWindow(
      "GL Probe", 64, 64, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
  if (probeWin) {
    SDL_GLContext probeCtx = SDL_GL_CreateContext(probeWin);
    if (probeCtx) {
      if (SDL_GL_MakeCurrent(probeWin, probeCtx)) {
        const char *ver = (const char *)glGetString(GL_VERSION);
        const char *ren = (const char *)glGetString(GL_RENDERER);
        if (ver || ren) {
          SDL_snprintf(probeInfo, sizeof(probeInfo),
                       "\n\nDetected GPU: %s\nDetected OpenGL: %s",
                       ren ? ren : "unknown", ver ? ver : "unknown");
        }
        SDL_GL_MakeCurrent(probeWin, NULL);
      }
      SDL_GL_DestroyContext(probeCtx);
    }
    SDL_DestroyWindow(probeWin);
  }
#endif
  char msg[640];
#if CMR_GLES3
  SDL_snprintf(msg, sizeof(msg),
               "Cro-Mag Rally requires OpenGL ES 3.0.\n\nDetails: %s",
               origErr && origErr[0] ? origErr : "unknown error");
#elif defined(__APPLE__)
  SDL_snprintf(msg, sizeof(msg),
               "Cro-Mag Rally requires OpenGL 4.1 on macOS.\n\nDetails: %s",
               origErr && origErr[0] ? origErr : "unknown error");
#else
  SDL_snprintf(msg, sizeof(msg),
               "Cro-Mag Rally requires OpenGL 3.3.%s\n\nDetails: %s",
               probeInfo, origErr && origErr[0] ? origErr : "unknown error");
#endif
  DoFatalAlert("%s", msg);
}
#endif

static void OGL_CreateDrawContext(void) {
  GAME_ASSERT_MESSAGE(gSDLWindow, "Window must be created before the DC!");

#if defined(CMR_IOS_ANGLE)
  if (!OGL_Context_ANGLE_Create(gSDLWindow, &gCurrentAntialiasingLevel))
    DoFatalAlert("Failed to initialize ANGLE (Metal) OpenGL ES 3.0 context.");
  gGamePrefs.antialiasingLevel = gCurrentAntialiasingLevel;
#else
  gAGLContext = SDL_GL_CreateContext(gSDLWindow);

  if (!gAGLContext) {
    char origErr[256];
    SDL_strlcpy(origErr, SDL_GetError(), sizeof(origErr));
    ReportMissingGLContext(origErr);
  }

  bool didMakeCurrent = SDL_GL_MakeCurrent(gSDLWindow, gAGLContext);
  GAME_ASSERT_MESSAGE(didMakeCurrent, SDL_GetError());
#endif

  if (!OGL_LoadFunctions())
    DoFatalAlert("Failed to load required OpenGL 3.3 / ES 3.0 functions.");

  const char *glVer = (const char *)glGetString(GL_VERSION);
  const char *glRen = (const char *)glGetString(GL_RENDERER);
  SDL_Log("OGL: Context ready: %s [%s]", glVer ? glVer : "unknown",
          glRen ? glRen : "unknown");

  OGL_InitRendererResources();

  GAME_ASSERT(glGetError() == GL_NO_ERROR);
}

/**************** OGL: DISPOSE DRAW CONTEXT *********************/

static void OGL_DisposeDrawContext(void) {
#if defined(CMR_IOS_ANGLE)
  if (OGL_Context_ANGLE_MakeCurrent()) {
    OGL_DisposeRendererResources();
  }
  OGL_Context_ANGLE_Destroy();
#else
  if (!gAGLContext)
    return;

  if (gSDLWindow && SDL_GL_MakeCurrent(gSDLWindow, gAGLContext)) {
    OGL_DisposeRendererResources();
  }

  SDL_GL_MakeCurrent(gSDLWindow, NULL); // make context not current
  SDL_GL_DestroyContext(gAGLContext);   // nuke context

  gAGLContext = nil;
#endif
}

/**************** OGL: INIT DRAW CONTEXT *********************/
//
// Call this at the beginning of each scene.
//

static void OGL_InitDrawContext(void) {
  GAME_ASSERT(gStateStackIndex == 0);

  OGLMatrix4x4_SetIdentity(&gState.modelView);
  OGLMatrix4x4_SetIdentity(&gState.projection);
  gState.color[0] = 1.0f;
  gState.color[1] = 1.0f;
  gState.color[2] = 1.0f;
  gState.color[3] = 1.0f;
  gState.blendSrc = GL_SRC_ALPHA;
  gState.blendDst = GL_ONE_MINUS_SRC_ALPHA;
  gState.alphaMode = kOGLAlphaTest_NotEqualZero;
  gState.projectionType = kProjectionType3D;
  gState.lighting = false;
  gState.cullFace = true;
  gState.depthTest = true;
  gState.depthMask = true;
  gState.normalize = true;
  gState.texturing = false;
  gState.blend = false;
  gState.alphaTest = true;

  gMyState_Lighting = false;
  gMyState_ProjectionType = kProjectionType3D;

  gDirtyMatrices = kAllShaderVariants;
  gDirtyNormalMatrix = kAllShaderVariants;
  gApplied.valid = false;
  for (int v = 0; v < kNumShaderVariants; v++)
    gShaders[v].uniformsValid = false;

  glEnable(GL_DEPTH_TEST); // use z-buffer
  glDepthMask(GL_TRUE);

  glClearColor(0.0f, 0.25f, 0.5f, 1.0f);
}

/**************** OGL: SET STYLES ****************/

static void OGL_SetStyles(OGLSetupInputType *setupDefPtr) {
  GAME_ASSERT_MESSAGE(
      !setupDefPtr->styles.useFog,
      "Fog is not implemented in the OpenGL ES 3.0 / Core GL renderer.");

  OGL_SetCullFace(true);
  glCullFace(GL_BACK);
  glFrontFace(GL_CCW); // CCW is front face

  OGL_SetBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
  OGL_SetBlend(false);

  // Unified alpha test across desktop and mobile: draw any pixel whose Alpha != 0.
  OGL_SetAlphaTest(true);
  OGL_SetAlphaTestMode(kOGLAlphaTest_NotEqualZero);

  OGL_CheckError();
}

/********************* OGL: CREATE LIGHTS ************************/

static void OGL_CreateLights(OGLLightDefType *lightDefPtr) {
  OGL_EnableLighting();

  gSceneAmbient[0] = lightDefPtr->ambientColor.r;
  gSceneAmbient[1] = lightDefPtr->ambientColor.g;
  gSceneAmbient[2] = lightDefPtr->ambientColor.b;

  GAME_ASSERT(lightDefPtr->numFillLights <= MAX_FILL_LIGHTS);
  gNumFillLights = lightDefPtr->numFillLights;

  for (int i = 0; i < lightDefPtr->numFillLights; i++) {
    OGLVector3D_Normalize(&lightDefPtr->fillDirection[i],
                          &lightDefPtr->fillDirection[i]);
    OGLVector3D towardLight = {
        -lightDefPtr->fillDirection[i].x,
        -lightDefPtr->fillDirection[i].y,
        -lightDefPtr->fillDirection[i].z,
    };
    OGL_TransformDirectionEye(&gState.modelView, &towardLight, gLightDirEye[i]);

    gLightDiffuse[i][0] = lightDefPtr->fillColor[i].r;
    gLightDiffuse[i][1] = lightDefPtr->fillColor[i].g;
    gLightDiffuse[i][2] = lightDefPtr->fillColor[i].b;
  }

  for (int i = lightDefPtr->numFillLights; i < MAX_FILL_LIGHTS; i++) {
    gLightDirEye[i][0] = 0.0f;
    gLightDirEye[i][1] = 0.0f;
    gLightDirEye[i][2] = 1.0f;
    gLightDiffuse[i][0] = 0.0f;
    gLightDiffuse[i][1] = 0.0f;
    gLightDiffuse[i][2] = 0.0f;
  }

  gDirtyLights = kAllShaderVariants;
}

static void MaybeDumpSmokeFrame(void) {
  if (!gCommandLine.smokeTestFrames)
    return;
  const char *dumpPath = SDL_getenv("CMR_SMOKE_FRAME_DUMP");
  if (!dumpPath || !dumpPath[0])
    return;

  static int sDrawCount = 0;
  sDrawCount++;
  const char *targetStr = SDL_getenv("CMR_SMOKE_FRAME_DUMP_INDEX");
  int targetIndex =
      (targetStr && targetStr[0]) ? SDL_atoi(targetStr)
                                  : gCommandLine.smokeTestFrames;
  if (sDrawCount != targetIndex)
    return;

  int w = gGameWindowWidth;
  int h = gGameWindowHeight;
  if (w <= 0 || h <= 0)
    return;

  // Zero-filled: glReadPixels leaves pixels outside the drawable undefined, and
  // the drawable can be smaller than the window. Under SDL's offscreen driver
  // the window goes fullscreen at the 1024x768 display mode while the EGL
  // pbuffer stays 640x480, and Mesa 26 then leaves those bytes untouched, so an
  // uninitialized buffer made the dump differ from run to run.
  uint8_t *rgba = (uint8_t *)SDL_calloc((size_t)w * (size_t)h, 4);
  if (!rgba) {
    SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                 "SMOKE_FRAME_DUMP: failed to allocate %dx%d framebuffer", w,
                 h);
    return;
  }
  glPixelStorei(GL_PACK_ALIGNMENT, 1);
  glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, rgba);

  size_t rowBytes = (size_t)w * 3;
  uint8_t *row = (uint8_t *)SDL_malloc(rowBytes);
  if (!row) {
    SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                 "SMOKE_FRAME_DUMP: failed to allocate row buffer (%zu bytes)",
                 rowBytes);
    SDL_free(rgba);
    return;
  }

  SDL_IOStream *io = SDL_IOFromFile(dumpPath, "wb");
  if (!io) {
    SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                 "SMOKE_FRAME_DUMP: failed to open %s: %s", dumpPath,
                 SDL_GetError());
    SDL_free(row);
    SDL_free(rgba);
    return;
  }

  bool ok = true;
  char errBuf[256] = {0};
  char header[64];
  int headerLen = SDL_snprintf(header, sizeof(header), "P6\n%d %d\n255\n", w, h);
  if (headerLen <= 0 || (size_t)headerLen >= sizeof(header)) {
    SDL_strlcpy(errBuf, "failed to format PPM header", sizeof(errBuf));
    ok = false;
  } else if (SDL_WriteIO(io, header, (size_t)headerLen) != (size_t)headerLen) {
    SDL_strlcpy(errBuf, SDL_GetError(), sizeof(errBuf));
    ok = false;
  }

  for (int y = h - 1; ok && y >= 0; y--) {
    const uint8_t *src = rgba + (size_t)y * (size_t)w * 4;
    for (int x = 0; x < w; x++) {
      row[x * 3 + 0] = src[x * 4 + 0];
      row[x * 3 + 1] = src[x * 4 + 1];
      row[x * 3 + 2] = src[x * 4 + 2];
    }
    if (SDL_WriteIO(io, row, rowBytes) != rowBytes) {
      SDL_strlcpy(errBuf, SDL_GetError(), sizeof(errBuf));
      ok = false;
    }
  }

  if (!SDL_CloseIO(io)) {
    if (ok) {
      SDL_strlcpy(errBuf, SDL_GetError(), sizeof(errBuf));
    }
    ok = false;
  }

  SDL_free(row);
  SDL_free(rgba);

  if (ok) {
    SDL_Log("SMOKE_FRAME_DUMP: wrote %dx%d to %s (draw #%d)", w, h, dumpPath,
            sDrawCount);
    SDL_Log("SMOKE_SHADER_VARIANTS: opaque=%u alphatest=%u",
            (unsigned)gShaderVariantDraws[kShaderVariant_Opaque],
            (unsigned)gShaderVariantDraws[kShaderVariant_AlphaTest]);
  } else {
    SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                 "SMOKE_FRAME_DUMP: failed to write %dx%d to %s: %s", w, h,
                 dumpPath, errBuf[0] ? errBuf : "unknown I/O error");
    SDL_RemovePath(dumpPath);
  }
}

/******************* OGL DRAW SCENE *********************/

void OGL_DrawScene(void (*drawRoutine)(void)) {
  GAME_ASSERT(gGameView); // make sure it's legit

#if defined(CMR_IOS_ANGLE)
  if (OGL_Context_ANGLE_IsBackgrounded()) {
    // Keep DrawTerrain's CPU-only supertile release pass running while GPU
    // rendering is gated off so background frames cannot exhaust the pool.
    if (drawRoutine == DrawTerrain) {
      ReleaseUnusedSuperTiles();
    }
    SDL_Delay(16);
    return;
  }

  bool didMakeCurrent = OGL_Context_ANGLE_MakeCurrent();
  GAME_ASSERT_MESSAGE(didMakeCurrent, "Failed to make ANGLE EGL context current");
#else
  bool didMakeCurrent =
      SDL_GL_MakeCurrent(gSDLWindow, gAGLContext); // make context active
  GAME_ASSERT_MESSAGE(didMakeCurrent, SDL_GetError());
#endif

  /* UPDATE WINDOW SIZE ONCE PER FRAME */

  SDL_GetWindowSizeInPixels(gSDLWindow, &gGameWindowWidth, &gGameWindowHeight);

  SDL_memset(gShaderVariantDraws, 0, sizeof(gShaderVariantDraws));

  /* PREPARE STREAMING BUFFERS FOR NEW FRAME */

  glBindVertexArray(gStreamVAO);
  gBoundVBO = 0;
  gBoundEBO = 0;
  BindVBO(gStreamVBO);
  glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)gStreamVBOCapacity, NULL,
               GL_STREAM_DRAW);
  BindEBO(gStreamEBO);
  glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)gStreamEBOCapacity, NULL,
               GL_STREAM_DRAW);
  gStreamVBOOffset = 0;
  gStreamEBOOffset = 0;

  /* INIT SOME STUFF */

  if (gDebugMode) {
    int depth = 32;
    gVRAMUsedThisFrame =
        gGameWindowWidth * gGameWindowHeight * (depth / 8); // backbuffer size
    gVRAMUsedThisFrame +=
        gGameWindowWidth * gGameWindowHeight * 2; // z-buffer size
    gVRAMUsedThisFrame +=
        gGameWindowWidth * gGameWindowHeight * (depth / 8); // display size
  }

  gPolysThisFrame = 0; // init poly counter
  gMostRecentMaterial = nil;
  gGlobalMaterialFlags = 0;
  OGL_SetColor(1.0f, 1.0f, 1.0f, 1.0f);

  /*****************/
  /* CLEAR BUFFERS */
  /*****************/

  if (!gState.depthMask || !gApplied.valid || !gApplied.depthMask) {
    glDepthMask(GL_TRUE);
    gApplied.depthMask = true;
    gState.depthMask = true;
  }

  if (gGameView->clearBackBuffer || (gDebugMode == 3)) {
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
  } else {
    glClear(GL_DEPTH_BUFFER_BIT);
  }

  /**************************************/
  /* DRAW EACH SPLIT-SCREEN PANE IF ANY */
  /**************************************/

  int numPasses = gNumSplitScreenPanes + 1;
  gDrawingOverlayPane = false;

  for (gCurrentSplitScreenPane = 0; gCurrentSplitScreenPane < numPasses;
       gCurrentSplitScreenPane++) {
    gDrawingOverlayPane = gCurrentSplitScreenPane == GetOverlayPaneNumber();

    OGL_UpdatePaneDimensions(gCurrentSplitScreenPane);
    glViewport(gGameView->panes[gCurrentSplitScreenPane].vpx,
               gGameView->panes[gCurrentSplitScreenPane].vpy,
               gGameView->panes[gCurrentSplitScreenPane].vpw,
               gGameView->panes[gCurrentSplitScreenPane].vph);

    /* GET UPDATED GLOBAL COPIES OF THE VARIOUS MATRICES */

    OGL_Camera_SetPlacementAndUpdateMatrices(gCurrentSplitScreenPane);

    /* CALL INPUT DRAW FUNCTION */

    if (drawRoutine != nil)
      drawRoutine();
  }

  /**************************/
  /* SEE IF SHOW DEBUG INFO */
  /**************************/

  if (GetNewKeyState(SDL_SCANCODE_F8)) {
#if CMR_GLES3
    if (++gDebugMode > 2)
      gDebugMode = 0;
#else
    if (++gDebugMode > 3)
      gDebugMode = 0;

    if (gDebugMode == 3) // see if show wireframe
      glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
    else
      glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
#endif
  }

  /**************/
  /* END RENDER */
  /**************/

  MaybeDumpSmokeFrame();

  /* SWAP THE BUFFS */

#if defined(CMR_IOS_ANGLE)
  OGL_Context_ANGLE_SwapWindow(); // end render loop
#else
  SDL_GL_SwapWindow(gSDLWindow); // end render loop
#endif
  NetLab_AfterSwap();
}

/********************** OGL: GET CURRENT VIEWPORT ********************/
//
// Remember that with OpenGL, the bottom of the screen is y==0, so some of this
// code may look upside down.
//

static void OGL_UpdatePaneViewport(Byte whichPane) {
  int x, y, w, h;
  int t, b, l, r;

  Byte fakePane = whichPane;

  t = gGameView->clip.top;
  b = gGameView->clip.bottom;
  l = gGameView->clip.left;
  r = gGameView->clip.right;

  int clippedWidth = gGameWindowWidth - l - r;
  int clippedHeight = gGameWindowHeight - t - b;

  // Split-screen divider thickness
  float div;
  if (gGameWindowWidth >= gGameWindowHeight)
    div = SPLITSCREEN_DIVIDER_THICKNESS * (gGameWindowHeight * (1.0f / 480.0f));
  else
    div = SPLITSCREEN_DIVIDER_THICKNESS * (gGameWindowWidth * (1.0f / 640.0f));
  div = GAME_MAX(1, div);

  if (whichPane >= GetOverlayPaneNumber()) {
    // Any pane IDs beyond gNumSplitScreenPanes is interpreted as
    // a global viewport overlaying the rest.
    x = l;
    y = t;
    w = clippedWidth;
    h = clippedHeight;
  } else if (gGameView->pillarboxRatio > 0) {
    int widescreenAdjustedWidth =
        (int)(gGameWindowHeight * gGameView->pillarboxRatio);

    if (widescreenAdjustedWidth <= gGameWindowWidth) {
      // keep height
      w = widescreenAdjustedWidth;
      h = gGameWindowHeight;
      x = (gGameWindowWidth - w) / 2;
      y = 0;
    } else {
      // keep width
      w = gGameWindowWidth;
      h = (int)(gGameWindowWidth / gGameView->pillarboxRatio);
      x = 0;
      y = (gGameWindowHeight - h) / 2;
    }
  } else
    switch (gActiveSplitScreenMode) {
    case SPLITSCREEN_MODE_NONE:
      x = l;
      y = t;
      w = clippedWidth;
      h = clippedHeight;
      break;

    case SPLITSCREEN_MODE_2P_WIDE:
    _2pwide:
      x = l;
      w = clippedWidth;
      h = (int)(0.5f * (clippedHeight - div) + 0.5f);
      switch (fakePane) {
      case 0: // top pane (y points up!)
        y = (int)(t + 0.5f * (clippedHeight + div) + 0.5f);
        break;

      case 1: // bottom pane (y points up!)
        y = t;
        break;

      default:
        DoFatalAlert("Unsupported pane %d in 2P_WIDE split", fakePane);
      }
      break;

    case SPLITSCREEN_MODE_2P_TALL:
    _2ptall:
      w = (int)(0.5f * (clippedWidth - div) + 0.5f);
      h = clippedHeight;
      y = t;
      switch (fakePane) {
      case 0:
        x = l;
        break;

      case 1:
        x = (int)(l + 0.5f * (clippedWidth + div) + 0.5f);
        break;

      default:
        DoFatalAlert("Unsupported pane %d in 2P_TALL split", fakePane);
      }
      break;

    case SPLITSCREEN_MODE_3P_WIDE:
      switch (fakePane) {
      case 0: // Player 1 has top-left pane in 2x2 grid
      case 1: // Player 2 has top-right pane in 2x2 grid
        goto _4pgrid;

      case 2: // Player 3 has wide pane spanning bottom row
        fakePane = 1;
        goto _2pwide;

      default:
        DoFatalAlert("Unsupported pane %d in 3P_WIDE split", fakePane);
      }

    case SPLITSCREEN_MODE_3P_TALL:
      switch (fakePane) {
      case 0: // Player 1 has top-left pane in 2x2 grid
        goto _4pgrid;

      case 1: // Player 2 has bottom-left pane in 2x2 grid
        fakePane = 2;
        goto _4pgrid;

      case 2: // Player 3 has tall pane spanning right column
        fakePane = 1;
        goto _2ptall;

      default:
        DoFatalAlert("Unsupported pane %d in 3P_TALL split", fakePane);
      }
      break;

    case SPLITSCREEN_MODE_4P_GRID:
    _4pgrid: {
      int column = fakePane & 1;
      int row = fakePane < 2 ? 1 : 0;

      w = (int)(0.5f * (clippedWidth - div) + 0.5f);
      h = (int)(0.5f * (clippedHeight - div) + 0.5f);

      x = (int)(l + (0.5f * column) * (clippedWidth + div) + 0.5f);
      y = (int)(t + (0.5f * row) * (clippedHeight + div) + 0.5f);

      break;
    }

    case SPLITSCREEN_MODE_6P_GRID: {
      int column = fakePane % 3;
      int row = fakePane < 3 ? 1 : 0;

      w = (int)((1.0f / 3.0f) * (clippedWidth - div) + 0.5f);
      h = (int)((1.0f / 2.0f) * (clippedHeight - div) + 0.5f);

      x = (int)(l + (column * (1.0f / 3.0f)) * (clippedWidth + div) + 0.5f);
      y = (int)(t + (row * (1.0f / 2.0f)) * (clippedHeight + div) + 0.5f);
      break;
    }

    default:
      DoFatalAlert("Unsupported split-screen mode %d", gActiveSplitScreenMode);
    }

  gGameView->panes[whichPane].vpx = x;
  gGameView->panes[whichPane].vpy = y;
  gGameView->panes[whichPane].vpw = w;
  gGameView->panes[whichPane].vph = h;
  gGameView->panes[whichPane].aspectRatio = w / (h + 0.001f);
}

#pragma mark -

static inline uint8_t FloatColorToByte(float c) {
  if (c <= 0.0f)
    return 0;
  if (c >= 1.0f)
    return 255;
  return (uint8_t)(c * 255.0f);
}

void OGL_FixColorGamma(OGLColorRGBA *color) {
  color->r = gGammaRampF[FloatColorToByte(color->r)];
  color->g = gGammaRampF[FloatColorToByte(color->g)];
  color->b = gGammaRampF[FloatColorToByte(color->b)];
}

/***************** OGL TEXTUREMAP LOAD **************************/

GLuint OGL_TextureMap_Load(void *imageMemory, int width, int height,
                           GLint srcFormat, GLint destFormat, GLint dataType) {
  GLuint textureName = 0;

  GAME_ASSERT_MESSAGE(gGammaRamp8[255] != 0, "Gamma ramp wasn't initialized");

  if (!imageMemory || width <= 0 || height <= 0)
    DoFatalAlert("OGL_TextureMap_Load: invalid texture parameters!");

  // Packed 1555 sources (terrain supertiles, about 40-50% of a track's texels)
  // stay 16-bit: the gamma ramp works in 5-bit space, so GL_RGB5_A1 holds the
  // same data as RGBA8 at half the memory and sampling bandwidth.
  const bool packed16 =
      (dataType == GL_UNSIGNED_SHORT_1_5_5_5_REV && srcFormat == GL_BGRA);
  const uint64_t bytesPerPixel = packed16 ? 2u : 4u;

  uint64_t pixelBytes = (uint64_t)width * (uint64_t)height * bytesPerPixel;
  if (pixelBytes > (uint64_t)INT32_MAX)
    DoFatalAlert("OGL_TextureMap_Load: texture dimensions overflow!");

  void *pixels = SDL_malloc((size_t)pixelBytes);
  if (!pixels)
    DoFatalAlert("OGL_TextureMap_Load: out of memory!");

  bool noGamma = (gLoadTextureFlags & kLoadTextureFlags_NoGammaFix) != 0;
  bool converted =
      packed16
          ? OGL_ConvertTexture1555ToRGBA5551(imageMemory, width, height,
                                             destFormat, noGamma, gGammaRamp5,
                                             (uint16_t *)pixels)
          : OGL_ConvertTextureToRGBA8(imageMemory, width, height, srcFormat,
                                      destFormat, dataType, noGamma,
                                      gGammaRamp8, gGammaRamp5,
                                      (uint8_t *)pixels);
  if (!converted) {
    SDL_free(pixels);
    DoFatalAlert("OGL_TextureMap_Load: unsupported format 0x%x / type 0x%x",
                 srcFormat, dataType);
  }

  // Fully opaque textures let draws that would only alpha-test them use the
  // discard-free shader (see OGL_FlushDrawState).
  const size_t pixelCount = (size_t)width * (size_t)height;
  const bool opaque =
      packed16 ? OGL_RGBA5551PixelsAreOpaque((const uint16_t *)pixels, pixelCount)
               : OGL_RGBA8PixelsAreOpaque((const uint8_t *)pixels, pixelCount);

  /* GET A UNIQUE TEXTURE NAME & INITIALIZE IT */

  glGenTextures(1, &textureName);
  if (OGL_CheckError()) {
    SDL_free(pixels);
    DoFatalAlert("OGL_TextureMap_Load: glGenTextures failed!");
  }

  gNumTexturesAllocated++;
  SetTextureOpaque(textureName, opaque);

  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, textureName);
  gBoundTexture = textureName;
  if (OGL_CheckError()) {
    SDL_free(pixels);
    DoFatalAlert("OGL_TextureMap_Load: glBindTexture failed!");
  }

  // Record default OpenGL wrap mode in the cache for this texture.
  OGLTexWrapCacheEntry *cacheEntry =
      &gTexWrapCache[textureName % TEX_WRAP_CACHE_SIZE];
  cacheEntry->tex = textureName;
  cacheEntry->wrapS = GL_REPEAT;
  cacheEntry->wrapT = GL_REPEAT;

  GLint filter = (gLoadTextureFlags & kLoadTextureFlags_NearestNeighbor)
                     ? GL_NEAREST
                     : GL_LINEAR;
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);

  // Sized formats valid in both ES 3.0 and Core GL 3.3+.
  glPixelStorei(GL_UNPACK_ALIGNMENT, packed16 ? 2 : 4);
  glTexImage2D(GL_TEXTURE_2D,
               0,                                   // mipmap level
               packed16 ? GL_RGB5_A1 : GL_RGBA8,    // internal format
               width,                               // width in pixels
               height,                              // height in pixels
               0,                                   // border
               GL_RGBA,                             // upload format
               packed16 ? GL_UNSIGNED_SHORT_5_5_5_1 // upload type
                        : GL_UNSIGNED_BYTE,
               pixels);                             // converted pixels

  SDL_free(pixels);

  if (OGL_CheckError())
    DoFatalAlert("OGL_TextureMap_Load: glTexImage2D failed!");

  /* SET THIS TEXTURE AS CURRENTLY ACTIVE FOR DRAWING */

  OGL_Texture_SetOpenGLTexture(textureName);

  return textureName;
}

/***************** OGL TEXTUREMAP LOAD FROM PNG/JPG **********************/

GLuint OGL_TextureMap_LoadImageFile(const char *path, int *outWidth,
                                    int *outHeight) {
  uint8_t *pixelData = nil;
  int width;
  int height;
  long imageFileLength = 0;
  Ptr imageFileData = nil;

  /* LOAD PICTURE FILE */

  imageFileData = LoadDataFile(path, &imageFileLength);
  GAME_ASSERT(imageFileData);
  GAME_ASSERT(imageFileLength <= INT32_MAX); // stb_image takes an int length

  pixelData = (uint8_t *)stbi_load_from_memory((const stbi_uc *)imageFileData,
                                               (int)imageFileLength, &width,
                                               &height, NULL, 4);
  GAME_ASSERT(pixelData);

  SafeDisposePtr(imageFileData);
  imageFileData = NULL;

  /* LOAD TEXTURE */

  GLuint glTextureName = OGL_TextureMap_Load(pixelData, width, height, GL_RGBA,
                                             GL_RGBA, GL_UNSIGNED_BYTE);
  GAME_ASSERT(!OGL_CheckError());

  /* CLEAN UP */

  stbi_image_free(pixelData);

  if (outWidth)
    *outWidth = width;
  if (outHeight)
    *outHeight = height;

  return glTextureName;
}

/****************** OGL: TEXTURE SET OPENGL TEXTURE **************************/

void OGL_Texture_SetOpenGLTexture(GLuint textureName) {
  if (gBoundTexture != textureName) {
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, textureName);
    gBoundTexture = textureName;
  }
  OGL_SetTexturing(true);
}

void OGL_SetTextureWrap(GLenum wrapS, GLenum wrapT) {
  if (gBoundTexture == 0)
    return;

  OGLTexWrapCacheEntry *entry =
      &gTexWrapCache[gBoundTexture % TEX_WRAP_CACHE_SIZE];
  if (entry->tex != gBoundTexture || entry->wrapS != wrapS) {
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, (GLint)wrapS);
  }
  if (entry->tex != gBoundTexture || entry->wrapT != wrapT) {
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, (GLint)wrapT);
  }
  entry->tex = gBoundTexture;
  entry->wrapS = wrapS;
  entry->wrapT = wrapT;
}

void OGL_DeleteTextures(GLsizei count, const GLuint *textures) {
  if (count <= 0 || !textures)
    return;

  for (GLsizei i = 0; i < count; i++) {
    GLuint tex = textures[i];
    if (tex == 0)
      continue;
    if (gBoundTexture == tex)
      gBoundTexture = 0;
    SetTextureOpaque(tex, false);
    OGLTexWrapCacheEntry *entry = &gTexWrapCache[tex % TEX_WRAP_CACHE_SIZE];
    if (entry->tex == tex)
      entry->tex = 0;
  }

  glDeleteTextures(count, textures);
}

#pragma mark -

/*************** OGL_MoveCameraFromTo ***************/

void OGL_MoveCameraFromTo(float fromDX, float fromDY, float fromDZ, float toDX,
                          float toDY, float toDZ, int camNum) {
  gGameView->cameraPlacement[camNum].cameraLocation.x += fromDX;
  gGameView->cameraPlacement[camNum].cameraLocation.y += fromDY;
  gGameView->cameraPlacement[camNum].cameraLocation.z += fromDZ;

  gGameView->cameraPlacement[camNum].pointOfInterest.x += toDX;
  gGameView->cameraPlacement[camNum].pointOfInterest.y += toDY;
  gGameView->cameraPlacement[camNum].pointOfInterest.z += toDZ;

  UpdateListenerLocation();
}

/*************** OGL_UpdateCameraFromTo ***************/

void OGL_UpdateCameraFromTo(OGLPoint3D *from, OGLPoint3D *to, int camNum) {
  static const OGLVector3D up = {0, 1, 0};

  if ((camNum < 0) || (camNum >= MAX_VIEWPORTS))
    DoFatalAlert("OGL_UpdateCameraFromTo: illegal camNum");

  gGameView->cameraPlacement[camNum].upVector = up;
  gGameView->cameraPlacement[camNum].cameraLocation = *from;
  gGameView->cameraPlacement[camNum].pointOfInterest = *to;

  UpdateListenerLocation();
}

/*************** OGL_UpdateCameraFromToUp ***************/

void OGL_UpdateCameraFromToUp(OGLPoint3D *from, OGLPoint3D *to, OGLVector3D *up,
                              int camNum) {
  if ((camNum < 0) || (camNum >= MAX_VIEWPORTS))
    DoFatalAlert("OGL_UpdateCameraFromToUp: illegal camNum");

  gGameView->cameraPlacement[camNum].upVector = *up;
  gGameView->cameraPlacement[camNum].cameraLocation = *from;
  gGameView->cameraPlacement[camNum].pointOfInterest = *to;

  UpdateListenerLocation();
}

/************** OGL: CAMERA SET PLACEMENT & UPDATE MATRICES ***************/

void OGL_Camera_SetPlacementAndUpdateMatrices(int camNum) {
  OGLLightDefType *lights;

  /* INIT PROJECTION MATRIX -- STANDARD PERSPECTIVE CAMERA */

  OGL_SetGluPerspectiveMatrix(&gViewToFrustumMatrix, gGameView->fov[camNum],
                              gGameView->panes[camNum].aspectRatio,
                              gGameView->hither, gGameView->yon);

  /* INIT MODELVIEW MATRIX */

  OGL_SetGluLookAtMatrix(&gLocalToViewMatrix,
                         &gGameView->cameraPlacement[camNum].cameraLocation,
                         &gGameView->cameraPlacement[camNum].pointOfInterest,
                         &gGameView->cameraPlacement[camNum].upVector);

  /* ENABLE THOSE MATRICES */

  OGL_SetProjection(kProjectionType3D);

  /* UPDATE EYE-SPACE LIGHT DIRECTIONS */

  lights = &gGameView->lightList;
  gNumFillLights = lights->numFillLights;
  for (int i = 0; i < lights->numFillLights; i++) {
    OGLVector3D towardLight = {
        -lights->fillDirection[i].x,
        -lights->fillDirection[i].y,
        -lights->fillDirection[i].z,
    };
    OGL_TransformDirectionEye(&gState.modelView, &towardLight, gLightDirEye[i]);
  }
  gDirtyLights = kAllShaderVariants;

  /* GET VARIOUS CAMERA MATRICES */

  OGLMatrix4x4_Multiply(&gLocalToViewMatrix, &gViewToFrustumMatrix,
                        &gLocalToFrustumMatrix);

  OGLMatrix4x4_GetFrustumToWindow(&gFrustumToWindowMatrix[camNum], camNum);
  OGLMatrix4x4_Multiply(&gLocalToFrustumMatrix, &gFrustumToWindowMatrix[camNum],
                        &gWorldToWindowMatrix[camNum]);

  UpdateListenerLocation();
}

#pragma mark -

/******************** OGL: CHECK ERROR ********************/

GLenum _OGL_CheckError(const char *file, const int line) {
  GLenum error = glGetError();
  if (error != 0) {
    DoFatalAlert("OpenGL error 0x%x in %s:%d", error, file, line);
  }
  return error;
}

#pragma mark -

/********************* PUSH / POP STATE **************************/

void OGL_PushState(void) {
  int i = gStateStackIndex++;
  if (i >= STATE_STACK_SIZE)
    DoFatalAlert("OGL_PushState: stack overflow");

  gStateStack[i] = gState;
}

void OGL_PopState(void) {
  int i = --gStateStackIndex;
  if (i < 0)
    DoFatalAlert("OGL_PopState: stack underflow!");

  gState = gStateStack[i];
  gMyState_Lighting = gState.lighting;
  gMyState_ProjectionType = gState.projectionType;
  gDirtyMatrices = kAllShaderVariants;
  gDirtyNormalMatrix = kAllShaderVariants;
}

/******************* STATE SETTERS ****************************/

void OGL_EnableLighting(void) {
  gMyState_Lighting = true;
  gState.lighting = true;
}

void OGL_DisableLighting(void) {
  gMyState_Lighting = false;
  gState.lighting = false;
}

void OGL_SetColor(float r, float g, float b, float a) {
  gState.color[0] = r;
  gState.color[1] = g;
  gState.color[2] = b;
  gState.color[3] = a;
}

void OGL_SetColor4fv(const float color[4]) {
  gState.color[0] = color[0];
  gState.color[1] = color[1];
  gState.color[2] = color[2];
  gState.color[3] = color[3];
}

void OGL_SetCullFace(Boolean enabled) { gState.cullFace = enabled; }

void OGL_SetDepthTest(Boolean enabled) { gState.depthTest = enabled; }

void OGL_SetDepthMask(Boolean enabled) { gState.depthMask = enabled; }

void OGL_SetNormalize(Boolean enabled) { gState.normalize = enabled; }

void OGL_SetTexturing(Boolean enabled) { gState.texturing = enabled; }

void OGL_SetBlend(Boolean enabled) { gState.blend = enabled; }

void OGL_SetBlendFunc(GLenum src, GLenum dst) {
  gState.blendSrc = src;
  gState.blendDst = dst;
}

void OGL_SetAlphaTest(Boolean enabled) { gState.alphaTest = enabled; }

void OGL_SetAlphaTestMode(OGLAlphaTestMode mode) { gState.alphaMode = mode; }

/******************* MATRIX STACK OPERATIONS ****************************/

void OGL_Matrix_LoadIdentity(void) {
  OGLMatrix4x4_SetIdentity(&gState.modelView);
  gDirtyMatrices = kAllShaderVariants;
  gDirtyNormalMatrix = kAllShaderVariants;
}

void OGL_Matrix_Load(const OGLMatrix4x4 *m) {
  gState.modelView = *m;
  gDirtyMatrices = kAllShaderVariants;
  gDirtyNormalMatrix = kAllShaderVariants;
}

void OGL_Matrix_Mult(const OGLMatrix4x4 *m) {
  OGL_Matrix_PostMultiply(&gState.modelView, m);
  gDirtyMatrices = kAllShaderVariants;
  gDirtyNormalMatrix = kAllShaderVariants;
}

void OGL_Matrix_Translate(float x, float y, float z) {
  OGLMatrix4x4 t;
  OGLMatrix4x4_SetTranslate(&t, x, y, z);
  OGL_Matrix_PostMultiply(&gState.modelView, &t);
  gDirtyMatrices = kAllShaderVariants;
  gDirtyNormalMatrix = kAllShaderVariants;
}

void OGL_Matrix_Scale(float x, float y, float z) {
  OGLMatrix4x4 s;
  OGLMatrix4x4_SetScale(&s, x, y, z);
  OGL_Matrix_PostMultiply(&gState.modelView, &s);
  gDirtyMatrices = kAllShaderVariants;
  gDirtyNormalMatrix = kAllShaderVariants;
}

void OGL_Matrix_RotateZ(float degrees) {
  OGLMatrix4x4 r;
  OGLMatrix4x4_SetRotate_Z(&r, degrees * (PI / 180.0f));
  OGL_Matrix_PostMultiply(&gState.modelView, &r);
  gDirtyMatrices = kAllShaderVariants;
  gDirtyNormalMatrix = kAllShaderVariants;
}

/******************* DRAW SUBMISSIONS ****************************/

void OGL_DrawVertexArray(const OGLPoint3D *points, const OGLVector3D *normals,
                         const OGLTextureCoord *uvs,
                         const OGLColorRGBA *colorsFloat,
                         const OGLColorRGBA_Byte *colorsByte, int numPoints,
                         const GLuint *indices, int numIndices) {
  if (!points || !indices || numPoints <= 0 || numIndices <= 0)
    return;

  Boolean hasNormal = (normals != NULL) && gState.lighting;
  Boolean hasUV = (uvs != NULL) && gState.texturing;
  Boolean hasColorFloat = (colorsFloat != NULL) && gState.lighting;
  Boolean hasColorByte = (colorsByte != NULL) && !gState.lighting;
  Boolean useVertexColor = hasColorFloat || hasColorByte;

  size_t posBytes = (size_t)numPoints * sizeof(OGLPoint3D);
  size_t normBytes = hasNormal ? (size_t)numPoints * sizeof(OGLVector3D) : 0;
  size_t uvBytes = hasUV ? (size_t)numPoints * sizeof(OGLTextureCoord) : 0;
  size_t colBytes =
      hasColorFloat  ? (size_t)numPoints * sizeof(OGLColorRGBA)
      : hasColorByte ? (size_t)numPoints * sizeof(OGLColorRGBA_Byte)
                     : 0;

  // Check if all attribute arrays fit without wrapping mid-draw.
  size_t totalVertBytes = posBytes + normBytes + uvBytes + colBytes + 64u;
  size_t alignedStart = (gStreamVBOOffset + 15u) & ~((size_t)15u);
  if (alignedStart + totalVertBytes > gStreamVBOCapacity) {
    if (totalVertBytes > gStreamVBOCapacity) {
      size_t newCap = gStreamVBOCapacity ? gStreamVBOCapacity : 65536u;
      while (newCap < totalVertBytes)
        newCap *= 2u;
      gStreamVBOCapacity = newCap;
    }
    BindVBO(gStreamVBO);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)gStreamVBOCapacity, NULL,
                 GL_STREAM_DRAW);
    gStreamVBOOffset = 0;
  }

  size_t posOff = StreamUpload(GL_ARRAY_BUFFER, gStreamVBO, &gStreamVBOOffset,
                               &gStreamVBOCapacity, points, posBytes);
  size_t normOff = 0;
  if (hasNormal) {
    normOff = StreamUpload(GL_ARRAY_BUFFER, gStreamVBO, &gStreamVBOOffset,
                           &gStreamVBOCapacity, normals, normBytes);
  }
  size_t uvOff = 0;
  if (hasUV) {
    uvOff = StreamUpload(GL_ARRAY_BUFFER, gStreamVBO, &gStreamVBOOffset,
                         &gStreamVBOCapacity, uvs, uvBytes);
  }
  size_t colOff = 0;
  if (hasColorFloat) {
    colOff = StreamUpload(GL_ARRAY_BUFFER, gStreamVBO, &gStreamVBOOffset,
                          &gStreamVBOCapacity, colorsFloat, colBytes);
  } else if (hasColorByte) {
    colOff = StreamUpload(GL_ARRAY_BUFFER, gStreamVBO, &gStreamVBOOffset,
                          &gStreamVBOCapacity, colorsByte, colBytes);
  }

  size_t idxBytes = (size_t)numIndices * sizeof(GLuint);
  size_t idxOff =
      StreamUpload(GL_ELEMENT_ARRAY_BUFFER, gStreamEBO, &gStreamEBOOffset,
                   &gStreamEBOCapacity, indices, idxBytes);

  SetAttribEnabled(kAttribLocation_Position, true);
  glVertexAttribPointer(kAttribLocation_Position, 3, GL_FLOAT, GL_FALSE, 0,
                        (const void *)(uintptr_t)posOff);

  if (hasNormal) {
    SetAttribEnabled(kAttribLocation_Normal, true);
    glVertexAttribPointer(kAttribLocation_Normal, 3, GL_FLOAT, GL_FALSE, 0,
                          (const void *)(uintptr_t)normOff);
  } else {
    SetAttribEnabled(kAttribLocation_Normal, false);
  }

  if (hasUV) {
    SetAttribEnabled(kAttribLocation_TexCoord, true);
    glVertexAttribPointer(kAttribLocation_TexCoord, 2, GL_FLOAT, GL_FALSE, 0,
                          (const void *)(uintptr_t)uvOff);
  } else {
    SetAttribEnabled(kAttribLocation_TexCoord, false);
    glVertexAttrib2f(kAttribLocation_TexCoord, 0.0f, 0.0f);
  }

  if (hasColorFloat) {
    SetAttribEnabled(kAttribLocation_Color, true);
    glVertexAttribPointer(kAttribLocation_Color, 4, GL_FLOAT, GL_FALSE, 0,
                          (const void *)(uintptr_t)colOff);
  } else if (hasColorByte) {
    SetAttribEnabled(kAttribLocation_Color, true);
    glVertexAttribPointer(kAttribLocation_Color, 4, GL_UNSIGNED_BYTE, GL_TRUE,
                          0, (const void *)(uintptr_t)colOff);
  } else {
    SetAttribEnabled(kAttribLocation_Color, false);
  }

  OGL_FlushDrawState(hasNormal, useVertexColor);

  glDrawElements(GL_TRIANGLES, numIndices, GL_UNSIGNED_INT,
                 (const void *)(uintptr_t)idxOff);
}

static void OGL_UploadStaticVertexArray(MOVertexArrayData *data) {
  size_t posBytes = (size_t)data->numPoints * sizeof(OGLPoint3D);
  size_t normBytes =
      data->normals ? (size_t)data->numPoints * sizeof(OGLVector3D) : 0;
  size_t uvBytes =
      data->uvs ? (size_t)data->numPoints * sizeof(OGLTextureCoord) : 0;
  size_t colFloatBytes =
      data->colorsFloat ? (size_t)data->numPoints * sizeof(OGLColorRGBA) : 0;
  size_t colByteBytes = data->colorsByte
                            ? (size_t)data->numPoints * sizeof(OGLColorRGBA_Byte)
                            : 0;

  size_t totalBytes = posBytes;
  size_t normOff = 0, uvOff = 0, colFloatOff = 0, colByteOff = 0;
  if (normBytes) {
    totalBytes = (totalBytes + 15u) & ~((size_t)15u);
    normOff = totalBytes;
    totalBytes += normBytes;
  }
  if (uvBytes) {
    totalBytes = (totalBytes + 15u) & ~((size_t)15u);
    uvOff = totalBytes;
    totalBytes += uvBytes;
  }
  if (colFloatBytes) {
    totalBytes = (totalBytes + 15u) & ~((size_t)15u);
    colFloatOff = totalBytes;
    totalBytes += colFloatBytes;
  }
  if (colByteBytes) {
    totalBytes = (totalBytes + 15u) & ~((size_t)15u);
    colByteOff = totalBytes;
    totalBytes += colByteBytes;
  }

  if (data->gpuContextGen != gGLContextGen) {
    data->gpuVBO = 0;
    data->gpuEBO = 0;
  }
  if (!data->gpuVBO)
    glGenBuffers(1, &data->gpuVBO);
  if (!data->gpuEBO)
    glGenBuffers(1, &data->gpuEBO);

  BindVBO(data->gpuVBO);
  glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)totalBytes, NULL, GL_STATIC_DRAW);
  glBufferSubData(GL_ARRAY_BUFFER, 0, (GLsizeiptr)posBytes, data->points);
  if (normBytes)
    glBufferSubData(GL_ARRAY_BUFFER, (GLintptr)normOff, (GLsizeiptr)normBytes,
                    data->normals);
  if (uvBytes)
    glBufferSubData(GL_ARRAY_BUFFER, (GLintptr)uvOff, (GLsizeiptr)uvBytes,
                    data->uvs);
  if (colFloatBytes)
    glBufferSubData(GL_ARRAY_BUFFER, (GLintptr)colFloatOff,
                    (GLsizeiptr)colFloatBytes, data->colorsFloat);
  if (colByteBytes)
    glBufferSubData(GL_ARRAY_BUFFER, (GLintptr)colByteOff,
                    (GLsizeiptr)colByteBytes, data->colorsByte);

  size_t idxBytes = (size_t)data->numTriangles * 3u * sizeof(GLuint);
  BindEBO(data->gpuEBO);
  glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)idxBytes,
               &data->triangles[0].vertexIndices[0], GL_STATIC_DRAW);

  data->gpuNormOff = normOff;
  data->gpuUVOff = uvOff;
  data->gpuColFloatOff = colFloatOff;
  data->gpuColByteOff = colByteOff;
  data->gpuContextGen = gGLContextGen;
  data->gpuDirty = false;
}

void OGL_DrawStaticVertexArray(MOVertexArrayData *data) {
  if (!data || !data->points || !data->triangles || data->numPoints <= 0 ||
      data->numTriangles <= 0)
    return;

  if (!data->gpuVBO || !data->gpuEBO || data->gpuDirty ||
      data->gpuContextGen != gGLContextGen) {
    OGL_UploadStaticVertexArray(data);
  } else {
    BindVBO(data->gpuVBO);
    BindEBO(data->gpuEBO);
  }

  Boolean hasNormal = (data->normals != NULL) && gState.lighting;
  Boolean hasUV = (data->uvs != NULL) && gState.texturing;
  Boolean hasColorFloat = (data->colorsFloat != NULL) && gState.lighting;
  Boolean hasColorByte = (data->colorsByte != NULL) && !gState.lighting;
  Boolean useVertexColor = hasColorFloat || hasColorByte;

  SetAttribEnabled(kAttribLocation_Position, true);
  glVertexAttribPointer(kAttribLocation_Position, 3, GL_FLOAT, GL_FALSE, 0,
                        (const void *)0);

  if (hasNormal) {
    SetAttribEnabled(kAttribLocation_Normal, true);
    glVertexAttribPointer(kAttribLocation_Normal, 3, GL_FLOAT, GL_FALSE, 0,
                          (const void *)(uintptr_t)data->gpuNormOff);
  } else {
    SetAttribEnabled(kAttribLocation_Normal, false);
  }

  if (hasUV) {
    SetAttribEnabled(kAttribLocation_TexCoord, true);
    glVertexAttribPointer(kAttribLocation_TexCoord, 2, GL_FLOAT, GL_FALSE, 0,
                          (const void *)(uintptr_t)data->gpuUVOff);
  } else {
    SetAttribEnabled(kAttribLocation_TexCoord, false);
    glVertexAttrib2f(kAttribLocation_TexCoord, 0.0f, 0.0f);
  }

  if (hasColorFloat) {
    SetAttribEnabled(kAttribLocation_Color, true);
    glVertexAttribPointer(kAttribLocation_Color, 4, GL_FLOAT, GL_FALSE, 0,
                          (const void *)(uintptr_t)data->gpuColFloatOff);
  } else if (hasColorByte) {
    SetAttribEnabled(kAttribLocation_Color, true);
    glVertexAttribPointer(kAttribLocation_Color, 4, GL_UNSIGNED_BYTE, GL_TRUE,
                          0, (const void *)(uintptr_t)data->gpuColByteOff);
  } else {
    SetAttribEnabled(kAttribLocation_Color, false);
  }

  OGL_FlushDrawState(hasNormal, useVertexColor);

  glDrawElements(GL_TRIANGLES, data->numTriangles * 3, GL_UNSIGNED_INT,
                 (const void *)0);
}

void OGL_DisposeStaticVertexArray(MOVertexArrayData *data) {
  if (!data)
    return;
  if ((data->gpuVBO || data->gpuEBO) && data->gpuContextGen == gGLContextGen &&
      gShaders[kShaderVariant_Opaque].program != 0) {
    if (data->gpuVBO) {
      if (gBoundVBO == data->gpuVBO)
        BindVBO(0);
      glDeleteBuffers(1, &data->gpuVBO);
    }
    if (data->gpuEBO) {
      if (gBoundEBO == data->gpuEBO)
        BindEBO(0);
      glDeleteBuffers(1, &data->gpuEBO);
    }
  }
  data->gpuVBO = 0;
  data->gpuEBO = 0;
  data->gpuContextGen = 0;
  data->gpuDirty = false;
}

static void EnsureQuadEBO(int numQuads) {
  if (numQuads <= gQuadIndexCapacity && gQuadEBO != 0)
    return;

  int newCap = gQuadIndexCapacity ? gQuadIndexCapacity : 256;
  while (newCap < numQuads)
    newCap *= 2;

  size_t bytes = (size_t)newCap * 6u * sizeof(GLuint);
  GLuint *buf = (GLuint *)SDL_malloc(bytes);
  if (!buf)
    DoFatalAlert("OGL: out of memory for quad index buffer");

  for (int q = 0; q < newCap; q++) {
    GLuint base = (GLuint)(q * 4);
    buf[q * 6 + 0] = base + 0;
    buf[q * 6 + 1] = base + 1;
    buf[q * 6 + 2] = base + 2;
    buf[q * 6 + 3] = base + 0;
    buf[q * 6 + 4] = base + 2;
    buf[q * 6 + 5] = base + 3;
  }

  if (!gQuadEBO)
    glGenBuffers(1, &gQuadEBO);
  BindEBO(gQuadEBO);
  glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)bytes, buf, GL_STATIC_DRAW);
  SDL_free(buf);
  gQuadIndexCapacity = newCap;
}

void OGL_DrawQuads(const OGLImmediateVertex *verts, int numQuads,
                   Boolean useVertexColor) {
  if (!verts || numQuads <= 0)
    return;

  EnsureQuadEBO(numQuads);

  size_t vertBytes = (size_t)numQuads * 4u * sizeof(OGLImmediateVertex);
  size_t vertOff = StreamUpload(GL_ARRAY_BUFFER, gStreamVBO, &gStreamVBOOffset,
                                &gStreamVBOCapacity, verts, vertBytes);
  BindEBO(gQuadEBO);

  GLsizei stride = (GLsizei)sizeof(OGLImmediateVertex);

  SetAttribEnabled(kAttribLocation_Position, true);
  glVertexAttribPointer(kAttribLocation_Position, 3, GL_FLOAT, GL_FALSE, stride,
                        (const void *)(uintptr_t)(vertOff +
                                                  offsetof(OGLImmediateVertex, x)));

  SetAttribEnabled(kAttribLocation_Normal, false);

  if (gState.texturing) {
    SetAttribEnabled(kAttribLocation_TexCoord, true);
    glVertexAttribPointer(kAttribLocation_TexCoord, 2, GL_FLOAT, GL_FALSE,
                          stride,
                          (const void *)(uintptr_t)(vertOff +
                                                    offsetof(OGLImmediateVertex, u)));
  } else {
    SetAttribEnabled(kAttribLocation_TexCoord, false);
    glVertexAttrib2f(kAttribLocation_TexCoord, 0.0f, 0.0f);
  }

  if (useVertexColor) {
    SetAttribEnabled(kAttribLocation_Color, true);
    glVertexAttribPointer(kAttribLocation_Color, 4, GL_FLOAT, GL_FALSE, stride,
                          (const void *)(uintptr_t)(vertOff +
                                                    offsetof(OGLImmediateVertex, r)));
  } else {
    SetAttribEnabled(kAttribLocation_Color, false);
  }

  OGL_FlushDrawState(false, useVertexColor);

  glDrawElements(GL_TRIANGLES, numQuads * 6, GL_UNSIGNED_INT, (const void *)0);
}

void OGL_DrawLines(const OGLImmediateVertex *verts, int numVerts, GLenum mode,
                   Boolean useVertexColor) {
  if (!verts || numVerts <= 0)
    return;

  size_t vertBytes = (size_t)numVerts * sizeof(OGLImmediateVertex);
  size_t vertOff = StreamUpload(GL_ARRAY_BUFFER, gStreamVBO, &gStreamVBOOffset,
                                &gStreamVBOCapacity, verts, vertBytes);

  GLsizei stride = (GLsizei)sizeof(OGLImmediateVertex);

  SetAttribEnabled(kAttribLocation_Position, true);
  glVertexAttribPointer(kAttribLocation_Position, 3, GL_FLOAT, GL_FALSE, stride,
                        (const void *)(uintptr_t)(vertOff +
                                                  offsetof(OGLImmediateVertex, x)));

  SetAttribEnabled(kAttribLocation_Normal, false);
  SetAttribEnabled(kAttribLocation_TexCoord, false);
  glVertexAttrib2f(kAttribLocation_TexCoord, 0.0f, 0.0f);

  if (useVertexColor) {
    SetAttribEnabled(kAttribLocation_Color, true);
    glVertexAttribPointer(kAttribLocation_Color, 4, GL_FLOAT, GL_FALSE, stride,
                          (const void *)(uintptr_t)(vertOff +
                                                    offsetof(OGLImmediateVertex, r)));
  } else {
    SetAttribEnabled(kAttribLocation_Color, false);
  }

  OGL_FlushDrawState(false, useVertexColor);

  glDrawArrays(mode, 0, numVerts);
}

#pragma mark -

/************************** DEBUG TEXT OBJECT **************************/

static char *UpdateDebugText(void) {
  static char debugTextBuffer[256];
  extern short gNumFreeSupertiles;
  extern int gFreeTwitches;

  SDL_snprintf(debugTextBuffer, sizeof(debugTextBuffer),
               "FPS:\t%d"
               "\nTRIS:\t%d"
               "\nOBJS:\t%d"
               "\nVRAM:\t%d\vK"
               "\nTEX:\t%d"
               "\nPTRS:\t%d"
               "\nTILES:\t%d\v/%d"
               "\nCHAN:\t%d\v/%d"
               "\nUIFX:\t%d"
               "\nRES:\t%d\vX\r%d\v/%d"
               "\nAS\vTEER\r:\t%+.02f"
               "\nSTEER:\t%+.02f%s"
               "\nX:\t\t%d"
               "\nZ:\t\t%d"
               "\nNET:\t%c%d-%d"
               "\nSYNC:\t%d %04X",
               (int)(gFramesPerSecond + .5f), gPolysThisFrame, gNumObjectNodes,
               gVRAMUsedThisFrame / 1024, gNumTexturesAllocated, gNumPointers,
               MAX_SUPERTILES - gNumFreeSupertiles, MAX_SUPERTILES,
               GetNumBusyEffectChannels(), MAX_CHANNELS,
               MAX_TWITCHES - gFreeTwitches, gGameWindowWidth,
               gGameWindowHeight, gNumSplitScreenPanes,
               gPlayerInfo[gMyNetworkPlayerNum].analogSteering.x,
               gPlayerInfo[gMyNetworkPlayerNum].steering,
               gPlayerInfo[gMyNetworkPlayerNum].steering ==
                       gPlayerInfo[gMyNetworkPlayerNum].analogSteering.x
                   ? ""
                   : "*",
               (int)gPlayerInfo[gMyNetworkPlayerNum].coord.x,
               (int)gPlayerInfo[gMyNetworkPlayerNum].coord.z,
               (!gNetGameInProgress) ? 'O'
               : gIsNetworkHost      ? 'H'
               : gIsNetworkClient    ? 'C'
                                     : '?',
               gMyNetworkPlayerNum, gNetSequenceState, gSimulationFrame,
               GetRandomSeed() & 0xFFFF);

  return debugTextBuffer;
}

static void MoveDebugText(ObjNode *theNode) {
  if (SetObjectVisible(theNode, gDebugMode != 0)) {
    TextMesh_Update(UpdateDebugText(), kTextMeshAlignLeft, theNode);
  }
}

static void InitDebugText(void) {
  NewObjectDefinitionType newObjDef = {
      .flags =
          STATUS_BIT_HIDDEN | STATUS_BIT_OVERLAYPANE | STATUS_BIT_MOVEINPAUSE,
      .slot = DEBUGTEXT_SLOT,
      .scale = .25f,
      .coord = (OGLPoint3D){0, 480.0f / 2.0f, 0},
      .moveCall = MoveDebugText,
      .projection = kProjectionType2DOrthoFullRect};
  TextMesh_NewEmpty(256, &newObjDef);
}

#pragma mark -

/***************** UPDATE 2D LOGICAL SIZE *******************/

void OGL_UpdatePaneLogicalSize(Byte whichPane) {
  float referenceHeight;
  float referenceWidth;
  float invUIScale = 1;

  if (whichPane >= GetOverlayPaneNumber()) {
    referenceWidth = 640;
    referenceHeight = 480;
  } else
    switch (gActiveSplitScreenMode) {
    case SPLITSCREEN_MODE_2P_TALL:
    _2ptall:
      referenceWidth = 320;
      referenceHeight = 480;
      break;

    case SPLITSCREEN_MODE_2P_WIDE:
    _2pwide:
      referenceWidth = 640;
      referenceHeight = 240;
      invUIScale = (1.0f / 0.75f);
      break;

    case SPLITSCREEN_MODE_4P_GRID:
    _4pgrid:
      referenceWidth = 640;
      referenceHeight = 480;
      invUIScale = (1.0f / 1.5f); // scale up a little in grid mode
      break;

    case SPLITSCREEN_MODE_3P_WIDE:
      if (whichPane == 2) // Player 3 has wide pane (like 1x2 grid)
        goto _2pwide;
      else // Players 1 & 2 have standard pane in 2x2 grid
        goto _4pgrid;

    case SPLITSCREEN_MODE_3P_TALL:
      if (whichPane == 2) // Player 3 has tall pane (like 2x1 grid)
        goto _2ptall;
      else // Players 1 & 2 have standard pane in 2x2 grid
        goto _4pgrid;

    default:
      referenceWidth = 640;
      referenceHeight = 480;
      break;
    }

  referenceHeight *= invUIScale;
  referenceWidth *= invUIScale;

  float minAspectRatio = referenceWidth / referenceHeight;
  float aspectRatio = gGameView->panes[whichPane].aspectRatio;

  gGameView->panes[whichPane].logicalHeight = referenceHeight;

  if (aspectRatio < minAspectRatio)
    gGameView->panes[whichPane].logicalWidth = referenceHeight * minAspectRatio;
  else
    gGameView->panes[whichPane].logicalWidth = referenceHeight * aspectRatio;
}

static void OGL_UpdatePaneDimensions(Byte whichPane) {
  OGL_UpdatePaneViewport(whichPane);
  OGL_UpdatePaneLogicalSize(whichPane);
}

/***************** SET 2D/3D PROJECTION *******************/

void OGL_SetProjection(int projectionType) {
  float lw = gGameView->panes[gCurrentSplitScreenPane].logicalWidth;
  float lh = gGameView->panes[gCurrentSplitScreenPane].logicalHeight;

  switch (projectionType) {
  case kProjectionType3D:
    gState.projection = gViewToFrustumMatrix;
    gState.modelView = gLocalToViewMatrix;
    break;

  case kProjectionType2DNDC:
    OGLMatrix4x4_SetIdentity(&gState.projection);
    OGLMatrix4x4_SetIdentity(&gState.modelView);
    break;

  case kProjectionType2DOrthoFullRect:
    OGL_BuildOrthoMatrix(&gState.projection, 0.0f, lw, lh, 0.0f, 0.0f, 1.0f);
    OGLMatrix4x4_SetIdentity(&gState.modelView);
    break;

  case kProjectionType2DOrthoCentered:
    OGL_BuildOrthoMatrix(&gState.projection, -lw * 0.5f, lw * 0.5f, lh * 0.5f,
                         -lh * 0.5f, 0.0f, 1.0f);
    OGLMatrix4x4_SetIdentity(&gState.modelView);
    break;

  default:
    GAME_ASSERT_MESSAGE("illegal projection type #%d", projectionType);
    break;
  }

  gState.projectionType = projectionType;
  gMyState_ProjectionType = projectionType;
  gDirtyMatrices = kAllShaderVariants;
  gDirtyNormalMatrix = kAllShaderVariants;
}

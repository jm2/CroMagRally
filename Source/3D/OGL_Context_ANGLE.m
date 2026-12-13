//
// OGL_Context_ANGLE.m
// iOS OpenGL ES 3.0 context backed by Chromium ANGLE's Metal renderer.
//
// Why this exists:
//   Apple's deprecated EAGLContext / OpenGLES.framework is capped at 60 Hz even
//   on ProMotion 120 Hz iPhones and iPads. Running our ES 3.0 renderer over
//   ANGLE's Metal backend presents through a CAMetalLayer while a dedicated
//   CADisplayLink pacing thread requests preferredFrameRateRange up to the
//   screen's maximumFramesPerSecond (120 Hz on ProMotion hardware).
//

#import <Foundation/Foundation.h>
#import <QuartzCore/QuartzCore.h>
#import <UIKit/UIKit.h>

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <EGL/eglext_angle.h>
#include <GLES3/gl3.h>
#include <SDL3/SDL.h>
#include <SDL3/SDL_metal.h>

#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <string.h>

#include "ogl_context_ios_angle.h"
#include "ogl_renderer_math.h"

#define SWAP_WINDOW_CAPACITY 32
#define DISPLAYLINK_HISTORY_COUNT 15

// Target for CADisplayLink callbacks running on the dedicated pacing NSThread.
@interface CMRDisplayLinkPacer : NSObject {
@public
  pthread_mutex_t _mutex;
  pthread_cond_t _cond;
  uint64_t _vsyncTick;
  uint64_t _lastConsumedTick;
  BOOL _running;
  BOOL _paused;
  int _maxScreenHz;
  int _targetHz;
  int _dlSamples[DISPLAYLINK_HISTORY_COUNT];
  int _dlSampleIndex;
  int _dlSampleCount;
  atomic_uint _cadenceEpoch;
  unsigned int _dlObservedEpoch;
  atomic_int _grantedDisplayHz;
}
@property(nonatomic, strong) NSThread *pacingThread;
@property(nonatomic, strong) CADisplayLink *displayLink;
- (instancetype)initWithMaxScreenHz:(int)maxHz;
- (void)start;
- (void)stop;
- (void)setPaused:(BOOL)paused;
- (void)setTargetHz:(int)hz;
- (void)invalidateCadence;
- (void)waitForNextVsync;
- (int)grantedDisplayHz;
@end

static int ComputeMedianInt(const int *values, int count) {
  if (count <= 0)
    return 0;
  int tmp[DISPLAYLINK_HISTORY_COUNT];
  int n = count > DISPLAYLINK_HISTORY_COUNT ? DISPLAYLINK_HISTORY_COUNT : count;
  memcpy(tmp, values, (size_t)n * sizeof(int));
  for (int i = 1; i < n; i++) {
    int key = tmp[i];
    int j = i - 1;
    while (j >= 0 && tmp[j] > key) {
      tmp[j + 1] = tmp[j];
      j--;
    }
    tmp[j + 1] = key;
  }
  return tmp[n / 2];
}

@implementation CMRDisplayLinkPacer

- (instancetype)initWithMaxScreenHz:(int)maxHz {
  self = [super init];
  if (self) {
    pthread_mutex_init(&_mutex, NULL);
    pthread_cond_init(&_cond, NULL);
    _vsyncTick = 0;
    _lastConsumedTick = 0;
    _running = NO;
    _paused = NO;
    _maxScreenHz = maxHz > 0 ? maxHz : 60;
    _targetHz = 0;
    _dlSampleIndex = 0;
    _dlSampleCount = 0;
    atomic_init(&_cadenceEpoch, 0);
    _dlObservedEpoch = 0;
    atomic_init(&_grantedDisplayHz, 0);
  }
  return self;
}

- (void)dealloc {
  [self stop];
  pthread_cond_destroy(&_cond);
  pthread_mutex_destroy(&_mutex);
}

- (void)start {
  pthread_mutex_lock(&_mutex);
  if (_running) {
    pthread_mutex_unlock(&_mutex);
    return;
  }
  _running = YES;
  _paused = NO;
  pthread_mutex_unlock(&_mutex);

  self.pacingThread = [[NSThread alloc] initWithTarget:self
                                              selector:@selector(pacingThreadMain)
                                                object:nil];
  self.pacingThread.name = @"CMR.ProMotionPacer";
  self.pacingThread.qualityOfService = NSQualityOfServiceUserInteractive;
  [self.pacingThread start];
}

- (void)applyFrameRateRangeToLink:(CADisplayLink *)link targetHz:(int)targetHz {
  if (!link)
    return;
  if (targetHz > 0) {
    int clamped = targetHz > _maxScreenHz ? _maxScreenHz : targetHz;
    if (@available(iOS 15.0, *)) {
      float fps = (float)clamped;
      if (_maxScreenHz % clamped == 0) {
        // Exact divisor of the panel refresh rate (e.g. 60/40/30/120 on 120 Hz):
        // pin directly so ProMotion paces frames evenly and saves power.
        link.preferredFrameRateRange = CAFrameRateRangeMake(fps, fps, fps);
      } else {
        // Non-divisor lobby rate (e.g. 90 Hz Android peer on a 120 Hz panel):
        // set minimum=fps so the compositor can only round up instead of dropping
        // below the lobby clock (e.g. 80 Hz); Main.c caps to gTargetFPS.
        float maxFps = (float)_maxScreenHz;
        link.preferredFrameRateRange = CAFrameRateRangeMake(fps, maxFps, maxFps);
      }
    } else {
      link.preferredFramesPerSecond =
          (_maxScreenHz % clamped == 0) ? clamped : _maxScreenHz;
    }
  } else {
    if (@available(iOS 15.0, *)) {
      float maxFps = (float)_maxScreenHz;
      float minFps = maxFps > 60.0f ? fminf(80.0f, maxFps) : maxFps;
      link.preferredFrameRateRange = CAFrameRateRangeMake(minFps, maxFps, maxFps);
    } else {
      link.preferredFramesPerSecond = _maxScreenHz;
    }
  }
}

- (void)pacingThreadMain {
  @autoreleasepool {
    CADisplayLink *link = [CADisplayLink displayLinkWithTarget:self
                                                      selector:@selector(onDisplayLink:)];

    pthread_mutex_lock(&_mutex);
    int initialTargetHz = _targetHz;
    BOOL initialPaused = _paused;
    BOOL keepRunning = _running;
    self.displayLink = link;
    pthread_mutex_unlock(&_mutex);

    [self applyFrameRateRangeToLink:link targetHz:initialTargetHz];
    link.paused = initialPaused;

    NSRunLoop *runLoop = [NSRunLoop currentRunLoop];
    [link addToRunLoop:runLoop forMode:NSRunLoopCommonModes];

    while (keepRunning) {
      @autoreleasepool {
        [runLoop runMode:NSDefaultRunLoopMode
              beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.1]];
      }
      pthread_mutex_lock(&_mutex);
      keepRunning = _running;
      pthread_mutex_unlock(&_mutex);
    }

    [link invalidate];
    pthread_mutex_lock(&_mutex);
    self.displayLink = nil;
    pthread_cond_broadcast(&_cond);
    pthread_mutex_unlock(&_mutex);
  }
}

- (void)onDisplayLink:(CADisplayLink *)link {
  unsigned int epoch = atomic_load(&_cadenceEpoch);
  if (epoch != _dlObservedEpoch) {
    _dlObservedEpoch = epoch;
    _dlSampleIndex = 0;
    _dlSampleCount = 0;
    atomic_store(&_grantedDisplayHz, 0);
  }

  CFTimeInterval dt = link.targetTimestamp - link.timestamp;
  if (dt > 0.002 && dt < 0.25) {
    int hz = (int)llround(1.0 / dt);
    _dlSamples[_dlSampleIndex] = hz;
    _dlSampleIndex = (_dlSampleIndex + 1) % DISPLAYLINK_HISTORY_COUNT;
    if (_dlSampleCount < DISPLAYLINK_HISTORY_COUNT)
      _dlSampleCount++;
    if (atomic_load(&_cadenceEpoch) == epoch) {
      atomic_store(&_grantedDisplayHz, ComputeMedianInt(_dlSamples, _dlSampleCount));
    }
  }

  pthread_mutex_lock(&_mutex);
  _vsyncTick++;
  pthread_cond_signal(&_cond);
  pthread_mutex_unlock(&_mutex);
}

- (void)invalidateCadence {
  atomic_fetch_add(&_cadenceEpoch, 1);
  atomic_store(&_grantedDisplayHz, 0);
}

- (void)applyPausedOnPacingThread:(NSNumber *)pausedNum {
  self.displayLink.paused = [pausedNum boolValue];
}

- (void)applyTargetHzOnPacingThread:(NSNumber *)targetNum {
  [self applyFrameRateRangeToLink:self.displayLink targetHz:[targetNum intValue]];
}

- (void)setTargetHz:(int)hz {
  int clamped = hz > 0 ? (hz > _maxScreenHz ? _maxScreenHz : hz) : 0;
  pthread_mutex_lock(&_mutex);
  BOOL changed = (_targetHz != clamped);
  _targetHz = clamped;
  NSThread *thread = self.pacingThread;
  pthread_mutex_unlock(&_mutex);

  if (!changed)
    return;

  [self invalidateCadence];
  if (thread && !thread.isFinished) {
    [self performSelector:@selector(applyTargetHzOnPacingThread:)
                 onThread:thread
               withObject:@(clamped)
            waitUntilDone:NO];
  }
}

- (void)setPaused:(BOOL)paused {
  pthread_mutex_lock(&_mutex);
  _paused = paused;
  NSThread *thread = self.pacingThread;
  if (paused) {
    // Wake any waiter immediately when entering background.
    pthread_cond_broadcast(&_cond);
  } else {
    _lastConsumedTick = _vsyncTick;
  }
  pthread_mutex_unlock(&_mutex);

  if (thread && !thread.isFinished) {
    [self performSelector:@selector(applyPausedOnPacingThread:)
                 onThread:thread
               withObject:@(paused)
            waitUntilDone:NO];
  }
}

- (void)stopNoop {
}

- (void)stop {
  pthread_mutex_lock(&_mutex);
  if (!_running) {
    pthread_mutex_unlock(&_mutex);
    return;
  }
  _running = NO;
  NSThread *thread = self.pacingThread;
  pthread_cond_broadcast(&_cond);
  pthread_mutex_unlock(&_mutex);

  if (thread && !thread.isFinished) {
    [self performSelector:@selector(stopNoop)
                 onThread:thread
               withObject:nil
            waitUntilDone:NO];
    // Wait briefly for the pacing thread to invalidate its CADisplayLink.
    for (int i = 0; i < 50 && !thread.isFinished; i++) {
      [NSThread sleepForTimeInterval:0.005];
    }
  }
  self.pacingThread = nil;
}

- (void)waitForNextVsync {
  pthread_mutex_lock(&_mutex);
  if (!_running || _paused) {
    pthread_mutex_unlock(&_mutex);
    return;
  }

  // If a vsync already fired while this frame was being prepared, consume it
  // immediately without stalling an extra refresh interval.
  if (_vsyncTick == _lastConsumedTick) {
    const uint64_t deadlineNs = SDL_GetTicksNS() + 50000000ULL; // 50 ms safety timeout
    while (_running && !_paused && _vsyncTick == _lastConsumedTick) {
      uint64_t nowNs = SDL_GetTicksNS();
      if (nowNs >= deadlineNs)
        break;
      uint64_t remNs = deadlineNs - nowNs;
      struct timespec rel;
      rel.tv_sec = (time_t)(remNs / 1000000000ULL);
      rel.tv_nsec = (long)(remNs % 1000000000ULL);
      int rc = pthread_cond_timedwait_relative_np(&_cond, &_mutex, &rel);
      if (rc != 0)
        break;
    }
  }
  _lastConsumedTick = _vsyncTick;
  pthread_mutex_unlock(&_mutex);
}

- (int)grantedDisplayHz {
  return atomic_load(&_grantedDisplayHz);
}

@end

// Global ANGLE state (single main game window on iOS).
static SDL_Window *gAngleWindow = NULL;
static SDL_MetalView gMetalView = NULL;
static EGLDisplay gEGLDisplay = EGL_NO_DISPLAY;
static EGLSurface gEGLSurface = EGL_NO_SURFACE;
static EGLContext gEGLContext = EGL_NO_CONTEXT;
static CMRDisplayLinkPacer *gPacer = nil;

static atomic_bool gAppBackgrounded = false;
static int gSwapInterval = 1;
static int gMaxScreenHz = 60;
static int gCurrentTargetHz = 0;

// Achieved swap-rate rolling timestamp window (populated on the render thread).
static uint64_t gSwapTimestampsNs[SWAP_WINDOW_CAPACITY];
static int gSwapWindowHead = 0;
static int gSwapWindowCount = 0;
static atomic_uint gSwapCadenceEpoch = 0;
static unsigned int gSwapObservedEpoch = 0;
static atomic_int gMeasuredSwapHz = 0;

static void ResetSwapWindow(void) {
  gSwapWindowHead = 0;
  gSwapWindowCount = 0;
}

static int QueryScreenMaxHz(void) {
  int maxHz = 60;
  @autoreleasepool {
    UIScreen *screen = nil;
    if (gMetalView) {
      UIView *view = (__bridge UIView *)gMetalView;
      screen = view.window.windowScene.screen;
    }
    if (!screen) {
      for (UIScene *scene in [UIApplication sharedApplication].connectedScenes) {
        if ([scene isKindOfClass:[UIWindowScene class]]) {
          screen = ((UIWindowScene *)scene).screen;
          if (screen)
            break;
        }
      }
    }
    if (screen && screen.maximumFramesPerSecond > 0) {
      maxHz = (int)screen.maximumFramesPerSecond;
    }
  }
  return maxHz;
}

static bool ChooseAngleConfig(EGLDisplay display, int samples,
                              EGLConfig *outConfig) {
  const EGLint configAttribs[] = {
      EGL_SURFACE_TYPE,
      EGL_WINDOW_BIT,
      EGL_RENDERABLE_TYPE,
      EGL_OPENGL_ES3_BIT,
      EGL_RED_SIZE,
      8,
      EGL_GREEN_SIZE,
      8,
      EGL_BLUE_SIZE,
      8,
      EGL_ALPHA_SIZE,
      8,
      EGL_DEPTH_SIZE,
      24,
      EGL_SAMPLE_BUFFERS,
      samples > 0 ? 1 : 0,
      EGL_SAMPLES,
      samples,
      EGL_NONE,
  };

  EGLint numConfigs = 0;
  if (!eglChooseConfig(display, configAttribs, outConfig, 1, &numConfigs) ||
      numConfigs < 1) {
    return false;
  }
  return true;
}

bool OGL_Context_ANGLE_Create(SDL_Window *window, int *inOutAntialiasingLevel) {
  if (!window) {
    SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                 "ANGLE: NULL SDL_Window passed to OGL_Context_ANGLE_Create");
    return false;
  }

  OGL_Context_ANGLE_Destroy();

  gAngleWindow = window;
  gCurrentTargetHz = 0;
  atomic_store(&gAppBackgrounded, false);
  unsigned int epoch = atomic_fetch_add(&gSwapCadenceEpoch, 1) + 1;
  gSwapObservedEpoch = epoch;
  ResetSwapWindow();
  atomic_store(&gMeasuredSwapHz, 0);

  gMetalView = SDL_Metal_CreateView(window);
  if (!gMetalView) {
    SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                 "ANGLE: SDL_Metal_CreateView failed: %s", SDL_GetError());
    OGL_Context_ANGLE_Destroy();
    return false;
  }

  void *rawLayer = SDL_Metal_GetLayer(gMetalView);
  if (!rawLayer) {
    SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                 "ANGLE: SDL_Metal_GetLayer failed: %s", SDL_GetError());
    OGL_Context_ANGLE_Destroy();
    return false;
  }

  @autoreleasepool {
    CAMetalLayer *metalLayer = (__bridge CAMetalLayer *)rawLayer;
    // Triple-buffering gives ProMotion 120 Hz smooth CPU/GPU overlap within 8.33 ms.
    metalLayer.maximumDrawableCount = 3;
  }

  const EGLAttrib displayAttribs[] = {
      EGL_PLATFORM_ANGLE_TYPE_ANGLE,
      EGL_PLATFORM_ANGLE_TYPE_METAL_ANGLE,
      EGL_NONE,
  };

  gEGLDisplay = eglGetPlatformDisplay(EGL_PLATFORM_ANGLE_ANGLE,
                                      EGL_DEFAULT_DISPLAY, displayAttribs);
  if (gEGLDisplay == EGL_NO_DISPLAY) {
    SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                 "ANGLE: eglGetPlatformDisplay(Metal) failed (0x%x)",
                 (unsigned)eglGetError());
    OGL_Context_ANGLE_Destroy();
    return false;
  }

  EGLint major = 0, minor = 0;
  if (!eglInitialize(gEGLDisplay, &major, &minor)) {
    SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                 "ANGLE: eglInitialize failed (0x%x)", (unsigned)eglGetError());
    OGL_Context_ANGLE_Destroy();
    return false;
  }

  if (!eglBindAPI(EGL_OPENGL_ES_API)) {
    SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                 "ANGLE: eglBindAPI(ES) failed (0x%x)",
                 (unsigned)eglGetError());
    OGL_Context_ANGLE_Destroy();
    return false;
  }

  int requestedLevel = inOutAntialiasingLevel ? *inOutAntialiasingLevel : 0;
  int requestedSamples = requestedLevel > 0 ? (1 << requestedLevel) : 0;
  int chosenLevel = requestedLevel;
  EGLConfig config = NULL;

  if (!ChooseAngleConfig(gEGLDisplay, requestedSamples, &config)) {
    // ANGLE Metal on iOS exposes {0, 4} MSAA configs. If the user asked for
    // >4x (e.g. 8x), try 4x before falling back to no MSAA.
    if (requestedSamples > 4 && ChooseAngleConfig(gEGLDisplay, 4, &config)) {
      chosenLevel = 2;
      SDL_Log("ANGLE: Falling back from %dx MSAA to 4x MSAA", requestedSamples);
    } else if (requestedSamples > 0 &&
               ChooseAngleConfig(gEGLDisplay, 0, &config)) {
      chosenLevel = 0;
      SDL_Log("ANGLE: Falling back from %dx MSAA to 0x MSAA", requestedSamples);
    } else {
      SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                   "ANGLE: eglChooseConfig failed for ES 3.0 (0x%x)",
                   (unsigned)eglGetError());
      OGL_Context_ANGLE_Destroy();
      return false;
    }
  }
  EGLint actualSamples = 0;
  if (eglGetConfigAttrib(gEGLDisplay, config, EGL_SAMPLES, &actualSamples)) {
    int actualLevel = 0;
    while (actualSamples > 1 && (1 << actualLevel) < actualSamples) {
      actualLevel++;
    }
    if (actualLevel != chosenLevel) {
      SDL_Log("ANGLE: Selected config provides %dx MSAA (requested %dx)",
              (int)actualSamples, requestedSamples);
      chosenLevel = actualLevel;
    }
  }
  if (inOutAntialiasingLevel)
    *inOutAntialiasingLevel = chosenLevel;

  gEGLSurface = eglCreateWindowSurface(
      gEGLDisplay, config, (EGLNativeWindowType)rawLayer, NULL);
  if (gEGLSurface == EGL_NO_SURFACE) {
    SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                 "ANGLE: eglCreateWindowSurface failed (0x%x)",
                 (unsigned)eglGetError());
    OGL_Context_ANGLE_Destroy();
    return false;
  }

  const EGLint contextAttribs[] = {
      EGL_CONTEXT_MAJOR_VERSION,
      3,
      EGL_CONTEXT_MINOR_VERSION,
      0,
      EGL_NONE,
  };
  gEGLContext = eglCreateContext(gEGLDisplay, config, EGL_NO_CONTEXT,
                                 contextAttribs);
  if (gEGLContext == EGL_NO_CONTEXT) {
    SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                 "ANGLE: eglCreateContext(ES 3.0) failed (0x%x)",
                 (unsigned)eglGetError());
    OGL_Context_ANGLE_Destroy();
    return false;
  }

  if (!eglMakeCurrent(gEGLDisplay, gEGLSurface, gEGLSurface, gEGLContext)) {
    SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                 "ANGLE: eglMakeCurrent failed (0x%x)",
                 (unsigned)eglGetError());
    OGL_Context_ANGLE_Destroy();
    return false;
  }

  eglSwapInterval(gEGLDisplay, gSwapInterval);

  gMaxScreenHz = QueryScreenMaxHz();
  gPacer = [[CMRDisplayLinkPacer alloc] initWithMaxScreenHz:gMaxScreenHz];
  [gPacer start];

  SDL_Log("ANGLE: Initialized EGL %d.%d on Metal (screen max %d Hz, MSAA level %d)",
          (int)major, (int)minor, gMaxScreenHz, chosenLevel);
  return true;
}

void OGL_Context_ANGLE_Destroy(void) {
  if (gPacer) {
    [gPacer stop];
    gPacer = nil;
  }

  if (gEGLDisplay != EGL_NO_DISPLAY) {
    eglMakeCurrent(gEGLDisplay, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    if (gEGLContext != EGL_NO_CONTEXT) {
      eglDestroyContext(gEGLDisplay, gEGLContext);
      gEGLContext = EGL_NO_CONTEXT;
    }
    if (gEGLSurface != EGL_NO_SURFACE) {
      eglDestroySurface(gEGLDisplay, gEGLSurface);
      gEGLSurface = EGL_NO_SURFACE;
    }
    eglTerminate(gEGLDisplay);
    gEGLDisplay = EGL_NO_DISPLAY;
  }

  if (gMetalView) {
    SDL_Metal_DestroyView(gMetalView);
    gMetalView = NULL;
  }

  gAngleWindow = NULL;
  gCurrentTargetHz = 0;
  atomic_store(&gAppBackgrounded, false);
}

bool OGL_Context_ANGLE_MakeCurrent(void) {
  if (gEGLDisplay == EGL_NO_DISPLAY || gEGLSurface == EGL_NO_SURFACE ||
      gEGLContext == EGL_NO_CONTEXT) {
    return false;
  }
  if (eglGetCurrentContext() == gEGLContext &&
      eglGetCurrentSurface(EGL_DRAW) == gEGLSurface) {
    return true;
  }
  return eglMakeCurrent(gEGLDisplay, gEGLSurface, gEGLSurface, gEGLContext) ==
         EGL_TRUE;
}

void OGL_Context_ANGLE_SetSwapInterval(int interval) {
  gSwapInterval = interval;
  if (gEGLDisplay != EGL_NO_DISPLAY) {
    eglSwapInterval(gEGLDisplay, interval);
  }
}

void OGL_Context_ANGLE_SwapWindow(void) {
  if (atomic_load(&gAppBackgrounded))
    return;
  if (gEGLDisplay == EGL_NO_DISPLAY || gEGLSurface == EGL_NO_SURFACE)
    return;

  unsigned int epoch = atomic_load(&gSwapCadenceEpoch);
  if (epoch != gSwapObservedEpoch) {
    gSwapObservedEpoch = epoch;
    ResetSwapWindow();
    atomic_store(&gMeasuredSwapHz, 0);
  }

  EGLBoolean swapped = eglSwapBuffers(gEGLDisplay, gEGLSurface);
  if (!swapped) {
    EGLint err = eglGetError();
    SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                "ANGLE: eglSwapBuffers failed (0x%x)", (unsigned)err);
  }

  if (gSwapInterval > 0 && gPacer && !atomic_load(&gAppBackgrounded)) {
    [gPacer waitForNextVsync];
  }

  if (!swapped) {
    ResetSwapWindow();
    return;
  }

  // Record successful swaps in a contiguous time window so recurring missed
  // refreshes lower the sustained rate instead of being hidden by a median.
  // Any gap > 100 ms (loading screen, pause, background) starts a fresh window.
  uint64_t nowNs = SDL_GetTicksNS();
  if (gSwapWindowCount > 0) {
    int prevIdx =
        (gSwapWindowHead + SWAP_WINDOW_CAPACITY - 1) % SWAP_WINDOW_CAPACITY;
    uint64_t prevNs = gSwapTimestampsNs[prevIdx];
    if (nowNs <= prevNs || (nowNs - prevNs) > 100000000ULL) {
      ResetSwapWindow();
    }
  }
  gSwapTimestampsNs[gSwapWindowHead] = nowNs;
  gSwapWindowHead = (gSwapWindowHead + 1) % SWAP_WINDOW_CAPACITY;
  if (gSwapWindowCount < SWAP_WINDOW_CAPACITY) {
    gSwapWindowCount++;
  }

  if (gSwapWindowCount >= 6) {
    int oldestIdx = (gSwapWindowHead + SWAP_WINDOW_CAPACITY - gSwapWindowCount) %
                    SWAP_WINDOW_CAPACITY;
    uint64_t oldestNs = gSwapTimestampsNs[oldestIdx];
    uint64_t spanNs = nowNs - oldestNs;
    if (spanNs >= 200000000ULL || gSwapWindowCount == SWAP_WINDOW_CAPACITY) {
      if (spanNs > 0 && atomic_load(&gSwapCadenceEpoch) == epoch) {
        int hz =
            (int)llround((double)(gSwapWindowCount - 1) * 1e9 / (double)spanNs);
        atomic_store(&gMeasuredSwapHz, hz);
      }
    }
  }
}

void OGL_Context_ANGLE_WillEnterBackground(void) {
  bool wasBackgrounded = atomic_exchange(&gAppBackgrounded, true);
  if (gPacer) {
    [gPacer setPaused:YES];
  }
  // Drain in-flight Metal command buffers synchronously once on the initial
  // background transition before iOS suspends background GPU execution.
  if (!wasBackgrounded && gEGLDisplay != EGL_NO_DISPLAY &&
      gEGLContext != EGL_NO_CONTEXT &&
      eglGetCurrentContext() == gEGLContext) {
    glFinish();
  }
}

void OGL_Context_ANGLE_DidEnterForeground(void) {
  atomic_fetch_add(&gSwapCadenceEpoch, 1);
  atomic_store(&gMeasuredSwapHz, 0);
  if (gPacer) {
    [gPacer invalidateCadence];
  }
  atomic_store(&gAppBackgrounded, false);
  if (gPacer) {
    [gPacer setPaused:NO];
  }
}

bool OGL_Context_ANGLE_IsBackgrounded(void) {
  return atomic_load(&gAppBackgrounded);
}

void OGL_Context_ANGLE_SetTargetFrameRate(int hz) {
  int normalized = hz > 0 ? hz : 0;
  if (normalized == gCurrentTargetHz)
    return;
  gCurrentTargetHz = normalized;
  atomic_fetch_add(&gSwapCadenceEpoch, 1);
  atomic_store(&gMeasuredSwapHz, 0);
  if (gPacer) {
    [gPacer setTargetHz:normalized];
  }
}

int OGL_Context_ANGLE_GetRefreshRate(void) {
  int displayMaxHz = gMaxScreenHz > 0 ? gMaxScreenHz : QueryScreenMaxHz();
  int displayLinkHz = gPacer ? [gPacer grantedDisplayHz] : 0;
  int measuredSwapHz = atomic_load(&gMeasuredSwapHz);
  return OGL_SelectAchievedRefreshRate(displayMaxHz, displayLinkHz,
                                       measuredSwapHz);
}

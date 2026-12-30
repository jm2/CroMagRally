//
// touch_controls.h
// Context-aware prehistoric touch overlay layout, direct-touch device filtering,
// and state machine (kept GL/window-free so unit tests exercise every path).
//

#pragma once

#include <SDL3/SDL.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TOUCH_MAX_FINGERS 10
#define TOUCH_MAX_LAYOUT_BUTTONS 12
#define TOUCH_SPRITE_CELL_SIZE 248.0f

typedef enum {
  kTouchOverlayMode_Auto = 0, // Hidden on boot; appears only on direct touchscreen press, hides on other devices
  kTouchOverlayMode_Off = 1,  // Racing overlay disabled; Menu-context direct touches stay enabled so touch-only devices cannot be stranded
  NUM_TOUCH_OVERLAY_MODES
} TouchOverlayMode;

typedef enum {
  kTouchRacingLayout_WheelStick = 0,    // Fixed carved granite wheel stick on bottom-left
  kTouchRacingLayout_FloatingStick = 1, // Floating stone wheel anchoring where left thumb touches
  kTouchRacingLayout_Arrows = 2,        // Wide chiseled flint Left / Right steering buttons
  NUM_TOUCH_RACING_LAYOUTS
} TouchRacingLayout;

typedef enum {
  kTouchOpacity_Low = 0,
  kTouchOpacity_Medium = 1,
  kTouchOpacity_High = 2,
  NUM_TOUCH_OPACITY_LEVELS
} TouchOpacityLevel;

typedef enum {
  kTouchScale_Small = 0,
  kTouchScale_Medium = 1,
  kTouchScale_Large = 2,
  NUM_TOUCH_SCALE_LEVELS
} TouchScaleLevel;

typedef enum {
  kTouchContext_Menu = 0,
  kTouchContext_Racing = 1,
} TouchContext;

typedef enum {
  kTouchControl_None = 0,
  kTouchControl_DirLeft,
  kTouchControl_DirRight,
  kTouchControl_DirUp,
  kTouchControl_DirDown,
  kTouchControl_MenuConfirm,
  kTouchControl_MenuBack,
  kTouchControl_Gas,
  kTouchControl_Reverse,
  kTouchControl_Brake,
  kTouchControl_ThrowForward,
  kTouchControl_ThrowBackward,
  kTouchControl_Pause,
  kTouchControl_Camera,
  kTouchControl_RearView,
  NUM_TOUCH_CONTROLS
} TouchControlId;

typedef struct {
  uint8_t overlayMode;  // TouchOverlayMode
  uint8_t racingLayout; // TouchRacingLayout
  bool autoGas;         // Auto-accelerate while racing unless Brake/Reverse is held
  uint8_t opacity;      // TouchOpacityLevel
  uint8_t scale;        // TouchScaleLevel
} TouchConfig;

// Safe-area insets as normalized fractions [0, 0.45] of the full window dimensions.
typedef struct {
  float left;
  float right;
  float top;
  float bottom;
} TouchSafeInsets;

typedef struct {
  TouchControlId control;
  int spriteId;
  float cx;
  float cy;
  float diameter;
  float hitRadius;
} TouchButtonSpec;

typedef struct {
  bool enabled;
  bool floating;
  float restX;
  float restY;
  float ringDiameter;
  float nubDiameter;
  float maxTravel;   // Visual nub travel radius inside the ring
  float inputTravel; // Thumb travel radius for 100% steering deflection (>= maxTravel)
  float claimRadius;
  float zoneMinX;
  float zoneMaxX;
  float zoneMinY;
  float zoneMaxY;
} TouchStickSpec;

typedef struct {
  TouchContext context;
  float logicalWidth;
  float logicalHeight;
  float safeLeft;
  float safeRight;
  float safeTop;
  float safeBottom;
  TouchStickSpec stick;
  int numButtons;
  TouchButtonSpec buttons[TOUCH_MAX_LAYOUT_BUTTONS];
} TouchLayout;

typedef struct {
  SDL_TouchID touchId;
  SDL_FingerID fingerId;
} TouchLiveFinger;

typedef struct {
  SDL_TouchID touchId;
  SDL_FingerID id;
  float normX;
  float normY;
  bool active;
  bool showOnly; // Finger revealed a hidden overlay; ignored for button hits until lifted
  int ghostFrames;
} TouchFingerSlot;

typedef struct {
  float steerX; // [-1, +1]
  bool gas;
  bool reverse;
  bool brake;
  bool throwForward;
  bool throwBackward;
  bool cameraMode;
  bool rearView;
  bool pause;
  bool uiUp;
  bool uiDown;
  bool uiLeft;
  bool uiRight;
  bool uiConfirm;
  bool uiBack;
} TouchOutputState;

typedef struct {
  bool visible;
  bool freshTapPending;
  bool stickFingerActive;
  SDL_TouchID stickTouchId;
  SDL_FingerID stickFingerId;
  float stickAnchorX;
  float stickAnchorY;
  float stickX;
  float stickY;
  float mouseMotionAccum;
  TouchContext lastContext;
  TouchFingerSlot fingers[TOUCH_MAX_FINGERS];
  bool controlPressed[NUM_TOUCH_CONTROLS];
  bool latchedControlPressed[NUM_TOUCH_CONTROLS];
  TouchOutputState output;
} TouchControllerState;

void TouchControls_Reset(TouchControllerState *state);
void TouchControls_ClearFingers(TouchControllerState *state);
void TouchControls_Hide(TouchControllerState *state);

// Returns true ONLY for authentic direct touchscreens (rejecting mouse/pen
// synthesized touch, indirect trackpads, Steam Controller / DualSense pads, etc.).
bool TouchControls_IsDirectTouchDeviceAllowed(SDL_TouchID touchID,
                                              SDL_TouchDeviceType deviceType,
                                              const char *deviceName);

float TouchControls_GetOpacityAlpha(uint8_t opacityLevel, bool pressed);
float TouchControls_GetScaleMultiplier(uint8_t scaleLevel);

// Default overlay scale: Large on phones, Medium on tablets/Chromebooks/laptops.
uint8_t TouchControls_ResolveDefaultScale(bool isMobilePlatform,
                                          bool isTabletOrDesktopFormFactor);
uint8_t TouchControls_GetDefaultScale(void);

// Compute exact logical coordinates for every control in the given context.
// Both rendering and hit-testing consume this exact layout (zero drift).
void TouchControls_ComputeLayout(float logicalWidth, float logicalHeight,
                                 const TouchSafeInsets *insets,
                                 TouchContext context,
                                 const TouchConfig *config,
                                 TouchLayout *outLayout);

// Handle direct touchscreen finger down. Activates overlay if mode == Auto and
// device is allowed. Returns true if the event was accepted as a direct touch.
bool TouchControls_HandleFingerDown(TouchControllerState *state,
                                    const TouchConfig *config,
                                    const TouchLayout *layout,
                                    SDL_TouchID touchID,
                                    SDL_TouchDeviceType deviceType,
                                    const char *deviceName,
                                    SDL_FingerID fingerID, float normX,
                                    float normY);

// Handle finger motion for already-tracked fingers only (NEVER activates overlay).
void TouchControls_HandleFingerMotion(TouchControllerState *state,
                                      const TouchLayout *layout,
                                      SDL_TouchID touchID,
                                      SDL_TouchDeviceType deviceType,
                                      const char *deviceName,
                                      SDL_FingerID fingerID, float normX,
                                      float normY);

void TouchControls_HandleFingerUp(TouchControllerState *state,
                                  SDL_TouchID touchID,
                                  SDL_FingerID fingerID);

// Hide immediately on keyboard, physical gamepad, or real mouse click/wheel.
void TouchControls_HandleOtherDeviceInput(TouchControllerState *state);

// Accumulate real (non-touch-emulated) mouse motion and hide once intentional.
void TouchControls_HandleMouseMotion(TouchControllerState *state, float dx,
                                     float dy);

// Drop ghost fingers absent from SDL's live finger list for > maxGhostFrames.
void TouchControls_PruneMissingFingers(TouchControllerState *state,
                                       const TouchLiveFinger *liveFingers,
                                       int numLiveFingers, int maxGhostFrames);

// Clear held fingers when the layout switches between Menu and Racing while the overlay is
// visible, so a held racing button can't confirm or cancel a newly opened menu. Call it each
// frame after the layout refresh and before that frame's touch events, so a tap on the new
// layout in the same frame survives. Evaluate calls it too, for a switch later in the frame.
void TouchControls_SyncContext(TouchControllerState *state,
                               const TouchLayout *layout);

// Evaluate active fingers against the current layout to produce output state.
void TouchControls_Evaluate(TouchControllerState *state,
                            const TouchConfig *config,
                            const TouchLayout *layout);

// Consume a pending direct-touch tap (used to dismiss splash/attract demo).
bool TouchControls_ConsumeFreshTap(TouchControllerState *state);

#ifdef __cplusplus
}
#endif

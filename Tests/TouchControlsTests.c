//
// TouchControlsTests.c
// Unit tests for TouchControls.c: direct-touch device filtering (Chromebook,
// trackpad, Steam Controller, DualSense, mouse/pen), activation/hiding rules,
// Menu vs Racing context layouts, Floating/Fixed/Arrows steering, Auto-Gas,
// and exact visual-to-hitbox alignment across aspect ratios and safe areas.
//

#include "touch_controls.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#define CHECK(cond)                                                            \
  do {                                                                         \
    if (!(cond)) {                                                             \
      fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);          \
      exit(1);                                                                 \
    }                                                                          \
  } while (0)

static const TouchButtonSpec *FindButton(const TouchLayout *layout,
                                         TouchControlId ctrl) {
  for (int i = 0; i < layout->numButtons; i++) {
    if (layout->buttons[i].control == ctrl)
      return &layout->buttons[i];
  }
  return NULL;
}

static void TestDeviceFiltering(void) {
  // Authentic direct touchscreens are allowed (including Wayland wl_touch and
  // 2-in-1 Wacom combo finger digitizers such as ThinkPad X1 Yoga).
  CHECK(TouchControls_IsDirectTouchDeviceAllowed(1, SDL_TOUCH_DEVICE_DIRECT, ""));
  CHECK(TouchControls_IsDirectTouchDeviceAllowed(2, SDL_TOUCH_DEVICE_DIRECT, NULL));
  CHECK(TouchControls_IsDirectTouchDeviceAllowed(
      3, SDL_TOUCH_DEVICE_DIRECT, "ELAN Touchscreen"));
  CHECK(TouchControls_IsDirectTouchDeviceAllowed(
      4, SDL_TOUCH_DEVICE_DIRECT, "Goodix Capacitive TouchScreen"));
  CHECK(TouchControls_IsDirectTouchDeviceAllowed(
      40, SDL_TOUCH_DEVICE_DIRECT, "Virtual core touch (seat0)"));
  CHECK(TouchControls_IsDirectTouchDeviceAllowed(
      41, SDL_TOUCH_DEVICE_DIRECT, "xwayland-touch:10"));
  CHECK(TouchControls_IsDirectTouchDeviceAllowed(
      42, SDL_TOUCH_DEVICE_DIRECT, "Wacom HID 5266 Finger"));
  CHECK(TouchControls_IsDirectTouchDeviceAllowed(
      43, SDL_TOUCH_DEVICE_DIRECT, "Wacom Pen and multitouch sensor Finger"));
  CHECK(TouchControls_IsDirectTouchDeviceAllowed(
      44, SDL_TOUCH_DEVICE_DIRECT, "touch"));
  CHECK(TouchControls_IsDirectTouchDeviceAllowed(
      45, SDL_TOUCH_DEVICE_DIRECT, "eGalax Inc. USB TouchController"));
  CHECK(TouchControls_IsDirectTouchDeviceAllowed(
      46, SDL_TOUCH_DEVICE_DIRECT, "SiS HID Touch Controller"));
  CHECK(TouchControls_IsDirectTouchDeviceAllowed(
      47, SDL_TOUCH_DEVICE_DIRECT, "Atmel maXTouch Controller"));

  // Invalid / mouse / pen synthetic touch IDs rejected
  CHECK(!TouchControls_IsDirectTouchDeviceAllowed(0, SDL_TOUCH_DEVICE_DIRECT, ""));
  CHECK(!TouchControls_IsDirectTouchDeviceAllowed(
      SDL_MOUSE_TOUCHID, SDL_TOUCH_DEVICE_DIRECT, "mouse_input"));
  CHECK(!TouchControls_IsDirectTouchDeviceAllowed(
      SDL_PEN_TOUCHID, SDL_TOUCH_DEVICE_DIRECT, "pen_input"));

  // Indirect surfaces rejected (MacBook/laptop/Chromebook/iPad trackpads, controller pads)
  CHECK(!TouchControls_IsDirectTouchDeviceAllowed(
      5, SDL_TOUCH_DEVICE_INDIRECT_ABSOLUTE, ""));
  CHECK(!TouchControls_IsDirectTouchDeviceAllowed(
      6, SDL_TOUCH_DEVICE_INDIRECT_RELATIVE, ""));
  CHECK(!TouchControls_IsDirectTouchDeviceAllowed(
      7, SDL_TOUCH_DEVICE_INVALID, ""));

  // External controller / trackpad / pen names rejected even if misreported as DIRECT
  CHECK(!TouchControls_IsDirectTouchDeviceAllowed(
      10, SDL_TOUCH_DEVICE_DIRECT, "Valve Steam Controller"));
  CHECK(!TouchControls_IsDirectTouchDeviceAllowed(
      11, SDL_TOUCH_DEVICE_DIRECT, "Sony Interactive Entertainment DualSense Touchpad"));
  CHECK(!TouchControls_IsDirectTouchDeviceAllowed(
      12, SDL_TOUCH_DEVICE_DIRECT, "PlayStation DualShock 4 Touchpad"));
  CHECK(!TouchControls_IsDirectTouchDeviceAllowed(
      13, SDL_TOUCH_DEVICE_DIRECT, "ELAN1200 Chromebook Touchpad"));
  CHECK(!TouchControls_IsDirectTouchDeviceAllowed(
      14, SDL_TOUCH_DEVICE_DIRECT, "Apple Internal Keyboard / Trackpad"));
  CHECK(!TouchControls_IsDirectTouchDeviceAllowed(
      15, SDL_TOUCH_DEVICE_DIRECT, "Wacom Intuos Pen"));
  CHECK(!TouchControls_IsDirectTouchDeviceAllowed(
      16, SDL_TOUCH_DEVICE_DIRECT, "HID Stylus"));
  CHECK(!TouchControls_IsDirectTouchDeviceAllowed(
      17, SDL_TOUCH_DEVICE_DIRECT, "pen"));
  CHECK(!TouchControls_IsDirectTouchDeviceAllowed(
      18, SDL_TOUCH_DEVICE_DIRECT, "Wacom HID 5266 Pen"));
  CHECK(!TouchControls_IsDirectTouchDeviceAllowed(
      19, SDL_TOUCH_DEVICE_DIRECT, "Wacom Pen and multitouch sensor Pen"));
  CHECK(!TouchControls_IsDirectTouchDeviceAllowed(
      20, SDL_TOUCH_DEVICE_DIRECT, "Sony Wireless Controller"));
  CHECK(!TouchControls_IsDirectTouchDeviceAllowed(
      21, SDL_TOUCH_DEVICE_DIRECT, "Nintendo Switch Pro Controller"));
}

static void TestActivationAndHiding(void) {
  TouchControllerState state;
  TouchControls_Reset(&state);
  TouchConfig cfg = {
      .overlayMode = kTouchOverlayMode_Auto,
      .racingLayout = kTouchRacingLayout_WheelStick,
      .autoGas = false,
      .opacity = kTouchOpacity_Medium,
      .scale = kTouchScale_Medium,
  };
  TouchSafeInsets insets = {0, 0, 0, 0};
  TouchLayout layout;
  TouchControls_ComputeLayout(854.0f, 480.0f, &insets, kTouchContext_Menu, &cfg,
                              &layout);

  // Hidden on boot
  CHECK(!state.visible);
  CHECK(!TouchControls_ConsumeFreshTap(&state));

  // Motion alone MUST NOT activate overlay
  TouchControls_HandleFingerMotion(&state, &layout, 1, SDL_TOUCH_DEVICE_DIRECT,
                                   "", 100, 0.5f, 0.5f);
  CHECK(!state.visible);

  // Indirect trackpad or Steam Controller FINGER_DOWN MUST NOT activate overlay
  CHECK(!TouchControls_HandleFingerDown(&state, &cfg, &layout, 2,
                                        SDL_TOUCH_DEVICE_INDIRECT_RELATIVE, "",
                                        101, 0.5f, 0.5f));
  CHECK(!state.visible);
  CHECK(!TouchControls_HandleFingerDown(&state, &cfg, &layout, 3,
                                        SDL_TOUCH_DEVICE_DIRECT,
                                        "Steam Controller", 102, 0.5f, 0.5f));
  CHECK(!state.visible);

  // Authentic direct touchscreen FINGER_DOWN activates overlay and marks fresh tap
  CHECK(TouchControls_HandleFingerDown(&state, &cfg, &layout, 1,
                                       SDL_TOUCH_DEVICE_DIRECT, "", 200, 0.5f,
                                       0.5f));
  CHECK(state.visible);
  CHECK(TouchControls_ConsumeFreshTap(&state));
  CHECK(!TouchControls_ConsumeFreshTap(&state));

  // Small mouse jitter (< 10px) does not hide, real mouse movement hides
  TouchControls_HandleMouseMotion(&state, 2.0f, 1.0f);
  CHECK(state.visible);
  TouchControls_HandleMouseMotion(&state, 12.0f, 0.0f);
  CHECK(!state.visible);

  // Re-activate, then hide on keyboard / gamepad
  CHECK(TouchControls_HandleFingerDown(&state, &cfg, &layout, 1,
                                       SDL_TOUCH_DEVICE_DIRECT, "", 201, 0.5f,
                                       0.5f));
  CHECK(state.visible);
  TouchControls_HandleOtherDeviceInput(&state);
  CHECK(!state.visible);

  // Activating touch on a hidden Menu overlay is show-only for buttons:
  // tapping directly on Confirm reveals the overlay and sets freshTapPending,
  // without pressing Confirm (even while held or slid onto Back) until lifted.
  const TouchButtonSpec *okBtn = FindButton(&layout, kTouchControl_MenuConfirm);
  const TouchButtonSpec *backBtn = FindButton(&layout, kTouchControl_MenuBack);
  CHECK(okBtn != NULL && backBtn != NULL);
  float okX = okBtn->cx / layout.logicalWidth + 0.5f;
  float okY = okBtn->cy / layout.logicalHeight + 0.5f;
  float backX = backBtn->cx / layout.logicalWidth + 0.5f;
  float backY = backBtn->cy / layout.logicalHeight + 0.5f;
  CHECK(TouchControls_HandleFingerDown(&state, &cfg, &layout, 1,
                                       SDL_TOUCH_DEVICE_DIRECT, "", 202, okX,
                                       okY));
  CHECK(state.visible);
  CHECK(TouchControls_ConsumeFreshTap(&state));
  TouchControls_Evaluate(&state, &cfg, &layout);
  CHECK(!state.output.uiConfirm);
  CHECK(!state.output.uiBack);
  // Sliding the same show-only finger onto Back still must not press it
  TouchControls_HandleFingerMotion(&state, &layout, 1, SDL_TOUCH_DEVICE_DIRECT,
                                   "", 202, backX, backY);
  TouchControls_Evaluate(&state, &cfg, &layout);
  CHECK(!state.output.uiBack);
  // Lifting and tapping Confirm once visible DOES register
  TouchControls_HandleFingerUp(&state, 1, 202);
  TouchControls_Evaluate(&state, &cfg, &layout);
  CHECK(!state.output.uiConfirm);
  CHECK(TouchControls_HandleFingerDown(&state, &cfg, &layout, 1,
                                       SDL_TOUCH_DEVICE_DIRECT, "", 203, okX,
                                       okY));
  TouchControls_Evaluate(&state, &cfg, &layout);
  CHECK(state.output.uiConfirm);
  TouchControls_HandleFingerUp(&state, 1, 203);

  // Same show-only guard in Racing: revealing touch over Gas does not press Gas,
  // while revealing touch directly on the WheelStick claims & steers immediately.
  TouchLayout raceLayout;
  TouchControls_ComputeLayout(854.0f, 480.0f, &insets, kTouchContext_Racing,
                              &cfg, &raceLayout);
  TouchControls_Hide(&state);
  const TouchButtonSpec *gasBtn = FindButton(&raceLayout, kTouchControl_Gas);
  CHECK(gasBtn != NULL);
  float gasX = gasBtn->cx / raceLayout.logicalWidth + 0.5f;
  float gasY = gasBtn->cy / raceLayout.logicalHeight + 0.5f;
  CHECK(TouchControls_HandleFingerDown(&state, &cfg, &raceLayout, 1,
                                       SDL_TOUCH_DEVICE_DIRECT, "", 204, gasX,
                                       gasY));
  CHECK(state.visible);
  TouchControls_Evaluate(&state, &cfg, &raceLayout);
  CHECK(!state.output.gas);
  TouchControls_HandleFingerUp(&state, 1, 204);

  TouchControls_Hide(&state);
  float stickX = raceLayout.stick.restX / raceLayout.logicalWidth + 0.5f;
  float stickY = raceLayout.stick.restY / raceLayout.logicalHeight + 0.5f;
  CHECK(TouchControls_HandleFingerDown(&state, &cfg, &raceLayout, 1,
                                       SDL_TOUCH_DEVICE_DIRECT, "", 205, stickX,
                                       stickY));
  CHECK(state.visible);
  CHECK(state.stickFingerActive);
  TouchControls_HandleFingerMotion(&state, &raceLayout, 1,
                                   SDL_TOUCH_DEVICE_DIRECT, "", 205,
                                   stickX + 0.25f, stickY);
  TouchControls_Evaluate(&state, &cfg, &raceLayout);
  CHECK(state.output.steerX > 0.99f);
  TouchControls_HandleFingerUp(&state, 1, 205);

  // Mode OFF suppresses the Racing overlay, while keeping Menu-context direct
  // touches active so touch-only phones/tablets are never stranded in menus.
  TouchControls_Hide(&state);
  cfg.overlayMode = kTouchOverlayMode_Off;
  CHECK(!TouchControls_HandleFingerDown(&state, &cfg, &raceLayout, 1,
                                        SDL_TOUCH_DEVICE_DIRECT, "", 206, 0.5f,
                                        0.5f));
  CHECK(!state.visible);
  CHECK(!TouchControls_ConsumeFreshTap(&state));

  // Direct touch in Menu context still reveals the Menu overlay and sets fresh tap
  CHECK(TouchControls_HandleFingerDown(&state, &cfg, &layout, 1,
                                       SDL_TOUCH_DEVICE_DIRECT, "", 207, 0.5f,
                                       0.5f));
  CHECK(state.visible);
  CHECK(TouchControls_ConsumeFreshTap(&state));
  TouchControls_HandleFingerUp(&state, 1, 207);
  // Second tap on Menu Confirm navigates normally even with overlayMode == Off
  CHECK(TouchControls_HandleFingerDown(&state, &cfg, &layout, 1,
                                       SDL_TOUCH_DEVICE_DIRECT, "", 208, okX,
                                       okY));
  TouchControls_Evaluate(&state, &cfg, &layout);
  CHECK(state.visible);
  CHECK(state.output.uiConfirm);
  // Entering Racing while Off immediately hides the overlay and clears outputs
  TouchControls_Evaluate(&state, &cfg, &raceLayout);
  CHECK(!state.visible);
  CHECK(!state.output.uiConfirm);
  CHECK(!state.output.gas);
}

static void TestMenuAndRacingContexts(void) {
  TouchControllerState state;
  TouchControls_Reset(&state);
  TouchConfig cfg = {
      .overlayMode = kTouchOverlayMode_Auto,
      .racingLayout = kTouchRacingLayout_WheelStick,
      .autoGas = false,
      .opacity = kTouchOpacity_Medium,
      .scale = kTouchScale_Medium,
  };
  TouchSafeInsets insets = {0.04f, 0.04f, 0.0f, 0.05f}; // iPhone notch + home bar
  TouchLayout menuLayout, raceLayout;
  TouchControls_ComputeLayout(1040.0f, 480.0f, &insets, kTouchContext_Menu,
                              &cfg, &menuLayout);
  TouchControls_ComputeLayout(1040.0f, 480.0f, &insets, kTouchContext_Racing,
                              &cfg, &raceLayout);

  // Menu has D-Pad + leveled, equal-sized OK & Back, no stick or racing controls
  CHECK(!menuLayout.stick.enabled);
  CHECK(FindButton(&menuLayout, kTouchControl_DirUp) != NULL);
  CHECK(FindButton(&menuLayout, kTouchControl_DirDown) != NULL);
  CHECK(FindButton(&menuLayout, kTouchControl_DirLeft) != NULL);
  CHECK(FindButton(&menuLayout, kTouchControl_DirRight) != NULL);
  const TouchButtonSpec *okBtn = FindButton(&menuLayout, kTouchControl_MenuConfirm);
  const TouchButtonSpec *backBtn = FindButton(&menuLayout, kTouchControl_MenuBack);
  CHECK(okBtn != NULL && backBtn != NULL);
  CHECK(fabsf(okBtn->diameter - backBtn->diameter) < 0.01f);
  CHECK(fabsf(okBtn->cy - backBtn->cy) < 0.01f);
  CHECK(backBtn->cx < okBtn->cx);
  CHECK(FindButton(&menuLayout, kTouchControl_Gas) == NULL);

  // Default scale resolves to Large on phones and Medium on tablets/laptops
  CHECK(TouchControls_ResolveDefaultScale(true, false) == kTouchScale_Large);
  CHECK(TouchControls_ResolveDefaultScale(true, true) == kTouchScale_Medium);
  CHECK(TouchControls_ResolveDefaultScale(false, true) == kTouchScale_Medium);
  CHECK(TouchControls_ResolveDefaultScale(false, false) == kTouchScale_Medium);

  // No two menu buttons overlap visually
  for (int i = 0; i < menuLayout.numButtons; i++) {
    for (int j = i + 1; j < menuLayout.numButtons; j++) {
      float dx = menuLayout.buttons[i].cx - menuLayout.buttons[j].cx;
      float dy = menuLayout.buttons[i].cy - menuLayout.buttons[j].cy;
      float dist = sqrtf(dx * dx + dy * dy);
      float minDist =
          0.5f * (menuLayout.buttons[i].diameter + menuLayout.buttons[j].diameter);
      CHECK(dist >= minDist - 1.0f);
    }
  }

  // Reveal overlay first (the activating tap is show-only for buttons)
  CHECK(TouchControls_HandleFingerDown(&state, &cfg, &menuLayout, 1,
                                       SDL_TOUCH_DEVICE_DIRECT, "", 90, 0.5f,
                                       0.5f));
  TouchControls_HandleFingerUp(&state, 1, 90);
  TouchControls_Evaluate(&state, &cfg, &menuLayout);
  CHECK(state.visible);

  // Exact hitbox alignment: touching OK's exact rendered center triggers uiConfirm
  float okNormX = okBtn->cx / menuLayout.logicalWidth + 0.5f;
  float okNormY = okBtn->cy / menuLayout.logicalHeight + 0.5f;
  CHECK(TouchControls_HandleFingerDown(&state, &cfg, &menuLayout, 1,
                                       SDL_TOUCH_DEVICE_DIRECT, "", 1, okNormX,
                                       okNormY));
  TouchControls_Evaluate(&state, &cfg, &menuLayout);
  CHECK(state.output.uiConfirm);
  CHECK(!state.output.uiBack);

  // Switching context from Menu -> Racing clears held fingers (no bleed-through)
  TouchControls_Evaluate(&state, &cfg, &raceLayout);
  CHECK(state.visible);
  CHECK(!state.output.uiConfirm);
  CHECK(!state.output.gas);

  // Racing WheelStick has stick + Gas/Brake/Reverse/ThrowFwd/ThrowBack/Pause/Camera/RearView
  CHECK(raceLayout.stick.enabled && !raceLayout.stick.floating);
  CHECK(raceLayout.stick.inputTravel > raceLayout.stick.maxTravel);
  const TouchButtonSpec *gasBtn = FindButton(&raceLayout, kTouchControl_Gas);
  const TouchButtonSpec *revBtn = FindButton(&raceLayout, kTouchControl_Reverse);
  const TouchButtonSpec *brkBtn = FindButton(&raceLayout, kTouchControl_Brake);
  const TouchButtonSpec *pauseBtn = FindButton(&raceLayout, kTouchControl_Pause);
  const TouchButtonSpec *rearBtn = FindButton(&raceLayout, kTouchControl_RearView);
  const TouchButtonSpec *camBtn = FindButton(&raceLayout, kTouchControl_Camera);
  CHECK(gasBtn != NULL && revBtn != NULL && brkBtn != NULL);
  CHECK(fabsf(revBtn->diameter - gasBtn->diameter) < 0.01f);
  CHECK(fabsf(revBtn->cy - gasBtn->cy) < 0.01f);
  CHECK(revBtn->cx < gasBtn->cx && brkBtn->cx < revBtn->cx);
  CHECK(FindButton(&raceLayout, kTouchControl_ThrowForward) != NULL);
  CHECK(FindButton(&raceLayout, kTouchControl_ThrowBackward) != NULL);
  CHECK(pauseBtn != NULL && rearBtn != NULL && camBtn != NULL);
  // Top-right utility buttons are generously sized, tucked near the corner,
  // and spaced far enough apart that their hitboxes never overlap.
  CHECK(pauseBtn->diameter >= 55.0f && rearBtn->diameter >= 53.0f &&
        camBtn->diameter >= 53.0f);
  CHECK(pauseBtn->cy - pauseBtn->diameter * 0.5f <= raceLayout.safeTop + 2.0f);
  CHECK(pauseBtn->cx - rearBtn->cx > pauseBtn->hitRadius + rearBtn->hitRadius);
  CHECK(rearBtn->cx - camBtn->cx > rearBtn->hitRadius + camBtn->hitRadius);

  // No two racing buttons overlap visually
  for (int i = 0; i < raceLayout.numButtons; i++) {
    for (int j = i + 1; j < raceLayout.numButtons; j++) {
      float dx = raceLayout.buttons[i].cx - raceLayout.buttons[j].cx;
      float dy = raceLayout.buttons[i].cy - raceLayout.buttons[j].cy;
      float dist = sqrtf(dx * dx + dy * dy);
      float minDist =
          0.5f * (raceLayout.buttons[i].diameter + raceLayout.buttons[j].diameter);
      CHECK(dist >= minDist - 1.0f);
    }
  }

  // Stick sensitivity curve: calm deadzone near center, progressive mild steering
  // at partial deflection, and full lock when dragged past inputTravel/claimRadius.
  float stickNormX = raceLayout.stick.restX / raceLayout.logicalWidth + 0.5f;
  float stickNormY = raceLayout.stick.restY / raceLayout.logicalHeight + 0.5f;
  CHECK(TouchControls_HandleFingerDown(&state, &cfg, &raceLayout, 1,
                                       SDL_TOUCH_DEVICE_DIRECT, "", 10,
                                       stickNormX, stickNormY));
  // Tiny 10% deflection stays cleanly inside the deadzone
  float tinyDx = (raceLayout.stick.inputTravel * 0.10f) / raceLayout.logicalWidth;
  TouchControls_HandleFingerMotion(&state, &raceLayout, 1,
                                   SDL_TOUCH_DEVICE_DIRECT, "", 10,
                                   stickNormX + tinyDx, stickNormY);
  TouchControls_Evaluate(&state, &cfg, &raceLayout);
  CHECK(fabsf(state.output.steerX) < 0.001f);
  // Moderate 40% deflection produces gentle progressive steering (< 0.30)
  float midDx = (raceLayout.stick.inputTravel * 0.40f) / raceLayout.logicalWidth;
  TouchControls_HandleFingerMotion(&state, &raceLayout, 1,
                                   SDL_TOUCH_DEVICE_DIRECT, "", 10,
                                   stickNormX + midDx, stickNormY);
  TouchControls_Evaluate(&state, &cfg, &raceLayout);
  CHECK(state.output.steerX > 0.05f && state.output.steerX < 0.30f);
  // Dragging past claimRadius still holds ownership and reaches full lock
  TouchControls_HandleFingerMotion(&state, &raceLayout, 1,
                                   SDL_TOUCH_DEVICE_DIRECT, "", 10,
                                   stickNormX + 0.25f, stickNormY);
  TouchControls_Evaluate(&state, &cfg, &raceLayout);
  CHECK(state.stickFingerActive);
  CHECK(state.output.steerX > 0.99f);
  TouchControls_HandleFingerUp(&state, 1, 10);
  TouchControls_Evaluate(&state, &cfg, &raceLayout);
  CHECK(!state.stickFingerActive);
  CHECK(fabsf(state.output.steerX) < 0.001f);

  // Full left lock on fixed WheelStick must be comfortably reachable at Large
  // scale with zero left inset (drag to 16 units from the left screen edge).
  TouchConfig largeCfg = cfg;
  largeCfg.scale = kTouchScale_Large;
  TouchSafeInsets zeroInsets = {0, 0, 0, 0};
  const float testWidths[] = {1067.0f, 854.0f, 640.0f};
  for (int wIdx = 0; wIdx < 3; wIdx++) {
    TouchLayout largeRace;
    TouchControls_ComputeLayout(testWidths[wIdx], 480.0f, &zeroInsets,
                                kTouchContext_Racing, &largeCfg, &largeRace);
    float sx = largeRace.stick.restX / largeRace.logicalWidth + 0.5f;
    float sy = largeRace.stick.restY / largeRace.logicalHeight + 0.5f;
    float leftEdge16NormX = 16.0f / largeRace.logicalWidth;
    CHECK(TouchControls_HandleFingerDown(&state, &largeCfg, &largeRace, 1,
                                         SDL_TOUCH_DEVICE_DIRECT, "",
                                         (SDL_FingerID)(20 + wIdx), sx, sy));
    TouchControls_HandleFingerMotion(&state, &largeRace, 1,
                                     SDL_TOUCH_DEVICE_DIRECT, "",
                                     (SDL_FingerID)(20 + wIdx), leftEdge16NormX,
                                     sy);
    TouchControls_Evaluate(&state, &largeCfg, &largeRace);
    CHECK(state.stickFingerActive);
    CHECK(state.output.steerX < -0.99f);
    TouchControls_HandleFingerUp(&state, 1, (SDL_FingerID)(20 + wIdx));
    TouchControls_Evaluate(&state, &largeCfg, &largeRace);
  }
}

static void TestFloatingStickArrowsAndAutoGas(void) {
  TouchControllerState state;
  TouchControls_Reset(&state);
  TouchSafeInsets insets = {0, 0, 0, 0};

  // Floating stick anchors at touchdown point in left zone
  TouchConfig floatCfg = {
      .overlayMode = kTouchOverlayMode_Auto,
      .racingLayout = kTouchRacingLayout_FloatingStick,
      .autoGas = true,
      .opacity = kTouchOpacity_High,
      .scale = kTouchScale_Medium,
  };
  TouchLayout layout;
  TouchControls_ComputeLayout(854.0f, 480.0f, &insets, kTouchContext_Racing,
                              &floatCfg, &layout);
  CHECK(layout.stick.enabled && layout.stick.floating);
  CHECK(FindButton(&layout, kTouchControl_Gas) == NULL); // Auto-Gas hides manual Gas

  CHECK(TouchControls_HandleFingerDown(&state, &floatCfg, &layout, 1,
                                       SDL_TOUCH_DEVICE_DIRECT, "", 50, 0.22f,
                                       0.65f));
  TouchControls_Evaluate(&state, &floatCfg, &layout);
  CHECK(state.stickFingerActive);
  CHECK(fabsf(state.output.steerX) < 0.01f);
  CHECK(state.output.gas); // Auto-Gas active while racing

  // Drag left from touchdown anchor -> full left steer
  TouchControls_HandleFingerMotion(&state, &layout, 1, SDL_TOUCH_DEVICE_DIRECT,
                                   "", 50, 0.12f, 0.65f);
  TouchControls_Evaluate(&state, &floatCfg, &layout);
  CHECK(state.output.steerX < -0.95f);

  // Holding Brake overrides Auto-Gas cleanly
  const TouchButtonSpec *brakeBtn = FindButton(&layout, kTouchControl_Brake);
  CHECK(brakeBtn != NULL);
  float bx = brakeBtn->cx / layout.logicalWidth + 0.5f;
  float by = brakeBtn->cy / layout.logicalHeight + 0.5f;
  CHECK(TouchControls_HandleFingerDown(&state, &floatCfg, &layout, 1,
                                       SDL_TOUCH_DEVICE_DIRECT, "", 51, bx, by));
  TouchControls_Evaluate(&state, &floatCfg, &layout);
  CHECK(state.output.brake);
  CHECK(!state.output.gas);

  // Arrows layout: Left and Right steering buttons
  TouchConfig arrowCfg = floatCfg;
  arrowCfg.racingLayout = kTouchRacingLayout_Arrows;
  arrowCfg.autoGas = false;
  TouchControls_Reset(&state);
  TouchControls_ComputeLayout(854.0f, 480.0f, &insets, kTouchContext_Racing,
                              &arrowCfg, &layout);
  CHECK(!layout.stick.enabled);
  const TouchButtonSpec *leftBtn = FindButton(&layout, kTouchControl_DirLeft);
  const TouchButtonSpec *rightBtn = FindButton(&layout, kTouchControl_DirRight);
  CHECK(leftBtn != NULL && rightBtn != NULL);

  // Reveal overlay before tapping arrow buttons
  CHECK(TouchControls_HandleFingerDown(&state, &arrowCfg, &layout, 1,
                                       SDL_TOUCH_DEVICE_DIRECT, "", 59, 0.5f,
                                       0.5f));
  TouchControls_HandleFingerUp(&state, 1, 59);
  TouchControls_Evaluate(&state, &arrowCfg, &layout);

  float lx = leftBtn->cx / layout.logicalWidth + 0.5f;
  float ly = leftBtn->cy / layout.logicalHeight + 0.5f;
  CHECK(TouchControls_HandleFingerDown(&state, &arrowCfg, &layout, 1,
                                       SDL_TOUCH_DEVICE_DIRECT, "", 60, lx, ly));
  TouchControls_Evaluate(&state, &arrowCfg, &layout);
  CHECK(state.output.steerX < -0.99f);

  // Slide same finger seamlessly to Right arrow without lifting
  float rx = rightBtn->cx / layout.logicalWidth + 0.5f;
  float ry = rightBtn->cy / layout.logicalHeight + 0.5f;
  TouchControls_HandleFingerMotion(&state, &layout, 1, SDL_TOUCH_DEVICE_DIRECT,
                                   "", 60, rx, ry);
  TouchControls_Evaluate(&state, &arrowCfg, &layout);
  CHECK(state.output.steerX > 0.99f);
}

static void TestSameFrameTapCrossDeviceAndPruning(void) {
  TouchControllerState state;
  TouchControls_Reset(&state);
  TouchConfig cfg = {
      .overlayMode = kTouchOverlayMode_Auto,
      .racingLayout = kTouchRacingLayout_WheelStick,
      .autoGas = false,
      .opacity = kTouchOpacity_Medium,
      .scale = kTouchScale_Medium,
  };
  TouchSafeInsets insets = {0, 0, 0, 0};
  TouchLayout menuLayout, raceLayout;
  TouchControls_ComputeLayout(854.0f, 480.0f, &insets, kTouchContext_Menu, &cfg,
                              &menuLayout);
  TouchControls_ComputeLayout(854.0f, 480.0f, &insets, kTouchContext_Racing,
                              &cfg, &raceLayout);

  // Reveal overlay first so the same-frame tap test exercises an active overlay
  CHECK(TouchControls_HandleFingerDown(&state, &cfg, &menuLayout, 1,
                                       SDL_TOUCH_DEVICE_DIRECT, "", 99, 0.5f,
                                       0.5f));
  TouchControls_HandleFingerUp(&state, 1, 99);
  TouchControls_Evaluate(&state, &cfg, &menuLayout);

  // 1. Same-frame FINGER_DOWN + FINGER_UP tap must register for one evaluation
  const TouchButtonSpec *okBtn = FindButton(&menuLayout, kTouchControl_MenuConfirm);
  CHECK(okBtn != NULL);
  float okX = okBtn->cx / menuLayout.logicalWidth + 0.5f;
  float okY = okBtn->cy / menuLayout.logicalHeight + 0.5f;
  CHECK(TouchControls_HandleFingerDown(&state, &cfg, &menuLayout, 1,
                                       SDL_TOUCH_DEVICE_DIRECT, "", 1, okX, okY));
  TouchControls_HandleFingerUp(&state, 1, 1);
  TouchControls_Evaluate(&state, &cfg, &menuLayout);
  CHECK(state.output.uiConfirm);
  // Next frame must clear the latched tap cleanly
  TouchControls_Evaluate(&state, &cfg, &menuLayout);
  CHECK(!state.output.uiConfirm);

  // 2. Same-frame tap on a racing button (Pause) must not bleed across context switch
  TouchControls_Evaluate(&state, &cfg, &raceLayout);
  const TouchButtonSpec *pauseBtn = FindButton(&raceLayout, kTouchControl_Pause);
  CHECK(pauseBtn != NULL);
  float px = pauseBtn->cx / raceLayout.logicalWidth + 0.5f;
  float py = pauseBtn->cy / raceLayout.logicalHeight + 0.5f;
  CHECK(TouchControls_HandleFingerDown(&state, &cfg, &raceLayout, 1,
                                       SDL_TOUCH_DEVICE_DIRECT, "", 2, px, py));
  TouchControls_HandleFingerUp(&state, 1, 2);
  TouchControls_Evaluate(&state, &cfg, &raceLayout);
  CHECK(state.output.pause);

  // 3. Cross-device (touchId, fingerId) isolation: FINGER_UP from another touchID
  // with the same fingerID must NOT cancel an active touchscreen finger or stick.
  float stickNormX = raceLayout.stick.restX / raceLayout.logicalWidth + 0.5f;
  float stickNormY = raceLayout.stick.restY / raceLayout.logicalHeight + 0.5f;
  CHECK(TouchControls_HandleFingerDown(&state, &cfg, &raceLayout, 100,
                                       SDL_TOUCH_DEVICE_DIRECT, "", 1,
                                       stickNormX, stickNormY));
  TouchControls_HandleFingerMotion(&state, &raceLayout, 100,
                                   SDL_TOUCH_DEVICE_DIRECT, "", 1,
                                   stickNormX + 0.2f, stickNormY);
  // Spurious FINGER_UP with same fingerID=1 from indirect touchpad touchID=200
  TouchControls_HandleFingerUp(&state, 200, 1);
  TouchControls_Evaluate(&state, &cfg, &raceLayout);
  CHECK(state.stickFingerActive);
  CHECK(state.output.steerX > 0.9f);

  // 4. Fixed-stick anchor tracks resized layout cleanly (no stale anchor drift)
  TouchLayout wideLayout;
  TouchControls_ComputeLayout(1100.0f, 480.0f, &insets, kTouchContext_Racing,
                              &cfg, &wideLayout);
  float wideRestNormX = wideLayout.stick.restX / wideLayout.logicalWidth + 0.5f;
  float wideRestNormY = wideLayout.stick.restY / wideLayout.logicalHeight + 0.5f;
  TouchControls_HandleFingerMotion(&state, &wideLayout, 100,
                                   SDL_TOUCH_DEVICE_DIRECT, "", 1,
                                   wideRestNormX, wideRestNormY);
  TouchControls_Evaluate(&state, &cfg, &wideLayout);
  CHECK(fabsf(state.output.steerX) < 0.01f);

  // 5. Ghost finger pruning: survives grace period, pruned after maxGhostFrames,
  // and clears stickFingerActive; matching fingerID on wrong touchID doesn't keep alive.
  TouchLiveFinger wrongDevice = {.touchId = 200, .fingerId = 1};
  for (int frame = 0; frame < 3; frame++) {
    TouchControls_PruneMissingFingers(&state, &wrongDevice, 1, 3);
    CHECK(state.stickFingerActive);
  }
  TouchControls_PruneMissingFingers(&state, &wrongDevice, 1, 3);
  CHECK(!state.stickFingerActive);
  TouchControls_Evaluate(&state, &cfg, &wideLayout);
  CHECK(fabsf(state.output.steerX) < 0.001f);

  // 6. When all TOUCH_MAX_FINGERS slots are full, an extra finger must not claim stick.
  TouchControls_Reset(&state);
  const TouchButtonSpec *gasBtn = FindButton(&raceLayout, kTouchControl_Gas);
  float gx = gasBtn->cx / raceLayout.logicalWidth + 0.5f;
  float gy = gasBtn->cy / raceLayout.logicalHeight + 0.5f;
  for (int i = 0; i < TOUCH_MAX_FINGERS; i++) {
    CHECK(TouchControls_HandleFingerDown(&state, &cfg, &raceLayout, 100,
                                         SDL_TOUCH_DEVICE_DIRECT, "",
                                         (SDL_FingerID)(10 + i), gx, gy));
  }
  CHECK(!state.stickFingerActive);
  CHECK(TouchControls_HandleFingerDown(&state, &cfg, &raceLayout, 100,
                                       SDL_TOUCH_DEVICE_DIRECT, "", 999,
                                       stickNormX, stickNormY));
  CHECK(!state.stickFingerActive);
}

// A tap on a newly opened menu in its first frame must survive the context switch,
// while a finger held on a racing button is still cleared.
static void TestTapInFirstMenuFrame(void) {
  TouchControllerState state;
  TouchControls_Reset(&state);
  TouchConfig cfg = {
      .overlayMode = kTouchOverlayMode_Auto,
      .racingLayout = kTouchRacingLayout_WheelStick,
      .autoGas = false,
      .opacity = kTouchOpacity_Medium,
      .scale = kTouchScale_Medium,
  };
  TouchSafeInsets insets = {0, 0, 0, 0};
  TouchLayout menuLayout, raceLayout;
  TouchControls_ComputeLayout(854.0f, 480.0f, &insets, kTouchContext_Menu, &cfg,
                              &menuLayout);
  TouchControls_ComputeLayout(854.0f, 480.0f, &insets, kTouchContext_Racing,
                              &cfg, &raceLayout);

  // Reveal the overlay, then race.
  CHECK(TouchControls_HandleFingerDown(&state, &cfg, &menuLayout, 1,
                                       SDL_TOUCH_DEVICE_DIRECT, "", 99, 0.5f,
                                       0.5f));
  TouchControls_HandleFingerUp(&state, 1, 99);
  TouchControls_Evaluate(&state, &cfg, &menuLayout);
  TouchControls_SyncContext(&state, &raceLayout);
  TouchControls_Evaluate(&state, &cfg, &raceLayout);

  // Hold Pause: the game opens the pause menu.
  const TouchButtonSpec *pauseBtn = FindButton(&raceLayout, kTouchControl_Pause);
  CHECK(pauseBtn != NULL);
  CHECK(TouchControls_HandleFingerDown(
      &state, &cfg, &raceLayout, 1, SDL_TOUCH_DEVICE_DIRECT, "", 2,
      pauseBtn->cx / raceLayout.logicalWidth + 0.5f,
      pauseBtn->cy / raceLayout.logicalHeight + 0.5f));
  TouchControls_Evaluate(&state, &cfg, &raceLayout);
  CHECK(state.output.pause);

  // The menu's first frame, in DoSDLMaintenance's order: the layout switches, then
  // that frame's events tap Confirm, then Evaluate.
  TouchControls_SyncContext(&state, &menuLayout);
  for (int i = 0; i < TOUCH_MAX_FINGERS; i++)
    CHECK(!state.fingers[i].active); // the held Pause finger is gone
  const TouchButtonSpec *okBtn = FindButton(&menuLayout, kTouchControl_MenuConfirm);
  CHECK(okBtn != NULL);
  CHECK(TouchControls_HandleFingerDown(
      &state, &cfg, &menuLayout, 1, SDL_TOUCH_DEVICE_DIRECT, "", 3,
      okBtn->cx / menuLayout.logicalWidth + 0.5f,
      okBtn->cy / menuLayout.logicalHeight + 0.5f));
  TouchControls_HandleFingerUp(&state, 1, 3);
  TouchControls_Evaluate(&state, &cfg, &menuLayout);
  CHECK(state.output.uiConfirm);
  CHECK(!state.output.pause);

  // Lifting the old Pause finger later presses nothing.
  TouchControls_HandleFingerUp(&state, 1, 2);
  TouchControls_SyncContext(&state, &menuLayout);
  TouchControls_Evaluate(&state, &cfg, &menuLayout);
  CHECK(!state.output.uiConfirm && !state.output.uiBack);
}

int main(void) {
  TestDeviceFiltering();
  TestActivationAndHiding();
  TestMenuAndRacingContexts();
  TestFloatingStickArrowsAndAutoGas();
  TestSameFrameTapCrossDeviceAndPruning();
  TestTapInFirstMenuFrame();
  printf("PASS: TouchControlsTests\n");
  return 0;
}

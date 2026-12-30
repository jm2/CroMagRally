//
// TouchControls.c
// Pure layout, direct-touch filtering, and state machine for Cro-Mag Rally's
// context-aware prehistoric touch overlay.
//

#include "touch_controls.h"
#include "sobjtypes.h"
#include <ctype.h>
#include <math.h>
#include <string.h>

static float ClampFloat(float v, float lo, float hi) {
  if (v < lo)
    return lo;
  if (v > hi)
    return hi;
  return v;
}

static bool ContainsCaseInsensitive(const char *haystack, const char *needle) {
  if (!haystack || !needle || !needle[0])
    return false;
  for (const char *h = haystack; *h; h++) {
    const char *p = h;
    const char *q = needle;
    while (*p && *q && tolower((unsigned char)*p) == tolower((unsigned char)*q)) {
      p++;
      q++;
    }
    if (*q == '\0')
      return true;
  }
  return false;
}

static bool EqualsCaseInsensitive(const char *a, const char *b) {
  if (!a || !b)
    return false;
  while (*a && *b) {
    if (tolower((unsigned char)*a) != tolower((unsigned char)*b))
      return false;
    a++;
    b++;
  }
  return *a == '\0' && *b == '\0';
}

static bool ContainsWordCaseInsensitive(const char *haystack, const char *word) {
  if (!haystack || !word || !word[0])
    return false;
  size_t wlen = strlen(word);
  for (const char *h = haystack; *h; h++) {
    bool startBoundary = (h == haystack) || !isalnum((unsigned char)h[-1]);
    if (!startBoundary)
      continue;
    size_t i = 0;
    while (i < wlen && h[i] &&
           tolower((unsigned char)h[i]) == tolower((unsigned char)word[i])) {
      i++;
    }
    if (i == wlen && (!h[i] || !isalnum((unsigned char)h[i])))
      return true;
  }
  return false;
}

void TouchControls_Reset(TouchControllerState *state) {
  if (!state)
    return;
  memset(state, 0, sizeof(*state));
}

void TouchControls_ClearFingers(TouchControllerState *state) {
  if (!state)
    return;
  state->stickFingerActive = false;
  state->stickTouchId = 0;
  state->stickFingerId = 0;
  state->stickX = 0.0f;
  state->stickY = 0.0f;
  memset(state->fingers, 0, sizeof(state->fingers));
  memset(state->controlPressed, 0, sizeof(state->controlPressed));
  memset(state->latchedControlPressed, 0, sizeof(state->latchedControlPressed));
  memset(&state->output, 0, sizeof(state->output));
}

void TouchControls_Hide(TouchControllerState *state) {
  if (!state)
    return;
  state->visible = false;
  state->freshTapPending = false;
  state->mouseMotionAccum = 0.0f;
  TouchControls_ClearFingers(state);
}

bool TouchControls_IsDirectTouchDeviceAllowed(SDL_TouchID touchID,
                                              SDL_TouchDeviceType deviceType,
                                              const char *deviceName) {
  if (touchID == 0 || touchID == SDL_MOUSE_TOUCHID || touchID == SDL_PEN_TOUCHID)
    return false;

  // Reject trackpads (MacBook, laptops, Chromebooks, iPad Magic Keyboard) and
  // indirect controller surfaces (Steam Controller, DualSense touchpads).
  if (deviceType != SDL_TOUCH_DEVICE_DIRECT)
    return false;

  // Belt-and-suspenders guard against external controllers / trackpads / pens
  // whose OS driver or XInput2/evdev layer misreports them as direct touch.
  // Note: Do NOT block "virtual" (SDL3 Wayland names wl_touch "Virtual core
  // touch (seat0)") or "wacom" (2-in-1 laptops like ThinkPad X1 Yoga use
  // Wacom finger digitizers such as "Wacom HID ... Finger" / "Wacom Pen and
  // multitouch sensor Finger").
  if (deviceName && deviceName[0] != '\0') {
    if (EqualsCaseInsensitive(deviceName, "pen") ||
        EqualsCaseInsensitive(deviceName, "pen_input"))
      return false;

    static const char *const kBlockedSubstrings[] = {
        "touchpad",            "trackpad",        "clickpad",
        "steam",               "valve",           "dualsense",
        "dualshock",           "playstation",     "wireless controller",
        "game controller",     "pro controller",  "xbox",
        "gamepad",             "joystick",        "stylus",
        "eraser",              "mouse",           "intuos",
        "bamboo",
    };
    const size_t numBlocked =
        sizeof(kBlockedSubstrings) / sizeof(kBlockedSubstrings[0]);
    for (size_t i = 0; i < numBlocked; i++) {
      if (ContainsCaseInsensitive(deviceName, kBlockedSubstrings[i]))
        return false;
    }

    // Reject standalone pen nodes (e.g. "Wacom HID 5266 Pen") while allowing
    // combo touchscreens whose finger node is named "... Pen and multitouch
    // sensor Finger".
    if (ContainsWordCaseInsensitive(deviceName, "pen") &&
        !ContainsWordCaseInsensitive(deviceName, "finger"))
      return false;
  }

  return true;
}

float TouchControls_GetOpacityAlpha(uint8_t opacityLevel, bool pressed) {
  switch (opacityLevel) {
  case kTouchOpacity_Low:
    return pressed ? 0.85f : 0.40f;
  case kTouchOpacity_High:
    return pressed ? 1.00f : 0.82f;
  case kTouchOpacity_Medium:
  default:
    return pressed ? 0.94f : 0.60f;
  }
}

float TouchControls_GetScaleMultiplier(uint8_t scaleLevel) {
  switch (scaleLevel) {
  case kTouchScale_Small:
    return 0.85f;
  case kTouchScale_Large:
    return 1.15f;
  case kTouchScale_Medium:
  default:
    return 1.00f;
  }
}

uint8_t TouchControls_ResolveDefaultScale(bool isMobilePlatform,
                                          bool isTabletOrDesktopFormFactor) {
  if (isMobilePlatform && !isTabletOrDesktopFormFactor) {
    return kTouchScale_Large;
  }
  return kTouchScale_Medium;
}

uint8_t TouchControls_GetDefaultScale(void) {
#if defined(__ANDROID__)
  bool largeScreen = SDL_IsTablet() || SDL_IsChromebook() || SDL_IsDeXMode();
  return TouchControls_ResolveDefaultScale(true, largeScreen);
#elif defined(__IOS__)
  return TouchControls_ResolveDefaultScale(true, SDL_IsTablet());
#else
  return TouchControls_ResolveDefaultScale(false, true);
#endif
}

static float ApplyStickSteerCurve(float rawX) {
  const float kStickDeadzone = 0.14f;
  float mag = fabsf(rawX);
  if (mag <= kStickDeadzone)
    return 0.0f;
  float scaled = (mag - kStickDeadzone) / (1.0f - kStickDeadzone);
  if (scaled > 1.0f)
    scaled = 1.0f;
  // Progressive steering response: calm around center for straight-line
  // stability and gentle corrections, ramping smoothly to full lock at the rim.
  float curved = scaled * (0.40f + 0.60f * scaled);
  return rawX < 0.0f ? -curved : curved;
}

static void AddButton(TouchLayout *layout, TouchControlId control, int spriteId,
                      float cx, float cy, float diameter, float hitScale) {
  if (layout->numButtons >= TOUCH_MAX_LAYOUT_BUTTONS)
    return;
  TouchButtonSpec *b = &layout->buttons[layout->numButtons++];
  b->control = control;
  b->spriteId = spriteId;
  b->cx = cx;
  b->cy = cy;
  b->diameter = diameter;
  b->hitRadius = diameter * 0.5f * hitScale;
}

void TouchControls_ComputeLayout(float logicalWidth, float logicalHeight,
                                 const TouchSafeInsets *insets,
                                 TouchContext context,
                                 const TouchConfig *config,
                                 TouchLayout *outLayout) {
  if (!outLayout)
    return;
  memset(outLayout, 0, sizeof(*outLayout));

  float lw = logicalWidth > 1.0f ? logicalWidth : 640.0f;
  float lh = logicalHeight > 1.0f ? logicalHeight : 480.0f;

  float inLeft = insets ? ClampFloat(insets->left, 0.0f, 0.40f) : 0.0f;
  float inRight = insets ? ClampFloat(insets->right, 0.0f, 0.40f) : 0.0f;
  float inTop = insets ? ClampFloat(insets->top, 0.0f, 0.40f) : 0.0f;
  float inBottom = insets ? ClampFloat(insets->bottom, 0.0f, 0.40f) : 0.0f;

  // Base safe rectangle in centered 2D ortho coordinates ([-lw/2, +lw/2], [-lh/2, +lh/2], Y down).
  // Keep side-edge and top-corner padding tight (OS safe-area insets are already
  // applied above) while preserving comfortable bottom clearance.
  const float padX = 8.0f;
  const float padTop = 8.0f;
  const float padBottom = 14.0f;
  float safeLeft = -lw * 0.5f + lw * inLeft + padX;
  float safeRight = lw * 0.5f - lw * inRight - padX;
  float safeTop = -lh * 0.5f + lh * inTop + padTop;
  float safeBottom = lh * 0.5f - lh * inBottom - padBottom;

  if (safeRight <= safeLeft + 100.0f) {
    safeLeft = -lw * 0.5f + 8.0f;
    safeRight = lw * 0.5f - 8.0f;
  }
  if (safeBottom <= safeTop + 100.0f) {
    safeTop = -lh * 0.5f + 8.0f;
    safeBottom = lh * 0.5f - 8.0f;
  }

  float s = TouchControls_GetScaleMultiplier(config ? config->scale
                                                    : kTouchScale_Medium);
  // Prevent controls from colliding on narrow 4:3 screens at Large scale.
  float usableW = safeRight - safeLeft;
  float maxScaleForWidth = usableW / 540.0f;
  if (maxScaleForWidth < s)
    s = ClampFloat(maxScaleForWidth, 0.65f, s);

  outLayout->context = context;
  outLayout->logicalWidth = lw;
  outLayout->logicalHeight = lh;
  outLayout->safeLeft = safeLeft;
  outLayout->safeRight = safeRight;
  outLayout->safeTop = safeTop;
  outLayout->safeBottom = safeBottom;

  if (context == kTouchContext_Menu) {
    // Clean prehistoric 4-way stone D-Pad hugging the left edge + leveled,
    // equal-sized OK & Back buttons hugging the right edge.
    float dpadCx = safeLeft + 82.0f * s;
    float dpadCy = safeBottom - 84.0f * s;
    float dpadOffset = 54.0f * s;
    float dpadBtnSize = 56.0f * s;

    AddButton(outLayout, kTouchControl_DirUp, GAMEPAD_SObjType_DirUp, dpadCx,
              dpadCy - dpadOffset, dpadBtnSize, 1.15f);
    AddButton(outLayout, kTouchControl_DirDown, GAMEPAD_SObjType_DirDown,
              dpadCx, dpadCy + dpadOffset, dpadBtnSize, 1.15f);
    AddButton(outLayout, kTouchControl_DirLeft, GAMEPAD_SObjType_DirLeft,
              dpadCx - dpadOffset, dpadCy, dpadBtnSize, 1.15f);
    AddButton(outLayout, kTouchControl_DirRight, GAMEPAD_SObjType_DirRight,
              dpadCx + dpadOffset, dpadCy, dpadBtnSize, 1.15f);

    float menuActionSize = 76.0f * s;
    float menuActionY = safeBottom - 54.0f * s;
    AddButton(outLayout, kTouchControl_MenuConfirm,
              GAMEPAD_SObjType_MenuConfirm, safeRight - 40.0f * s, menuActionY,
              menuActionSize, 1.12f);
    AddButton(outLayout, kTouchControl_MenuBack, GAMEPAD_SObjType_MenuBack,
              safeRight - 130.0f * s, menuActionY, menuActionSize, 1.12f);
    return;
  }

  // Racing context
  uint8_t racingLayout =
      config ? config->racingLayout : kTouchRacingLayout_WheelStick;
  bool autoGas = config ? config->autoGas : false;

  // Left side: Steering (pulled toward left side edge)
  if (racingLayout == kTouchRacingLayout_Arrows) {
    float arrowSize = 78.0f * s;
    float arrowY = safeBottom - 54.0f * s;
    AddButton(outLayout, kTouchControl_DirLeft, GAMEPAD_SObjType_DirLeft,
              safeLeft + 41.0f * s, arrowY, arrowSize, 1.16f);
    AddButton(outLayout, kTouchControl_DirRight, GAMEPAD_SObjType_DirRight,
              safeLeft + 133.0f * s, arrowY, arrowSize, 1.16f);
  } else {
    TouchStickSpec *st = &outLayout->stick;
    st->enabled = true;
    st->floating = (racingLayout == kTouchRacingLayout_FloatingStick);
    st->ringDiameter = 126.0f * s;
    st->nubDiameter = 66.0f * s;
    st->maxTravel = 46.0f * s;
    // Wider input throw than visual nub travel keeps steering smooth and
    // non-twitchy while the nub glides linearly to the ring rim at full lock.
    // Tie restX to inputTravel so full left lock lands ~24 units inside the
    // left safe edge at every scale without clipping against the screen bezel.
    st->inputTravel = 74.0f * s;
    st->restX = safeLeft + st->inputTravel + 24.0f * s;
    st->restY = safeBottom - 74.0f * s;
    st->claimRadius = 96.0f * s;
    st->zoneMinX = safeLeft + st->ringDiameter * 0.45f;
    st->zoneMaxX = -lw * 0.04f;
    if (st->zoneMaxX < st->zoneMinX + 40.0f)
      st->zoneMaxX = st->zoneMinX + 40.0f;
    st->zoneMinY = safeTop + 76.0f * s;
    st->zoneMaxY = safeBottom - st->ringDiameter * 0.45f;
    if (st->zoneMaxY < st->zoneMinY + 20.0f)
      st->zoneMinY = st->zoneMaxY - 20.0f;
  }

  // Right side: Ergonomic racing pedals & weapon arc (pulled toward right side edge).
  // Reverse sits immediately beside Gas at the same size and vertical level,
  // with Handbrake/Brake to its left and Throw Ahead/Behind cleanly above.
  if (!autoGas) {
    AddButton(outLayout, kTouchControl_Gas, GAMEPAD_SObjType_Gas,
              safeRight - 44.0f * s, safeBottom - 52.0f * s, 84.0f * s, 1.14f);
    AddButton(outLayout, kTouchControl_Reverse, GAMEPAD_SObjType_Reverse,
              safeRight - 138.0f * s, safeBottom - 52.0f * s, 84.0f * s, 1.14f);
    AddButton(outLayout, kTouchControl_Brake, GAMEPAD_SObjType_Brake,
              safeRight - 222.0f * s, safeBottom - 46.0f * s, 66.0f * s, 1.14f);
    AddButton(outLayout, kTouchControl_ThrowForward,
              GAMEPAD_SObjType_ThrowForward, safeRight - 38.0f * s,
              safeBottom - 140.0f * s, 68.0f * s, 1.14f);
    AddButton(outLayout, kTouchControl_ThrowBackward,
              GAMEPAD_SObjType_ThrowBackward, safeRight - 130.0f * s,
              safeBottom - 138.0f * s, 64.0f * s, 1.14f);
  } else {
    // Auto-Gas frees the primary bottom-right slot for Throw Forward, while
    // keeping Reverse, Brake, and Throw Backward in consistent muscle-memory spots.
    AddButton(outLayout, kTouchControl_ThrowForward,
              GAMEPAD_SObjType_ThrowForward, safeRight - 42.0f * s,
              safeBottom - 52.0f * s, 80.0f * s, 1.14f);
    AddButton(outLayout, kTouchControl_Reverse, GAMEPAD_SObjType_Reverse,
              safeRight - 134.0f * s, safeBottom - 52.0f * s, 80.0f * s, 1.14f);
    AddButton(outLayout, kTouchControl_Brake, GAMEPAD_SObjType_Brake,
              safeRight - 218.0f * s, safeBottom - 46.0f * s, 66.0f * s, 1.14f);
    AddButton(outLayout, kTouchControl_ThrowBackward,
              GAMEPAD_SObjType_ThrowBackward, safeRight - 130.0f * s,
              safeBottom - 138.0f * s, 64.0f * s, 1.14f);
  }

  // Upper-right utility controls tucked into the top-right corner, sized and
  // spaced generously for reliable phone taps without mis-hitting neighbors.
  float utilY = safeTop + 28.0f * s;
  AddButton(outLayout, kTouchControl_Pause, GAMEPAD_SObjType_Pause,
            safeRight - 28.0f * s, utilY, 56.0f * s, 1.16f);
  AddButton(outLayout, kTouchControl_RearView, GAMEPAD_SObjType_RearView,
            safeRight - 101.0f * s, utilY, 54.0f * s, 1.14f);
  AddButton(outLayout, kTouchControl_Camera, GAMEPAD_SObjType_Camera,
            safeRight - 173.0f * s, utilY, 54.0f * s, 1.14f);
}

static void NormToLogical(const TouchLayout *layout, float normX, float normY,
                          float *outLx, float *outLy) {
  *outLx = (normX - 0.5f) * layout->logicalWidth;
  *outLy = (normY - 0.5f) * layout->logicalHeight;
}

static TouchControlId HitTestButton(const TouchLayout *layout, float lx,
                                    float ly) {
  int bestBtn = -1;
  float bestDistSq = 1e30f;
  for (int b = 0; b < layout->numButtons; b++) {
    const TouchButtonSpec *btn = &layout->buttons[b];
    float dx = lx - btn->cx;
    float dy = ly - btn->cy;
    float distSq = dx * dx + dy * dy;
    if (distSq <= btn->hitRadius * btn->hitRadius && distSq < bestDistSq) {
      bestDistSq = distSq;
      bestBtn = b;
    }
  }
  if (bestBtn >= 0) {
    TouchControlId ctrl = layout->buttons[bestBtn].control;
    if (ctrl > kTouchControl_None && ctrl < NUM_TOUCH_CONTROLS) {
      return ctrl;
    }
  }
  return kTouchControl_None;
}

static bool TryClaimStick(TouchControllerState *state,
                          const TouchLayout *layout, SDL_TouchID touchID,
                          SDL_FingerID fingerID, float lx, float ly) {
  if (!layout || !layout->stick.enabled || state->stickFingerActive)
    return false;

  const TouchStickSpec *st = &layout->stick;
  if (st->floating) {
    if (lx <= st->zoneMaxX && ly >= st->zoneMinY - 30.0f) {
      state->stickFingerActive = true;
      state->stickTouchId = touchID;
      state->stickFingerId = fingerID;
      state->stickAnchorX = ClampFloat(lx, st->zoneMinX, st->zoneMaxX);
      state->stickAnchorY = ClampFloat(ly, st->zoneMinY, st->zoneMaxY);
      return true;
    }
    return false;
  }

  float dx = lx - st->restX;
  float dy = ly - st->restY;
  if (dx * dx + dy * dy <= st->claimRadius * st->claimRadius) {
    state->stickFingerActive = true;
    state->stickTouchId = touchID;
    state->stickFingerId = fingerID;
    state->stickAnchorX = st->restX;
    state->stickAnchorY = st->restY;
    return true;
  }
  return false;
}

bool TouchControls_HandleFingerDown(TouchControllerState *state,
                                    const TouchConfig *config,
                                    const TouchLayout *layout,
                                    SDL_TouchID touchID,
                                    SDL_TouchDeviceType deviceType,
                                    const char *deviceName,
                                    SDL_FingerID fingerID, float normX,
                                    float normY) {
  if (!state)
    return false;
  // In Off mode, suppress the racing overlay while keeping Menu-context direct
  // touches enabled so touch-only phones/tablets can never be stranded in menus
  // or splash screens with no way back to Settings.
  if (config && config->overlayMode == kTouchOverlayMode_Off &&
      (!layout || layout->context != kTouchContext_Menu))
    return false;
  if (!TouchControls_IsDirectTouchDeviceAllowed(touchID, deviceType, deviceName))
    return false;

  bool wasVisible = state->visible;
  state->visible = true;
  state->freshTapPending = true;
  state->mouseMotionAccum = 0.0f;
  if (!wasVisible && layout) {
    state->lastContext = layout->context;
  }

  // Update existing slot or allocate free slot
  int slot = -1;
  for (int i = 0; i < TOUCH_MAX_FINGERS; i++) {
    if (state->fingers[i].active && state->fingers[i].touchId == touchID &&
        state->fingers[i].id == fingerID) {
      slot = i;
      break;
    }
  }
  if (slot < 0) {
    for (int i = 0; i < TOUCH_MAX_FINGERS; i++) {
      if (!state->fingers[i].active) {
        slot = i;
        break;
      }
    }
  }
  if (slot >= 0) {
    state->fingers[slot].touchId = touchID;
    state->fingers[slot].id = fingerID;
    state->fingers[slot].normX = normX;
    state->fingers[slot].normY = normY;
    state->fingers[slot].active = true;
    state->fingers[slot].showOnly = !wasVisible;
    state->fingers[slot].ghostFrames = 0;

    if (layout) {
      float lx = 0.0f, ly = 0.0f;
      NormToLogical(layout, normX, normY, &lx, &ly);
      bool ownsStick = state->stickFingerActive &&
                       state->stickTouchId == touchID &&
                       state->stickFingerId == fingerID;
      if (!ownsStick) {
        ownsStick = TryClaimStick(state, layout, touchID, fingerID, lx, ly);
      }
      if (ownsStick) {
        // Steering immediately on the revealing touch is desirable.
        state->fingers[slot].showOnly = false;
      } else if (!state->fingers[slot].showOnly) {
        // Latch button hit so same-frame FINGER_DOWN + FINGER_UP taps register.
        // Skip when this touch only revealed a hidden overlay so invisible
        // buttons underneath are not accidentally pressed.
        TouchControlId ctrl = HitTestButton(layout, lx, ly);
        if (ctrl != kTouchControl_None) {
          state->latchedControlPressed[ctrl] = true;
        }
      }
    }
  }

  return true;
}

void TouchControls_HandleFingerMotion(TouchControllerState *state,
                                      const TouchLayout *layout,
                                      SDL_TouchID touchID,
                                      SDL_TouchDeviceType deviceType,
                                      const char *deviceName,
                                      SDL_FingerID fingerID, float normX,
                                      float normY) {
  // CRITICAL: Motion NEVER activates a hidden overlay.
  if (!state || !state->visible)
    return;
  if (!TouchControls_IsDirectTouchDeviceAllowed(touchID, deviceType, deviceName))
    return;

  for (int i = 0; i < TOUCH_MAX_FINGERS; i++) {
    if (state->fingers[i].active && state->fingers[i].touchId == touchID &&
        state->fingers[i].id == fingerID) {
      state->fingers[i].normX = normX;
      state->fingers[i].normY = normY;
      state->fingers[i].ghostFrames = 0;
      if (!state->fingers[i].showOnly && layout && !state->stickFingerActive &&
          layout->stick.enabled && !layout->stick.floating) {
        float lx = 0.0f, ly = 0.0f;
        NormToLogical(layout, normX, normY, &lx, &ly);
        TryClaimStick(state, layout, touchID, fingerID, lx, ly);
      }
      return;
    }
  }
}

void TouchControls_HandleFingerUp(TouchControllerState *state,
                                  SDL_TouchID touchID,
                                  SDL_FingerID fingerID) {
  if (!state)
    return;
  for (int i = 0; i < TOUCH_MAX_FINGERS; i++) {
    if (state->fingers[i].active && state->fingers[i].touchId == touchID &&
        state->fingers[i].id == fingerID) {
      state->fingers[i].active = false;
      state->fingers[i].showOnly = false;
      state->fingers[i].touchId = 0;
      state->fingers[i].id = 0;
      state->fingers[i].ghostFrames = 0;
    }
  }
  if (state->stickFingerActive && state->stickTouchId == touchID &&
      state->stickFingerId == fingerID) {
    state->stickFingerActive = false;
    state->stickTouchId = 0;
    state->stickFingerId = 0;
  }
}

void TouchControls_HandleOtherDeviceInput(TouchControllerState *state) {
  TouchControls_Hide(state);
}

void TouchControls_HandleMouseMotion(TouchControllerState *state, float dx,
                                     float dy) {
  if (!state || !state->visible)
    return;
  state->mouseMotionAccum += fabsf(dx) + fabsf(dy);
  if (state->mouseMotionAccum >= 10.0f) {
    TouchControls_Hide(state);
  }
}

void TouchControls_PruneMissingFingers(TouchControllerState *state,
                                       const TouchLiveFinger *liveFingers,
                                       int numLiveFingers, int maxGhostFrames) {
  if (!state)
    return;
  for (int i = 0; i < TOUCH_MAX_FINGERS; i++) {
    if (!state->fingers[i].active)
      continue;
    bool found = false;
    for (int j = 0; j < numLiveFingers; j++) {
      if (liveFingers[j].touchId == state->fingers[i].touchId &&
          liveFingers[j].fingerId == state->fingers[i].id) {
        found = true;
        break;
      }
    }
    if (found) {
      state->fingers[i].ghostFrames = 0;
    } else {
      state->fingers[i].ghostFrames++;
      if (state->fingers[i].ghostFrames > maxGhostFrames) {
        SDL_TouchID deadTouchId = state->fingers[i].touchId;
        SDL_FingerID deadId = state->fingers[i].id;
        state->fingers[i].active = false;
        state->fingers[i].showOnly = false;
        state->fingers[i].touchId = 0;
        state->fingers[i].id = 0;
        state->fingers[i].ghostFrames = 0;
        if (state->stickFingerActive && state->stickTouchId == deadTouchId &&
            state->stickFingerId == deadId) {
          state->stickFingerActive = false;
          state->stickTouchId = 0;
          state->stickFingerId = 0;
        }
      }
    }
  }
}

void TouchControls_SyncContext(TouchControllerState *state,
                               const TouchLayout *layout) {
  if (!state || !layout)
    return;
  if (state->lastContext != layout->context) {
    if (state->visible) {
      TouchControls_ClearFingers(state);
    }
    state->lastContext = layout->context;
  }
}

void TouchControls_Evaluate(TouchControllerState *state,
                            const TouchConfig *config,
                            const TouchLayout *layout) {
  if (!state || !layout)
    return;

  if (config && config->overlayMode == kTouchOverlayMode_Off &&
      layout->context != kTouchContext_Menu) {
    TouchControls_Hide(state);
    state->lastContext = layout->context;
    return;
  }

  // Switching between Menu and Racing while visible clears held fingers so a
  // racing button press cannot accidentally confirm/cancel a newly opened Pause menu.
  // DoSDLMaintenance has already done this before the frame's touch events; this
  // catches a switch made after them.
  TouchControls_SyncContext(state, layout);

  memset(state->controlPressed, 0, sizeof(state->controlPressed));
  memset(&state->output, 0, sizeof(state->output));

  if (!state->visible) {
    memset(state->latchedControlPressed, 0,
           sizeof(state->latchedControlPressed));
    state->stickX = 0.0f;
    state->stickY = 0.0f;
    return;
  }

  // Verify stick finger is still active
  if (state->stickFingerActive) {
    bool found = false;
    for (int i = 0; i < TOUCH_MAX_FINGERS; i++) {
      if (state->fingers[i].active &&
          state->fingers[i].touchId == state->stickTouchId &&
          state->fingers[i].id == state->stickFingerId) {
        found = true;
        break;
      }
    }
    if (!found || !layout->stick.enabled) {
      state->stickFingerActive = false;
      state->stickTouchId = 0;
      state->stickFingerId = 0;
    }
  }

  float rawStickX = 0.0f;
  float rawStickY = 0.0f;

  for (int i = 0; i < TOUCH_MAX_FINGERS; i++) {
    if (!state->fingers[i].active || state->fingers[i].showOnly)
      continue;

    float lx = 0.0f, ly = 0.0f;
    NormToLogical(layout, state->fingers[i].normX, state->fingers[i].normY, &lx,
                  &ly);

    if (state->stickFingerActive &&
        state->fingers[i].touchId == state->stickTouchId &&
        state->fingers[i].id == state->stickFingerId) {
      float travel = layout->stick.inputTravel > 1.0f
                         ? layout->stick.inputTravel
                         : (layout->stick.maxTravel > 1.0f
                                ? layout->stick.maxTravel
                                : 46.0f);
      float anchorX = layout->stick.floating
                          ? ClampFloat(state->stickAnchorX,
                                       layout->stick.zoneMinX,
                                       layout->stick.zoneMaxX)
                          : layout->stick.restX;
      float anchorY = layout->stick.floating
                          ? ClampFloat(state->stickAnchorY,
                                       layout->stick.zoneMinY,
                                       layout->stick.zoneMaxY)
                          : layout->stick.restY;
      state->stickAnchorX = anchorX;
      state->stickAnchorY = anchorY;
      float dx = (lx - anchorX) / travel;
      float dy = (ly - anchorY) / travel;
      float len = sqrtf(dx * dx + dy * dy);
      if (len > 1.0f) {
        dx /= len;
        dy /= len;
      }
      rawStickX = dx;
      rawStickY = dy;
      continue;
    }

    // Match the closest hit button for this finger (prevents ambiguous double-hits
    // while allowing seamless thumb slide across D-Pad / Arrows / Action buttons).
    TouchControlId ctrl = HitTestButton(layout, lx, ly);
    if (ctrl != kTouchControl_None) {
      state->controlPressed[ctrl] = true;
    }
  }

  // Consume any same-frame FINGER_DOWN + FINGER_UP taps latched since last tick.
  for (int c = 0; c < NUM_TOUCH_CONTROLS; c++) {
    if (state->latchedControlPressed[c]) {
      state->controlPressed[c] = true;
      state->latchedControlPressed[c] = false;
    }
  }

  if (state->stickFingerActive) {
    state->stickX = rawStickX;
    state->stickY = rawStickY;
  } else {
    state->stickX = 0.0f;
    state->stickY = 0.0f;
  }

  if (layout->context == kTouchContext_Menu) {
    state->output.uiUp = state->controlPressed[kTouchControl_DirUp];
    state->output.uiDown = state->controlPressed[kTouchControl_DirDown];
    state->output.uiLeft = state->controlPressed[kTouchControl_DirLeft];
    state->output.uiRight = state->controlPressed[kTouchControl_DirRight];
    state->output.uiConfirm = state->controlPressed[kTouchControl_MenuConfirm];
    state->output.uiBack = state->controlPressed[kTouchControl_MenuBack];
    return;
  }

  // Racing outputs
  if (layout->stick.enabled) {
    state->output.steerX = ApplyStickSteerCurve(state->stickX);
  } else {
    float left = state->controlPressed[kTouchControl_DirLeft] ? 1.0f : 0.0f;
    float right = state->controlPressed[kTouchControl_DirRight] ? 1.0f : 0.0f;
    state->output.steerX = right - left;
  }

  state->output.brake = state->controlPressed[kTouchControl_Brake];
  state->output.reverse = state->controlPressed[kTouchControl_Reverse];
  if (config && config->autoGas) {
    state->output.gas = (!state->output.brake && !state->output.reverse);
  } else {
    state->output.gas = state->controlPressed[kTouchControl_Gas];
  }
  state->output.throwForward =
      state->controlPressed[kTouchControl_ThrowForward];
  state->output.throwBackward =
      state->controlPressed[kTouchControl_ThrowBackward];
  state->output.cameraMode = state->controlPressed[kTouchControl_Camera];
  state->output.rearView = state->controlPressed[kTouchControl_RearView];
  state->output.pause = state->controlPressed[kTouchControl_Pause];
}

bool TouchControls_ConsumeFreshTap(TouchControllerState *state) {
  if (!state || !state->freshTapPending)
    return false;
  state->freshTapPending = false;
  return true;
}

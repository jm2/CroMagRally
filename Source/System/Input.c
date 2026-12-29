// SDL INPUT
// (C) 2022 Iliyas Jorio
// This file is part of Cro-Mag Rally. https://github.com/jorio/CroMagRally

#include "game.h"
#include "menu.h"
#include "network.h"
#include "inputstate.h"
#include "localplayers.h"

extern SDL_Window *gSDLWindow;

/***************/
/* CONSTANTS   */
/***************/

#define kJoystickDeadZoneFrac (.33f)
#define kJoystickDeadZoneFrac_UI (.66f)

/**********************/
/*     PROTOTYPES     */
/**********************/

typedef struct Gamepad {
  bool open;
  bool fallbackToKeyboard;
  SDL_Gamepad *sdlGamepad;
  KeyState needStates[NUM_CONTROL_NEEDS];
  float needAnalog[NUM_CONTROL_NEEDS];
} Gamepad;

Boolean gUserPrefersGamepad = false;

static Boolean gPlayerGamepadMappingLocked = false;
Gamepad gGamepads[MAX_LOCAL_PLAYERS];

static KeyState gKeyboardStates[SDL_SCANCODE_COUNT];
static KeyState gMouseButtonStates[NUM_SUPPORTED_MOUSE_BUTTONS];
static KeyState gNeedStates[NUM_CONTROL_NEEDS];

Boolean gMouseMotionNow = false;
char gTextInput[64];

static void OnJoystickRemoved(SDL_JoystickID which);
static SDL_Gamepad *TryOpenGamepadFromJoystick(SDL_JoystickID joystickID);
static SDL_Gamepad *TryOpenAnyUnusedGamepad(bool showMessage);
static int GetGamepadSlotFromJoystick(SDL_JoystickID joystickID);
static void CloseGamepad(int gamepadSlot);

// Context-aware prehistoric touch controls state (direct touchscreen only;
// hidden on boot on all platforms and dismissed immediately on other input).
static TouchControllerState gTouchState;
static TouchLayout gTouchLayout;
static bool gTouchLayoutValid = false;
static float gTouchLayoutLastW = 0.0f;
static float gTouchLayoutLastH = 0.0f;
static TouchSafeInsets gTouchLayoutLastInsets = {0};
static TouchContext gTouchLayoutLastContext = kTouchContext_Menu;
static TouchConfig gTouchLayoutLastConfig = {0};
static KeyState gTouchNeedStates[NUM_CONTROL_NEEDS];
static float gTouchNeedAnalog[NUM_CONTROL_NEEDS];
static bool gBackgroundPausePending = false;

#pragma mark -
/**********************/

static const char *GetSmokeTouchPreviewMode(void) {
  if (gCommandLine.smokeTestFrames <= 0) {
    return NULL;
  }
  static bool sChecked = false;
  static const char *sPreview = NULL;
  if (!sChecked) {
    const char *preview = SDL_getenv("CMR_SMOKE_TOUCH_PREVIEW");
    sPreview = (preview && preview[0]) ? preview : NULL;
    sChecked = true;
  }
  return sPreview;
}

static TouchConfig GetCurrentTouchConfig(void) {
  TouchConfig cfg = {
      .overlayMode = gGamePrefs.touchOverlayMode,
      .racingLayout = gGamePrefs.touchRacingLayout,
      .autoGas = gGamePrefs.touchAutoGas != 0,
      .opacity = gGamePrefs.touchOpacity,
      .scale = gGamePrefs.touchScale,
  };

  // On Atlantis, the submarine moves forward automatically and maps Forward /
  // Backward to pitch down (dive) / pitch up (climb). Auto-Gas would force a
  // permanent nosedive into the seafloor.
  if (gIsInGame && gTrackNum == TRACK_NUM_ATLANTIS) {
    cfg.autoGas = false;
  }

  // Smoke-only visual preview override (never mutates persisted gGamePrefs).
  const char *preview = GetSmokeTouchPreviewMode();
  if (preview) {
    cfg.overlayMode = kTouchOverlayMode_Auto;
    if (SDL_strcmp(preview, "wheel") == 0) {
      cfg.racingLayout = kTouchRacingLayout_WheelStick;
      cfg.autoGas = false;
    } else if (SDL_strcmp(preview, "floating") == 0) {
      cfg.racingLayout = kTouchRacingLayout_FloatingStick;
      cfg.autoGas = false;
    } else if (SDL_strcmp(preview, "arrows") == 0) {
      cfg.racingLayout = kTouchRacingLayout_Arrows;
      cfg.autoGas = false;
    } else if (SDL_strcmp(preview, "autogas") == 0) {
      cfg.racingLayout = kTouchRacingLayout_WheelStick;
      cfg.autoGas = true;
    }
  }
  return cfg;
}

static TouchContext GetCurrentTouchContext(void) {
  const char *preview = GetSmokeTouchPreviewMode();
  if (preview && SDL_strcmp(preview, "menu") == 0) {
    return kTouchContext_Menu;
  }
  if (gIsInGame && !IsMenuOpen() && !gIsSelfRunningDemo) {
    return kTouchContext_Racing;
  }
  return kTouchContext_Menu;
}

static TouchSafeInsets GetTouchSafeInsets(void) {
  TouchSafeInsets insets = {0};
  if (!gSDLWindow) {
    return insets;
  }
  int winW = 0, winH = 0;
  SDL_Rect safe = {0};
  if (SDL_GetWindowSize(gSDLWindow, &winW, &winH) && winW > 0 && winH > 0 &&
      SDL_GetWindowSafeArea(gSDLWindow, &safe) && safe.w > 0 && safe.h > 0) {
    float fw = (float)winW;
    float fh = (float)winH;
    insets.left = (float)safe.x / fw;
    insets.top = (float)safe.y / fh;
    insets.right = (float)(winW - (safe.x + safe.w)) / fw;
    insets.bottom = (float)(winH - (safe.y + safe.h)) / fh;
  }
  return insets;
}

static void RefreshTouchLayout(void) {
  float lw = 640.0f;
  float lh = 480.0f;
  if (gGameView) {
    int paneNum = GetOverlayPaneNumber();
    if (paneNum >= 0 && paneNum < MAX_VIEWPORTS) {
      float paneW = gGameView->panes[paneNum].logicalWidth;
      float paneH = gGameView->panes[paneNum].logicalHeight;
      if (paneW > 1.0f && paneH > 1.0f) {
        lw = paneW;
        lh = paneH;
      }
    }
  }
  TouchSafeInsets insets = GetTouchSafeInsets();
  TouchContext context = GetCurrentTouchContext();
  TouchConfig cfg = GetCurrentTouchConfig();
  if (gTouchLayoutValid &&
      lw == gTouchLayoutLastW &&
      lh == gTouchLayoutLastH &&
      insets.left == gTouchLayoutLastInsets.left &&
      insets.right == gTouchLayoutLastInsets.right &&
      insets.top == gTouchLayoutLastInsets.top &&
      insets.bottom == gTouchLayoutLastInsets.bottom &&
      context == gTouchLayoutLastContext &&
      cfg.overlayMode == gTouchLayoutLastConfig.overlayMode &&
      cfg.racingLayout == gTouchLayoutLastConfig.racingLayout &&
      cfg.autoGas == gTouchLayoutLastConfig.autoGas &&
      cfg.opacity == gTouchLayoutLastConfig.opacity &&
      cfg.scale == gTouchLayoutLastConfig.scale) {
    return;
  }
  TouchControls_ComputeLayout(lw, lh, &insets, context, &cfg, &gTouchLayout);
  gTouchLayoutLastW = lw;
  gTouchLayoutLastH = lh;
  gTouchLayoutLastInsets = insets;
  gTouchLayoutLastContext = context;
  gTouchLayoutLastConfig = cfg;
  gTouchLayoutValid = true;
}

static void ApplySmokeTouchPreviewIfRequested(void) {
  const char *preview = GetSmokeTouchPreviewMode();
  if (!preview) {
    return;
  }
  if (SDL_strcmp(preview, "wheel") == 0 ||
      SDL_strcmp(preview, "floating") == 0 ||
      SDL_strcmp(preview, "arrows") == 0 ||
      SDL_strcmp(preview, "autogas") == 0 ||
      SDL_strcmp(preview, "menu") == 0) {
    gTouchState.visible = true;
    gUserPrefersGamepad = false;
  }
}

Boolean IsTouchControlsVisible(void) {
#if defined(__TVOS__)
  return false;
#else
  TouchConfig cfg = GetCurrentTouchConfig();
  if (cfg.overlayMode == kTouchOverlayMode_Off &&
      GetCurrentTouchContext() != kTouchContext_Menu) {
    return false;
  }
  return gTouchState.visible && !gUserPrefersGamepad && !gIsSelfRunningDemo;
#endif
}

void HideTouchControls(void) {
  TouchControls_Hide(&gTouchState);
  SDL_memset(gTouchNeedAnalog, 0, sizeof(gTouchNeedAnalog));
}

Boolean ConsumePendingBackgroundPause(void) {
  if (!gBackgroundPausePending) {
    return false;
  }
  gBackgroundPausePending = false;
  return true;
}

// Clear all input statics that outlive a session. On Android the process can be reused (main()
// re-runs after SDL_Quit()), so these file-scope statics survive into the next session while the
// SDL objects they name do not. Called once per session from InitInput, before any gamepad is
// opened, overwriting stale handles that belonged to the previous, already-torn-down SDL instance.
void ResetInputForNewSession(void) {
  SDL_memset(gGamepads, 0, sizeof(gGamepads));   // open=false, sdlGamepad=NULL for every slot
  gUserPrefersGamepad = false;
  gPlayerGamepadMappingLocked = false;
  gBackgroundPausePending = false;
  TouchControls_Reset(&gTouchState);
  gTouchLayoutValid = false;
  SDL_memset(gTouchNeedAnalog, 0, sizeof(gTouchNeedAnalog));
  InvalidateAllInputs();		// clear stale keyboard/mouse/need states (a key held at last exit would otherwise stick)
}

static void DeactivateTouchControls(bool prefersGamepad) {
  HideTouchControls();
  gUserPrefersGamepad = prefersGamepad;
}

static bool SDLCALL HandleAppLifecycleEvent(void* userdata, SDL_Event* event) {
  (void)userdata;

  switch (event->type) {
    case SDL_EVENT_TERMINATING:
      // Keep this as a fallback, but don't rely on it: mobile OSes may kill a
      // backgrounded process without another lifecycle callback.
      SavePlayerFile();
      break;

    case SDL_EVENT_WILL_ENTER_BACKGROUND:
      OGL_OnAppWillEnterBackground();
      SavePlayerFile();
      TouchControls_ClearFingers(&gTouchState);
      if (gIsInGame && !gNetGameInProgress && !gIsSelfRunningDemo &&
          !gSimulationPaused && !IsMenuOpen()) {
        // Auto-pause local races on backgrounding so mobile players do not resume
        // mid-crash, and so touch-only devices with Touch Overlay = Off can still
        // reach the pause menu without needing an on-screen Pause button.
        gBackgroundPausePending = true;
      }
      SetNetworkPowerMode(false);
      break;

    case SDL_EVENT_DID_ENTER_BACKGROUND:
      OGL_OnAppWillEnterBackground();
      TouchControls_ClearFingers(&gTouchState);
      SetNetworkPowerMode(false);
      break;

    case SDL_EVENT_DID_ENTER_FOREGROUND:
      OGL_OnAppDidEnterForeground();
      if (gNetGameInProgress)
        SetNetworkPowerMode(true);
      break;

    default:
      break;
  }

  return true;
}

void InstallInputEventWatch(void) {
  // Remove-then-add is idempotent and, crucially, self-heals across an SDL_Quit()/SDL_Init()
  // cycle: on Android the process can be reused (main() re-runs), and SDL_Quit() destroys the
  // event-watch list. A persistent "installed" flag would survive that and wrongly skip
  // re-registering, silently losing background/terminate autosave and the Wi-Fi lock. Removing a
  // watcher that isn't present is a harmless no-op.
  SDL_RemoveEventWatch(HandleAppLifecycleEvent, NULL);
  if (!SDL_AddEventWatch(HandleAppLifecycleEvent, NULL))
    SDL_Log("Could not install application lifecycle event watch: %s", SDL_GetError());
}

static void PruneGhostTouchFingers(void) {
#if !defined(__TVOS__)
  if (!gTouchState.visible) {
    return;
  }

  bool anyActive = false;
  for (int i = 0; i < TOUCH_MAX_FINGERS; i++) {
    if (gTouchState.fingers[i].active) {
      anyActive = true;
      break;
    }
  }
  if (!anyActive) {
    return;
  }

  TouchLiveFinger liveFingers[TOUCH_MAX_FINGERS * 2];
  int numLiveFingers = 0;

  int numDevices = 0;
  SDL_TouchID *devices = SDL_GetTouchDevices(&numDevices);
  if (devices) {
    for (int d = 0; d < numDevices; d++) {
      SDL_TouchID tid = devices[d];
      if (!TouchControls_IsDirectTouchDeviceAllowed(
              tid, SDL_GetTouchDeviceType(tid), SDL_GetTouchDeviceName(tid))) {
        continue;
      }
      int numFingers = 0;
      SDL_Finger **fingers = SDL_GetTouchFingers(tid, &numFingers);
      if (!fingers) {
        continue;
      }
      for (int f = 0;
           f < numFingers &&
           numLiveFingers < (int)(sizeof(liveFingers) / sizeof(liveFingers[0]));
           f++) {
        liveFingers[numLiveFingers].touchId = tid;
        liveFingers[numLiveFingers].fingerId = fingers[f]->id;
        numLiveFingers++;
      }
      SDL_free(fingers);
    }
    SDL_free(devices);
  }

  // 10 frames @ 60 Hz (~166 ms) grace period for OS gestures or transient drops.
  TouchControls_PruneMissingFingers(&gTouchState, liveFingers, numLiveFingers,
                                    10);
#endif
}

static void UpdateTouchInputNeeds(void) {
  const TouchOutputState *out = &gTouchState.output;

  bool active[NUM_CONTROL_NEEDS] = {0};
  float analog[NUM_CONTROL_NEEDS] = {0};

  if (IsTouchControlsVisible()) {
    if (gTouchLayout.context == kTouchContext_Racing) {
      float steer = out->steerX;
      float mag = SDL_fabsf(steer);
      if (mag > 0.0f) {
        if (mag > 1.0f) {
          mag = 1.0f;
        }
        if (steer < 0.0f) {
          analog[kNeed_Left] = mag;
          active[kNeed_Left] = (mag >= 0.35f);
        } else {
          analog[kNeed_Right] = mag;
          active[kNeed_Right] = (mag >= 0.35f);
        }
      }

      active[kNeed_Forward] = out->gas;
      analog[kNeed_Forward] = out->gas ? 1.0f : 0.0f;

      active[kNeed_Backward] = out->reverse;
      analog[kNeed_Backward] = out->reverse ? 1.0f : 0.0f;

      active[kNeed_Brakes] = out->brake;
      analog[kNeed_Brakes] = out->brake ? 1.0f : 0.0f;

      active[kNeed_ThrowForward] = out->throwForward;
      analog[kNeed_ThrowForward] = out->throwForward ? 1.0f : 0.0f;

      active[kNeed_ThrowBackward] = out->throwBackward;
      analog[kNeed_ThrowBackward] = out->throwBackward ? 1.0f : 0.0f;

      active[kNeed_CameraMode] = out->cameraMode;
      analog[kNeed_CameraMode] = out->cameraMode ? 1.0f : 0.0f;

      active[kNeed_RearView] = out->rearView;
      analog[kNeed_RearView] = out->rearView ? 1.0f : 0.0f;

      active[kNeed_UIPause] = out->pause;
      analog[kNeed_UIPause] = out->pause ? 1.0f : 0.0f;
    } else {
      active[kNeed_UIUp] = out->uiUp;
      active[kNeed_UIDown] = out->uiDown;
      active[kNeed_UILeft] = out->uiLeft;
      active[kNeed_UIRight] = out->uiRight;
      active[kNeed_UIConfirm] = out->uiConfirm;
      active[kNeed_UIBack] = out->uiBack;
    }
  }

  for (int i = 0; i < NUM_CONTROL_NEEDS; i++) {
    gTouchNeedAnalog[i] = analog[i];
    UpdateKeyState(&gTouchNeedStates[i], active[i]);
  }
}

void InvalidateNeedState(int need) {
  gNeedStates[need] = KEYSTATE_IGNOREHELD;
  gTouchNeedStates[need] = KEYSTATE_IGNOREHELD;
}

void InvalidateAllInputs(void) {
  _Static_assert(1 == sizeof(KeyState),
                 "sizeof(KeyState) has changed -- Rewrite this function "
                 "without SDL_memset()!");

  SDL_memset(gNeedStates, KEYSTATE_IGNOREHELD, NUM_CONTROL_NEEDS);
  SDL_memset(gTouchNeedStates, KEYSTATE_IGNOREHELD, NUM_CONTROL_NEEDS);
  SDL_memset(gTouchNeedAnalog, 0, sizeof(gTouchNeedAnalog));
  gTouchState.freshTapPending = false;
  SDL_memset(gKeyboardStates, KEYSTATE_IGNOREHELD, SDL_SCANCODE_COUNT);
  SDL_memset(gMouseButtonStates, KEYSTATE_IGNOREHELD,
             NUM_SUPPORTED_MOUSE_BUTTONS);

  for (int i = 0; i < MAX_LOCAL_PLAYERS; i++) {
    SDL_memset(gGamepads[i].needStates, KEYSTATE_IGNOREHELD, NUM_CONTROL_NEEDS);
  }
}

static void UpdateRawKeyboardStates(void) {
  int numkeys = 0;
  const bool *keystate = SDL_GetKeyboardState(&numkeys);

  int minNumKeys = GAME_MIN(numkeys, SDL_SCANCODE_COUNT);

  for (int i = 0; i < minNumKeys; i++)
    UpdateKeyState(&gKeyboardStates[i], keystate[i]);

  // fill out the rest
  for (int i = minNumKeys; i < SDL_SCANCODE_COUNT; i++)
    UpdateKeyState(&gKeyboardStates[i], false);
}

static void ParseAltEnter(void) {
  if (GetNewKeyState(SDL_SCANCODE_RETURN) &&
      (GetKeyState(SDL_SCANCODE_LALT) || GetKeyState(SDL_SCANCODE_RALT))) {
    gGamePrefs.fullscreen = !gGamePrefs.fullscreen;
    SetFullscreenMode(false);

    InvalidateAllInputs();
  }
}

static void UpdateMouseButtonStates(int mouseWheelDelta) {
  uint32_t mouseButtons = SDL_GetMouseState(NULL, NULL);

  for (int i = 1; i < NUM_SUPPORTED_MOUSE_BUTTONS_PURESDL;
       i++) // SDL buttons start at 1!
  {
    bool buttonBit = 0 != (mouseButtons & SDL_BUTTON_MASK(i));
    UpdateKeyState(&gMouseButtonStates[i], buttonBit);
  }

  // Fake buttons for mouse wheel up/down
  UpdateKeyState(&gMouseButtonStates[SDL_BUTTON_WHEELUP], mouseWheelDelta > 0);
  UpdateKeyState(&gMouseButtonStates[SDL_BUTTON_WHEELDOWN],
                 mouseWheelDelta < 0);
}

static void UpdateInputNeeds(void) {
  for (int i = 0; i < NUM_CONTROL_NEEDS; i++) {
    const InputBinding *kb = &gGamePrefs.bindings[i];

    bool downNow = false;

    for (int j = 0; j < MAX_BINDINGS_PER_NEED; j++) {
      int16_t scancode = kb->key[j];
      if (scancode && scancode < SDL_SCANCODE_COUNT) {
        downNow |= gKeyboardStates[scancode] & KEYSTATE_ACTIVE_BIT;
      }
    }

    //		downNow |= gMouseButtonStates[kb->mouseButton] &
    //KEYSTATE_ACTIVE_BIT;

    UpdateKeyState(&gNeedStates[i], downNow);
  }
}

static void UpdateGamepadSpecificInputNeeds(int gamepadNum) {
  Gamepad *gamepad = &gGamepads[gamepadNum];

  if (!gamepad->open) {
    return;
  }

  SDL_Gamepad *sdlGamepad = gamepad->sdlGamepad;

  for (int needNum = 0; needNum < NUM_CONTROL_NEEDS; needNum++) {
    const InputBinding *kb = &gGamePrefs.bindings[needNum];

    float deadZoneFrac = needNum >= NUM_REMAPPABLE_NEEDS
                             ? kJoystickDeadZoneFrac_UI
                             : kJoystickDeadZoneFrac;

    float actuation = 0;

    for (int buttonNum = 0; buttonNum < MAX_BINDINGS_PER_NEED; buttonNum++) {
      const PadBinding *pb = &kb->pad[buttonNum];
      int type = pb->type;

      if (type == kInputTypeButton) {
        if (0 != SDL_GetGamepadButton(sdlGamepad, pb->id)) {
          actuation = 1;
        }
      } else if (type == kInputTypeAxisPlus || type == kInputTypeAxisMinus) {
        int16_t axis = SDL_GetGamepadAxis(sdlGamepad, pb->id);
        float value = 0;

        // Normalize axis value to [0, 1]
        if (type == kInputTypeAxisPlus)
          value = axis * (1.0f / 32767.0f);
        else
          value = axis * (1.0f / -32768.0f);

        // Avoid magnitude bump when thumbstick is pushed past dead zone:
        // Bring magnitude from [kJoystickDeadZoneFrac, 1.0] to [0.0, 1.0].
        value = (value - deadZoneFrac) / (1.0f - deadZoneFrac);
        value = SDL_max(0, value); // clamp to 0 if within dead zone

#if _DEBUG
        GAME_ASSERT(value >= 0);
        GAME_ASSERT(value <= 1);
#endif

        actuation = SDL_max(actuation, value);
      }
    }

    gamepad->needAnalog[needNum] = actuation;

    UpdateKeyState(&gamepad->needStates[needNum], actuation >= .5f);
  }
}

#pragma mark -

/**********************/
/* PUBLIC FUNCTIONS   */
/**********************/

void DoSDLMaintenance(void) {
  gTextInput[0] = '\0';
  gMouseMotionNow = false;
  gTouchState.freshTapPending = false;
  int mouseWheelDelta = 0;

  // Keep layout fresh for finger hit-testing on this frame.
  RefreshTouchLayout();
  // Clear fingers held across a Menu/Racing switch now, before this frame's touch events,
  // so a tap on a newly opened menu in this frame isn't cleared along with them.
  TouchControls_SyncContext(&gTouchState, &gTouchLayout);

  /**********************/
  /* DO SDL MAINTENANCE */
  /**********************/

  SDL_PumpEvents();
  SDL_Event event;
  while (SDL_PollEvent(&event)) {
    switch (event.type) {
    case SDL_EVENT_QUIT:
      CleanQuit(); // throws Pomme::QuitRequest
      return;

    case SDL_EVENT_RENDER_DEVICE_RESET:
      // A replacement mobile GL context has none of the game's textures/display lists.
      // The renderer cannot reconstruct a live scene safely, so preserve user/network
      // state and leave cleanly instead of continuing into a black screen or GL assert.
      SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "The OpenGL context was lost and recreated by the OS");
      SavePlayerFile();
      EndNetworkGame();
      ShutdownNetworkManager();
      SDL_ShowSimpleMessageBox(
          SDL_MESSAGEBOX_ERROR,
          GAME_FULL_NAME,
          "The graphics context was reset by the operating system. Your progress was saved; please reopen the game.",
          NULL);
      ExitToShell();
      return;

    // Direct touchscreen input (strictly gated on direct touchscreens; never
    // activated by motion, trackpads, mouse/pen-emulated touch, or external pads).
    case SDL_EVENT_FINGER_DOWN: {
#if !defined(__TVOS__)
      SDL_TouchID tid = event.tfinger.touchID;
      SDL_TouchDeviceType dtype = SDL_GetTouchDeviceType(tid);
      const char *dname = SDL_GetTouchDeviceName(tid);
      TouchConfig cfg = GetCurrentTouchConfig();
      bool wasVisible = gTouchState.visible;
      if (TouchControls_HandleFingerDown(
              &gTouchState, &cfg, gTouchLayoutValid ? &gTouchLayout : NULL,
              tid, dtype, dname, event.tfinger.fingerID, event.tfinger.x,
              event.tfinger.y)) {
        gUserPrefersGamepad = false;
        if (!wasVisible) {
          SDL_Log("Touch overlay activated: touchID=%llu type=%d name='%s'",
                  (unsigned long long)tid, (int)dtype, dname ? dname : "");
        }
      } else {
        static SDL_TouchID sLastRejectedTouchID = 0;
        if (tid != sLastRejectedTouchID) {
          sLastRejectedTouchID = tid;
          SDL_Log("Touch FINGER_DOWN ignored: touchID=%llu type=%d name='%s' mode=%u",
                  (unsigned long long)tid, (int)dtype, dname ? dname : "",
                  (unsigned)cfg.overlayMode);
        }
      }
#endif
      break;
    }

    case SDL_EVENT_FINGER_MOTION: {
#if !defined(__TVOS__)
      SDL_TouchID tid = event.tfinger.touchID;
      TouchControls_HandleFingerMotion(
          &gTouchState, gTouchLayoutValid ? &gTouchLayout : NULL, tid,
          SDL_GetTouchDeviceType(tid), SDL_GetTouchDeviceName(tid),
          event.tfinger.fingerID, event.tfinger.x, event.tfinger.y);
#endif
      break;
    }

    case SDL_EVENT_FINGER_UP:
    case SDL_EVENT_FINGER_CANCELED: {
#if !defined(__TVOS__)
      TouchControls_HandleFingerUp(&gTouchState, event.tfinger.touchID,
                                   event.tfinger.fingerID);
#endif
      break;
    }

    case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
      CleanQuit(); // throws Pomme::QuitRequest
      return;

    case SDL_EVENT_WINDOW_RESIZED:
      gTouchLayoutValid = false;
      break;

    case SDL_EVENT_WINDOW_FOCUS_LOST:
    case SDL_EVENT_WINDOW_MINIMIZED:
      // Reset active touch fingers to prevent stuck controls across focus loss.
      TouchControls_ClearFingers(&gTouchState);
      break;

    case SDL_EVENT_TEXT_INPUT:
      SDL_snprintf(gTextInput, sizeof(gTextInput), "%s", event.text.text);
      break;

    case SDL_EVENT_MOUSE_BUTTON_DOWN:
      if (event.button.which != SDL_TOUCH_MOUSEID) {
        DeactivateTouchControls(false);
      }
      break;

    case SDL_EVENT_MOUSE_MOTION:
      if (event.motion.which != SDL_TOUCH_MOUSEID) {
        gMouseMotionNow = true;
        TouchControls_HandleMouseMotion(&gTouchState, event.motion.xrel,
                                        event.motion.yrel);
      }
      break;

    case SDL_EVENT_MOUSE_WHEEL:
      mouseWheelDelta += event.wheel.y;
      mouseWheelDelta += event.wheel.x;
      if (event.wheel.which != SDL_TOUCH_MOUSEID) {
        DeactivateTouchControls(false);
      }
      break;

    case SDL_EVENT_GAMEPAD_ADDED:
      TryOpenGamepadFromJoystick(event.gdevice.which);
      break;

    case SDL_EVENT_GAMEPAD_REMOVED:
      OnJoystickRemoved(event.gdevice.which);
      break;

    case SDL_EVENT_GAMEPAD_REMAPPED:
      SDL_Log("Gamepad device remapped! %d", event.gdevice.which);
      break;

    case SDL_EVENT_KEY_DOWN:
      // Ignore OS key auto-repeat so a held key doesn't spam teardowns.
      if (!event.key.repeat) {
        DeactivateTouchControls(false);
      }
      break;

    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_TOUCHPAD_DOWN:
      DeactivateTouchControls(true);
      break;

    case SDL_EVENT_GAMEPAD_AXIS_MOTION:
      if (SDL_abs(event.gaxis.value) > 4000) {
        DeactivateTouchControls(true);
      }
      break;
    }
  }

  // Smoke-only visual preview hook (no-op unless --smoke-test-frames + env set).
  ApplySmokeTouchPreviewIfRequested();
  RefreshTouchLayout();

  // Prune any stuck/ghost touch fingers and evaluate touch outputs for this frame.
  PruneGhostTouchFingers();
  {
    TouchConfig cfg = GetCurrentTouchConfig();
    TouchControls_Evaluate(&gTouchState, &cfg, &gTouchLayout);
  }
  UpdateTouchInputNeeds();

  // Refresh the state of each individual keyboard key
  UpdateRawKeyboardStates();

  // On ALT+ENTER, toggle fullscreen, and ignore ENTER until keyup
  ParseAltEnter();

  // Refresh the state of each mouse button
  UpdateMouseButtonStates(mouseWheelDelta);

  // Refresh the state of each input need
  UpdateInputNeeds();

  //-------------------------------------------------------------------------
  // Multiplayer gamepad input
  //-------------------------------------------------------------------------

  for (int gamepadNum = 0; gamepadNum < MAX_LOCAL_PLAYERS; gamepadNum++) {
    UpdateGamepadSpecificInputNeeds(gamepadNum);
  }

  /*******************/
  /* CHECK FOR CMD+Q */
  /*******************/
  // When in-game, take a different path (see PlayArea)

  if ((!gIsInGame || gSimulationPaused) && IsCmdQPressed()) {
    CleanQuit();
  }
}

#pragma mark -

Boolean GetKeyState(uint16_t sdlScancode) {
  if (sdlScancode >= SDL_SCANCODE_COUNT)
    return false;
  return 0 != (gKeyboardStates[sdlScancode] & KEYSTATE_ACTIVE_BIT);
}

Boolean GetNewKeyState(uint16_t sdlScancode) {
  if (sdlScancode >= SDL_SCANCODE_COUNT)
    return false;
  return gKeyboardStates[sdlScancode] == KEYSTATE_PRESSED;
}

#pragma mark -

Boolean GetClickState(int mouseButton) {
  if (mouseButton < 0 || mouseButton >= NUM_SUPPORTED_MOUSE_BUTTONS)
    return false;
  return 0 != (gMouseButtonStates[mouseButton] & KEYSTATE_ACTIVE_BIT);
}

Boolean GetNewClickState(int mouseButton) {
  if (mouseButton < 0 || mouseButton >= NUM_SUPPORTED_MOUSE_BUTTONS)
    return false;
  return gMouseButtonStates[mouseButton] == KEYSTATE_PRESSED;
}

#pragma mark -

Boolean GetNeedState(int needID, int playerID) {
  GAME_ASSERT(playerID >= 0);
  GAME_ASSERT(playerID < MAX_LOCAL_PLAYERS);
  GAME_ASSERT(needID >= 0);
  GAME_ASSERT(needID < NUM_CONTROL_NEEDS);

  if (playerID == 0 && (gTouchNeedStates[needID] & KEYSTATE_ACTIVE_BIT)) {
    return true;
  }

  const Gamepad *gamepad = &gGamepads[playerID];

  if (gamepad->open && (gamepad->needStates[needID] & KEYSTATE_ACTIVE_BIT)) {
    return true;
  }

  // Fallback to KB/M
  if (gNumLocalPlayers <= 1 || gamepad->fallbackToKeyboard) {
    return gNeedStates[needID] & KEYSTATE_ACTIVE_BIT;
  }

  return false;
}

Boolean GetNeedStateAnyP(int needID) {
  GAME_ASSERT(needID >= 0);
  GAME_ASSERT(needID < NUM_CONTROL_NEEDS);

  if (gTouchNeedStates[needID] & KEYSTATE_ACTIVE_BIT) {
    return true;
  }

  for (int i = 0; i < MAX_LOCAL_PLAYERS; i++) {
    if (gGamepads[i].open &&
        (gGamepads[i].needStates[needID] & KEYSTATE_ACTIVE_BIT)) {
      return true;
    }
  }

  // Fallback to KB/M
  return gNeedStates[needID] & KEYSTATE_ACTIVE_BIT;
}

Boolean GetNewNeedState(int needID, int playerID) {
  GAME_ASSERT(playerID >= 0);
  GAME_ASSERT(playerID < MAX_LOCAL_PLAYERS);
  GAME_ASSERT(needID >= 0);
  GAME_ASSERT(needID < NUM_CONTROL_NEEDS);

  if (playerID == 0 && gTouchNeedStates[needID] == KEYSTATE_PRESSED) {
    return true;
  }

  const Gamepad *gamepad = &gGamepads[playerID];

  if (gamepad->open && gamepad->needStates[needID] == KEYSTATE_PRESSED) {
    return true;
  }

  // Fallback to KB/M
  if (gNumLocalPlayers <= 1 || gamepad->fallbackToKeyboard) {
    return gNeedStates[needID] == KEYSTATE_PRESSED;
  }

  return false;
}

Boolean GetNewNeedStateAnyP(int needID) {
  GAME_ASSERT(needID >= 0);
  GAME_ASSERT(needID < NUM_CONTROL_NEEDS);

  if (gTouchNeedStates[needID] == KEYSTATE_PRESSED) {
    return true;
  }

  for (int i = 0; i < MAX_LOCAL_PLAYERS; i++) {
    if (gGamepads[i].open &&
        (gGamepads[i].needStates[needID] == KEYSTATE_PRESSED)) {
      return true;
    }
  }

  // Fallback to KB/M
  return gNeedStates[needID] == KEYSTATE_PRESSED;
}

static float GetAnalogValue(int needID, int playerID) {
  GAME_ASSERT(playerID >= 0);
  GAME_ASSERT(playerID < MAX_LOCAL_PLAYERS);
  GAME_ASSERT(needID >= 0);
  GAME_ASSERT(needID < NUM_CONTROL_NEEDS);

  const Gamepad *gamepad = &gGamepads[playerID];

  float value = ResolveAnalogInput(
      gNeedStates[needID], gNumLocalPlayers <= 1 || gamepad->fallbackToKeyboard,
      gamepad->open, gamepad->needAnalog[needID]);
  if (playerID == 0 && gTouchNeedAnalog[needID] > value) {
    value = gTouchNeedAnalog[needID];
  }
  return value;
}

float GetNeedAxis1D(int negativeNeedID, int positiveNeedID, int playerID) {
  float neg = GetAnalogValue(negativeNeedID, playerID);
  float pos = GetAnalogValue(positiveNeedID, playerID);

  if (neg > pos) {
    return -neg;
  } else {
    return pos;
  }
}

#if 0
OGLPolar2D GetNeedAxis2D(int negXID, int posXID, int negYID, int posYID)
{
	float deadZone = negXID < NUM_REMAPPABLE_NEEDS ? kJoystickDeadZoneFrac : kJoystickDeadZoneFrac_UI;

	float negX = GetAnalogValue(negXID, true);
	float posX = GetAnalogValue(posXID, true);
	float x = negX > posX? -negX: posX;

	float negY = GetAnalogValue(negYID, true);
	float posY = GetAnalogValue(posYID, true);
	float y = negY > posY? -negY: posY;

	float mag = SDL_sqrtf(SQUARED(x) + SQUARED(y));
	if (mag < deadZone)
	{
		mag = 0;
	}
	else
	{
		mag = (mag - deadZone) / (1.0f - deadZone);
		mag = SDL_min(mag, 1);		// clamp to 0..1
	}

	float angle = SDL_atan2f(y, x);
	return (OGLPolar2D) { .a=angle, .r=mag };
}
#endif

Boolean IsAnyNewInput(void)
{
	// Check any key press
	for (int i = 0; i < SDL_SCANCODE_COUNT; i++)
	{
		if (GetNewKeyState(i))
			return true;
	}

	// Check any mouse click
	for (int i = 1; i < NUM_SUPPORTED_MOUSE_BUTTONS_PURESDL; i++)
	{
		if (GetNewClickState(i))
			return true;
	}

	// Check any gamepad button
	for (int i = 0; i < MAX_LOCAL_PLAYERS; i++)
	{
		if (gGamepads[i].open && gGamepads[i].sdlGamepad)
		{
			SDL_Gamepad* gamepad = gGamepads[i].sdlGamepad;
			
			for (int btn = 0; btn < SDL_GAMEPAD_BUTTON_COUNT; btn++)
			{
				if (SDL_GetGamepadButton(gamepad, btn))
					return true;
			}
			
			// Optional: Check axis movement (threshold > 0.5 to coincide with digital input feel)
			for (int axis = 0; axis < SDL_GAMEPAD_AXIS_COUNT; axis++)
			{
				if (SDL_abs(SDL_GetGamepadAxis(gamepad, axis)) > 16000)
					return true;
			}
		}
	}

	// Check direct touchscreen tap (e.g. dismissing the attract-mode demo)
	if (TouchControls_ConsumeFreshTap(&gTouchState))
		return true;

	return false;
}

Boolean UserWantsOut(void) {
  // kNeed_UIConfirm (A button) only for splash screens, NOT during gameplay
  // (A button conflicts with Forward/Throw gameplay inputs)
  if (!gIsInGame && GetNewNeedStateAnyP(kNeed_UIConfirm)) {
    return true;
  }
  // kNeed_UIBack (B button / Escape) - only exit when NOT in game
  // During gameplay, ESC should trigger pause (handled by schedulePause), not
  // exit
  if (!gIsInGame && GetNewNeedStateAnyP(kNeed_UIBack)) {
    return true;
  }
  // Start dismisses splash/help/win screens, while gameplay still routes it to pause.
  if (!gIsInGame && GetNewNeedStateAnyP(kNeed_UIPause)) {
    return true;
  }
  // Direct touchscreen tap dismisses splash/help/credits/win screens cleanly.
  if (!gIsInGame && TouchControls_ConsumeFreshTap(&gTouchState)) {
    return true;
  }
  return false;
}

Boolean IsCmdQPressed(void) {
#if __APPLE__
  return (GetKeyState(SDL_SCANCODE_LGUI) || GetKeyState(SDL_SCANCODE_RGUI)) &&
         GetNewKeyState(SDL_GetScancodeFromKey(SDLK_Q, NULL));
#else
  // on non-mac systems, alt-f4 is handled by the system
  return false;
#endif
}

Boolean IsCheatKeyComboDown(void) {
  // The original Mac version used B-R-I, but some cheap PC keyboards can't
  // register this particular key combo, so C-M-R is available as an
  // alternative.
  return (GetKeyState(SDL_SCANCODE_B) && GetKeyState(SDL_SCANCODE_R) &&
          GetKeyState(SDL_SCANCODE_I)) ||
         (GetKeyState(SDL_SCANCODE_C) && GetKeyState(SDL_SCANCODE_M) &&
          GetKeyState(SDL_SCANCODE_R));
}

#pragma mark -

OGLVector2D GetAnalogSteering(int playerID) {
  return (OGLVector2D){
      .x = GetNeedAxis1D(kNeed_Left, kNeed_Right, playerID),
      .y = GetNeedAxis1D(kNeed_Forward, kNeed_Backward, playerID)};
}

#pragma mark -

/****************************** SDL JOYSTICK FUNCTIONS
 * ********************************/

int GetNumGamepads(void) {
  int count = 0;

#if 0
	for (int i = 0; i < SDL_NumJoysticks(); ++i)
	{
		if (SDL_IsGameController(i))
		{
			count++;
		}
	}
#else
  for (int i = 0; i < MAX_LOCAL_PLAYERS; i++) {
    if (gGamepads[i].open) {
      count++;
    }
  }
#endif

  return count;
}

SDL_Gamepad *GetGamepad(int n) {
  if (n < 0 || n >= MAX_LOCAL_PLAYERS) { // n is a local gamepad slot
    return NULL;
  }

  if (gGamepads[n].open) {
    return gGamepads[n].sdlGamepad;
  } else {
    return NULL;
  }
}

static int FindFreeGamepadSlot() {
  for (int i = 0; i < MAX_LOCAL_PLAYERS; i++) {
    if (!gGamepads[i].open) {
      return i;
    }
  }

  return -1;
}

static SDL_Gamepad *TryOpenGamepadFromJoystick(SDL_JoystickID joystickID) {
  int gamepadSlot = -1;

  // Check if already open
  for (int i = 0; i < MAX_LOCAL_PLAYERS; i++) {
    if (gGamepads[i].open &&
        SDL_GetGamepadID(gGamepads[i].sdlGamepad) == joystickID)
      return NULL;
  }

  // Slot Allocation Logic (remotes go in the highest free slot so real gamepads take P1)
  const char *name = SDL_GetJoystickNameForID(joystickID);
  bool isRemote = (name && SDL_strstr(name, "Remote") != NULL);

  if (isRemote) {
    for (int i = MAX_LOCAL_PLAYERS - 1; i >= 0; i--) {
      if (!gGamepads[i].open) {
        gamepadSlot = i;
        break;
      }
    }
  } else {
    gamepadSlot = FindFreeGamepadSlot();
  }

  if (gamepadSlot < 0) {
    SDL_Log("All gamepad slots used up.");
    return NULL;
  }

  // If we can't get an SDL_Gamepad from that joystick, don't bother
  if (!SDL_IsGamepad(joystickID)) {
    return NULL;
  }

  // Use this one
  SDL_Gamepad *sdlGamepad = SDL_OpenGamepad(joystickID);
  if (!sdlGamepad) {
    SDL_Log("Could not open joystick %d as a gamepad: %s", joystickID,
            SDL_GetError());
    return NULL;
  }

  // Assign player ID
  SDL_SetGamepadPlayerIndex(sdlGamepad, gamepadSlot);

  gGamepads[gamepadSlot] = (Gamepad){
      .open = true,
      .sdlGamepad = sdlGamepad,
  };

  SDL_Log("Opened joystick %d as gamepad: %s\n", joystickID,
          SDL_GetGamepadName(gGamepads[gamepadSlot].sdlGamepad));

  return gGamepads[gamepadSlot].sdlGamepad;
}

static SDL_Gamepad *TryOpenAnyUnusedGamepad(bool showMessage) {
  int numJoysticks = 0;
  int numJoysticksAlreadyInUse = 0;

  SDL_JoystickID *joysticks = SDL_GetJoysticks(&numJoysticks);
  SDL_Gamepad *newGamepad = NULL;

  for (int i = 0; i < numJoysticks; ++i) {
    SDL_JoystickID joystickID = joysticks[i];

    // Usable as an SDL_Gamepad?
    if (!SDL_IsGamepad(joystickID)) {
      continue;
    }

    // Already in use?
    if (GetGamepadSlotFromJoystick(joystickID) >= 0) {
      numJoysticksAlreadyInUse++;
      continue;
    }

    // Use this one
    newGamepad = TryOpenGamepadFromJoystick(joystickID);
    if (newGamepad) {
      break;
    }
  }

  if (newGamepad) {
    // OK
  } else if (numJoysticksAlreadyInUse == numJoysticks) {
    // No-op; All joysticks already in use (or there might be zero joysticks)
  } else {
    SDL_Log("%d joysticks found, but none is suitable as an SDL_Gamepad.",
            numJoysticks);
    if (showMessage) {
      char messageBuf[1024];
      SDL_snprintf(messageBuf, sizeof(messageBuf),
                   "The game does not support your controller yet (\"%s\").\n\n"
                   "You can play with the keyboard and mouse instead. Sorry!",
                   SDL_GetJoystickNameForID(joysticks[0]));
      SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_WARNING,
                               "Controller not supported", messageBuf,
                               gSDLWindow);
    }
  }

  SDL_free(joysticks);

  return newGamepad;
}

void Rumble(float strength, uint32_t ms) {
#if 0 // TODO: Rumble for specific player
	if (NULL == gSDLController || !gGamePrefs.gamepadRumble)
		return;

	SDL_GamepadRumble(gSDLController, (Uint16)(strength * 65535), (Uint16)(strength * 65535), ms);
#endif
}

static int GetGamepadSlotFromJoystick(SDL_JoystickID joystickID) {
  for (int i = 0; i < MAX_LOCAL_PLAYERS; i++) {
    if (gGamepads[i].open &&
        SDL_GetGamepadID(gGamepads[i].sdlGamepad) == joystickID) {
      return i;
    }
  }

  return -1;
}

static void CloseGamepad(int gamepadSlot) {
  GAME_ASSERT(gGamepads[gamepadSlot].open);
  GAME_ASSERT(gGamepads[gamepadSlot].sdlGamepad);

  SDL_CloseGamepad(gGamepads[gamepadSlot].sdlGamepad);
  gGamepads[gamepadSlot].open = false;
  gGamepads[gamepadSlot].sdlGamepad = NULL;
}

static void MoveGamepad(int oldSlot, int newSlot) {
  if (oldSlot == newSlot)
    return;

  SDL_Log("Remapped player gamepad %d ---> %d", oldSlot, newSlot);

  gGamepads[newSlot] = gGamepads[oldSlot];

  // TODO: Does this actually work??
  if (gGamepads[newSlot].open) {
    SDL_SetGamepadPlayerIndex(gGamepads[newSlot].sdlGamepad, newSlot);
  }

  // Clear duplicate slot so we don't read it by mistake in the future
  gGamepads[oldSlot].open = false;
  gGamepads[oldSlot].sdlGamepad = NULL;
}

static void CompactGamepadSlots(void) {
  int writeIndex = 0;

  for (int i = 0; i < MAX_LOCAL_PLAYERS; i++) {
    GAME_ASSERT(writeIndex <= i);

    if (gGamepads[i].open) {
      MoveGamepad(i, writeIndex);
      writeIndex++;
    }
  }
}

static void TryFillUpVacantGamepadSlots(void) {
  while (TryOpenAnyUnusedGamepad(false) != NULL) {
    // Successful; there might be more joysticks available, keep going
  }
}

static void OnJoystickRemoved(SDL_JoystickID joystickID) {
  int gamepadSlot = GetGamepadSlotFromJoystick(joystickID);

  if (gamepadSlot >= 0) // we're using this joystick
  {
    SDL_Log("Joystick %d was removed, was used by gamepad slot #%d", joystickID,
            gamepadSlot);

    // Nuke reference to this gamepad
    CloseGamepad(gamepadSlot);
  }

  if (!gPlayerGamepadMappingLocked) {
    CompactGamepadSlots();
  }

  // Fill up any gamepad slots that are vacant
  TryFillUpVacantGamepadSlots();
}

void LockPlayerGamepadMapping(void) {
  int keyboardPlayer = gNumLocalPlayers - 1;

  for (int i = 0; i < MAX_LOCAL_PLAYERS; i++) {
    gGamepads[i].fallbackToKeyboard = (i == keyboardPlayer);
  }

  gPlayerGamepadMappingLocked = true;
}

void UnlockPlayerGamepadMapping(void) {
  gPlayerGamepadMappingLocked = false;
  CompactGamepadSlots();
  TryFillUpVacantGamepadSlots();
}

const char *GetPlayerName(int whichPlayer) {
  static char playerName[64];

  SDL_snprintf(playerName, sizeof(playerName), "%s %d", Localize(STR_PLAYER),
               whichPlayer + 1);

  return playerName;
}

const char *GetPlayerNameWithInputDeviceHint(int whichPlayer) {
  static char playerName[128];

  playerName[0] = '\0';

  snprintfcat(playerName, sizeof(playerName), "%s %d", Localize(STR_PLAYER),
              whichPlayer + 1);

  if (gGameMode == GAME_MODE_CAPTUREFLAG) {
    snprintfcat(playerName, sizeof(playerName), ", %s",
                Localize(gPlayerInfo[whichPlayer].team == 0 ? STR_RED_TEAM
                                                            : STR_GREEN_TEAM));
  }

  bool enoughGamepads = GetNumGamepads() >= gNumLocalPlayers;

  if (!enoughGamepads) {
    // whichPlayer can be a network player number (up to MAX_PLAYERS-1), but
    // gGamepads[] is indexed by local slot.
    int localSlot = GetLocalSlotForPlayer(whichPlayer);
    bool hasGamepad = localSlot >= 0 && gGamepads[localSlot].open;
    snprintfcat(playerName, sizeof(playerName), "\n[%s]",
                Localize(hasGamepad ? STR_GAMEPAD : STR_KEYBOARD));
  }

  return playerName;
}

#pragma mark -

void ResetDefaultKeyboardBindings(void) {
  for (int i = 0; i < NUM_CONTROL_NEEDS; i++) {
    SDL_memcpy(gGamePrefs.bindings[i].key, kDefaultInputBindings[i].key,
               sizeof(gGamePrefs.bindings[i].key));
  }
}

void ResetDefaultGamepadBindings(void) {
  for (int i = 0; i < NUM_CONTROL_NEEDS; i++) {
    SDL_memcpy(gGamePrefs.bindings[i].pad, kDefaultInputBindings[i].pad,
               sizeof(gGamePrefs.bindings[i].pad));
  }
}

void ResetDefaultMouseBindings(void) {
  for (int i = 0; i < NUM_CONTROL_NEEDS; i++) {
    gGamePrefs.bindings[i].mouseButton = kDefaultInputBindings[i].mouseButton;
  }
}

// Context-aware prehistoric touch overlay renderer.
void DrawVirtualGamepad(void) {
  if (gAtlases[SPRITE_GROUP_GAMEPAD] == NULL || !gDrawingOverlayPane) {
    return;
  }

  if (!IsTouchControlsVisible()) {
    return;
  }

  if (!gTouchLayoutValid) {
    RefreshTouchLayout();
  }

  // Set 2D projection for overlay
  OGL_PushState();
  OGL_SetProjection(kProjectionType2DOrthoCentered);
  OGL_SetDepthTest(false);
  OGL_SetDepthMask(false);
  OGL_SetCullFace(false);
  OGL_DisableLighting();
  OGL_SetBlend(true);
  OGL_SetBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
  OGL_SetAlphaTest(false);

  const uint32_t flags = kTextMeshKeepCurrentProjection;
  const uint8_t opacityLevel = gGamePrefs.touchOpacity;
  const OGLColorRGB kIdleTint = {0.93f, 0.93f, 0.95f};
  const OGLColorRGB kPressedTint = {1.0f, 1.0f, 1.0f};

  // Steering stick (Wheel Stick or Floating Stick)
  if (gTouchLayout.stick.enabled) {
    const TouchStickSpec *st = &gTouchLayout.stick;
    const bool active = gTouchState.stickFingerActive;
    float baseX = (st->floating && active) ? gTouchState.stickAnchorX : st->restX;
    float baseY = (st->floating && active) ? gTouchState.stickAnchorY : st->restY;

    float alpha = TouchControls_GetOpacityAlpha(opacityLevel, active);
    if (st->floating && !active) {
      alpha *= 0.55f;
    }

    float ringScale = st->ringDiameter / TOUCH_SPRITE_CELL_SIZE;
    float nubScale =
        (st->nubDiameter / TOUCH_SPRITE_CELL_SIZE) * (active ? 0.94f : 1.0f);

    gGlobalTransparency = alpha;
    gGlobalColorFilter = active ? kPressedTint : kIdleTint;
    DrawSprite2(SPRITE_GROUP_GAMEPAD, GAMEPAD_SObjType_StickBase, baseX, baseY,
                ringScale, ringScale, 0, flags);
    DrawSprite2(SPRITE_GROUP_GAMEPAD, GAMEPAD_SObjType_StickNub,
                baseX + gTouchState.stickX * st->maxTravel,
                baseY + gTouchState.stickY * st->maxTravel, nubScale, nubScale,
                0, flags);
  }

  // Context-aware buttons (Menu D-pad/Confirm/Back or Racing pedals/weapons/utility)
  for (int i = 0; i < gTouchLayout.numButtons; i++) {
    const TouchButtonSpec *btn = &gTouchLayout.buttons[i];
    bool pressed = (btn->control > kTouchControl_None &&
                    btn->control < NUM_TOUCH_CONTROLS)
                       ? gTouchState.controlPressed[btn->control]
                       : false;

    float alpha = TouchControls_GetOpacityAlpha(opacityLevel, pressed);
    float scale =
        (btn->diameter / TOUCH_SPRITE_CELL_SIZE) * (pressed ? 0.92f : 1.0f);

    gGlobalTransparency = alpha;
    gGlobalColorFilter = pressed ? kPressedTint : kIdleTint;
    DrawSprite2(SPRITE_GROUP_GAMEPAD, btn->spriteId, btn->cx, btn->cy, scale,
                scale, 0, flags);
  }

  gGlobalColorFilter = (OGLColorRGB){1, 1, 1};
  gGlobalTransparency = 1.0f;
  OGL_SetBlend(false);
  OGL_SetDepthMask(true);
  OGL_PopState();
}

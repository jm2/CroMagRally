#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef uint8_t KeyState;

enum {
  KEYSTATE_ACTIVE_BIT = 0b001,
  KEYSTATE_CHANGE_BIT = 0b010,
  KEYSTATE_IGNORE_BIT = 0b100,

  KEYSTATE_OFF = 0b000,
  KEYSTATE_PRESSED = KEYSTATE_ACTIVE_BIT | KEYSTATE_CHANGE_BIT,
  KEYSTATE_HELD = KEYSTATE_ACTIVE_BIT,
  KEYSTATE_UP = KEYSTATE_OFF | KEYSTATE_CHANGE_BIT,
  KEYSTATE_IGNOREHELD = KEYSTATE_OFF | KEYSTATE_IGNORE_BIT,
};

void UpdateKeyState(KeyState* state, bool downNow);
float ResolveAnalogInput(KeyState keyboardState, bool allowKeyboard,
                        bool gamepadOpen, float gamepadValue);

// Rising edges of a bitfield sampled once per rendered frame but consumed once per
// simulation tick (or uplink packet), which may run zero, one or several times per frame.
// A press is reported to exactly one consumer: it is held until taken, and taking clears it.
typedef struct {
  uint32_t level;       // bits down at the last sample
  uint32_t pendingNew;  // bits that went down since the last take
} InputEdgeLatch;

void InputEdgeLatch_Reset(InputEdgeLatch* latch);
void InputEdgeLatch_Sample(InputEdgeLatch* latch, uint32_t level);
uint32_t InputEdgeLatch_Take(InputEdgeLatch* latch);

// Take for an uplink packet: returns the presses since the last take, and sets *held to
// the bits down now plus those presses (a tap already released is still sent as held).
uint32_t InputEdgeLatch_TakeUplink(InputEdgeLatch* latch, uint32_t* held);

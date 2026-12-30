#include "inputstate.h"

void UpdateKeyState(KeyState* state, bool downNow)
{
  switch (*state)
  {
  case KEYSTATE_HELD:
  case KEYSTATE_PRESSED:
    *state = downNow ? KEYSTATE_HELD : KEYSTATE_UP;
    break;

  case KEYSTATE_OFF:
  case KEYSTATE_UP:
  default:
    *state = downNow ? KEYSTATE_PRESSED : KEYSTATE_OFF;
    break;

  case KEYSTATE_IGNOREHELD:
    *state = downNow ? KEYSTATE_IGNOREHELD : KEYSTATE_OFF;
    break;
  }
}

float ResolveAnalogInput(KeyState keyboardState, bool allowKeyboard,
                        bool gamepadOpen, float gamepadValue)
{
  if (allowKeyboard && (keyboardState & KEYSTATE_ACTIVE_BIT))
    return 1.0f;

  return gamepadOpen ? gamepadValue : 0.0f;
}

void InputEdgeLatch_Reset(InputEdgeLatch* latch)
{
  latch->level = 0;
  latch->pendingNew = 0;
}

void InputEdgeLatch_Sample(InputEdgeLatch* latch, uint32_t level)
{
  latch->pendingNew |= (level ^ latch->level) & level;
  latch->level = level;
}

uint32_t InputEdgeLatch_Take(InputEdgeLatch* latch)
{
  uint32_t edges = latch->pendingNew;
  latch->pendingNew = 0;
  return edges;
}

uint32_t InputEdgeLatch_TakeUplink(InputEdgeLatch* latch, uint32_t* held)
{
  uint32_t edges = InputEdgeLatch_Take(latch);
  *held = latch->level | edges;
  return edges;
}

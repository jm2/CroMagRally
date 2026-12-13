//
// interpolation.h
//
// Render-only interpolation for the fixed race tick (see simtick.h). At the start of each
// tick the simulation's object and camera transforms are snapshotted; a rendered frame
// then draws everything blended between that snapshot and the current state. The blended
// transforms are swapped in just for the draw and the simulation's own are put back right
// after, so the simulation never sees them.
//

#pragma once

#include "game.h"

// Call at the start of every race tick, before anything moves.
void InterpolationSnapshotTick(void);

// Forget the previous tick's cameras (a new race, or the cameras were reset).
void InterpolationReset(void);

// Swap blended transforms in for drawing (alpha = how far the wall clock is into the next
// tick, 0..1), and put the simulation's back. Nothing happens for alpha >= 1.
void InterpolationBeginDraw(float alpha);
void InterpolationEndDraw(void);

// DrawObjects rebuilt this node's transform for drawing (it turns to face the camera):
// blend its position again, keeping the freshly aimed rotation.
void InterpolationNodeRebuiltForDraw(ObjNode *theNode);

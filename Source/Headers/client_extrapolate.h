#pragma once

#include <stdbool.h>

//
// CLIENT VISUAL EXTRAPOLATION: HOW FAR THE PICTURE RUNS AHEAD OF THE SIMULATION
//
// A client's simulation holds when it has no host frame to apply. Rather than freeze the
// picture, the display runs ahead of the simulation: NetSmooth.c draws each car where its last
// step's motion would take it, without touching the simulation. This tracks how far ahead, in
// frames (the lead):
//
//  - A hold adds a frame of lead, up to CLIENT_EXTRAP_MAX_FRAMES. A hold at the cap is a
//    visible freeze: the picture stops, as it always did.
//  - A frame that applies several host frames (catch-up) pays lead back, one frame for each
//    step beyond the first, so the picture keeps moving forward one frame per frame while the
//    simulation catches up under it, and never jumps back in time.
//  - A frame that applies one host frame while lead remains pays back CLIENT_EXTRAP_DECAY of a
//    frame (the picture runs that much slow for a moment), so lead can't settle on top of the
//    frames the playout reserve keeps in hand.
//
// The guess is wrong when a car turns, brakes or crashes during the gap; the picture then
// corrects toward where the simulation puts the car as the lead is paid back.
//

#define CLIENT_EXTRAP_MAX_FRAMES	6			// 100 ms at 60 Hz
#define CLIENT_EXTRAP_DECAY			0.125f		// lead paid back by a frame without catch-up

typedef struct
{
	float	lead;						// frames the picture runs ahead of the simulation
	bool	started;					// a host frame was applied: a hold before the first is the race's start
	bool	enabled;					// off: never runs ahead, and every hold is a visible freeze
} ClientExtrapolation;

void	ClientExtrap_Reset(ClientExtrapolation *e, bool enabled);

// After a frame that applied `steps` host frames; `holding` means it wanted one and had none.
// Returns whether the frame was a visible freeze: a hold the picture couldn't run through.
bool	ClientExtrap_Played(ClientExtrapolation *e, int steps, bool holding);

#pragma once

#include <stdbool.h>

//
// CLIENT VISUAL EXTRAPOLATION: HOW FAR THE PICTURE RUNS AHEAD OF THE SIMULATION
//
// A client's simulation holds when it has no host frame to apply. Rather than freeze the
// picture, the display runs ahead of the simulation: NetSmooth.c draws each car where its last
// step's motion would take it, without touching the simulation. This tracks how far ahead, in
// ticks of the race's clock (the lead; a network race shows one tick a frame):
//
//  - A hold adds a frame of lead, up to CLIENT_EXTRAP_MAX_FRAMES. A hold at the cap is a
//    visible freeze: the picture stops, as it always did.
//  - A frame whose steps cover more than one tick pays the rest back: a catch-up of k host
//    frames pays k - 1, and so does one host frame of k ticks (after the host itself stalled,
//    its next frame's dt covers the stall). The picture keeps moving forward one tick a frame
//    while the simulation catches up under it, and never jumps back in time.
//  - Past zero, the lead goes negative: after a burst (two host frames in one display frame,
//    with nothing to pay back) the picture draws the cars up to CLIENT_EXTRAP_BEHIND_FRAMES in
//    the past, where the last step had them: no guess, and no jump. Only beyond that does it
//    jump, by the rest.
//  - A frame that applies one host frame eases the lead CLIENT_EXTRAP_DECAY of a tick back
//    toward zero (the picture runs that much slow, or fast, for a moment), so lead can't
//    settle on top of the frames the playout reserve keeps in hand, nor lag behind for good.
//  - A hold spends any lag first: from behind, the picture catches up to the simulation
//    before it has to guess.
//  - A client that draws slower than the race ticks applies two host frames in most of its
//    frames, so every frame would look like a burst and the picture would sit behind for good:
//    a frame more lag, and nothing smoothed. While the share of recent frames that applied more
//    than one host frame is over CLIENT_EXTRAP_SLOW_ON (until it falls under
//    CLIENT_EXTRAP_SLOW_OFF), a burst takes the picture no further behind than it is, and it
//    eases back level with the simulation.
//
// The guess is wrong when a car turns, brakes or crashes during the gap; the picture then
// corrects toward where the simulation puts the car as the lead is paid back.
//

#define CLIENT_EXTRAP_MAX_FRAMES	6			// ticks: 100 ms at 60 Hz
#define CLIENT_EXTRAP_DECAY			0.125f		// lead paid back by a frame without catch-up
#define CLIENT_EXTRAP_BEHIND_FRAMES	1			// ticks the picture may draw in the past (exact: the last step)
#define CLIENT_EXTRAP_SLOW_RATE		(1.0f / 32)	// how fast the share of multi-step frames follows each frame
#define CLIENT_EXTRAP_SLOW_ON		0.5f		// above this share, a slow client: draw no further behind
#define CLIENT_EXTRAP_SLOW_OFF		0.25f		// below it, a client that keeps up again

// How many ticks a step of `dt` seconds covers: 1 normally, more for a host frame after a stall.
static inline float ClientExtrap_StepTicks(float dt, int tickHz)
{
	const float ticks = dt * (float) (tickHz > 0 ? tickHz : 60);
	return ticks > 0.0f ? ticks : 1.0f;
}

typedef struct
{
	float	lead;						// ticks the picture runs ahead of the simulation (behind if negative)
	bool	started;					// a host frame was applied: a hold before the first is the race's start
	bool	enabled;					// off: never runs ahead, and every hold is a visible freeze
	float	multiStep;					// running share of frames that applied more than one host frame
	bool	slow;						// a client that draws slower than the race ticks: don't draw behind
} ClientExtrapolation;

void	ClientExtrap_Reset(ClientExtrapolation *e, bool enabled);

// After a frame that applied `steps` host frames covering `ticks` ticks of simulation time;
// `holding` means it wanted one and had none. Returns whether the frame was a visible freeze:
// a hold the picture couldn't run through.
bool	ClientExtrap_Played(ClientExtrapolation *e, int steps, float ticks, bool holding);

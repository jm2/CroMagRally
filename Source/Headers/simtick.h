//
// simtick.h
//
// Races simulate at a fixed SIM_TICK_HZ on every machine (single player, LAN host and LAN
// clients), whatever the display's refresh rate. Each rendered frame runs however many
// ticks the wall clock owes, then draws objects and cameras interpolated between the last
// two ticks. Menus and the other screens keep their variable, per-frame timestep.
//
// The helpers here are pure (no game globals, no clock reads) so the unit tests can drive
// them with made-up frame times; GameSimulation.c feeds them the wall clock.
//

#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifndef SIM_TICK_HZ
#define	SIM_TICK_HZ					120		// race simulation rate on every peer (CMake: CMR_SIM_TICK_HZ; 60 for the A/B build)
#endif
#define	SIM_TICK_SECONDS			(1.0 / SIM_TICK_HZ)
#define	SIM_MAX_TICKS_PER_FRAME		8		// a frame never runs more; the excess wall-clock time is dropped,
											// so a machine that can't keep up slows the race instead of spiralling

		// Netcode constants were tuned in frames at 60 Hz; this converts such a count to
		// ticks that cover the same wall-clock time.
#define	SIM_TICKS_FROM_60HZ(frames)	((frames) * SIM_TICK_HZ / 60)

#ifdef __cplusplus		// main.h, and so this, is also included from C++
static_assert(SIM_TICK_HZ >= 60 && SIM_TICK_HZ % 60 == 0, "60 Hz frame counts must convert to whole ticks");
#else
_Static_assert(SIM_TICK_HZ >= 60 && SIM_TICK_HZ % 60 == 0, "60 Hz frame counts must convert to whole ticks");
#endif


		/* WALL-CLOCK TICK ACCUMULATOR */

typedef struct
{
	double		owed;				// seconds of wall-clock time not simulated yet
	double		lastNow;			// clock reading at the last advance (seconds)
	bool		started;
} SimClock;

// Start counting at `now` with one whole tick already owed, so the first frame steps once.
void	SimClock_Reset(SimClock *clock, double now, double tickSeconds);

// Add the time since the last call and return the whole ticks now due (at most maxTicks;
// whole ticks beyond that are dropped). The fraction of a tick stays owed.
int		SimClock_Advance(SimClock *clock, double now, double tickSeconds, int maxTicks);

// How far the wall clock is into the next tick: the render interpolation factor, 0..1.
float	SimClock_Alpha(const SimClock *clock, double tickSeconds);


		/* LAN CLIENT PLAYOUT */
		//
		// A client steps once per host frame (packet) it applies. It plays the frames the
		// wall clock says are due, holds when none is buffered, and plays off buffered
		// frames it does not need: quickly past CLIENT_PLAYOUT_MAX_BACKLOG (a stall just
		// ended), and one extra frame per frame while the backlog stayed above its target
		// for a whole window (latency the jitter didn't use). A hold ends on the first
		// rendered frame that has a host frame, even between the clock's ticks (a display
		// faster than the tick), rather than on the clock's next tick.
		//
		// The target, the frames kept in hand against jitter, adapts to the link: it starts at
		// CLIENT_PLAYOUT_TARGET_MIN (17 ms at a 120 Hz tick, the least latency for a wired LAN),
		// rises a frame each time a hold begins, up to CLIENT_PLAYOUT_TARGET_MAX (33 ms, what a
		// 60 Hz tick kept), and gives one back after CLIENT_PLAYOUT_CALM_TICKS without a hold.
		// On jittery WiFi that shortens each stall's freeze by the extra frames in hand.
		//

#define	CLIENT_PLAYOUT_TARGET_MIN		2								// host frames kept in hand against jitter, at least...
#define	CLIENT_PLAYOUT_TARGET_MAX		SIM_TICKS_FROM_60HZ(2)			// ...and at most, after holds (~33 ms)
#define	CLIENT_PLAYOUT_CALM_TICKS		(5 * SIM_TICK_HZ)				// ticks (~5 s) without a hold that give a frame back
#define	CLIENT_PLAYOUT_WINDOW			(SIM_TICK_HZ / 4)				// ticks (~250 ms) between backlog trims
#define	CLIENT_PLAYOUT_MAX_BACKLOG		SIM_TICKS_FROM_60HZ(6)			// more than this (~100 ms) is played off at once

typedef struct
{
	int		lowWater;				// fewest frames left buffered after playout during this window
	int		windowTicks;			// ticks due during this window
	int		trimOwed;				// surplus frames still to play off
	int		ticksDue;				// ticks the last plan was for (a resumed hold counts one)
	int		target;					// host frames to keep in hand now (CLIENT_PLAYOUT_TARGET_MIN.._MAX)
	int		calmTicks;				// ticks due since a hold last began or the target last fell
	bool	started;				// a host frame was applied: a hold before the first is the race's start, not jitter
	bool	holding;				// the clock wanted a frame that wasn't there: the latest tick is drawn as is
	bool	resuming;				// the last plan ends a hold between the clock's ticks
} ClientPlayout;

void	ClientPlayout_Reset(ClientPlayout *playout);

// How many buffered host frames to apply this render frame.
int		ClientPlayout_Plan(ClientPlayout *playout, int ticksDue, int buffered, int maxSteps);

// After applying `applied` of the planned frames: updates the hold and returns the render
// interpolation factor, 1 (the latest tick, no blending) while holding. A hold that ended
// between the clock's ticks rephases the clock so the frame just applied starts its tick
// now, and alpha restarts from 0.
float	ClientPlayout_Applied(ClientPlayout *playout, SimClock *clock, double tickSeconds, int applied);

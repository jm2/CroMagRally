#pragma once

#include <stdbool.h>

//
// CLIENT PLAYOUT RESERVE
//
// A client steps once per host frame it applies, and applies what has arrived by the time it
// looks. Host frames come once per host frame, at a phase of the client's frame set by when
// each peer happened to start its race loop, and that phase barely moves during a race. When
// it sits near the moment the client looks, a frame that lands a little late freezes the
// client for a frame and is then played with the next, and that repeats every few frames for
// the whole race (on a wired LAN, seconds of freezes per race for an unlucky client).
//
// The reserve keeps host frames in hand against that. It starts at none, which is exactly
// playing whatever arrived; each freeze that begins once the race's frames are flowing adds
// one, up to CLIENT_RESERVE_MAX; and it gives one back after a calm spell in which a frame in
// hand was never needed. A frame is never kept back when it is the only one there.
//
// Given the same arrivals it never applies a frame sooner than playing everything at once
// would, so it can only freeze where that would have frozen too. Its cost is latency: the
// frames it keeps, at most CLIENT_RESERVE_MAX host frames, and only after freezes.
//

#define CLIENT_RESERVE_MAX			2			// host frames kept in hand at most (~33 ms at 60 Hz)
#define CLIENT_RESERVE_CALM_SECONDS	5			// a spell this long that never needed a frame in hand gives one back

typedef struct
{
	int		reserve;					// host frames to keep in hand after this frame's steps
	int		lowWater;					// fewest frames left in hand after a frame's steps, this calm spell
	int		calmFrames;					// frames played this calm spell
	int		calmLimit;					// frames in a calm spell
	bool	started;					// a host frame was applied: a freeze before the first is the race's start, not lateness
	bool	holding;					// the last frame had no host frame to apply
} ClientReserve;

void	ClientReserve_Reset(ClientReserve *r, int framesPerSecond);

// How many of the `buffered` host frames to apply this frame, at most maxSteps.
int		ClientReserve_Plan(const ClientReserve *r, int buffered, int maxSteps);

// After a frame that had `buffered` host frames and applied `applied` of them.
void	ClientReserve_Played(ClientReserve *r, int buffered, int applied);

// The same, for a client whose picture runs through short holds (client_extrapolate.h): a hold
// keeps another frame in hand only once it is a visible freeze. ClientReserve_Played is this
// with every hold visible.
void	ClientReserve_PlayedHold(ClientReserve *r, int buffered, int applied, bool freezeVisible);

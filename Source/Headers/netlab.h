//
// netlab.h
//
// Network test bed hooks (tools/netlab). Compiled in only by -DCMR_NETLAB=ON; in any other
// build every hook below is an empty inline function and the game is unchanged.
//
// Each is driven by an environment variable, so one lab binary serves every scenario:
//
//   CMR_NETLAB_TRACE=path	write a line per rendered race frame (format in NetLab.c)
//   CMR_NETLAB_HZ=rate		emulate a vsync'd display of that rate: after each buffer swap,
//							wait for the next vblank boundary, as FIFO vsync does; the game
//							also reports it as the monitor's refresh rate (lobby negotiation)
//   CMR_NETLAB_NORENDER=1	race frames swap without drawing: a GPU that costs nothing, so
//							the emulated display rate is exact on a machine with no GPU
//   CMR_NETLAB_EPOCH_NS=t	a CLOCK_MONOTONIC instant every peer of a run shares; with it,
//   CMR_NETLAB_VBLANK_OFFSET_MS=ms	the emulated display's vblanks fall ms after it, and
//   CMR_NETLAB_START_OFFSET_MS=ms	each race loop starts at the next instant ms + k/60 s
//							after it, so runs can repeat the peers' relative timing exactly
//   CMR_NETLAB_WIFI=0|1	what Net_GetConnectionHint reports (the lab's links all look wired)
//   CMR_NETLAB_GRACE=n		the host's grace re-poll count in place of GRACE_RETRIES
//   CMR_NETLAB_AUTOPILOT=1	the AI drives every human seat (set on every peer alike, it reads
//							only simulation state, so peers stay in step): cars race as in
//							a real game instead of sitting at the line with no one at the wheel
//

#pragma once

#include <stdbool.h>
#include <stdint.h>

#if CMR_NETLAB

void	NetLab_RaceStart(void);
void	NetLab_RaceFrame(uint32_t simFrameBefore, float alpha, int holding);
void	NetLab_RaceEnd(void);
bool	NetLab_SkipRaceDraw(void);
void	NetLab_AfterSwap(void);
int		NetLab_DisplayHz(void);						// CMR_NETLAB_HZ, or 0 when not emulating a display

void	NetLab_HostClientQueue(int player, int targetDepth, int queued);
void	NetLab_HostSubstituted(int player);
void	NetLab_HostCoalesced(int player, int framesSkipped);

int		NetLab_ClientBufferedHostFrames(void);		// NetHigh.c
void	NetLab_ClientSent(uint32_t seq);
void	NetLab_HostArrival(int player, uint32_t seq);
void	NetLab_HostDecision(int player, int queued, int depth, char action, uint32_t seq, int popped, int baseline);
void	NetLab_HostBaseline(int player, int baseline);
void	NetLab_HostGrace(int sleeps);
int		NetLab_GraceRetries(int retries);
int		NetLab_ConnectionHint(void);				// CMR_NETLAB_WIFI, or -1 to ask the OS

void	NetLab_SimStep(void);						// GameSimulation.c: a network race stepped a frame
void	NetLab_Cars(char kind, uint32_t simFrame, float value, int numCars, const float *xyz);

#else

static inline void	NetLab_RaceStart(void) {}
static inline void	NetLab_RaceFrame(uint32_t simFrameBefore, float alpha, int holding) { (void) simFrameBefore; (void) alpha; (void) holding; }
static inline void	NetLab_RaceEnd(void) {}
static inline bool	NetLab_SkipRaceDraw(void) { return false; }
static inline void	NetLab_AfterSwap(void) {}
static inline int	NetLab_DisplayHz(void) { return 0; }

static inline void	NetLab_HostClientQueue(int player, int targetDepth, int queued) { (void) player; (void) targetDepth; (void) queued; }
static inline void	NetLab_HostSubstituted(int player) { (void) player; }
static inline void	NetLab_HostCoalesced(int player, int framesSkipped) { (void) player; (void) framesSkipped; }
static inline void	NetLab_ClientSent(uint32_t seq) { (void) seq; }
static inline void	NetLab_HostArrival(int player, uint32_t seq) { (void) player; (void) seq; }
static inline void	NetLab_HostDecision(int player, int queued, int depth, char action, uint32_t seq, int popped, int baseline) { (void) player; (void) queued; (void) depth; (void) action; (void) seq; (void) popped; (void) baseline; }
static inline void	NetLab_HostBaseline(int player, int baseline) { (void) player; (void) baseline; }
static inline void	NetLab_HostGrace(int sleeps) { (void) sleeps; }
static inline int	NetLab_GraceRetries(int retries) { return retries; }
static inline int	NetLab_ConnectionHint(void) { return -1; }

static inline void	NetLab_SimStep(void) {}
static inline void	NetLab_Cars(char kind, uint32_t simFrame, float value, int numCars, const float *xyz)
	{ (void) kind; (void) simFrame; (void) value; (void) numCars; (void) xyz; }

#endif

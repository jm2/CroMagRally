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

#endif

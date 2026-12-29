//
// NetLab.c
//
// Network test bed hooks (see netlab.h and tools/netlab/README.md). Built only with
// -DCMR_NETLAB=ON.
//
// Trace format (CMR_NETLAB_TRACE), one line each, times in CLOCK_MONOTONIC ns (shared by
// every process and container on one machine, so peers' traces line up):
//
//   R <t> role=host|client|local me=<player> tick_hz=<sim frames/s> display_hz=<CMR_NETLAB_HZ>
//		a race starts
//   F <t> <simFrame> <stepped> <alpha> <buffered> <holding> <subs> <coalesces> <skipped> <depth> [<per-client>...]
//		a race frame was rendered: the sim frame it shows, how many it stepped this render
//		frame, the interpolation alpha (1.0 without interpolation); on a client, the host
//		frames buffered and whether it held (wanted a frame, had none), -1 elsewhere; on the
//		host, input substitutions, coalesces and coalesced-away frames so far and the highest
//		target depth of a client still racing, then for each other player
//		"subs:coalesces:skipped:depth:queued". depth is the client's adaptive target input
//		depth (the host coalesces its queue down to it); queued is how many of its inputs
//		were waiting when the host last took one, after discarding stale duplicates. Without
//		coalescing (queued at most depth + 1) the one it took had waited about queued - 1
//		frames; when it coalesced, about depth frames. Both are 0 once the player has left.
//   E <t>
//		the race ended
//
// Input lines, for replaying the host's input handling offline (tools/netlab/hostreplay.py):
//
//   S <t> <seq>
//		a client sent its input with that sequence number
//   A <t> <player> <seq>
//		the host queued that input from that player
//   D <t> <player> <queued> <depth> <action> <seq> <popped> <baseline>
//		the host's input decision for that player this frame: A applied one input, C coalesced
//		(popped that many, applied the last), S substituted (held the last input, seq). queued
//		and depth are the queue length after stale duplicates go and the target depth it used;
//		baseline is the depth the client's measured jitter calls for
//   B <t> <player> <baseline>
//		the host recomputed that player's jitter baseline
//   G <t> <sleeps>
//		the host's grace re-poll slept that many times this frame, waiting for a late input
//
// Car lines, for measuring what the cars did (and what was drawn of them):
//
//   L <t> <simFrame>
//		the start light went green on this peer, releasing the cars, at that sim frame
//   P <t> <simFrame> <ticks> <x y z>...
//		every car's position after a network race's simulation step, in player order (0 0 0
//		for an empty seat); ticks is the step's dt in ticks of tick_hz (1 normally; more on
//		master after the host stalls, whose next frame's dt covers the stall)
//

#if CMR_NETLAB

// Linux only (CMakeLists.txt): CLOCK_MONOTONIC, shared by every process on the machine, is what
// lines the peers' traces up. clock_nanosleep is POSIX.1-2008, which the default gnu17 mode
// declares; this keeps it declared under a strict -std=c17 too, hiding nothing else.
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE 1
#endif

#include "game.h"
#include "netlab.h"
#include <SDL3/SDL.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

extern SDL_Window *gSDLWindow;

typedef struct
{
	unsigned	subs, coalesces, skipped, depth, queued;
} NetLabClientInput;

static NetLabClientInput	sHostInput[MAX_PLAYERS];
static FILE					*sTrace;
static bool					sCarsReleased;			// this race's L line is written
static bool					sInitialized;
static bool					sNullRender;
static uint64_t				sVblankNS, sVblankOriginNS;
static double				sDisplayHz;
static uint64_t				sEpochNS;
static bool					sHaveEpoch;

static uint64_t NowNS(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t) ts.tv_sec * 1000000000ull + (uint64_t) ts.tv_nsec;
}

static void Init(void)
{
	if (sInitialized)
		return;
	sInitialized = true;

	const char *path = getenv("CMR_NETLAB_TRACE");
	if (path && *path)
	{
		sTrace = fopen(path, "w");
		if (sTrace)
			setvbuf(sTrace, NULL, _IOLBF, 0);		// whole lines on disk: a peer that crashes or is killed keeps its last frames
		else
			printf("NetLab: can't write the trace %s\n", path);
	}

	const char *epoch = getenv("CMR_NETLAB_EPOCH_NS");
	if (epoch && *epoch)
	{
		sEpochNS = strtoull(epoch, NULL, 10);
		sHaveEpoch = true;
	}

	const char *hz = getenv("CMR_NETLAB_HZ");
	sDisplayHz = hz ? atof(hz) : 0.0;
	if (sDisplayHz > 0.0)
	{
		sVblankNS = (uint64_t) (1e9 / sDisplayHz + 0.5);
		const char *vo = getenv("CMR_NETLAB_VBLANK_OFFSET_MS");
		sVblankOriginNS = (sHaveEpoch && vo && *vo) ? sEpochNS + (uint64_t) (atof(vo) * 1e6) : NowNS();
	}

	const char *norender = getenv("CMR_NETLAB_NORENDER");
	sNullRender = norender && *norender && *norender != '0';
}


/*************************** EMULATED DISPLAY *******************************/

int NetLab_DisplayHz(void)
{
	Init();
	return sDisplayHz > 0.0 ? (int) (sDisplayHz + 0.5) : 0;
}


void NetLab_AfterSwap(void)
{
	Init();
	if (!sVblankNS)
		return;

			// FIFO vsync: the swap returns at the next vblank; a frame that missed one waits for the next.

	uint64_t now = NowNS();
	uint64_t target = sVblankOriginNS + ((now - sVblankOriginNS) / sVblankNS + 1) * sVblankNS;
	struct timespec ts = { (time_t) (target / 1000000000ull), (long) (target % 1000000000ull) };
	while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL) == EINTR)
		;
}


bool NetLab_SkipRaceDraw(void)
{
	Init();
	if (!sNullRender)
		return false;
	ReleaseUnusedSuperTiles();		// the end of DrawTerrain, as OGL_DrawScene does for a backgrounded app: else the pool fills up

	// The start light counts down in the infobar's draw (Infobar_DrawStartingLight), and its
	// going green is what releases the cars: count it down here as that draw would, once a
	// frame, or the cars never leave the line.
	if (!gSimulationPaused && gStartingLightTimer > 0.0f && gCameraStartupTimer < .2f)
	{
		gStartingLightTimer -= gFramesPerSecondFrac / (float) gNumSplitScreenPanes;
		if (gStartingLightTimer <= 1.0f)
			gNoCarControls = false;
	}
	SDL_GL_SwapWindow(gSDLWindow);
	NetLab_AfterSwap();
	return true;
}


/*************************** RACE TRACE *******************************/

void NetLab_RaceStart(void)
{
	Init();
	const char *so = getenv("CMR_NETLAB_START_OFFSET_MS");
	if (sHaveEpoch && so && *so)
	{
		const uint64_t period = 16666667ull, offset = (uint64_t) (atof(so) * 1e6);
		uint64_t now = NowNS(), base = sEpochNS + offset;
		uint64_t target = (now <= base) ? base : base + ((now - base) / period + 1) * period;
		struct timespec ts = { (time_t) (target / 1000000000ull), (long) (target % 1000000000ull) };
		while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL) == EINTR)
			;
	}
	SDL_memset(sHostInput, 0, sizeof(sHostInput));
	sCarsReleased = false;
	const char *ap = getenv("CMR_NETLAB_AUTOPILOT");
	if (ap && *ap == '1' && gNetGameInProgress)
		gAutoPilot = true;							// a lab peer plays one race, then exits
	if (!sTrace)
		return;
	fprintf(sTrace, "R %llu role=%s me=%d tick_hz=%d display_hz=%g\n", (unsigned long long) NowNS(),
			gIsNetworkHost ? "host" : gIsNetworkClient ? "client" : "local", (int) gMyNetworkPlayerNum,
			gTargetFPS > 0 ? gTargetFPS : 60, sDisplayHz);
}


void NetLab_RaceFrame(uint32_t simFrameBefore, float alpha, int holding)
{
	if (!sTrace)
		return;
	if (!gNoCarControls && !sCarsReleased)
	{
		sCarsReleased = true;
		fprintf(sTrace, "L %llu %u\n", (unsigned long long) NowNS(), (unsigned) gSimulationFrame);
	}

	NetLabClientInput all = {0};
	for (int i = 0; i < MAX_PLAYERS; i++)
	{
		if (gPlayerInfo[i].isComputer)			// left (or a bot): the host no longer takes its input
			sHostInput[i].depth = sHostInput[i].queued = 0;
		all.subs += sHostInput[i].subs;
		all.coalesces += sHostInput[i].coalesces;
		all.skipped += sHostInput[i].skipped;
		if (sHostInput[i].depth > all.depth)
			all.depth = sHostInput[i].depth;
	}

	fprintf(sTrace, "F %llu %u %u %.4f %d %d %u %u %u %u", (unsigned long long) NowNS(),
			(unsigned) gSimulationFrame, (unsigned) (gSimulationFrame - simFrameBefore), alpha,
			gIsNetworkClient ? NetLab_ClientBufferedHostFrames() : -1, gIsNetworkClient ? holding : -1,
			all.subs, all.coalesces, all.skipped, all.depth);
	if (gIsNetworkHost)
	{
		for (int i = 1; i < gNumRealPlayers && i < MAX_PLAYERS; i++)
			fprintf(sTrace, " %u:%u:%u:%u:%u", sHostInput[i].subs, sHostInput[i].coalesces,
					sHostInput[i].skipped, sHostInput[i].depth, sHostInput[i].queued);
	}
	fputc('\n', sTrace);
}


void NetLab_RaceEnd(void)
{
	if (!sTrace)
		return;
	fprintf(sTrace, "E %llu\n", (unsigned long long) NowNS());
	fflush(sTrace);
}


/*************************** HOST INPUT QUEUES *******************************/

void NetLab_HostClientQueue(int player, int targetDepth, int queued)
{
	if (player >= 0 && player < MAX_PLAYERS)
	{
		sHostInput[player].depth = (unsigned) targetDepth;
		sHostInput[player].queued = (unsigned) queued;
	}
}

void NetLab_HostSubstituted(int player)
{
	if (player >= 0 && player < MAX_PLAYERS)
		sHostInput[player].subs++;
}

void NetLab_HostCoalesced(int player, int framesSkipped)
{
	if (player >= 0 && player < MAX_PLAYERS)
	{
		sHostInput[player].coalesces++;
		sHostInput[player].skipped += (unsigned) framesSkipped;
	}
}


/*************************** INPUT REPLAY TRACE *******************************/

void NetLab_ClientSent(uint32_t seq)
{
	Init();
	if (sTrace)
		fprintf(sTrace, "S %llu %u\n", (unsigned long long) NowNS(), (unsigned) seq);
}

void NetLab_HostArrival(int player, uint32_t seq)
{
	Init();
	if (sTrace)
		fprintf(sTrace, "A %llu %d %u\n", (unsigned long long) NowNS(), player, (unsigned) seq);
}

void NetLab_HostDecision(int player, int queued, int depth, char action, uint32_t seq, int popped, int baseline)
{
	Init();
	if (sTrace)
		fprintf(sTrace, "D %llu %d %d %d %c %u %d %d\n", (unsigned long long) NowNS(), player, queued, depth,
				action, (unsigned) seq, popped, baseline);
}

int NetLab_GraceRetries(int retries)
{
	const char *g = getenv("CMR_NETLAB_GRACE");
	return (g && *g) ? atoi(g) : retries;
}

void NetLab_HostGrace(int sleeps)
{
	Init();
	if (sTrace)
		fprintf(sTrace, "G %llu %d\n", (unsigned long long) NowNS(), sleeps);
}

int NetLab_ConnectionHint(void)
{
	const char *hint = getenv("CMR_NETLAB_WIFI");
	return (hint && *hint) ? (atoi(hint) ? 1 : 0) : -1;
}

void NetLab_HostBaseline(int player, int baseline)
{
	Init();
	if (sTrace)
		fprintf(sTrace, "B %llu %d %d\n", (unsigned long long) NowNS(), player, baseline);
}

/*************************** CARS *******************************/

void NetLab_Cars(char kind, uint32_t simFrame, float value, int numCars, const float *xyz)
{
	if (!sTrace)
		return;
	fprintf(sTrace, "%c %llu %u %.4f", kind, (unsigned long long) NowNS(), (unsigned) simFrame, value);
	for (int i = 0; i < numCars; i++)
		fprintf(sTrace, " %.2f %.2f %.2f", xyz[3 * i], xyz[3 * i + 1], xyz[3 * i + 2]);
	fputc('\n', sTrace);
}


void NetLab_SimStep(void)
{
	if (!sTrace || !gNetGameInProgress)
		return;
	float xyz[MAX_PLAYERS * 3] = {0};
	const int n = gNumTotalPlayers < MAX_PLAYERS ? gNumTotalPlayers : MAX_PLAYERS;
	for (int i = 0; i < n; i++)
	{
		const ObjNode *car = gPlayerInfo[i].objNode;
		if (car && car->CType != INVALID_NODE_FLAG)
		{
			xyz[3 * i + 0] = car->Coord.x;
			xyz[3 * i + 1] = car->Coord.y;
			xyz[3 * i + 2] = car->Coord.z;
		}
	}
	NetLab_Cars('P', gSimulationFrame, gFramesPerSecondFrac * (float) (gTargetFPS > 0 ? gTargetFPS : 60), n, xyz);
}

#else

typedef int NetLabNotBuilt;		// ISO C wants a declaration in every translation unit

#endif

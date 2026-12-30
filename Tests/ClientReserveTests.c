#include "client_reserve.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#define CHECK(condition) do { if (!(condition)) { \
	fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); \
	exit(EXIT_FAILURE); } } while (0)

#define FRAMES		1800					// a 30 s race at 60 Hz
#define PERIOD_US	16667

static uint64_t sRandom = 1;

static double Uniform(void)
{
	sRandom = sRandom * 6364136223846793005ull + 1442695040888963407ull;
	return (double) (sRandom >> 11) * (1.0 / 9007199254740992.0);
}

// Play `frames` client frames, each looking for host frames at phase + k * clientPeriod, of
// host frames produced every PERIOD_US and arriving in order after latency + jitter (+ a
// stall now and then), once playing everything that arrived and once with the reserve.
typedef struct
{
	int		phaseUs, clientPeriodUs, latencyUs, jitterUs, maxSteps;
	double	stallsPerSecond;
	int		stallMinUs, stallMaxUs;
} Link;

typedef struct { int masterHolds, reserveHolds, maxExtraLatency; } Outcome;

static Outcome Race(const Link *link)
{
	static int64_t arrival[FRAMES * 3];
	const int hostFrames = FRAMES * 3;
	int64_t last = 0, stallUntil = 0;
	for (int j = 0; j < hostFrames; j++)
	{
		int64_t sent = (int64_t) j * PERIOD_US;
		if (sent >= stallUntil && Uniform() < link->stallsPerSecond * PERIOD_US / 1e6)
			stallUntil = sent + link->stallMinUs + (int64_t) (Uniform() * (link->stallMaxUs - link->stallMinUs));
		int64_t at = sent + link->latencyUs + (int64_t) (Uniform() * link->jitterUs);
		if (at < stallUntil)
			at = stallUntil;
		if (at < last)
			at = last;							// one stream: in order
		arrival[j] = last = at;
	}

	ClientReserve r;
	ClientReserve_Reset(&r, 60);
	Outcome out = {0};
	int arrived = 0, masterApplied = 0, reserveApplied = 0;
	for (int k = 0; k < FRAMES; k++)
	{
		int64_t look = link->phaseUs + (int64_t) k * link->clientPeriodUs;
		while (arrived < hostFrames && arrival[arrived] <= look)
			arrived++;

		int masterBuffered = arrived - masterApplied;
		int masterSteps = masterBuffered < link->maxSteps ? masterBuffered : link->maxSteps;
		masterApplied += masterSteps;

		int buffered = arrived - reserveApplied;
		int steps = ClientReserve_Plan(&r, buffered, link->maxSteps);
		if (steps > buffered)
			steps = buffered;					// the consumer stops at an empty ring
		ClientReserve_Played(&r, buffered, steps);
		reserveApplied += steps;

		bool masterHold = masterSteps == 0 && masterApplied > 0;
		bool reserveHold = steps == 0 && reserveApplied > 0;
		CHECK(!reserveHold || masterHold);		// never freezes where playing everything would not
		out.masterHolds += masterHold;
		out.reserveHolds += reserveHold;

		int extra = masterApplied - reserveApplied;
		CHECK(extra >= 0 && extra <= CLIENT_RESERVE_MAX);	// never ahead, at most the reserve behind
		if (extra > out.maxExtraLatency)
			out.maxExtraLatency = extra;
	}
	return out;
}

static void TestPlan(void)
{
	ClientReserve r;
	ClientReserve_Reset(&r, 60);

	// No reserve: play whatever arrived, up to the catch-up limit.
	CHECK(ClientReserve_Plan(&r, 1, 3) == 1);
	CHECK(ClientReserve_Plan(&r, 2, 3) == 2);
	CHECK(ClientReserve_Plan(&r, 7, 3) == 3);
	CHECK(ClientReserve_Plan(&r, 7, 2) == 2);
	CHECK(ClientReserve_Plan(&r, 0, 3) == 3);	// nothing to keep back: still drain other messages
	CHECK(ClientReserve_Plan(&r, 5, 0) == 0);

	// A reserve keeps frames in hand but never refuses the only frame there.
	r.reserve = 2;
	CHECK(ClientReserve_Plan(&r, 1, 3) == 1);
	CHECK(ClientReserve_Plan(&r, 2, 3) == 1);
	CHECK(ClientReserve_Plan(&r, 3, 3) == 1);
	CHECK(ClientReserve_Plan(&r, 4, 3) == 2);
	CHECK(ClientReserve_Plan(&r, 9, 3) == 3);
}

static void TestAdapt(void)
{
	ClientReserve r;
	ClientReserve_Reset(&r, 60);

	// Waiting for the race's first host frame is not lateness.
	ClientReserve_Played(&r, 0, 0);
	ClientReserve_Played(&r, 0, 0);
	CHECK(r.reserve == 0);
	ClientReserve_Played(&r, 1, 1);

	// A freeze adds one frame however long it lasts; the next freeze adds another, up to the cap.
	ClientReserve_Played(&r, 0, 0);
	ClientReserve_Played(&r, 0, 0);
	CHECK(r.reserve == 1);
	ClientReserve_Played(&r, 2, 1);
	ClientReserve_Played(&r, 0, 0);
	CHECK(r.reserve == 2);
	for (int i = 0; i < 4; i++)
	{
		ClientReserve_Played(&r, 1, 1);
		ClientReserve_Played(&r, 0, 0);
	}
	CHECK(r.reserve == CLIENT_RESERVE_MAX);

	// Frames there but none applied (the race finished) is not a freeze.
	ClientReserve_Reset(&r, 60);
	ClientReserve_Played(&r, 1, 1);
	ClientReserve_Played(&r, 3, 0);
	CHECK(r.reserve == 0 && !r.holding);

	// A calm spell that needed a frame in hand keeps it; one that never did gives it back.
	ClientReserve_Reset(&r, 60);
	ClientReserve_Played(&r, 1, 1);
	ClientReserve_Played(&r, 0, 0);
	CHECK(r.reserve == 1);
	for (int i = 0; i < CLIENT_RESERVE_CALM_SECONDS * 60 - 1; i++)
		ClientReserve_Played(&r, 2, 1);
	ClientReserve_Played(&r, 1, 1);				// a late frame spent the one in hand
	CHECK(r.reserve == 1);
	for (int i = 0; i < CLIENT_RESERVE_CALM_SECONDS * 60 - 1; i++)
		ClientReserve_Played(&r, 2, 1);
	CHECK(r.reserve == 1);
	ClientReserve_Played(&r, 2, 1);
	CHECK(r.reserve == 0);

	// The spell scales with the frame rate.
	ClientReserve_Reset(&r, 120);
	ClientReserve_Played(&r, 1, 1);
	ClientReserve_Played(&r, 0, 0);
	for (int i = 0; i < CLIENT_RESERVE_CALM_SECONDS * 60; i++)
		ClientReserve_Played(&r, 2, 1);
	CHECK(r.reserve == 1);
	for (int i = 0; i < CLIENT_RESERVE_CALM_SECONDS * 60; i++)
		ClientReserve_Played(&r, 2, 1);
	CHECK(r.reserve == 0);
}

// A wired LAN: the client's look sits at every phase of the host's frame in turn. Where the
// host frame lands right at the look, playing everything freezes every few frames; with the
// reserve, one freeze buys a frame in hand, and only a calm spell's give-back can bring another.
static void TestLanPhaseSweep(void)
{
	int worstMaster = 0, sweptMaster = 0, sweptReserve = 0;
	for (int maxSteps = 2; maxSteps <= 3; maxSteps++)
	{
		for (int phase = 0; phase < PERIOD_US; phase += 100)
		{
			Link lan = { .phaseUs = phase, .clientPeriodUs = PERIOD_US, .latencyUs = 1300,
						 .jitterUs = 600, .maxSteps = maxSteps };
			Outcome o = Race(&lan);
			CHECK(o.reserveHolds <= 1 + FRAMES / (CLIENT_RESERVE_CALM_SECONDS * 60));
			CHECK(o.maxExtraLatency <= 1);
			if (o.masterHolds > worstMaster)
				worstMaster = o.masterHolds;
			sweptMaster += o.masterHolds;
			sweptReserve += o.reserveHolds;
		}
	}
	CHECK(worstMaster >= 100);					// the sweep does cross the race
	CHECK(sweptReserve * 10 < sweptMaster);
	printf("LAN phase sweep: %d freezes playing everything, %d with the reserve (worst race %d)\n",
		   sweptMaster, sweptReserve, worstMaster);
}

// Rougher links and mismatched clocks: the reserve may not help, but it never makes it worse.
static void TestRoughLinks(void)
{
	const Link links[] =
	{
		{ .latencyUs = 3000, .jitterUs = 8000, .maxSteps = 3 },
		{ .latencyUs = 3000, .jitterUs = 15000, .maxSteps = 3 },
		{ .latencyUs = 2000, .jitterUs = 3000, .maxSteps = 3, .stallsPerSecond = 0.5, .stallMinUs = 40000, .stallMaxUs = 250000 },
		{ .latencyUs = 2000, .jitterUs = 3000, .maxSteps = 2, .stallsPerSecond = 2, .stallMinUs = 20000, .stallMaxUs = 80000 },
		{ .latencyUs = 1300, .jitterUs = 600, .maxSteps = 3, .clientPeriodUs = PERIOD_US - 17 },	// client clock 0.1% fast
		{ .latencyUs = 1300, .jitterUs = 600, .maxSteps = 3, .clientPeriodUs = PERIOD_US + 17 },	// ...and slow
		{ .latencyUs = 5000, .jitterUs = 4000, .maxSteps = 3, .clientPeriodUs = PERIOD_US - 83, .stallsPerSecond = 0.2, .stallMinUs = 30000, .stallMaxUs = 120000 },
	};
	for (size_t i = 0; i < sizeof(links) / sizeof(links[0]); i++)
	{
		int master = 0, reserve = 0;
		for (int phase = 0; phase < PERIOD_US; phase += 1000)
		{
			Link link = links[i];
			link.phaseUs = phase;
			if (!link.clientPeriodUs)
				link.clientPeriodUs = PERIOD_US;
			Outcome o = Race(&link);
			master += o.masterHolds;
			reserve += o.reserveHolds;
		}
		CHECK(reserve <= master);
		printf("link %zu: %d freezes playing everything, %d with the reserve\n", i, master, reserve);
	}
}

int main(void)
{
	TestPlan();
	TestAdapt();
	TestLanPhaseSweep();
	TestRoughLinks();
	puts("Client reserve tests passed");
	return 0;
}

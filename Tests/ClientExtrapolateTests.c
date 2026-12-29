#include "client_extrapolate.h"
#include "client_reserve.h"
#include <stdio.h>
#include <stdlib.h>

#define CHECK(condition) do { if (!(condition)) { \
	fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); \
	exit(EXIT_FAILURE); } } while (0)

// The picture runs ahead through a hold, up to the cap, and only a hold at the cap shows.
static void TestHoldRunsAheadToCap(void)
{
	ClientExtrapolation e;
	ClientExtrap_Reset(&e, true);
	CHECK(!ClientExtrap_Played(&e, 0, 0.0f, true));		// before the first host frame: the race's start
	CHECK(e.lead == 0.0f);
	CHECK(!ClientExtrap_Played(&e, 1, 1.0f, false));
	for (int i = 1; i <= CLIENT_EXTRAP_MAX_FRAMES; i++)
	{
		CHECK(!ClientExtrap_Played(&e, 0, 0.0f, true));
		CHECK(e.lead == (float) i);
	}
	CHECK(ClientExtrap_Played(&e, 0, 0.0f, true));		// at the cap: a visible freeze
	CHECK(e.lead == (float) CLIENT_EXTRAP_MAX_FRAMES);
	CHECK(!ClientExtrap_Played(&e, 0, 0.0f, false));		// frames there but none applied: not a hold
}

// Catch-up pays the lead back one frame per extra step; displayed time never goes back.
static void TestCatchUpPaysLeadBack(void)
{
	ClientExtrapolation e;
	ClientExtrap_Reset(&e, true);
	ClientExtrap_Played(&e, 1, 1.0f, false);
	for (int i = 0; i < 4; i++)
		ClientExtrap_Played(&e, 0, 0.0f, true);
	CHECK(e.lead == 4.0f);
	ClientExtrap_Played(&e, 3, 3.0f, false);				// the picture +1, the simulation +3
	CHECK(e.lead == 2.0f);
	ClientExtrap_Played(&e, 3, 3.0f, false);
	CHECK(e.lead == 0.0f);
	ClientExtrap_Played(&e, 3, 3.0f, false);				// past zero is today's catch-up: no lead to pay
	CHECK(e.lead == 0.0f);
}

// With no catch-up, the lead decays a little each frame instead of sitting on the reserve.
static void TestLeadDecaysWithoutCatchUp(void)
{
	ClientExtrapolation e;
	ClientExtrap_Reset(&e, true);
	ClientExtrap_Played(&e, 1, 1.0f, false);
	ClientExtrap_Played(&e, 0, 0.0f, true);
	CHECK(e.lead == 1.0f);
	int frames = 0;
	while (e.lead > 0.0f && frames < 100)
	{
		ClientExtrap_Played(&e, 1, 1.0f, false);
		frames++;
	}
	CHECK(frames == (int) (1.0f / CLIENT_EXTRAP_DECAY));
}

// Off, it never runs ahead and every hold is a visible freeze: the reserve sees #56's holds.
static void TestLongStepPaysLeadBack(void)
{
	ClientExtrapolation e;
	ClientExtrap_Reset(&e, true);
	ClientExtrap_Played(&e, 1, 1.0f, false);
	for (int i = 0; i < 4; i++)
		ClientExtrap_Played(&e, 0, 0.0f, true);		// the host stalls: so does everyone's simulation
	CHECK(e.lead == 4.0f);
	ClientExtrap_Played(&e, 1, 2.5f, false);		// one host frame covering 2.5 ticks
	CHECK(e.lead == 4.0f + 1.0f - 2.5f - CLIENT_EXTRAP_DECAY);
	ClientExtrap_Played(&e, 1, 6.0f, false);		// one covering the whole stall: the picture is behind
	CHECK(e.lead == 0.0f);							// and stays put; it never runs backwards
}


static void TestDisabledIsEveryHold(void)
{
	ClientExtrapolation e;
	ClientExtrap_Reset(&e, false);
	ClientExtrap_Played(&e, 1, 1.0f, false);
	CHECK(ClientExtrap_Played(&e, 0, 0.0f, true));
	CHECK(e.lead == 0.0f);
}

// The reserve keeps a frame in hand only once a hold is visible, once per freeze.
static void TestReserveAnswersVisibleFreeze(void)
{
	ClientReserve r;
	ClientReserve_Reset(&r, 60);
	ClientReserve_PlayedHold(&r, 1, 1, false);
	ClientReserve_PlayedHold(&r, 0, 0, false);
	ClientReserve_PlayedHold(&r, 0, 0, false);
	CHECK(r.reserve == 0);							// hidden
	ClientReserve_PlayedHold(&r, 0, 0, true);
	ClientReserve_PlayedHold(&r, 0, 0, true);
	CHECK(r.reserve == 1);							// once for the visible freeze
	ClientReserve_PlayedHold(&r, 2, 1, false);
	ClientReserve_PlayedHold(&r, 0, 0, true);
	CHECK(r.reserve == 2);

	ClientReserve a, b;								// with every hold visible it is ClientReserve_Played
	ClientReserve_Reset(&a, 60);
	ClientReserve_Reset(&b, 60);
	const int buffered[] = {0, 1, 0, 0, 3, 2, 1, 0, 1, 1};
	const int applied[]  = {0, 1, 0, 0, 2, 1, 1, 0, 1, 1};
	for (int i = 0; i < 10; i++)
	{
		ClientReserve_Played(&a, buffered[i], applied[i]);
		ClientReserve_PlayedHold(&b, buffered[i], applied[i], applied[i] == 0 && buffered[i] == 0);
		CHECK(a.reserve == b.reserve && a.holding == b.holding && a.calmFrames == b.calmFrames);
	}
}

int main(void)
{
	TestHoldRunsAheadToCap();
	TestCatchUpPaysLeadBack();
	TestLeadDecaysWithoutCatchUp();
	TestLongStepPaysLeadBack();
	TestDisabledIsEveryHold();
	TestReserveAnswersVisibleFreeze();
	puts("Client extrapolation tests passed");
	return 0;
}

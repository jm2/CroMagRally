#include "game.h"
#include "network.h"
#include <stdio.h>
#include <stdlib.h>

#define CHECK(condition) do { if (!(condition)) { \
	fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); \
	exit(EXIT_FAILURE); } } while (0)

Boolean gGameOver, gTrackCompleted, gSimulationPaused;
Boolean gIsNetworkClient, gNetGameInProgress;
int gClientCatchUpMax;
float gTrackCompletedCoolDownTimer, gFramesPerSecondFrac;
uint32_t gSimulationFrame;
static Boolean paused, leaveEvent, finishDuringStep;
static int moves, pausedMoves, terrainUpdates, events, banners, snapshots, lights;
static int retained, packet, available, consumed, leading;
static const float dt[] = {0.125f, 0.25f, 0.5f, 0.25f, 0.125f, 0.25f, 1, 1};
static const Boolean pause[] = {false, false, true, true, false, false, false, false};

HostConsumeResult Client_ConsumeHostPacketFromRing(void)
{
	consumed++;
	if (packet == available)
		return kHostConsume_Empty;
	CHECK(packet < 8);
	gFramesPerSecondFrac = dt[packet];
	paused = pause[packet++];
	return kHostConsume_Applied;
}
void KeepTerrainAliveForRender(void) { retained++; }
int Client_GetBufferedHostFrames(void) { return available - packet; }
void Client_ApplyLeadingHostMessages(void) { leading++; }
void InterpolationSnapshotTick(void) { snapshots++; }
void UpdateStartingLight(void) { CHECK(!gSimulationPaused); lights++; }

void ApplyPendingFrameEvents(void) { events++; if (leaveEvent) gGameOver = true; }
Boolean IsNetGamePaused(void) { return paused; }
void SetupNetPauseScreen(void) { banners++; }
void RemoveNetPauseScreen(void) {}
void MoveObjects(void) { CHECK(gSimulationPaused); pausedMoves++; }
void MoveEverything(void) { CHECK(!gSimulationPaused); moves++; }
void UpdateGameModeSpecifics(void)
{
	if (finishDuringStep && !gTrackCompleted)
	{
		gTrackCompleted = true;
		gTrackCompletedCoolDownTimer = 0.75f;
	}
}
void DoPlayerTerrainUpdate(void) { terrainUpdates++; }

static void Reset(void)
{
	gGameOver = gTrackCompleted = gSimulationPaused = false;
	paused = leaveEvent = finishDuringStep = false;
	gSimulationFrame = 0;
	gTrackCompletedCoolDownTimer = 0;
	moves = pausedMoves = terrainUpdates = events = banners = snapshots = lights = 0;
	retained = packet = available = consumed = leading = 0;
	gIsNetworkClient = gNetGameInProgress = true;
	gClientCatchUpMax = 3;
}

static int RunSchedule(const int* renders, int numRenders, Boolean inMenu)
{
	// The same authoritative stream contains variable timesteps and a pause.
	Reset();
	finishDuringStep = true;
	for (int render = 0; render < 30; render++)
	{
		float before = gTrackCompletedCoolDownTimer;
		int steps = renders[render % numRenders];
		available = GAME_MIN(8, available + steps);
		// Queue surplus packets with the completion packet to exercise the real
		// catch-up consumer shared by gameplay and the pause menu.
		if (available >= 6)
			available = 8;
		AdvanceClientSimulation(!inMenu, gClientCatchUpMax);
		if (IsGameSimulationComplete())
		{
				CHECK(gTrackCompletedCoolDownTimer == 0);
				CHECK(moves == 4 && pausedMoves == 2 && terrainUpdates == 6);
				CHECK(gSimulationFrame == 4 && events == 6);
				CHECK(banners == (inMenu ? 0 : 2));
				// Every step snapshots the render interpolation first; only running
				// (unpaused) steps count down the starting light.
				CHECK(snapshots == 6 && lights == 4);
				// No later packet or repeated call may advance the completed race.
				CHECK(StepGameSimulation(!inMenu));
				int beforeConsumed = consumed;
				CHECK(!AdvanceClientSimulation(!inMenu, gClientCatchUpMax));
				CHECK(consumed == beforeConsumed && packet == 6 && available == 8);
				CHECK(moves == 4 && events == 6);
				return packet;
		}
		if (steps == 0)
			CHECK(gTrackCompletedCoolDownTimer == before);
	}
	CHECK(false);
	return -1;
}

int main(void)
{
	const int one[] = {1}, catchUp[] = {3}, holds[] = {0, 0, 3, 0, 1};
	CHECK(RunSchedule(one, 1, false) == 6);
	CHECK(RunSchedule(catchUp, 1, false) == 6);
	CHECK(RunSchedule(catchUp, 1, true) == 6);
	CHECK(RunSchedule(holds, 5, false) == 6);
	CHECK(RunSchedule(holds, 5, true) == 6);

	Reset();
	gFramesPerSecondFrac = 0.5f;
	CHECK(!StepGameSimulation(true));
	CHECK(!gTrackCompleted && gTrackCompletedCoolDownTimer == 0);
	leaveEvent = true;
	CHECK(StepGameSimulation(true));
	CHECK(gGameOver && moves == 1 && terrainUpdates == 1);
	// The race clock's plan bounds each frame's steps; nothing planned consumes nothing
	// (and still keeps the terrain alive for the render).
	Reset();
	available = 3;
	CHECK(AdvanceClientSimulation(true, 0) == 0 && consumed == 0 && retained == 1);
	CHECK(Client_GetBufferedHostFrames() == 3);
	CHECK(AdvanceClientSimulation(true, 2) == 2 && packet == 2 && retained == 1);
	CHECK(Client_GetBufferedHostFrames() == 1 && snapshots == 2);

	Reset();
	leaveEvent = true;
	available = 3;
	CHECK(AdvanceClientSimulation(false, gClientCatchUpMax) == 1);
	CHECK(gGameOver && moves == 0 && terrainUpdates == 0 && retained == 1);
	CHECK(packet == 1);  // departure must also leave later packets queued

	// Host messages queued ahead of the next host tick are applied every frame, even one
	// with no tick planned, but never after the race is complete.
	Reset();
	RaceClock_Reset();
	float alpha = -1.0f;
	CHECK(AdvanceClientSimulationOnClock(true, 0, &alpha) == 0);
	CHECK(leading == 1 && consumed == 0 && retained == 1 && alpha == 1.0f);
	available = 1;
	CHECK(AdvanceClientSimulationOnClock(true, 1, &alpha) == 1);  // the held tick plays at once
	CHECK(leading == 2 && packet == 1 && alpha < 1.0f);
	gGameOver = true;
	CHECK(AdvanceClientSimulationOnClock(true, 1, &alpha) == 0);
	CHECK(leading == 2);
	puts("Simulation completion tests passed");
	return 0;
}

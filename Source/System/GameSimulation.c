#include "game.h"
#include "network.h"
#include "miscscreens.h"
#include "interpolation.h"

Boolean IsGameSimulationComplete(void)
{
	return gGameOver || (gTrackCompleted && gTrackCompletedCoolDownTimer <= 0.0f);
}

// CMR8: one authoritative step per applied host packet, shared by gameplay and
// the client pause menu while its pause request is still travelling to the host.
// Return true at the completion frame so catch-up never steps past that frame.
//
// Races step at the fixed SIM_TICK_HZ (gFramesPerSecondFrac == SIM_TICK_SECONDS)
// on every machine; see simtick.h.
Boolean StepGameSimulation(Boolean showPauseScreen)
{
	if (IsGameSimulationComplete())
		return true;

	// Rendering blends from the state at the start of this tick.
	InterpolationSnapshotTick();

	// Apply events after the seed exchange and before any simulation RNG draws.
	ApplyPendingFrameEvents();
	if (gGameOver)
		return true;

	gSimulationPaused = IsNetGamePaused();
	if (gSimulationPaused)
	{
		if (showPauseScreen)
			SetupNetPauseScreen();
		MoveObjects();
	}
	else
	{
		if (showPauseScreen)
			RemoveNetPauseScreen();
		MoveEverything();
		UpdateGameModeSpecifics();
		UpdateStartingLight();
	}
	DoPlayerTerrainUpdate();
	if (!gSimulationPaused)
	{
		gSimulationFrame++;

		// Charge the same dt as movement, including the frame that completes the
		// race. Hold renders and paused host packets must not consume cooldown.
		if (gTrackCompleted)
			gTrackCompletedCoolDownTimer = GAME_MAX(0.0f,
				gTrackCompletedCoolDownTimer - gFramesPerSecondFrac);
	}
	return IsGameSimulationComplete();
}

// Both client render paths consume through this boundary. In particular, the
// completion packet is the last packet consumed, even if more are queued.
// Applies up to maxSteps host packets, stepping once per packet, and returns how
// many it applied (the completion packet included).
int AdvanceClientSimulation(Boolean showPauseScreen, int maxSteps)
{
	int applied = 0;
	int duplicates = 0;
	for (int steps = 0; steps < maxSteps
		&& gIsNetworkClient && gNetGameInProgress && !IsGameSimulationComplete();)
	{
		HostConsumeResult result = Client_ConsumeHostPacketFromRing();
		if (result == kHostConsume_Applied)
		{
			Boolean complete = StepGameSimulation(showPauseScreen);
			applied++;
			if (complete)
			{
				// A departure may finish the game before the terrain update.
				// The pause menu still renders while fading out.
				KeepTerrainAliveForRender();
				break;
			}
			steps++;
		}
		else if (result == kHostConsume_Dup)
		{
			if (++duplicates > 2 * gClientCatchUpMax)
				break;
		}
		else
			break;
	}
	if (applied == 0)
		KeepTerrainAliveForRender();
	return applied;
}


/************************* RACE CLOCK *****************************/
//
// The wall clock that says how many race ticks are due each rendered frame (single
// player, LAN host, and a LAN client's playout of the host's packets).
//

static SimClock			gRaceClock;
static ClientPlayout	gClientPlayout;

static double ReadRaceClockSeconds(void)
{
	return (double) SDL_GetPerformanceCounter() / (double) SDL_GetPerformanceFrequency();
}

// Start counting race time now, owing one tick so the next frame steps once.
void RaceClock_Reset(void)
{
	SimClock_Reset(&gRaceClock, ReadRaceClockSeconds(), SIM_TICK_SECONDS);
	ClientPlayout_Reset(&gClientPlayout);
}

int RaceClock_TicksDue(void)
{
	return SimClock_Advance(&gRaceClock, ReadRaceClockSeconds(), SIM_TICK_SECONDS, SIM_MAX_TICKS_PER_FRAME);
}

float RaceClock_Alpha(void)
{
	return SimClock_Alpha(&gRaceClock, SIM_TICK_SECONDS);
}

// LAN client, once per rendered frame: apply the host packets the race clock says are due
// (see ClientPlayout_Plan), at most maxSteps, and return how many were applied. *outAlpha
// gets the render interpolation factor: 1 (the latest tick, no blending) while holding for
// the host.
int AdvanceClientSimulationOnClock(Boolean showPauseScreen, int maxSteps, float *outAlpha)
{
	int due = RaceClock_TicksDue();

			// Host messages queued ahead of the next host tick come before it in the stream
			// whether or not a tick is due, so apply them now: a host that sends only those for
			// a while must not fill the ring with them and stall it.

	if (gIsNetworkClient && gNetGameInProgress && !IsGameSimulationComplete())
		Client_ApplyLeadingHostMessages();

	int plan = ClientPlayout_Plan(&gClientPlayout, due, Client_GetBufferedHostFrames(), maxSteps);
	int applied = AdvanceClientSimulation(showPauseScreen, plan);
	float alpha = ClientPlayout_Applied(&gClientPlayout, &gRaceClock, SIM_TICK_SECONDS, applied);

	if (outAlpha)
		*outAlpha = alpha;
	return applied;
}

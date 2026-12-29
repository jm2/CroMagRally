#include "game.h"
#include "network.h"
#include "miscscreens.h"
#include "client_reserve.h"
#include "client_extrapolate.h"
#include "net_smooth.h"

Boolean IsGameSimulationComplete(void)
{
	return gGameOver || (gTrackCompleted && gTrackCompletedCoolDownTimer <= 0.0f);
}

// CMR8: one authoritative step per applied host packet, shared by gameplay and
// the client pause menu while its pause request is still travelling to the host.
// Return true at the completion frame so catch-up never steps past that frame.
Boolean StepGameSimulation(Boolean showPauseScreen)
{
	if (IsGameSimulationComplete())
		return true;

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

static ClientReserve gClientReserve;
static ClientExtrapolation gClientExtrapolation;

// At each race's start: no host frames kept in hand until a freeze asks for them, and the
// picture in step with the simulation.
void ResetClientPlayoutReserve(int framesPerSecond)
{
	ClientReserve_Reset(&gClientReserve, framesPerSecond);
	ClientExtrap_Reset(&gClientExtrapolation, gClientExtrapolate);
}

// How many frames the picture should run ahead of the simulation (NetSmooth.c draws it).
float GetClientExtrapolationLead(void)
{
	return gClientExtrapolation.lead;
}

// Both client render paths consume through this boundary. In particular, the
// completion packet is the last packet consumed, even if more are queued. It applies
// the host frames that have arrived, less the few the playout reserve keeps in hand
// against a host frame landing just after this look (see client_reserve.h).
Boolean AdvanceClientSimulation(Boolean showPauseScreen)
{
	Boolean terrainUpdated = false;
	int duplicates = 0;
	int steps = 0;
	float ticks = 0.0f;
	const int buffered = Client_GetBufferedHostFrames();
	const int budget = ClientReserve_Plan(&gClientReserve, buffered, gClientCatchUpMax);
	while (steps < budget
		&& gIsNetworkClient && gNetGameInProgress && !IsGameSimulationComplete())
	{
		HostConsumeResult result = Client_ConsumeHostPacketFromRing();
		if (result == kHostConsume_Applied)
		{
			Boolean complete = StepGameSimulation(showPauseScreen);
			NetSmooth_RecordStep();						// each car's motion, for the picture to run on
			ticks += ClientExtrap_StepTicks(gFramesPerSecondFrac, gTargetFPS);	// the host's dt for this frame
			terrainUpdated = true;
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
	if (gIsNetworkClient && gNetGameInProgress)
	{
		// A hold the picture runs through isn't a freeze yet: the reserve answers only the
		// ones that outlast the extrapolation.
		const bool holding = steps == 0 && buffered <= 0;
		const bool visible = ClientExtrap_Played(&gClientExtrapolation, steps, ticks, holding);
		ClientReserve_PlayedHold(&gClientReserve, buffered, steps, visible);
	}
	if (!terrainUpdated)
		KeepTerrainAliveForRender();
	return terrainUpdated;
}

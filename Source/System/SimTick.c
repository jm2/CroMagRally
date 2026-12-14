//
// SimTick.c
//
// Pure helpers for the fixed race tick: the wall-clock accumulator and the LAN client's
// playout planner. No game globals and no clock reads, so Tests/FixedTickTests.c can
// drive them with made-up frame times.
//

#include <limits.h>
#include <math.h>
#include "simtick.h"


/*********************** WALL-CLOCK TICK ACCUMULATOR **************************/

void SimClock_Reset(SimClock *clock, double now, double tickSeconds)
{
	clock->owed = tickSeconds;
	clock->lastNow = now;
	clock->started = true;
}


int SimClock_Advance(SimClock *clock, double now, double tickSeconds, int maxTicks)
{
	if (!clock->started)
		SimClock_Reset(clock, now, tickSeconds);

	double elapsed = now - clock->lastNow;
	clock->lastNow = now;

	if (!(elapsed > 0.0))									// clock went backwards, or NaN: owe nothing new
		elapsed = 0.0;

	clock->owed += elapsed;

	double whole = floor(clock->owed / tickSeconds);
	if (whole < 1.0)
		return 0;

	clock->owed -= whole * tickSeconds;						// keep only the fraction of a tick
	if (clock->owed < 0.0)
		clock->owed = 0.0;

	if (maxTicks < 0)
		maxTicks = 0;
	if (whole > (double) maxTicks)							// can't keep up: drop the excess whole ticks
		return maxTicks;

	return (int) whole;
}


float SimClock_Alpha(const SimClock *clock, double tickSeconds)
{
	double alpha = clock->owed / tickSeconds;
	if (!(alpha > 0.0))
		return 0.0f;
	if (alpha > 1.0)
		return 1.0f;
	return (float) alpha;
}


/*************************** LAN CLIENT PLAYOUT *******************************/

_Static_assert(CLIENT_PLAYOUT_TARGET_MIN <= CLIENT_PLAYOUT_TARGET_MAX
			   && CLIENT_PLAYOUT_TARGET_MAX < CLIENT_PLAYOUT_MAX_BACKLOG, "playout target range");

void ClientPlayout_Reset(ClientPlayout *playout)
{
	playout->lowWater = INT_MAX;
	playout->windowTicks = 0;
	playout->trimOwed = 0;
	playout->ticksDue = 0;
	playout->target = CLIENT_PLAYOUT_TARGET_MIN;
	playout->calmTicks = 0;
	playout->started = false;
	playout->holding = false;
	playout->resuming = false;
}


int ClientPlayout_Plan(ClientPlayout *playout, int ticksDue, int buffered, int maxSteps)
{
	if (ticksDue < 0)
		ticksDue = 0;
	if (buffered < 0)
		buffered = 0;
	if (maxSteps < 0)
		maxSteps = 0;

			/* A HOLD ENDS AS SOON AS A FRAME IS THERE, NOT AT THE CLOCK'S NEXT TICK */

	playout->resuming = playout->holding && ticksDue == 0 && buffered > 0;
	if (playout->resuming)
		ticksDue = 1;
	playout->ticksDue = ticksDue;

			/* PLAY WHAT THE CLOCK SAYS IS DUE, OR HOLD IF NOTHING IS BUFFERED */

	int steps = ticksDue < buffered ? ticksDue : buffered;

	if (ticksDue > 0)
	{
				/* PLAY OFF A STALL'S BURST AT ONCE, AND UNUSED LATENCY ONE FRAME AT A TIME */

		int left = buffered - steps;
		if (left > CLIENT_PLAYOUT_MAX_BACKLOG)
		{
			steps += left - playout->target;
			playout->trimOwed = 0;
		}
		else if (playout->trimOwed > 0 && left > playout->target)
		{
			steps++;
			playout->trimOwed--;
		}
	}

	if (steps > maxSteps)
		steps = maxSteps;

	if (ticksDue > 0)
	{
				/* MEASURE HOW MUCH OF THE BACKLOG THE JITTER ACTUALLY NEEDED */

		int left = buffered - steps;
		if (left < playout->lowWater)
			playout->lowWater = left;
		playout->windowTicks += ticksDue;

		if (playout->windowTicks >= CLIENT_PLAYOUT_WINDOW)
		{
			playout->trimOwed = playout->lowWater > playout->target ? playout->lowWater - playout->target : 0;
			playout->lowWater = INT_MAX;
			playout->windowTicks = 0;
		}
	}

	return steps;
}


float ClientPlayout_Applied(ClientPlayout *playout, SimClock *clock, double tickSeconds, int applied)
{
	if (applied > 0)
	{
		if (playout->resuming)
			clock->owed = 0.0;								// the frame just applied starts its tick now
		playout->holding = false;
		playout->started = true;
	}
	else if (playout->ticksDue > 0)							// wanted a frame, had none (or only duplicates)
	{
		if (!playout->holding && playout->started)			// a hold begins: keep a frame more in hand
		{
			if (playout->target < CLIENT_PLAYOUT_TARGET_MAX)
				playout->target++;
			playout->calmTicks = 0;
		}
		playout->holding = true;
	}
	playout->resuming = false;

			/* GIVE A FRAME OF THE RESERVE BACK AFTER A CALM SPELL */

	if (!playout->holding)
	{
		playout->calmTicks += playout->ticksDue;
		if (playout->calmTicks >= CLIENT_PLAYOUT_CALM_TICKS)
		{
			playout->calmTicks = 0;
			if (playout->target > CLIENT_PLAYOUT_TARGET_MIN)
				playout->target--;
		}
	}

	return playout->holding ? 1.0f : SimClock_Alpha(clock, tickSeconds);
}

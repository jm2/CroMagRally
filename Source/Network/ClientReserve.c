#include "client_reserve.h"

#include <limits.h>

_Static_assert(CLIENT_RESERVE_MAX >= 1 && CLIENT_RESERVE_CALM_SECONDS >= 1, "client reserve range");

void ClientReserve_Reset(ClientReserve *r, int framesPerSecond)
{
	if (framesPerSecond <= 0)
		framesPerSecond = 60;
	r->reserve = 0;
	r->lowWater = INT_MAX;
	r->calmFrames = 0;
	r->calmLimit = CLIENT_RESERVE_CALM_SECONDS * framesPerSecond;
	r->started = false;
	r->holding = false;
}


int ClientReserve_Plan(const ClientReserve *r, int buffered, int maxSteps)
{
	if (maxSteps <= 0)
		return 0;
	if (buffered <= 0)
		return maxSteps;						// nothing to keep back: the caller still drains non-frame messages

	int steps = buffered - r->reserve;			// play down to the reserve...
	if (steps < 1)
		steps = 1;								// ...but a late frame is what the reserve is for: play one rather than freeze
	return steps < maxSteps ? steps : maxSteps;
}


void ClientReserve_Played(ClientReserve *r, int buffered, int applied)
{
	ClientReserve_PlayedHold(r, buffered, applied, true);
}


void ClientReserve_PlayedHold(ClientReserve *r, int buffered, int applied, bool freezeVisible)
{
	if (applied <= 0)
	{
		if (buffered > 0)						// frames there but none applied (the race is over): not a freeze
			return;
		if (!freezeVisible)						// the picture ran through it: not yet a freeze to answer
			return;

				/* A FREEZE BEGINS: KEEP ONE MORE FRAME IN HAND */

		if (r->started && !r->holding)
		{
			if (r->reserve < CLIENT_RESERVE_MAX)
				r->reserve++;
			r->lowWater = INT_MAX;
			r->calmFrames = 0;
		}
		r->holding = true;
		return;
	}

	r->started = true;
	r->holding = false;

			/* GIVE A FRAME BACK AFTER A SPELL THAT NEVER NEEDED ONE IN HAND */

	int left = buffered - applied;
	if (left < r->lowWater)
		r->lowWater = left;
	if (++r->calmFrames >= r->calmLimit)
	{
		if (r->reserve > 0 && r->lowWater > 0)	// a frame was always left over: one fewer would not have frozen
			r->reserve--;
		r->lowWater = INT_MAX;
		r->calmFrames = 0;
	}
}

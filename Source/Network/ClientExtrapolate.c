#include "client_extrapolate.h"

_Static_assert(CLIENT_EXTRAP_MAX_FRAMES >= 1, "extrapolation cap");
_Static_assert(CLIENT_EXTRAP_DECAY > 0.0f && CLIENT_EXTRAP_DECAY < 1.0f, "extrapolation decay");

void ClientExtrap_Reset(ClientExtrapolation *e, bool enabled)
{
	e->lead = 0.0f;
	e->started = false;
	e->enabled = enabled;
}


bool ClientExtrap_Played(ClientExtrapolation *e, int steps, float ticks, bool holding)
{
	if (steps > 0)
	{
		if (e->started && e->lead > 0.0f)
		{
			float lead = e->lead + 1.0f - ticks;				// the picture advances one tick, the simulation `ticks`
			if (lead > 0.0f && steps == 1)
				lead -= CLIENT_EXTRAP_DECAY;
			e->lead = lead > 0.0f ? lead : 0.0f;
		}
		e->started = true;
		return false;
	}

	if (!holding || !e->started)
		return false;
	if (!e->enabled)
		return true;

	const bool visible = e->lead >= (float) CLIENT_EXTRAP_MAX_FRAMES;
	e->lead += 1.0f;
	if (e->lead > (float) CLIENT_EXTRAP_MAX_FRAMES)
		e->lead = (float) CLIENT_EXTRAP_MAX_FRAMES;
	return visible;
}

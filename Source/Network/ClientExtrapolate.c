#include "client_extrapolate.h"

_Static_assert(CLIENT_EXTRAP_MAX_FRAMES >= 1, "extrapolation cap");
_Static_assert(CLIENT_EXTRAP_DECAY > 0.0f && CLIENT_EXTRAP_DECAY < 1.0f, "extrapolation decay");
_Static_assert(CLIENT_EXTRAP_BEHIND_FRAMES >= 0, "how far behind the picture may draw");
_Static_assert(CLIENT_EXTRAP_SLOW_RATE > 0.0f && CLIENT_EXTRAP_SLOW_RATE < 1.0f, "slow-client share rate");
_Static_assert(CLIENT_EXTRAP_SLOW_OFF < CLIENT_EXTRAP_SLOW_ON, "slow-client hysteresis");

void ClientExtrap_Reset(ClientExtrapolation *e, bool enabled)
{
	e->lead = 0.0f;
	e->started = false;
	e->enabled = enabled;
	e->multiStep = 0.0f;
	e->slow = false;
}


bool ClientExtrap_Played(ClientExtrapolation *e, int steps, float ticks, bool holding)
{
	if (steps > 0)
	{
		if (e->started && e->enabled)
		{
			e->multiStep += CLIENT_EXTRAP_SLOW_RATE * ((steps > 1 ? 1.0f : 0.0f) - e->multiStep);
			if (e->slow ? e->multiStep < CLIENT_EXTRAP_SLOW_OFF : e->multiStep > CLIENT_EXTRAP_SLOW_ON)
				e->slow = !e->slow;

			float lead = e->lead + 1.0f - ticks;				// the picture advances one tick, the simulation `ticks`
			if (steps == 1)										// no catch-up: ease back toward the simulation
			{
				if (lead > 0.0f)
					lead = lead > CLIENT_EXTRAP_DECAY ? lead - CLIENT_EXTRAP_DECAY : 0.0f;
				else if (lead < 0.0f)
					lead = lead < -CLIENT_EXTRAP_DECAY ? lead + CLIENT_EXTRAP_DECAY : 0.0f;
			}
			float behind = -(float) CLIENT_EXTRAP_BEHIND_FRAMES;
			if (e->slow)										// no further behind than it is: it eases back level
				behind = e->lead < 0.0f ? (e->lead > behind ? e->lead : behind) : 0.0f;
			e->lead = lead > behind ? lead : behind;			// further back than that: jump the rest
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

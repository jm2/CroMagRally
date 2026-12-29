#include "client_extrapolate.h"

_Static_assert(CLIENT_EXTRAP_MAX_FRAMES >= 1, "extrapolation cap");
_Static_assert(CLIENT_EXTRAP_DECAY > 0.0f && CLIENT_EXTRAP_DECAY < 1.0f, "extrapolation decay");
_Static_assert(CLIENT_EXTRAP_BEHIND_FRAMES >= 0, "how far behind the picture may draw");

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
		if (e->started && e->enabled)
		{
			float lead = e->lead + 1.0f - ticks;				// the picture advances one tick, the simulation `ticks`
			if (steps == 1)										// no catch-up: ease back toward the simulation
			{
				if (lead > 0.0f)
					lead = lead > CLIENT_EXTRAP_DECAY ? lead - CLIENT_EXTRAP_DECAY : 0.0f;
				else if (lead < 0.0f)
					lead = lead < -CLIENT_EXTRAP_DECAY ? lead + CLIENT_EXTRAP_DECAY : 0.0f;
			}
			const float behind = -(float) CLIENT_EXTRAP_BEHIND_FRAMES;
			e->lead = lead > behind ? lead : behind;			// further back than the last step: jump the rest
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

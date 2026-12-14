// Fixed race tick: the wall-clock accumulator, the LAN client's playout planner, the
// per-tick input edge latch, and the netcode constants rescaled from 60 Hz frames.

#include "simtick.h"
#include "inputstate.h"
#include "game.h"
#include "network.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#define CHECK(condition) do { if (!(condition)) { \
	fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #condition); \
	exit(EXIT_FAILURE); } } while (0)


/************************* ACCUMULATOR *****************************/

// Runs frames of the given length for `seconds` and returns the ticks stepped.
static int RunFrames(SimClock *clock, double *now, double frameSeconds, double seconds, int *maxPerFrame)
{
	int total = 0;
	int frames = (int) lround(seconds / frameSeconds);
	for (int f = 0; f < frames; f++)
	{
		*now += frameSeconds;
		int ticks = SimClock_Advance(clock, *now, SIM_TICK_SECONDS, SIM_MAX_TICKS_PER_FRAME);
		CHECK(ticks >= 0 && ticks <= SIM_MAX_TICKS_PER_FRAME);
		float alpha = SimClock_Alpha(clock, SIM_TICK_SECONDS);
		CHECK(alpha >= 0.0f && alpha <= 1.0f);
		if (maxPerFrame && ticks > *maxPerFrame)
			*maxPerFrame = ticks;
		total += ticks;
	}
	return total;
}

static void TestAccumulator(void)
{
	SimClock clock;
	double now = 1000.0;

			// The first frame after a reset steps once, then waits for the wall clock.

	SimClock_Reset(&clock, now, SIM_TICK_SECONDS);
	CHECK(SimClock_Advance(&clock, now, SIM_TICK_SECONDS, SIM_MAX_TICKS_PER_FRAME) == 1);
	CHECK(SimClock_Advance(&clock, now, SIM_TICK_SECONDS, SIM_MAX_TICKS_PER_FRAME) == 0);
	CHECK(SimClock_Alpha(&clock, SIM_TICK_SECONDS) == 0.0f);

			// Any display rate steps the same race time: SIM_TICK_HZ ticks a second.

	static const double kDisplayHz[] = {30, 50, 59.94, 60, 75, 90, 120, 144, 165, 240, 360};
	for (size_t i = 0; i < sizeof(kDisplayHz) / sizeof(kDisplayHz[0]); i++)
	{
		int most = 0;
		int ticks = RunFrames(&clock, &now, 1.0 / kDisplayHz[i], 10.0, &most);
		CHECK(abs(ticks - 10 * SIM_TICK_HZ) <= 1);
		CHECK(most <= (int) ceil(SIM_TICK_HZ / kDisplayHz[i]) + 1);
	}

			// Half a tick in: alpha says so, and the next half steps exactly one tick.

	SimClock_Reset(&clock, now, SIM_TICK_SECONDS);
	CHECK(SimClock_Advance(&clock, now, SIM_TICK_SECONDS, SIM_MAX_TICKS_PER_FRAME) == 1);
	now += SIM_TICK_SECONDS * 0.5;
	CHECK(SimClock_Advance(&clock, now, SIM_TICK_SECONDS, SIM_MAX_TICKS_PER_FRAME) == 0);
	CHECK(fabsf(SimClock_Alpha(&clock, SIM_TICK_SECONDS) - 0.5f) < 1e-4f);
	now += SIM_TICK_SECONDS * 0.501;
	CHECK(SimClock_Advance(&clock, now, SIM_TICK_SECONDS, SIM_MAX_TICKS_PER_FRAME) == 1);
	CHECK(SimClock_Alpha(&clock, SIM_TICK_SECONDS) < 2e-3f);

			// A long stall runs at most SIM_MAX_TICKS_PER_FRAME and drops the rest, keeping
			// only the fraction of a tick, so the next frame doesn't burst again.

	now += SIM_TICK_SECONDS * 0.25;
	CHECK(SimClock_Advance(&clock, now, SIM_TICK_SECONDS, SIM_MAX_TICKS_PER_FRAME) == 0);
	now += 2.0;
	CHECK(SimClock_Advance(&clock, now, SIM_TICK_SECONDS, SIM_MAX_TICKS_PER_FRAME) == SIM_MAX_TICKS_PER_FRAME);
	CHECK(SimClock_Alpha(&clock, SIM_TICK_SECONDS) < 1.0f);
	now += SIM_TICK_SECONDS * 0.1;
	CHECK(SimClock_Advance(&clock, now, SIM_TICK_SECONDS, SIM_MAX_TICKS_PER_FRAME) <= 1);

			// A clock that goes backwards owes nothing (and doesn't owe it back later).

	SimClock_Reset(&clock, now, SIM_TICK_SECONDS);
	CHECK(SimClock_Advance(&clock, now, SIM_TICK_SECONDS, SIM_MAX_TICKS_PER_FRAME) == 1);
	CHECK(SimClock_Advance(&clock, now - 1.0, SIM_TICK_SECONDS, SIM_MAX_TICKS_PER_FRAME) == 0);
	CHECK(SimClock_Advance(&clock, now - 1.0 + SIM_TICK_SECONDS * 1.5, SIM_TICK_SECONDS, SIM_MAX_TICKS_PER_FRAME) == 1);
}


/************************* INPUT EDGES *****************************/

static void TestEdgeLatch(void)
{
	InputEdgeLatch latch;
	const uint32_t A = 1u << 3, B = 1u << 7;

			// A press read on a frame that runs no tick reaches the next tick.

	InputEdgeLatch_Reset(&latch);
	InputEdgeLatch_Sample(&latch, A);			// frame 1: no tick
	InputEdgeLatch_Sample(&latch, A);			// frame 2: still held
	CHECK(InputEdgeLatch_Take(&latch) == A);	// ...its tick sees the press once
	CHECK(InputEdgeLatch_Take(&latch) == 0);	// the frame's second tick doesn't see it again
	InputEdgeLatch_Sample(&latch, A);			// still held next frame: no new press
	CHECK(InputEdgeLatch_Take(&latch) == 0);

			// A tap that is down and up again between two ticks still counts once.

	InputEdgeLatch_Sample(&latch, 0);
	InputEdgeLatch_Sample(&latch, B);
	InputEdgeLatch_Sample(&latch, 0);
	CHECK(InputEdgeLatch_Take(&latch) == B);
	CHECK(InputEdgeLatch_Take(&latch) == 0);

			// Release and press again: a new press.

	InputEdgeLatch_Sample(&latch, A | B);
	CHECK(InputEdgeLatch_Take(&latch) == (A | B));
	InputEdgeLatch_Sample(&latch, B);
	InputEdgeLatch_Sample(&latch, A | B);
	CHECK(InputEdgeLatch_Take(&latch) == A);

			// Over a long run of frames with 0..3 ticks each, every press is taken by
			// exactly one tick, and no tick sees a press that wasn't made.

	InputEdgeLatch_Reset(&latch);
	uint32_t rng = 12345, level = 0;
	int presses = 0, delivered = 0, pending = 0;
	for (int frame = 0; frame < 10000; frame++)
	{
		rng = rng * 1103515245u + 12345u;
		uint32_t newLevel = (rng >> 16) & (A | B);
		if ((newLevel & A) && !(level & A)) { presses++; pending |= 1; }
		if ((newLevel & B) && !(level & B)) { presses++; pending |= 2; }
		level = newLevel;
		InputEdgeLatch_Sample(&latch, level);

		int ticks = (int) ((rng >> 8) % 4);
		for (int t = 0; t < ticks; t++)
		{
			uint32_t edges = InputEdgeLatch_Take(&latch);
			CHECK(!(edges & A) || (pending & 1));
			CHECK(!(edges & B) || (pending & 2));
			if (edges & A) { delivered++; pending &= ~1; }
			if (edges & B) { delivered++; pending &= ~2; }
		}
	}
	uint32_t left = InputEdgeLatch_Take(&latch);
	delivered += ((left & A) != 0) + ((left & B) != 0);
	CHECK(presses > 1000);
	// A press made again before a tick took the first merges with it, as it always did
	// within one frame; every press is otherwise delivered exactly once.
	CHECK(delivered <= presses && delivered >= presses * 9 / 10);

			// Leaving the pause menu (DiscardLocalInputPresses after GetLocalKeyState): a
			// press latched before the pause, and the menu's confirm still held on the way
			// out, never reach the race; the key stays held, and a new press counts again.

	InputEdgeLatch_Reset(&latch);
	InputEdgeLatch_Sample(&latch, B);			// pressed on the frame that paused
	InputEdgeLatch_Sample(&latch, A);			// the menu's last frame: confirm (A) down, B up
	InputEdgeLatch_Take(&latch);				// discarded
	InputEdgeLatch_Sample(&latch, A);			// first race frame: A still held
	CHECK(InputEdgeLatch_Take(&latch) == 0);
	CHECK(latch.level == A);
	InputEdgeLatch_Sample(&latch, 0);
	InputEdgeLatch_Sample(&latch, A);
	CHECK(InputEdgeLatch_Take(&latch) == A);

			// LAN client uplink: each packet carries the presses since the previous one, and
			// the host applies exactly those. Deriving them from two packets' held bits
			// (held & ~prevHeld) would miss a release and re-press between packets, and would
			// turn a key held as the pause menu closes into a press against its neutral packets.

	uint32_t held, prevHeld;
	InputEdgeLatch_Reset(&latch);
	InputEdgeLatch_Sample(&latch, A);
	CHECK(InputEdgeLatch_TakeUplink(&latch, &held) == A && held == A);		// pressed
	CHECK(InputEdgeLatch_TakeUplink(&latch, &held) == 0 && held == A);		// held
	prevHeld = held;
	InputEdgeLatch_Sample(&latch, 0);
	InputEdgeLatch_Sample(&latch, A);										// released and re-pressed
	CHECK(InputEdgeLatch_TakeUplink(&latch, &held) == A && held == A);
	CHECK((held & ~prevHeld) == 0);											// what deriving would have seen
	InputEdgeLatch_Sample(&latch, 0);
	InputEdgeLatch_Sample(&latch, B);
	InputEdgeLatch_Sample(&latch, 0);										// a tap already released
	CHECK(InputEdgeLatch_TakeUplink(&latch, &held) == B && held == B);
	CHECK(InputEdgeLatch_TakeUplink(&latch, &held) == 0 && held == 0);

	InputEdgeLatch_Reset(&latch);
	prevHeld = 0;															// the menu's neutral packets
	InputEdgeLatch_Sample(&latch, A);										// confirm held as the menu closes
	InputEdgeLatch_Take(&latch);											// discarded on the way out
	CHECK(InputEdgeLatch_TakeUplink(&latch, &held) == 0 && held == A);		// held, not pressed
	CHECK((held & ~prevHeld) == A);											// what deriving would have seen
}


/************************* CLIENT PLAYOUT *****************************/

// Simulates a client: each frame `arrivals[f]` host packets arrive, the clock says `due`
// ticks are due. Returns the frames that held (wanted a tick, had nothing).
static int Playout(ClientPlayout *playout, int *buffered, const int *arrivals, int numArrivals,
				   int due, int frames, int *stepped)
{
	int holds = 0;
	for (int f = 0; f < frames; f++)
	{
		*buffered += arrivals[f % numArrivals];
		int steps = ClientPlayout_Plan(playout, due, *buffered, SIM_MAX_TICKS_PER_FRAME);
		CHECK(steps >= 0 && steps <= *buffered && steps <= SIM_MAX_TICKS_PER_FRAME);
		if (steps == 0 && due > 0)
			holds++;
		*buffered -= steps;
		*stepped += steps;
	}
	return holds;
}

static void TestClientPlayout(void)
{
	ClientPlayout playout;
	int buffered, stepped;

			/* PLAYS WHAT IS DUE, HOLDS WHEN EMPTY */

	ClientPlayout_Reset(&playout);
	CHECK(ClientPlayout_Plan(&playout, 2, 5, SIM_MAX_TICKS_PER_FRAME) == 2);
	CHECK(ClientPlayout_Plan(&playout, 2, 1, SIM_MAX_TICKS_PER_FRAME) == 1);
	CHECK(ClientPlayout_Plan(&playout, 2, 0, SIM_MAX_TICKS_PER_FRAME) == 0);
	CHECK(ClientPlayout_Plan(&playout, 0, 2, SIM_MAX_TICKS_PER_FRAME) == 0);

			/* A STALL'S BURST IS PLAYED OFF AT ONCE, WITHIN THE PER-FRAME CAP */

	ClientPlayout_Reset(&playout);
	int burst = CLIENT_PLAYOUT_MAX_BACKLOG + 6;
	CHECK(ClientPlayout_Plan(&playout, 1, burst, 100) == burst - CLIENT_PLAYOUT_TARGET_MIN);
	CHECK(ClientPlayout_Plan(&playout, 1, burst, 3) == 3);

			/* STEADY ARRIVALS WITH SURPLUS LATENCY: TRIMMED DOWN TO THE TARGET, THEN STEADY */

	static const int one[] = {1};
	ClientPlayout_Reset(&playout);
	buffered = CLIENT_PLAYOUT_TARGET_MIN + 5;
	stepped = 0;
	CHECK(Playout(&playout, &buffered, one, 1, 1, 20 * CLIENT_PLAYOUT_WINDOW, &stepped) == 0);
	CHECK(buffered == CLIENT_PLAYOUT_TARGET_MIN);
	CHECK(stepped == 20 * CLIENT_PLAYOUT_WINDOW + 5);

			// ...and the same at 60 Hz rendering (two ticks, two packets a frame).

	static const int two[] = {2};
	ClientPlayout_Reset(&playout);
	buffered = CLIENT_PLAYOUT_TARGET_MIN + 7;
	stepped = 0;
	CHECK(Playout(&playout, &buffered, two, 1, 2, 20 * CLIENT_PLAYOUT_WINDOW, &stepped) == 0);
	CHECK(buffered == CLIENT_PLAYOUT_TARGET_MIN);

			/* JITTERY ARRIVALS: THE BACKLOG THE JITTER NEEDS IS KEPT, SO NO HOLDS */

	static const int pairs[] = {2, 0};
	static const int clumps[] = {3, 0, 0};
	ClientPlayout_Reset(&playout);
	buffered = 0;
	stepped = 0;
	CHECK(Playout(&playout, &buffered, pairs, 2, 1, 1000, &stepped) == 0);
	CHECK(stepped == 1000);
	ClientPlayout_Reset(&playout);
	buffered = 0;
	stepped = 0;
	CHECK(Playout(&playout, &buffered, clumps, 3, 1, 999, &stepped) == 0);
	CHECK(stepped == 999);

			/* A DISPLAY FASTER THAN THE TICK: FRAMES WITH NOTHING DUE NEVER STEP */

	ClientPlayout_Reset(&playout);
	CHECK(ClientPlayout_Plan(&playout, 0, CLIENT_PLAYOUT_MAX_BACKLOG + 10, SIM_MAX_TICKS_PER_FRAME) == 0);
}

// One tick of a client drawing a frame a tick: `arrivals` host packets come in, it plans and
// applies. Returns 1 if it held. No per-frame step cap here (TestClientPlayout covers that),
// so a stall's burst is played off on the frame it arrives.
static int PlayoutTick(ClientPlayout *playout, SimClock *clock, int *buffered, int arrivals)
{
	*buffered += arrivals;
	int steps = ClientPlayout_Plan(playout, 1, *buffered, 1000);
	*buffered -= steps;
	ClientPlayout_Applied(playout, clock, 1.0 / SIM_TICK_HZ, steps);
	CHECK(playout->target >= CLIENT_PLAYOUT_TARGET_MIN && playout->target <= CLIENT_PLAYOUT_TARGET_MAX);
	return steps == 0;
}

static int PlayoutTicks(ClientPlayout *playout, SimClock *clock, int *buffered, int arrivals, int ticks)
{
	int holds = 0;
	for (int i = 0; i < ticks; i++)
		holds += PlayoutTick(playout, clock, buffered, arrivals);
	return holds;
}

// The frames kept in hand adapt: a hold (a stall the reserve didn't cover) keeps one more,
// up to CLIENT_PLAYOUT_TARGET_MAX, so a like stall next time freezes that much less; a calm
// spell gives them back one at a time. (At a 60 Hz tick the range is a single value.)
static void TestClientPlayoutAdapts(void)
{
	ClientPlayout playout;
	SimClock clock = {0};
	int buffered = 0;
	const int raised = CLIENT_PLAYOUT_TARGET_MIN < CLIENT_PLAYOUT_TARGET_MAX
					 ? CLIENT_PLAYOUT_TARGET_MIN + 1 : CLIENT_PLAYOUT_TARGET_MIN;
	const int stall = CLIENT_PLAYOUT_MAX_BACKLOG + 2;

			/* WAITING FOR THE HOST'S FIRST FRAME IS THE RACE STARTING, NOT JITTER */

	ClientPlayout_Reset(&playout);
	CHECK(PlayoutTicks(&playout, &clock, &buffered, 0, 5) == 5);
	CHECK(playout.target == CLIENT_PLAYOUT_TARGET_MIN);
	CHECK(PlayoutTicks(&playout, &clock, &buffered, 1, SIM_TICK_HZ) == 0);
	CHECK(playout.target == CLIENT_PLAYOUT_TARGET_MIN);

			/* A STALL RAISES IT ONCE, HOWEVER LONG; ITS BURST IS PLAYED OFF DOWN TO THE NEW TARGET */

	CHECK(PlayoutTicks(&playout, &clock, &buffered, 0, stall) == stall);
	CHECK(playout.target == raised);
	CHECK(PlayoutTick(&playout, &clock, &buffered, stall + 1) == 0);
	CHECK(buffered == raised);

			// ...so a stall of that many ticks is now covered without a hold.

	CHECK(PlayoutTicks(&playout, &clock, &buffered, 0, raised) == 0);
	CHECK(PlayoutTick(&playout, &clock, &buffered, raised + 1) == 0);
	CHECK(playout.target == raised);

			/* A CALM SPELL GIVES THE FRAME BACK, AND THE TRIM PLAYS IT OFF */

	CHECK(PlayoutTicks(&playout, &clock, &buffered, 1, CLIENT_PLAYOUT_CALM_TICKS + 2 * CLIENT_PLAYOUT_WINDOW) == 0);
	CHECK(playout.target == CLIENT_PLAYOUT_TARGET_MIN);
	CHECK(buffered == CLIENT_PLAYOUT_TARGET_MIN);

			/* REPEATED STALLS STOP AT THE MAXIMUM */

	for (int i = 0; i < CLIENT_PLAYOUT_TARGET_MAX + 2; i++)
	{
		int before = buffered;
		CHECK(PlayoutTicks(&playout, &clock, &buffered, 0, stall) == stall - before);
		PlayoutTick(&playout, &clock, &buffered, stall + 1);
		CHECK(buffered == playout.target);
	}
	CHECK(playout.target == CLIENT_PLAYOUT_TARGET_MAX);

			/* A RESET STARTS OVER */

	ClientPlayout_Reset(&playout);
	CHECK(playout.target == CLIENT_PLAYOUT_TARGET_MIN);
}

// A client drawing two frames a tick (240 Hz at a 120 Hz tick) whose host packet comes
// late: the frame it arrives on ends the hold at once, between the clock's ticks, and
// drawing goes on smoothly from the tick it held on, with the clock rephased to the packet.
// The tick is 1/128 s here, not tick: exact in binary, so half-tick frames add
// up to whole ticks exactly whatever SIM_TICK_HZ a build uses (the logic doesn't depend on it).
static void TestClientHoldResume(void)
{
	const double tick = 1.0 / 128;
	const double frame = tick / 2;
	SimClock clock;
	ClientPlayout playout;
	double now = 50.0;
	int buffered = 1, steps;
	float alpha;

	SimClock_Reset(&clock, now, tick);
	ClientPlayout_Reset(&playout);

			// Racing along: tick N is played.

	steps = ClientPlayout_Plan(&playout, SimClock_Advance(&clock, now, tick, SIM_MAX_TICKS_PER_FRAME), buffered, SIM_MAX_TICKS_PER_FRAME);
	CHECK(steps == 1);
	buffered -= steps;
	alpha = ClientPlayout_Applied(&playout, &clock, tick, steps);
	CHECK(alpha == 0.0f && !playout.holding);

	now += frame;												// between ticks: draws halfway to N
	steps = ClientPlayout_Plan(&playout, SimClock_Advance(&clock, now, tick, SIM_MAX_TICKS_PER_FRAME), buffered, SIM_MAX_TICKS_PER_FRAME);
	CHECK(steps == 0);
	alpha = ClientPlayout_Applied(&playout, &clock, tick, steps);
	CHECK(fabsf(alpha - 0.5f) < 1e-3f);

			// Frame 0: tick N+1 is due, its packet isn't there: hold, drawing tick N as is.

	now += frame;
	int due = SimClock_Advance(&clock, now, tick, SIM_MAX_TICKS_PER_FRAME);
	CHECK(due == 1);
	steps = ClientPlayout_Plan(&playout, due, buffered, SIM_MAX_TICKS_PER_FRAME);
	CHECK(steps == 0);
	alpha = ClientPlayout_Applied(&playout, &clock, tick, steps);
	CHECK(alpha == 1.0f && playout.holding);

			// Frame 1: nothing due by the clock, but the packet has arrived: play it now
			// (not a frame later), drawing from tick N with the clock rephased to it.

	now += frame;
	buffered++;
	due = SimClock_Advance(&clock, now, tick, SIM_MAX_TICKS_PER_FRAME);
	CHECK(due == 0);
	steps = ClientPlayout_Plan(&playout, due, buffered, SIM_MAX_TICKS_PER_FRAME);
	CHECK(steps == 1);
	buffered -= steps;
	alpha = ClientPlayout_Applied(&playout, &clock, tick, steps);
	CHECK(alpha == 0.0f && !playout.holding);

			// Frame 2: halfway to N+1, a whole frame on, not frozen at N.

	now += frame;
	buffered++;													// N+2 arrives on time
	due = SimClock_Advance(&clock, now, tick, SIM_MAX_TICKS_PER_FRAME);
	CHECK(due == 0);
	steps = ClientPlayout_Plan(&playout, due, buffered, SIM_MAX_TICKS_PER_FRAME);
	CHECK(steps == 0);
	alpha = ClientPlayout_Applied(&playout, &clock, tick, steps);
	CHECK(fabsf(alpha - 0.5f) < 1e-3f);

			// Frame 3: the rephased clock's next tick plays N+2.

	now += frame;
	due = SimClock_Advance(&clock, now, tick, SIM_MAX_TICKS_PER_FRAME);
	CHECK(due == 1);
	steps = ClientPlayout_Plan(&playout, due, buffered, SIM_MAX_TICKS_PER_FRAME);
	CHECK(steps == 1);
	buffered -= steps;
	alpha = ClientPlayout_Applied(&playout, &clock, tick, steps);
	CHECK(alpha < 1e-3f && buffered == 0);

			// A hold with nothing buffered stays a hold (alpha 1) on the frames between ticks,
			// and with no room to step (maxSteps 0) a buffered packet doesn't end it.

	now += frame;
	CHECK(ClientPlayout_Plan(&playout, SimClock_Advance(&clock, now, tick, SIM_MAX_TICKS_PER_FRAME), 0, SIM_MAX_TICKS_PER_FRAME) == 0);
	CHECK(ClientPlayout_Applied(&playout, &clock, tick, 0) < 1.0f);
	now += frame;
	CHECK(ClientPlayout_Plan(&playout, SimClock_Advance(&clock, now, tick, SIM_MAX_TICKS_PER_FRAME), 0, SIM_MAX_TICKS_PER_FRAME) == 0);
	CHECK(ClientPlayout_Applied(&playout, &clock, tick, 0) == 1.0f);
	now += frame;
	CHECK(ClientPlayout_Plan(&playout, SimClock_Advance(&clock, now, tick, SIM_MAX_TICKS_PER_FRAME), 0, SIM_MAX_TICKS_PER_FRAME) == 0);
	CHECK(ClientPlayout_Applied(&playout, &clock, tick, 0) == 1.0f);
	CHECK(ClientPlayout_Plan(&playout, 0, 1, 0) == 0);
	CHECK(ClientPlayout_Applied(&playout, &clock, tick, 0) == 1.0f);
	CHECK(ClientPlayout_Plan(&playout, 0, 1, SIM_MAX_TICKS_PER_FRAME) == 1);
	CHECK(ClientPlayout_Applied(&playout, &clock, tick, 1) == 0.0f);
}


/************************* RESCALED CONSTANTS *****************************/

static void TestRescaledConstants(void)
{
	const double perTick = 60.0 / SIM_TICK_HZ;

	CHECK(fabs(NET_SYNC_PULL_PER_TICK - (1.0 - pow(1.0 - 0.2, perTick))) < 1e-7);
	CHECK(fabs(NET_SUB_ANALOG_DECAY_PER_TICK - pow(0.9, perTick)) < 1e-7);

			// The same per second as the 60 Hz tuning.

	CHECK(fabs(pow(1.0 - NET_SYNC_PULL_PER_TICK, SIM_TICK_HZ) - pow(0.8, 60)) < 1e-6);
	CHECK(fabs(pow(NET_SUB_ANALOG_DECAY_PER_TICK, SIM_TICK_HZ) - pow(0.9, 60)) < 1e-5);

	CHECK(SIM_TICKS_FROM_60HZ(60) == SIM_TICK_HZ);
	CHECK(NET_SUB_DECAY_AFTER == SIM_TICKS_FROM_60HZ(30));
	CHECK(NET_MAX_INPUT_DEPTH == SIM_TICKS_FROM_60HZ(8));
	CHECK(NET_MAX_EVENT_LEAD > NET_MAX_INPUT_DEPTH);
	CHECK(NET_INPUT_QUEUE_SIZE >= SIM_TICK_HZ * 2);			// a couple of seconds of input
}


/************************* SUBSTITUTED STEERING *****************************/

// A silent client's car holds its last real steering for NET_SUB_DECAY_AFTER substituted
// ticks, then coasts: the steering decays toward 0 from tick to tick (it used to restart
// from the real steering every tick, so it stayed at 0.95 of it for good).
static void TestCoastSteering(void)
{
	const OGLVector2D real = {0.8f, -0.5f};
	OGLVector2D coast = real;

	for (int streak = 1; streak <= NET_SUB_DECAY_AFTER; streak++)
	{
		CHECK(!NetSub_CoastSteering(&coast, streak));
		CHECK(coast.x == real.x && coast.y == real.y);
	}

	float expected = 1.0f;
	for (int streak = NET_SUB_DECAY_AFTER + 1; streak <= NET_SUB_DECAY_AFTER + SIM_TICK_HZ; streak++)
	{
		CHECK(NetSub_CoastSteering(&coast, streak));
		expected *= NET_SUB_ANALOG_DECAY_PER_TICK;
		CHECK(fabsf(coast.x - real.x * expected) < 1e-6f);
		CHECK(fabsf(coast.y - real.y * expected) < 1e-6f);
	}

			// A second of coasting decays it as 60 Hz frames of 0.9 each did: nearly straight.

	CHECK(fabs(coast.x - real.x * pow(0.9, 60)) < 1e-5);
	CHECK(fabsf(coast.x) < 0.01f * fabsf(real.x));
}


int main(void)
{
	TestAccumulator();
	TestEdgeLatch();
	TestClientPlayout();
	TestClientPlayoutAdapts();
	TestClientHoldResume();
	TestRescaledConstants();
	TestCoastSteering();
	puts("Fixed tick tests passed");
	return 0;
}

/****************************/
/*   	  INPUT.C	   	    */
/* (c)2000 Pangea Software  */
/* By Brian Greenstone      */
/****************************/


/***************/
/* EXTERNALS   */
/***************/

#include "game.h"
#include "inputstate.h"


/**********************/
/*     PROTOTYPES     */
/**********************/

static void GetLocalKeyStateForPlayer(short playerNum, short gamepadSlot);


/****************************/
/*    CONSTANTS             */
/****************************/



/**********************/
/*     VARIABLES      */
/**********************/

		// Races simulate at a fixed tick while the controls are read once per rendered frame,
		// so a frame can run zero, one or several ticks. Presses are latched here per local
		// player slot and handed to exactly one tick (ApplyLocalInputEdgesForTick) or, on a
		// LAN client, to one uplink packet (TakeLocalUplinkInput).

static InputEdgeLatch	gLocalInputEdges[MAX_PLAYERS];
static uint32_t			gLocalTickEdges[MAX_PLAYERS];		// what this tick was handed, whatever the AI does to controlBits_New
static OGLVector2D		gLocalAnalogSteering[MAX_PLAYERS];	// as read, whatever a host packet since wrote into gPlayerInfo
static uint32_t			gLocalInputSlots;					// bit n: slot n was read from this machine's controls
static Boolean			gLocalUplinkNeutral;				// LAN client's pause menu is open: uplink packets carry no controls


/************************* INIT INPUT *********************************/

void InitInput(void)
{
	ResetInputForNewSession();		// clear input statics left over from a reused process (Android)
	InstallInputEventWatch();
}

/**************** READ KEYBOARD *************/

void ReadKeyboard(void)
{


			/* READ REAL KEYBOARD & INPUT SPROCKET KEYMAP */

	DoSDLMaintenance();


#if _DEBUG
	if (GetNewKeyState(SDL_SCANCODE_KP_1))		gPlayerInfo[0].superSuspensionTimer	+= 3;
	if (GetNewKeyState(SDL_SCANCODE_KP_2))		gPlayerInfo[0].stickyTiresTimer		+= 3;
	if (GetNewKeyState(SDL_SCANCODE_KP_3))		gPlayerInfo[0].invisibilityTimer	+= 3;
	if (GetNewKeyState(SDL_SCANCODE_KP_4))		gPlayerInfo[0].nitroTimer			+= 3;
	if (GetNewKeyState(SDL_SCANCODE_KP_5))		gPlayerInfo[0].flamingTimer			+= 3;
	if (GetNewKeyState(SDL_SCANCODE_KP_6))		gPlayerInfo[0].frozenTimer			+= 3;
	if (GetNewKeyState(SDL_SCANCODE_KP_DIVIDE))	gPlayerInfo[0].numTokens++;
#endif
}


#pragma mark -

/******************* INIT CONTROL BITS *********************/
//
// Called when each level is initialized.
//

void InitControlBits(void)
{
int	i;

	for (i = 0; i < MAX_PLAYERS; i++)
	{
		gPlayerInfo[i].controlBits = gPlayerInfo[i].controlBits_New = 0;
		InputEdgeLatch_Reset(&gLocalInputEdges[i]);
		gLocalTickEdges[i] = 0;
		gLocalAnalogSteering[i] = (OGLVector2D) {0, 0};
	}
	gLocalInputSlots = 0;
	gLocalUplinkNeutral = false;
}


/********************* GET LOCAL KEY STATE *************************/
//
// Called once per rendered frame. Gets the key state of *this* computer: the held bits go
// straight into controlBits, the presses are latched until a tick or uplink packet takes them.
//

void GetLocalKeyState(void)
{
		/* SEE IF JUST 1 PLAYER ON THIS COMPUTER */

	if (gActiveSplitScreenMode == SPLITSCREEN_MODE_NONE)
	{
		// Single local player: always read from gamepad slot 0 (where the local gamepad lives),
		// but store in the correct player slot (gMyNetworkPlayerNum for network, 0 for solo)
		GetLocalKeyStateForPlayer(gMyNetworkPlayerNum, 0);
	}

		/* GET KEY STATES FOR BOTH PLAYERS */

	else
	{
		for (int i = 0; i < gNumRealPlayers; i++)
		{
			// Split-screen: each local player maps directly to their gamepad slot
			GetLocalKeyStateForPlayer(i, i);
		}
	}
}



/*********************** GET LOCAL KEY STATE FOR PLAYER ****************************/
//
// Creates a bitfield of information for the player's key state.
// This bitfield is use throughout the game and over the network for all player controls.
//
// INPUT:  	playerNum 		= player slot to store control bits (can be network player num)
//			gamepadSlot		= which local gamepad slot to read from (0 for single player)
//


static void GetLocalKeyStateForPlayer(short playerNum, short gamepadSlot)
{
uint32_t	mask,level;
short	i;

	level = 0;
	mask = 0x1;


			/* BUILD CURRENT BITFIELD */

	for (i = 0; i < NUM_CONTROL_BITS; i++)
	{
		if (GetNeedState(i, gamepadSlot))							// see if key is down (read from local gamepad slot)
			level |= mask;											// set bit in bitfield (store in network player slot)
		mask <<= 1;													// shift bit to next position
	}

	gPlayerInfo[playerNum].controlBits = level;


			/* LATCH THE "NEW" BITS UNTIL A TICK OR UPLINK PACKET TAKES THEM */

	InputEdgeLatch_Sample(&gLocalInputEdges[playerNum], level);
	gLocalInputSlots |= 1u << playerNum;


			/* COPY ANALOG STEERING */

	gLocalAnalogSteering[playerNum] = GetAnalogSteering(gamepadSlot);
	gPlayerInfo[playerNum].analogSteering = gLocalAnalogSteering[playerNum];
}


/******************* APPLY LOCAL INPUT EDGES FOR TICK *********************/
//
// Single player and LAN host: call right before each simulation tick. Every local player
// gets the presses latched since the previous tick, so a press fires on exactly one tick
// even when a frame runs several ticks or none.
//

void ApplyLocalInputEdgesForTick(void)
{
	for (int i = 0; i < MAX_PLAYERS; i++)
	{
		if (gLocalInputSlots & (1u << i))
		{
			gLocalTickEdges[i] = InputEdgeLatch_Take(&gLocalInputEdges[i]);
			gPlayerInfo[i].controlBits_New = gLocalTickEdges[i];
		}
	}
}


/******************* GET LOCAL TICK PRESS *********************/
//
// Whether a local player pressed `control` for this tick. Unlike GetControlStateNew this
// isn't cleared when the AI takes over the car (self-running demo, smoke autopilot), so
// view controls such as the camera mode keep working there as they did before.
//

Boolean GetLocalTickPress(short player, uint32_t control)
{
	return (gLocalTickEdges[player] & (1u << control)) != 0;
}


/******************* TAKE LOCAL UPLINK INPUT *********************/
//
// LAN client: the controls for the next input packet to the host, as last read (host
// packets overwrite gPlayerInfo meanwhile). *controlBitsNew is every press since the
// previous packet, which the host applies as that tick's presses: each tap reaches it
// exactly once, even one released and pressed again between packets. A press is also
// sent as held, even if the key is already up again.
//

void TakeLocalUplinkInput(short playerNum, uint32_t *controlBits, uint32_t *controlBitsNew, OGLVector2D *analogSteering)
{
	if (gLocalUplinkNeutral)										// pause menu: the car gets no controls, and no press is taken
	{
		*controlBits = 0;
		*controlBitsNew = 0;
		*analogSteering = (OGLVector2D) {0, 0};
		return;
	}

	*controlBitsNew = InputEdgeLatch_TakeUplink(&gLocalInputEdges[playerNum], controlBits);
	*analogSteering = gLocalAnalogSteering[playerNum];
}


/******************* SET LOCAL UPLINK NEUTRAL *********************/
//
// LAN client: while the pause menu is open its uplink packets (which still carry the pause
// request) send neutral controls, so nothing done in the menu drives the car.
//

void SetLocalUplinkNeutral(Boolean neutral)
{
	gLocalUplinkNeutral = neutral;
}


/******************* DISCARD LOCAL INPUT PRESSES *********************/
//
// Forget every press not yet handed to a tick or uplink packet, and what the last tick was
// handed, so nothing pressed in the pause menu (or on a race's last tick) reaches the race
// (or the screens after it, whose cameras still read GetLocalTickPress). Held controls stay
// held; sample them first (GetLocalKeyState) so keys down now aren't new presses later.
//

void DiscardLocalInputPresses(void)
{
	for (int i = 0; i < MAX_PLAYERS; i++)
	{
		InputEdgeLatch_Take(&gLocalInputEdges[i]);
		gLocalTickEdges[i] = 0;
	}
}


/********************** GET CONTROL STATE ***********************/
//
// INPUT: control = one of kControlBit_XXXX
//

Boolean GetControlState(short player, uint32_t control)
{
	if (gPlayerInfo[player].controlBits & (1L << control))
		return(true);
	else
		return(false);
}


/********************** GET CONTROL STATE NEW ***********************/
//
// INPUT: control = one of kControlBit_XXXX
//

Boolean GetControlStateNew(short player, uint32_t control)
{
	if (gPlayerInfo[player].controlBits_New & (1L << control))
		return(true);
	else
		return(false);
}


#pragma mark -

/************************ PUSH KEYS ******************************/

void PushKeys(void)
{
#if 0
int	i;

	for (i = 0; i < 4; i++)
	{
		gKeyMapP[i] = gKeyMap[i];
		gNewKeysP[i] = gNewKeys[i];
		gOldKeysP[i] = gOldKeys[i];
	}
#endif
}

/************************ POP KEYS ******************************/

void PopKeys(void)
{
#if 0
int	i;

	for (i = 0; i < 4; i++)
	{
		gKeyMap[i] = gKeyMapP[i];
		gNewKeys[i] = gNewKeysP[i];
		gOldKeys[i] = gOldKeysP[i];
	}
#endif
}

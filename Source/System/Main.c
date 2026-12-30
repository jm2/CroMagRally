/****************************/
/*    NEW GAME - MAIN 		*/
/* (c)2000 Pangea Software  */
/* By Brian Greenstone      */
/****************************/


/****************************/
/*    EXTERNALS             */
/****************************/

#include "game.h"
#include "cpu_fill.h"
#include "miscscreens.h"
#include "network.h"
#include "race_metrics.h"
#include "interpolation.h"
#include <limits.h>
#include <SDL3/SDL.h>
#if defined(__ANDROID__)
#include <jni.h>
#include <SDL3/SDL_system.h>
#endif
#include <stddef.h>
#ifndef _WIN32
#include <unistd.h>
#endif
#include <stdio.h>

int			gTargetFPS = 0;  // LAN games' lowest display rate (negotiated at setup); informational since races tick at SIM_TICK_HZ


/****************************/
/*    PROTOTYPES            */
/****************************/

static void InitArea(void);
static void CleanupLevel(void);
static void PlayArea(void);
static Boolean PlayGame(void);

static Boolean PlayGame_MultiplayerRace(void);
static Boolean PlayGame_Practice(void);
static Boolean PlayGame_Tournament(void);
static Boolean PlayGame_Tag(void);
static Boolean PlayGame_Survival(void);
static Boolean PlayGame_CaptureTheFlag(void);
void UpdateGameModeSpecifics(void);

static void TallyTokens(void);


/****************************/
/*    CONSTANTS             */
/****************************/

#define	MAX_RETRIES		3

/****************************/
/*    VARIABLES             */
/****************************/

Byte				gDebugMode = 0;				// 0 == none, 1 = fps, 2 = all
Boolean				gIsInGame = false;

int					gClientCatchUpMax = SIM_MAX_TICKS_PER_FRAME;	// client: most host packets (race ticks) applied per render frame

uint32_t				gAutoFadeStatusBits;

OGLSetupOutputType	*gGameView = nil;

PrefsType			gGamePrefs;



OGLVector3D			gWorldSunDirection = { 1, -.2, 1};		// also serves as lense flare vector


OGLColorRGBA		gFillColor1 = { 1.0, 1.0, 1.0, 1.0 };
OGLColorRGBA		gFillColor2 = { .5, .5, .5, 1.0 };

uint32_t				gSimulationFrame = 0;

Boolean				gNoCarControls = false;						// set if player has no control (for starting light et al)
Boolean				gGameOver = false;
Boolean				gTrackCompleted = false;
float				gTrackCompletedCoolDownTimer = 0;

int					gGameMode;
int					gTheAge;
int					gTrackNum;
int					gDifficulty = DIFFICULTY_MEDIUM;
int					gTagDuration = 3;
Boolean				gCPUFillThisRace = false;				// CPU cars race in this game's empty slots (see PlayGame)
Byte				gPlayerLimitThisGame = PLAYER_LIMIT_ORIGINAL;	// most cars in this game (see PlayGame)


			/* BATTLE MODE VARS */

short				gWhoIsIt, gWhoWasIt;
float				gReTagTimer;							// timer to keep players from spaztic tagging each other

short				gCapturedFlagCount[2];					// # flags captured for both teams
short				gNumPlayersEliminated;

short				gTotalTokens;
short				gNumRetriesRemaining;


Boolean				gIsSelfRunningDemo = false;
float				gSelfRunningDemoTimer;


//======================================================================================
//======================================================================================
//======================================================================================


/****************** TOOLBOX INIT  *****************/

void ToolBoxInit(void)
{
OSErr		iErr;

#if _DEBUG && !defined(__TVOS__) && !defined(__IOS__)
	gDebugMode = 1;
#endif


		/* FIRST VERIFY SYSTEM BEFORE GOING TOO FAR */

	InitPrefsFolder(false);


			/* BOOT OGL */

	OGL_Boot();


			/* MAKE FSSPEC FOR DATA FOLDER */

	SetDefaultDirectory();							// be sure to get the default directory

	FSSpec bogus;
	iErr = FSMakeFSSpec(gDataSpec.vRefNum, gDataSpec.parID, ":Skeletons", &bogus);
	if (iErr)
	{
		DoAlert("Cannot find Data folder.");
		CleanQuit();
	}

			/********************/
			/* INIT PREFERENCES */
			/********************/

	InitDefaultPrefs();
	LoadPrefs();										// attempt to read from prefs file
	SetFullscreenMode(true);

	LoadLocalizedStrings(gGamePrefs.language);

	LoadScoreboardFile();

	SetDefaultPhysics();								// set all physics to defaults
	
	if (gCommandLine.hasSmokeSeed)
		InitLocalRNGWithSeed(gCommandLine.smokeSeed);		// smoke: deterministic visual RNG
	else
		InitLocalRNG();										// seed local visual RNG
}


/********** INIT DEFAULT PREFS ******************/

void InitDefaultPrefs(void)
{
	SDL_memset(&gGamePrefs, 0, sizeof(gGamePrefs));

	SetDefaultPlayerSaveData();

	gGamePrefs.language				= GetBestLanguageIDFromSystemLocale();
	gGamePrefs.difficulty			= DIFFICULTY_MEDIUM;
	gGamePrefs.splitScreenMode2P	= SPLITSCREEN_MODE_2P_TALL;
	gGamePrefs.splitScreenMode3P	= SPLITSCREEN_MODE_3P_TALL;
	gGamePrefs.tagDuration			= 3;
	gGamePrefs.displayNumMinus1		= 0;			// main monitor by default
	gGamePrefs.fullscreen			= true;
	gGamePrefs.musicVolumePercent	= 60;			// careful to set these two volumes to one of the
	gGamePrefs.sfxVolumePercent		= 60;			// the predefined values allowed in the settings menu
	gGamePrefs.cpuFill				= false;		// multiplayer races are humans only unless asked
	gGamePrefs.playerLimit			= PLAYER_LIMIT_ORIGINAL;	// the original game's 6 cars unless asked
	gGamePrefs.touchOverlayMode		= kTouchOverlayMode_Auto;
	gGamePrefs.touchRacingLayout	= kTouchRacingLayout_WheelStick;
	gGamePrefs.touchAutoGas			= false;
	gGamePrefs.touchOpacity			= kTouchOpacity_High;
	gGamePrefs.touchScale			= TouchControls_GetDefaultScale();

	SDL_memcpy(&gGamePrefs.bindings, kDefaultInputBindings, sizeof(kDefaultInputBindings));
}





#pragma mark -

/******************** PLAY GAME ************************/
//
// Return true if user bailed before game started
//
// NOTE:  	at this point the network connections have already been established between Host and Clients for
//			network games.
//

static Boolean PlayGame(void)
{
	UnlockPlayerGamepadMapping();

	if (gNetGameInProgress)
		SetDefaultPhysics();								// set all physics to defaults for net game

	if (!gNetGameInProgress || gIsNetworkHost)
		gDifficulty = gGamePrefs.difficulty;				// set transient difficulty for this game

			/* DECIDE CPU SLOT FILL */
			//
			// Once per game, before InitPlayerInfo_Game counts the cars; CleanupLevel clears it.
			// Local games take the pref. Network games take the host's choice from its game
			// config: every peer must seat the same cars, so a client never applies its own pref.
			//

	gCPUFillThisRace = DecideCPUFillThisRace(gGameMode, gNetGameInProgress, gNetGameCPUFill, gGamePrefs.cpuFill);

			/* DECIDE PLAYER LIMIT */
			//
			// Once per game (a tournament's races share it), before InitPlayerInfo_Game counts
			// the cars. Local games take the pref. Network games take the host's limit (its pref
			// when it started hosting), which a client gets from the game config and never
			// from its own pref. The self-running demo is the original game's.
			//

	if (gIsSelfRunningDemo)
		gPlayerLimitThisGame = PLAYER_LIMIT_ORIGINAL;
	else
		gPlayerLimitThisGame = DecidePlayerLimitThisGame(gNetGameInProgress, gNetGamePlayerLimit, gGamePrefs.playerLimit);

	if (!gIsSelfRunningDemo && gNumLocalPlayers > 1)
	{
		if (DoLocalGatherScreen())
			return true;
		LockPlayerGamepadMapping();
	}

	bool bailed = false;

	switch(gGameMode)
	{
		case	GAME_MODE_PRACTICE:
				bailed = PlayGame_Practice();
				break;

		case	GAME_MODE_TOURNAMENT:
				bailed = PlayGame_Tournament();
				break;

		case	GAME_MODE_MULTIPLAYERRACE:
				bailed = PlayGame_MultiplayerRace();
				break;

		case	GAME_MODE_TAG1:
		case	GAME_MODE_TAG2:
				bailed = PlayGame_Tag();
				break;

		case	GAME_MODE_SURVIVAL:
				bailed = PlayGame_Survival();
				break;

		case	GAME_MODE_CAPTUREFLAG:
				bailed = PlayGame_CaptureTheFlag();
				break;

		default:
				DoFatalAlert("PlayGame: unknown game mode");
	}


	UnlockPlayerGamepadMapping();


	if (bailed)
		return true;


	ShowPostGameNetErrorScreen();


		/* UPDATE ANY SAVED PLAYER FILE THAT'S ACTIVE */

	if (!gIsSelfRunningDemo)
		SavePlayerFile();

	return(false);
}


/******************** PLAY GAME: PRACTICE ************************/
//
// return true if user aborted before game started
//

static Boolean PlayGame_Practice(void)
{
	gMyNetworkPlayerNum = 0;								// no networking in practice mode



			/***********************/
			/* GAME INITIALIZATION */
			/***********************/

			/* SELECT THE PRACTICE TRACK */

select_track:

	if (gIsSelfRunningDemo)									// auto-pick if SRD
	{
		switch (GetNumAgesCompleted())
		{
			case	0:
					gTrackNum = RandomRange(0,2);			// randomly pick tracks 0..2
					break;

			case	1:
					gTrackNum = RandomRange(0,5);			// randomly pick tracks 0..5
					break;

			default:
					gTrackNum = RandomRange(0,7);			// randomly pick tracks 0..7 (no atlantis!)
					break;
		}
	}
	else
	{
		if (SelectSingleTrack())
			return(true);
	}


			/* SET PLAYER INFO */

	InitPlayerInfo_Game();									// init player info for entire game


			/* LET PLAYER(S) SELECT CHARACTERS & VECHICLES */
			//
			// Must do this after InitPlayer above!
			//

select_sex:
	if (gIsSelfRunningDemo)									// auto-pick if SRD
	{
		gPlayerInfo[0].sex = MyRandomLong() & 1;

		switch (GetNumAgesCompleted())
		{
			case	0:
					gPlayerInfo[0].vehicleType = RandomRange(0, 5);
					break;

			case	1:
					gPlayerInfo[0].vehicleType = RandomRange(0, 7);
					break;

			default:
					gPlayerInfo[0].vehicleType = RandomRange(0, 9);
					break;
		}
		gAutoPilot = true;									// set auto-pilot so computer will play for us in SRD mode
		gSelfRunningDemoTimer = 50.0f;						// set duration of SRD
	}
	else
	{
		if (DoCharacterSelectScreen(0, true))					// determine sex
			goto select_track;
		if (DoVehicleSelectScreen(0, true))						// get vehicle for only player, player 0
			goto select_sex;
	}



        /* LOAD ALL OF THE ART & STUFF */

	if (!gNetGameInProgress)									// dont show intro if Net since we're already showing it
		ShowLoadingPicture();									// show track intro screen

	InitArea();


		/***********/
        /* PLAY IT */
        /***********/

	PlayArea();

		/* CLEANUP LEVEL */

	FadeOutArea();
	CleanupLevel();

	gAutoPilot = false;										// make sure we turn this off!!
	gIsSelfRunningDemo = false;								// and disble SRD

	return(false);
}


/******************** PLAY GAME: TOURNAMENT ************************/
//
// Game loop for 1-player tournament mode.
//
//
// return true if user aborted before game started
//

static Boolean PlayGame_Tournament(void)
{
Boolean	canAbort = true;									// player can abort only at beginning
short	placeToWin,startStage;

	if (gDifficulty <= DIFFICULTY_EASY)						// in easy mode, 3rd place will do
		placeToWin = 2;
	else
		placeToWin = 0;


			/* SET PLAYER INFO */

	gMyNetworkPlayerNum = 0;								// this tournament mode is 1-player only
	InitPlayerInfo_Game();									// init player info for entire game


	if (DoCharacterSelectScreen(0, true))					// determine sex
		return(true);

			/*************************************************************************/
			/* GO THRU EACH AGE, STARTING WITH THE ONE THE USER SELECTED IN THE MENU */
			/*************************************************************************/

	for (;gTheAge <= IRON_AGE; gTheAge++)
	{
		gNumRetriesRemaining = MAX_RETRIES;								// # retries for this age

					/* SHOW THE AGE PICTURE */

		ShowAgePicture(gTheAge);

		if (GetNumAgesCompleted() >= NUM_AGES					// if won game, then start stage @ 0
			|| gDifficulty >= DIFFICULTY_HARD					// always start @ stage 0 in hard modes
			|| gTheAge < GetNumAgesCompleted())					// picked an age we've already completed, start @ stage 0
		{
			startStage = 0;
		}
		else													// if it's the age we're working on completing, start where we last were
		{
			startStage = GetNumStagesCompletedInAge();
		}

				/* LET PLAYER SELECT CHARACTER AT START OF EACH AGE */

		if (GetTrackNumFromAgeStage(gTheAge, startStage) == TRACK_NUM_ATLANTIS)
		{
			// No-op -- It's pointless to let the player pick a car if we're starting on
			// Atlantis because it's the last level and it forces using the submarine.
		}
		else if (DoVehicleSelectScreen(0, canAbort))			// select vehicle for player #0
		{
			return true;										// user bailed from vehicle select
		}

					/*******************************/
					/* PLAY EACH LEVEL OF THIS AGE */
					/*******************************/

		for (int tournamentStage = startStage; tournamentStage < TRACKS_PER_AGE; tournamentStage++)
		{
			gTrackNum = GetTrackNumFromAgeStage(gTheAge, tournamentStage);	// get global track # to play

			ShowLoadingPicture();									// show track intro screen

			InitArea();
			PlayArea();

			// Added variables to keep track of separate objectives
			bool hasGoodPosition = (gPlayerInfo[0].place <= placeToWin);
			bool hasAllTokens = (gTotalTokens >= MAX_TOKENS);
			bool objectiveCompleted = hasGoodPosition && hasAllTokens && gPlayerInfo[0].raceComplete;

			if (hasGoodPosition && gPlayerInfo[0].raceComplete)
			{
				TallyTokens(); // Only tally if finished and in high enough race position!
			}

					/* SEE IF DIDNT COME IN 1ST PLACE OR DIDNT GET ALL THE TOKENS */

			if (!objectiveCompleted)
			{
				if (gNumRetriesRemaining > 0)										// see if there are any retries remaining
				{
					const char* s = Localize(STR_1_TRY_REMAINING + gNumRetriesRemaining - 1);

					if (DoFailedMenu(s))												// returns true if want to retry
					{
						tournamentStage--;											// back up, so "next" will put us back here again
						gNumRetriesRemaining--;
					}
					else															// otherwise, user wants to retire
						gGameOver = true;
				}
				else
					gGameOver = true;												// no retries, so bail
			}

				/* IF JUST COMPLETED SOMETHING NEW THEN INC THE STAGE COUNTER */

			if (objectiveCompleted
				&& !gGameOver														// dont do anything if we failed or bailed
				&& gTrackNum+1 > GetNumTracksCompletedTotal())						// only if it's better than current progress
			{
				// We shouldn't save the player's progression during a net game.
				// This shouldn't happen because tournament mode isn't available as a net game.
				GAME_ASSERT(!gNetGameInProgress);

				SDL_memcpy(gGamePrefs.tournamentProgression.tournamentLapTimes[gTrackNum],
					   gPlayerInfo->lapTimes,
					   sizeof(gPlayerInfo->lapTimes));

				SetPlayerProgression(gTrackNum+1);

				SavePlayerFile();
			}

				/* CLEANUP TRACK */

			FadeOutArea();
			CleanupLevel();

			if (gGameOver)													// see if its over
				return(false);
		}

			/* NEXT AGE */

		DoAgeConqueredScreen();


		canAbort = false;
	}																		// next age


			/* WE WON!! */

	DoTournamentWinScreen();


	return(false);
}

/******************** PLAY GAME: MULTIPLAYER RACE ************************/
//
// Multiplayer racing can be a 2-player splitscreen or network.
//
// gTrackNum has already been set by the Host
//
// return true if user aborted before game started
//

static Boolean PlayGame_MultiplayerRace(void)
{
			/* SET PLAYER INFO */

	InitPlayerInfo_Game();											// init player info for entire game


			/***********************/
			/* GAME INITIALIZATION */
			/***********************/

			/* LET PLAYER(S) SELECT CHARACTERS */
			//
			// Must do this after InitPlayerInfo_Game above!
			//

	if (DoMultiPlayerVehicleSelections())
		return true;


			/* LOAD TRACK */

	ShowLoadingPicture();									// show track intro screen
	InitArea();

			/* PLAY TRACK */

	PlayArea();


			/* CLEANUP LEVEL */

	FadeOutArea();
	CleanupLevel();

	return false;
}


/******************** PLAY GAME: TAG ************************/
//
// Multiplayer tag can be a 2-player splitscreen or network.
//
// return true if user aborted before game started
//

static Boolean PlayGame_Tag(void)
{

			/* SET PLAYER INFO */

	InitPlayerInfo_Game();											// init player info for entire game


			/***********************/
			/* GAME INITIALIZATION */
			/***********************/

			/* LET PLAYER(S) SELECT CHARACTERS */
			//
			// Must do this after InitPlayerInfo_Game above!
			//

	if (DoMultiPlayerVehicleSelections())
		return true;


			/* INIT TRACK */

	ShowLoadingPicture();
	InitArea();


		/* PICK RANDOM PLAYER TO BE "IT" */

	ChooseTaggedPlayer();											// MUST do this AFTER InitArea() since that's where the random seed gets reset
	gWhoWasIt = gWhoIsIt;

		/***********/
        /* PLAY IT */
        /***********/

	PlayArea();


		/* CLEANUP LEVEL */

	FadeOutArea();
	CleanupLevel();

	return false;
}


/******************** PLAY GAME: SURVIVAL ************************/
//
// return true if user aborted before game started
//

static Boolean PlayGame_Survival(void)
{

			/* SET PLAYER INFO */

	InitPlayerInfo_Game();											// init player info for entire game


			/***********************/
			/* GAME INITIALIZATION */
			/***********************/

			/* LET PLAYER(S) SELECT CHARACTERS */
			//
			// Must do this after InitPlayerInfo_Game above!
			//

	if (DoMultiPlayerVehicleSelections())
		return true;


			/* INIT TRACK */

	ShowLoadingPicture();									// show intro screen
	InitArea();


		/***********/
        /* PLAY IT */
        /***********/

	PlayArea();


		/* CLEANUP LEVEL */

	FadeOutArea();
	CleanupLevel();

	return false;
}


/******************** PLAY GAME: CAPTURE THE FLAG ************************/
//
// return true if user aborted before game started
//

static Boolean PlayGame_CaptureTheFlag(void)
{

			/* SET PLAYER INFO */

	InitPlayerInfo_Game();											// init player info for entire game

	gCapturedFlagCount[0] = 0;									// no flags captured yet
	gCapturedFlagCount[1] = 0;

			/***********************/
			/* GAME INITIALIZATION */
			/***********************/

			/* LET PLAYER(S) SELECT CHARACTERS */
			//
			// Must do this after InitPlayerInfo_Game above!
			//

	if (DoMultiPlayerVehicleSelections())
		return true;


			/* INIT TRACK */

	ShowLoadingPicture();									// show intro screen
	InitArea();


		/***********/
        /* PLAY IT */
        /***********/

	PlayArea();


		/* CLEANUP LEVEL */

	FadeOutArea();
	CleanupLevel();

	return false;
}

#pragma mark -


/********************** TALLY TOKENS **************************/
//
// Called @ end of tournament game to do token tally effect
//

static void TallyTokens(void)
{
Byte	stage = 0;
float	stageTimer;
char	s[32];
Boolean	done = false;
ObjNode* bigArrowhead = NULL;

	if (gFinalPlaceObj)
	{
		DeleteObject(gFinalPlaceObj);
		gFinalPlaceObj = nil;
	}

	stageTimer = 0;

	int tokensTallied = 0;

	ObjNode* counterText = NULL;

	while(!done)
	{
			/************************/
			/* SEE IF DO NEXT STAGE */
			/************************/

		stageTimer -= gFramesPerSecondFrac;
		if (stageTimer <= 0.0f)
		{

			switch(stage++)
			{
					/* SHOW BIG ARROWHEAD ICON */

				case	0:
				{
						stageTimer = 1.0;										// reset stage timer

						PlayEffect_Parms(EFFECT_GETPOW, 2 * FULL_CHANNEL_VOLUME, 2 * FULL_CHANNEL_VOLUME, NORMAL_CHANNEL_RATE * (0.7));

						NewObjectDefinitionType def =
						{
							.group		= SPRITE_GROUP_INFOBAR,
							.type		= INFOBAR_SObjType_Token_Arrowhead,
							.coord		= {-64, 0, 0},
							.slot 		= SPRITE_SLOT,
							.scale		= 1.5,
							.flags		= STATUS_BIT_KEEPBACKFACES,
						};
						bigArrowhead = MakeSpriteObject(&def);
						MakeTwitch(bigArrowhead, kTwitchPreset_MenuSelect);
						break;
				}


					/* START COUNTER */

				case	1:
				{
						stageTimer = 1.0;										// reset stage timer

								/* MAKE X */

						PlayEffect_Parms(EFFECT_GETPOW, 2 * FULL_CHANNEL_VOLUME, 2 * FULL_CHANNEL_VOLUME, NORMAL_CHANNEL_RATE * (0.8));

						NewObjectDefinitionType def =
						{
							.group		= SPRITE_GROUP_INFOBAR,
							.type		= INFOBAR_SObjType_WeaponX,
							.coord		= {0, 0, 0},
							.slot		= SPRITE_SLOT,
							.scale		= 1.5,
						};
						ObjNode* bigX = MakeSpriteObject(&def);
						MakeTwitch(bigX, kTwitchPreset_MenuSelect);
						break;
				}

					/* TALLY */

				case	2:
				{
						stageTimer = 1.0f;

								/* MAKE NUMBER */

						PlayEffect_Parms(EFFECT_GETPOW, 2 * FULL_CHANNEL_VOLUME, 2 * FULL_CHANNEL_VOLUME, NORMAL_CHANNEL_RATE * (0.9));

						NewObjectDefinitionType def =
						{
							.coord 		= {64, 0, 0},
							.scale		= 1.5,
							.slot 		= SPRITE_SLOT,
						};

						counterText = TextMesh_New("0", kTextMeshAlignCenter, &def);
						MakeTwitch(counterText, kTwitchPreset_MenuSelect);
						break;
				}

				case	3:
				{
						stageTimer = .15f;

								/* MAKE NUMBER */

						PlayEffect_Parms(EFFECT_GETPOW, 2 * FULL_CHANNEL_VOLUME, 2 * FULL_CHANNEL_VOLUME, NORMAL_CHANNEL_RATE * (1.0f + 0.15f * tokensTallied));

						tokensTallied++;

						SDL_snprintf(s, sizeof(s), "%d", tokensTallied);

						TextMesh_Update(s, kTextMeshAlignCenter, counterText);

						MakeTwitch(counterText, kTwitchPreset_ItemGain);

						if (tokensTallied < gTotalTokens)		// replay this stage
						{
							stage = 3;
						}
						else
						{
							stageTimer = 0;
						}

						break;
				}

					/* SHOW COUNTER */

				case	4:
				{
						stageTimer = 4.0;										// reset stage timer

						if (gTotalTokens == MAX_TOKENS)
						{
							PlayAnnouncerSound(EFFECT_COMPLETED, true, .3);
							MakeTwitch(bigArrowhead, kTwitchPreset_GiantArrowheadSpin);
						}
						else
							PlayAnnouncerSound(EFFECT_INCOMPLETE, true, .3);

						break;
				}

				case	5:
						done = true;
						break;

			}
		}


			/* MOVE STUFF */

		MoveEverything();

			/* DRAW STUFF */

		CalcFramesPerSecond();
		ReadKeyboard();
		DoPlayerTerrainUpdate();							// need to call this to keep supertiles active
		OGL_DrawScene(DrawTerrain);


	}


}


#pragma mark -


/**************** CHECK FOR IN-GAME CHEAT INPUTS ************************/
// Call this after ReadKeyboard

static void CheckCheats(void)
{
	if (GetNewKeyState(SDL_SCANCODE_SCROLLLOCK))		// hide/show infobar
	{
		gHideInfobar = !gHideInfobar;
	}

			/* CHEATS BELOW AFFECT GAMEPLAY */

	if (gNetGameInProgress)							// no cheating in net games
	{
		return;
	}

	if (IsCheatKeyComboDown())						// win race cheat
	{
		if (!gPlayerInfo[0].raceComplete)
		{
			gPlayerInfo[0].cheated = true;
			PlayerCompletedRace(0);
			gPlayerInfo[0].place = 0;
			gPlayerInfo[0].raceComplete = true;
			gPlayerInfo[0].numTokens = gTotalTokens = MAX_TOKENS;
		}
	}

	if (GetKeyState(SDL_SCANCODE_L) &&
		GetKeyState(SDL_SCANCODE_A) &&
		GetNewKeyState(SDL_SCANCODE_P))
	{
		gPlayerInfo[0].cheated = true;
		NextLap(0);
	}
}


#pragma mark -



/**************** SMOKE TEST (--smoke-test-frames) ************************/
//
// Returns true when the run should leave the game loop after this frame.
//
// A smoke run counts simulation ticks (with --smoke-fixed-fps, one per rendered frame); a
// frame never steps past the count. A net race counts the ticks every peer steps in lockstep
// with the host. A client stops after its ticks. The host keeps racing until every client
// has left (the last departure ends its game), so no client sees the host quit before its
// own ticks.
//

#define	SMOKE_NET_HOST_LINGER_MS	30000

static Boolean	gSmokeTicksPending;
static uint64_t	gSmokeHostLingerDeadline;

// --smoke-metrics: log the practice race's METRICS lines (race_metrics.h).
static void ReportSmokeRaceMetrics(const char *why)
{
	if (gRaceMetricsEnabled)
		ReportRaceMetrics(why, gTrackNum + 1, gPlayerInfo, gNumTotalPlayers, gNumCheckpoints);
}

// How many more ticks this frame may step before the smoke run's count (no limit otherwise).
static int SmokeTicksLeft(void)
{
	if (!gSmokeTicksPending)
		return INT_MAX;
	if (gSimulationFrame >= (uint32_t) gCommandLine.smokeTestFrames)
		return 0;
	return (int) ((uint32_t) gCommandLine.smokeTestFrames - gSimulationFrame);
}

static Boolean UpdateSmokeTestFrame(void)
{
	if (gSmokeTicksPending)
	{
		if (gSimulationFrame < (uint32_t) gCommandLine.smokeTestFrames)
			return false;

		gSmokeTicksPending = false;

		if (!gNetGameInProgress)
		{
			if (gGameMode == GAME_MODE_MULTIPLAYERRACE)
				SDL_Log("SMOKE: local race track %d with %d players and %d cars rendered %d frames",
						gTrackNum + 1, gNumRealPlayers, gNumTotalPlayers, gCommandLine.smokeTestFrames);
			else
				SDL_Log("SMOKE: practice track %d rendered %d frames", gTrackNum + 1, gCommandLine.smokeTestFrames);
			ReportSmokeRaceMetrics("frame-cap");
			gSmokeTestPassed = true;
			return true;
		}

		SDL_Log("SMOKE: net race track %d player %d/%d simulated %d frames with %d cars, %u CPU POW uses",
				gTrackNum + 1, gMyNetworkPlayerNum + 1, gNumRealPlayers, gCommandLine.smokeTestFrames, gNumTotalPlayers,
				(unsigned) Net_GetCPUPOWUses());
		if (gIsNetworkClient)
		{
			gSmokeTestPassed = true;
			return true;
		}
		gSmokeHostLingerDeadline = SDL_GetTicks() + SMOKE_NET_HOST_LINGER_MS;
	}
	else if (gSmokeHostLingerDeadline && Net_GetNumHumansInGame() <= 1)	// a filled race goes on without its clients
	{
		SDL_Log("SMOKE: net race host saw all clients leave");
		gSmokeTestPassed = true;
		return true;
	}
	else if (gSmokeHostLingerDeadline && SDL_GetTicks() >= gSmokeHostLingerDeadline)
	{
		SDL_Log("SMOKE: net race host gave up waiting for its clients to leave");
		return true;
	}

	return false;
}


/**************** RESUME RACE CLOCK AFTER PAUSE ************************/
//
// A local race doesn't run while the pause menu is up: don't owe the time it was open.
// A net race kept ticking off the race clock in the pause menu (UpdatePausedMenuCallback),
// so its clock just carries on. Either way, our own pause request is over.
//

static void ResumeRaceClockAfterPause(void)
{
	if (!gNetGameInProgress)
		RaceClock_Reset();

	gPlayerInfo[gMyNetworkPlayerNum].net.pauseState = 0;
}


/**************** PLAY AREA ************************/

static void PlayArea(void)
{
	Boolean schedulePause = false;
	ConsumePendingBackgroundPause(); // Drop any stale background flag from loading/menus

	gSmokeTicksPending = gCommandLine.smokeTestFrames > 0;
	gSmokeHostLingerDeadline = 0;


	/* IF DOING NET GAME THEN WAIT FOR SYNC */
	//
	// Need to wait for other players to finish loading art and when
	// everyone is ready, then we can start all at once.
	//

	if (gNetGameInProgress)
	{
		if (gIsNetworkHost)
			HostWaitForPlayersToPrepareLevel();
		else if (gIsNetworkClient)
			ClientTellHostLevelIsPrepared();

		if (gNetSequenceState != kNetSequence_GameLoop)
		{
			// something went wrong
			puts("Net sequence failed to enter game loop!");
			EndNetworkGame();
			return;
		}

		// CMR9: races tick at SIM_TICK_HZ on every peer and each renders at its own rate,
		// so the ProMotion display link is no longer pinned to the lobby's gTargetFPS.
	}


			/* PREP STUFF */

	ReadKeyboard();
	CalcFramesPerSecond();
	CalcFramesPerSecond();
	gNoCarControls = true;									// no control when starting light is going
	gDisableHiccupTimer = true;
	gIsInGame = true;
	if (gRaceMetricsEnabled)
		ResetRaceMetrics();

		/******************/
		/* MAIN GAME LOOP */
		/******************/

	//==========================================================================
	// GAME LOOP
	//==========================================================================

	//
	// CMR7: replace the old ~500ms 30-frame pre-roll with D_init duplicate input packets.
	// The client banks D_init REAL packets in the host's per-client queue so the very first
	// consumed tick is real (wired seeds 2 frames' worth, WiFi 6, in race ticks); each
	// duplicate increments gClientSendCounter[me]. The host seeds its per-client adaptive
	// depth to match.
	//
	if (gIsNetworkClient)
	{
		int dinit = (Net_GetConnectionHint() == 1) ? SIM_TICKS_FROM_60HZ(6) : SIM_TICKS_FROM_60HZ(2);
		for (int i = 0; i < dinit; i++)
			ClientSend_ControlInfoToHost();
	}
	else if (gIsNetworkHost)
	{
		Host_InitInputControl();				// seed per-client adaptive input-queue depth D_init
	}

	Net_RefreshLastHeard();						// CMR7 Stage 4: refresh liveness clocks so the long lobby/load gap can't trip a false drop

	MakeFadeEvent(true);

		// Races simulate at the fixed SIM_TICK_HZ (simtick.h): each rendered frame runs the
		// ticks the wall clock owes, then draws between the last two. A smoke run with
		// --smoke-fixed-fps instead steps exactly once per rendered frame and draws that tick.

	const Boolean oneTickPerFrame = gCommandLine.smokeFixedFPS && !gNetGameInProgress;

	InterpolationReset();
	RaceClock_Reset();

	while(true)
	{
		Boolean terrainUpdatedThisFrame = false;
		float alpha = 1.0f;										// render interpolation: 1 = draw the latest tick as is

		CalcFramesPerSecond();									// this frame's render rate, for animation done while drawing
		const float renderFPS = gFramesPerSecond;
		SetSimulationTickRate();								// every tick steps the fixed race dt

		Net_Pump();						// Stage 1: drain non-blocking send rings (cheap no-op outside net games)
		NetCheck_ConnectionTimeouts();	// CMR7 Stage 4: per-connection lastHeard badge/drop policy (no-op outside net games)

		//
		// 1. LOCAL INPUT
		//
		// Read once per rendered frame. Held controls apply to every tick the frame runs;
		// presses are latched until exactly one tick (ApplyLocalInputEdgesForTick) or, on a
		// client, one uplink packet takes them, so none fires twice or is lost on a frame
		// that runs several ticks or none.
		//
		ReadKeyboard();
		GetLocalKeyState();
		Boolean bgPause = ConsumePendingBackgroundPause();		// local races only: the app went to the background
		schedulePause = bgPause									// this frame's pause request: it goes out with the host's
			|| GetNewNeedStateAnyP(kNeed_UIPause)				// next tick or the client's input packets, then opens the
			|| IsCmdQPressed();									// pause menu below (in a race, Cmd+Q pauses rather than quits)
		if (bgPause && !gNetGameInProgress)
			RaceClock_Reset();									// don't catch up the suspended time: step once, then pause

		//
		// 2. SIMULATION
		//
		// Single player and the host run the ticks the race clock owes (at most
		// SIM_MAX_TICKS_PER_FRAME; a machine that can't keep up slows the race down). The
		// CMR7 client is free-running (Stage 3): Net_Pump drains host packets into the ring,
		// then it plays as many as its own race clock owes plus a bounded catch-up, stepping
		// the sim once per applied packet (each replays the host's tick dt for a bit-identical
		// trajectory). An empty ring holds the simulation; already-loaded terrain is retained
		// separately before rendering.
		//
		if (!gNetGameInProgress)
		{
			Boolean playerFinished = false;
			int ticks = oneTickPerFrame ? 1 : RaceClock_TicksDue();

			for (int t = 0; t < ticks && !IsGameSimulationComplete() && SmokeTicksLeft() > 0; t++)
			{
				ApplyLocalInputEdgesForTick();
				StepGameSimulation(true);
				terrainUpdatedThisFrame = true;

				if (gRaceMetricsEnabled && !gNoCarControls)			// smoke soak: sample each step once racing starts
					SampleRaceMetrics(gPlayerInfo, gNumTotalPlayers, gNumCheckpoints, gFramesPerSecondFrac);
				if (gCommandLine.smokeUntilFinish && gTrackCompleted)	// smoke soak: stop as soon as player 1 finishes
				{
					playerFinished = true;
					break;
				}
			}

			if (playerFinished)
			{
				SDL_Log("SMOKE: practice track %d player 1 finished after %u frames", gTrackNum + 1, (unsigned) gSimulationFrame);
				ReportSmokeRaceMetrics("player1-finished");
				gSmokeTestPassed = true;
				break;
			}

			alpha = oneTickPerFrame ? 1.0f : RaceClock_Alpha();
		}
		else if (gIsNetworkClient)
		{
			Net_Pump();										// flush send rings + drain host packets into the ring

			int maxSteps = GAME_MIN(gClientCatchUpMax, SmokeTicksLeft());
			terrainUpdatedThisFrame = AdvanceClientSimulationOnClock(true, maxSteps, &alpha) > 0;
		}
		else
		{
			int ticks = RaceClock_TicksDue();

			for (int t = 0; t < ticks && gIsNetworkHost && gNetGameInProgress
				&& !IsGameSimulationComplete() && SmokeTicksLeft() > 0; t++)
			{
				// CMR7 host tick: drain client inputs (non-blocking), resolve THIS tick's
				// per-client input (substitute/coalesce — the host NEVER waits on a radio), then
				// broadcast — all before simulation.
				Net_Pump();
				Host_ConsumeClientInputs();
				if (!gIsNetworkHost || !gNetGameInProgress)		// the pump (a departure, a send failure) ended the session
					break;
				ApplyLocalInputEdgesForTick();
				HostSend_ControlInfoToClients();

				StepGameSimulation(true);
				terrainUpdatedThisFrame = true;
			}

			alpha = RaceClock_Alpha();
		}


		//
		// 3. SEND CLIENT INPUT / HOST PAUSE REQUEST
		//
		if (IsGameSimulationComplete())
			break;

		if (gNetGameInProgress)
		{
			if (gIsNetworkClient)
			{
				// CMR7 (G1): wall-clock-paced uplink, one input packet per race tick, decoupled
				// from host-packet receipt so a downlink stall never silences the uplink.
				SampleAndSendLocalInput(&schedulePause);
				Net_Pump();									// flush the just-enqueued input packets
			}
			else
			{
				// The host's pause request goes out with its next tick (~1 tick latency, as before).
				gPlayerInfo[gMyNetworkPlayerNum].net.pauseState = schedulePause;
			}
		}


		//
		// 4. RENDER
		//
		// DrawTerrain clears each supertile's USED_THIS_FRAME bit after drawing. A
		// frame that ran no tick (a client hold, or a display faster than the tick) has no
		// simulation step to set those bits again, so retain the already-loaded geometry
		// without advancing simulation or item streaming.
		if (!terrainUpdatedThisFrame)
			KeepTerrainAliveForRender();

		// Drawing animates at the rendered frame rate, and draws objects and cameras
		// between the last two ticks; the simulation's own state is back right after.
		gFramesPerSecond = renderFPS;
		gFramesPerSecondFrac = 1.0f / renderFPS;
		InterpolationBeginDraw(alpha);
		OGL_DrawScene(DrawTerrain);
		InterpolationEndDraw();
		SetSimulationTickRate();

		if (gCommandLine.smokeTestFrames && UpdateSmokeTestFrame())
			break;

			// CMR7: the end-of-frame blocking HostReceive_ControlInfoFromClients() is DELETED.
			// Host input intake now happens at top-of-tick via Net_Pump + Host_ConsumeClientInputs,
			// so the host never blocks on any client's radio. CMR9: nor does any peer pace its
			// frames to the slowest display any more; each renders at its own rate.


			/**************/
			/* MISC STUFF */
			/**************/

			/* CHECK CHEATS */

		if (!gNetGameInProgress)
		{
			CheckCheats();
		}

			/* SEE IF PAUSED */

		if (!gIsSelfRunningDemo && schedulePause)
		{
			RemoveNetPauseScreen();					// don't show pause menu on top of net pause message

			DoPaused();
			schedulePause = false;
			ResumeRaceClockAfterPause();
		}


				/* SEE IF TRACK IS COMPLETED */

		if (IsGameSimulationComplete())
			break;

		if (terrainUpdatedThisFrame)
			gDisableHiccupTimer = false;								// reenable after the first terrain update

			/* UPDATE SELF-RUNNING DEMO */

		if (gIsSelfRunningDemo)
		{
			if (IsAnyNewInput())											// stop SRD if any key is pressed
				break;

			gSelfRunningDemoTimer -= 1.0f / renderFPS;
			if (gSelfRunningDemoTimer <= 0.0f)							// or stop of timer runs out
			{
				break;
			}
		}
	}

	gIsInGame = false;
	OGL_SetTargetFrameRate(0);

			// What comes next (TallyTokens, the scoreboards) steps at the rendered frame rate, not
			// the race tick's; and no press read during the race (say a camera-mode press on its
			// last tick, which TallyTokens' UpdateCameras would see every frame) carries over.

	gFramesPerSecond = gRenderFramesPerSecond;
	gFramesPerSecondFrac = 1.0f / gRenderFramesPerSecond;
	DiscardLocalInputPresses();

	const Boolean localRace = gGameMode == GAME_MODE_PRACTICE
		|| (gGameMode == GAME_MODE_MULTIPLAYERRACE && !gNetGameInProgress);
	if (gCommandLine.smokeTestFrames && localRace && !gSmokeTestPassed
		&& gTrackCompleted && !gGameOver)											// smoke run: the race ended before the frame cap
	{
		SDL_Log("SMOKE: %s track %d race completed after %u frames",
				gGameMode == GAME_MODE_PRACTICE ? "practice" : "local", gTrackNum + 1, (unsigned) gSimulationFrame);
		ReportSmokeRaceMetrics("race-complete");
		gSmokeTestPassed = true;
	}

	if (gSmokeHostLingerDeadline && gNetSequenceState == kNetSequence_OfflineEverybodyLeft)	// smoke host: every client left after its frames
	{
		SDL_Log("SMOKE: net race host saw all clients leave");
		gSmokeTestPassed = true;
	}
}


void FadeOutArea(void)
{
			/* FADE OUT */

	gGameView->fadeSound = true;
	gGameView->fadeOutDuration = .3f;
	OGL_FadeOutScene(DrawTerrain, DoPlayerTerrainUpdate);		// need to keep supertiles alive
}

/******************** MOVE EVERYTHING ************************/

void MoveEverything(void)
{

	MoveObjects();
	MoveSplineObjects();
	MoveParticleGroups();
	UpdateCameras(false, false);				// update cameras for ALL players
	CalcPlayerPlaces();							// determinw who is in what place
	UpdateSkidMarks();							// update skid marks
	UpdateLiquidAnimation();					// update liquid animation

			/* DO TRACK SPECIFICS */

	switch(gTrackNum)
	{
		case	TRACK_NUM_ICE:
		case	TRACK_NUM_RAMPS:
				MakeSnow();
				break;

	}
}


/***************** INIT AREA ************************/

static void InitArea(void)
{
OGLSetupInputType	viewDef;
short				numPanes;


	switch(gTrackNum)
	{
		case	TRACK_NUM_DESERT:
				PlaySong(SONG_DESERT, true);
				break;

		case	TRACK_NUM_JUNGLE:
		case	TRACK_NUM_AZTEC:
				PlaySong(SONG_JUNGLE, true);
				break;

		case	TRACK_NUM_ATLANTIS:
		case	TRACK_NUM_TARPITS:
				PlaySong(SONG_ATLANTIS, true);
				break;

		case	TRACK_NUM_CHINA:
		case	TRACK_NUM_SPIRAL:
				PlaySong(SONG_CHINA, true);
				break;

		case	TRACK_NUM_EGYPT:
				PlaySong(SONG_EGYPT, true);
				break;

		case	TRACK_NUM_CRETE:
		case	TRACK_NUM_CELTIC:
		case	TRACK_NUM_COLISEUM:
				PlaySong(SONG_CRETE, true);
				break;

		case	TRACK_NUM_ICE:
		case	TRACK_NUM_RAMPS:
				PlaySong(SONG_ICE, true);
				break;

		case	TRACK_NUM_EUROPE:
		case	TRACK_NUM_STONEHENGE:
				PlaySong(SONG_EUROPE, true);
				break;

		case	TRACK_NUM_SCANDINAVIA:
				PlaySong(SONG_VIKING, true);
				break;

		default:
				PlaySong(SONG_DESERT, true);
	}



			/* INIT SOME PRELIM STUFF */

	if ((!gIsSelfRunningDemo) && (gGameMode != GAME_MODE_PRACTICE)				// dont reset random seed for SRD - we want variety!
		&& (gNetGameInProgress || !gCommandLine.hasSmokeSeed))						// a local smoke run keeps its pinned --smoke-seed
		InitMyRandomSeed();
	InitControlBits();

	gSimulationFrame 		= 0;
	gGameOver 			= false;
	gTrackCompleted 	= false;
	gTotalTokens 		= 0;
	gReTagTimer 		= 0;

	for (int i = 0; i < MAX_PLAYERS; i++)
	{
		gPlayerInfo[i].objNode = nil;
	}


			/*************/
			/* MAKE VIEW */
			/*************/

	if (gNetGameInProgress)
		numPanes = 1;
	else
		numPanes = gNumRealPlayers;


			/* SETUP VIEW DEF */

	OGL_NewViewDef(&viewDef);

	viewDef.camera.hither 			= 50;
	viewDef.camera.yon 				= (SUPERTILE_ACTIVE_RANGE * SUPERTILE_SIZE * TERRAIN_POLYGON_SIZE);
	viewDef.camera.fov 				= GAME_FOV;

	viewDef.view.clearColor.r 		= 0;
	viewDef.view.clearColor.g 		= 0;
	viewDef.view.clearColor.b		= 0;
	viewDef.view.clearBackBuffer	= true;
	viewDef.view.numPanes			= numPanes;
	viewDef.view.pillarboxRatio		= PILLARBOX_RATIO_FULLSCREEN;
	viewDef.view.fontName			= "rockfont";

	viewDef.styles.useFog			= false;
	viewDef.styles.fogStart			= viewDef.camera.yon * .1f;
	viewDef.styles.fogEnd			= viewDef.camera.yon;


			/* SET LIGHTS */

	switch(gTrackNum)
	{
		case	TRACK_NUM_ICE:
				viewDef.lights.numFillLights 	= 1;

				viewDef.lights.ambientColor.r 		= .7;
				viewDef.lights.ambientColor.g 		= .7;
				viewDef.lights.ambientColor.b 		= .7;
				viewDef.lights.fillDirection[0].x 	= 1.0;
				viewDef.lights.fillDirection[0].y 	= -.1;
				viewDef.lights.fillDirection[0].z 	= 1.0;
				viewDef.lights.fillColor[0].r 		= 1.0;
				viewDef.lights.fillColor[0].g 		= 1.0;
				viewDef.lights.fillColor[0].b 		= 1.0;
				break;

		case	TRACK_NUM_ATLANTIS:
				viewDef.lights.numFillLights 		= 1;

				viewDef.lights.ambientColor.r 		= .5;
				viewDef.lights.ambientColor.g 		= .5;
				viewDef.lights.ambientColor.b 		= .7;
				viewDef.lights.fillDirection[0].x 	= 0;
				viewDef.lights.fillDirection[0].y 	= -1.0;
				viewDef.lights.fillDirection[0].z 	= 0;
				viewDef.lights.fillColor[0].r 		= .9;
				viewDef.lights.fillColor[0].g 		= .9;
				viewDef.lights.fillColor[0].b 		= 1.0;
				break;

		default:
				viewDef.lights.numFillLights 		= 1;
				OGLVector3D_Normalize(&gWorldSunDirection,&gWorldSunDirection);

				viewDef.lights.ambientColor.r 		= .6;
				viewDef.lights.ambientColor.g 		= .6;
				viewDef.lights.ambientColor.b 		= .6;
				viewDef.lights.fillDirection[0] 	= gWorldSunDirection;
				viewDef.lights.fillColor[0] 		= gFillColor1;
				viewDef.lights.fillDirection[1].x 	= -gWorldSunDirection.x;
				viewDef.lights.fillDirection[1].y 	= gWorldSunDirection.y;
				viewDef.lights.fillDirection[1].z 	= -gWorldSunDirection.z;
				viewDef.lights.fillColor[1]			= gFillColor2;
	}

			/* SET CLEAR COLOR */
			//
			// Our crappy sky dome is a cylinder with a big hole, so pick a color to kinda blend it in
			//

	switch(gTrackNum)
	{

		case		TRACK_NUM_DESERT:
					viewDef.view.clearColor.r = 153.0/255.0;
					viewDef.view.clearColor.g = 171.0/255.0;
					viewDef.view.clearColor.b = 237.0/255.0;
					break;

		case		TRACK_NUM_JUNGLE:
					viewDef.view.clearColor.r = 82.0/255.0;
					viewDef.view.clearColor.g = 148.0/255.0;
					viewDef.view.clearColor.b = 198.0/255.0;
					break;

		case		TRACK_NUM_ICE:
		case		TRACK_NUM_RAMPS:
					viewDef.view.clearColor.r = 115.0/255.0;
					viewDef.view.clearColor.g = 198.0/255.0;
					viewDef.view.clearColor.b = 255.0/255.0;
					break;

		case		TRACK_NUM_SPIRAL:
		case		TRACK_NUM_CRETE:
		case		TRACK_NUM_CELTIC:
		case		TRACK_NUM_MAZE:
					viewDef.view.clearColor.r = 44.0/255.0;
					viewDef.view.clearColor.g = 73.0/255.0;
					viewDef.view.clearColor.b = 195.0/255.0;
					break;

		case		TRACK_NUM_CHINA:
					viewDef.view.clearColor.r = 179.0/255.0;
					viewDef.view.clearColor.g = 153.0/255.0;
					viewDef.view.clearColor.b = 91.0/255.0;
					break;

		case		TRACK_NUM_EGYPT:
		case		TRACK_NUM_TARPITS:
					viewDef.view.clearColor.r = 222.0/255.0;
					viewDef.view.clearColor.g = 181.0/255.0;
					viewDef.view.clearColor.b = 99.0/255.0;
					break;

		case		TRACK_NUM_EUROPE:
					viewDef.view.clearColor.r = 16.0/255.0;
					viewDef.view.clearColor.g = 16.0/255.0;
					viewDef.view.clearColor.b = 74.0/255.0;
					break;

		case		TRACK_NUM_SCANDINAVIA:
		case		TRACK_NUM_STONEHENGE:
					viewDef.view.clearColor.r = 74.0/255.0;
					viewDef.view.clearColor.g = 90.0/255.0;
					viewDef.view.clearColor.b = 148.0/255.0;
					break;

		case		TRACK_NUM_ATLANTIS:
					viewDef.view.clearColor.r = 5.0/255.0;
					viewDef.view.clearColor.g = 160.0/255.0;
					viewDef.view.clearColor.b = 190.0/255.0;
					break;


		case		TRACK_NUM_AZTEC:
					viewDef.view.clearColor.r = 82.0/255.0;
					viewDef.view.clearColor.g = 148.0/255.0;
					viewDef.view.clearColor.b = 198.0/255.0;
					break;

		case		TRACK_NUM_COLISEUM:
					viewDef.view.clearColor.r = 61.0/255.0;
					viewDef.view.clearColor.g = 87.0/255.0;
					viewDef.view.clearColor.b = 198.0/255.0;
					break;

	}


	OGL_SetupGameView(&viewDef);


			/* SET AUTO-FADE INFO */

	gAutoFadeStartDist	= gGameView->yon * .80f;
	gAutoFadeEndDist	= gGameView->yon * .92f;
	gAutoFadeRange_Frac	= 1.0 / (gAutoFadeEndDist - gAutoFadeStartDist);

	if (gAutoFadeStartDist != 0.0f)
		gAutoFadeStatusBits = STATUS_BIT_AUTOFADE;
	else
		gAutoFadeStatusBits = 0;





			/**********************/
			/* LOAD ART & TERRAIN */
			/**********************/
			//
			// NOTE: only call this *after* draw context is created!
			//

	LoadLevelArt();
	InitInfobar();


			/* INIT OTHER MANAGERS */

	InitEffects();
	InitItemsManager();
	InitSkidMarks();


		/* INIT THE PLAYERS & RELATED STUFF */

	InitPlayersAtStartOfLevel();
	InitCurrentScrollSettings();

	PrimeSplines();
	PrimeFences();

			/* PRINT TRACK NAME */

	MakeIntroTrackName();

			/* INIT CAMERAS */

	InitCameras();
 }


/**************** CLEANUP LEVEL **********************/

static void CleanupLevel(void)
{
	RemoveNetPauseScreen();		// free netpause objects if game ended during netpause
	EndNetworkGame();
	StopAllEffectChannels();
 	EmptySplineObjectList();
	DisposeInfobar();
	DeleteAllObjects();
	FreeAllSkeletonFiles(-1);
	DisposeSuperTileMemoryList();
	DisposeTerrain();
	DeleteAllParticleGroups();
	DisposeFences();

	DisposeAllBG3DContainers();

	OGL_DisposeGameView();	// do this last!
	DisposeSoundBank(SOUNDBANK_LEVELSPECIFIC);

	gNumRealPlayers = 1;					// reset at end of level to be safe
	gNumLocalPlayers = 1;
	gCPUFillThisRace = false;
	gActiveSplitScreenMode = SPLITSCREEN_MODE_NONE;
}


/*************** UPDATE GAME MODE SPECIFICS **********************/

// A readiness timeout or a frame-aligned departure can leave one survivor without
// a new damage/tag event. Both elimination modes must check that state each frame.
static Boolean CompleteEliminationBattle(void)
{
	if (gNumTotalPlayers <= 0 || gNumPlayersEliminated < gNumTotalPlayers - 1)
		return false;

	gTrackCompleted = true;
	gTrackCompletedCoolDownTimer = TRACK_COMPLETE_COOLDOWN_TIME;
	short winner = -1;
	for (short i = 0; i < gNumTotalPlayers; i++)
		if (!gPlayerInfo[i].isEliminated)
		{
			winner = i;
			break;
		}
	for (short i = 0; i < gNumTotalPlayers; i++)
		ShowWinLose(i, i == winner ? 1 : 2, winner);
	return true;
}

void UpdateGameModeSpecifics(void)
{
short	i,t;

	if (gTrackCompleted)										// if track is done then dont do anything
		return;

	switch(gGameMode)
	{
				/****************************/
				/* TAG - DONT WANT TO BE IT */
				/****************************/

		case	GAME_MODE_TAG1:
				if (CompleteEliminationBattle())
					break;
				gReTagTimer -= gFramesPerSecondFrac;						// dec this timer

				if (gStartingLightTimer <= 1.0f)
					gPlayerInfo[gWhoIsIt].tagTimer -= gFramesPerSecondFrac;		// dec the tagged player's timer

				if (gPlayerInfo[gWhoIsIt].tagTimer <= 0.0f)					// if done, then eliminate this player from the battle
				{
					const short eliminatedPlayer = gWhoIsIt;
					gPlayerInfo[eliminatedPlayer].tagTimer = 0;
					gPlayerInfo[eliminatedPlayer].isEliminated = true;
					gPlayerInfo[eliminatedPlayer].isIt = false;

					gNumPlayersEliminated++;
					if (!CompleteEliminationBattle())
					{
						ShowWinLose(eliminatedPlayer, 0, 0);					// this player is eliminated
						// Re-select the tagged player WITHOUT advancing the synced RNG: this in-sim
						// elimination can trigger a frame apart across peers if any residual drift exists,
						// and a synced draw here would then desync the seed. Key a stateless deterministic
						// sample on state identical across peers post-elimination (the eliminated count +
						// who it was) so every peer picks the same new "it".
						short reIdx = (short)(DeterministicStableFloat(kDeterministicEvent_TagReselect,
							(uint32_t) gNumPlayersEliminated, (uint32_t) eliminatedPlayer) * (float) gNumTotalPlayers);
						ChooseTaggedPlayerWithIndex(reIdx);						// tagged guy is gone, so choose a new one
					}

				}
				UpdateTagMarker();
				break;


				/**************************/
				/* TAG - DO WANT TO BE IT */
				/**************************/

		case	GAME_MODE_TAG2:
				gReTagTimer -= gFramesPerSecondFrac;						// dec this timer

				if (gStartingLightTimer <= 1.0f)
					gPlayerInfo[gWhoIsIt].tagTimer -= gFramesPerSecondFrac;		// update the "it" player for tagged mode

				if (gPlayerInfo[gWhoIsIt].tagTimer <= 0.0f)					// if this player's timer is done then this player has won
				{
					gPlayerInfo[gWhoIsIt].tagTimer = 0;
					gTrackCompleted = true;
					gTrackCompletedCoolDownTimer = TRACK_COMPLETE_COOLDOWN_TIME;

					for (i = 0; i < gNumTotalPlayers; i++)					// see which player Won (was not eliminated)
					{
						if (i == gWhoIsIt)
							ShowWinLose(i, 1, gWhoIsIt);
						else
							ShowWinLose(i, 2, gWhoIsIt);
					}

				}
				UpdateTagMarker();
				break;


				/************/
				/* SURVIVAL */
				/************/

		case	GAME_MODE_SURVIVAL:
				for (i = 0; i < gNumTotalPlayers; i++)					// dec impact timers
				{
					gPlayerInfo[i].impactResetTimer -= gFramesPerSecondFrac;
				}

				CompleteEliminationBattle();
				break;


				/********************/
				/* CAPTURE THE FLAG */
				/********************/

		case	GAME_MODE_CAPTUREFLAG:
				for (t = 0; t < 2; t++)											// check both teams
				{
					if (gCapturedFlagCount[t] >= NUM_FLAGS_TO_GET) 				// see if team t got all of their flags
					{
						gTrackCompleted = true;
						gTrackCompletedCoolDownTimer = TRACK_COMPLETE_COOLDOWN_TIME;

						for (i = 0; i < gNumTotalPlayers; i++)					// see which players Won (was not eliminated)
						{
							if (gPlayerInfo[i].team == t)
								ShowWinLose(i, 1, 0);								// won!
							else
								ShowWinLose(i, 2, 0);								// lost
						}
						break;
					}
				}
				break;

	}
}


#if defined(__ANDROID__)
static jobject gAndroidMulticastLock = NULL;
static jobject gAndroidWifiLock = NULL;

static Boolean AndroidClearException(JNIEnv* env, const char* operation)
{
	if (!(*env)->ExceptionCheck(env))
		return false;
	(*env)->ExceptionClear(env);
	SDL_Log("Android network power operation failed: %s", operation);
	return true;
}

static void AndroidReleaseLock(JNIEnv* env, jobject* lock, const char* operation)
{
	if (!*lock)
		return;
	jclass lockClass = (*env)->GetObjectClass(env, *lock);
	jmethodID release = lockClass ? (*env)->GetMethodID(env, lockClass, "release", "()V") : NULL;
	if (release)
		(*env)->CallVoidMethod(env, *lock, release);
	AndroidClearException(env, operation);
	if (lockClass)
		(*env)->DeleteLocalRef(env, lockClass);
	(*env)->DeleteGlobalRef(env, *lock);
	*lock = NULL;
}
#endif

#if defined(__ANDROID__)
static Boolean gNetworkPowerEnabled = false;
static Boolean gNetworkDiscoveryEnabled = false;
#endif

void SetNetworkDiscoveryMode(Boolean enabled)
{
#if defined(__ANDROID__)
	gNetworkDiscoveryEnabled = enabled;
	if (!enabled)
	{
		JNIEnv* env = (JNIEnv*) SDL_GetAndroidJNIEnv();
		if (env)
			AndroidReleaseLock(env, &gAndroidMulticastLock, "MulticastLock.release");
	}
	else if (gNetworkPowerEnabled)
	{
		SetNetworkPowerMode(true);
	}
#else
	(void) enabled;
#endif
}

void SetNetworkPowerMode(Boolean enabled)
{
#if defined(__ANDROID__)
	gNetworkPowerEnabled = enabled;
	JNIEnv* env = (JNIEnv*) SDL_GetAndroidJNIEnv();
	if (!env)
		return;

	if (!enabled)
	{
		AndroidReleaseLock(env, &gAndroidWifiLock, "WifiLock.release");
		AndroidReleaseLock(env, &gAndroidMulticastLock, "MulticastLock.release");
		return;
	}
	if (gAndroidWifiLock && (!gNetworkDiscoveryEnabled || gAndroidMulticastLock))
		return;

	jobject activity = (jobject) SDL_GetAndroidActivity();
	if (!activity)
		return;

	jclass contextClass = (*env)->FindClass(env, "android/content/Context");
	jfieldID wifiServiceField = contextClass
		? (*env)->GetStaticFieldID(env, contextClass, "WIFI_SERVICE", "Ljava/lang/String;")
		: NULL;
	jstring wifiService = wifiServiceField
		? (jstring) (*env)->GetStaticObjectField(env, contextClass, wifiServiceField)
		: NULL;
	jmethodID getSystemService = contextClass
		? (*env)->GetMethodID(env, contextClass, "getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;")
		: NULL;
	jobject wifiManager = getSystemService && wifiService
		? (*env)->CallObjectMethod(env, activity, getSystemService, wifiService)
		: NULL;
	if (AndroidClearException(env, "getSystemService") || !wifiManager)
		goto cleanup;

	jclass managerClass = (*env)->GetObjectClass(env, wifiManager);
	jstring tag = (*env)->NewStringUTF(env, "CroMagRally");

	jmethodID makeMulticast = (*env)->GetMethodID(env, managerClass,
		"createMulticastLock", "(Ljava/lang/String;)Landroid/net/wifi/WifiManager$MulticastLock;");
	jobject multicast = gNetworkDiscoveryEnabled && !gAndroidMulticastLock && makeMulticast
		? (*env)->CallObjectMethod(env, wifiManager, makeMulticast, tag)
		: NULL;
	if (gNetworkDiscoveryEnabled && !gAndroidMulticastLock
		&& !AndroidClearException(env, "createMulticastLock") && multicast)
	{
		jclass lockClass = (*env)->GetObjectClass(env, multicast);
		jmethodID acquire = (*env)->GetMethodID(env, lockClass, "acquire", "()V");
		if (acquire)
			(*env)->CallVoidMethod(env, multicast, acquire);
		if (!AndroidClearException(env, "MulticastLock.acquire"))
			gAndroidMulticastLock = (*env)->NewGlobalRef(env, multicast);
		(*env)->DeleteLocalRef(env, lockClass);
		(*env)->DeleteLocalRef(env, multicast);
	}

	jmethodID makeWifi = (*env)->GetMethodID(env, managerClass,
		"createWifiLock", "(ILjava/lang/String;)Landroid/net/wifi/WifiManager$WifiLock;");
	jobject wifi = !gAndroidWifiLock && makeWifi
		? (*env)->CallObjectMethod(env, wifiManager, makeWifi, 4, tag)
		: NULL;
	if (!gAndroidWifiLock && (AndroidClearException(env, "create low-latency WifiLock") || !wifi))
	{
		wifi = makeWifi ? (*env)->CallObjectMethod(env, wifiManager, makeWifi, 3, tag) : NULL;
		AndroidClearException(env, "create high-performance WifiLock");
	}
	if (!gAndroidWifiLock && wifi)
	{
		jclass lockClass = (*env)->GetObjectClass(env, wifi);
		jmethodID acquire = (*env)->GetMethodID(env, lockClass, "acquire", "()V");
		if (acquire)
			(*env)->CallVoidMethod(env, wifi, acquire);
		if (!AndroidClearException(env, "WifiLock.acquire"))
			gAndroidWifiLock = (*env)->NewGlobalRef(env, wifi);
		(*env)->DeleteLocalRef(env, lockClass);
		(*env)->DeleteLocalRef(env, wifi);
	}

	(*env)->DeleteLocalRef(env, tag);
	(*env)->DeleteLocalRef(env, managerClass);
cleanup:
	if (wifiManager)
		(*env)->DeleteLocalRef(env, wifiManager);
	if (wifiService)
		(*env)->DeleteLocalRef(env, wifiService);
	if (contextClass)
		(*env)->DeleteLocalRef(env, contextClass);
#else
	(void) enabled;
#endif
}

/************************************************************/
/******************** PROGRAM MAIN ENTRY  *******************/
/************************************************************/


void GameMain(void)
{
				/**************/
				/* BOOT STUFF */
				/**************/

	ToolBoxInit();

	ResetCleanQuitGuard();		// clear the CleanQuit teardown guard in case this process was reused (Android)



			/* INIT SOME OF MY STUFF */

	InitSpriteManager();
	InitBG3DManager();
    InitNetworkManager();
 	InitInput();
	InitWindowStuff();
	InitTerrainManager();
	InitSkeletonManager();
	InitSoundTools();
	InitTwitchSystem();


			/* INIT MORE MY STUFF */

	InitObjectManager();

	{
		unsigned long someLong;
		GetDateTime(&someLong);		// init random seed
		if (gCommandLine.hasSmokeSeed)
			someLong = gCommandLine.smokeSeed;		// smoke soak: pin the synced RNG
		SetMyRandomSeed(someLong);
	}

//	HideCursor();

	if (gCommandLine.netHost)
	{
		gNetGameInProgress = true;
		gIsNetworkHost = true;
		gIsNetworkClient = false;
		gGameMode = GAME_MODE_MULTIPLAYERRACE;
		if (gCommandLine.bootToTrack != 0)
			gTrackNum = gCommandLine.bootToTrack - 1;
		if (!SetupNetworkHosting())
			PlayGame();
	}
	else
	if (gCommandLine.netJoin)
	{
		gNetGameInProgress = true;
		gIsNetworkHost = false;
		gIsNetworkClient = true;
		if (!SetupNetworkJoin())
			PlayGame();
	}
	else
	if (gCommandLine.bootToTrack != 0)
	{
		gGameMode = GAME_MODE_PRACTICE;
		gTrackNum = gCommandLine.bootToTrack - 1;
		gPlayerLimitThisGame = DecidePlayerLimitThisGame(false, 0, gGamePrefs.playerLimit);	// a local game, not via PlayGame
		if (gCommandLine.smokeLocalPlayers)						// smoke only: a split-screen multiplayer race
		{
			gGameMode = GAME_MODE_MULTIPLAYERRACE;
			gNumLocalPlayers = gNumRealPlayers = gCommandLine.smokeLocalPlayers;
			gCPUFillThisRace = gCommandLine.smokeCPUFill && CPUFillAppliesToMode(gGameMode);
		}
		InitPlayerInfo_Game();

		if (gCommandLine.car)
		{
			gPlayerInfo[0].vehicleType = gCommandLine.car - 1;
		}

		gAutoPilot = gCommandLine.smokeAutopilot;			// smoke soak: the CPU AI drives player 1, who stays the human
		gRaceMetricsEnabled = gCommandLine.smokeMetrics;

		InitArea();
		PlayArea();
		CleanupLevel();
		ShowPostGameNetErrorScreen();
		gCommandLine.bootToTrack = 0;
	}

	if (gCommandLine.smokeTestFrames)
		CleanQuit();

	DoWarmUpScreen();
	PreloadGameArt();
	PlaySong(SONG_THEME, true);


		/* SHOW TITLE SCREEN */

	if (gDebugMode == 0)		// in debug mode, skip title
	{
		DoTitleScreen();
	}


		/* MAIN LOOP */

	while(true)
	{
		PlaySong(SONG_THEME, true);
		DoMainMenuScreen();

		PlayGame();
	}
}

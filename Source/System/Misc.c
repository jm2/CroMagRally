/****************************/
/*      MISC ROUTINES       */
/* (c)1996-2000 Pangea Software  */
/* By Brian Greenstone      */
/****************************/


/***************/
/* EXTERNALS   */
/***************/

#include "game.h"
#include "network.h"
#include <time.h>
#include <string.h>

extern	SDL_Window* 	gSDLWindow;


/****************************/
/*    CONSTANTS             */
/****************************/

#define	PTRCOOKIE_SIZE		16

_Static_assert(SMOKE_MIN_FIXED_FPS == NET_MIN_FPS, "--smoke-fixed-fps covers the production frame-rate range");

/**********************/
/*     VARIABLES      */
/**********************/

short	gPrefsFolderVRefNum;
long	gPrefsFolderDirID;

uint32_t 	seed0 = 0, seed1 = 0, seed2 = 0;

float	gFramesPerSecond, gFramesPerSecondFrac;
float	gRenderFramesPerSecond = 60.0f;			// the rendered frame rate CalcFramesPerSecond measured last (races step gFramesPerSecond at the fixed tick)

int		gNumPointers = 0;
long	gRAMAlloced = 0;

static Boolean	gCleanQuitStarted = false;	// CleanQuit teardown re-entrancy guard; reset per session (Android reuses the process)


/**********************/
/*     PROTOTYPES     */
/**********************/



/*********************** DO ALERT *******************/

void DoAlert(const char* format, ...)
{
	Enter2D(true);

	char message[1024];
	va_list args;
	va_start(args, format);
	SDL_vsnprintf(message, sizeof(message), format, args);
	va_end(args);

	SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "Game Alert: %s", message);
	SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, GAME_FULL_NAME, message, NULL);

	Exit2D();
}


/*********************** DO FATAL ALERT *******************/

void DoFatalAlert(const char* format, ...)
{
	Enter2D(true);

	char message[1024];
	va_list args;
	va_start(args, format);
	SDL_vsnprintf(message, sizeof(message), format, args);
	va_end(args);

	SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "Game Fatal Alert: %s", message);
	SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, GAME_FULL_NAME, message, NULL);//gSDLWindow);

	Exit2D();
	CleanQuit();
}


/************ CLEAN QUIT ***************/

void CleanQuit(void)
{
	if (!gCleanQuitStarted)
	{
		DeleteAllObjects();

		gCleanQuitStarted = true;

		SavePlayerFile();								// save player if any

		EndNetworkGame();								// remove me from any active network game
		ShutdownNetworkManager();

		DisposeTerrain();								// dispose of any memory allocated by terrain manager
		DisposeAllBG3DContainers();						// nuke all models
		DisposeCavemanSkins();
		DisposeAllSpriteGroups();						// nuke all sprites
		DisposePillarboxMaterial();

		ShutdownSkeletonManager();

		if (gGameView)							// see if need to dispose this
			OGL_DisposeGameView();

		OGL_Shutdown();									// nuke draw context

		ShutdownSound();								// cleanup sound stuff

		DisposeLocalizedStrings();
	}


	SavePrefs();							// save prefs before bailing

	ExitToShell();
}


/*********************** RESET CLEAN QUIT GUARD *******************/
//
// Android can reuse the process and re-enter main()/GameMain with C statics intact. Clear the
// CleanQuit teardown guard at the start of each session so a second session actually saves the
// player file and tears down the net game instead of skipping it all.
//
void ResetCleanQuitGuard(void)
{
	gCleanQuitStarted = false;
}



#pragma mark -


uint32_t GetRandomSeed(void)
{
	return (uint32_t)gSimRNG.state;
}

/******************** MY RANDOM LONG **********************/
//
// Mapped to SimRandom (Synced)
//
uint32_t MyRandomLong(void)
{
	return SimRandom();
}



/******************** VISUAL RANDOM LONG **********************/
//
// Mapped to LocalRandom (Unsynced)
//
uint32_t VisualRandomLong(void)
{
	return LocalRandom();
}

// Ensure visual seed is somewhat random on startup (Deprecated/Mapped)
void InitVisualRandomSeed(void)
{
	// LocalRNG initialized in LocalRandom init or Main
}



/************************* RANDOM RANGE *************************/
//
// THE RANGE *IS* INCLUSIVE OF MIN AND MAX
//

uint16_t	RandomRange(unsigned short min, unsigned short max)
{
	// 64-bit widen multiply for uniform range
	uint32_t r = SimRandom();
	uint32_t range = max - min + 1;
	return (uint16_t)(((uint64_t)r * range) >> 32) + min;
}




/************** RANDOM FLOAT ********************/
//
// returns a random float between 0 and 1
//

float RandomFloat(void)
{
	// 0x1.0p-24f is 1.0 / 2^24
	return (float)(SimRandom() >> 8) * 0x1.0p-24f;
}


/************** RANDOM FLOAT 2 ********************/
//
// returns a random float between -1 and 1
//

float RandomFloat2(void)
{
	float f = RandomFloat();
	return (f * 2.0f) - 1.0f;
}


/************** VISUAL RANDOM FLOATS ********************/
// Mapped to LocalRandom

float VisualRandomFloat(void)
{
	return (float)(LocalRandom() >> 8) * 0x1.0p-24f;
}

float VisualRandomFloat2(void)
{
	float f = VisualRandomFloat();
	return (f * 2.0f) - 1.0f;
}




/**************** SET MY RANDOM SEED *******************/

void SetMyRandomSeed(unsigned long seed)
{
	InitSimRNG((uint64_t)seed);
}

/**************** INIT MY RANDOM SEED *******************/

void InitMyRandomSeed(void)
{
	InitSimRNG(0x2a80ce30);
}

/**************** DETERMINISTIC SIM EVENT FLOAT ****************/

float DeterministicSimEventFloat(uint32_t eventTag, uint32_t entityKey, uint32_t sampleIndex)
{
	// gSimulationFrame may drift in variable-step network play. Both host and client increment
	// gHostSendCounter before stepping the matching control frame, making counter-1 authoritative.
	uint32_t frame = DeterministicFrameKey(gNetGameInProgress, gHostSendCounter, gSimulationFrame);
	return DeterministicEventFloat(frame, eventTag, entityKey, sampleIndex);
}



/**************** POSITIVE MODULO *******************/

int PositiveModulo(int value, unsigned int m)
{
	int mod = value % (int) m;
	if (mod < 0)
	{
		mod += m;
	}
	return mod;
}

#pragma mark -

/****************** ALLOC HANDLE ********************/

Handle	AllocHandle(long size)
{
	Handle hand = NewHandle(size);							// alloc in APPL
	GAME_ASSERT(hand);
	return(hand);
}


/****************** ALLOC PTR ********************/

void *AllocPtr(long size)
{
	GAME_ASSERT(size >= 0);
	GAME_ASSERT(size <= 0x7FFFFFFF);

	size += PTRCOOKIE_SIZE;						// make room for our cookie & whatever else (also keep to 16-byte alignment!)
	Ptr p = SDL_malloc(size);
	GAME_ASSERT(p);

	uint32_t* cookiePtr = (uint32_t *)p;
	cookiePtr[0] = 'FACE';
	cookiePtr[1] = (uint32_t) size;
	cookiePtr[2] = 'PTR3';
	cookiePtr[3] = 'PTR4';

	gNumPointers++;
	gRAMAlloced += size;

	return p + PTRCOOKIE_SIZE;
}


/****************** ALLOC PTR CLEAR ********************/

void *AllocPtrClear(long size)
{
	GAME_ASSERT(size >= 0);
	GAME_ASSERT(size <= 0x7FFFFFFF);

	size += PTRCOOKIE_SIZE;						// make room for our cookie & whatever else (also keep to 16-byte alignment!)
	Ptr p = SDL_calloc(1, size);
	GAME_ASSERT(p);

	uint32_t* cookiePtr = (uint32_t *)p;
	cookiePtr[0] = 'FACE';
	cookiePtr[1] = (uint32_t) size;
	cookiePtr[2] = 'PTC3';
	cookiePtr[3] = 'PTC4';

	gNumPointers++;
	gRAMAlloced += size;

	return p + PTRCOOKIE_SIZE;
}


/****************** REALLOC PTR ********************/

void* ReallocPtr(void* initialPtr, long newSize)
{
	GAME_ASSERT(newSize >= 0);
	GAME_ASSERT(newSize <= 0x7FFFFFFF);

	if (initialPtr == NULL)
	{
		return AllocPtr(newSize);
	}

	Ptr p = ((Ptr)initialPtr) - PTRCOOKIE_SIZE;	// back up pointer to cookie
	newSize += PTRCOOKIE_SIZE;					// make room for our cookie & whatever else (also keep to 16-byte alignment!)

	p = SDL_realloc(p, newSize);				// reallocate it
	GAME_ASSERT(p);

	uint32_t* cookiePtr = (uint32_t *)p;
	GAME_ASSERT(cookiePtr[0] == 'FACE');		// realloc shouldn't have touched our cookie

	uint32_t initialSize = cookiePtr[1];		// update heap size metric
	gRAMAlloced += newSize - initialSize;

	cookiePtr[0] = 'FACE';						// rewrite cookie
	cookiePtr[1] = (uint32_t) newSize;
	cookiePtr[2] = 'REA3';
	cookiePtr[3] = 'REA4';

	return p + PTRCOOKIE_SIZE;
}


/***************** SAFE DISPOSE PTR ***********************/

void SafeDisposePtr(void *ptr)
{
	if (ptr == NULL)
	{
		return;
	}

	Ptr p = ((Ptr)ptr) - PTRCOOKIE_SIZE;			// back up to pt to cookie

	uint32_t* cookiePtr = (uint32_t *)p;

	// Check cookie with better error messages
	if (cookiePtr[0] != 'FACE')
	{
		if (cookiePtr[0] == 'DEAD')
		{
			DoFatalAlert("SafeDisposePtr: DOUBLE FREE detected! Pointer already freed.");
		}
		else
		{
			DoFatalAlert("SafeDisposePtr: INVALID POINTER! Cookie=0x%08X (expected 'FACE'=0x%08X). Not allocated by AllocPtr?",
			             cookiePtr[0], (uint32_t)'FACE');
		}
	}

	gRAMAlloced -= cookiePtr[1];					// deduct ptr size from heap size

	cookiePtr[0] = 'DEAD';							// zap cookie

	SDL_free(p);

	gNumPointers--;
}


#pragma mark -

/******************* VERIFY SYSTEM ******************/

OSErr InitPrefsFolder(bool createIt)
{
OSErr iErr;
long createdDirID;

			/* CHECK PREFERENCES FOLDER */

	iErr = FindFolder(kOnSystemDisk,kPreferencesFolderType,
					createIt ? kCreateFolder : kDontCreateFolder,		// locate (and, for saves, create) the folder
					&gPrefsFolderVRefNum,&gPrefsFolderDirID);
	if (iErr != noErr)
	{
		SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "Cannot locate the Preferences folder (error %d)", iErr);
		return iErr;
	}

	if (createIt)
	{
		iErr = DirCreate(gPrefsFolderVRefNum, gPrefsFolderDirID, PREFS_FOLDER_NAME, &createdDirID);		// make folder in there
		if (iErr != noErr)
		{
			SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "Cannot create the game preferences folder (error %d)", iErr);
			return iErr;
		}
	}

	return noErr;
}



#pragma mark -



/************** CALC FRAMES PER SECOND *****************/
//
// This version uses UpTime() which is only available on PCI Macs.
//

void CalcFramesPerSecond(void)
{
static UnsignedWide time;
UnsignedWide currTime;
unsigned long deltaTime;

	Microseconds(&currTime);
	deltaTime = currTime.lo - time.lo;

	gFramesPerSecond = deltaTime == 0
		? MAX_GAME_FPS
		: 1000000.0f / deltaTime;

	if (gFramesPerSecond < NET_MIN_FPS)			// keep production timing inside the validated network range
		gFramesPerSecond = NET_MIN_FPS;
	else if (gFramesPerSecond > MAX_GAME_FPS)	// keep network timing inside its validated wire range
		gFramesPerSecond = MAX_GAME_FPS;

#if _DEBUG
	if (GetKeyState(SDL_SCANCODE_KP_PLUS))		// debug speed-up with KP_PLUS
		gFramesPerSecond = 10;
#endif

	if (gCommandLine.smokeFixedFPS)				// smoke soak: a fixed timestep makes the race reproducible
		gFramesPerSecond = gCommandLine.smokeFixedFPS;

	gFramesPerSecondFrac = 1.0f/gFramesPerSecond;		// calc fractional for multiplication
	gRenderFramesPerSecond = gFramesPerSecond;			// SetSimulationTickRate replaces gFramesPerSecond in races, not this

	time = currTime;	// reset for next time interval
}


/********************* SET SIMULATION TICK RATE ****************************/
//
// Races: every simulation tick advances the same fixed dt on every machine (simtick.h),
// whatever the display's frame rate. CalcFramesPerSecond still measures the rendered
// frame rate, for menus and for animation done while drawing.
//
// --smoke-fixed-fps (local races only) replaces the tick rate, one tick per rendered frame.
//

void SetSimulationTickRate(void)
{
	if (gCommandLine.smokeFixedFPS && !gNetGameInProgress)
		gFramesPerSecond = gCommandLine.smokeFixedFPS;
	else
		gFramesPerSecond = SIM_TICK_HZ;

	gFramesPerSecondFrac = 1.0f/gFramesPerSecond;
}


/********************* IS POWER OF 2 ****************************/

Boolean IsPowerOf2(int num)
{
int		i;

	i = 2;
	do
	{
		if (i == num)				// see if this power of 2 matches
			return(true);
		i *= 2;						// next power of 2
	}while(i <= num);				// search until power is > number

	return(false);
}


#pragma mark -

/******************* MY FLUSH EVENTS **********************/
//
// This call makes damed sure that there are no events anywhere in any event queue.
//

void MyFlushEvents(void)
{
#if 0 //IJ
EventRecord 	theEvent;

	FlushEvents (everyEvent, REMOVE_ALL_EVENTS);
	FlushEventQueue(GetMainEventQueue());

			/* POLL EVENT QUEUE TO BE SURE THINGS ARE FLUSHED OUT */

	while (GetNextEvent(mDownMask|mUpMask|keyDownMask|keyUpMask|autoKeyMask, &theEvent));


	FlushEvents (everyEvent, REMOVE_ALL_EVENTS);
	FlushEventQueue(GetMainEventQueue());
#endif
}


/************* SDL_snprintf THAT APPENDS TO EXISTING STRING ****************/

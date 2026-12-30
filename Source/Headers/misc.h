//
// misc.h
//

#pragma once

#include <stdarg.h>
#include "deterministic_math.h"

void	DoAlert(const char* format, ...);
POMME_NORETURN void DoFatalAlert(const char* format, ...);
POMME_NORETURN void CleanQuit(void);
void	ResetCleanQuitGuard(void);
// RNG Functions replaced by RNG.h
#include "RNG.h"

// Legacy/Mapped RNG Prototypes
extern uint32_t MyRandomLong(void);
extern uint32_t VisualRandomLong(void);
extern uint32_t GetRandomSeed(void);
extern void SetMyRandomSeed(unsigned long seed);
Handle	AllocHandle(long size);
void *AllocPtr(long size);
void *AllocPtrClear(long size);
void *ReallocPtr(void* initialPtr, long newSize);
void SafeDisposePtr(void* ptr);
extern	void InitMyRandomSeed(void);
float DeterministicSimEventFloat(uint32_t eventTag, uint32_t entityKey, uint32_t sampleIndex);

int PositiveModulo(int value, unsigned int m);
OSErr InitPrefsFolder(bool createIt);
extern	float RandomFloat(void);
extern	float VisualRandomFloat(void); // Now maps to LocalRNG
uint16_t	RandomRange(unsigned short min, unsigned short max);
extern	void ShowSystemErr_NonFatal(long err);
void CalcFramesPerSecond(void);
void SetSimulationTickRate(void);
Boolean IsPowerOf2(int num);
float RandomFloat2(void);
float VisualRandomFloat2(void); // Now maps to LocalRNG
void MyFlushEvents(void);
size_t snprintfcat(char* buf, size_t bufSize, char const* fmt, ...);
void AdvanceTextCursor(int snprintfReturnCode, char** cursor, size_t* remainingSize);
int VFormatTextWithPlaceholder(const char* text, char* buf, size_t bufSize, const char* format, va_list args);

#define ShowSystemErr(err) DoFatalAlert("Fatal system error: %d", err)
#define ShowSystemErr_NonFatal(err) DoFatalAlert("System error: %d", err)

#if _DEBUG
	#define IMPLEMENT_ME_SOFT() SDL_Log("IMPLEMENT ME: %s:%d", __func__, __LINE__)
#else
	#define IMPLEMENT_ME_SOFT()
#endif

#define GAME_ASSERT(condition) do { if (!(condition)) DoFatalAlert("%s:%d: %s", __func__, __LINE__, #condition); } while(0)
#define GAME_ASSERT_MESSAGE(condition, message) do { if (!(condition)) DoFatalAlert("%s:%d: %s", __func__, __LINE__, message); } while(0)

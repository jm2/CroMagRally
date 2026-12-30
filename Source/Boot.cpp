// CRO-MAG RALLY ENTRY POINT
// (C) 2025 Iliyas Jorio
// This file is part of Cro-Mag Rally. https://github.com/jorio/cromagrally

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include "assetextract.h"
#include "Pomme.h"
#include "PommeFiles.h"
#include "PommeInit.h"
#include <charconv>
#include <cstdio>
#include <climits>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>

extern "C" {
#include "game.h"

// Declared in netsprocket.h, which pulls in winsock on Windows.
int NSpGame_GetMaxPlayers(void);

SDL_Window *gSDLWindow = nullptr;
FSSpec gDataSpec;
CommandLineOptions gCommandLine;
Boolean gSmokeTestPassed; // set when a --smoke-test-frames run reaches its marker
int gCurrentAntialiasingLevel;
}

static fs::path FindGameData(const char *executablePath) {
  fs::path dataPath;

  int attemptNum = 0;

#if defined(__ANDROID__)
  char *prefPath = SDL_GetPrefPath("Pangea Software", "CroMagRally");
  if (prefPath) {
    dataPath = AndroidAssetExtractionRoot(fs::path(prefPath)) / "Data";
    SDL_free(prefPath);
    goto verify; // Jump to verification (lexically_normal + check)
  }
#endif

#if !(__APPLE__)
  attemptNum++; // skip macOS special case #0
#endif

  if (!executablePath)
    attemptNum = 2;

tryAgain:
  switch (attemptNum) {
  case 0: // special case for macOS app bundles
    dataPath = executablePath;
#if defined(__IOS__) || defined(__TVOS__)
    dataPath = dataPath.parent_path() / "Data";
#else
    dataPath = dataPath.parent_path().parent_path() / "Resources";
#endif
    break;

  case 1:
    dataPath = executablePath;
    dataPath = dataPath.parent_path() / "Data";
    break;

  case 2:
    dataPath = "Data";
    break;

  default:
    throw std::runtime_error("Couldn't find the Data folder.");
  }

#if defined(__ANDROID__)
verify:
#endif
  attemptNum++;

  dataPath = dataPath.lexically_normal();

  // Set data spec -- Lets the game know where to find its asset files
  gDataSpec = Pomme::Files::HostPathToFSSpec(dataPath / "System");

  FSSpec someDataFileSpec;
  OSErr iErr = FSMakeFSSpec(gDataSpec.vRefNum, gDataSpec.parID,
                            ":System:gamecontrollerdb.txt", &someDataFileSpec);
  if (iErr) {
    goto tryAgain;
  }

  return dataPath;
}

static int ParseIntegerArgument(const char *option, int argc, char **argv,
                                int *argumentIndex, int minimum, int maximum) {
  if (*argumentIndex + 1 >= argc) {
    throw std::invalid_argument(std::string(option) + " requires a value");
  }

  const char *text = argv[++*argumentIndex];
  const char *textEnd = text + SDL_strlen(text);
  int value = 0;
  auto [parseEnd, error] = std::from_chars(text, textEnd, value);
  if (error != std::errc() || parseEnd != textEnd || value < minimum ||
      value > maximum) {
    std::ostringstream message;
    message << "Invalid " << option << " value '" << text << "' (expected "
            << minimum << ".." << maximum << ")";
    throw std::invalid_argument(message.str());
  }

  return value;
}

// Dev/test direct join: HOST is a dotted-quad IPv4 address, optionally
// followed by :PORT. Returns the address in host byte order.
static uint32_t ParseJoinAddress(int argc, char **argv, int *argumentIndex,
                                 int *port) {
  if (*argumentIndex + 1 >= argc) {
    throw std::invalid_argument("--join-address requires a value");
  }

  const char *text = argv[++*argumentIndex];
  const auto invalid = [text]() {
    return std::invalid_argument(
        std::string("Invalid --join-address value '") + text +
        "' (expected IPv4 address a.b.c.d with optional :PORT 1..65535)");
  };
  const auto isDecimal = [](std::string_view digits) {
    return !digits.empty() &&
           digits.find_first_not_of("0123456789") == std::string_view::npos;
  };

  std::string_view value(text);
  size_t colon = value.find(':');
  std::string_view host = value.substr(0, colon);

  *port = 0;
  if (colon != std::string_view::npos) {
    std::string_view portText = value.substr(colon + 1);
    const char *portEnd = portText.data() + portText.size();
    auto [parseEnd, error] = std::from_chars(portText.data(), portEnd, *port);
    if (!isDecimal(portText) || error != std::errc() || parseEnd != portEnd ||
        *port < 1 || *port > 65535) {
      throw invalid();
    }
  }

  uint32_t address = 0;
  int octets = 0;
  for (size_t start = 0;;) {
    size_t dot = host.find('.', start);
    std::string_view octet = host.substr(
        start, dot == std::string_view::npos ? dot : dot - start);
    int octetValue = 256;
    // Reject leading zeros: some resolvers read them as octal.
    if (++octets > 4 || !isDecimal(octet) || octet.size() > 3 ||
        (octet.size() > 1 && octet[0] == '0')) {
      throw invalid();
    }
    std::from_chars(octet.data(), octet.data() + octet.size(), octetValue);
    if (octetValue > 255) {
      throw invalid();
    }
    address = (address << 8) | (uint32_t)octetValue;
    if (dot == std::string_view::npos) {
      break;
    }
    start = dot + 1;
  }
  if (octets != 4) {
    throw invalid();
  }

  return address;
}

static void ParseCommandLine(int argc, char **argv) {
  SDL_memset(&gCommandLine, 0, sizeof(gCommandLine));
  gCommandLine.vsync = 1;
  bool discoveryJoin = false;
  bool portOption = false;
  int joinPort = 0;
  int smokeFramesArgument = 0;
  const char *soakFlag = nullptr; // first practice soak flag, for error messages
  const auto soak = [&soakFlag](const char *flag) {
    if (!soakFlag)
      soakFlag = flag;
  };

  for (int i = 1; i < argc; i++) {
    std::string argument = argv[i];

    if (argument == "--track") {
      gCommandLine.bootToTrack =
          ParseIntegerArgument("--track", argc, argv, &i, 1, NUM_RACE_TRACKS);
    } else if (argument == "--smoke-test-frames") {
      smokeFramesArgument = i++; // parsed after the loop: soak flags raise its limit
    } else if (argument == "--smoke-net-players") {
      // smoke only: a --host run starts the race once this many players (itself included) joined
      gCommandLine.smokeNetPlayers = ParseIntegerArgument(
          "--smoke-net-players", argc, argv, &i, 2, NSpGame_GetMaxPlayers());
    } else if (argument == "--smoke-net-refusals") {
      // smoke only: ...and once this many further joins were refused because the game is full
      gCommandLine.smokeNetRefusals = ParseIntegerArgument(
          "--smoke-net-refusals", argc, argv, &i, 1, NSpGame_GetMaxPlayers());
    } else if (argument == "--smoke-autopilot") {
      // smoke soak: the CPU AI drives player 1, who still counts as the human
      soak("--smoke-autopilot");
      gCommandLine.smokeAutopilot = true;
    } else if (argument == "--smoke-cars") {
      soak("--smoke-cars");
      gCommandLine.smokeCars =
          ParseIntegerArgument("--smoke-cars", argc, argv, &i, 1, MAX_PLAYERS);
    } else if (argument == "--smoke-fixed-fps") {
      soak("--smoke-fixed-fps");
      gCommandLine.smokeFixedFPS = ParseIntegerArgument(
          "--smoke-fixed-fps", argc, argv, &i, SMOKE_MIN_FIXED_FPS, MAX_GAME_FPS);
    } else if (argument == "--smoke-seed") {
      soak("--smoke-seed");
      gCommandLine.smokeSeed =
          (uint32_t)ParseIntegerArgument("--smoke-seed", argc, argv, &i, 0, INT_MAX);
      gCommandLine.hasSmokeSeed = true;
    } else if (argument == "--smoke-until-finish") {
      soak("--smoke-until-finish");
      gCommandLine.smokeUntilFinish = true;
    } else if (argument == "--smoke-metrics") {
      soak("--smoke-metrics");
      gCommandLine.smokeMetrics = true;
    } else if (argument == "--smoke-local-players") {
      // smoke only: race --track as a local split-screen multiplayer race with this many humans
      gCommandLine.smokeLocalPlayers = ParseIntegerArgument(
          "--smoke-local-players", argc, argv, &i, 2, MAX_LOCAL_PLAYERS);
    } else if (argument == "--smoke-cpu-fill") {
      gCommandLine.smokeCPUFill = true;	// smoke only: either race with CPU cars in its empty slots
    } else if (argument == "--print-max-net-players") {
      gCommandLine.printMaxNetPlayers = true;	// dev/test: report how many players one LAN game seats
    } else if (argument == "--car") {
      gCommandLine.car = ParseIntegerArgument("--car", argc, argv, &i, 1,
                                              NUM_LAND_CAR_TYPES);
    } else if (argument == "--stats")
      gDebugMode = 1;
    else if (argument == "--no-vsync")
      gCommandLine.vsync = 0;
    else if (argument == "--vsync")
      gCommandLine.vsync = 1;
    else if (argument == "--adaptive-vsync")
      gCommandLine.vsync = -1;
    else if (argument == "--host")
      gCommandLine.netHost = true;					// host a net game from the command line (consumed in Main.c)
    else if (argument == "--join")
      gCommandLine.netJoin = discoveryJoin = true;	// join a net game via lobby discovery
    else if (argument == "--join-address") {
      // dev/test: join the host at this address directly, skipping discovery
      gCommandLine.netJoinAddress = ParseJoinAddress(argc, argv, &i, &joinPort);
      gCommandLine.netJoin = gCommandLine.netJoinDirect = true;
    }
    else if (argument == "--port") {
      gNetPort = ParseIntegerArgument("--port", argc, argv, &i, 1, 65535);
      portOption = true;
    }
#if 0
		else if (argument == "--fullscreen-resolution")
		{
			GAME_ASSERT_MESSAGE(i + 2 < argc, "fullscreen width & height unspecified");
			gCommandLine.fullscreenWidth = atoi(argv[i + 1]);
			gCommandLine.fullscreenHeight = atoi(argv[i + 2]);
			i += 2;
		}
		else if (argument == "--fullscreen-refresh-rate")
		{
			GAME_ASSERT_MESSAGE(i + 1 < argc, "fullscreen refresh rate unspecified");
			gCommandLine.fullscreenRefreshRate = atoi(argv[i + 1]);
			i += 1;
		}
#endif
  }

  if (smokeFramesArgument) {
    gCommandLine.smokeTestFrames = ParseIntegerArgument(
        "--smoke-test-frames", argc, argv, &smokeFramesArgument, 1,
        soakFlag ? SMOKE_SOAK_MAX_FRAMES : SMOKE_TEST_MAX_FRAMES);
  }
  if (discoveryJoin && gCommandLine.netJoinDirect) {
    throw std::invalid_argument("--join and --join-address are mutually exclusive");
  }
  if (gCommandLine.netHost && gCommandLine.netJoin) {
    throw std::invalid_argument(gCommandLine.netJoinDirect
                                    ? "--host and --join-address are mutually exclusive"
                                    : "--host and --join are mutually exclusive");
  }
  if (joinPort) {
    if (portOption) {
      throw std::invalid_argument("--port cannot be combined with a --join-address port");
    }
    gNetPort = joinPort;
  }
  if (gCommandLine.netJoinDirect && gCommandLine.bootToTrack) {
    throw std::invalid_argument("--track cannot be used with --join-address; the host chooses the track");
  }
  // A smoke run is unattended: it needs a track, or a host to direct-join.
  if (gCommandLine.smokeTestFrames &&
      (discoveryJoin || (!gCommandLine.bootToTrack && !gCommandLine.netJoinDirect))) {
    throw std::invalid_argument(
        "--smoke-test-frames requires --track or --join-address and cannot use --join");
  }
  if (gCommandLine.smokeNetPlayers &&
      (!gCommandLine.netHost || !gCommandLine.smokeTestFrames)) {
    throw std::invalid_argument("--smoke-net-players requires --host and --smoke-test-frames");
  }
  if (gCommandLine.smokeLocalPlayers &&
      (!gCommandLine.bootToTrack || !gCommandLine.smokeTestFrames || gCommandLine.netHost)) {
    throw std::invalid_argument(
        "--smoke-local-players requires --track and --smoke-test-frames and cannot use --host");
  }
  if (gCommandLine.smokeCPUFill && !gCommandLine.smokeLocalPlayers && !gCommandLine.smokeNetPlayers) {
    throw std::invalid_argument("--smoke-cpu-fill requires --smoke-local-players or --smoke-net-players");
  }
  // Joins are only refused once every seat is taken: a smoke host seats the smallest
  // supported player limit (the 6/12 players setting) that holds its --smoke-net-players.
  if (gCommandLine.smokeNetRefusals && !IS_SUPPORTED_PLAYER_LIMIT(gCommandLine.smokeNetPlayers)) {
    std::string limits = std::to_string(PLAYER_LIMIT_ORIGINAL);
    if (MAX_PLAYERS != PLAYER_LIMIT_ORIGINAL) {
      limits += " or " + std::to_string(MAX_PLAYERS);
    }
    throw std::invalid_argument("--smoke-net-refusals requires --smoke-net-players " + limits);
  }
  // Soak flags shape one unattended practice race; a net game would desync.
  if (soakFlag && (!gCommandLine.smokeTestFrames || !gCommandLine.bootToTrack ||
                   gCommandLine.netHost || gCommandLine.netJoin)) {
    throw std::invalid_argument(std::string(soakFlag) +
                                " requires --smoke-test-frames and --track, without --host or --join");
  }
}

static void Boot(int argc, char **argv) {
  SDL_SetAppMetadata(GAME_FULL_NAME, GAME_VERSION, GAME_IDENTIFIER);
#if _DEBUG
  SDL_SetLogPriorities(SDL_LOG_PRIORITY_VERBOSE);
#else
  SDL_SetLogPriorities(SDL_LOG_PRIORITY_INFO);
#endif

  ParseCommandLine(argc, argv);

  if (gCommandLine.printMaxNetPlayers) {
    // For test scripts (Tests/NetworkSmokeTests.py): answer before initializing anything.
    printf("%d\n", NSpGame_GetMaxPlayers());
    throw Pomme::QuitRequest();
  }

  SDL_Log("Boot: Starting...");

  // Start our "machine"
  Pomme::Init();
  SDL_Log("Boot: Pomme initialized");

  // Find path to game data folder
  const char *executablePath = argc > 0 ? argv[0] : NULL;
  SDL_Log("Boot: Executable path: %s", executablePath ? executablePath : "NULL");

#if defined(__ANDROID__)
  char *prefPath = SDL_GetPrefPath("Pangea Software", "CroMagRally");
  if (!prefPath)
    throw std::runtime_error("Couldn't locate Android asset storage.");
  const fs::path prefRoot(prefPath);
  SDL_free(prefPath);
  // Before extracting: an old extraction in the pref path would shadow the APK's assets.
  RemoveLegacyAndroidAssets(prefRoot);
  ExtractAndroidAssets(AndroidAssetExtractionRoot(prefRoot));
#endif

  fs::path dataPath = FindGameData(executablePath);
  auto dataPath8 = dataPath.u8string();
  SDL_Log("Boot: Data path found: %s",
          reinterpret_cast<const char *>(dataPath8.c_str()));

  // Load game prefs before starting
  LoadPrefs();
  SDL_Log("Boot: Prefs loaded");

  // Keep touch and mouse/pen input streams strictly separated so desktop mice,
  // pens, trackpads, and synthetic touch-to-mouse events never spuriously
  // activate or dismiss the touch overlay.
  SDL_SetHint(SDL_HINT_MOUSE_TOUCH_EVENTS, "0");
  SDL_SetHint(SDL_HINT_PEN_TOUCH_EVENTS, "0");
  SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");

#if !defined(CMR_IOS_ANGLE)
retryVideo:
#endif
  // Initialize SDL video subsystem
  if (!SDL_Init(SDL_INIT_VIDEO)) {
    SDL_Log("Boot: SDL_Init(VIDEO) failed: %s", SDL_GetError());
    throw std::runtime_error("Couldn't initialize SDL video subsystem.");
  }
  SDL_Log("Boot: SDL video initialized");

  // Create window
#if defined(CMR_IOS_ANGLE)
  gCurrentAntialiasingLevel = gGamePrefs.antialiasingLevel;

  SDL_Log("Boot: Creating Metal window for ANGLE (ES 3.0)...");
  gSDLWindow = SDL_CreateWindow(GAME_FULL_NAME " " GAME_VERSION, 640, 480,
                                SDL_WINDOW_METAL | SDL_WINDOW_RESIZABLE |
                                    SDL_WINDOW_HIGH_PIXEL_DENSITY);

  if (!gSDLWindow) {
    SDL_Log("Boot: Window creation failed: %s", SDL_GetError());
    throw std::runtime_error("Couldn't create SDL window.");
  }
  SDL_Log("Boot: Window created");
#else
#if defined(__ANDROID__) || defined(__IOS__) || defined(__TVOS__) ||           \
    defined(CMR_USE_GLES3)
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
  SDL_GL_SetAttribute(SDL_GL_RED_SIZE, 8);
  SDL_GL_SetAttribute(SDL_GL_GREEN_SIZE, 8);
  SDL_GL_SetAttribute(SDL_GL_BLUE_SIZE, 8);
  SDL_GL_SetAttribute(SDL_GL_ALPHA_SIZE, 8);
  SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE,
                      24); // Critical for avoiding Z-fighting on mobile
#elif defined(__APPLE__)
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 4);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 1);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS,
                      SDL_GL_CONTEXT_FORWARD_COMPATIBLE_FLAG);
  SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
#else
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
  SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
#endif

  gCurrentAntialiasingLevel = gGamePrefs.antialiasingLevel;
  if (gCurrentAntialiasingLevel != 0) {
    SDL_GL_SetAttribute(SDL_GL_MULTISAMPLEBUFFERS, 1);
    SDL_GL_SetAttribute(SDL_GL_MULTISAMPLESAMPLES,
                        1 << gCurrentAntialiasingLevel);
  }

  SDL_Log("Boot: Creating window...");
  gSDLWindow = SDL_CreateWindow(GAME_FULL_NAME " " GAME_VERSION, 640, 480,
                                SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE |
                                    SDL_WINDOW_HIGH_PIXEL_DENSITY);

  if (!gSDLWindow) {
    SDL_Log("Boot: Window creation failed: %s", SDL_GetError());
    if (gCurrentAntialiasingLevel != 0) {
      SDL_Log("Couldn't create SDL window with the requested MSAA level. "
              "Retrying without MSAA...");

      // retry without MSAA
      gGamePrefs.antialiasingLevel = 0;
      SDL_QuitSubSystem(SDL_INIT_VIDEO);
      goto retryVideo;
    } else {
      throw std::runtime_error("Couldn't create SDL window.");
    }
  }
  SDL_Log("Boot: Window created");
#endif

  // Log Display Mode for FPS debugging
  SDL_DisplayID displayID = SDL_GetDisplayForWindow(gSDLWindow);
  if (displayID != 0) {
    const SDL_DisplayMode *mode = SDL_GetDesktopDisplayMode(displayID);
    if (mode) {
      SDL_Log("Boot: Desktop Mode: %dx%d @ %.2fHz", mode->w, mode->h, mode->refresh_rate);
    }
  }

  // Init gamepad subsystem
  SDL_Init(SDL_INIT_GAMEPAD);
  auto gamecontrollerdbPath8 =
      (dataPath / "System" / "gamecontrollerdb.txt").u8string();
  SDL_Log("Boot: Loading gamepad db from: %s",
          reinterpret_cast<const char *>(gamecontrollerdbPath8.c_str()));
  if (-1 == SDL_AddGamepadMappingsFromFile(
                (const char *)gamecontrollerdbPath8.c_str())) {
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_WARNING, GAME_FULL_NAME,
                             "Couldn't load gamecontrollerdb.txt!", gSDLWindow);
  }
  SDL_Log("Boot: Done");
}

static void Shutdown() {
  // Always restore the user's mouse acceleration before exiting.
  // SetMacLinearMouse(false);

  Pomme::Shutdown();

  if (gSDLWindow) {
    SDL_DestroyWindow(gSDLWindow);
    gSDLWindow = NULL;
  }

  SDL_Quit();
}

int main(int argc, char **argv) {
  bool success = true;
  std::string uncaught = "";

  try {
    Boot(argc, argv);
    GameMain();
  } catch (Pomme::QuitRequest &) {
    // no-op, the game may throw this exception to shut us down cleanly
  }
#if !(_DEBUG)
  // In release builds, catch anything that might be thrown by GameMain
  // so we can show an error dialog to the user.
  catch (std::exception &ex) // Last-resort catch
  {
    success = false;
    uncaught = ex.what();
  } catch (...) // Last-resort catch
  {
    success = false;
    uncaught = "unknown";
  }
#endif

  Shutdown();

  // A smoke run that quit early (e.g. refused by a full LAN game) must not look
  // like a pass to scripts. (No "SMOKE:" prefix: tests read that as reaching one.)
  if (success && gCommandLine.smokeTestFrames && !gSmokeTestPassed) {
    SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                 "Smoke test ended before reaching its completion marker");
    return 1;
  }

  if (!success) {
    SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "Uncaught exception: %s",
                 uncaught.c_str());
    SDL_ShowSimpleMessageBox(0, GAME_FULL_NAME, uncaught.c_str(), nullptr);
  }

  return success ? 0 : 1;
}

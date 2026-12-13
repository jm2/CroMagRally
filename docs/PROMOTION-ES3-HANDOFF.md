# Handoff: 120 Hz ProMotion on iOS, and the OpenGL ES 3.0 port

Written 2026-12-11 by a Claude Code cloud session (Linux, with no Xcode, Mac or device)
for a Claude Code session on a Mac. Line numbers refer to `04f65c3`. Nothing here was
built or measured on Apple hardware. Facts below come from reading the code unless they
are marked as the owner's statements or as inference.

The detailed renderer analysis is in [GLES3-PORT-ANALYSIS.md](GLES3-PORT-ANALYSIS.md).

---

## Goal

Make the game actually render at 120 Hz on ProMotion iPhones and iPads. The owner wants
this fixed first, "despite being the harder goal".

## What the owner has said

- iOS won't go above 60 fps on OpenGL, "even when display reports 120".
- An old backlog line, "severe latency from iOS host (probably iOS fps issue)", is
  "heavily outdated: don't treat it as true against 3.2.0". The underlying problem "was a
  reported vs actual framerate over the network discrepancy".
- Another backlog line: "iOS fps/perf fix (needs metal/vulkan)".
- "gl4es works pretty well but is still slightly buggy on both Android and iOS."
- They declined a 60 Hz reporting cap as the first step, preferring to fix ProMotion
  first.
- Reference they supplied: SasLuca's gist "How to use ANGLE with SDL3 on iOS",
  <https://gist.github.com/SasLuca/307a523d2c6f2900af5823f0792a8a93>.

## Direction so far

1. **Reach Metal on iOS through ANGLE's Metal backend:** EGL on the `CAMetalLayer` that
   `SDL_Metal_CreateView` provides, as in the gist. This is the route to 120 Hz.
2. **Port the renderer from fixed-function GL to shader-based OpenGL ES 3.0, removing
   gl4es.** One renderer: native GLES on Android, ANGLE on iOS, core GL or ANGLE on
   desktop. The analysis document covers suitability and requirements.
3. **Make netplay report the frame rate the device actually achieves**, not the panel's
   maximum.

**Considered and not chosen for now:**
- **Vulkan directly.** Apple platforms have no native Vulkan, so iOS would still need a
  translation layer (MoltenVK). It means the most code, and old Android drivers are weak.
- **Vulkan through KosmicKrisp** (LunarG's Mesa Vulkan-on-Metal driver).
  - As of late 2026 it runs on macOS only: Apple silicon with macOS 26+, because it needs
    Metal 4.
  - It doesn't support iOS and has no announced date.
  - If iOS support arrives, it would probably need iOS 26 and an A14 or newer chip
    (inferred from the Metal 4 requirement), while the game targets iOS 13.
  - Sources:
    [Phoronix](https://phoronix.com/news/Vulkan-Macs-Go-KosmicKrisp),
    [Khronos blog](https://khronos.org/blog/from-portability-to-conformance-a-new-chapter-for-layered-vulkan-on-apple),
    [Mesa docs](https://docs.mesa3d.org/drivers/kosmickrisp.html) (cited by search
    results; not opened from the cloud session).
- **SDL_GPU.**
  - For: native Metal on Apple, and SDL3 is already a dependency.
  - Against: it has no OpenGL ES backend, so Android devices without good Vulkan would
    need a second renderer. It also needs shaders in three formats and is a bigger
    rewrite.
  - Worth revisiting later. An ES 3.0 port is a step towards it: shaders, buffers and
    explicit state are the shared groundwork.

**Decisions locked in (2026-12-10):**
- **Order:** ES 3.0 renderer port first on a dedicated feature branch (`feat/gles3-renderer`), removing gl4es before wiring up ANGLE.
- **ANGLE libraries:** Self-built, SHA-256 verified prebuilt `.xcframework` archive from a dedicated companion builder repo (`jm2/angle-ios`), downloaded by `build_ios.sh` with a local `ANGLE_IOS_DIR` override.
- **ANGLE on other platforms:** ANGLE on iOS only (tvOS uses native Apple OpenGL ES 3.0; desktop uses native Core GL 3.3 / 4.1).
- **Interim cap:** Skipped.
- **Android:** Move manifest to OpenGL ES 3.0 (`glEsVersion 0x00030000`), dropping ES 2.0-only devices.

**Implementation status:**
- **Phase 1 (`feat/gles3-renderer`, PR #47):** Complete and CI-green across all 13 jobs. Shader-based ES 3.0 / Core GL 3.3+ renderer landed, `extern/gl4es` and all prior mobile rendering workarounds removed, Android bumped to ES 3.0, headless Linux Mesa ES 3.0 smoke test added.
- **Phase 2 (`feat/ios-angle-promotion` + `jm2/angle-ios`):** ANGLE Metal XCFramework builder (`jm2/angle-ios`), iOS `SDL_WINDOW_METAL` + EGL/Metal context (`Source/3D/OGL_Context_ANGLE.m`), `CADisplayLink` `preferredFrameRateRange` 120 Hz ProMotion pacing (with `OGL_SetTargetFrameRate` retargeting during netplay races), `SDL_EVENT_WILL_ENTER_BACKGROUND` `glFinish()` GPU drain guard for `OGL_DrawScene`/swap, and achieved-FPS netplay reporting (`OGL_SelectAchievedRefreshRate`, flooring below-band sustained rates to even divisor cadences).
  - **Hardware verification checklist (to run on physical ProMotion device):**
    - Measure 120 Hz frame pacing via Metal Performance HUD / Xcode Instruments.
    - Background during a loading screen or level load, then resume: confirm textures remain intact.
    - Host a LAN race from a ProMotion device with a 60 Hz peer: confirm even 60 Hz pacing on iOS (`OGL_SetTargetFrameRate(60)`).
    - Toggle Low Power Mode while in the lobby, then host: confirm advertised rate drops cleanly to 60 Hz.
  - **Notes:** `CMR_USE_IOS_ANGLE=OFF` (Apple OpenGLES fallback) is retained as an unsupported escape hatch and is not built in CI. ANGLE frameworks are stamped `minos 13.0`, though ProMotion `CAFrameRateRange` requires iOS 15+ and upstream ANGLE Metal is primarily exercised on modern iOS releases.

---

## Background findings

### Frame rate and ProMotion plumbing today

- **Plist:** `iOSBuild/CroMagRally/Info.plist:63` already sets
  `CADisableMinimumFrameDurationOnPhone`.
- **SDL already asks for 120 Hz.** SDL 3.4.12 (`extern/SDL3`) creates a `CADisplayLink`
  with `preferredFrameRateRange` (⅔·max, max, max) whenever the desktop mode reports more
  than 60 Hz (`src/video/uikit/SDL_uikitviewcontroller.m:110-119`). The reported rate is
  `UIScreen.maximumFramesPerSecond` (`src/video/uikit/SDL_uikitmodes.m:134`).
- **No vsync control on iOS.** SDL's UIKit OpenGL backend has no swap-interval function;
  swapping is `presentRenderbuffer` (`src/video/uikit/SDL_uikitopenglview.m:314`). So
  `SDL_GL_SetSwapInterval(1)` at `Source/3D/OGL_Support.c:284` fails silently on iOS (its
  return value is ignored).
- **Nothing paces frames to the display.** The game uses a blocking `main()` loop
  (`Source/Boot.cpp:475`), not SDL's main callbacks, so SDL's display link never drives
  frames. Only presentation back-pressure slows the loop.
- **FYI:** SDL_GPU's Metal backend offers only VSYNC on iOS and presents with
  `presentDrawable`.

### Netplay refresh-rate negotiation

- **Only netplay uses the reported rate.** `OGL_GetMonitorRefreshRate()`
  (`Source/3D/OGL_Support.c:146`) returns SDL's desktop mode, which is 120 on a ProMotion
  iPhone. Its two callers set the host's `gTargetFPS` (`Source/Network/NetHigh.c:1194`)
  and the client's character-type message (`NetHigh.c:2400`). The host takes the minimum
  across peers and broadcasts the final value.
- **What the mismatch does** (code reading, not measured): when an iPhone reports 120 but
  renders 60, and every peer reports at least 120:
  - Clients' wall-clock input sampler (`NetHigh.c:2258`) sends 120 inputs a second.
  - The host uses one input per frame (60 a second), so it merges client input every
    frame (`Host_ConsumeClientInputs`, `NetHigh.c:2102`).
  - The host sends 60 updates a second, so 120 Hz clients repeat every other frame.
  - An iPhone *client* has to run two simulation steps per rendered frame.

  3.2.0's netcode keeps all this bounded, which fits the owner's view that the old latency
  report is outdated.
- **Once 120 Hz works,** the reported value has to follow the real rate (Low Power Mode,
  heat throttling and so on). A measured rate rounded to 60/90/120 is one option.

### The gist

- **What it does:** creates the window with `SDL_WINDOW_METAL` and gets the layer with
  `SDL_Metal_CreateView`/`SDL_Metal_GetLayer`. Then:
  - `eglGetPlatformDisplay(EGL_PLATFORM_ANGLE_ANGLE, …)` with
    `EGL_PLATFORM_ANGLE_TYPE_METAL_ANGLE` and the high-power GPU preference
  - an ES 3 config and context
  - `eglCreateWindowSurface` on the `CAMetalLayer`, and `eglSwapBuffers` each frame
    (it uses SDL main callbacks)
- **What it leaves out:** frame pacing, any 120 Hz setup and any plist keys. Those still
  need doing.

### Where ANGLE touches the code on iOS

- **Window flags:** `Source/Boot.cpp:418-420`.
- **GL attributes:** `Boot.cpp:393-416`. Mobile asks for a 24-bit depth buffer (the gist
  uses 16), and MSAA comes from prefs.
- **Context calls:** create `Source/3D/OGL_Support.c:356`, make current `:363`, destroy
  `:402-403`, the per-frame make-current in `OGL_DrawScene` `:558`, swap `:654`.
- **gl4es function loading:** `OGL_Support.c:369`. gl4es is built `NOEGL` and resolves
  every GLES function through that one pointer, so ANGLE's `eglGetProcAddress` could
  replace `SDL_GL_GetProcAddress` there.
- **iOS link:** `CMakeLists.txt:393-405` links `-framework OpenGLES` and static gl4es
  (target `GL`).
- **Pacing:** with a `CAMetalLayer`, presents are paced by drawable availability. Given
  the blocking main loop, a wait driven by a display link may be needed for a steady
  120 Hz with low latency.
- **Backgrounding:** `Source/System/Input.c:190-203` handles the background and
  foreground events, but rendering doesn't stop. Metal refuses GPU work from the
  background (inferred; check on device).

### Renderer state (detail in the analysis)

- **Fixed-function GL 1.x everywhere.** Desktop calls GL directly; mobile goes through
  gl4es to ES 2.0. About 477 call sites in 16 files, and the feature set is narrow.
- **Mobile already differs from desktop because of gl4es workarounds:**
  - terrain draws through a leftover "DIAGNOSTIC MODE" immediate-mode path
  - the alpha-test cut-off depends on draw order
  - terrain textures skip gamma correction

  These are the likeliest sources of the "slightly buggy" behaviour (inferred).

### Building, CI and measuring

- **Submodules:** `extern/SDL3` (3.4.12), `extern/gl4es` (jm2 fork, see
  `docs/SUBMODULE-AUDIT.md`), `extern/Pomme`. Run
  `git submodule update --init --recursive`.
- **iOS build:** `./build_ios.sh device|simulator` (see `iOSBuild/README.md`). Deployment
  target 13.0.
- **CI:** `.github/workflows/FullCompileCheck.yml` job `apple-mobile-check` builds iOS and
  tvOS, device and simulator, on `macos-latest`. It runs on pull requests, pushes to
  `master` and manual `workflow_dispatch`. The release iOS build is `build-ios` in
  `ReleaseBuilds.yml`.
- **ANGLE:** not in the repo. Building it needs Google's depot_tools and gn on macOS.
  Where the binaries come from is undecided.
- **On-screen fps:** F8 cycles debug modes (`OGL_Support.c:638`); any non-zero mode shows
  an overlay with fps (`UpdateDebugText`, `:1326`). This needs a keyboard on iOS.
- **Reported rate:** the boot log prints it (`Boot.cpp:443`).
- **On device:** use Xcode's GPU tools or Instruments. The Metal Performance HUD applies
  once rendering goes through ANGLE's Metal backend.

---

## Suggested next steps

These are suggestions, not prescriptions.

1. Settle the open questions above with the owner, the ANGLE sourcing question first.
2. Get ANGLE frameworks for iOS (device and simulator) and bring up an EGL context on a
   Metal layer. Then measure on a ProMotion device whether frames go above 60 and how
   steady they are.
3. Do the ES 3.0 renderer port (see the analysis document for scope, compliance gaps and
   platform options). Make mobile output match desktop, and remove gl4es.
4. Make netplay negotiate on the achieved rate.

## Related documents

- [GLES3-PORT-ANALYSIS.md](GLES3-PORT-ANALYSIS.md): renderer deep dive for the ES 3.0
  port.
- [WIFI-NETCODE-CMR7.md](WIFI-NETCODE-CMR7.md): netcode design, including frame-rate
  negotiation.
- [SUBMODULE-AUDIT.md](SUBMODULE-AUDIT.md): the gl4es and Pomme forks.

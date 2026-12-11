# OpenGL ES 3.0 port: analysis of the current renderer

Written 2026-12-11 against `04f65c3` (3.2.0 plus the Windows CI change). Line numbers refer
to that commit. This is a code-reading analysis: nothing here was measured on a device or
run under a debugger. Where something is inferred rather than read, it says so.

Companion document: [PROMOTION-ES3-HANDOFF.md](PROMOTION-ES3-HANDOFF.md) (why this port is
being considered and what was decided so far).

---

## 1. Summary

- **The renderer is small, centralised and entirely fixed-function OpenGL 1.x.** About 477
  GL call sites in 16 files, about 60 distinct entry points. Most of it sits in
  `Source/3D/OGL_Support.c`, `Source/3D/MetaObjects.c` and `Source/System/Objects.c`.
  Desktop builds call GL directly through `SDL_opengl.h`. Android, iOS and tvOS route the
  same calls through gl4es to OpenGL ES 2.0.
- **The feature set in use is narrow, which makes a clean ES 3.0 port realistic:**
  - one texture unit in `GL_MODULATE`
  - up to 4 directional lights (1 in races, 2 in one menu), per-vertex, with colour material
  - alpha test in three modes and three blend modes
  - no fog in practice
  - none of: stencil, scissor, framebuffer objects, readback, multitexture, texgen,
    mipmaps, line width, polygon offset
- **The main work items:**
  1. replace client-side vertex arrays and immediate mode with buffer objects, including
     geometry that changes every frame
  2. shaders that reproduce the small fixed-function subset above
  3. a software matrix stack and a shadow copy of render state, replacing
     `glPushMatrix`/`glIsEnabled`/`glGet*`
  4. nine production immediate-mode sites, all `GL_QUADS`
  5. texture uploads normalised to formats ES 3.0 accepts (BGRA, packed 1555, `GL_RGB5`
     and unsized formats all need handling)
  6. context creation and function loading on each platform
- **Mobile already renders differently from desktop** because of gl4es workarounds (§6).
  These are likely candidates for the "slightly buggy on Android and iOS" behaviour. A
  port can make mobile match desktop exactly.

---

## 2. How the renderer is put together today

| Layer | Where | Notes |
|---|---|---|
| Context | `Source/Boot.cpp:393-420`, `OGL_CreateDrawContext` `Source/3D/OGL_Support.c:351` | Mobile: ES 2.0 attributes, 8-bit RGBA, 24-bit depth. Desktop: compatibility profile 2.0 with SDL's default depth size. MSAA from prefs, with a retry without MSAA. gl4es is initialised against the game's context at `:366-374`. |
| Frame | `OGL_DrawScene` `:554` | Clears the buffers, then for each split-screen pane plus the overlay pane: sets the viewport (`:663`), builds the camera matrices (`OGL_Camera_SetPlacementAndUpdateMatrices` `:1141`) and calls the draw routine. Swaps at `:654`. `SDL_GL_SetSwapInterval(1)` at `:284`. |
| Scene graph | `DrawObjects`, `Source/System/Objects.c` (about lines 440-832) | Walks the ObjNode list. Status bits become GL state: cull, lighting, glow blend, texture wrap, z-writes, z-test, alpha clip, projection, normalize. Then it dispatches by genre: CPU-skinned skeletons, MetaObject groups (display group, quad mesh, text mesh), sprites (Atlas immediate draw) and custom draw callbacks. |
| MetaObjects | `Source/3D/MetaObjects.c` | `MO_DrawObject` recurses. Groups push and pop state (`:487`), matrix objects call `glMultMatrixf` (`:791`). `MO_DrawMaterial` (`:654`) binds the texture, sets wrap mode, sets the current colour to the gamma-fixed diffuse × global transparency × colour filter, and decides blending (§5). `MO_DrawGeometry_VertexArray` (`:527`) sets client arrays and calls `glDrawElements` with uint32 triangle indices (`:643`). |
| State stack | `OGL_PushState` `:1204`, `OGL_PopState` `:1243` | Pushes both GL matrix stacks. Saves enables with `glIsEnabled`, the current colour with `glGetFloatv(GL_CURRENT_COLOR)`, plus blend factors and depth mask, then restores them all. Max depth 20. |
| Projections | `OGL_SetProjection` `:1472` | 3D (perspective plus look-at), 2D NDC (identity), 2D ortho over the full logical rect, and 2D ortho centred. The logical size is 640×480-based per pane (`:1403`). |

Most game code outside `Source/3D/` talks to this layer through `OGL_PushState`,
`OGL_PopState`, `OGL_SetProjection`, the `MO_*` functions and a few direct
`glEnable`/`glDisable`/`glBlendFunc` calls. That is good news for a port: the public API
can probably stay while its internals change.

---

## 3. Fixed-function behaviour the shaders have to reproduce

Desktop output is the natural reference, since it runs on real fixed-function drivers.

### Lighting
- Set up in `OGL_InitDrawContext` (`:413`) and `OGL_CreateLights` (`:493`).
- Per-vertex (Gouraud) lighting with:
  - scene ambient from `GL_LIGHT_MODEL_AMBIENT` (`:506`)
  - directional lights only (`w = 0`), each with ambient 0 and a diffuse colour
  - `GL_COLOR_MATERIAL` with `GL_AMBIENT_AND_DIFFUSE` (`:423-424`), so the material ambient
    and diffuse are both the vertex colour, or the current colour when there's no colour
    array
  - no specular and no emission (GL defaults), single-sided, result clamped to [0,1] per
    vertex
- Light directions are given again for every pane after the view matrix is loaded
  (`:1160-1173`). In effect they are **world-space directions, converted to eye space by
  the view matrix**.
- Lighting is toggled per object (`STATUS_BIT_NOLIGHTING`), off for terrain (prelit,
  `Source/Terrain/Terrain.c:744`) and off for 2D.
- When lighting is on, `MO_DrawGeometry_VertexArray` uses the *float* colour array and
  normals. When it's off, it uses the *byte* colour array (`:609-631`).

### Normalisation
- `GL_NORMALIZE` is on by default. `DrawObjects` turns it off when lighting is off or an
  object's `Scale.y == 1` (`Objects.c:705-707`). Terrain and skid marks also turn it off.
- Always normalising in the shader is the simple equivalent. It only matches today's
  output if the stored normals are unit length. **Not verified:** BG3D and skinned normals
  might not be unit length, in which case today's scale-1 objects are lit with raw
  normals.

### Texturing
- One unit with `GL_MODULATE`. That's the default, also set explicitly at
  `Source/System/Input.c:1502` and in the mobile terrain path.
- On or off per material flag.
- Wrap is `CLAMP_TO_EDGE` or `REPEAT`, per material or forced by the global
  `STATUS_BIT_NOTEXTUREWRAP`.
- Filter is `LINEAR`, or `NEAREST` with a load flag.
- Only mip level 0 is ever uploaded, even though `MO_MAX_MIPMAPS` exists.
- The texture matrix is used only by the mobile terrain path, which loads identity.

### Alpha test (three behaviours today)
- **Desktop default:** `GL_NOTEQUAL 0` (`:463`).
- **`STATUS_BIT_CLIPALPHA` objects:** `GL_EQUAL 1`, only when `gGlobalTransparency == 1`
  (`Objects.c:641`, compiled in by `DO_EDGE_ALPHA_CLIPPING 1`). Reset to `NOTEQUAL 0` at
  `:647` and `:818`.
- **Mobile:** starts at `GL_GREATER 0.5` (`:458`). The reset in `Objects.c` sets it back
  to `NOTEQUAL 0` after the first clip-alpha object. So **the mobile cut-off depends on
  draw order** (§6).
- In a shader this becomes `discard` with a mode/reference uniform.

### Blending
- Factor pairs used: (`SRC_ALPHA`, `ONE_MINUS_SRC_ALPHA`), (`SRC_ALPHA`, `ONE`) for glow
  and most particles, and (`ONE`, `ONE`) (`Source/3D/Effects.c:1187`,
  `Source/Player/Player_Car.c:3682`).
- Blend factors are stored as GL enums in particle-group definitions across gameplay
  files (Traps, Triggers, Items, Player_Weapons, Effects, SkidMarks). All are valid in
  ES 3.0, so they can stay as they are.

### Depth and culling
- Depth: test on or off, write mask on or off. Default `GL_LESS` func, never changed. No
  polygon offset.
- Culling: back faces, CCW front, toggled per object.

### Fog: effectively unused
- The code exists (`:470-482`), but every view definition sets `useFog = false`
  (`Source/System/Main.c:1479`, every menu screen), and `OGL_NewViewDef` defaults it off.
- The per-object `STATUS_BIT_NOFOG` handling is `#if 0` (`Objects.c` around `:550`).
- Distance fade-out is done with `gGlobalTransparency` (autofade), not fog.
- A port doesn't need fog emulation unless someone wants fog back.

### Colour and gamma
- Gamma is a fixed 1.5 software ramp, built in `OGL_Boot` (`:104`).
- It is applied to texture texels at upload (`OGL_FixTextureGamma` `:832`, unless
  `kLoadTextureFlags_NoGammaFix`), and to material diffuse and the clear colour
  (`OGL_FixColorGamma` `:826`).
- **Vertex colours are not gamma-corrected, and neither is the fog colour.**
- Keeping CPU gamma at upload keeps output identical. Moving it into the shader is a
  later option.

### State queries
- `OGL_PushState` reads `GL_CURRENT_COLOR`, `GL_BLEND_SRC`/`GL_BLEND_DST`,
  `GL_DEPTH_WRITEMASK` and `glIsEnabled` for `CULL_FACE`, `DEPTH_TEST`, `NORMALIZE`,
  `TEXTURE_2D`, `FOG`, `ALPHA_TEST` and `BLEND` (`:1225-1237`).
- Most of those enables, and `GL_CURRENT_COLOR`, don't exist in ES 3.0.
- These are also GPU sync points on some drivers.

### Matrices
- Modelview and projection stacks, with `glLoadMatrixf`, `glMultMatrixf`, `glTranslatef`,
  `glScalef`, `glRotatef` (degrees, `Source/3D/Atlas.c:864`) and `glOrtho`.
- `OGLMatrix4x4` is column-major (`M00 = 0, M10 = 1, …` in `ogl_support.h`), so it
  uploads untransposed.
- `Source/3D/3DMath.c` already has what a stack needs: `Multiply` `:1128`, `SetTranslate`
  `:1178`, `SetScale` `:1036`, `SetRotate_Z` `:1095`, `Invert` `:1797`,
  perspective/look-at `:2243`/`:2265`.
- **Check the operand order of `OGLMatrix4x4_Multiply`** against `glMultMatrixf`'s
  `current = current × M` before replacing calls. The camera code calls
  `Multiply(&gLocalToViewMatrix, &gViewToFrustumMatrix, &gLocalToFrustumMatrix)`, which
  suggests `result = B × A` in GL terms.

### Debug-only features
- Wireframe via `glPolygonMode` (F8 cycles to debug mode 3, `:643`). Not in ES 3.0 core.
- Collision-box and text-extent line drawing.
- Touch catchment lines (compiled out, `TOUCH_DEBUG_LINES 0`).
- `GL_FOG_HINT` and `GL_CLIP_VOLUME_CLIPPING_HINT_EXT` (the latter compiled out,
  `ALLOW_GL_CLIP_HINTS 0`).

---

## 4. Geometry and vertex data

**Everything draws from client memory.** Meshes use client-side arrays plus
`glDrawElements`. Small items use `glBegin`/`glEnd`. There are no buffer objects or vertex
array objects anywhere.

- ES 3.0 allows client-side arrays only with the default VAO 0. ANGLE emulates them by
  copying data on every draw.
- Desktop core profiles forbid client-side arrays and VAO 0 entirely.
- A compliant, portable renderer therefore needs buffers for everything, with a VAO
  always bound.

**How often each kind of geometry changes** (this decides static versus streamed buffers):

| Geometry | How it changes | Where |
|---|---|---|
| BG3D models (cars, props, scenery) | Static after load | `Source/3D/bg3d.c` |
| Water | UVs rewritten in place every frame | `Source/Terrain/Liquids.c:218`, `:308` (`MO_VertexArray_OffsetUVs`, `MetaObjects.c:1435`) |
| Skinned characters | Positions and normals CPU-skinned every frame into one shared copy per skeleton *type* (`gLocalTriMeshesOfSkelType`), then drawn once per object. **The same arrays are rewritten several times per frame.** | `Source/Skeleton/Bones.c:441`, `Source/System/Objects.c` `SKELETON_GENRE` case |
| Particles | Rebuilt every frame per group | `Source/3D/Effects.c` around 600-733 |
| Fences | Vertex colours (per-nub transparency) recomputed every frame | `Source/Terrain/Fences.c` around 570-617 |
| Text meshes | Rebuilt when text changes. The debug overlay rebuilds every frame. | `Source/3D/Atlas.c` around 620-690 |
| HUD and Infobar meshes, fade quad | Built at creation, sometimes updated | `Source/Screens/Infobar.c` around 300-336, `Source/System/Window.c:104` |
| Terrain supertiles | Built as the camera streams them in. No normals, no colours; prelit and textured. | `Source/Terrain/Terrain.c` |

**Consequences**
- `MOVertexArrayData` has no dirty or version field, and many places write the arrays
  directly. A safe first step for output parity is to **stream every draw's arrays into a
  ring or orphaned buffer**. That moves the same data the driver copies today. Then move
  meshes known to be static into their own buffers.
- Skinned meshes are the case where a naive "update one VBO, draw, update it again"
  approach causes implicit synchronisation stalls. They need streaming. GPU skinning is
  possible later but out of scope.
- Indices are uint32 (`GL_UNSIGNED_INT` is core in ES 3.0) and also client-side, so they
  need element buffers too.

**Immediate-mode sites in production code** (all `GL_QUADS`, which ES doesn't have):
- `MO_DrawPicture`, `MetaObjects.c:817`
- `Atlas_ImmediateDraw`, `Atlas.c:821` (every sprite and HUD glyph quad)
- `Source/3D/Pillarbox.c:85`, `:98`, `:152`, `:165`
- lens flare, `Source/3D/Camera.c:198`
- skid marks, `Source/Player/SkidMarks.c:284`
- shadows, `Source/System/Objects2.c:465`
- UI background, `Source/Screens/UIEffects.c:697`

Plus the mobile-only terrain `GL_TRIANGLES` at `Terrain.c:880`. Debug-only immediate
mode: `Objects.c` around 873-940, `Atlas.c:756`/`:779` and `Input.c:1567` onwards.

---

## 5. Textures

**One upload path:** `OGL_TextureMap_Load` (`OGL_Support.c:897`). Its sources:

- **Image files:** `OGL_TextureMap_LoadImageFile` (`:1008`), via stb_image, always RGBA8.
  Arbitrary, often non-power-of-two sizes.
- **BG3D materials** (`bg3d.c` around 850):
  - source `GL_RGB`, `GL_BGR`, `GL_RGBA` or `GL_BGRA`, always `GL_UNSIGNED_BYTE`
  - destination `GL_RGB`, `GL_RGBA`, `GL_RGB8`, `GL_RGBA8`, `GL_RGB5` or `GL_RGB5_A1`
    (the accepted set is in `Source/3D/BG3DValidation.c`)
  - `bg3d.c:445` forces the destination to `GL_RGB` for RGB sources (a driver
    workaround, GitHub issue 11)
- **Terrain supertiles:** `GL_BGRA` + `GL_UNSIGNED_SHORT_1_5_5_5_REV` with destination
  `GL_RGB` (`Source/System/File.c:1508`, and `:1641` for `HQ_TERRAIN`), after an
  endian swap.

**The asset format carries GL enum values.** `BG3DTextureHeader.srcPixelFormat` and
`dstPixelFormat` are raw GL enums read from files. A port has to keep accepting those
values and map them to something ES 3.0 can use.

**Not valid in ES 3.0 core:**
- `GL_BGRA` and `GL_BGR` source formats. BGRA8888 exists only as an EXT/APPLE extension;
  BGR has nothing.
- the `GL_UNSIGNED_SHORT_1_5_5_5_REV` type
- the `GL_RGB5` internal format
- unsized internal formats paired with non-matching types

Usable targets are sized formats such as `RGBA8`, `RGB8`, `RGB5_A1` (from `RGBA` +
`UNSIGNED_SHORT_5_5_5_1` or `UNSIGNED_BYTE`) and `RGB565`.

**Hidden semantic: blend versus alpha test.** `MO_DrawMaterial` turns blending on only
when `pixelDstFormat == GL_RGBA` (`MetaObjects.c:685`), when the diffuse alpha is below 1,
or with `ALWAYSBLEND`. So `GL_RGB5_A1` materials are drawn *alpha-tested, not blended*.
Remapping internal formats (to `GL_RGBA8`, say) must keep this decision separate, or
large parts of the scene change how they composite.

**Mobile skips gamma correction on terrain.** On mobile, the 1555 terrain texels are
repacked to 5551 and the format becomes `RGBA` *before* the gamma step (`:921-981`).
`OGL_FixTextureGamma` has no case for `RGBA` + `UNSIGNED_SHORT_5_5_5_1`, so it logs
"Gamma correction not supported" once and leaves the texels alone. Desktop corrects them.
Mobile terrain is therefore darker than desktop.

**Other notes**
- **Non-power-of-two textures with `REPEAT`:** the UI background (`UIEffects.c:697`, UVs
  above 1 on a non-power-of-two image) relies on it. ES 3.0 supports this fully; ES 2.0
  didn't. This is one concrete reason the target should be 3.0 rather than 2.0.
- **Wrap mode churn:** wrap mode is set on whatever texture is bound at every material
  draw, which mutates per-texture state constantly. ES 3.0 sampler objects are the
  natural replacement.
- **Mipmaps:** there are none. `glGenerateMipmap` would make distant textures look
  smoother. Treat it as an optional improvement after output matches, not part of the
  port.

---

## 6. Where mobile renders differently today (gl4es workarounds)

These are the strongest leads for the "slightly buggy on Android and iOS" behaviour the
owner reported. That link is inferred; no device testing was done.

1. **Terrain draws through a leftover diagnostic path** (`Terrain.c:825-917`, commented
   "gl4es workaround: Camera Relative Rendering" and "DIAGNOSTIC MODE"):
   - every terrain triangle goes through immediate mode every frame, with camera-relative
     positions
   - culling, alpha test and blending are switched off, and the colour is forced to white
   - afterwards it unconditionally re-enables `CULL_FACE`, `GL_LIGHTING` and
     `ALPHA_TEST`. The `GL_LIGHTING` call bypasses `OGL_EnableLighting`, so the
     `gMyState_Lighting` shadow flag and real GL state can disagree for the rest of the
     frame.

   Desktop draws terrain with `MO_DrawGeometry_VertexArray` (`:919`). The mobile path also
   costs a lot of CPU (several calls per vertex), which matters for a 120 Hz frame budget.
2. **Alpha test** starts at `GREATER 0.5` on mobile and gets reset mid-frame to
   `NOTEQUAL 0` (§3). Cut-out edges can change depending on what drew earlier.
3. **Terrain textures skip gamma correction** on mobile (§5).
4. **Fog mode** is set with `glFogf` instead of `glFogi`. Harmless, since fog is never
   enabled.
5. **gl4es is built with `-ffast-math`** (see `docs/WIFI-NETCODE-CMR7.md:1248`). That
   affects rendering only, not the simulation.

The camera-relative terrain trick suggests a precision problem somewhere in the gl4es
path. In ES 3.0 vertex shaders `highp` is the default and required. Whether
camera-relative rendering is still needed should be checked (terrain world-coordinate
range versus float precision), not assumed either way.

---

## 7. ES 3.0 gaps, entry point by entry point

| Used today | ES 3.0 core | Replacement |
|---|---|---|
| `glBegin`/`glEnd`, `glVertex*`, `glTexCoord2f`, `glColor*`, `glNormal3f` | Not available | Small batch helper writing into a streaming buffer; quads become indexed triangles |
| `GL_QUADS` | Not available | Two triangles per quad |
| `GL_LINE_LOOP`, `GL_LINES` | Available | Debug only; can stay |
| `glVertexPointer`/`glNormalPointer`/`glColorPointer`/`glTexCoordPointer`, `glEnable`/`DisableClientState` | Not available (fixed-function attributes) | `glVertexAttribPointer` with buffers and a VAO |
| Client-side arrays | Only with VAO 0; forbidden in desktop core | Buffer objects |
| `glDrawElements` with `GL_UNSIGNED_INT` | Available | Element buffer instead of a client pointer |
| `glMatrixMode`, `glLoadIdentity`, `glLoadMatrixf`, `glMultMatrixf`, `glPush`/`PopMatrix`, `glTranslatef`, `glScalef`, `glRotatef`, `glOrtho` | Not available | CPU matrix stack (3DMath.c helpers) plus uniforms |
| `glLightfv`, `glLightModelfv`, `glMaterialfv`, `glColorMaterial`, `GL_LIGHTING`, `GL_LIGHTi`, `GL_NORMALIZE`, `GL_RESCALE_NORMAL` | Not available | Vertex shader |
| `glAlphaFunc`, `GL_ALPHA_TEST` | Not available | `discard` in the fragment shader |
| `glFog*`, `GL_FOG`, `GL_FOG_HINT` | Not available | Drop (unused) or a shader term |
| `glTexEnvi(GL_MODULATE)`, `glEnable(GL_TEXTURE_2D)` | Not available | Fragment shader; a "textured" uniform or permutation |
| `glIsEnabled` for fixed-function enables, `glGetFloatv(GL_CURRENT_COLOR)` | Not available | Shadow render state |
| `glPolygonMode` | Not available (extension only on some implementations) | Drop, or an edge-line debug draw |
| `glHint(GL_CLIP_VOLUME_CLIPPING_HINT_EXT)` | Not available | Already compiled out |
| `GL_BGRA`/`GL_BGR` uploads, `GL_UNSIGNED_SHORT_1_5_5_5_REV`, `GL_RGB5`, unsized formats | Not available (or extension only) | Convert on the CPU at load to sized formats (§5) |
| `glEnable`/`glDisable` of `BLEND`, `DEPTH_TEST`, `CULL_FACE`, `DITHER`; `glBlendFunc`, `glDepthMask`, `glCullFace`, `glFrontFace`, `glViewport`, `glClear`, `glClearColor`, `glColorMask`, `glPixelStorei(UNPACK_ALIGNMENT)`, `glTexParameteri`, `glBindTexture`, `glGenTextures`, `glDeleteTextures`, `glTexImage2D`, `glGetIntegerv(MAX_TEXTURE_SIZE)`, `glGetString(VERSION/RENDERER)` | Available | Keep. `glGetString` is shown on an about screen, `MiscScreens.c:1062` |
| `glLockArraysEXT`/`glUnlockArraysEXT` | Not available | Already commented out (`MetaObjects.c:642`) |

---

## 8. Platform requirements for one ES 3.0-style renderer

### iOS
- **ANGLE on Metal, ES 3.0 context.** This is the ProMotion path. Apple's own OpenGL ES
  would also run an ES 3.0 renderer, but by the owner's experience it stays at 60 fps even
  when the screen reports 120.
- **Device support:** the deployment target is 13.0, and every iOS 13 device supports
  ES 3.0 and Metal.

### tvOS
- Every Apple TV that runs tvOS 13 supports ES 3.0 through Apple's OpenGL ES.
- **Whether ANGLE builds for tvOS is unverified.** There's no ProMotion on Apple TV, so
  Apple's OpenGL ES is a reasonable fallback.

### Android
- **API level:** `minSdkVersion 24` is fine for ES 3.0.
- **Manifest change:** it declares `glEsVersion 0x00020000`
  (`AndroidBuild/app/src/main/AndroidManifest.xml:12`), which would become `0x00030000`.
- **This drops ES 2.0-only GPUs** (old Mali-400-class devices). That's a product
  decision.

### macOS
- **Context types:** Apple's OpenGL offers legacy 2.1 or core 3.2–4.1, nothing in
  between. ES 3.0-style code needs a 3.2+ core context (GLSL 1.50–4.10), or ANGLE on
  Metal.
- **No direct ES shaders:** there's no `ARB_ES3_compatibility`, which needs 4.3, so
  `#version 300 es` shaders can't be fed to it directly.
- **Deprecation:** desktop OpenGL is deprecated on macOS.

### Windows
- **Function loader required:** `opengl32.dll` exports only GL 1.1 entry points. Either a
  loader built on `SDL_GL_GetProcAddress` or a generated one.
- **Context options:** a 3.3 core context is widely available. ES contexts on Windows
  come only through ANGLE or some vendor drivers.

### Linux
- **Driver support:** Mesa offers both 4.x core and ES 3.x through EGL.
- **CI can test the ES path headlessly:** the smoke tests run on llvmpipe (SDL
  `offscreen` driver plus `LIBGL_ALWAYS_SOFTWARE`, `Tests/StartupSmokeTests.py:18-20`),
  which supports GL 4.5 core and ES 3.2.
- **Packaging:** deb/rpm/flatpak builds and system-SDL builds favour native GL here, so
  no ANGLE needs to be shipped on Linux.

### Desktop options (trade-offs, not a prescription)
- **A. One GLSL ES 3.00 source with a small preamble.** Desktop uses GL 3.3 core on
  Windows and Linux and 4.1 core on macOS, swapping the `#version` line and precision
  qualifiers. Nothing new to ship. Two dialects to keep in step.
- **B. ES 3.0 everywhere.** ANGLE on macOS and Windows, Mesa EGL on Linux. One dialect and
  the strictest validation, but more binaries to ship on desktop.
- **C. ANGLE on every Apple platform, native core GL on Windows and Linux.** The Mac then
  runs the same backend as iOS, which gives a fast development loop for the iOS path
  without a device.

---

## 9. Recommendations

These are findings turned into suggestions. Each one leaves room for judgement.

- **Keep the public `OGL_*` and `MO_*` API and replace the internals.** Outside
  `Source/3D/`, most call sites only need: the nine immediate-mode sites, a handful of
  `glEnable`/`glDisable` toggles routed through the shadow state, and nothing for blend
  enums (already valid).
- **Shadow render state.** A small struct owned by `OGL_Support.c` holding lighting,
  texturing, alpha mode and reference, blend on/off and factors, depth test and mask,
  cull, current colour, projection type and normalize. `OGL_PushState`/`OGL_PopState`
  copy it, and it's applied lazily at draw time. That removes every query in the hot path
  and stops gl4es-style state drift.
- **Shaders.** One program with a few uniforms (lit, textured, alpha mode), or a handful
  of permutations. Keep lighting per-vertex to match today's Gouraud look. No fog to
  start with.
- **Geometry.** Stream everything first, then add static buffers for immutable BG3D
  meshes. Skinned meshes, particles, fences and water stay streamed.
- **Immediate mode.** A tiny quad-batch helper covers the nine production sites. Quads
  become indexed triangles.
- **Textures.** Convert at upload to sized formats. Keep CPU gamma for output parity.
  Keep the blend-versus-alpha-test decision independent of the internal format. Use
  sampler objects for wrap and filter.
- **Parity target.** Desktop fixed-function output is the reference. Mobile should
  converge on it, which fixes §6.
- **Verification.**
  - **Frame diffs:** add a frame-capture hook (`glReadPixels` after a deterministic smoke
    run; `--smoke-fixed-fps`, `--smoke-seed` and `--smoke-test-frames` already exist) and
    compare the old desktop renderer with the new one on llvmpipe.
  - **API validation:** run with `KHR_debug` output and ANGLE's validation enabled.
  - **GPU capture:** use Xcode's GPU frame capture on Apple platforms (it works through
    ANGLE's Metal backend) and RenderDoc elsewhere.
- **Order relative to the ProMotion work.** gl4es running on ANGLE is an untested
  combination, and ANGLE validates strictly, so some gl4es output may be rejected. If
  ANGLE plus gl4es works quickly, it's a cheap proof of 120 Hz. If it doesn't, the port
  is the way through rather than debugging gl4es.
- **120 Hz budget (8.3 ms).** Today's costs that the port removes: per-draw client-array
  copies, per-vertex immediate-mode terrain on mobile, and `glGet*` queries on every
  push/pop.

---

## 10. Risks and open questions

- **Camera-relative terrain on mobile:** is it still needed with ES 3.0 shaders? (§6)
- **Normal length:** are BG3D and skinned normals unit length? This affects `GL_NORMALIZE`
  parity. (§3)
- **Matrix order:** the `OGLMatrix4x4_Multiply` operand order versus `glMultMatrixf`.
  (§3)
- **Android context loss:** check how 3.2.0 handles EGL context loss when backgrounded.
  The port adds buffers and programs that would also need recreating.
- **ANGLE on tvOS:** does it build there?
- **Asset coupling:** BG3D files carry GL enums, and new assets would have to keep doing
  so (or the format gets a version bump).
- **Intentional look changes:** unifying the alpha cut-off and correcting mobile terrain
  gamma are fixes, but players will see them.
- **MSAA:** desktop has the retry logic at `Boot.cpp:422-435`. ANGLE needs an EGL config
  with samples, and ES 3.0 multisampled renderbuffers are core if the port ever renders
  off-screen.

---

## Appendix: GL entry-point usage at `04f65c3`

Counted with `grep -rhoE "\bgl[A-Z][A-Za-z0-9]*\(" Source`. These are call sites, not
calls per frame.

- **Highest counts:** `glVertex3f` 81, `glDisable` 48, `glEnable` 44, `glTexCoord2f` 39,
  `glColor4f` 29, `glBegin`/`glEnd` 23 each, `glVertex2f` 19, `glMatrixMode` 15,
  `glTexParameteri` 12, `glColor3f` 12, `glBlendFunc` 9, `glDepthMask` 8,
  `glLoadIdentity` 7, `glIsEnabled` 7, `glGetError` 6.
- **Files with the most call sites:** `OGL_Support.c` 117, `Objects.c` 68,
  `Pillarbox.c` 52, `Input.c` 50 (virtual gamepad, much of it compiled-out debug lines),
  `MetaObjects.c` 36, `Terrain.c` 32, `Atlas.c` 30, `Camera.c` 14, `SkidMarks.c` 11,
  `Objects2.c` 8, `UIEffects.c` 6.

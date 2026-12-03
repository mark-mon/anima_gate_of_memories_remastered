# Anima: Gate of Memories I & II Remastered VR (animavr) - findings

## The game
| | |
|---|---|
| Steam | app 3592140, `E:\SteamLibrary\steamapps\common\Anima Gate of Memories I & II Remastered\Anima Gate of Memories I&II Remaster.exe` |
| Engine | **Unity 6000.0.28f1**, x64, **Mono** scripting (`MonoBleedingEdge\EmbedRuntime\mono-2.0-bdwgc.dll`), built-in render pipeline |
| Graphics | **D3D12 by default** (D3D12 folder, Agility SDK). D3D11 is in the build: `-force-d3d11` works ("Forcing GfxDevice: Direct3D 11"). The mod forces it itself (config `force_d3d11 = 1`, hook on GetCommandLineW/A in DllMain) - no Steam launch option needed |
| Loader | UnityPlayer.dll imports VERSION.dll -> `version.dll` proxy (x64) |
| Colour space | Linear (eye RTs R8G8B8A8_TYPELESS written as sRGB) |
| Two games, one exe | Start scene `switchselectscene` = selector between *Gate of Memories* (left, Bearer & Ergo) and *The Nameless Chronicles* (right). Same Assembly-CSharp, same cameras/UI -> **one mod covers both** |
| UI | NGUI (UICamera, UIOrthoCamera). Several cameras named `Camera` on layer 8 (mask 0x100); no uGUI canvases |
| Post-processing | Cameras carry **Post-Processing Stack v2** (`PostProcessLayer`, Unity.Postprocessing.Runtime): `MainCamera` and `Cutscene camera*` with **TAA** (antialiasingMode 3). PPv1 (`PostProcessingBehaviour`) is compiled into Assembly-CSharp but no object uses it (test 008). No DLSS / FSR / upscaler anywhere (built-in pipeline; NVIDIAModule unused) -> DLSS not applicable |
| Saves | none on the test PC at first; tests 004/005 created one (new game, Normal). Title menu: Enter x4 = Continue into `ciudad inicial prueba` (first town) |

## Scenes and cameras (probe 002, stereo 004/005)
| Scene | Cameras | Mod use |
|---|---|---|
| `intro logos` | `Main Camera` (ortho, mask all), `Camera` (ortho, layer 0) + OnGUI fade (GUI.DrawTexture, cover 1.0) | HUD/menu panel (no world) |
| `switchselectscene` | `Main Camera` (ortho, clear solid), `Camera` (ortho layer 8), more `Camera`s layer 8 (one perspective depth 7) | HUD/menu panel |
| `DEMO MENU` (title hall) | `MainCamera` (fov 45, mask 0x03fffe17), `Ingame Gui` (persp, layer 26, same pose as MainCamera, clear depth, depth 1), `Camera` depth -2 (mask all, skybox, at origin), `Camera` ortho layer 8 | stereo: stack MainCamera + Ingame Gui; HUD: layer-8 cameras |
| `introvideo` | `Main Camera (1)` (ortho), `Camera`s ortho | HUD/menu panel |
| `ciudad inicial prueba` (gameplay) | `MainCamera` + `Ingame Gui` + NGUI `Camera`s | stereo + HUD (portrait, health/mana bars, compass) |
| same, opening cutscene | `Cutscene camera1` (PPv2 TAA) + `Ingame Gui`; MainCamera disabled | stereo (`Cutscene camera*` in world_cameras, 0.3.0) |
| **The Nameless Chronicles** (test 014): `MENU_DLC` (title), `NAMELESS BOSQUE` (first level) | `MainCamera` (depth -3 there) + `Ingame Gui`; cutscenes `Cutscene camera`; these cameras carry BOTH PPv1 (`PostProcessingBehaviour`) and PPv2 (TAA) | same profile works: stereo + HUD, 57-60 fps; PPv1 motion blur / DoF rows appear in the Image page there |

Profile (src/game.h): `world_cameras = MainCamera,Cutscene camera*,Ingame Gui`, `world_mode = stack`,
`hud_cameras = Camera@mask=0x100,Camera@ortho,Main Camera@ortho,Main Camera (1)@ortho`.
New in the kit: **camera qualifiers** after `@` (stereo.cpp NameMatch): `@ortho`, `@persp`, `@mask=0x100` - needed because
every NGUI camera AND a full-mask background camera are all called `Camera`.
Stack rule (0.3.0): a stack whose bottom camera clears only depth/nothing (`Ingame Gui` alone) is not a world view.

## Kit changes needed for Unity 6 Mono (x64)
1. **GC handles are pointers** in Unity 6's Mono: legacy `mono_gchandle_new/get_target/free` take/return uint32 and
   truncate them (crash in gui_capture BeginFrame reading 0xF6C60028, test 003). mono.cpp uses
   `mono_gchandle_*_v2` when exported (log: "mono: GC handles pointer-sized").
2. gui_capture leaked one strong GC handle per OnGUI draw per frame (Handle has no destructor) -> freed in BeginFrame.
3. Unity 6 has two 9-argument `Graphics.DrawTexture` overloads; the first is `(..., Material, int pass)` -> the replay
   passed a Color as a Material (NullReferenceException every frame, 1126 in test 004). Uses the unique 10-argument
   `(..., Color, Material, int pass)` now.
4. x64 in-process output (xrout.cpp) got what XuanSword had only in the x86 host: LumaSharpen in the blit shader (on
   gamma values, sRGB views handled), vrkit_record (private copies of eye/HUD/menu images while recording), menu image
   dump, "Dump all menu pages + settings", game-style menu hooks (loadFonts/drawFrame).
5. Scene changes are always logged (`scene: 'a' -> 'b'`, from the 1 s camera scan), not only with probe.
6. Stats line has `vram used/budget MB` (DXGI QueryVideoMemoryInfo on the headset adapter).

## Post-processing in the eyes (src/unity/ppv1.cpp: PPv1 + PPv2)
- PPv2 (what the game uses): `PostProcessLayer.antialiasingMode` (+240) is switched for the eye renders only:
  `vr_antialiasing = fxaa` (default) -> 1, `off` -> 0, `taa` unchanged; restored after the eyes, so the desktop keeps
  TAA and its history is fed only by desktop renders. Log: `postfx: post-processing on N objects: 'MainCamera'(v2 TAA)`.
- **PPv2 `OnPreCull` calls `Camera.ResetProjectionMatrix()` every render** (to undo last frame's jitter) and TAA then
  sets a jittered SYMMETRIC projection from fieldOfView/aspect. Both would replace the eye's asymmetric projection
  (invisible on the null headset's symmetric FOV, wrong on real headsets). The managed `OnPreCull` of both stacks is
  hooked (MinHook on the JIT code); during an eye render the eye projection is put back right after it
  (`stats ... eye proj kept N` = 2 per frame).
- PPv1 TAA replaces the camera projection with a jittered symmetric one from fieldOfView/aspect (overrides the eye's
  asymmetric frustum) and keeps one history per camera (L, R and desktop feed each other: the desktop showed strong
  ghost halos in test 005). Motion blur uses the same per-camera previous matrices.
- During the eye renders only: `vr_antialiasing = fxaa` (default; the stack's own FXAA via AntialiasingModel.settings
  method 0) | `taa` | `off`; `vr_motion_blur = 0`; `vr_depth_of_field = 1`. Restored after the eyes, so the desktop keeps
  the game's settings and its TAA history is only fed by desktop renders.
- Field offsets (Mono): PostProcessingBehaviour.profile +32, Profile.antialiasing +40, depthOfField +64, motionBlur +72.

## Results
- 004: title hall in native stereo (MainCamera + Ingame Gui stack), parallax verified (L/R mean abs diff 6.9), upright,
  colours right; selector, logo and intro captions on the HUD/menu panel.
- 005: first town in stereo + HUD layer (portrait, bars, compass). RTX 5070, null HMD 2748x2880 per eye: 52 game fps,
  GPU stereo 16 ms. Themed menu, menu image, all-pages dump (5 images + menu_settings.txt), 30 s recording (H.264
  3040x1600, 1857 frames, csv rows = frames, HUD overlay) all verified.
- Stalls (005-008): 10-29 s freezes. Two causes found: (a) the test-trigger `_wfopen` on the game thread (moved to a
  background thread); (b) Unity's render thread blocked in our `IDXGIKeyedMutex::AcquireSync(0, 0)` inside the NVIDIA
  driver (007) -> CPU-side slot ownership (FREE / READY / GAME / XR with compare-and-swap) so a keyed mutex is only
  acquired when nobody holds it; acquires > 20 ms are logged (009: one of 30 ms). The remaining one (008) happened
  when MainCamera came back after the opening cutscene, which was not rendered for the eyes then (stack = Ingame Gui
  only); with the cutscene camera rendered (009) and in the no-VR control (010) there was none. VRAM is not the cause
  (3.0-3.7 GB of 11.2 GB, logged with the stats).
- 009: opening cutscene in stereo; foveated rendering Medium: GPU stereo 16.1 -> 14.5 ms, 52 -> 56 fps at 2748x2880.
- 011: 10 min soak in the town with 0.3.0: no freezes, no slow keyed-mutex acquires, 47-48 fps walking.
- 014 (The Nameless Chronicles, first run): three 10-25 s freezes at scene loads (selector -> MENU_DLC took ~90 s,
  MENU_DLC -> NAMELESS BOSQUE, one during its opening cutscene). Stacks: game main thread inside UnityPlayer called from
  game scripts, render thread idle waiting for commands, nothing in mod code -> the game's own synchronous loading
  (first run of that game with D3D11 shaders). The XR thread kept submitting the last frame (1558 / 1954 headset frames
  in those 10 s windows), so the headset view stays responsive.
- Selector input: wait ~10 s after 'switchselectscene' before Right/Enter (it fades in; earlier keys are ignored).
  In VR the selector renders only to the HUD panel: the desktop window is black there.

## 1.0rc1 (2026-12-03)
- User report on 0.3.4: "working great" - the per-eye fire / magic difference is gone in the real headset. The fix that
  landed with it was moving the camera Transform to each eye during its render (eye_transform = 1, default).
- Public repository: github.com/mark-mon/anima_gate_of_memories_remastered, GPL-3.0-or-later.
- Watchdog made hitches much longer: on a >10 s main-thread stall it suspended the threads to walk their stacks, and
  GetThreadContext came back only after 10-100 s (empty stacks) - the game stayed frozen until the dump ended
  ("running again" always ~0.5 s after the dump; test 024: 5 freezes in 3 min, one 103 s). Stack capture is now
  opt-in (`watchdog_stacks = 1`); the hang / recovery lines are still logged. Test 025 (public 1.0rc1 build): one
  12 s hitch in the town's opening cutscene (the game's own, seen since test 015), 52-60 fps, no exceptions.
  The user's real-headset log had no hitches at all.

## 0.3.4: test method fixed - replay the user's real headset; camera Transform moved per eye
- User (rightly): the test PC's null headset is not a valid stand-in. It sits frozen exactly on the game camera with
  perfect symmetric 90 deg lenses; my "canted / wide / head turned / head moved" settings (tests 019-022) were guesses
  about the user's headset, and none reproduced the per-eye fire difference.
- Fix to the method: while "Record 30 sec video" runs, the mod writes every located view pair (raw runtime pose + fov,
  both eyes, display time) to animavr_recordings\headset_poses_<n>.csv. On the test PC `debug_pose_replay = <csv>`
  feeds those views to the renderer in a loop (positions relative to the first frame) -> the exact eye geometry and
  head motion of the user's headset (test 023: 1795 frames logged in 30 s, replay loaded).
- Real defect found while looking: eye renders moved only the view matrix, never the camera Transform. Anything
  taken from the Transform (particle billboards / sorting, camera-facing scripts, OnPreRender scripts, shader camera
  position) used the game camera's pose for both eyes - identical to the eyes on the frozen null headset, not on a
  real one. 0.3.4 puts the Transform at each eye during its render and restores it (`eye_transform = 1`). Test 022: no visible change on the test PC (as expected there), no exceptions.

## 0.3.3: fires / magic different per eye (user, real headset) - not reproduced yet; Debug page cut down
- User dump (3980x3424, 0.3.2): after aligning the eyes on the background (phase correlation, ~412 px), a burst fire
  in front of crates is large in the left eye and small / behind the wall in the right. Same atlas = same frame.
- Not reproduced on the test PC with: 10x eye separation (world_scale 10, test 018), emulated canted wide headset
  (debug_eye_cant 10, debug_eye_fov 62,48,52,52, test 019), head turned 45 deg (test 020), magic casts
  (skill1 = E = pad B, test 021). Fires and the blue magic match in both eyes in all of them.
- Ruled out: named GrabPass reuse (grabfix: hooks Unity's ClearGrabPasses UnityPlayer+0x610380 by signature, count
  global +0x1e87530; it never found a stale grab -> "grabs cleared 0"; left in, harmless).
- Candidates left: particle culling pause/resume per camera (0.3.3 sets every ParticleSystem to AlwaysSimulate,
  `particles_always_simulate = 1`; 113 of 144 systems in the town were not), FXMaker NcParticleSystem per-render
  SetParticles scaling (OnPreRender/OnPostRender via NsRenderManager), real-headset-only timing.
- Debug page: only "Record 30 sec video" (closes menu, H.264 1600 px/eye 25 Mbit/s with HUD, reopens menu; test
  018 verified 1789 frames 29.8 s) and "Save headset images". Menu style / perf log / page dump: config only.

## 0.3.2: crash after the town's opening cutscene + fires different per eye
- Crash (user log): the game's PostProcessLayer.OnPreCull -> BuildCommandBuffers -> UpdateVolumeSystem threw
  KeyNotFoundException 'UTS_SobelColorEdgeDetection' (a game bug, harmless on its own). Our native MinHook detour on
  that JIT-compiled managed method sat between the throw and Mono's handler; Mono cannot unwind through a native
  frame -> access violation in UnityPlayer. Rule: NEVER put a native detour on a managed (JIT) method that can throw.
  Fix: hook the icall Camera.ResetProjectionMatrix_Injected instead (what PPv2 calls to wipe our eye projection);
  while an eye renders it is skipped. Test 016: no crash past the cutscene; 32 KeyNotFound + 64 HBAO
  NullReference exceptions are logged around the cutscene -> control switch and handled by the game (also without VR).
- Fires per eye: on the test PC (null driver, parallel eyes) full-res crops of the braziers are identical left/right.
  The user's headset (SteamVR lighthouse, 3980x3424 per eye) is most likely canted (Pimax-style): each eye camera
  then looks in a different direction, so camera-facing sprites (fire, smoke), reflections and screen-space effects
  differ between the eyes. 0.3.2 adds `parallel_projections = 1` (View page, live): both eyes look along the head's
  forward axis with the frustum widened to contain the canted eye's; the runtime reprojects. Log line
  "xr: eyes are canted X deg" tells which headset type it is. No effect on parallel headsets.

## LumaSharpen (0.3.1)
- In the x64 blit (xrout.cpp kBlitHlsl), eyes only, on gamma values; default `luma_sharpen = 0.5` (FXAA in the eyes
  softens a little). Image page, live.
- F11 now also writes `<prefix>_dump_<n>_left_out.bmp` = the left eye exactly as submitted (after sharpen / flip);
  the other dump files are the pre-blit atlas. Test 015 (same spot, menu-driven change): edge metric 4.18 at 0 ->
  5.83 at 1.0, mean brightness unchanged (56.2 / 56.0).
- 015 also had a 10 s freeze ~23 s into the town's opening cutscene: game main thread in UnityPlayer from scripts,
  render thread idle, XR thread kept submitting (1191 headset frames) - the game's own loading, like 014.

## Foveated rendering (src/vr/vrs.cpp, port of Divine Force's NVAPI VRS)
- Hooks OMSetRenderTargets / ...AndUnorderedAccessViews (vtable 33/34) on Unity's immediate context (detours ignore
  other contexts: the XR device shares the driver vtable). Render-thread plugin events from stereo.cpp mark which eye
  is being rendered (0 / 1, 2 = done). Scene pass = RT0 at the eye size with a depth buffer -> that eye's pattern
  (centre = optical axis from the eye's FOV tangents; Unity's RTs are upside down, so the pattern's rows are flipped).
- Config `foveation = off | fixed`, `foveation_strength`, `foveation_inner / _outer`; Display page. Default off.
  Eye-tracked (gaze) foveation is not implemented here (no XR_EXT_eye_gaze_interaction in the Unity kit's xrout yet).

## Menu theme (src/vr/anima_theme.cpp)
Imitates the game's menus (title / new game / save slots): every entry on a black ink-brush band with ragged dry-brush
ends over a dim amber-lit hall, ivory condensed small-caps serif, selected entry in ember orange (234,98,58) with no box,
grey rounded key caps + the word in the serif ("SPACE Select", "ESC Back"), a violet-glow "ANIMA" title with simple wing
strokes (evokes the logo, not copied). Colours: panel (40,29,15)->(9,7,5), text (238,232,220), dim (152,142,126),
amber (214,150,62), ink (3,3,3,236), key caps (92,92,92).
Fonts (embedded, SIL OFL, licences shipped): **AVR Condensed SC** = Alegreya SC Bold/Medium condensed to 80/82 % width
(fontTools, renamed modified version) - matches the game's condensed small caps; **EB Garamond** for help text (the
game's captions are a Garamond). `menu_game_style = 0` = plain vrkit panel.


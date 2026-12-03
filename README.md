# Anima: Gate of Memories I & II Remastered — native VR mod (animavr)

Native OpenXR (SteamVR) VR for **both** games in the Remastered collection (*Gate of Memories* and *The Nameless
Chronicles* share one executable): true per-eye stereo rendered by the game, head tracking, the HUD on its own panel,
the game's menus / movies on a large panel, an in-headset settings menu in the game's style, foveated rendering and a
headset video recorder.

## Install
1. Copy `version.dll` next to `Anima Gate of Memories I&II Remaster.exe`
   (`...\steamapps\common\Anima Gate of Memories I & II Remastered\`).
2. Start SteamVR, then the game from Steam. No launch options are needed: the mod starts the game in Direct3D 11
   (it defaults to Direct3D 12, which the VR output cannot use). `force_d3d11 = 0` in config.txt turns that off.
3. A commented `config.txt` is written next to the exe on the first run; the log is `animavr.log`.

Uninstall: delete `version.dll` (and `config.txt`, `animavr.log`, `animavr_recordings\` if you like).

## Keys / controls
| | |
|---|---|
| Settings menu | hold **L3 + R3** (both stick clicks) or press **Insert**. LB / RB page, d-pad select / change, A change / run, Y default, B close |
| F9 | recenter the view |
| F10 | HUD panel on / off |
| F11 | save the headset images (`animavr_dump_<n>_left/right/hud.bmp`) |
| Ctrl+F12 | record / stop a headset video (`animavr_recordings\`) |

## Settings menu pages
- **View**: head tracking, world scale, level horizon, recenter, parallel projections (on: fire / smoke / reflections
  match in both eyes on canted headsets such as Pimax; no effect on others).
- **Display**: resolution preset (performance 70 % … ultra 140 % of the headset's recommended size, custom),
  full-resolution effects, foveated rendering (NVIDIA VRS: off / fixed, strength, radii), frame pacing, 3D world on the
  monitor.
- **Image**: anti-aliasing in the headset (FXAA recommended — the game's TAA is not stereo-safe; the monitor keeps the
  game's own setting), motion blur, depth of field, LumaSharpen.
- **HUD**: HUD / game-menu panel distance, size, height, follow head, separate HUD layer.
- **Debug**: record 30 sec video (for bug reports: closes the menu, records what the headset shows plus a
  `headset_poses_<n>.csv`, reopens the menu), save headset images.

## Notes
- The settings panel imitates the game's own menus (ink-brush bands, ivory small caps, ember-orange selection). Fonts:
  *AVR Condensed SC* — Alegreya SC (© The Alegreya Project Authors) condensed to 80–82 % width, and *EB Garamond*
  (© The EB Garamond Project Authors), both under the SIL Open Font License 1.1 (`OFL-AlegreyaSC.txt`,
  `OFL-EBGaramond.txt`). No game fonts or artwork are included. `menu_game_style = 0` gives the plain panel.
- The game has no DLSS / FSR (Unity built-in pipeline): use a resolution preset, FXAA and optionally LumaSharpen /
  foveated rendering for performance and sharpness.
- Cutscenes render in stereo (their cameras are `Cutscene camera*`); logos, the game-select screen and pre-rendered
  videos are shown on the large panel.

## Reporting problems
Open an issue with `animavr.log` (and `config.txt` if you changed settings). For anything visual, use
**Debug → Record 30 sec video** and attach the `.mp4` and `headset_poses_<n>.csv` from `animavr_recordings\`.

## Source, building, license
Source: https://github.com/mark-mon/anima_gate_of_memories_remastered — see `BUILDING.md`.
animavr is free software under the **GNU General Public License v3.0 or later** (`LICENSE`); third-party parts and
their licenses are listed in `THIRD_PARTY_NOTICES.md`. Unofficial fan mod, not affiliated with the game's developers
or publishers; the game is required.

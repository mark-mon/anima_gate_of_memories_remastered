# Building animavr

The mod is one 64-bit DLL, `version.dll` (a proxy for the system `version.dll` that Unity's player loads). It is
cross-compiled with clang-cl and lld-link against the MSVC C++ runtime and the Windows SDK.

## Requirements
- Linux or WSL with `bash`, `python3` and `pip`
- clang-cl / lld from the `ziglang` pip package (tested with zig 0.17 = clang 22):
  `pip install ziglang==0.17.0`
- The MSVC STL/CRT and a Windows 10/11 SDK (tested with SDK 10.0.28000), arranged as described at the top of
  `tools/winclang.sh`. One way to get them without Visual Studio is
  [xwin](https://github.com/Jake-Shadle/xwin) (`xwin splat`), then move the folders into that layout. Linux file
  systems are case-sensitive and the SDK headers include each other with mixed case, so lower-case aliases (symlinks)
  are usually needed. Using these files means accepting Microsoft's license terms.

## Build
```sh
export TC=/path/to/msvc_and_sdk
./build.sh
```
Output: `dist/x64/version.dll`, plus `build/x64/version.pdb` and `version.map` for symbolising crash offsets in
`animavr.log`.

## Layout
| Path | What |
|---|---|
| `src/main.cpp`, `src/loader/` | DLL entry, `version.dll` forwarding, D3D11 switch (`-force-d3d11`) |
| `src/game.h` | game profile: exe name, camera names, version |
| `src/unity/` | Mono / IL2CPP runtime access, Unity bindings, post-processing control, particle and grab-pass fixes |
| `src/vr/stereo.cpp` | per-eye rendering of the game's cameras, settings registration |
| `src/vr/xrout.cpp` | OpenXR session, swapchains, compositing, LumaSharpen, dumps, headset pose log |
| `src/vr/vrs.cpp` | fixed foveated rendering (NVIDIA VRS through NVAPI) |
| `src/vr/anima_theme.cpp` | settings-menu look in the style of the game's menus |
| `vrkit/` | in-headset settings menu (Dear ImGui) and headset video recorder |
| `third_party/` | MinHook, Khronos OpenXR headers + static loader |
| `docs/TECHNICAL_NOTES.md` | engine findings, cameras, every fix and why |

## Reproducing a user's headset
"Debug → Record 30 sec video" also writes `animavr_recordings\headset_poses_<n>.csv` (both eyes' poses and fields of
view for every frame). With `debug_pose_replay = <path to that csv>` in `config.txt`, the mod renders with those
poses instead of the live headset (looped), so another PC sees exactly the user's eye geometry and head motion.

#!/bin/bash
# Cross-builds Unity VR (shared mod for Unity IL2CPP + Mono games) on Linux: clang-cl (zig 0.17 / clang 22) + lld-link against MSVC STL + Windows SDK 10.0.28000.
# Toolchain: see BUILDING.md (zig/clang-cl + lld-link, MSVC STL/CRT + Windows SDK in $TC).
#   dist/x64/version.dll   the mod (x64). Copy next to the game exe; the game profile comes from the exe name (src/game.h).
set -e
cd "$(dirname "$0")"
B="$(dirname "$0")/tools/winclang.sh"
mkdir -p build/x64 dist/x64
CFLAGS="/O2 /Zi /W3 /Isrc /Ivrkit /Ivrkit/third_party/imgui /Ithird_party/minhook/include /Ithird_party/openxr/include -D_CRT_SECURE_NO_WARNINGS -DWIN32_LEAN_AND_MEAN -DNOMINMAX \
 -Wno-unused-function -Wno-missing-field-initializers -Wno-unknown-pragmas -Wno-sign-compare -Wno-unused-variable \
 -Wno-unused-command-line-argument"
SRC="src/main.cpp src/loader/version_proxy.cpp src/common/log.cpp src/common/config.cpp src/common/watchdog.cpp \
 src/unity/il2cpp.cpp src/unity/mono.cpp src/unity/unity.cpp src/unity/probe.cpp src/unity/legacy_events.cpp src/unity/gui_capture.cpp src/unity/ppv1.cpp src/unity/grabfix.cpp src/unity/particles.cpp \
 src/vr/stereo.cpp src/vr/overlay.cpp src/vr/xrout.cpp src/vr/perf.cpp \
 vrkit/vrkit_options.cpp vrkit/vrkit_menu.cpp vrkit/vrkit_menu_core.cpp vrkit/vrkit_input.cpp \
 vrkit/vrkit_record.cpp vrkit/vrkit_record_d3d11.cpp vrkit/vrkit_record_menu.cpp src/vr/anima_theme.cpp src/vr/anima_font_data.cpp src/vr/menu_dump.cpp src/vr/vrs.cpp \
 vrkit/third_party/imgui/imgui.cpp vrkit/third_party/imgui/imgui_draw.cpp vrkit/third_party/imgui/imgui_tables.cpp \
 vrkit/third_party/imgui/imgui_widgets.cpp vrkit/third_party/imgui/imgui_impl_dx11.cpp \
 third_party/minhook/src/buffer.c third_party/minhook/src/hook.c third_party/minhook/src/trampoline.c \
 third_party/minhook/src/hde/hde64.c"
$B x64 dist/x64/version.dll $CFLAGS /LD /Fobuild/x64/ /Fdbuild/x64/version.pdb $SRC \
   /link /DEF:src/loader/version.def /DEBUG /PDB:build/x64/version.pdb /MAP:build/x64/version.map third_party/openxr/lib/openxr_loader_static.lib \
   user32.lib advapi32.lib d3d11.lib dxgi.lib dxguid.lib d3dcompiler.lib shlwapi.lib pathcch.lib ole32.lib shell32.lib oleaut32.lib mfplat.lib mfuuid.lib mfreadwrite.lib
rm -f dist/x64/version.lib dist/x64/version.exp
ls -la dist/x64

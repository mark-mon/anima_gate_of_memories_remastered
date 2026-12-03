#!/bin/bash
# clang-cl (from the `ziglang` pip package) + lld-link cross compiler for Windows targets, run on Linux / WSL.
# usage: winclang.sh x64 out.dll [clang-cl args...] [/link linker args...]
# $TC must hold the MSVC CRT/STL and the Windows SDK in this layout (e.g. assembled with xwin, see BUILDING.md):
#   $TC/include                         MSVC STL / CRT headers
#   $TC/lib/x64                         MSVC CRT libs
#   $TC/Include/<SDK>/{ucrt,um,shared}  Windows SDK headers
#   $TC/Lib/<SDK>/{ucrt,um}/x64         Windows SDK libs
set -e
: "${TC:?set TC to the MSVC + Windows SDK folder (see BUILDING.md)}"
SDK=${WINSDK_VERSION:-$(ls "$TC/Include" | sort -V | tail -1)}
ARCH=$1; OUT=$2; shift 2
Z=$(python3 -c "import ziglang,os;print(os.path.dirname(ziglang.__file__))")
if [ "$ARCH" = x64 ]; then TGT=x86_64-pc-windows-msvc; LA=x64; else TGT=i686-pc-windows-msvc; LA=x86; fi
INC="/imsvc $TC/include /imsvc $TC/Include/$SDK/ucrt /imsvc $TC/Include/$SDK/um /imsvc $TC/Include/$SDK/shared"
LIBP="/libpath:$TC/lib/$LA /libpath:$TC/Lib/$SDK/ucrt/$LA /libpath:$TC/Lib/$SDK/um/$LA"
CARGS=(); LARGS=(); seen=0
for a in "$@"; do if [ "$a" = /link ]; then seen=1; continue; fi; if [ $seen = 1 ]; then LARGS+=("$a"); else CARGS+=("$a"); fi; done
"$Z/zig" clang --driver-mode=cl -resource-dir "$Z/lib" --target=$TGT -fuse-ld=lld /MT /EHsc /std:c++20 -Wno-microsoft-anon-tag $INC "${CARGS[@]}" /Fe$OUT /link $LIBP "${LARGS[@]}"

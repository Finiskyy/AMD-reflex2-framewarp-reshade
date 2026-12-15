#!/usr/bin/env bash
# Linux: cross-compiles the add-on with MinGW-w64 and checks everything that can be checked without Windows:
#   - the core tests (timing, calibration, projection),
#   - the shader, with ReShade's own FX compiler (built from ReShade's source), for HLSL and SPIR-V.
# Needs: git, g++, x86_64-w64-mingw32-g++ (apt install mingw-w64).
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
deps="$here/../deps"
out="$here/build"
mkdir -p "$deps" "$out"

[ -f "$deps/reshade-src/include/reshade.hpp" ] || git clone -q --depth 1 --branch v6.8.0 -c advice.detachedHead=false https://github.com/crosire/reshade.git "$deps/reshade-src"
[ -f "$deps/reshade-shaders/Shaders/ReShade.fxh" ] || git clone -q --depth 1 --branch slim https://github.com/crosire/reshade-shaders.git "$deps/reshade-shaders"
[ -f "$deps/spirv-headers/include/spirv/unified1/spirv.hpp" ] || git clone -q --depth 1 https://github.com/KhronosGroup/SPIRV-Headers.git "$deps/spirv-headers"
if [ ! -f "$deps/imgui/imgui.h" ]; then
	git init -q "$deps/imgui"
	git -C "$deps/imgui" fetch -q --depth 1 https://github.com/ocornut/imgui.git 3912b3d9a9c1b3f17431aebafd86d2f40ee6e59c
	git -C "$deps/imgui" -c advice.detachedHead=false checkout -q FETCH_HEAD
fi

echo "== core tests"
g++ -std=c++20 -Wall -Wextra -O1 "$here/tests/core_tests.cpp" -o "$out/core_tests"
"$out/core_tests"

echo "== shader (ReShade FX compiler)"
src="$deps/reshade-src/source"
if [ ! -x "$out/fxcheck" ]; then
	g++ -std=c++20 -O1 -w -I "$src" -I "$deps/spirv-headers/include/spirv/unified1" -I "$deps/reshade-src/include" "$here/tests/fxcheck.cpp" \
		"$src/effect_lexer.cpp" "$src/effect_preprocessor.cpp" "$src/effect_parser_exp.cpp" "$src/effect_parser_stmt.cpp" \
		"$src/effect_expression.cpp" "$src/effect_symbol_table.cpp" "$src/effect_codegen_hlsl.cpp" "$src/effect_codegen_spirv.cpp" -o "$out/fxcheck"
fi
"$out/fxcheck" "$here/shaders/UniversalFrameWarp.fx" "$deps/reshade-shaders/Shaders"

echo "== extra frames layer shader (glslang's HLSL front end, if installed)"
if command -v glslangValidator >/dev/null; then
	python3 - "$here/src/extra_frames.cpp" "$out/layer.hlsl" <<'PY'
import sys
s = open(sys.argv[1]).read()
a = s.index('static const char *SHADER = R"(') + len('static const char *SHADER = R"(')
open(sys.argv[2], 'w').write(s[a:s.index(')";', a)])
PY
	glslangValidator -D -V -e vs -S vert "$out/layer.hlsl" -o /dev/null >/dev/null
	glslangValidator -D -V -e ps -S frag "$out/layer.hlsl" -o /dev/null >/dev/null
	echo "ok: layer shader"
else
	echo "skipped (apt install glslang-tools)"
fi

echo "== add-on (MinGW-w64)"
# ReShade's headers include <Windows.h>; MinGW's is <windows.h>.
mkdir -p "$out/shim"
echo '#include <windows.h>' > "$out/shim/Windows.h"
# ReShade and Direct3D are built with MSVC, which returns a member function's struct result through a pointer passed
# after `this`; GCC doesn't. WIDL_EXPLICIT_AGGREGATE_RETURNS makes MinGW's Direct3D headers call those COM methods the
# MSVC way (such as ID3D12Device::GetAdapterLuid); src/msvc_abi.h does the same for ReShade's methods.
x86_64-w64-mingw32-g++ -std=c++20 -O2 -g -shared -Wall -Wno-attributes -Wno-unused-parameter -DWIDL_EXPLICIT_AGGREGATE_RETURNS \
	-isystem "$out/shim" -isystem "$deps/reshade-src/include" -isystem "$deps/imgui" \
	-DUFW_BUILD="\"$(git -C "$here" describe --always --dirty 2>/dev/null || echo unknown)\"" \
	"$here/src/universal_warp.cpp" "$here/src/extra_frames.cpp" "$here/src/crash_report.cpp" -o "$out/UniversalFrameWarp.addon64" -static -lpsapi -ld3d11 -ldxgi
# The debug info goes in a file of its own (to turn a crash report's offsets into functions and lines with
# x86_64-w64-mingw32-addr2line -f -C -e UniversalFrameWarp.debug <ImageBase + offset>); the add-on is shipped without.
x86_64-w64-mingw32-objcopy --only-keep-debug "$out/UniversalFrameWarp.addon64" "$out/UniversalFrameWarp.debug"
x86_64-w64-mingw32-objcopy --strip-debug --add-gnu-debuglink="$out/UniversalFrameWarp.debug" "$out/UniversalFrameWarp.addon64"
echo "Built $out/UniversalFrameWarp.addon64"

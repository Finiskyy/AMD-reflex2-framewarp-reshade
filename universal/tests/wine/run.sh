#!/usr/bin/env bash
# Runs the Windows side of the add-on under Wine (after universal/build.sh), with a software GPU:
#   1. the extra frames layer's shader on Wine's D3D11, checked pixel by pixel against warp_core.h;
#   2. the effect's HLSL (as ReShade generates it for D3D11) through D3DCompile, and its warp pass run and checked;
#   3. the real add-on loaded into a stand-in game with a stand-in ReShade (harness.cpp), and again with a stand-in
#      anti-cheat loaded.
# Needs: wine (64-bit), Xvfb, python3, x86_64-w64-mingw32-g++, clang.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
uni="$here/../.."
deps="$uni/../deps"
out="$uni/build/wine"
mkdir -p "$out"
[ -f "$uni/build/UniversalFrameWarp.addon64" ] || { echo "run universal/build.sh first"; exit 1; }

CXX="x86_64-w64-mingw32-g++ -std=c++20 -O1 -Wall -Wno-attributes -Wno-unused-parameter -static"
inc="-isystem $uni/build/shim -isystem $deps/reshade-src/include -isystem $deps/imgui"

echo "== building the Wine tests"
$CXX "$here/layer_test.cpp" -o "$out/layer_test.exe" -ld3d11 -ld3dcompiler
$CXX "$here/hlsl_compile.cpp" -o "$out/hlsl_compile.exe" -ld3dcompiler
$CXX "$here/effect_test.cpp" -o "$out/effect_test.exe" -ld3d11 -ld3dcompiler -ldxguid
python3 "$here/gen_mock.py" "$deps/reshade-src/include" "$out/stub_runtime.h" find_uniform_variable set_uniform_value_float \
	get_uniform_value_float get_uniform_value_int get_uniform_value_bool find_texture_variable find_technique is_key_down \
	is_key_pressed get_screenshot_width_and_height get_device get_hwnd get_api get_back_buffer get_resource_from_view \
	get_resource_desc get_resource_view_desc get_technique_state \
	set_technique_state get_effects_state enumerate_techniques reorder_techniques
src="$deps/reshade-src/source"
# (ReShade's own Dear ImGui function table, compiled as ReShade compiles it.)
$CXX -c -DImTextureID=ImU64 -DRESHADE_API_LIBRARY_EXPORT -DRESHADE_GUI=1 -DRESHADE_ADDON=1 $inc -I "$src" \
	"$src/imgui_function_table_19250.cpp" -o "$out/imgui_table.o"
rm -f "$out/fake_reshade.dll"
$CXX -shared -DImTextureID=ImU64 $inc "$here/fake_reshade.cpp" "$here/fake_imgui.cpp" "$out/imgui_table.o" \
	"$deps/imgui/imgui.cpp" "$deps/imgui/imgui_draw.cpp" "$deps/imgui/imgui_widgets.cpp" "$deps/imgui/imgui_tables.cpp" \
	-o "$out/fake_reshade.dll"
# (The stand-in ReShade's struct-returning functions, with the Microsoft ABI that the real, MSVC-built ReShade uses.)
clang++ --target=x86_64-pc-windows-msvc -std=c++20 -O1 -ffreestanding -fno-exceptions -fno-rtti -fno-stack-protector \
	-c "$here/msvc_host.cpp" -o "$out/msvc_host.o"
$CXX $inc -I "$out" "$here/harness.cpp" "$out/msvc_host.o" -o "$out/harness.exe"
$CXX -shared "$here/anticheat_stub.cpp" -o "$out/EasyAntiCheat_x64.dll"
cp "$uni/build/UniversalFrameWarp.addon64" "$out/"

# A display for Wine, and Wine in a clean environment (some variables of a CI or container environment crash its loader).
if [ -z "${DISPLAY:-}" ]; then
	Xvfb :97 -screen 0 1280x720x24 >/dev/null 2>&1 &
	xvfb=$!
	trap 'kill $xvfb 2>/dev/null || true' EXIT
	export DISPLAY=:97
	sleep 1
fi
wine64="$(command -v wine64 || echo /usr/lib/wine/wine64)"
prefix="${WINEPREFIX:-$uni/build/wineprefix}"
run() { (cd "$out" && env -i HOME="$HOME" PATH=/usr/bin:/bin DISPLAY="$DISPLAY" WINEPREFIX="$prefix" WINEDEBUG=-all timeout 300 "$wine64" "$@"); }

echo "== 1. extra frames layer shader on D3D11"
python3 - "$uni/src/extra_frames.cpp" "$out/layer.hlsl" <<'PY'
import sys
s = open(sys.argv[1]).read()
a = s.index('static const char *SHADER = R"(') + len('static const char *SHADER = R"(')
open(sys.argv[2], 'w').write(s[a:s.index(')";', a)])
PY
run layer_test.exe layer.hlsl

echo "== 2. the effect's generated HLSL through D3DCompile"
rm -rf "$out/hlsl" && mkdir -p "$out/hlsl" "$out/hlsl_raw"
"$uni/build/fxcheck" "$uni/shaders/UniversalFrameWarp.fx" "$deps/reshade-shaders/Shaders" "$out/hlsl_raw" >/dev/null
for f in "$out"/hlsl_raw/*.hlsl; do
	b="$(basename "$f" .hlsl)"
	python3 "$here/for_wine.py" "$f" "$out/hlsl/$b.hlsl"
	cp "$out/hlsl_raw/$b.entries" "$out/hlsl/"
done
(cd "$out" && run hlsl_compile.exe $(cd "$out" && ls hlsl/*.hlsl))
echo "== 2b. the effect's warp pass on D3D11: test turn, the warp, show areas, zoom out"
run effect_test.exe hlsl/fx_1920x1080_mask0_perf0.hlsl

echo "== 3. the add-on in a stand-in game"
run harness.exe UniversalFrameWarp.addon64
echo "== 3b. the same, with an anti-cheat loaded"
run harness.exe UniversalFrameWarp.addon64 anticheat
echo "== 3c. a crash in the add-on writes its report"
rm -f "$out/UniversalFrameWarp-debug.txt"
if run harness.exe UniversalFrameWarp.addon64 crash; then echo "FAIL: the crash test ran to the end"; exit 1; fi
report="$out/UniversalFrameWarp-debug.txt"
for want in "frame: finish effects" "extra frames: first look" "access violation, reading 0x" "<- this add-on" "the add-on's last step: extra frames: first look"; do
	grep -qF "$want" "$report" || { echo "FAIL: the crash report lacks \"$want\":"; cat "$report"; exit 1; }
done
echo "ok: the crash report names the add-on's code, the bad address and the last step:"
sed -n '/=== crash/,/registers:/p' "$report" | head -12 | sed 's/^/    /'
echo "== all Wine tests passed"

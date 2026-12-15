@echo off
rem Builds Universal Frame Warp: universal\build\UniversalFrameWarp.addon64
rem Needs Visual Studio 2022 or newer (or its Build Tools) with "Desktop development with C++", and Git.
rem No NVIDIA SDK is needed.
setlocal
cd /d "%~dp0"
set "DEPS=%~dp0..\deps"

where git >nul 2>nul || (echo Git was not found. Install Git for Windows. & exit /b 1)
if not exist "%DEPS%\reshade\include\reshade.hpp" (
    echo Fetching ReShade 6.8.0's add-on headers ...
    git clone --quiet --depth 1 --branch v6.8.0 --filter=blob:none --sparse -c advice.detachedHead=false -c core.longpaths=true https://github.com/crosire/reshade.git "%DEPS%\reshade" || exit /b 1
    git -C "%DEPS%\reshade" sparse-checkout set include || exit /b 1
)
if not exist "%DEPS%\imgui\imgui.h" (
    echo Fetching Dear ImGui 1.92.5 ...
    git init --quiet "%DEPS%\imgui" || exit /b 1
    git -C "%DEPS%\imgui" fetch --quiet --depth 1 https://github.com/ocornut/imgui.git 3912b3d9a9c1b3f17431aebafd86d2f40ee6e59c || exit /b 1
    git -C "%DEPS%\imgui" -c advice.detachedHead=false checkout --quiet FETCH_HEAD || exit /b 1
)

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (echo Visual Studio was not found. & exit /b 1)
set "VSDIR="
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
if not defined VSDIR (echo No Visual Studio installation with the C++ tools was found. & exit /b 1)
set "PATH=%PATH%;%ProgramFiles(x86)%\Microsoft Visual Studio\Installer"
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1

if not exist build mkdir build
cl /nologo /std:c++20 /O2 /EHsc /MD /LD /W3 /permissive- /D_CRT_SECURE_NO_WARNINGS /I "%DEPS%\reshade\include" /I "%DEPS%\imgui" src\universal_warp.cpp src\extra_frames.cpp src\crash_report.cpp /Fo:build\ /Fe:build\UniversalFrameWarp.addon64 /link /NOLOGO /IMPLIB:build\universal_warp.lib user32.lib psapi.lib d3d11.lib dxgi.lib || exit /b 1
cl /nologo /std:c++20 /O1 /EHsc tests\core_tests.cpp /Fo:build\ /Fe:build\core_tests.exe >nul || exit /b 1
build\core_tests.exe || exit /b 1
echo.
echo Built %~dp0build\UniversalFrameWarp.addon64
echo Copy it next to ReShade's DLL in the game's folder, and shaders\UniversalFrameWarp.fx to reshade-shaders\Shaders.

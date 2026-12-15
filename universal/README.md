# Universal Frame Warp (AMD, Intel and NVIDIA, any single-player game)

An **experimental** ReShade add-on that recreates the idea behind NVIDIA Reflex 2 Frame Warp without NVIDIA's runtime. Just before each frame reaches the screen, it turns the finished picture by the mouse movement the game hasn't drawn yet. Camera turns then reach the screen sooner. Clicks, movement and the simulation still run at the game's own pace.

It doesn't need `nvngx_latewarp.dll`, DLSS, Streamline or any game-specific code. It works on any GPU that ReShade supports, through D3D9/10/11/12, OpenGL or Vulkan.

> **Status: untested on real hardware.** The add-on compiles, the shader compiles with ReShade's own compiler for D3D and Vulkan, and the timing and projection math passes offline tests. It hasn't yet run in a game. Expect to tune settings, and please report what you find.

## How it differs from the Cyberpunk add-on

| | FrameWarp (Cyberpunk, in `src/`) | Universal Frame Warp (this folder) |
|---|---|---|
| GPU | GeForce RTX only (NVIDIA's runtime) | Any GPU: AMD Radeon, Intel Arc, NVIDIA |
| Games | Cyberpunk 2077 | Any single-player game that reads the mouse through Raw Input |
| Camera | Read from the game's memory | Calculated from the mouse after a one-time calibration |
| Movement and third-person cameras | Yes | No: turning only (as with Reflex 2, turning matters most) |
| HUD | Separated automatically | Stays put inside still areas you mark (crosshair circle, rectangles or a mask image) |
| Frame generation | DLSS Frame Generation, warped | Stack it with AMD Fluid Motion Frames (see below) |

## Install

1. Install [ReShade](https://reshade.me) **with full add-on support** for the game, with any API.
2. Copy `UniversalFrameWarp.addon64` next to ReShade's DLL (`dxgi.dll`, `d3d11.dll`, `opengl32.dll` …) in the game's folder.
3. Copy `shaders/UniversalFrameWarp.fx` into the game's `reshade-shaders\Shaders` folder.
4. Start the game. In the ReShade menu, enable **Universal Frame Warp** and drag it to the **bottom** of the effect list. Turn off ReShade's **Performance Mode** while you set it up.

## Set up (once per game)

1. **Calibrate the mouse.** Close the menu and look at something with a sharp vertical edge. Press **Ctrl+F10**, then turn exactly once around with the mouse alone, slowly, until you're looking at it again. Press **Ctrl+F10** again. The add-on's tab in ReShade shows the result. You can also click **Start calibration now** and **Finish** in that tab. Calibrate again after you change the in-game sensitivity.
2. **Set the field of view.** Under the effect's **Camera** settings, enter the game's FOV and choose whether it's horizontal or vertical. Too low a value makes the picture overshoot when you turn. Too high a value makes it lag behind.
3. **Check Frame lag.** Turn steadily, then stop sharply. If the picture springs back after you stop, raise **Frame lag**. If it trails behind and then catches up, lower it. Most engines need 1.
4. **Keep the HUD still.** Use **Keep the crosshair still** for a crosshair drawn into the picture. Mark a minimap or health bar with **Still area 1–4** (left, top, right and bottom, each from 0 to 1). Use **Show still areas** to see them. To use a full mask, set `UFW_HUD_MASK=1` in the effect's preprocessor definitions and put a screen-sized `UFW_HudMask.png` (white marks the HUD) in `reshade-shaders\Textures`.
5. **First-person weapon** (optional). If ReShade's depth works in the game (check with `DisplayDepth.fx`), raise **Keep near things still** until your hands and gun stop shaking.

Press **F10** to compare the warp on and off. The add-on pauses itself while the cursor is showing (menus), while the ReShade menu is open and while the game isn't in front.

## Settings

| Setting | Where | What it does |
|---|---|---|
| Frame warp / toggle key | Add-on | On or off. **F10** by default; **Ctrl+F10** calibrates. |
| Counts per 360 | Add-on | Set by the calibration. 360 divided by the game's degrees per mouse count. |
| Frame lag | Add-on | How many frames the game shows a frame after reading the mouse for it. |
| Draw ahead (ms) | Add-on | Predicts the mouse this much further ahead. Covers the time from the effect to the screen. Overshoots when you stop. |
| Input delay (ms) | Add-on | Aims at an older mouse position. The warp is smaller and the edge strip narrower, but turns respond more slowly. |
| Vertical sensitivity, Invert vertical | Add-on | For games whose vertical turn rate differs from their horizontal one. |
| Largest warp | Add-on | Limits the turn for one frame (protects against hitches). |
| Turn around the world's up | Add-on | Experimental. More accurate when you look far up or down, using a pitch estimated from the mouse. |
| Field of view, Field of view is | Effect | Must match the game. |
| Uncovered edge, Edge blur | Effect | How to fill the strip at the screen's edge that the game never drew. |
| Keep near things still | Effect | Excludes the first-person weapon (needs depth). |
| Keep the crosshair still, Still area 1–4 | Effect | Marks HUD areas that are not warped. |

## Frame generation

A ReShade add-on can't add frames of its own to the game's output. For frame generation on AMD, stack this add-on with a frame generator that works on the finished picture:

- **AMD Fluid Motion Frames (AFMF)**: turn it on in AMD Software: Adrenalin Edition (Gaming → Graphics). It runs in the driver after ReShade, so every real frame it interpolates from has already been warped. Check AMD's site for the cards and APIs your driver supports.
- **Other frame generators that capture the finished picture** behave the same way.
- **FSR 3 Frame Generation inside the game** (or added with a mod such as OptiScaler) generates frames before ReShade's effects run, so only the real frames get warped. That still helps, but the generated frames between them aren't warped.

A Reflex 2-style frame generator that warps each generated frame to the latest mouse position is the next step for this project. It needs the add-on to present frames itself (see [Roadmap](#roadmap)).

For lower latency overall, also turn on **AMD Anti-Lag** in Adrenalin. It's separate from this add-on and they work together.

## Limits

- **Single-player games only.** The add-on refuses to hook anything if it finds EasyAntiCheat, BattlEye or another anti-cheat. Never use it online.
- **Raw Input mice only.** Most modern PC games read the mouse this way. If **Status** shows "the game has not registered for raw mouse input" (DirectInput or cursor-based games), there is no warp.
- **Turning only.** Moving, leaning and recoil aren't predicted. Animations that the camera follows (such as a scripted head bob) aren't reversed.
- **Controllers aren't supported yet.**
- **Edges.** When you turn quickly, a strip opens at the edge of the screen that the game never drew. Higher base FPS, **Input delay** or **Edge blur** make it less noticeable.
- **The HUD** moves with the picture unless you mark it as a still area.

## How it works

1. **Mouse.** The add-on redirects the game's import-table entries for `RegisterRawInputDevices`, `GetRawInputData` and `GetRawInputBuffer` (and `GetProcAddress`, for games that look them up). When the game registers for raw mouse input, the add-on registers its own window on a high-priority thread instead and passes every report on to the game. The game reads the same reports in the same order, so the add-on knows when each report arrived and which ones the game has read. This approach comes from the Cyberpunk add-on, extended to every module of the game (engines often read input from DLLs).
2. **Timing.** When ReShade is about to run its effects on a frame, the add-on records the newest report the game had read. With **Frame lag** N, the frame on screen was simulated from the report recorded N frames earlier. The turn is the mouse counts since then, converted with the calibration.
3. **Warp.** `UniversalFrameWarp.fx` treats the turn as a pure camera rotation. For each pixel of the output, it builds the view ray, rotates it back into the camera that drew the frame and samples there. A pure rotation needs no depth. Depth is used only to keep the first-person weapon still.

## Building

Windows (Visual Studio 2022 or newer with the C++ workload, and Git):

```bat
universal\build.bat
```

Linux (cross-compiles with MinGW-w64 and runs the offline checks: core tests, and the shader through ReShade's own FX compiler for HLSL and SPIR-V):

```bash
universal/build.sh
```

Output: `universal/build/UniversalFrameWarp.addon64`.

## Roadmap

1. Test in games across engines (Unreal, Unity, id Tech, Source, custom engines) and record working **Frame lag** and FOV values for each.
2. **Generated frames that are warped.** The Cyberpunk add-on's Extra frames approach, made vendor-neutral: present extra warped copies of the latest frame between real frames, using a swap chain of the add-on's own.
3. Controller support (read XInput and calibrate the stick's turn rate).
4. Automatic HUD detection (from the frames themselves, or by recognising a game's UI draw calls).
5. A latency counter, as in the Cyberpunk add-on.

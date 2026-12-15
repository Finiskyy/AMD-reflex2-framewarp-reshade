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
| Frame generation | DLSS Frame Generation, warped | **Warped extra frames** on any GPU (D3D11 and D3D12 games), or stacking with AMD Fluid Motion Frames |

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

**To check it's working:** the add-on's tab, in the Add-ons tab of ReShade's menu, has everything:
- **Effect status:** whether `UniversalFrameWarp.fx` is on and last in the list, with **Turn it on** and **Move it last** buttons. If ReShade's effects are toggled off, it says so.
- **Summary:** what the warp did in the last second before the menu opened, such as "Working: warped 58 of 60 frames". The warp itself pauses while the menu is open.
- **Check it's working:**
  - **Test turn** turns the picture by a fixed amount, even with the menu open. If the picture moves, the effect runs.
  - **Show uncovered edges** tints the strip the warp reveals red. Close the menu and turn steadily.
  - **Zoom out** shows the warped picture smaller, inside a yellow outline, with the screen's own frame in grey. Turn, and the picture slides ahead of the game, then snaps back as the game catches up. This is the warp at work, for showing it off rather than playing.
  - These three reach the effect through a live uniform, so they work in Performance Mode too.
- **On-screen counter** (on by default), in ReShade's on-screen display: frames per second, and **mouse to screen**. That's how old the mouse movement in a frame is when it's handed to the display, as the game drew it and with the warp. The display's own delay adds the same amount to both.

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
| Warped extra frames, Extra frames rate | Add-on | Frame generation by warping (see below). Rate 0 matches the display's refresh. |
| Limit the game to | Add-on | Holds the game to this many fps (0: no limit). It waits after each present, before the game reads the mouse for its next frame, so it lowers lag instead of adding it. A few fps below what the game reaches, it keeps the GPU from queueing frames. With warped extra frames, it shows what async reprojection does. |
| Field of view, Field of view is | Effect | Must match the game. |
| Uncovered edge, Edge blur | Effect | How to fill the strip at the screen's edge that the game never drew. |
| Keep near things still | Effect | Excludes the first-person weapon (needs depth). |
| Find the HUD by itself | Effect | On by default. While you turn, whatever stays put on screen (HUD, crosshair, subtitles) is kept still. It learns within a few frames of turning. |
| Hold off in menus and cutscenes | Effect | On by default. When the mouse moves but most of the picture doesn't turn with it, nothing is warped until it does again. |
| Keep the crosshair still, Still area 1–4 | Effect | Marks HUD areas that are not warped. |

## The HUD and menus

ReShade only sees the finished picture, with the HUD and menus already drawn into it, so a plain warp moves them too. The effect tells them apart from the world by watching the picture while the mouse turns the camera. Then nearly every pixel of the world changes from one frame to the next, so detailed pixels that stay the same are drawn over the world: the HUD. Those are kept still (**Find the HUD by itself**). When most of the picture stays the same while the mouse moves, the camera isn't following the mouse: a menu, a map, an inventory screen or a cutscene. Then nothing is warped until the picture turns with the mouse again (**Hold off in menus and cutscenes**). Both work with warped extra frames too.

The warped picture still has the HUD drawn into it, in its old place. So where a pixel would be fetched from HUD (or the first-person weapon), the warp looks further along for the world behind it. Otherwise a second, moved copy of the HUD would show beside the one kept still. The HUD found is also widened by 3 pixels, to take in its soft edges and the plain parts inside it.

To see it, turn on **Show uncovered edges (red) and still areas (green)** and turn the camera for a moment: the HUD turns green, and in a menu the whole screen does. HUD that changes all the time, or that is see-through over a moving world, may not be found; mark it with a **Still area** instead.

## The game's own frame generation

With FSR 3, DLSS or XeSS frame generation on in the game, every other frame shown is made up between two the game simulated. The add-on detects this while the mouse moves: the game then reads the mouse only for every other frame. You can also set it in **The game's frame generation**. With frame generation on, the warp aims by time instead of by frame. Frames shown are evenly spaced, and a made-up frame shows the camera halfway between two simulated ones. So the warp turns every frame by what the mouse did since a fixed delay before it was shown, made-up frames included. The add-on measures that delay on the simulated frames. Warped extra frames stay off then. AMD Fluid Motion Frames runs later, in the driver, and makes its frames between warped ones; nothing needs setting for it.

This is checked in a simulation (the core tests), not yet in a game with frame generation. If a turn judders with it on, try **Frame lag** one higher or lower.

## Warped extra frames (frame generation)

Tick **Warped extra frames** in the add-on's tab. Between the game's frames, the add-on shows the game's newest frame again, each time warped to where the mouse points at that moment. The view turns at your display's refresh rate even when the game renders at 40 or 60 fps. Moving objects, animations and the HUD still update at the game's rate. This is the Reflex 2 idea applied to every refresh, not just once per frame. It works on any GPU.

- **Extra frames rate**: **display refresh** (the default) shows one picture per refresh with vsync. Any other number shows that many a second, without waiting for the refresh where Windows allows tearing.
- **Requirements**: a **D3D11 or D3D12** game in **borderless or windowed** mode, on Windows 10 1703 or newer. Vulkan, OpenGL and D3D9 games aren't supported yet; there, use the single warp or AMD Fluid Motion Frames.
- The tab shows the layer's state and **Shown fps from game fps** while it runs. Check `ReShade.log` for lines starting with `Universal Frame Warp extra frames`.

### Async reprojection, as in the timewarp demo

The 2022 Unity async timewarp demo renders the scene at a low rate (say 30 fps). It then shows the last rendered frame at every display refresh, re-aimed at the camera's current direction: each pixel's view ray is turned by the rotation since that frame was rendered and looked up in the old frame. Warped extra frames do the same thing to a game's frames. The single warp (Reflex 2 style) only makes each game frame's turn newer. It adds no frames, so at 50 fps turning still looks like 50 fps.

To see it, open **Check it's working** and press **Async reprojection demo**. That turns on warped extra frames and holds the game to 30 fps (**Limit the game to**, `GameFpsCap` in the ini). Close the menu and turn: the view turns at your display's rate while the world moves at 30. Press **Back to playing** to remove the limit. The game's own frame generation must be off. Exclusive fullscreen hides the layer, so use borderless.

The demo can also move the view sideways, by raymarching the old frame's depth. That needs the player's movement, which a mouse-only add-on doesn't know, so only turning is reprojected here.

### How it works

1. After ReShade's effects run, the add-on copies the game's frame into a texture shared with a separate D3D11 device of its own, and signals a shared GPU fence. The effect also writes a small texture with linear depth and the HUD still areas, which is copied alongside.
2. On its own high-priority thread, the add-on waits until just before each display refresh (or its own timer), picks the newest copy the GPU has finished and warps it to the current mouse position. Aiming late matters: a picture aimed right after a refresh waits most of a refresh before Windows composites it, and then another refresh before it is shown. The add-on reads the refresh times from Windows' compositor and learns how long its drawing takes. It aims that long before the refresh, plus 1.5 ms to spare, so the turn you see is about one refresh old instead of two. The tab shows **Each picture aimed X ms before the refresh**. The on-screen counter shows the extra frames' mouse-to-screen time. It then presents the result in a click-through, topmost window that covers the game's window exactly.
3. While that layer is visible, every picture you see comes from it: the effect leaves the game's own frames unwarped, so nothing is warped twice. The layer hides itself, and the game's frames show directly again, whenever the warp would pause (menus, the cursor showing, the ReShade menu open, the game out of focus, exclusive fullscreen).

The FOV, edge, near-depth and still-area settings from the effect apply to the layer too. In performance mode the add-on uses the values it saw last.

### With other frame generators

- **AMD Fluid Motion Frames (AFMF)** runs in the driver after ReShade. With **Warped extra frames** off, AFMF interpolates between frames that are already warped. With it on, AFMF would see the layer's window instead of the game, so use one or the other.
- **FSR 3 Frame Generation inside the game** (or added with a mod such as OptiScaler) generates frames before ReShade's effects run. Only the real frames get warped. Extra frames work on top, but expect extra cost.

Warping only shortens how old the **turn** is. Everything else, like movement, shooting and animation, is as late as the game's frames. When the GPU is at 100%, frames queue up and that delay grows by tens of milliseconds. The warp can't remove it; a limit just below what the game reaches can. If the counter shows the game's mouse-to-screen time well above two frames, set **Limit the game to** a few fps below its usual rate, or use the game's own limiter, so the GPU stays under 100%. Also, the layer is a window over the game, so Windows composites the two together. That can add a refresh compared with the game alone in borderless fullscreen. If extra frames feel later than the plain warp at a high refresh rate, keep them off.

For lower latency overall, also turn on **AMD Anti-Lag** in Adrenalin. It's separate from this add-on and they work together.

## If the game crashes

Fixed in 0.1.3: ReShade unloads its add-ons when the game's last Direct3D device goes away, and loads them again for the next one. Many games make a throwaway device at startup, Cyberpunk 2077 among them. Earlier builds were unloaded from memory while the game still called into their hooks, so the game crashed. The add-on now stays in memory after its first load and only unregisters from ReShade in between. The Wine harness runs that unload and reload, at startup and mid-game.


The add-on writes `UniversalFrameWarp-debug.txt` next to itself each time the game starts. The file lists each step the first time it happens: loading, the game's raw input calls, the first frame, the menu and extra frames. If the game crashes with the add-on's code involved, or the crash is unhandled, the file also gets the exception, the faulting address and the call chain, as `module+offset`. Send that file, the last lines of `ReShade.log` and the game's name.

To narrow it down, set these in the `[UniversalFrameWarp]` section of `ReShade.ini`, one at a time:
- `TakeOverMouse=0` hooks nothing and leaves the mouse alone. The warp stays off, but the add-on still loads and draws its tab.
- `ExtraFrames=0` turns extra frames off.
- `Enabled=0` turns the warp off.

The release zip has `UniversalFrameWarp.debug`, the debug info for that exact build. With it, `x86_64-w64-mingw32-addr2line -f -C -i -e UniversalFrameWarp.debug <address>` turns an offset in the report into a function and a line. The address is the add-on's ImageBase from `objdump -p` plus the offset.

## Limits

- **Single-player games only.** The add-on refuses to hook anything if it finds EasyAntiCheat, BattlEye or another anti-cheat. Never use it online.
- **Raw Input mice only.** Most modern PC games read the mouse this way. If **Status** shows "the game has not registered for raw mouse input" (DirectInput or cursor-based games), there is no warp.
- **Turning only.** Moving, leaning and recoil aren't predicted. Animations that the camera follows (such as a scripted head bob) aren't reversed.
- **Controllers aren't supported yet.**
- **Edges.** When you turn quickly, a strip opens at the edge of the screen that the game never drew. Higher base FPS, **Input delay** or **Edge blur** make it less noticeable.
- **Extra frames** are new views of an old picture: moving objects and animations step at the game's rate. Screen recorders that capture the game's window see the game's own frames, not the layer. Use display capture to record what you see.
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

Linux (cross-compiles with MinGW-w64; calls into ReShade and Direct3D that return a struct go through `src/msvc_abi.h` or MinGW's `WIDL_EXPLICIT_AGGREGATE_RETURNS`, because MSVC and GCC return those differently) and runs the offline checks: core tests, the effect through ReShade's own FX compiler for HLSL and SPIR-V, and the extra frames layer's HLSL through glslang if it's installed:

```bash
universal/build.sh
```

Output: `universal/build/UniversalFrameWarp.addon64`.

### Testing under Wine

After `build.sh`, `universal/tests/wine/run.sh` runs the Windows build under Wine with a software GPU (needs `wine64` and `Xvfb`):

1. **Extra frames shader:** compiled with D3DCompile and run on D3D11. Every output pixel is checked against the projection the core tests check, for seven turns (world-up yaw included), all edge modes, HUD still areas, near pixels and the off state.
2. **The effect:** the HLSL that ReShade's code generator emits for D3D11 is compiled with D3DCompile (5 variants, 3 shaders each). `for_wine.py` first rewrites three things Wine's compiler can't handle, without changing their meaning.
3. **The add-on itself:** `UniversalFrameWarp.addon64` is loaded into a stand-in game window, with `fake_reshade.dll` standing in for ReShade. The harness checks registration, the raw input takeover, and that the game receives injected mouse movement unchanged. It also checks the exact warp handed to the effect, frame lag, F10, the ReShade menu pause, the add-on's own menu drawn in a real Dear ImGui context, extra frames refusing a D3D9 device, and unloading. A second run loads a stand-in `EasyAntiCheat_x64.dll` first and checks that nothing is hooked. The stand-in's functions that return a struct are compiled by clang with the Microsoft ABI, as ReShade is built with MSVC. The 0.1.0 test build (built before this check existed) crashes there on its first frame, as it crashed in games.

Not covered under Wine: the extra frames layer's shared textures, fences and presentation (Wine's D3D11 doesn't implement shared fences), and games that read the mouse with `GetRawInputBuffer`.

## Roadmap

1. Test in games across engines (Unreal, Unity, id Tech, Source, custom engines) and record working **Frame lag** and FOV values for each.
2. Extra frames for Vulkan games (native external-memory sharing), and a counter on the layer itself.
3. Controller support (read XInput and calibrate the stick's turn rate).
4. Automatic HUD detection (from the frames themselves, or by recognising a game's UI draw calls).
5. A latency counter, as in the Cyberpunk add-on.

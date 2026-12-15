// Universal Frame Warp: a vendor-neutral take on Reflex 2 Frame Warp for any single-player game ReShade runs in.
//
// The UniversalFrameWarp add-on measures how far the mouse has turned the camera since the game read it for the
// frame being shown, and hands that turn to this effect just before the frame goes to the screen. The effect turns
// the finished picture by the same amount, so the view follows the mouse sooner than the game can draw it.
//
// Put this effect LAST in ReShade's list. Without the add-on it does nothing.
//
// Settings here: what the picture looks like (field of view, edges, the HUD, the first-person weapon).
// Settings in the add-on's own part of the menu: the mouse (calibration, timing) and extra frames.
// With extra frames showing, this effect leaves the picture as it is and the add-on's layer warps it instead, with the
// same settings.

#include "ReShade.fxh"

// Set to 1 and supply Textures\UFW_HudMask.png (the size of the screen; white marks HUD that stays put).
#ifndef UFW_HUD_MASK
	#define UFW_HUD_MASK 0
#endif

// --- Set by the add-on every frame (no initializer, so ReShade's performance mode leaves them live) -------------
// x: yaw (radians, right positive), y: pitch (radians, up positive), z: 1 to warp, w: how far up the camera looks.
uniform float4 UFW_Warp < hidden = true; >;
// Set by the add-on every frame, for its own menu's controls (no initializer either, so that performance mode, which
// fixes every setting with one, leaves it live): test turn (radians), show areas (1), zoom out (0: off), and how far the
// mouse turned the camera between the previous frame and this one (radians; for finding the HUD and menus).
uniform float4 UFW_Control < hidden = true; >;

// --- The picture ------------------------------------------------------------------------------------------------
uniform float UFW_FOV <
	ui_type = "slider"; ui_min = 30.0; ui_max = 150.0; ui_step = 0.5;
	ui_label = "Field of view (degrees)";
	ui_tooltip = "The game's field of view. Use the value in its settings; check whether it is horizontal or vertical.\n"
	             "Too small a value makes the picture turn too far; too large, not far enough.";
	ui_category = "Camera";
> = 90.0;

uniform int UFW_FovAxis <
	ui_type = "combo"; ui_items = "Horizontal\0Vertical\0Horizontal at 4:3 (Source engine style)\0";
	ui_label = "Field of view is";
	ui_category = "Camera";
> = 0;

uniform int UFW_EdgeMode <
	ui_type = "combo"; ui_items = "Stretch the edge\0Mirror\0Black\0";
	ui_label = "Uncovered edge";
	ui_tooltip = "What fills the strip at the screen's edge that the game never drew.";
	ui_category = "Edges";
> = 0;

uniform float UFW_EdgeBlur <
	ui_type = "slider"; ui_min = 0.0; ui_max = 1.0;
	ui_label = "Edge blur";
	ui_tooltip = "Soften the uncovered strip.";
	ui_category = "Edges";
> = 0.5;

uniform float UFW_NearDepth <
	ui_type = "slider"; ui_min = 0.0; ui_max = 0.05; ui_step = 0.0005;
	ui_label = "Keep near things still (depth)";
	ui_tooltip = "Pixels closer than this (ReShade's linear depth, 0..1) stay where they are: the first-person weapon "
	             "and hands. Needs working depth (check with DisplayDepth.fx). 0: off.";
	ui_category = "First person";
> = 0.0;

uniform float UFW_CenterRadius <
	ui_type = "slider"; ui_min = 0.0; ui_max = 0.1;
	ui_label = "Keep the crosshair still (radius)";
	ui_tooltip = "A circle in the middle of the screen that is not warped, so a crosshair drawn into the picture stays "
	             "in the middle. As a share of the screen's height. 0: off.";
	ui_category = "HUD";
> = 0.0;

uniform float4 UFW_Hud0 < ui_type = "slider"; ui_min = 0.0; ui_max = 1.0; ui_label = "Still area 1 (left, top, right, bottom)";
	ui_tooltip = "A rectangle of the screen (0..1) that is not warped: a minimap, health bar, ammo counter. All 0: off.";
	ui_category = "HUD"; > = float4(0.0, 0.0, 0.0, 0.0);
uniform float4 UFW_Hud1 < ui_type = "slider"; ui_min = 0.0; ui_max = 1.0; ui_label = "Still area 2"; ui_category = "HUD"; > = float4(0.0, 0.0, 0.0, 0.0);
uniform float4 UFW_Hud2 < ui_type = "slider"; ui_min = 0.0; ui_max = 1.0; ui_label = "Still area 3"; ui_category = "HUD"; > = float4(0.0, 0.0, 0.0, 0.0);
uniform float4 UFW_Hud3 < ui_type = "slider"; ui_min = 0.0; ui_max = 1.0; ui_label = "Still area 4"; ui_category = "HUD"; > = float4(0.0, 0.0, 0.0, 0.0);

uniform bool UFW_AutoHud <
	ui_label = "Find the HUD by itself";
	ui_tooltip = "While you turn, whatever stays put on screen (HUD, crosshair, subtitles) is kept still instead of warped.\n"
	             "It learns within a few frames of turning; turn with Show still areas on to see it (green).";
	ui_category = "HUD";
> = true;

uniform bool UFW_AutoMenu <
	ui_label = "Hold off in menus and cutscenes";
	ui_tooltip = "When the mouse moves but most of the picture does not turn with it (a menu, a map, a cutscene), nothing is\n"
	             "warped until the picture turns with the mouse again.";
	ui_category = "HUD";
> = true;

uniform bool UFW_ShowAreas <
	ui_label = "Show still areas and uncovered edges";
	ui_tooltip = "Tints still areas green and uncovered pixels red while warping. For setting up only.";
	ui_category = "Debug";
> = false;

uniform float UFW_TestYaw <
	ui_type = "slider"; ui_min = -10.0; ui_max = 10.0;
	ui_label = "Test turn (degrees)";
	ui_tooltip = "Adds a fixed turn so you can see the warp without moving the mouse. Leave at 0 to play.";
	ui_category = "Debug";
> = 0.0;

#if UFW_HUD_MASK
texture UFW_HudMaskTex < source = "UFW_HudMask.png"; > { Width = BUFFER_WIDTH; Height = BUFFER_HEIGHT; Format = R8; };
sampler UFW_HudMaskSampler { Texture = UFW_HudMaskTex; };
#endif

sampler UFW_Color { Texture = ReShade::BackBufferTex; AddressU = CLAMP; AddressV = CLAMP; };

// For finding the HUD and menus: the previous frame as the game drew it, how sure each pixel is HUD (two copies, as
// a pass cannot read what it writes), counts per block of the screen, and how sure it is that a menu shows.
texture UFW_PrevTex { Width = BUFFER_WIDTH; Height = BUFFER_HEIGHT; Format = RGBA8; };
sampler UFW_Prev { Texture = UFW_PrevTex; MinFilter = POINT; MagFilter = POINT; };
texture UFW_HudATex { Width = BUFFER_WIDTH; Height = BUFFER_HEIGHT; Format = R8; };
sampler UFW_HudA { Texture = UFW_HudATex; MinFilter = POINT; MagFilter = POINT; };
texture UFW_HudBTex { Width = BUFFER_WIDTH; Height = BUFFER_HEIGHT; Format = R8; };
sampler UFW_HudB { Texture = UFW_HudBTex; MinFilter = POINT; MagFilter = POINT; };
// The HUD found, grown by a few pixels (across, then down) to take in its soft edges and the plain parts inside it.
texture UFW_HudXTex { Width = BUFFER_WIDTH; Height = BUFFER_HEIGHT; Format = R8; };
sampler UFW_HudX { Texture = UFW_HudXTex; MinFilter = POINT; MagFilter = POINT; };
texture UFW_HudGrownTex { Width = BUFFER_WIDTH; Height = BUFFER_HEIGHT; Format = R8; };
sampler UFW_HudGrown { Texture = UFW_HudGrownTex; MinFilter = POINT; MagFilter = POINT; };
#define UFW_GROW 3
#define UFW_BLOCKS_X 32
#define UFW_BLOCKS_Y 18
texture UFW_BlocksTex { Width = UFW_BLOCKS_X; Height = UFW_BLOCKS_Y; Format = RG16F; };
sampler UFW_Blocks { Texture = UFW_BlocksTex; MinFilter = POINT; MagFilter = POINT; };
texture UFW_MenuATex { Width = 1; Height = 1; Format = R16F; };
sampler UFW_MenuA { Texture = UFW_MenuATex; MinFilter = POINT; MagFilter = POINT; };
texture UFW_MenuBTex { Width = 1; Height = 1; Format = R16F; };
sampler UFW_MenuB { Texture = UFW_MenuBTex; MinFilter = POINT; MagFilter = POINT; };

// For the add-on's extra frames: each frame's linear depth (red) and how much of it stays still (green), shared with
// the add-on's own layer along with the frame.
texture UFW_AuxTex { Width = BUFFER_WIDTH; Height = BUFFER_HEIGHT; Format = RG16F; };

// Tangents of half the field of view, across and down.
float2 ufw_lens()
{
	const float aspect = BUFFER_WIDTH * BUFFER_RCP_HEIGHT;
	const float t = tan(radians(UFW_FOV) * 0.5);
	if (UFW_FovAxis == 1)
		return float2(t * aspect, t);
	if (UFW_FovAxis == 2) // given at 4:3, widened to the screen's shape
		return float2(t * aspect * 0.75, t * 0.75);
	return float2(t, t / aspect);
}

float3 ufw_rotate(float3 v, float3 k, float angle)
{
	const float s = sin(angle), c = cos(angle);
	return v * c + cross(k, v) * s + k * dot(k, v) * (1.0 - c);
}

// For a point of the warped picture, where in the rendered picture it comes from. w: 0 if behind the camera.
float3 ufw_source(float2 uv, float yaw, float pitch, float camera_pitch)
{
	const float2 t = ufw_lens();
	float3 r = float3((uv.x * 2.0 - 1.0) * t.x, (1.0 - uv.y * 2.0) * t.y, 1.0);
	r = ufw_rotate(r, float3(-1.0, 0.0, 0.0), pitch);
	r = ufw_rotate(r, float3(0.0, cos(camera_pitch), sin(camera_pitch)), yaw);
	if (r.z <= 1e-5)
		return float3(0.5, 0.5, 0.0);
	return float3(r.x / r.z / t.x * 0.5 + 0.5, 0.5 - r.y / r.z / t.y * 0.5, 1.0);
}

float ufw_in_rect(float2 uv, float4 r)
{
	if (r.z <= r.x || r.w <= r.y)
		return 0.0;
	return (uv.x >= r.x && uv.x <= r.z && uv.y >= r.y && uv.y <= r.w) ? 1.0 : 0.0;
}


float3 ufw_fetch(float2 uv)
{
	return tex2Dlod(UFW_Color, float4(uv, 0, 0)).rgb;
}

// --- Finding the HUD and menus ----------------------------------------------------------------------------------
// While the mouse turns the camera, almost every pixel of the world changes from one frame to the next. Pixels with
// detail that stay the same are drawn over the world: the HUD. When most of them stay the same, the camera is not
// following the mouse: a menu, a map or a cutscene.

// How many pixels the camera turned by since the previous frame.
float ufw_turn_px()
{
	return UFW_Control.w / (2.0 * ufw_lens().x) * BUFFER_WIDTH;
}

float ufw_luma(float3 c) { return dot(c, float3(0.299, 0.587, 0.114)); }

// x: 1 if this pixel has detail (an edge), y: 1 if it has detail and stayed the same since the previous frame.
float2 ufw_same(float2 uv)
{
	uv = (floor(uv * BUFFER_SCREEN_SIZE) + 0.5) * BUFFER_PIXEL_SIZE; // (at a pixel's middle: the saved frame is read exactly)
	const float3 now = tex2Dlod(UFW_Color, float4(uv, 0, 0)).rgb;
	const float3 before = tex2Dlod(UFW_Prev, float4(uv, 0, 0)).rgb;
	const float2 px = BUFFER_PIXEL_SIZE;
	const float l = ufw_luma(now);
	const float detail = max(max(abs(ufw_luma(ufw_fetch(uv + float2(px.x, 0))) - l), abs(ufw_luma(ufw_fetch(uv - float2(px.x, 0))) - l)),
	                         max(abs(ufw_luma(ufw_fetch(uv + float2(0, px.y))) - l), abs(ufw_luma(ufw_fetch(uv - float2(0, px.y))) - l)));
	const float change = max(max(abs(now.r - before.r), abs(now.g - before.g)), abs(now.b - before.b));
	const float edge = detail > 0.06 ? 1.0 : 0.0;
	return float2(edge, edge * (change < 0.02 ? 1.0 : 0.0));
}

bool ufw_turning() { return ufw_turn_px() > 4.0; }

float PS_UniversalFrameWarpHud(float4 pos : SV_Position, float2 uv : TEXCOORD) : SV_Target
{
	const float old = tex2Dlod(UFW_HudA, float4(uv, 0, 0)).r;
	if (!ufw_turning())
		return old;
	const float2 same = ufw_same(uv);
	const float3 now = tex2Dlod(UFW_Color, float4(uv, 0, 0)).rgb;
	const float3 before = tex2Dlod(UFW_Prev, float4(uv, 0, 0)).rgb;
	const float change = max(max(abs(now.r - before.r), abs(now.g - before.g)), abs(now.b - before.b));
	if (same.y > 0.5)
		return saturate(old + 0.25); // sure after 4 frames of turning
	if (change > 0.06)
		return saturate(old - 0.5); // the world moved through here
	return old;
}

float PS_UniversalFrameWarpHudCopy(float4 pos : SV_Position, float2 uv : TEXCOORD) : SV_Target
{
	return tex2Dlod(UFW_HudB, float4(uv, 0, 0)).r;
}

// Per block of the screen: pixels with detail, and of those the ones that stayed the same.
float2 PS_UniversalFrameWarpBlocks(float4 pos : SV_Position, float2 uv : TEXCOORD) : SV_Target
{
	const float2 block = float2(1.0 / UFW_BLOCKS_X, 1.0 / UFW_BLOCKS_Y);
	const float2 corner = floor(uv / block) * block;
	float2 sum = 0.0;
	[loop]
	for (int y = 0; y < 8; y++)
		[loop]
		for (int x = 0; x < 8; x++)
			sum += ufw_same(corner + (float2(x, y) + 0.5) / 8.0 * block);
	return sum;
}

float PS_UniversalFrameWarpMenu(float4 pos : SV_Position, float2 uv : TEXCOORD) : SV_Target
{
	const float old = tex2Dlod(UFW_MenuA, float4(0.5, 0.5, 0, 0)).r;
	if (!ufw_turning())
		return old;
	float2 sum = 0.0;
	[loop]
	for (int y = 0; y < UFW_BLOCKS_Y; y++)
		[loop]
		for (int x = 0; x < UFW_BLOCKS_X; x++)
			sum += tex2Dlod(UFW_Blocks, float4((float2(x, y) + 0.5) / float2(UFW_BLOCKS_X, UFW_BLOCKS_Y), 0, 0)).rg;
	if (sum.x < 64.0)
		return old; // too little detail to tell (a dark scene)
	const float same = sum.y / sum.x;
	if (same > 0.7)
		return saturate(old + 0.5); // a menu: sure after 2 frames
	if (same < 0.4)
		return saturate(old - 0.5); // the world turns with the mouse
	return old;
}

float PS_UniversalFrameWarpMenuCopy(float4 pos : SV_Position, float2 uv : TEXCOORD) : SV_Target
{
	return tex2Dlod(UFW_MenuB, float4(0.5, 0.5, 0, 0)).r;
}

float4 PS_UniversalFrameWarpSave(float4 pos : SV_Position, float2 uv : TEXCOORD) : SV_Target
{
	return float4(tex2Dlod(UFW_Color, float4(uv, 0, 0)).rgb, 1.0);
}

float PS_UniversalFrameWarpGrowX(float4 pos : SV_Position, float2 uv : TEXCOORD) : SV_Target
{
	float hud = 0.0;
	[unroll]
	for (int x = -UFW_GROW; x <= UFW_GROW; x++)
		hud = max(hud, tex2Dlod(UFW_HudB, float4(uv + float2(x * BUFFER_RCP_WIDTH, 0), 0, 0)).r);
	return hud;
}

float PS_UniversalFrameWarpGrowY(float4 pos : SV_Position, float2 uv : TEXCOORD) : SV_Target
{
	float hud = 0.0;
	[unroll]
	for (int y = -UFW_GROW; y <= UFW_GROW; y++)
		hud = max(hud, tex2Dlod(UFW_HudX, float4(uv + float2(0, y * BUFFER_RCP_HEIGHT), 0, 0)).r);
	return hud;
}

// Whether this pixel is HUD (or next to it).
float ufw_hud_found(float2 uv)
{
	return tex2Dlod(UFW_HudGrown, float4(uv, 0, 0)).r >= 0.75 ? 1.0 : 0.0;
}

float ufw_menu()
{
	return tex2Dlod(UFW_MenuB, float4(0.5, 0.5, 0, 0)).r >= 0.5 ? 1.0 : 0.0;
}

// How much of this pixel stays where it is (HUD).
float ufw_still(float2 uv)
{
	float still = 0.0;
	if (UFW_CenterRadius > 0.0)
	{
		const float2 d = (uv - 0.5) * float2(BUFFER_WIDTH * BUFFER_RCP_HEIGHT, 1.0);
		still = 1.0 - smoothstep(UFW_CenterRadius * 0.85, UFW_CenterRadius, length(d));
	}
	still = max(still, ufw_in_rect(uv, UFW_Hud0));
	still = max(still, ufw_in_rect(uv, UFW_Hud1));
	still = max(still, ufw_in_rect(uv, UFW_Hud2));
	still = max(still, ufw_in_rect(uv, UFW_Hud3));
#if UFW_HUD_MASK
	still = max(still, tex2Dlod(UFW_HudMaskSampler, float4(uv, 0, 0)).r);
#endif
	if (UFW_AutoHud)
		still = max(still, ufw_hud_found(uv));
	if (UFW_AutoMenu)
		still = max(still, ufw_menu());
	return still;
}

bool ufw_near(float2 uv)
{
	return UFW_NearDepth > 0.0 && ReShade::GetLinearizedDepth(uv) < UFW_NearDepth;
}

// Kept where it is (the weapon, the HUD): not to be taken for the world when warping.
bool ufw_blocked(float2 uv)
{
	return ufw_near(uv) || (all(uv >= 0.0) && all(uv <= 1.0) && ufw_still(uv) >= 0.5);
}

float2 PS_UniversalFrameWarpAux(float4 pos : SV_Position, float2 uv : TEXCOORD) : SV_Target
{
	return float2(UFW_NearDepth > 0.0 ? ReShade::GetLinearizedDepth(uv) : 1.0, ufw_still(uv));
}

bool ufw_show_areas()
{
	return UFW_ShowAreas || UFW_Control.y > 0.5;
}

// Zoom out: the warped picture drawn smaller, inside a frame of the screen, with what lies around it (nothing the game
// drew) shown dark. It shows the warp at work: the picture slides as the mouse turns and snaps back as the game
// catches up. For showing it off; not for playing.
float4 ufw_zoomed_out(float2 uv, float yaw, float pitch)
{
	const float zoom = 1.0 + UFW_Control.z;
	// The screen sees `zoom` times wider than the game's camera: where this pixel's ray lands in the game's picture.
	const float2 wide = (uv - 0.5) * zoom + 0.5;
	const float3 found = ufw_source(wide, yaw, pitch, UFW_Warp.w);
	const float2 from = found.xy;
	// The game's picture's outline (about 2 pixels wide), and the screen's own middle, for reference.
	const float2 px = BUFFER_PIXEL_SIZE * zoom * 2.0;
	const bool inside = found.z != 0.0 && all(from >= 0.0) && all(from <= 1.0);
	const bool outline = found.z != 0.0 && all(from >= -px) && all(from <= 1.0 + px) && !(all(from >= px) && all(from <= 1.0 - px));
	if (outline)
		return float4(1.0, 0.8, 0.2, 1.0);
	float3 c = inside ? ufw_fetch(from) : float3(0.06, 0.06, 0.07);
	// Where the unwarped picture would be: a thin grey frame.
	const float2 ref = abs(wide - 0.5);
	const float2 refpx = BUFFER_PIXEL_SIZE * zoom;
	if (max(ref.x - 0.5, ref.y - 0.5) <= 0.0 && max(ref.x - 0.5 + refpx.x, ref.y - 0.5 + refpx.y) > 0.0)
		c = lerp(c, float3(0.5, 0.5, 0.5), 0.8);
	return float4(c, 1.0);
}

float4 PS_UniversalFrameWarp(float4 pos : SV_Position, float2 uv : TEXCOORD) : SV_Target
{
	const float3 here = ufw_fetch(uv);
	const float test = radians(UFW_TestYaw) + UFW_Control.x;
	const float yaw = (UFW_Warp.z < 0.5 ? 0.0 : UFW_Warp.x) + test;
	const float pitch = UFW_Warp.z < 0.5 ? 0.0 : UFW_Warp.y;
	if (UFW_Control.z > 0.0)
		return ufw_zoomed_out(uv, yaw, pitch);
	if (yaw == 0.0 && pitch == 0.0)
		return float4(here, 1.0);

	const float still = ufw_still(uv);
	if (still >= 1.0 || ufw_near(uv))
		return float4(ufw_show_areas() ? lerp(here, float3(0, 1, 0), 0.3) : here, 1.0);

	const float3 found = ufw_source(uv, yaw, pitch, UFW_Warp.w);
	float2 from = found.xy;

	// The first-person weapon and the HUD were drawn where they are on screen, and stay there: where the warp would
	// drag them across (a second, moved copy), look further along for what lies behind them.
	if (ufw_blocked(from))
	{
		const float2 step = (from - uv) * 0.5 + sign(from - uv) * BUFFER_PIXEL_SIZE * 4.0;
		[loop]
		for (int i = 1; i <= 12 && ufw_blocked(from); i++)
			from += step * i * 0.25;
	}

	const bool outside = found.z == 0.0 || any(from < 0.0) || any(from > 1.0);
	float3 picture;
	if (!outside)
		picture = ufw_fetch(from);
	else if (UFW_EdgeMode == 2 || found.z == 0.0)
		picture = 0.0;
	else
	{
		// How far outside, in screens.
		const float2 over = max(-from, from - 1.0);
		float2 edge = UFW_EdgeMode == 1 ? 1.0 - abs(1.0 - abs(from) % 2.0) : saturate(from);
		picture = ufw_fetch(edge);
		if (UFW_EdgeBlur > 0.0)
		{
			// Spread taps along the edge, wider the further out.
			const float2 spread = (over.yx + max(over.x, over.y) * 0.5) * UFW_EdgeBlur;
			float3 sum = picture;
			[unroll]
			for (int j = 1; j <= 4; j++)
			{
				const float f = j / 4.0;
				sum += ufw_fetch(saturate(edge + spread * f)) + ufw_fetch(saturate(edge - spread * f));
				sum += ufw_fetch(saturate(edge + spread * float2(f, -f))) + ufw_fetch(saturate(edge - spread * float2(f, -f)));
			}
			picture = sum / 17.0;
		}
	}
	if (outside && ufw_show_areas())
		picture = lerp(picture, float3(1, 0, 0), 0.4);

	float3 result = lerp(picture, here, still);
	if (ufw_show_areas() && still > 0.0)
		result = lerp(result, float3(0, 1, 0), 0.3 * still);
	return float4(result, 1.0);
}

technique UniversalFrameWarp <
	ui_label = "Universal Frame Warp";
	ui_tooltip = "Turns the finished picture by the mouse movement the game has not drawn yet.\n"
	             "Needs the UniversalFrameWarp add-on. Keep this effect at the bottom of the list.";
>
{
	pass Hud
	{
		VertexShader = PostProcessVS;
		PixelShader = PS_UniversalFrameWarpHud;
		RenderTarget = UFW_HudBTex;
	}
	pass HudCopy
	{
		VertexShader = PostProcessVS;
		PixelShader = PS_UniversalFrameWarpHudCopy;
		RenderTarget = UFW_HudATex;
	}
	pass GrowX
	{
		VertexShader = PostProcessVS;
		PixelShader = PS_UniversalFrameWarpGrowX;
		RenderTarget = UFW_HudXTex;
	}
	pass GrowY
	{
		VertexShader = PostProcessVS;
		PixelShader = PS_UniversalFrameWarpGrowY;
		RenderTarget = UFW_HudGrownTex;
	}
	pass Blocks
	{
		VertexShader = PostProcessVS;
		PixelShader = PS_UniversalFrameWarpBlocks;
		RenderTarget = UFW_BlocksTex;
	}
	pass Menu
	{
		VertexShader = PostProcessVS;
		PixelShader = PS_UniversalFrameWarpMenu;
		RenderTarget = UFW_MenuBTex;
	}
	pass MenuCopy
	{
		VertexShader = PostProcessVS;
		PixelShader = PS_UniversalFrameWarpMenuCopy;
		RenderTarget = UFW_MenuATex;
	}
	// (Before the warp, which draws over the picture this keeps.)
	pass Save
	{
		VertexShader = PostProcessVS;
		PixelShader = PS_UniversalFrameWarpSave;
		RenderTarget = UFW_PrevTex;
	}
	pass Aux
	{
		VertexShader = PostProcessVS;
		PixelShader = PS_UniversalFrameWarpAux;
		RenderTarget = UFW_AuxTex;
	}
	pass Warp
	{
		VertexShader = PostProcessVS;
		PixelShader = PS_UniversalFrameWarp;
	}
}

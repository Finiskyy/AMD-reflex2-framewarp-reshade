#pragma once
// Warped extra frames: between the game's frames, its newest finished frame is warped again to where the mouse points
// by then and shown, at up to the display's refresh rate (or a rate of your choice). Moving objects still update at the
// game's rate; the view turns at the shown rate.
//
// The game's frame (after ReShade's effects) and an aux picture (linear depth, HUD still mask) are copied into textures
// shared with a D3D11 device of the add-on's own, with a shared fence. On a thread of its own, the add-on warps the
// newest finished copy and presents it on a swap chain in a click-through window over the game's. Every picture you see
// is then the add-on's; the game's own frames, under it, are not seen. Vendor-neutral: D3D11 and D3D12 games, any GPU.

#include <reshade.hpp>
#include <cstdint>
#include <string>

namespace extra
{
// What the warp needs that comes from the effect's settings (cached by the add-on).
struct Look
{
	float tan_x = 1, tan_y = 0.5625f;
	int edge_mode = 0;
	float edge_blur = 0.5f;
	float near_depth = 0;
	bool show_areas = false;
};

// The turn from the report the frame was simulated with to where the mouse points (or is predicted to) at `now_us`.
struct Turn
{
	float yaw = 0, pitch = 0, camera_pitch = 0;
	bool valid = false;
};
using AimFn = Turn (*)(uint64_t rendered_report, uint64_t now_us);

struct Options
{
	bool wanted = false;  // the menu's switch
	int fps = 0;          // 0: the display's refresh rate (vsync); otherwise this many a second
	bool active = false;  // the warp would run now (calibrated, in front, no cursor, no menu)
	const char *off_why = "not ticked"; // (a string that lives on) when not wanted: why
};

void set_aim(AimFn aim);
// Every frame, from reshade_finish_effects: copies the frame (and the aux texture, if any) for the layer.
void on_finish_effects(reshade::api::effect_runtime *runtime, reshade::api::command_list *cmd, reshade::api::resource_view rtv,
	reshade::api::resource aux, uint64_t rendered_report, const Look &look, const Options &options);
void on_present(reshade::api::swapchain *swapchain); // (for the colour space)
void on_destroy(reshade::api::effect_runtime *runtime);
// The layer is over the game: the game's own frames are not seen (and need no warp of their own).
bool showing();
// The layer is showing or about to (nothing stops it but a frame to show): the game's frames are to be left unwarped,
// so that the layer never warps a picture twice.
bool ready();
// Why it is not showing, or what it is doing; and frames a second shown, and the game's.
std::string status();
float shown_fps();
// The display's refresh period, and how long before each refresh the layer aims its picture (0: unknown; then it aims
// as soon as the previous refresh is over).
float refresh_ms();
float aim_margin_ms();
float game_fps();
void stop();
// Lets go of the game's device and ends the layer's thread, waiting for it (never under the loader lock: from
// AddonUninit). The next frame with extra frames on starts it again.
void shutdown();
} // namespace extra

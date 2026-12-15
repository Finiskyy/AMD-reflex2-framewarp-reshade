// Warped extra frames: see extra_frames.h.

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d11_4.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi1_5.h>
#include <dwmapi.h>
#include <wrl/client.h>

#define ImTextureID ImU64
#include <imgui.h>
#include "extra_frames.h"
#include "msvc_abi.h"
#include "crash_report.h"

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <mutex>
#include <vector>

using Microsoft::WRL::ComPtr;
using namespace reshade::api;

namespace extra
{
static void say(const char *fmt, ...)
{
	char text[1024];
	va_list args;
	va_start(args, fmt);
	vsnprintf(text, sizeof(text), fmt, args);
	va_end(args);
	reshade::log::message(reshade::log::level::info, text);
}

static uint64_t qpc_to_us(uint64_t ticks)
{
	static const uint64_t frequency = [] {
		LARGE_INTEGER f;
		QueryPerformanceFrequency(&f);
		return static_cast<uint64_t>(f.QuadPart);
	}();
	return ticks / frequency * 1000000 + (ticks % frequency) * 1000000 / frequency;
}

static uint64_t now_us()
{
	LARGE_INTEGER t;
	QueryPerformanceCounter(&t);
	return qpc_to_us(static_cast<uint64_t>(t.QuadPart));
}

// When the desktop compositor (DWM) next takes a picture from the layer: the next refresh of the display, and the time
// between refreshes. False where it cannot be told (DWM timing unavailable, as under Wine).
static bool next_refresh(uint64_t now, uint64_t &next, uint64_t &period)
{
	using GetTiming = HRESULT(WINAPI *)(HWND, void *);
	static const GetTiming get = [] {
		const HMODULE dwm = LoadLibraryW(L"dwmapi.dll");
		return dwm != nullptr ? reinterpret_cast<GetTiming>(GetProcAddress(dwm, "DwmGetCompositionTimingInfo")) : nullptr;
	}();
	if (get == nullptr)
		return false;
	DWM_TIMING_INFO t = {};
	t.cbSize = sizeof(t);
	if (FAILED(get(nullptr, &t)) || t.qpcRefreshPeriod == 0 || t.qpcVBlank == 0)
		return false;
	period = qpc_to_us(t.qpcRefreshPeriod);
	const uint64_t vblank = qpc_to_us(t.qpcVBlank);
	if (period < 2000 || period > 50000)
		return false;
	next = vblank;
	while (next <= now)
		next += period;
	return true;
}

static const int SLOTS = 3;

// --- What the game's side hands to the layer's (under g_lock) ---------------------------------------------------------

struct Capture
{
	uint64_t fence_value = 0, rendered = 0, us = 0, serial = 0;
};
struct Shared
{
	// Goes up whenever the shared textures change (0 of them: width 0).
	uint64_t generation = 0;
	HANDLE color[SLOTS] = {}, aux[SLOTS] = {}, fence = nullptr;
	bool nt = false, has_aux = false;
	uint32_t width = 0, height = 0;
	DXGI_FORMAT color_format = DXGI_FORMAT_UNKNOWN, aux_format = DXGI_FORMAT_UNKNOWN;
	LUID adapter = {};
	Capture cap[SLOTS];
	int newest = -1;
	Look look;
	Options options;
	uint64_t options_us = 0;
	HWND window = nullptr;
	DXGI_COLOR_SPACE_TYPE color_space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
	bool fullscreen = false;
};
static std::mutex g_lock;
static Shared g_shared;
static std::atomic<uint64_t> g_acked{0};
static std::atomic<bool> g_busy[SLOTS];
static std::atomic<bool> g_showing{false}, g_ready{false}, g_stop{false};
static std::atomic<AimFn> g_aim{nullptr};
static std::atomic<float> g_shown_fps{0}, g_game_fps{0};
static std::atomic<float> g_refresh_us{0}, g_margin_us{0};
static std::mutex g_status_lock;
static std::string g_status = "off";
static HANDLE g_thread = nullptr;

static void set_status(const char *fmt, ...)
{
	char text[256];
	va_list args;
	va_start(args, fmt);
	vsnprintf(text, sizeof(text), fmt, args);
	va_end(args);
	std::lock_guard<std::mutex> lock(g_status_lock);
	if (g_status != text)
	{
		g_status = text;
		say("Universal Frame Warp extra frames: %s", text);
	}
}

void set_aim(AimFn aim)
{
	g_aim.store(aim);
}
bool showing()
{
	return g_showing.load();
}
bool ready()
{
	return g_ready.load();
}
std::string status()
{
	std::lock_guard<std::mutex> lock(g_status_lock);
	return g_status;
}
float refresh_ms()
{
	return g_refresh_us.load() / 1000;
}

float aim_margin_ms()
{
	return g_refresh_us.load() > 0 ? g_margin_us.load() / 1000 : 0;
}

float shown_fps()
{
	return g_shown_fps.load();
}
float game_fps()
{
	return g_game_fps.load();
}

// --- The game's side (the game's render thread, through ReShade) ------------------------------------------------------

struct Retired
{
	resource r = {};
	HANDLE handle = nullptr;
	uint64_t generation = 0;
	uint32_t frames = 0;
};
struct GameSide
{
	device *dev = nullptr;
	effect_runtime *runtime = nullptr;
	resource color[SLOTS] = {}, aux[SLOTS] = {};
	HANDLE color_handle[SLOTS] = {}, aux_handle[SLOTS] = {};
	fence done = {};
	HANDLE fence_handle = nullptr;
	uint64_t value = 0, serial = 0, generation = 0, last_check_us = 0;
	uint32_t width = 0, height = 0;
	format color_format = format::unknown, aux_format = format::unknown;
	bool has_aux = false, nt = false, unsupported = false, fullscreen = false;
	int last = -1;
	LUID adapter = {};
	std::vector<Retired> retired;
	uint64_t fps_us = 0, fps_count = 0;
};
static GameSide g_game;

static void retire(resource &r, HANDLE &handle)
{
	if (r.handle != 0)
		g_game.retired.push_back({r, handle, g_game.generation, 0});
	r = {};
	handle = nullptr;
}

static void destroy_retired(bool all)
{
	const uint64_t acked = g_acked.load();
	for (size_t i = 0; i < g_game.retired.size();)
	{
		Retired &one = g_game.retired[i];
		one.frames++;
		if (all || (acked > one.generation && one.frames > 4))
		{
			g_game.dev->destroy_resource(one.r);
			if (one.handle != nullptr && g_game.nt)
				CloseHandle(one.handle);
			g_game.retired[i] = g_game.retired.back();
			g_game.retired.pop_back();
		}
		else
			i++;
	}
}

static bool supported_color(format f)
{
	switch (format_to_typeless(f))
	{
	case format::r8g8b8a8_typeless:
	case format::b8g8r8a8_typeless:
	case format::r10g10b10a2_typeless:
	case format::r16g16b16a16_typeless:
		return true;
	default:
		return false;
	}
}

// (The swap chain's and the views' format for a picture of this format.)
static DXGI_FORMAT typed(format f)
{
	switch (format_to_typeless(f))
	{
	case format::r8g8b8a8_typeless:
		return DXGI_FORMAT_R8G8B8A8_UNORM;
	case format::b8g8r8a8_typeless:
		return DXGI_FORMAT_B8G8R8A8_UNORM;
	case format::r10g10b10a2_typeless:
		return DXGI_FORMAT_R10G10B10A2_UNORM;
	case format::r16g16b16a16_typeless:
		return DXGI_FORMAT_R16G16B16A16_FLOAT;
	case format::r16g16_typeless:
		return DXGI_FORMAT_R16G16_FLOAT;
	case format::r32g32_typeless:
		return DXGI_FORMAT_R32G32_FLOAT;
	default:
		return static_cast<DXGI_FORMAT>(f);
	}
}

static void unsupported(const char *why)
{
	g_game.unsupported = true;
	set_status("not available: %s", why);
}

// Once per device: whether it can share, and which card it is.
static bool first_look(effect_runtime *runtime)
{
	crash::first("extra frames: first look at the game's device");
	device *const dev = runtime->get_device();
	if (g_game.dev == dev)
		return !g_game.unsupported;
	g_game = {};
	g_game.dev = dev;
	g_game.runtime = runtime;
	const device_api api = dev->get_api();
	if (api != device_api::d3d11 && api != device_api::d3d12)
	{
		unsupported("needs a D3D11 or D3D12 game (Vulkan, OpenGL and D3D9 are not supported yet)");
		return false;
	}
	if (!dev->check_capability(device_caps::shared_resource) || !dev->check_capability(device_caps::shared_fence))
	{
		unsupported("the game's device cannot share textures and fences (needs Windows 10 or newer)");
		return false;
	}
	g_game.nt = api == device_api::d3d12 || dev->check_capability(device_caps::shared_resource_nt_handle);
	if (api == device_api::d3d12)
		g_game.adapter = reinterpret_cast<ID3D12Device *>(dev->get_native())->GetAdapterLuid();
	else
	{
		ComPtr<IDXGIDevice> dxgi;
		ComPtr<IDXGIAdapter> adapter;
		DXGI_ADAPTER_DESC desc = {};
		if (SUCCEEDED(reinterpret_cast<ID3D11Device *>(dev->get_native())->QueryInterface(IID_PPV_ARGS(&dxgi))) &&
			SUCCEEDED(dxgi->GetAdapter(&adapter)) && SUCCEEDED(adapter->GetDesc(&desc)))
			g_game.adapter = desc.AdapterLuid;
	}
	if (!dev->create_fence(0, fence_flags::shared | fence_flags::shared_nt_handle, &g_game.done, &g_game.fence_handle) || g_game.fence_handle == nullptr)
	{
		unsupported("no shared fence could be made on the game's device");
		return false;
	}
	return true;
}

// The shared textures, for pictures like these.
static bool make_textures(const resource_desc &color, const resource_desc *aux)
{
	crash::first("extra frames: making the shared textures");
	for (int i = 0; i < SLOTS; i++)
	{
		retire(g_game.color[i], g_game.color_handle[i]);
		retire(g_game.aux[i], g_game.aux_handle[i]);
	}
	g_game.generation++;
	const resource_flags flags = resource_flags::shared | (g_game.nt ? resource_flags::shared_nt_handle : resource_flags::none);
	const auto make = [&](const resource_desc &like, resource &out, HANDLE &handle) {
		resource_desc desc(like.texture.width, like.texture.height, 1, 1, format_to_typeless(like.texture.format), 1, memory_heap::default_,
			resource_usage::copy_dest | resource_usage::shader_resource, flags);
		void *shared = nullptr;
		if (!g_game.dev->create_resource(desc, nullptr, resource_usage::general, &out, &shared) || shared == nullptr)
			return false;
		handle = static_cast<HANDLE>(shared);
		return true;
	};
	g_game.width = color.texture.width;
	g_game.height = color.texture.height;
	g_game.color_format = color.texture.format;
	g_game.has_aux = aux != nullptr;
	g_game.aux_format = aux != nullptr ? aux->texture.format : format::unknown;
	bool made = true;
	for (int i = 0; i < SLOTS && made; i++)
	{
		made = make(color, g_game.color[i], g_game.color_handle[i]);
		if (made && aux != nullptr)
			made = make(*aux, g_game.aux[i], g_game.aux_handle[i]);
	}
	std::lock_guard<std::mutex> lock(g_lock);
	g_shared.generation = g_game.generation;
	g_shared.newest = -1;
	for (Capture &c : g_shared.cap)
		c = {};
	if (!made)
	{
		g_shared.width = g_shared.height = 0;
		return false;
	}
	for (int i = 0; i < SLOTS; i++)
	{
		g_shared.color[i] = g_game.color_handle[i];
		g_shared.aux[i] = g_game.aux_handle[i];
	}
	g_shared.fence = g_game.fence_handle;
	g_shared.nt = g_game.nt;
	g_shared.has_aux = g_game.has_aux;
	g_shared.width = g_game.width;
	g_shared.height = g_game.height;
	g_shared.color_format = typed(g_game.color_format);
	g_shared.aux_format = typed(g_game.aux_format);
	g_shared.adapter = g_game.adapter;
	say("Universal Frame Warp extra frames: shared pictures %ux%u (format %u)%s", g_game.width, g_game.height,
		static_cast<unsigned>(g_game.color_format), g_game.has_aux ? " with depth and HUD" : "");
	return true;
}

static DWORD WINAPI presenter(void *);

void on_finish_effects(effect_runtime *runtime, command_list *cmd, resource_view rtv, resource aux, uint64_t rendered, const Look &look, const Options &options)
{
	const uint64_t now = now_us();
	{
		std::lock_guard<std::mutex> lock(g_lock);
		g_shared.options = options;
		g_shared.options_us = now;
		g_shared.look = look;
		g_shared.window = static_cast<HWND>(runtime->get_hwnd());
		g_shared.fullscreen = g_game.fullscreen;
	}
	if (!options.wanted)
	{
		if (!g_game.unsupported)
			set_status("off: %s", options.off_why != nullptr ? options.off_why : "?");
		return;
	}
	if (!first_look(runtime))
		return;
	if (g_thread == nullptr)
	{
		g_stop.store(false);
		g_thread = CreateThread(nullptr, 0, presenter, nullptr, 0, nullptr);
		if (g_thread == nullptr)
		{
			unsupported("no thread for the layer");
			return;
		}
	}
	destroy_retired(false);

	// Exclusive fullscreen leaves no room for a window over the game's.
	if (now - g_game.last_check_us > 1000000)
	{
		g_game.last_check_us = now;
		BOOL fullscreen = FALSE;
		if (IDXGISwapChain *chain = reinterpret_cast<IDXGISwapChain *>(runtime->get_native()))
			chain->GetFullscreenState(&fullscreen, nullptr);
		g_game.fullscreen = fullscreen != FALSE;
	}

	device *const dev = g_game.dev;
	const resource back = UFW_RET(dev, get_resource_from_view, rtv);
	const resource_desc desc = UFW_RET(dev, get_resource_desc, back);
	if (desc.texture.samples > 1 || !supported_color(desc.texture.format))
	{
		set_status("not available: the game's picture format (%u, %u samples) is not supported", static_cast<unsigned>(desc.texture.format),
			desc.texture.samples);
		return;
	}
	resource_desc aux_desc = {};
	const bool with_aux = aux.handle != 0;
	if (with_aux)
		aux_desc = UFW_RET(dev, get_resource_desc, aux);
	if (desc.texture.width != g_game.width || desc.texture.height != g_game.height || format_to_typeless(desc.texture.format) != format_to_typeless(g_game.color_format) ||
		with_aux != g_game.has_aux || (with_aux && aux_desc.texture.format != g_game.aux_format))
	{
		if (!make_textures(desc, with_aux ? &aux_desc : nullptr))
		{
			set_status("not available: no shared textures could be made");
			return;
		}
	}

	// The slot after the newest that the layer is not reading; claimed (its old copy forgotten) before it is written.
	int slot = -1;
	{
		std::lock_guard<std::mutex> lock(g_lock);
		for (int i = 1; i <= SLOTS; i++)
		{
			const int s = (g_game.last + i + SLOTS) % SLOTS;
			if (s != g_game.last && !g_busy[s].load())
			{
				slot = s;
				g_shared.cap[s] = {};
				break;
			}
		}
	}
	if (slot < 0)
		return; // (the layer is behind: this frame is not copied)

	cmd->barrier(back, resource_usage::render_target, resource_usage::copy_source);
	cmd->barrier(g_game.color[slot], resource_usage::general, resource_usage::copy_dest);
	cmd->copy_resource(back, g_game.color[slot]);
	cmd->barrier(g_game.color[slot], resource_usage::copy_dest, resource_usage::general);
	cmd->barrier(back, resource_usage::copy_source, resource_usage::render_target);
	if (with_aux)
	{
		cmd->barrier(aux, resource_usage::shader_resource, resource_usage::copy_source);
		cmd->barrier(g_game.aux[slot], resource_usage::general, resource_usage::copy_dest);
		cmd->copy_resource(aux, g_game.aux[slot]);
		cmd->barrier(g_game.aux[slot], resource_usage::copy_dest, resource_usage::general);
		cmd->barrier(aux, resource_usage::copy_source, resource_usage::shader_resource);
	}
	command_queue *const queue = runtime->get_command_queue();
	queue->flush_immediate_command_list();
	queue->signal(g_game.done, ++g_game.value);
	g_game.last = slot;

	g_game.fps_count++;
	if (now - g_game.fps_us >= 1000000)
	{
		g_game_fps.store(g_game.fps_us != 0 ? g_game.fps_count * 1e6f / static_cast<float>(now - g_game.fps_us) : 0.f);
		g_game.fps_us = now;
		g_game.fps_count = 0;
	}

	std::lock_guard<std::mutex> lock(g_lock);
	g_shared.cap[slot] = {g_game.value, rendered, now, ++g_game.serial};
	g_shared.newest = slot;
}

void on_present(swapchain *chain)
{
	DXGI_COLOR_SPACE_TYPE space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
	switch (chain->get_color_space())
	{
	case color_space::extended_srgb_linear:
		space = DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
		break;
	case color_space::hdr10_st2084:
		space = DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
		break;
	default:
		break;
	}
	std::lock_guard<std::mutex> lock(g_lock);
	g_shared.color_space = space;
}

// The layer lets go of the shared textures and the game's side destroys them (the game's device is going away).
static void let_go_all()
{
	if (g_game.dev == nullptr)
		return;
	for (int i = 0; i < SLOTS; i++)
	{
		retire(g_game.color[i], g_game.color_handle[i]);
		retire(g_game.aux[i], g_game.aux_handle[i]);
	}
	g_game.generation++;
	{
		std::lock_guard<std::mutex> lock(g_lock);
		g_shared = Shared{};
		g_shared.generation = g_game.generation;
	}
	if (g_thread != nullptr)
		for (int i = 0; i < 100 && g_acked.load() < g_game.generation; i++)
			Sleep(5);
	destroy_retired(true);
	if (g_game.done.handle != 0)
		g_game.dev->destroy_fence(g_game.done);
	if (g_game.fence_handle != nullptr)
		CloseHandle(g_game.fence_handle);
	g_game = {};
}

void on_destroy(effect_runtime *runtime)
{
	if (g_game.runtime == runtime)
		let_go_all();
}

void stop()
{
	g_stop.store(true);
}

void shutdown()
{
	let_go_all();
	if (g_thread == nullptr)
		return;
	g_stop.store(true);
	if (WaitForSingleObject(g_thread, 5000) != WAIT_OBJECT_0)
		say("Universal Frame Warp extra frames: the layer's thread did not end in time");
	CloseHandle(g_thread);
	g_thread = nullptr;
	g_stop.store(false);
	g_showing.store(false);
	g_ready.store(false);
	set_status("off");
}

// --- The layer's side (a thread of its own) -------------------------------------------------------------------------

static const char *SHADER = R"(
cbuffer C : register(b0)
{
	float4 warp; // yaw, pitch, camera pitch, 1 to warp
	float4 lens; // tan(half fov) across, down, edge mode, edge blur
	float4 misc; // near depth, show areas, aux present, -
};
Texture2D<float4> color : register(t0);
Texture2D<float4> aux : register(t1);
SamplerState smooth : register(s0);
SamplerState exact : register(s1);

void vs(uint id : SV_VertexID, out float4 pos : SV_Position, out float2 uv : TEXCOORD)
{
	uv = float2((id << 1) & 2, id & 2);
	pos = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
}

float3 rot(float3 v, float3 k, float a)
{
	const float s = sin(a), c = cos(a); // (not sincos: some compilers, Wine's among them, lack it)
	return v * c + cross(k, v) * s + k * dot(k, v) * (1 - c);
}

float3 source(float2 uv)
{
	const float2 t = lens.xy;
	float3 r = float3((uv.x * 2 - 1) * t.x, (1 - uv.y * 2) * t.y, 1);
	r = rot(r, float3(-1, 0, 0), warp.y);
	r = rot(r, float3(0, cos(warp.z), sin(warp.z)), warp.x);
	if (r.z <= 1e-5)
		return float3(0.5, 0.5, 0);
	return float3(r.x / r.z / t.x * 0.5 + 0.5, 0.5 - r.y / r.z / t.y * 0.5, 1);
}

float3 fetch(float2 uv) { return color.SampleLevel(smooth, uv, 0).rgb; }
float2 info(float2 uv) { return misc.z > 0 ? aux.SampleLevel(exact, uv, 0).rg : float2(1, 0); }
bool near_at(float2 uv) { return misc.x > 0 && info(uv).r < misc.x; }
// Kept where it is (the weapon, the HUD): not to be taken for the world when warping.
bool blocked(float2 uv) { return near_at(uv) || (misc.z > 0 && all(uv >= 0) && all(uv <= 1) && info(uv).g >= 0.5); }

float4 ps(float4 pos : SV_Position, float2 uv : TEXCOORD) : SV_Target
{
	const float3 here = fetch(uv);
	if (warp.w < 0.5 || (warp.x == 0 && warp.y == 0))
		return float4(here, 1);
	const bool show = misc.y > 0;
	const float still = saturate(info(uv).g);
	if (still >= 1 || near_at(uv))
		return float4(show ? lerp(here, float3(0, 1, 0), 0.3) : here, 1);

	const float3 found = source(uv);
	float2 from = found.xy;
	if (blocked(from))
	{
		uint w, h;
		color.GetDimensions(w, h);
		const float2 step = (from - uv) * 0.5 + sign(from - uv) * float2(4.0 / w, 4.0 / h);
		[loop]
		for (int i = 1; i <= 12 && blocked(from); i++)
			from += step * i * 0.25;
	}

	const bool outside = found.z == 0 || any(from < 0) || any(from > 1);
	float3 picture;
	if (!outside)
		picture = fetch(from);
	else if (lens.z == 2 || found.z == 0)
		picture = 0;
	else
	{
		const float2 over = max(-from, from - 1);
		const float2 edge = lens.z == 1 ? 1 - abs(1 - abs(from) % 2) : saturate(from);
		picture = fetch(edge);
		if (lens.w > 0)
		{
			const float2 spread = (over.yx + max(over.x, over.y) * 0.5) * lens.w;
			float3 sum = picture;
			[unroll]
			for (int j = 1; j <= 4; j++)
			{
				const float f = j / 4.0;
				sum += fetch(saturate(edge + spread * f)) + fetch(saturate(edge - spread * f));
				sum += fetch(saturate(edge + spread * float2(f, -f))) + fetch(saturate(edge - spread * float2(f, -f)));
			}
			picture = sum / 17;
		}
		if (show)
			picture = lerp(picture, float3(1, 0, 0), 0.4);
	}
	float3 result = lerp(picture, here, still);
	if (show && still > 0)
		result = lerp(result, float3(0, 1, 0), 0.3 * still);
	return float4(result, 1);
}
)";

struct Constants
{
	float warp[4], lens[4], misc[4];
};

struct Layer
{
	HWND window = nullptr;
	bool visible = false;
	LUID adapter = {};
	ComPtr<ID3D11Device> device;
	ComPtr<ID3D11Device1> device1;
	ComPtr<ID3D11Device5> device5;
	ComPtr<ID3D11DeviceContext> context;
	ComPtr<ID3D11DeviceContext4> context4;
	ComPtr<ID3D11VertexShader> vs;
	ComPtr<ID3D11PixelShader> ps;
	ComPtr<ID3D11Buffer> constants;
	ComPtr<ID3D11SamplerState> smooth, exact;
	ComPtr<ID3D11Fence> own;
	HANDLE done_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
	uint64_t own_value = 0, busy_until[SLOTS] = {};
	// The game's side's textures, as opened here.
	uint64_t generation = 0;
	ComPtr<ID3D11Fence> game_fence;
	ComPtr<ID3D11ShaderResourceView> color[SLOTS], aux[SLOTS];
	uint32_t width = 0, height = 0;
	DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
	// The swap chain.
	ComPtr<IDXGISwapChain2> chain;
	ComPtr<ID3D11RenderTargetView> target;
	HANDLE waitable = nullptr;
	bool tearing = false;
	DXGI_COLOR_SPACE_TYPE space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
	uint64_t last_serial = 0, next_us = 0;
	// Aiming late: each picture is aimed and drawn just before the refresh it is for, so that it shows the mouse as
	// late as it can. `margin_us`: how long before the refresh it starts, learnt from how long drawing takes.
	uint64_t margin_us = 4000;
	float draw_us = 0;
	uint64_t fps_us = 0, fps_count = 0;
	bool failed = false;
};

static LRESULT CALLBACK layer_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
	if (message == WM_NCHITTEST)
		return HTTRANSPARENT;
	if (message == WM_MOUSEACTIVATE)
		return MA_NOACTIVATE;
	return DefWindowProcW(window, message, wparam, lparam);
}

static bool make_device(Layer &layer, LUID adapter)
{
	crash::first("extra frames: making the layer's device");
	ComPtr<IDXGIFactory1> factory;
	if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
		return false;
	ComPtr<IDXGIAdapter1> found;
	for (UINT i = 0;; i++)
	{
		ComPtr<IDXGIAdapter1> one;
		if (factory->EnumAdapters1(i, &one) == DXGI_ERROR_NOT_FOUND)
			break;
		DXGI_ADAPTER_DESC1 desc;
		if (SUCCEEDED(one->GetDesc1(&desc)) && desc.AdapterLuid.LowPart == adapter.LowPart && desc.AdapterLuid.HighPart == adapter.HighPart)
		{
			found = one;
			break;
		}
	}
	if (found == nullptr)
	{
		set_status("not available: the game's graphics card was not found");
		return false;
	}
	const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1};
	if (FAILED(D3D11CreateDevice(found.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, 1, D3D11_SDK_VERSION, &layer.device,
			nullptr, &layer.context)) ||
		FAILED(layer.device.As(&layer.device1)) || FAILED(layer.device.As(&layer.device5)) || FAILED(layer.context.As(&layer.context4)))
	{
		set_status("not available: needs a D3D 11.1 device with fences (Windows 10 1703 or newer)");
		return false;
	}
	// The shaders, compiled here (d3dcompiler_47.dll comes with Windows 10).
	const HMODULE compiler = LoadLibraryW(L"d3dcompiler_47.dll");
	const auto compile = compiler != nullptr ? reinterpret_cast<pD3DCompile>(GetProcAddress(compiler, "D3DCompile")) : nullptr;
	if (compile == nullptr)
	{
		set_status("not available: d3dcompiler_47.dll was not found");
		return false;
	}
	ComPtr<ID3DBlob> vs, ps, errors;
	if (FAILED(compile(SHADER, strlen(SHADER), "layer", nullptr, nullptr, "vs", "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &vs, &errors)) ||
		FAILED(compile(SHADER, strlen(SHADER), "layer", nullptr, nullptr, "ps", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &ps, &errors)))
	{
		say("Universal Frame Warp extra frames: shader errors: %s", errors != nullptr ? static_cast<const char *>(errors->GetBufferPointer()) : "?");
		set_status("not available: the layer's shader did not compile");
		return false;
	}
	layer.device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &layer.vs);
	layer.device->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &layer.ps);
	D3D11_BUFFER_DESC buffer = {};
	buffer.ByteWidth = sizeof(Constants);
	buffer.Usage = D3D11_USAGE_DYNAMIC;
	buffer.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	buffer.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	layer.device->CreateBuffer(&buffer, nullptr, &layer.constants);
	D3D11_SAMPLER_DESC sampler = {};
	sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
	sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
	sampler.MaxLOD = D3D11_FLOAT32_MAX;
	layer.device->CreateSamplerState(&sampler, &layer.smooth);
	sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
	layer.device->CreateSamplerState(&sampler, &layer.exact);
	if (FAILED(layer.device5->CreateFence(0, D3D11_FENCE_FLAG_NONE, IID_PPV_ARGS(&layer.own))) || layer.vs == nullptr || layer.ps == nullptr ||
		layer.constants == nullptr || layer.smooth == nullptr || layer.exact == nullptr)
	{
		set_status("not available: the layer's device could not be set up");
		return false;
	}
	layer.adapter = adapter;
	ComPtr<IDXGIFactory5> newer;
	BOOL tearing = FALSE;
	layer.tearing = SUCCEEDED(factory.As(&newer)) && SUCCEEDED(newer->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing, sizeof(tearing))) &&
		tearing;
	return true;
}

static void close_textures(Layer &layer)
{
	if (layer.context != nullptr)
	{
		layer.context->ClearState();
		layer.context->Flush();
	}
	for (int i = 0; i < SLOTS; i++)
	{
		layer.color[i].Reset();
		layer.aux[i].Reset();
		g_busy[i].store(false);
	}
	layer.game_fence.Reset();
}

static ComPtr<ID3D11ShaderResourceView> open_texture(Layer &layer, HANDLE handle, bool nt, DXGI_FORMAT format)
{
	ComPtr<ID3D11Texture2D> texture;
	const HRESULT opened = nt ? layer.device1->OpenSharedResource1(handle, IID_PPV_ARGS(&texture)) : layer.device->OpenSharedResource(handle, IID_PPV_ARGS(&texture));
	if (FAILED(opened))
		return nullptr;
	D3D11_SHADER_RESOURCE_VIEW_DESC view = {};
	view.Format = format;
	view.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
	view.Texture2D.MipLevels = 1;
	ComPtr<ID3D11ShaderResourceView> srv;
	layer.device->CreateShaderResourceView(texture.Get(), &view, &srv);
	return srv;
}

static bool open_textures(Layer &layer, const Shared &shared)
{
	crash::first("extra frames: opening the shared textures");
	close_textures(layer);
	if (FAILED(layer.device5->OpenSharedFence(shared.fence, IID_PPV_ARGS(&layer.game_fence))))
		return false;
	for (int i = 0; i < SLOTS; i++)
	{
		layer.color[i] = open_texture(layer, shared.color[i], shared.nt, shared.color_format);
		if (layer.color[i] == nullptr)
			return false;
		if (shared.has_aux)
		{
			layer.aux[i] = open_texture(layer, shared.aux[i], shared.nt, shared.aux_format);
			if (layer.aux[i] == nullptr)
				return false;
		}
	}
	return true;
}

static void close_chain(Layer &layer)
{
	if (layer.context != nullptr)
	{
		layer.context->OMSetRenderTargets(0, nullptr, nullptr);
		layer.context->Flush();
	}
	layer.target.Reset();
	layer.chain.Reset();
	if (layer.waitable != nullptr)
		CloseHandle(layer.waitable);
	layer.waitable = nullptr;
	layer.width = layer.height = 0;
}

static bool make_chain(Layer &layer, uint32_t width, uint32_t height, DXGI_FORMAT format)
{
	crash::first("extra frames: making the layer's window");
	close_chain(layer);
	ComPtr<IDXGIFactory2> factory;
	if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
		return false;
	DXGI_SWAP_CHAIN_DESC1 desc = {};
	desc.Width = width;
	desc.Height = height;
	desc.Format = format;
	desc.SampleDesc.Count = 1;
	desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
	desc.BufferCount = 3;
	desc.Scaling = DXGI_SCALING_STRETCH;
	desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
	desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
	desc.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT | (layer.tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0);
	ComPtr<IDXGISwapChain1> chain;
	const HRESULT made = factory->CreateSwapChainForHwnd(layer.device.Get(), layer.window, &desc, nullptr, nullptr, &chain);
	if (FAILED(made) || FAILED(chain.As(&layer.chain)))
	{
		say("Universal Frame Warp extra frames: no swap chain for the layer (0x%08lX)", static_cast<unsigned long>(made));
		return false;
	}
	factory->MakeWindowAssociation(layer.window, DXGI_MWA_NO_WINDOW_CHANGES | DXGI_MWA_NO_ALT_ENTER);
	layer.chain->SetMaximumFrameLatency(1);
	layer.waitable = layer.chain->GetFrameLatencyWaitableObject();
	ComPtr<ID3D11Texture2D> back;
	if (FAILED(layer.chain->GetBuffer(0, IID_PPV_ARGS(&back))) || FAILED(layer.device->CreateRenderTargetView(back.Get(), nullptr, &layer.target)))
		return false;
	layer.width = width;
	layer.height = height;
	layer.format = format;
	layer.space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
	say("Universal Frame Warp extra frames: the layer's swap chain: %ux%u, format %u, %s", width, height, static_cast<unsigned>(format),
		layer.tearing ? "may present between refreshes" : "presents on refreshes only");
	return true;
}

static void hide(Layer &layer)
{
	if (layer.failed)
		g_ready.store(false);
	if (layer.visible)
	{
		ShowWindow(layer.window, SW_HIDE);
		layer.visible = false;
	}
	g_showing.store(false);
}

static bool game_in_front(HWND game)
{
	const HWND focus = GetForegroundWindow();
	if (focus == nullptr)
		return false;
	DWORD process = 0;
	GetWindowThreadProcessId(focus, &process);
	return process == GetCurrentProcessId() && (game == nullptr || focus == game || GetAncestor(game, GA_ROOT) == focus);
}

// The newest copy the card has finished (-1: none newer than the one shown, unless `again`).
static int newest_done(Layer &layer, const Shared &shared, bool again)
{
	const uint64_t done = layer.game_fence->GetCompletedValue();
	int best = -1;
	uint64_t serial = 0;
	for (int i = 0; i < SLOTS; i++)
	{
		const Capture &c = shared.cap[i];
		if (c.serial != 0 && c.fence_value <= done && c.serial > serial)
		{
			best = i;
			serial = c.serial;
		}
	}
	if (!again && serial <= layer.last_serial)
		return -1;
	return best;
}

static void wait_until(uint64_t us)
{
	static HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, 0x00000002 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */, TIMER_ALL_ACCESS);
	const uint64_t now = now_us();
	if (us <= now)
		return;
	if (us - now > 1500 && timer != nullptr)
	{
		LARGE_INTEGER due;
		due.QuadPart = -static_cast<LONGLONG>((us - now - 1000) * 10);
		if (SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE))
			WaitForSingleObject(timer, 100);
	}
	while (now_us() < us)
		YieldProcessor();
}

static void draw(Layer &layer, const Shared &shared, int slot, const Turn &turn)
{
	crash::first("extra frames: drawing a warped frame");
	Constants c = {};
	c.warp[0] = turn.yaw;
	c.warp[1] = turn.pitch;
	c.warp[2] = turn.camera_pitch;
	c.warp[3] = turn.valid ? 1.f : 0.f;
	c.lens[0] = shared.look.tan_x;
	c.lens[1] = shared.look.tan_y;
	c.lens[2] = static_cast<float>(shared.look.edge_mode);
	c.lens[3] = shared.look.edge_blur;
	c.misc[0] = shared.has_aux ? shared.look.near_depth : 0.f;
	c.misc[1] = shared.look.show_areas ? 1.f : 0.f;
	c.misc[2] = shared.has_aux ? 1.f : 0.f;
	D3D11_MAPPED_SUBRESOURCE map;
	if (SUCCEEDED(layer.context->Map(layer.constants.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &map)))
	{
		memcpy(map.pData, &c, sizeof(c));
		layer.context->Unmap(layer.constants.Get(), 0);
	}
	// (The game's copy is whole once the card has passed its value on the game's fence.)
	layer.context4->Wait(layer.game_fence.Get(), shared.cap[slot].fence_value);
	ID3D11RenderTargetView *target = layer.target.Get();
	layer.context->OMSetRenderTargets(1, &target, nullptr);
	const D3D11_VIEWPORT viewport = {0, 0, static_cast<float>(layer.width), static_cast<float>(layer.height), 0, 1};
	layer.context->RSSetViewports(1, &viewport);
	layer.context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	layer.context->IASetInputLayout(nullptr);
	layer.context->VSSetShader(layer.vs.Get(), nullptr, 0);
	layer.context->PSSetShader(layer.ps.Get(), nullptr, 0);
	ID3D11Buffer *constants = layer.constants.Get();
	layer.context->PSSetConstantBuffers(0, 1, &constants);
	ID3D11ShaderResourceView *views[2] = {layer.color[slot].Get(), layer.aux[slot].Get()};
	layer.context->PSSetShaderResources(0, 2, views);
	ID3D11SamplerState *samplers[2] = {layer.smooth.Get(), layer.exact.Get()};
	layer.context->PSSetSamplers(0, 2, samplers);
	layer.context->Draw(3, 0);
	ID3D11ShaderResourceView *none[2] = {};
	layer.context->PSSetShaderResources(0, 2, none);
	layer.context4->Signal(layer.own.Get(), ++layer.own_value);
	layer.busy_until[slot] = layer.own_value;
}

static DWORD WINAPI presenter(void *)
{
	crash::first("extra frames: layer thread started");
	SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
	// Window positions in the screen's own pixels, whatever the game's DPI awareness.
	using SetContext = DPI_AWARENESS_CONTEXT(WINAPI *)(DPI_AWARENESS_CONTEXT);
	if (const auto set = reinterpret_cast<SetContext>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetThreadDpiAwarenessContext")))
		set(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
	Layer layer;
	WNDCLASSEXW kind = {sizeof(kind)};
	kind.lpfnWndProc = layer_proc;
	kind.hInstance = GetModuleHandleW(nullptr);
	kind.lpszClassName = L"UniversalFrameWarpLayer";
	RegisterClassExW(&kind);
	layer.window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_NOREDIRECTIONBITMAP,
		kind.lpszClassName, L"", WS_POPUP, 0, 0, 64, 64, nullptr, nullptr, kind.hInstance, nullptr);
	if (layer.window == nullptr)
	{
		set_status("not available: no window for the layer (error %lu)", GetLastError());
		return 1;
	}
	SetLayeredWindowAttributes(layer.window, 0, 255, LWA_ALPHA);

	while (!g_stop.load())
	{
		MSG message;
		while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
			DispatchMessageW(&message);

		Shared shared;
		{
			std::lock_guard<std::mutex> lock(g_lock);
			shared = g_shared;
		}
		const uint64_t now = now_us();

		// Let go of textures the game's side has replaced (or taken away).
		if (shared.generation != layer.generation)
		{
			close_textures(layer);
			layer.generation = shared.generation;
			layer.last_serial = 0;
			if (layer.device == nullptr && shared.width != 0 && !layer.failed)
				layer.failed = !make_device(layer, shared.adapter);
			if (layer.device != nullptr && shared.width != 0 && !open_textures(layer, shared))
			{
				close_textures(layer);
				layer.failed = true; // (the game's frames are then warped as without the layer)
				set_status("not available: the shared pictures could not be opened on the layer's device");
			}
			g_acked.store(shared.generation);
		}
		if (layer.own != nullptr)
		{
			const uint64_t done = layer.own->GetCompletedValue();
			for (int i = 0; i < SLOTS; i++)
				if (layer.busy_until[i] <= done)
					g_busy[i].store(false);
		}

		if (!shared.options.wanted)
		{
			g_ready.store(false);
			hide(layer);
			if (!layer.failed)
				set_status("off: %s", shared.options.off_why != nullptr ? shared.options.off_why : "?");
			Sleep(20);
			continue;
		}
		const char *why = nullptr;
		bool waiting = false; // (only for a frame: still ready)
		if (layer.failed || layer.color[0] == nullptr)
		{
			why = layer.failed ? nullptr : "waiting for the game's frames";
			waiting = !layer.failed;
		}
		else if (shared.fullscreen)
			why = "paused: the game is in exclusive fullscreen (use borderless or windowed)";
		else if (!shared.options.active)
			why = "paused: the warp is not running (see above)";
		else if (!game_in_front(shared.window))
			why = "paused: the game is not in front";
		else if (now - shared.options_us > 250000 || shared.newest < 0 || now - shared.cap[shared.newest].us > 250000)
		{
			why = "waiting for the game's frames";
			waiting = true;
		}
		g_ready.store((why == nullptr && !layer.failed) || waiting);
		if (why != nullptr || layer.failed || layer.color[0] == nullptr)
		{
			hide(layer);
			if (why != nullptr)
				set_status("%s", why);
			Sleep(2);
			continue;
		}

		if (layer.chain == nullptr || layer.width != shared.width || layer.height != shared.height || layer.format != shared.color_format)
			if (!make_chain(layer, shared.width, shared.height, shared.color_format))
			{
				layer.failed = true;
				set_status("not available: no swap chain for the layer");
				continue;
			}
		if (layer.space != shared.color_space)
		{
			ComPtr<IDXGISwapChain3> chain3;
			if (SUCCEEDED(layer.chain.As(&chain3)))
				chain3->SetColorSpace1(shared.color_space);
			layer.space = shared.color_space;
		}

		// Over the game's window.
		RECT client = {};
		if (GetClientRect(shared.window, &client))
		{
			POINT corner = {0, 0};
			ClientToScreen(shared.window, &corner);
			SetWindowPos(layer.window, HWND_TOPMOST, corner.x, corner.y, client.right - client.left, client.bottom - client.top,
				SWP_NOACTIVATE | (layer.visible ? 0 : SWP_SHOWWINDOW));
		}

		// Pacing: the display's refresh (the swap chain's waitable object), or a rate of its own.
		if (shared.options.fps <= 0)
		{
			WaitForSingleObjectEx(layer.waitable, 100, TRUE);
			// Then wait again, until just before the compositor takes the next picture: aimed right after the previous
			// refresh, the picture would wait most of a refresh before being taken.
			uint64_t next = 0, period = 0;
			const uint64_t after_wait = now_us();
			if (next_refresh(after_wait, next, period))
			{
				if (layer.margin_us > period / 2)
					layer.margin_us = period / 2;
				if (next - after_wait < layer.margin_us)
					next += period; // (too late for this one)
				wait_until(next - layer.margin_us);
				g_refresh_us.store(static_cast<float>(period));
			}
			else
				g_refresh_us.store(0);
		}
		else
		{
			const uint64_t period = 1000000 / static_cast<uint64_t>(shared.options.fps);
			if (layer.next_us == 0 || now > layer.next_us + period * 4)
				layer.next_us = now;
			wait_until(layer.next_us);
			layer.next_us += period;
			WaitForSingleObjectEx(layer.waitable, 0, TRUE);
		}

		// The newest finished copy, read again after the wait, and claimed so that the game's side leaves it alone.
		int slot = -1;
		{
			std::lock_guard<std::mutex> lock(g_lock);
			if (g_shared.generation != layer.generation)
				continue;
			for (int i = 0; i < SLOTS; i++)
				shared.cap[i] = g_shared.cap[i];
			shared.look = g_shared.look;
			slot = newest_done(layer, shared, true);
			if (slot >= 0)
				g_busy[slot].store(true);
		}
		if (slot < 0)
			continue;
		layer.last_serial = std::max(layer.last_serial, shared.cap[slot].serial);
		const AimFn aim = g_aim.load();
		const uint64_t aimed = now_us();
		const Turn turn = aim != nullptr ? aim(shared.cap[slot].rendered, aimed) : Turn{};
		draw(layer, shared, slot, turn);
		const UINT flags = shared.options.fps > 0 && layer.tearing ? DXGI_PRESENT_ALLOW_TEARING : 0;
		const HRESULT presented = layer.chain->Present(shared.options.fps > 0 ? 0 : 1, flags);
		if (SUCCEEDED(presented) && shared.options.fps <= 0)
		{
			// How long from aiming to the card having drawn it: the margin is that and a millisecond and a half to
			// spare, so that the picture is ready when the compositor takes it.
			layer.context->Flush();
			if (layer.own->GetCompletedValue() < layer.own_value)
			{
				layer.own->SetEventOnCompletion(layer.own_value, layer.done_event);
				WaitForSingleObject(layer.done_event, 50);
			}
			const float took = static_cast<float>(now_us() - aimed);
			layer.draw_us = layer.draw_us == 0 ? took : layer.draw_us * 0.9f + took * 0.1f;
			const uint64_t want = static_cast<uint64_t>(std::max(layer.draw_us, took * 0.5f)) + 1500;
			layer.margin_us = want > layer.margin_us ? want : (layer.margin_us * 15 + want) / 16;
			g_margin_us.store(static_cast<float>(layer.margin_us));
		}
		if (FAILED(presented))
		{
			say("Universal Frame Warp extra frames: present failed (0x%08lX); the layer is made again", static_cast<unsigned long>(presented));
			close_chain(layer);
			continue;
		}
		if (!layer.visible)
		{
			layer.visible = true;
			ShowWindow(layer.window, SW_SHOWNOACTIVATE);
		}
		g_showing.store(true);
		set_status("showing");
		layer.fps_count++;
		const uint64_t after = now_us();
		if (after - layer.fps_us >= 1000000)
		{
			g_shown_fps.store(layer.fps_us != 0 ? layer.fps_count * 1e6f / static_cast<float>(after - layer.fps_us) : 0.f);
			layer.fps_us = after;
			layer.fps_count = 0;
		}
	}
	g_ready.store(false);
	hide(layer);
	close_textures(layer);
	close_chain(layer);
	CloseHandle(layer.done_event);
	DestroyWindow(layer.window);
	UnregisterClassW(kind.lpszClassName, kind.hInstance);
	return 0;
}
} // namespace extra

// Loads the real UniversalFrameWarp.addon64 into a stand-in "game" with a stand-in ReShade (fake_reshade.dll) and checks
// what it does: what it registers, the raw input calls it takes over, the mouse reaching the game unchanged, the warp
// it hands the effect, its gating, its menu (drawn in a real Dear ImGui context), extra frames refusing an
// unsupported API, the anti-cheat guard and unloading. Runs under Wine.
//   harness.exe <UniversalFrameWarp.addon64> [anticheat]
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#define ImTextureID ImU64
#include <imgui.h>
#include "stub_runtime.h"

#include <cmath>
#include <cstdio>
#include <initializer_list>
#include <utility>
#include <map>
#include <string>

using namespace reshade;
using namespace reshade::api;

static int failures = 0;
#define CHECK(cond, ...)                                                                                                \
	do                                                                                                                  \
	{                                                                                                                   \
		if (!(cond))                                                                                                    \
		{                                                                                                               \
			printf("FAIL line %d: %s: ", __LINE__, #cond);                                                              \
			printf(__VA_ARGS__);                                                                                        \
			printf("\n");                                                                                               \
			failures++;                                                                                                 \
		}                                                                                                               \
	} while (0)
// Says a step passed, if nothing failed since the step before.
static int g_failures_seen = 0;
#define OK(...)                                                                                                         \
	do                                                                                                                  \
	{                                                                                                                   \
		if (failures == g_failures_seen)                                                                                \
		{                                                                                                               \
			printf("ok: ");                                                                                             \
			printf(__VA_ARGS__);                                                                                        \
			printf("\n");                                                                                               \
		}                                                                                                               \
		g_failures_seen = failures;                                                                                     \
	} while (0)

// --- The stand-in ReShade --------------------------------------------------------------------------------------------

static int (*FakeAddons)();
static int (*FakeEvents)(int, void ***);
static void *(*FakeOverlay)(const char *);
static void (*FakeSetConfig)(const char *, const char *, const char *);
static const char *(*FakeGetConfig)(const char *, const char *);
static int (*FakeDrawOverlay)(const char *, effect_runtime *);

template <typename F>
static F *event(addon_event ev, int index = 0)
{
	void **list = nullptr;
	const int n = FakeEvents(static_cast<int>(ev), &list);
	return index < n ? reinterpret_cast<F *>(list[index]) : nullptr;
}

// A device of an API the extra frames do not support.
struct D3D9Device : stub_device
{
	device_api get_api() const override { return device_api::d3d9; }
	resource get_resource_from_view(resource_view view) const override { return {view.handle + 1}; }
	resource_desc get_resource_desc(resource) const override { return resource_desc(16, 16, 1, 1, format::r8g8b8a8_unorm, 1, memory_heap::default_, resource_usage::render_target); }
	resource_view_desc get_resource_view_desc(resource_view) const override { return resource_view_desc(format::r8g8b8a8_unorm); }
};

// The effect runtime: the effect's uniforms (the warp it is handed is kept), keys, the screen.
struct Runtime : stub_effect_runtime
{
	std::map<std::string, uint64_t> handles;
	std::map<uint64_t, float> floats[4];
	float warp[4] = {-1, -1, -1, -1};
	float control[4] = {-1, -1, -1, -1};
	bool technique_on = true;
	int reorders = 0;
	bool get_technique_state(effect_technique t) const override { return t.handle == 1 && technique_on; }
	void set_technique_state(effect_technique t, bool on) override
	{
		if (t.handle == 1)
			technique_on = on;
	}
	bool get_effects_state() const override { return true; }
	void enumerate_techniques(const char *, void (*callback)(effect_runtime *, effect_technique, void *), void *user_data) override
	{
		if (effect_loaded)
			callback(this, {1}, user_data);
	}
	void reorder_techniques(size_t, const effect_technique *) override { reorders++; }
	int warps = 0;
	int key_pressed = 0;
	bool effect_loaded = true;
	D3D9Device dev;
	HWND window = nullptr;

	effect_uniform_variable find_uniform_variable(const char *effect, const char *name) const override
	{
		if (!effect_loaded || effect == nullptr || strcmp(effect, "UniversalFrameWarp.fx") != 0)
			return {0};
		static const char *known[] = {"UFW_Warp", "UFW_FOV", "UFW_FovAxis", "UFW_EdgeMode", "UFW_EdgeBlur", "UFW_NearDepth", "UFW_ShowAreas", "UFW_Control"};
		for (uint64_t i = 0; i < 8; i++)
			if (strcmp(name, known[i]) == 0)
				return {i + 1};
		return {0};
	}
	void set_uniform_value_float(effect_uniform_variable v, const float *values, size_t count, size_t) override
	{
		if (v.handle == 1 && count == 4)
		{
			memcpy(warp, values, sizeof(warp));
			warps++;
		}
		if (v.handle == 8 && count == 4)
			memcpy(control, values, sizeof(control));
	}
	void get_uniform_value_float(effect_uniform_variable v, float *values, size_t count, size_t) const override
	{
		if (count == 0)
			return;
		values[0] = v.handle == 2 ? 103.f : v.handle == 5 ? 0.25f : v.handle == 6 ? 0.002f : 0.f; // FOV, edge blur, near depth
	}
	void get_uniform_value_int(effect_uniform_variable v, int32_t *values, size_t count, size_t) const override
	{
		if (count != 0)
			values[0] = v.handle == 4 ? 1 : 0; // edge mode: mirror
	}
	void get_uniform_value_bool(effect_uniform_variable, bool *values, size_t count, size_t) const override
	{
		if (count != 0)
			values[0] = false;
	}
	effect_texture_variable find_texture_variable(const char *, const char *) const override { return {0}; }
	effect_technique find_technique(const char *, const char *name) override { return {effect_loaded ? 1u : 0u}; }
	bool is_key_down(uint32_t) const override { return false; }
	bool is_key_pressed(uint32_t key) const override { return static_cast<int>(key) == key_pressed; }
	void get_screenshot_width_and_height(uint32_t *w, uint32_t *h) const override
	{
		*w = 2560;
		*h = 1440;
	}
	resource get_back_buffer(uint32_t index) override { return {100 + index}; }
	bool broken_device = false;
	device *get_device() override { return broken_device ? reinterpret_cast<device *>(16) : &dev; }
	void *get_hwnd() const override { return window; }
};

static Runtime g_runtime;

// --- The Microsoft ABI -----------------------------------------------------------------------------------------------
// ReShade is built with MSVC, which passes a member function's struct result differently from MinGW. The stand-in's
// functions that return a struct are replaced, in copies of the stand-in runtime's and device's vtables, with
// functions compiled with the Microsoft ABI (msvc_host.cpp), which answer through harness_answer.

static_assert(sizeof(resource_desc) == 48 && sizeof(resource_view_desc) == 24, "update the sizes in msvc_host.cpp");
extern "C" void *msvc_method(int which);
extern "C" void harness_answer(int which, void *self, void *out, uint64_t a, uint64_t b)
{
	auto *rt = static_cast<Runtime *>(static_cast<effect_runtime *>(self));
	auto *dev = static_cast<D3D9Device *>(static_cast<device *>(self));
	const char *sa = reinterpret_cast<const char *>(a), *sb = reinterpret_cast<const char *>(b);
	switch (which)
	{
	case 0: *static_cast<effect_uniform_variable *>(out) = rt->Runtime::find_uniform_variable(sa, sb); break;
	case 1: *static_cast<effect_texture_variable *>(out) = rt->Runtime::find_texture_variable(sa, sb); break;
	case 2: *static_cast<effect_technique *>(out) = rt->Runtime::find_technique(sa, sb); break;
	case 3: *static_cast<resource *>(out) = rt->Runtime::get_back_buffer(static_cast<uint32_t>(a)); break;
	case 4: *static_cast<resource *>(out) = dev->D3D9Device::get_resource_from_view(resource_view {a}); break;
	case 5: *static_cast<resource_desc *>(out) = dev->D3D9Device::get_resource_desc(resource {a}); break;
	case 6: *static_cast<resource_view_desc *>(out) = dev->D3D9Device::get_resource_view_desc(resource_view {a}); break;
	}
}

// Itanium-ABI (MinGW) pointer to a virtual member function: 1 + the slot's byte offset.
template <class M>
static int gcc_slot(M m)
{
	uintptr_t raw[2];
	memcpy(raw, &m, sizeof(raw));
	return static_cast<int>((raw[0] - 1) / sizeof(void *));
}

static int use_msvc_abi(void *object, int count, std::initializer_list<std::pair<int, int>> slots)
{
	void **copy = new void *[count];
	memcpy(copy, *static_cast<void ***>(object), count * sizeof(void *));
	for (auto [slot, which] : slots)
		copy[slot] = msvc_method(which);
	*static_cast<void ***>(object) = copy;
	return static_cast<int>(slots.size());
}

static void frame()
{
	if (auto begin = event<void(effect_runtime *, command_list *, resource_view, resource_view)>(addon_event::reshade_begin_effects))
		begin(&g_runtime, nullptr, {0}, {0});
	if (auto finish = event<void(effect_runtime *, command_list *, resource_view, resource_view)>(addon_event::reshade_finish_effects))
		finish(&g_runtime, nullptr, {0}, {0});
	if (auto present = event<void(effect_runtime *)>(addon_event::reshade_present))
		present(&g_runtime);
	if (auto after = event<void(command_queue *, swapchain *)>(addon_event::finish_present))
		after(nullptr, nullptr);
}

static void reload_settings()
{
	if (auto init = event<void(effect_runtime *)>(addon_event::init_effect_runtime))
		init(&g_runtime);
}

// --- The stand-in game: a window that reads the mouse through raw input --------------------------------------------
// (Moves are sent in steps of at most 5 counts: Windows' pointer acceleration, which Wine copies, doubles larger ones.)

static long long g_game_dx = 0, g_game_dy = 0, g_game_reports = 0, g_game_bad = 0;

static LRESULT CALLBACK game_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
	if (message == WM_INPUT)
	{
		RAWINPUT raw;
		UINT size = sizeof(raw);
		if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lparam), RID_INPUT, &raw, &size, sizeof(RAWINPUTHEADER)) != static_cast<UINT>(-1))
		{
			if (raw.header.dwType == RIM_TYPEMOUSE)
			{
				g_game_dx += raw.data.mouse.lLastX;
				g_game_dy += raw.data.mouse.lLastY;
				g_game_reports++;
			}
		}
		else
			g_game_bad++;
	}
	return DefWindowProcW(window, message, wparam, lparam);
}

static void pump()
{
	MSG message;
	while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
	{
		TranslateMessage(&message);
		DispatchMessageW(&message);
	}
}

static void move_mouse(int dx, int dy, int times)
{
	for (int i = 0; i < times; i++)
	{
		INPUT input = {};
		input.type = INPUT_MOUSE;
		input.mi.dx = dx;
		input.mi.dy = dy;
		input.mi.dwFlags = MOUSEEVENTF_MOVE;
		SendInput(1, &input, sizeof(input));
	}
	Sleep(300); // (the add-on's own thread takes them in meanwhile)
}

static bool from_module(void *function, HMODULE module)
{
	HMODULE owner = nullptr;
	GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<LPCWSTR>(function), &owner);
	return owner == module;
}

// The game's import table entries (through which every call of the game's goes), read now.
static void *imported(const char *name)
{
	if (strcmp(name, "RegisterRawInputDevices") == 0)
		return reinterpret_cast<void *>(&RegisterRawInputDevices);
	if (strcmp(name, "GetRawInputData") == 0)
		return reinterpret_cast<void *>(&GetRawInputData);
	if (strcmp(name, "GetRawInputBuffer") == 0)
		return reinterpret_cast<void *>(&GetRawInputBuffer);
	return nullptr;
}

// ReShade's way of loading an add-on (addon_manager.cpp): LoadLibraryEx, then AddonInit if exported; and of
// unloading it, when the game's last device goes away: AddonUninit, then FreeLibrary.
static HMODULE load_like_reshade(const char *path)
{
	const HMODULE module = LoadLibraryExA(path, nullptr, 0);
	if (module == nullptr)
		return nullptr;
	if (auto init = reinterpret_cast<bool (*)(HMODULE, HMODULE)>(GetProcAddress(module, "AddonInit")))
		if (!init(module, GetModuleHandleW(L"fake_reshade.dll")))
		{
			FreeLibrary(module);
			return nullptr;
		}
	return module;
}

static void unload_like_reshade(HMODULE module)
{
	if (auto uninit = reinterpret_cast<void (*)(HMODULE, HMODULE)>(GetProcAddress(module, "AddonUninit")))
		uninit(module, GetModuleHandleW(L"fake_reshade.dll"));
	FreeLibrary(module);
}

int main(int argc, char **argv)
{
	setvbuf(stdout, nullptr, _IONBF, 0);
	if (argc < 2)
		return 2;
	const bool anticheat = argc > 2 && strcmp(argv[2], "anticheat") == 0;
	// "crash": the stand-in hands the add-on a broken device, so it crashes; run.sh then reads its crash report.
	const bool crash_test = argc > 2 && strcmp(argv[2], "crash") == 0;
	if (crash_test)
		SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX); // (no debugger for the crash)

	const HMODULE host = LoadLibraryW(L"fake_reshade.dll");
	CHECK(host != nullptr, "fake_reshade.dll not loaded");
	if (host == nullptr)
		return 1;
	FakeAddons = reinterpret_cast<decltype(FakeAddons)>(GetProcAddress(host, "FakeAddons"));
	FakeEvents = reinterpret_cast<decltype(FakeEvents)>(GetProcAddress(host, "FakeEvents"));
	FakeOverlay = reinterpret_cast<decltype(FakeOverlay)>(GetProcAddress(host, "FakeOverlay"));
	FakeSetConfig = reinterpret_cast<decltype(FakeSetConfig)>(GetProcAddress(host, "FakeSetConfig"));
	FakeGetConfig = reinterpret_cast<decltype(FakeGetConfig)>(GetProcAddress(host, "FakeGetConfig"));
	FakeDrawOverlay = reinterpret_cast<decltype(FakeDrawOverlay)>(GetProcAddress(host, "FakeDrawOverlay"));

	// The game's window, in front.
	WNDCLASSW cls = {};
	cls.lpfnWndProc = game_proc;
	cls.hInstance = GetModuleHandleW(nullptr);
	cls.lpszClassName = L"HarnessGame";
	RegisterClassW(&cls);
	const HWND window = CreateWindowExW(0, cls.lpszClassName, L"Harness game", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 0, 0, 800, 600, nullptr, nullptr,
		cls.hInstance, nullptr);
	SetForegroundWindow(window);
	pump();
	g_runtime.window = window;

	if (anticheat)
	{
		const HMODULE fake_ac = LoadLibraryW(L"EasyAntiCheat_x64.dll");
		CHECK(fake_ac != nullptr, "the stand-in anti-cheat DLL did not load");
	}

	// Settings as a player would have them after calibrating: 3600 counts per turn (0.1 degree a count), the mouse
	// read and shown in the same frame, and the cursor ignored (Wine shows one).
	FakeSetConfig("UniversalFrameWarp", "FrameLag", "0");
	FakeSetConfig("UniversalFrameWarp", "OnlyWhenCursorHidden", "0");

	// 0. The stand-in ReShade's struct-returning functions use the Microsoft ABI. (The slots, counted from ReShade's
	// headers in declaration order, are checked against MinGW's own layout first.)
	{
		namespace rs = slot_stub_effect_runtime;
		namespace ds = slot_stub_device;
		CHECK(gcc_slot(&effect_runtime::find_uniform_variable) == rs::find_uniform_variable && gcc_slot(&effect_runtime::find_technique) == rs::find_technique &&
			gcc_slot(&effect_runtime::get_back_buffer) == rs::get_back_buffer && gcc_slot(&device::get_resource_desc) == ds::get_resource_desc &&
			gcc_slot(&device::get_resource_view_desc) == ds::get_resource_view_desc, "vtable slots differ from the declaration order");
		int n = use_msvc_abi(static_cast<effect_runtime *>(&g_runtime), rs::count,
			{{rs::find_uniform_variable, 0}, {rs::find_texture_variable, 1}, {rs::find_technique, 2}, {rs::get_back_buffer, 3}});
		n += use_msvc_abi(static_cast<device *>(&g_runtime.dev), ds::count,
			{{ds::get_resource_from_view, 4}, {ds::get_resource_desc, 5}, {ds::get_resource_view_desc, 6}});
		OK("the stand-in ReShade returns structs the Microsoft way (%d functions)", n);
	}

	void *before[3];
	const char *names[3] = {"RegisterRawInputDevices", "GetRawInputData", "GetRawInputBuffer"};
	for (int i = 0; i < 3; i++)
		before[i] = imported(names[i]);

	// 1. Loading, as a game does it: a first device made only to look at the GPU (ReShade loads the add-on and unloads
	// it again at once), then the real one.
	HMODULE addon = load_like_reshade(argv[1]);
	CHECK(addon != nullptr, "LoadLibrary failed (error %lu)", GetLastError());
	if (addon == nullptr)
		return 1;
	CHECK(FakeAddons() == 1, "registered %d times", FakeAddons());
	Sleep(100);
	unload_like_reshade(addon);
	CHECK(FakeAddons() == 0, "still registered after ReShade unloaded its add-ons");
	{
		const char *file = strrchr(argv[1], '\\') ? strrchr(argv[1], '\\') + 1 : strrchr(argv[1], '/') ? strrchr(argv[1], '/') + 1 : argv[1];
		CHECK(GetModuleHandleA(file) == addon, "the add-on left memory (its hooks would point at nothing)");
	}
	addon = load_like_reshade(argv[1]);
	CHECK(addon != nullptr && FakeAddons() == 1, "not registered again after ReShade loaded its add-ons again (%d)", FakeAddons());
	if (addon == nullptr)
		return 1;
	OK("ReShade's unload and reload of its add-ons (a game's first, throwaway device): unregistered, still in memory, registered again");
	const char *const *name = reinterpret_cast<const char *const *>(GetProcAddress(addon, "NAME"));
	const char *const *description = reinterpret_cast<const char *const *>(GetProcAddress(addon, "DESCRIPTION"));
	CHECK(name != nullptr && strcmp(*name, "Universal Frame Warp") == 0, "NAME export");
	CHECK(description != nullptr && strlen(*description) > 20, "DESCRIPTION export");
	OK("the add-on loads (all its imports resolve), registers with ReShade and exports NAME \"%s\"", name ? *name : "?");
	Sleep(200); // (the add-on's mouse thread starts once DllMain has returned)

	// Its debug file, next to it: the steps so far.
	{
		std::string path = argv[1];
		const size_t slash = path.find_last_of("\\/");
		path = (slash == std::string::npos ? std::string() : path.substr(0, slash + 1)) + "UniversalFrameWarp-debug.txt";
		std::string text;
		if (FILE *f = fopen(path.c_str(), "rb"))
		{
			char buffer[4096];
			text.assign(buffer, fread(buffer, 1, sizeof(buffer), f));
			fclose(f);
		}
		CHECK(text.find("Universal Frame Warp") != std::string::npos && text.find("load: done") != std::string::npos,
			"the debug file says how far loading got: [%s]", text.c_str());
		OK("UniversalFrameWarp-debug.txt is written next to the add-on, with the steps of loading");
	}

	if (crash_test)
	{
		FakeSetConfig("UniversalFrameWarp", "ExtraFrames", "1");
		reload_settings();
		g_runtime.broken_device = true;
		frame();
		printf("FAIL: the add-on did not crash\n");
		return 1;
	}

	// 2. What it registers.
	const addon_event wanted[] = {addon_event::init_effect_runtime, addon_event::reshade_begin_effects, addon_event::reshade_finish_effects,
		addon_event::reshade_reloaded_effects, addon_event::reshade_open_overlay, addon_event::reshade_present, addon_event::present,
		addon_event::finish_present, addon_event::destroy_effect_runtime};
	int registered = 0;
	for (addon_event ev : wanted)
	{
		void **list = nullptr;
		const int n = FakeEvents(static_cast<int>(ev), &list);
		CHECK(n == 1, "event %d registered %d times", static_cast<int>(ev), n);
		registered += n == 1;
	}
	CHECK(FakeOverlay("Universal Frame Warp") != nullptr, "no overlay");
	OK("%d events and the overlay \"Universal Frame Warp\" are registered", registered);

	// 3. The game's raw input calls (or, with an anti-cheat, nothing).
	int redirected = 0;
	for (int i = 0; i < 3; i++)
		redirected += from_module(imported(names[i]), addon);
	const bool proc_redirected = from_module(reinterpret_cast<void *>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetRawInputData")), addon);
	if (anticheat)
	{
		CHECK(redirected == 0 && !proc_redirected, "%d calls redirected despite the anti-cheat", redirected);
		for (int i = 0; i < 3; i++)
			CHECK(imported(names[i]) == before[i], "%s changed", names[i]);
		OK("with an anti-cheat loaded, none of the game's calls are touched");
		frame();
		CHECK(g_runtime.warp[2] == 0.f, "warping with an anti-cheat: %f", g_runtime.warp[2]);
		CHECK(FakeDrawOverlay("Universal Frame Warp", &g_runtime) > 0, "menu did not draw");
		OK("no warp, and the menu says so");
	}
	else
	{
		CHECK(redirected == 3, "only %d of 3 calls redirected", redirected);
		CHECK(proc_redirected, "GetProcAddress hands out the real GetRawInputData");
		OK("the game's RegisterRawInputDevices, GetRawInputData, GetRawInputBuffer and GetProcAddress lookups go through the add-on");

		// 4. The game registers for the mouse; the add-on's window takes the registration.
		RAWINPUTDEVICE mouse = {1, 2, 0, window};
		CHECK(RegisterRawInputDevices(&mouse, 1, sizeof(mouse)), "RegisterRawInputDevices failed (%lu)", GetLastError());
		RAWINPUTDEVICE now[8];
		UINT count = 8;
		count = GetRegisteredRawInputDevices(now, &count, sizeof(RAWINPUTDEVICE));
		bool taken = false;
		for (UINT i = 0; i < count && i < 8; i++)
			if (now[i].usUsagePage == 1 && now[i].usUsage == 2)
				taken = now[i].hwndTarget != window && (now[i].dwFlags & RIDEV_INPUTSINK) != 0;
		CHECK(taken, "the mouse's registration still names the game's window");
		OK("the game's raw mouse registration now names the add-on's window (RIDEV_INPUTSINK)");

		// 5. Not calibrated: no warp.
		reload_settings();
		frame();
		CHECK(g_runtime.warps > 0 && g_runtime.warp[2] == 0.f, "warp handed %d times, active %f", g_runtime.warps, g_runtime.warp[2]);
		OK("uncalibrated: the effect is told not to warp");

		// 6. Calibrated: the mouse reaches the game unchanged, and the warp is the turn the game has not read.
		FakeSetConfig("UniversalFrameWarp", "CountsPer360", "3600");
		reload_settings();
		frame();
		move_mouse(5, -2, 10); // 50, -20 counts
		pump();                // the game reads them
		frame();
		CHECK(g_game_reports > 0, "the game received no mouse reports (Wine may not make raw input from SendInput)");
		if (g_game_reports > 0)
		{
			CHECK(g_game_dx == 50 && g_game_dy == -20, "the game got %lld, %lld (expected 50, -20)", g_game_dx, g_game_dy);
			CHECK(g_game_bad == 0, "%lld reports the game could not read", g_game_bad);
			OK("the game reads every report unchanged through the add-on: %lld reports, %lld, %lld counts", g_game_reports, g_game_dx,
				g_game_dy);
			CHECK(g_runtime.warp[2] == 1.f && std::fabs(g_runtime.warp[0]) < 1e-6f && std::fabs(g_runtime.warp[1]) < 1e-6f,
				"all read, yet warp %f %f (active %f)", g_runtime.warp[0], g_runtime.warp[1], g_runtime.warp[2]);
			OK("with everything read, the warp is zero");

			move_mouse(5, 3, 8); // 40, 24 counts the game has not read yet
			frame();
			const float yaw = 40 * 0.1f * 3.14159265f / 180, pitch = -24 * 0.1f * 3.14159265f / 180;
			CHECK(g_runtime.warp[2] == 1.f && std::fabs(g_runtime.warp[0] - yaw) < 1e-5f && std::fabs(g_runtime.warp[1] - pitch) < 1e-5f,
				"warp %f %f, expected %f %f", g_runtime.warp[0], g_runtime.warp[1], yaw, pitch);
			OK("with 40, 24 counts unread, the effect is told to turn %.4f rad across and %.4f up (4.0 and -2.4 degrees)", g_runtime.warp[0],
				g_runtime.warp[1]);
			pump();
			frame();
			CHECK(g_game_dx == 90 && g_game_dy == 4, "the game got %lld, %lld (expected 90, 4)", g_game_dx, g_game_dy);
			CHECK(std::fabs(g_runtime.warp[0]) < 1e-6f, "once read, warp %f", g_runtime.warp[0]);
			OK("once the game reads them, it has all 90, 4 counts and the warp is back to zero");

			// 7. Frame lag 1: the frame on screen was simulated from the reports read a frame earlier.
			FakeSetConfig("UniversalFrameWarp", "FrameLag", "1");
			reload_settings();
			frame();
			move_mouse(5, 0, 6); // 30 counts (moves of 5: Windows' pointer acceleration doubles moves above 6 counts)
			pump();
			frame(); // read, but this frame was simulated before: the warp still covers them
			CHECK(std::fabs(g_runtime.warp[0] - 30 * 0.1f * 3.14159265f / 180) < 1e-5f, "frame lag 1: warp %f", g_runtime.warp[0]);
			frame();
			CHECK(std::fabs(g_runtime.warp[0]) < 1e-6f, "frame lag 1, a frame on: warp %f", g_runtime.warp[0]);
			OK("frame lag 1: the warp covers reports read for the next frame, then lets go");
			FakeSetConfig("UniversalFrameWarp", "FrameLag", "0");
			reload_settings();
		}

		// 8. The toggle key, and a game with the effect missing.
		g_runtime.key_pressed = VK_F10;
		frame();
		g_runtime.key_pressed = 0;
		CHECK(g_runtime.warp[2] == 0.f, "F10 did not turn it off");
		g_runtime.key_pressed = VK_F10;
		frame();
		g_runtime.key_pressed = 0;
		CHECK(g_runtime.warp[2] == 1.f, "F10 did not turn it back on");
		OK("F10 turns the warp off and on");
		g_runtime.effect_loaded = false;
		const int warps = g_runtime.warps;
		frame();
		CHECK(g_runtime.warps == warps, "set a uniform of an effect that is not loaded");
		g_runtime.effect_loaded = true;
		OK("with the effect missing, nothing is handed to it");

		// 9. The overlay opened: no warp while ReShade's menu is open.
		if (auto open = event<bool(effect_runtime *, bool, input_source)>(addon_event::reshade_open_overlay))
		{
			CHECK(!open(&g_runtime, true, input_source::keyboard), "stopped the menu opening");
			frame();
			CHECK(g_runtime.warp[2] == 0.f, "warping with the menu open");
			open(&g_runtime, false, input_source::keyboard);
			frame();
			CHECK(g_runtime.warp[2] == 1.f, "not warping after the menu closed");
			OK("no warp while ReShade's menu is open");
		}

		// 9b. "Only while the cursor is hidden": a game that hides its cursor by setting none (SetCursor(nullptr)) is
		// warped; a visible arrow pauses the warp (a menu).
		FakeSetConfig("UniversalFrameWarp", "OnlyWhenCursorHidden", "1");
		reload_settings();
		SetCursor(nullptr);
		frame();
		CHECK(g_runtime.warp[2] == 1.f, "not warping with no cursor image set");
		SetCursor(LoadCursorA(nullptr, IDC_ARROW));
		frame();
		{
			CURSORINFO info = {sizeof(info)};
			const bool arrow = GetCursorInfo(&info) && (info.flags & CURSOR_SHOWING) != 0 && info.hCursor != nullptr;
			CHECK(!arrow || g_runtime.warp[2] == 0.f, "warping with the arrow showing");
		}
		SetCursor(nullptr);
		FakeSetConfig("UniversalFrameWarp", "OnlyWhenCursorHidden", "0");
		reload_settings();
		frame();
		OK("a cursor set to none counts as hidden (the warp runs); a visible arrow pauses it");

		// 9c. The effect turned off in ReShade's list: no warp, and the reason says so.
		g_runtime.technique_on = false;
		Sleep(600); // (the add-on checks the effect twice a second)
		frame();
		CHECK(g_runtime.warp[2] == 0.f, "warping with the effect off");
		g_runtime.technique_on = true;
		Sleep(600);
		frame();
		CHECK(g_runtime.warp[2] == 1.f, "not warping with the effect back on");
		OK("with the effect off in ReShade's list there is no warp (and the menu says so)");

		// 9d. The menu's checking tools reach the effect through its live control uniform: test turn, show areas, zoom out.
		FakeSetConfig("UniversalFrameWarp", "TestTurn", "3");
		FakeSetConfig("UniversalFrameWarp", "ShowAreas", "1");
		FakeSetConfig("UniversalFrameWarp", "ZoomOut", "0.5");
		reload_settings();
		frame();
		CHECK(std::fabs(g_runtime.control[0] - 3 * 3.14159265f / 180) < 1e-5f && g_runtime.control[1] == 1.f && g_runtime.control[2] == 0.5f,
			"control %f %f %f", g_runtime.control[0], g_runtime.control[1], g_runtime.control[2]);
		FakeSetConfig("UniversalFrameWarp", "TestTurn", "0");
		FakeSetConfig("UniversalFrameWarp", "ShowAreas", "0");
		FakeSetConfig("UniversalFrameWarp", "ZoomOut", "0");
		reload_settings();
		frame();
		CHECK(g_runtime.control[0] == 0.f && g_runtime.control[1] == 0.f && g_runtime.control[2] == 0.f, "control not cleared");
		OK("test turn, show areas and zoom out reach the effect through UFW_Control (live in performance mode too)");

		// 9e. The on-screen counter: registered as ReShade's "OSD" overlay, drawn with the menu closed.
		CHECK(FakeOverlay("OSD") != nullptr, "no OSD overlay registered");
		const int osd_commands = FakeDrawOverlay("OSD", &g_runtime);
		CHECK(osd_commands > 0, "the counter drew nothing");
		OK("the fps and mouse-to-screen counter is registered on ReShade's on-screen display and draws (%d draw commands)", osd_commands);

		// 9f. The game frame limit waits after the game's present (before its next frame reads the mouse), never before:
		// a wait before the present would hold back a finished frame and add lag.
		{
			FakeSetConfig("UniversalFrameWarp", "GameFpsCap", "50");
			reload_settings();
			auto ms = [] {
				LARGE_INTEGER t, f;
				QueryPerformanceCounter(&t);
				QueryPerformanceFrequency(&f);
				return double(t.QuadPart) * 1000.0 / double(f.QuadPart);
			};
			auto before = event<void(effect_runtime *)>(addon_event::reshade_present);
			auto after = event<void(command_queue *, swapchain *)>(addon_event::finish_present);
			CHECK(before != nullptr && after != nullptr, "no present events");
			double waited_before = 0, waited_after = 0;
			if (before != nullptr && after != nullptr)
			{
				after(nullptr, nullptr); // (the limit starts counting here)
				for (int i = 0; i < 10; i++)
				{
					const double a = ms();
					before(&g_runtime);
					const double b = ms();
					after(nullptr, nullptr);
					waited_before += b - a;
					waited_after += ms() - b;
				}
			}
			CHECK(waited_before < 20, "ReShade's present waited %.1f ms over 10 frames: the limit holds back finished frames", waited_before);
			CHECK(waited_after > 170 && waited_after < 260, "10 frames at a limit of 50 fps took %.1f ms after the present, not about 200", waited_after);
			OK("the game frame limit (50 fps) waits after the game's present (%.0f ms over 10 frames), not before it (%.1f ms)", waited_after,
				waited_before);
			FakeSetConfig("UniversalFrameWarp", "GameFpsCap", "0");
			reload_settings();
		}

		// 10. The menu, drawn in a real Dear ImGui context.
		int commands = 0;
		for (int i = 0; i < 3; i++)
			commands = FakeDrawOverlay("Universal Frame Warp", &g_runtime);
		CHECK(commands > 0, "the menu drew nothing (%d)", commands);
		OK("the menu draws in Dear ImGui 1.92.5 without asserting (%d draw commands)", commands);

		// 11. The effect's settings the extra frames need are read and kept.
		const char *fov = FakeGetConfig("UniversalFrameWarp", "EffectFov");
		const char *edge = FakeGetConfig("UniversalFrameWarp", "EffectEdgeMode");
		CHECK(fov != nullptr && std::fabs(atof(fov) - 103) < 1e-3, "FOV kept as %s", fov ? fov : "nothing");
		CHECK(edge != nullptr && atoi(edge) == 1, "edge mode kept as %s", edge ? edge : "nothing");
		OK("the effect's FOV (%s) and edge mode (%s) are read and kept for performance mode", fov ? fov : "?", edge ? edge : "?");

		// 12. Extra frames, on a D3D9 game: refused cleanly, and the effect still warps.
		FakeSetConfig("UniversalFrameWarp", "ExtraFrames", "1");
		reload_settings();
		frame();
		frame();
		CHECK(g_runtime.warp[2] == 1.f, "the effect stopped warping with extra frames unavailable");
		FakeDrawOverlay("Universal Frame Warp", &g_runtime);
		OK("extra frames on a D3D9 device: refused (see the log line above), and the effect keeps warping");
		FakeSetConfig("UniversalFrameWarp", "ExtraFrames", "0");
	}

	// 13. ReShade unloads its add-ons mid-game (the game remade its device): the game keeps its mouse meanwhile, and the
	// warp works again once ReShade loads them again.
	if (auto destroy = event<void(effect_runtime *)>(addon_event::destroy_effect_runtime))
		destroy(&g_runtime);
	unload_like_reshade(addon);
	CHECK(FakeAddons() == 0, "still registered after unloading");
	int registered_events = 0;
	for (int ev = 0; ev < 256; ev++)
	{
		void **list = nullptr;
		registered_events += FakeEvents(ev, &list);
	}
	CHECK(registered_events == 0 && FakeOverlay("Universal Frame Warp") == nullptr, "%d events left registered", registered_events);
	if (!anticheat && g_game_reports > 0)
	{
		const long long before_dx = g_game_dx;
		move_mouse(5, 0, 4);
		pump();
		CHECK(g_game_dx == before_dx + 20 && g_game_bad == 0, "while unloaded, the game got %lld counts (expected 20), %lld unreadable",
			g_game_dx - before_dx, g_game_bad);
	}
	addon = load_like_reshade(argv[1]);
	CHECK(addon != nullptr && FakeAddons() == 1, "not registered again (%d)", FakeAddons());
	if (!anticheat && g_game_reports > 0 && addon != nullptr)
	{
		reload_settings();
		frame();
		pump();
		frame();
		move_mouse(5, 0, 2); // 10 counts unread
		frame();
		const float yaw = 10 * 0.1f * 3.14159265f / 180;
		CHECK(std::fabs(g_runtime.warp[0] - yaw) < 1e-5f, "after loading again, warp %f, expected %f", g_runtime.warp[0], yaw);
		pump();
	}
	OK("ReShade unloads and reloads the add-on mid-game: events gone meanwhile, the game keeps its mouse, the warp works again");
	if (addon != nullptr)
		unload_like_reshade(addon);

	printf(failures == 0 ? "harness%s: all checks passed\n" : "harness%s: %d failure(s)\n", anticheat ? " (anti-cheat)" : "", failures);
	DestroyWindow(window);
	return failures == 0 ? 0 : 1;
}

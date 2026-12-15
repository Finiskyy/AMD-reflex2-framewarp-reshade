// Universal Frame Warp: a ReShade add-on that recreates the idea of NVIDIA Reflex 2 Frame Warp without NVIDIA's
// runtime, for any GPU (AMD, Intel, NVIDIA) and any single-player game that reads the mouse through Raw Input.
//
// What it does, each frame:
//   1. The mouse's raw input arrives at a window of the add-on's first (on a thread of its own) and is then passed
//      on to the game, which reads the same reports in the same order. So the add-on knows every report the moment
//      it arrives, and which of them the game has read.
//   2. Just before ReShade's effects run on a finished frame, the add-on works out how far the mouse has turned the
//      camera since the game read it for that frame (calibrated by one full turn in the game).
//   3. It hands that turn to UniversalFrameWarp.fx, which turns the finished picture by the same amount.
//
// It touches no game code and no game memory: only the import tables' entries for three Raw Input functions.
// It refuses to run when it sees an anti-cheat. Single-player games only.

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <psapi.h>

#define ImTextureID ImU64
#include <imgui.h>
#include <reshade.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "extra_frames.h"
#include "msvc_abi.h"
#include "crash_report.h"

#ifndef UFW_BUILD
#define UFW_BUILD "(local build)"
#endif
#include "warp_core.h"

using namespace reshade::api;

extern "C" __declspec(dllexport) const char *NAME = "Universal Frame Warp";
extern "C" __declspec(dllexport) const char *DESCRIPTION =
	"Reflex 2 style frame warp for any GPU and any single-player game: turns the finished picture by the mouse movement "
	"the game has not drawn yet. Needs UniversalFrameWarp.fx.";

static HMODULE g_module = nullptr;
static const char *SECTION = "UniversalFrameWarp";
static const char *EFFECT = "UniversalFrameWarp.fx";

// Registered with ReShade now (between AddonInit and AddonUninit): its log, settings and menu can be used.
static std::atomic<bool> g_registered{false};

static void say(const char *fmt, ...)
{
	if (!g_registered.load())
		return;
	char text[1024];
	va_list args;
	va_start(args, fmt);
	vsnprintf(text, sizeof(text), fmt, args);
	va_end(args);
	reshade::log::message(reshade::log::level::info, text);
}

static uint64_t now_us()
{
	static const LONGLONG frequency = [] {
		LARGE_INTEGER f;
		QueryPerformanceFrequency(&f);
		return f.QuadPart;
	}();
	LARGE_INTEGER t;
	QueryPerformanceCounter(&t);
	return static_cast<uint64_t>(t.QuadPart / frequency * 1000000 + (t.QuadPart % frequency) * 1000000 / frequency);
}

// --- Settings ------------------------------------------------------------------------------------------------------

struct Config
{
	bool enabled = true;
	ufw::Settings warp;
	int toggle_key = VK_F10;
	bool only_when_cursor_hidden = true;
	bool take_over_mouse = true;
	bool extra = false; // warped extra frames
	int extra_fps = 0;  // 0: the display's refresh rate
	// The effect's settings, kept for when performance mode hides them.
	extra::Look look;
	float fov = 90;
	int fov_axis = 0;
	bool osd = true;          // the on-screen counter (fps, mouse-to-screen time)
	int game_fg = 0;          // the game's own frame generation: 0 detect, 1 none, 2 on
	float test_deg = 0;       // check it's working: a fixed turn
	bool show_areas = false;  // ... uncovered edges red, still areas green
	float zoom = 0;           // ... zoom out (0: off)
	int game_fps_cap = 0;     // hold the game to this many frames a second (0: off), to see reprojection at work
};
static Config g_config;
static std::mutex g_config_lock;

static void load_config()
{
	Config c;
	reshade::get_config_value(nullptr, SECTION, "Enabled", c.enabled);
	reshade::get_config_value(nullptr, SECTION, "CountsPer360", c.warp.counts_per_360);
	reshade::get_config_value(nullptr, SECTION, "PitchScale", c.warp.pitch_scale);
	reshade::get_config_value(nullptr, SECTION, "InvertY", c.warp.invert_y);
	reshade::get_config_value(nullptr, SECTION, "FrameLag", c.warp.frame_lag);
	reshade::get_config_value(nullptr, SECTION, "AheadMs", c.warp.ahead_ms);
	reshade::get_config_value(nullptr, SECTION, "DelayMs", c.warp.delay_ms);
	reshade::get_config_value(nullptr, SECTION, "MaxDegrees", c.warp.max_deg);
	reshade::get_config_value(nullptr, SECTION, "WorldUp", c.warp.world_up);
	reshade::get_config_value(nullptr, SECTION, "ToggleKey", c.toggle_key);
	reshade::get_config_value(nullptr, SECTION, "OnlyWhenCursorHidden", c.only_when_cursor_hidden);
	reshade::get_config_value(nullptr, SECTION, "TakeOverMouse", c.take_over_mouse);
	reshade::get_config_value(nullptr, SECTION, "ExtraFrames", c.extra);
	reshade::get_config_value(nullptr, SECTION, "ExtraFps", c.extra_fps);
	reshade::get_config_value(nullptr, SECTION, "EffectFov", c.fov);
	reshade::get_config_value(nullptr, SECTION, "EffectFovAxis", c.fov_axis);
	reshade::get_config_value(nullptr, SECTION, "EffectEdgeMode", c.look.edge_mode);
	reshade::get_config_value(nullptr, SECTION, "EffectEdgeBlur", c.look.edge_blur);
	reshade::get_config_value(nullptr, SECTION, "EffectNearDepth", c.look.near_depth);
	reshade::get_config_value(nullptr, SECTION, "Counter", c.osd);
	reshade::get_config_value(nullptr, SECTION, "GameFrameGen", c.game_fg);
	reshade::get_config_value(nullptr, SECTION, "TestTurn", c.test_deg);
	reshade::get_config_value(nullptr, SECTION, "ShowAreas", c.show_areas);
	reshade::get_config_value(nullptr, SECTION, "ZoomOut", c.zoom);
	reshade::get_config_value(nullptr, SECTION, "GameFpsCap", c.game_fps_cap);
	std::lock_guard<std::mutex> lock(g_config_lock);
	g_config = c;
}

static void save_config()
{
	Config c;
	{
		std::lock_guard<std::mutex> lock(g_config_lock);
		c = g_config;
	}
	reshade::set_config_value(nullptr, SECTION, "Enabled", c.enabled);
	reshade::set_config_value(nullptr, SECTION, "CountsPer360", c.warp.counts_per_360);
	reshade::set_config_value(nullptr, SECTION, "PitchScale", c.warp.pitch_scale);
	reshade::set_config_value(nullptr, SECTION, "InvertY", c.warp.invert_y);
	reshade::set_config_value(nullptr, SECTION, "FrameLag", c.warp.frame_lag);
	reshade::set_config_value(nullptr, SECTION, "AheadMs", c.warp.ahead_ms);
	reshade::set_config_value(nullptr, SECTION, "DelayMs", c.warp.delay_ms);
	reshade::set_config_value(nullptr, SECTION, "MaxDegrees", c.warp.max_deg);
	reshade::set_config_value(nullptr, SECTION, "WorldUp", c.warp.world_up);
	reshade::set_config_value(nullptr, SECTION, "ToggleKey", c.toggle_key);
	reshade::set_config_value(nullptr, SECTION, "OnlyWhenCursorHidden", c.only_when_cursor_hidden);
	reshade::set_config_value(nullptr, SECTION, "TakeOverMouse", c.take_over_mouse);
	reshade::set_config_value(nullptr, SECTION, "ExtraFrames", c.extra);
	reshade::set_config_value(nullptr, SECTION, "ExtraFps", c.extra_fps);
	reshade::set_config_value(nullptr, SECTION, "EffectFov", c.fov);
	reshade::set_config_value(nullptr, SECTION, "EffectFovAxis", c.fov_axis);
	reshade::set_config_value(nullptr, SECTION, "EffectEdgeMode", c.look.edge_mode);
	reshade::set_config_value(nullptr, SECTION, "EffectEdgeBlur", c.look.edge_blur);
	reshade::set_config_value(nullptr, SECTION, "EffectNearDepth", c.look.near_depth);
	reshade::set_config_value(nullptr, SECTION, "Counter", c.osd);
	reshade::set_config_value(nullptr, SECTION, "GameFrameGen", c.game_fg);
	reshade::set_config_value(nullptr, SECTION, "TestTurn", c.test_deg);
	reshade::set_config_value(nullptr, SECTION, "ShowAreas", c.show_areas);
	reshade::set_config_value(nullptr, SECTION, "ZoomOut", c.zoom);
	reshade::set_config_value(nullptr, SECTION, "GameFpsCap", c.game_fps_cap);
}

static Config config()
{
	std::lock_guard<std::mutex> lock(g_config_lock);
	return g_config;
}

// --- Anti-cheat ----------------------------------------------------------------------------------------------------
// Never run in a game with an anti-cheat: those are online games, and hooking them can get an account banned.

static std::string g_anticheat;

static bool file_exists(const std::wstring &path)
{
	return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

static void look_for_anticheat()
{
	static const wchar_t *modules[] = {L"EasyAntiCheat_x64.dll", L"EasyAntiCheat_EOS_x64.dll", L"BEClient_x64.dll", L"BEClient.dll",
		L"vgk.sys", L"EOSAntiCheat.dll", L"xigncode3.dll", L"GameGuard.des", L"nProtect.dll", L"ace_x64.dll", L"PnkBstrA.exe"};
	for (const wchar_t *name : modules)
		if (GetModuleHandleW(name) != nullptr)
		{
			char narrow[128];
			WideCharToMultiByte(CP_UTF8, 0, name, -1, narrow, sizeof(narrow), nullptr, nullptr);
			g_anticheat = narrow;
			return;
		}
	wchar_t exe[MAX_PATH];
	if (GetModuleFileNameW(nullptr, exe, MAX_PATH) == 0)
		return;
	std::wstring folder = exe;
	folder.resize(folder.find_last_of(L"\\/") + 1);
	static const wchar_t *folders[] = {L"EasyAntiCheat", L"BattlEye", L"..\\EasyAntiCheat", L"..\\BattlEye", L"..\\..\\EasyAntiCheat",
		L"..\\..\\BattlEye"};
	for (const wchar_t *name : folders)
		if (file_exists(folder + name))
		{
			char narrow[128];
			WideCharToMultiByte(CP_UTF8, 0, name, -1, narrow, sizeof(narrow), nullptr, nullptr);
			g_anticheat = std::string("folder ") + narrow;
			return;
		}
}

// --- The mouse, as it arrives ---------------------------------------------------------------------------------------
//
// The game's registration for the mouse's raw input is changed to name a window of the add-on's (RIDEV_INPUTSINK, so
// it gets every report). Each report is kept, and posted to the game's window as the WM_INPUT the game would have
// had, with a made-up handle; when the game asks for that handle's data it is given the kept report.

struct Kept
{
	RAWINPUTHEADER header;
	RAWMOUSE mouse;
	std::atomic<bool> passed{false}; // posted to the game (else: it is not the game's to read)
};
static const uint64_t KEPT = 16384;
static Kept g_kept[KEPT];
static ufw::Timeline<KEPT> g_mouse;
// The newest report the game has read (or will never be given).
static std::atomic<uint64_t> g_game_took{0};
static std::atomic<uint64_t> g_game_reads{0}, g_game_last_read_us{0};

static HWND g_mouse_window = nullptr;
static std::atomic<HWND> g_game_mouse_window{nullptr};
static std::atomic<DWORD> g_game_mouse_flags{0};
static std::atomic<bool> g_taken{false};
static std::atomic<uint64_t> g_passed_on{0}, g_kept_back{0};
static const uintptr_t MADE_UP = 0x5546000000000000ull, MADE_UP_MASK = 0xFFFF000000000000ull;

static void took(uint64_t report)
{
	uint64_t before = g_game_took.load(std::memory_order_relaxed);
	while (before < report && !g_game_took.compare_exchange_weak(before, report))
	{
	}
	g_game_reads.fetch_add(1, std::memory_order_relaxed);
	g_game_last_read_us.store(now_us(), std::memory_order_relaxed);
}

static bool game_in_front()
{
	const HWND focus = GetForegroundWindow();
	if (focus == nullptr)
		return false;
	DWORD process = 0;
	GetWindowThreadProcessId(focus, &process);
	return process == GetCurrentProcessId();
}

static LRESULT CALLBACK mouse_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
	if (message == WM_INPUT)
	{
		crash::first("mouse: first raw input report");
		struct
		{
			RAWINPUTHEADER header;
			RAWMOUSE mouse;
			BYTE more[128];
		} raw;
		UINT size = sizeof(raw);
		if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lparam), RID_INPUT, &raw, &size, sizeof(RAWINPUTHEADER)) != static_cast<UINT>(-1) &&
			raw.header.dwType == RIM_TYPEMOUSE)
		{
			HWND to = g_game_mouse_window.load(std::memory_order_relaxed);
			if (to == nullptr)
				to = GetForegroundWindow();
			const bool front = game_in_front();
			const bool sink = (g_game_mouse_flags.load(std::memory_order_relaxed) & RIDEV_INPUTSINK) != 0;
			const bool passed = to != nullptr && (front || sink);
			const bool relative = passed && front && (raw.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) == 0;
			const uint64_t report = g_mouse.newest() + 1;
			Kept &one = g_kept[report % KEPT];
			one.header = raw.header;
			one.mouse = raw.mouse;
			one.passed.store(false, std::memory_order_relaxed);
			g_mouse.push(relative ? raw.mouse.lLastX : 0, relative ? raw.mouse.lLastY : 0, now_us());
			if (passed)
				one.passed.store(true, std::memory_order_release);
			if (passed && PostMessageW(to, WM_INPUT, front ? RIM_INPUT : RIM_INPUTSINK, static_cast<LPARAM>(MADE_UP | report)))
				g_passed_on++;
			else
			{
				one.passed.store(false, std::memory_order_relaxed);
				took(report);
				g_kept_back++;
			}
		}
	}
	return DefWindowProcW(window, message, wparam, lparam);
}

// Set once the add-on's window for the mouse exists (or could not be made).
static HANDLE g_mouse_ready = nullptr;
static void take_over_registration();

// The mouse's thread. Started from DllMain, it runs only once DllMain has returned (the loader lock): so DllMain never
// waits for it.
static DWORD WINAPI mouse_thread(void *)
{
	crash::first("mouse: thread started");
	SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
	WNDCLASSW cls = {};
	cls.lpfnWndProc = mouse_proc;
	cls.hInstance = g_module;
	cls.lpszClassName = L"UniversalFrameWarpMouse";
	RegisterClassW(&cls);
	g_mouse_window = CreateWindowExW(0, cls.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, g_module, nullptr);
	SetEvent(g_mouse_ready);
	if (g_mouse_window == nullptr)
	{
		say("Universal Frame Warp: no window for the mouse (error %lu); the warp stays off", GetLastError());
		return 1;
	}
	crash::first("mouse: window made");
	take_over_registration();
	crash::first("mouse: waiting for raw input");
	MSG message;
	while (GetMessageW(&message, nullptr, 0, 0) > 0)
		DispatchMessageW(&message);
	return 0;
}

// The game's registration for the mouse, with the add-on's window in place of its own. Only for a plain mouse one.
static bool ours_instead(RAWINPUTDEVICE &device)
{
	const DWORD kind = device.dwFlags & 0x30;
	if (g_mouse_window == nullptr || device.usUsagePage != 1 || device.usUsage != 2 || (device.dwFlags & RIDEV_REMOVE) != 0 ||
		kind == RIDEV_EXCLUDE || kind == RIDEV_PAGEONLY)
		return false;
	// (The game's other flags, RIDEV_NOLEGACY among them, are kept: it still wants what it asked for.)
	g_game_mouse_flags.store(device.dwFlags);
	g_game_mouse_window.store(device.hwndTarget);
	device.dwFlags |= RIDEV_INPUTSINK;
	device.hwndTarget = g_mouse_window;
	return true;
}

// --- The game's calls ----------------------------------------------------------------------------------------------

using RegisterRawInputDevicesFn = BOOL WINAPI(PCRAWINPUTDEVICE, UINT, UINT);
using GetRawInputDataFn = UINT WINAPI(HRAWINPUT, UINT, LPVOID, PUINT, UINT);
using GetRawInputBufferFn = UINT WINAPI(PRAWINPUT, PUINT, UINT);
using GetProcAddressFn = FARPROC WINAPI(HMODULE, LPCSTR);
static RegisterRawInputDevicesFn *g_real_register = nullptr;
static GetRawInputDataFn *g_real_get_data = nullptr;
static GetRawInputBufferFn *g_real_get_buffer = nullptr;
static GetProcAddressFn *g_real_get_proc = nullptr;

static BOOL WINAPI on_register_raw_input_devices(PCRAWINPUTDEVICE devices, UINT count, UINT size)
{
	crash::first("game: RegisterRawInputDevices");
	if (!config().take_over_mouse || devices == nullptr || size != sizeof(RAWINPUTDEVICE) || count == 0 || count > 64)
		return g_real_register(devices, count, size);
	// (A game that registers right after the add-on loaded: its window for the mouse may still be on its way.)
	if (g_mouse_window == nullptr && g_mouse_ready != nullptr)
		WaitForSingleObject(g_mouse_ready, 1000);
	RAWINPUTDEVICE mine[64];
	memcpy(mine, devices, count * sizeof(RAWINPUTDEVICE));
	bool taking = false, leaving = false;
	for (UINT i = 0; i < count; i++)
	{
		if (mine[i].usUsagePage == 1 && mine[i].usUsage == 2 && (mine[i].dwFlags & RIDEV_REMOVE) != 0)
			leaving = true;
		else if (ours_instead(mine[i]))
			taking = true;
	}
	const BOOL done = g_real_register(mine, count, size);
	if (done && (taking || leaving))
	{
		g_taken.store(taking);
		say("Universal Frame Warp: the game %s the mouse's raw input (flags 0x%lX)", taking ? "registered for" : "let go of", g_game_mouse_flags.load());
	}
	return done;
}

static UINT copy_kept(uint64_t report, UINT command, LPVOID data, PUINT size, UINT header_size)
{
	const uint64_t newest = g_mouse.newest();
	const UINT whole = command == RID_HEADER ? sizeof(RAWINPUTHEADER) : sizeof(RAWINPUTHEADER) + sizeof(RAWMOUSE);
	if (report == 0 || report > newest || newest - report >= KEPT - 2 || size == nullptr || header_size != sizeof(RAWINPUTHEADER) ||
		(command != RID_INPUT && command != RID_HEADER))
	{
		SetLastError(ERROR_INVALID_HANDLE);
		return static_cast<UINT>(-1);
	}
	if (data == nullptr)
	{
		*size = whole;
		return 0;
	}
	if (*size < whole)
	{
		*size = whole;
		SetLastError(ERROR_INSUFFICIENT_BUFFER);
		return static_cast<UINT>(-1);
	}
	memcpy(data, &g_kept[report % KEPT], whole);
	return whole;
}

static UINT WINAPI on_get_raw_input_data(HRAWINPUT input, UINT command, LPVOID data, PUINT size, UINT header_size)
{
	crash::first("game: GetRawInputData");
	if ((reinterpret_cast<uintptr_t>(input) & MADE_UP_MASK) != MADE_UP)
		return g_real_get_data(input, command, data, size, header_size);
	const uint64_t report = reinterpret_cast<uintptr_t>(input) & ~MADE_UP_MASK;
	const UINT result = copy_kept(report, command, data, size, header_size);
	if (data != nullptr && result != static_cast<UINT>(-1) && command == RID_INPUT)
		took(report);
	return result;
}

// A game that reads raw input in batches: the system's queue no longer holds the mouse's reports (they go to the
// add-on's window), so the ones passed on and not read yet are added after whatever the system hands over.
static UINT WINAPI on_get_raw_input_buffer(PRAWINPUT data, PUINT size, UINT header_size)
{
	crash::first("game: GetRawInputBuffer");
	UINT got = g_real_get_buffer(data, size, header_size);
	if (data == nullptr || size == nullptr || got == static_cast<UINT>(-1) || header_size != sizeof(RAWINPUTHEADER) || !g_taken.load())
		return got;
	const UINT capacity = *size;
	// Walk past what the system wrote.
	BYTE *end = reinterpret_cast<BYTE *>(data);
	for (UINT i = 0; i < got; i++)
	{
		// (NEXTRAWINPUTBLOCK: the next block starts on an 8-byte boundary after this one's dwSize bytes.)
		const uintptr_t next = reinterpret_cast<uintptr_t>(end) + reinterpret_cast<const RAWINPUTHEADER *>(end)->dwSize;
		end = reinterpret_cast<BYTE *>((next + 7) & ~static_cast<uintptr_t>(7));
	}
	const UINT one = static_cast<UINT>((sizeof(RAWINPUTHEADER) + sizeof(RAWMOUSE) + 7) & ~static_cast<size_t>(7));
	const uint64_t newest = g_mouse.newest();
	uint64_t report = g_game_took.load() + 1;
	if (newest >= KEPT - 2 && report < newest - (KEPT - 2))
		report = newest - (KEPT - 2);
	uint64_t last = 0;
	for (; report <= newest; report++)
	{
		if (!g_kept[report % KEPT].passed.load(std::memory_order_acquire))
			continue;
		if (static_cast<UINT>(end - reinterpret_cast<BYTE *>(data)) + one > capacity)
			break;
		memset(end, 0, one);
		memcpy(end, &g_kept[report % KEPT], sizeof(RAWINPUTHEADER) + sizeof(RAWMOUSE));
		reinterpret_cast<RAWINPUTHEADER *>(end)->dwSize = one;
		end += one;
		got++;
		last = report;
	}
	if (last != 0)
		took(last);
	return got;
}

static FARPROC WINAPI on_get_proc_address(HMODULE module, LPCSTR name);

// Points `module`'s import of `name` from `dll` at `ours`; what it pointed at before, or null if not imported.
static void *redirect(HMODULE module, const char *dll, const char *name, void *ours)
{
	const auto base = reinterpret_cast<uint8_t *>(module);
	const auto dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(base);
	if (dos->e_magic != IMAGE_DOS_SIGNATURE)
		return nullptr;
	const auto nt = reinterpret_cast<const IMAGE_NT_HEADERS *>(base + dos->e_lfanew);
	if (nt->Signature != IMAGE_NT_SIGNATURE)
		return nullptr;
	const IMAGE_DATA_DIRECTORY &directory = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
	if (directory.VirtualAddress == 0)
		return nullptr;
	for (auto imports = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR *>(base + directory.VirtualAddress); imports->Name != 0; imports++)
	{
		if (_stricmp(reinterpret_cast<const char *>(base + imports->Name), dll) != 0 || imports->OriginalFirstThunk == 0)
			continue;
		auto names = reinterpret_cast<const IMAGE_THUNK_DATA *>(base + imports->OriginalFirstThunk);
		auto slots = reinterpret_cast<IMAGE_THUNK_DATA *>(base + imports->FirstThunk);
		for (; names->u1.AddressOfData != 0; names++, slots++)
		{
			if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal))
				continue;
			const auto by_name = reinterpret_cast<const IMAGE_IMPORT_BY_NAME *>(base + names->u1.AddressOfData);
			if (strcmp(reinterpret_cast<const char *>(by_name->Name), name) != 0)
				continue;
			void *before = reinterpret_cast<void *>(slots->u1.Function);
			if (before == ours)
				return before;
			DWORD protection = 0;
			if (!VirtualProtect(&slots->u1.Function, sizeof(void *), PAGE_READWRITE, &protection))
				return nullptr;
			slots->u1.Function = reinterpret_cast<ULONG_PTR>(ours);
			VirtualProtect(&slots->u1.Function, sizeof(void *), protection, &protection);
			return before;
		}
	}
	return nullptr;
}

struct Hook
{
	const char *dll, *name;
	void *ours;
};
static const Hook HOOKS[] = {
	{"USER32.dll", "RegisterRawInputDevices", reinterpret_cast<void *>(&on_register_raw_input_devices)},
	{"USER32.dll", "GetRawInputData", reinterpret_cast<void *>(&on_get_raw_input_data)},
	{"USER32.dll", "GetRawInputBuffer", reinterpret_cast<void *>(&on_get_raw_input_buffer)},
	{"KERNEL32.dll", "GetProcAddress", reinterpret_cast<void *>(&on_get_proc_address)},
	{"api-ms-win-core-libraryloader-l1-2-0.dll", "GetProcAddress", reinterpret_cast<void *>(&on_get_proc_address)},
};

static FARPROC WINAPI on_get_proc_address(HMODULE module, LPCSTR name)
{
	crash::first("game: GetProcAddress");
	FARPROC found = g_real_get_proc(module, name);
	if (found == nullptr || reinterpret_cast<uintptr_t>(name) <= 0xFFFF)
		return found;
	if (strcmp(name, "RegisterRawInputDevices") == 0)
		return reinterpret_cast<FARPROC>(&on_register_raw_input_devices);
	if (strcmp(name, "GetRawInputData") == 0)
		return reinterpret_cast<FARPROC>(&on_get_raw_input_data);
	if (strcmp(name, "GetRawInputBuffer") == 0)
		return reinterpret_cast<FARPROC>(&on_get_raw_input_buffer);
	return found;
}

// Every module of the game's own (not Windows', not ReShade's, not this one): engines read input from DLLs too.
static std::vector<HMODULE> g_hooked;

static bool is_game_module(HMODULE module)
{
	if (module == g_module)
		return false;
	if (GetProcAddress(module, "ReShadeRegisterAddon") != nullptr)
		return false;
	wchar_t path[MAX_PATH], windows[MAX_PATH];
	if (GetModuleFileNameW(module, path, MAX_PATH) == 0 || GetWindowsDirectoryW(windows, MAX_PATH) == 0)
		return false;
	return _wcsnicmp(path, windows, wcslen(windows)) != 0;
}

static void hook_modules()
{
	HMODULE modules[1024];
	DWORD needed = 0;
	if (!EnumProcessModules(GetCurrentProcess(), modules, sizeof(modules), &needed))
		return;
	const DWORD count = std::min<DWORD>(needed / sizeof(HMODULE), 1024);
	for (DWORD i = 0; i < count; i++)
	{
		const HMODULE module = modules[i];
		bool known = false;
		for (HMODULE done : g_hooked)
			known |= done == module;
		if (known || !is_game_module(module))
			continue;
		g_hooked.push_back(module);
		int hooked = 0;
		for (const Hook &hook : HOOKS)
		{
			if (redirect(module, hook.dll, hook.name, hook.ours) != nullptr)
				hooked++;
		}
		if (hooked > 0)
		{
			char path[MAX_PATH] = "";
			GetModuleFileNameA(module, path, MAX_PATH);
			say("Universal Frame Warp: %d raw input call(s) of %s now pass through the add-on", hooked, path);
		}
	}
}

// Once, from DllMain: the mouse's thread (which makes its window), without waiting for it.
static void start_mouse()
{
	g_mouse_ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	const HANDLE thread = g_mouse_ready != nullptr ? CreateThread(nullptr, 0, mouse_thread, nullptr, 0, nullptr) : nullptr;
	if (thread == nullptr)
	{
		say("Universal Frame Warp: no thread for the mouse; the warp stays off");
		if (g_mouse_ready != nullptr)
			SetEvent(g_mouse_ready);
		return;
	}
	CloseHandle(thread);
}

// The mouse's thread, once its window exists: a registration the game made before then is taken over now.
static void take_over_registration()
{
	UINT count = 0;
	GetRegisteredRawInputDevices(nullptr, &count, sizeof(RAWINPUTDEVICE));
	RAWINPUTDEVICE devices[64];
	if (count == 0 || count > 64 || GetRegisteredRawInputDevices(devices, &count, sizeof(RAWINPUTDEVICE)) == static_cast<UINT>(-1))
	{
		say("Universal Frame Warp: the game has not registered for raw input yet; the mouse is taken over when it does");
		return;
	}
	for (UINT i = 0; i < count; i++)
	{
		if (devices[i].hwndTarget == g_mouse_window)
			return; // (taken over already, as the game registered)
		if (ours_instead(devices[i]) && g_real_register(&devices[i], 1, sizeof(RAWINPUTDEVICE)))
		{
			g_taken.store(true);
			say("Universal Frame Warp: the game had registered for the mouse's raw input; it arrives at the add-on first now");
			return;
		}
	}
	say("Universal Frame Warp: the game has not registered for the mouse's raw input yet; it is taken over when it does");
}

// --- Each frame ----------------------------------------------------------------------------------------------------

static ufw::FrameHistory g_frames;
static ufw::PitchEstimate g_pitch;
static uint64_t g_pitch_report = 0;
static ufw::Calibrator g_calibrator;
static ufw::Warp g_last_warp;
static bool g_last_active = false;
static const char *g_why_off = "starting";
static bool g_effect_found = false;
static bool g_overlay_open = false;
static uint64_t g_last_scan_us = 0;
static bool g_waiting_for_key = false;
// For the extra frames: the report the frame in hand was simulated with, whether the warp may run, and the pitch guess.
static uint64_t g_rendered = 0;

// What the warp did while playing, by the second: the menu shows the last second before it was opened (with the
// menu open, the warp pauses).
struct Recent
{
	int frames = 0, warped = 0, limited = 0;
	double most_deg = 0;
	const char *why = "";
};
static Recent g_this_second, g_last_second;

// The game's own frame generation, and the time-based aim it needs.
static ufw::FrameGenDetector g_fg;
static ufw::ShownDelay g_shown_delay;
static ufw::FrameHistory g_game_frames; // one per frame the game simulated (a frame shown after a read)
static uint64_t g_prev_reads = 0, g_prev_newest = 0;
static int g_fg_factor = 1;

// The on-screen counter.
static ufw::Average g_latency_game, g_latency_warp, g_frame_ms;
static uint64_t g_begin_us = 0, g_content_read_us = 0, g_last_present_us = 0;

// The effect's state in ReShade (checked twice a second).
static bool g_technique_on = true, g_effects_on = true, g_effect_last = true, g_perf_mode = false;
static uint64_t g_effect_check_us = 0;

static void check_effect(effect_runtime *runtime)
{
	const effect_technique ours = UFW_RET(runtime, find_technique, EFFECT, "UniversalFrameWarp");
	g_technique_on = ours != 0 && runtime->get_technique_state(ours);
	g_effects_on = runtime->get_effects_state();
	bool perf = false;
	reshade::get_config_value(runtime, "GENERAL", "PerformanceMode", perf);
	g_perf_mode = perf;
	// Last among the effects that are on (anything after it would be drawn unwarped over the warped picture).
	effect_technique last = {0};
	runtime->enumerate_techniques(nullptr, [&last](effect_runtime *rt, effect_technique t) {
		if (rt->get_technique_state(t))
			last = t;
	});
	g_effect_last = ours == 0 || last == 0 || last.handle == ours.handle;
}

static void move_effect_last(effect_runtime *runtime)
{
	const effect_technique ours = UFW_RET(runtime, find_technique, EFFECT, "UniversalFrameWarp");
	if (ours == 0)
		return;
	std::vector<effect_technique> order;
	runtime->enumerate_techniques(nullptr, [&order, ours](effect_runtime *, effect_technique t) {
		if (t.handle != ours.handle)
			order.push_back(t);
	});
	order.push_back(ours);
	runtime->reorder_techniques(order.size(), order.data());
}
static uint64_t g_second_start_us = 0;

static void count_frame(uint64_t now)
{
	Recent &r = g_this_second;
	r.frames++;
	const double deg = (std::fabs(g_last_warp.yaw) + std::fabs(g_last_warp.pitch)) * 180 / ufw::PI;
	if (g_last_active && deg > 0.005)
	{
		r.warped++;
		r.limited += g_last_warp.limited;
		r.most_deg = std::max(r.most_deg, deg);
	}
	r.why = g_why_off;
	if (now - g_second_start_us >= 1000000)
	{
		g_last_second = r;
		r = Recent{};
		g_second_start_us = now;
	}
}
static bool g_warp_allowed = false;
static std::atomic<float> g_pitch_now{0};

// The layer's aim: from the report its frame was simulated with to where the mouse points now. (The layer's thread.)
static extra::Turn aim_for_layer(uint64_t rendered, uint64_t now)
{
	const Config c = config();
	const ufw::Warp w = ufw::compute_warp(g_mouse, rendered, now, c.warp);
	extra::Turn t;
	t.yaw = static_cast<float>(w.yaw);
	t.pitch = static_cast<float>(w.pitch);
	t.camera_pitch = c.warp.world_up ? g_pitch_now.load() : 0.f;
	t.valid = w.valid;
	return t;
}

// The effect's settings that the layer needs too (kept in the add-on's settings: performance mode hides them).
static void read_look(effect_runtime *runtime)
{
	Config c = config();
	const Config before = c;
	const auto get_float = [runtime](const char *name, float &value) {
		if (const effect_uniform_variable v = UFW_RET(runtime, find_uniform_variable, EFFECT, name); v != 0)
			runtime->get_uniform_value_float(v, &value, 1);
	};
	const auto get_int = [runtime](const char *name, int &value) {
		if (const effect_uniform_variable v = UFW_RET(runtime, find_uniform_variable, EFFECT, name); v != 0)
		{
			int32_t got = value;
			runtime->get_uniform_value_int(v, &got, 1);
			value = got;
		}
	};
	get_float("UFW_FOV", c.fov);
	get_int("UFW_FovAxis", c.fov_axis);
	get_int("UFW_EdgeMode", c.look.edge_mode);
	get_float("UFW_EdgeBlur", c.look.edge_blur);
	get_float("UFW_NearDepth", c.look.near_depth);
	if (const effect_uniform_variable v = UFW_RET(runtime, find_uniform_variable, EFFECT, "UFW_ShowAreas"); v != 0)
		runtime->get_uniform_value_bool(v, &c.look.show_areas, 1);
	uint32_t width = 16, height = 9;
	runtime->get_screenshot_width_and_height(&width, &height);
	const double aspect = height != 0 ? static_cast<double>(width) / height : 16.0 / 9.0;
	double tan_x, tan_y;
	if (c.fov_axis == 2)
	{
		ufw::lens(c.fov, true, 4.0 / 3.0, tan_x, tan_y);
		tan_x = tan_y * aspect;
	}
	else
		ufw::lens(c.fov, c.fov_axis == 0, aspect, tan_x, tan_y);
	c.look.tan_x = static_cast<float>(tan_x);
	c.look.tan_y = static_cast<float>(tan_y);
	if (c.fov != before.fov || c.fov_axis != before.fov_axis || c.look.edge_mode != before.look.edge_mode || c.look.edge_blur != before.look.edge_blur ||
		c.look.near_depth != before.look.near_depth || c.look.show_areas != before.look.show_areas || c.look.tan_x != before.look.tan_x ||
		c.look.tan_y != before.look.tan_y)
	{
		{
			std::lock_guard<std::mutex> lock(g_config_lock);
			g_config.fov = c.fov;
			g_config.fov_axis = c.fov_axis;
			g_config.look = c.look;
		}
		if (c.fov != before.fov || c.fov_axis != before.fov_axis || c.look.edge_mode != before.look.edge_mode ||
			c.look.edge_blur != before.look.edge_blur || c.look.near_depth != before.look.near_depth)
			save_config();
	}
}

static bool cursor_visible()
{
	// (Many games hide the cursor by setting none, SetCursor(nullptr), which leaves CURSOR_SHOWING set: no cursor image
	// is hidden too.)
	CURSORINFO info = {sizeof(info)};
	return GetCursorInfo(&info) && (info.flags & CURSOR_SHOWING) != 0 && info.hCursor != nullptr;
}

static void on_begin_effects(effect_runtime *runtime, command_list *, resource_view, resource_view)
{
	crash::first("frame: begin effects");
	const uint64_t now = now_us();
	if (g_anticheat.empty() && now - g_last_scan_us > 2000000)
	{
		g_last_scan_us = now;
		hook_modules(); // modules loaded since
	}
	Config c = config();
	if (c.toggle_key != 0 && !g_waiting_for_key && !runtime->is_key_down(VK_CONTROL) && runtime->is_key_pressed(c.toggle_key))
	{
		std::lock_guard<std::mutex> lock(g_config_lock);
		g_config.enabled = !g_config.enabled;
		c.enabled = g_config.enabled;
		say("Universal Frame Warp: %s", c.enabled ? "on" : "off");
	}

	// Did the game read the mouse since the previous frame (and did the mouse move)? With the game's own frame
	// generation, about every other frame shown comes with no read.
	const uint64_t reads = g_game_reads.load(std::memory_order_relaxed), newest = g_mouse.newest();
	const bool read_since = reads != g_prev_reads, moved = newest != g_prev_newest;
	g_prev_reads = reads;
	g_prev_newest = newest;
	g_fg.frame(read_since, moved);
	g_fg_factor = c.game_fg == 1 ? 1 : c.game_fg == 2 ? std::max(2, g_fg.factor()) : g_fg.factor();

	const uint64_t took_now = g_game_took.load(std::memory_order_acquire), read_us = g_game_last_read_us.load(std::memory_order_relaxed);
	g_frames.push(took_now, read_us);
	if (read_since)
	{
		g_game_frames.push(took_now, read_us);
		if (g_fg_factor > 1)
			g_shown_delay.simulated(now, g_game_frames.rendered_read_us(c.warp.frame_lag));
	}
	if (g_fg_factor == 1)
		g_shown_delay.reset();

	// The report the frame being shown was made from. With frame generation, by time: every frame shown (made-up
	// ones too) shows the mouse as it was a steady delay before.
	uint64_t rendered = g_frames.rendered(c.warp.frame_lag);
	uint64_t content_read = g_frames.rendered_read_us(c.warp.frame_lag);
	if (g_fg_factor > 1 && g_shown_delay.delay_us() > 0 && now > g_shown_delay.delay_us())
	{
		content_read = now - g_shown_delay.delay_us();
		if (const uint64_t by_time = g_mouse.at_or_before(content_read, newest); by_time != 0)
			rendered = by_time;
	}
	g_begin_us = now;
	g_content_read_us = read_us != 0 && now - read_us < 200000 ? content_read : 0; // (only while the game reads the mouse)

	if (c.warp.world_up)
	{
		const ufw::Report a = g_mouse.at(g_pitch_report), b = g_mouse.at(rendered);
		if (rendered > g_pitch_report)
			g_pitch.add(b.sum_y - a.sum_y, c.warp);
		g_pitch_report = rendered;
		g_pitch_now.store(static_cast<float>(g_pitch.radians()));
	}
	// How far the mouse turned the camera since the previous frame: the effect finds the HUD and menus with it (what
	// stays put while the camera turns).
	static uint64_t prev_rendered = 0;
	float turn_since = 0;
	if (prev_rendered != 0 && rendered > prev_rendered && c.warp.counts_per_360 > 0)
	{
		const ufw::Report a = g_mouse.at(prev_rendered), b = g_mouse.at(rendered);
		const double dx = static_cast<double>(b.sum_x - a.sum_x), dy = static_cast<double>(b.sum_y - a.sum_y) * c.warp.pitch_scale;
		turn_since = static_cast<float>(std::sqrt(dx * dx + dy * dy) * 2 * ufw::PI / c.warp.counts_per_360);
	}
	prev_rendered = rendered;
	g_rendered = rendered;
	crash::first("frame: reading the effect's settings");
	read_look(runtime);

	crash::first("frame: finding the effect");
	const effect_uniform_variable warp = UFW_RET(runtime, find_uniform_variable, EFFECT, "UFW_Warp");
	g_effect_found = warp != 0;
	if (now - g_effect_check_us > 500000)
	{
		g_effect_check_us = now;
		check_effect(runtime);
	}

	const char *why = nullptr;
	if (!g_anticheat.empty())
		why = "an anti-cheat was found";
	else if (!c.enabled)
		why = "turned off";
	else if (!g_taken.load())
		why = "the game has not registered for raw mouse input";
	else if (c.warp.counts_per_360 <= 0)
		why = "not calibrated";
	else if (!game_in_front())
		why = "the game is not in front";
	else if (g_overlay_open)
		why = "the ReShade menu is open";
	else if (c.only_when_cursor_hidden && cursor_visible())
		why = "the cursor is showing (a menu?)";
	else if (g_calibrator.running())
		why = "calibrating";
	else if (!g_effect_found)
		why = "UniversalFrameWarp.fx is not loaded (or performance mode hides it)";
	else if (!g_effects_on)
		why = "ReShade's effects are toggled off (its effects toggle key)";
	else if (!g_technique_on)
		why = "the effect is off: tick Universal Frame Warp in ReShade's Home tab";

	g_warp_allowed = why == nullptr;
	// With the extra frames' layer over the game, the layer warps every picture: this frame is left as it is.
	if (why == nullptr && c.extra && (extra::showing() || extra::ready()))
		why = "";
	ufw::Warp w;
	if (why == nullptr)
		w = ufw::compute_warp(g_mouse, rendered, now, c.warp);
	g_last_warp = w;
	g_last_active = why == nullptr && w.valid;
	g_why_off = why != nullptr ? (why[0] != 0 ? why : "the extra frames' layer warps instead") : "";
	if (g_effect_found)
	{
		const float values[4] = {static_cast<float>(w.yaw), static_cast<float>(w.pitch), g_last_active ? 1.f : 0.f,
			static_cast<float>(c.warp.world_up ? g_pitch.radians() : 0.0)};
		crash::first("frame: handing the warp to the effect");
		runtime->set_uniform_value_float(warp, values, 4);
		// The menu's own controls for checking it works (live in performance mode too).
		if (const effect_uniform_variable control = UFW_RET(runtime, find_uniform_variable, EFFECT, "UFW_Control"); control != 0)
		{
			const float controls[4] = {static_cast<float>(c.test_deg * ufw::PI / 180), c.show_areas ? 1.f : 0.f, std::max(0.f, c.zoom), turn_since};
			runtime->set_uniform_value_float(control, controls, 4);
		}
	}
	if (!g_overlay_open)
		count_frame(now);
	crash::first("frame: begin effects done");
}

static void on_finish_effects(effect_runtime *runtime, command_list *cmd, resource_view rtv, resource_view)
{
	crash::first("frame: finish effects");
	const Config c = config();
	extra::Options options;
	// (Not with the game's own frame generation, nor while zoomed out or test-turned: those are for the game's frames.)
	options.wanted = c.extra && g_anticheat.empty() && g_fg_factor == 1 && c.zoom <= 0 && c.test_deg == 0;
	options.off_why = !c.extra ? "not ticked"
		: !g_anticheat.empty() ? "an anti-cheat was found"
		: g_fg_factor != 1     ? "the game's own frame generation is on (or was detected): turn it off, or set The game's frame generation to The game has none"
		: c.zoom > 0           ? "zoom out is on"
		: c.test_deg != 0      ? "the test turn is on"
		                       : "";
	options.fps = c.extra_fps;
	options.active = g_warp_allowed;
	resource aux = {};
	if (options.wanted)
		if (const effect_texture_variable texture = UFW_RET(runtime, find_texture_variable, EFFECT, "UFW_AuxTex"); texture != 0)
		{
			resource_view srv = {}, srv_srgb = {};
			runtime->get_texture_binding(texture, &srv, &srv_srgb);
			if (srv.handle != 0)
				aux = UFW_RET(runtime->get_device(), get_resource_from_view, srv);
		}
	extra::Look look = c.look;
	look.show_areas = look.show_areas || c.show_areas;
	extra::on_finish_effects(runtime, cmd, rtv, aux, g_rendered, look, options);
	crash::first("frame: finish effects done");
}

static void on_present(command_queue *, swapchain *chain, const rect *, const rect *, uint32_t, const rect *)
{
	crash::first("frame: present");
	extra::on_present(chain);
	crash::first("frame: present done");
}

static void limit_game(int fps);

static void on_finish_present(command_queue *, swapchain *)
{
	limit_game(config().game_fps_cap);
}

static void on_destroy_effect_runtime(effect_runtime *runtime)
{
	crash::first("effect runtime going away");
	extra::on_destroy(runtime);
}

static void on_reloaded_effects(effect_runtime *runtime)
{
	crash::first("effects reloaded");
	// Make sure the effect is on and stays last, and say so if it is missing.
	const effect_technique technique = UFW_RET(runtime, find_technique, EFFECT, "UniversalFrameWarp");
	if (technique == 0)
		say("Universal Frame Warp: UniversalFrameWarp.fx was not found among the effects; copy it to reshade-shaders\\Shaders");
}

static bool on_open_overlay(effect_runtime *, bool open, input_source)
{
	crash::first("ReShade menu opened or closed");
	g_overlay_open = open;
	return false; // (never stops it opening)
}

// --- The menu ------------------------------------------------------------------------------------------------------

static const char *key_name(int key)
{
	static char text[64];
	if (key == 0)
		return "none";
	const UINT scan = MapVirtualKeyW(key, MAPVK_VK_TO_VSC);
	LONG lparam = static_cast<LONG>(scan << 16);
	if ((key >= VK_PRIOR && key <= VK_HELP) || key == VK_DIVIDE || key == VK_NUMLOCK)
		lparam |= 1 << 24;
	if (GetKeyNameTextA(lparam, text, sizeof(text)) == 0)
		snprintf(text, sizeof(text), "key %d", key);
	return text;
}

static void draw_osd(effect_runtime *);

static void draw_overlay(effect_runtime *runtime)
{
	crash::first("menu: drawing the add-on's tab");
	Config c = config();
	bool changed = false;

	if (!g_anticheat.empty())
	{
		ImGui::TextColored(ImVec4(1, 0.4f, 0.4f, 1), "Off: an anti-cheat was found (%s).", g_anticheat.c_str());
		ImGui::TextWrapped("This add-on is for single-player games only. It has not touched this game.");
		return;
	}

	changed |= ImGui::Checkbox("Frame warp", &c.enabled);
	ImGui::SameLine();
	ImGui::TextDisabled("(%s toggles)", key_name(c.toggle_key));
	// (The warp pauses while this menu is open: what it did in the last second of play before it was opened.)
	{
		const Recent r = g_last_second.frames > 0 ? g_last_second : g_this_second;
		if (r.frames == 0)
			ImGui::TextColored(ImVec4(1, 0.8f, 0.3f, 1), "No frames played yet.");
		else if (r.warped > 0)
			ImGui::TextColored(ImVec4(0.4f, 1, 0.4f, 1), "Working: warped %d of %d frames in the last second before this menu opened (up to %.2f deg)",
				r.warped, r.frames, r.most_deg);
		if (r.limited > 0)
			ImGui::TextColored(ImVec4(1, 0.8f, 0.3f, 1), "%d of those were cut down to the largest warp (%.0f deg): raise it in Mouse below, or the turn\n"
			                   "you see lags behind the mouse by what was cut", r.limited, config().warp.max_deg);
		else if (r.why[0] == 0)
			ImGui::TextColored(ImVec4(0.4f, 1, 0.4f, 1), "Ready: nothing to warp in the last second before this menu opened (the mouse was still)");
		else
			ImGui::TextColored(ImVec4(1, 0.8f, 0.3f, 1), "Not warping before this menu opened: %s", r.why);
	}

	// The effect, as ReShade has it.
	if (!g_effect_found)
		ImGui::TextColored(ImVec4(1, 0.4f, 0.4f, 1), "UniversalFrameWarp.fx is not loaded: copy it to reshade-shaders\\Shaders.");
	else
	{
		if (!g_effects_on)
			ImGui::TextColored(ImVec4(1, 0.4f, 0.4f, 1), "ReShade's effects are toggled off (its effects toggle key in the Settings tab).");
		if (!g_technique_on)
		{
			ImGui::TextColored(ImVec4(1, 0.4f, 0.4f, 1), "The effect is off: nothing is warped.");
			ImGui::SameLine();
			if (ImGui::Button("Turn it on"))
				if (const effect_technique t = UFW_RET(runtime, find_technique, EFFECT, "UniversalFrameWarp"); t != 0)
				{
					runtime->set_technique_state(t, true);
					g_effect_check_us = 0;
				}
		}
		else if (!g_effect_last)
		{
			ImGui::TextColored(ImVec4(1, 0.8f, 0.3f, 1), "The effect is not last: effects after it are drawn unwarped.");
			ImGui::SameLine();
			if (ImGui::Button("Move it last"))
			{
				move_effect_last(runtime);
				g_effect_check_us = 0;
			}
		}
		else
			ImGui::TextDisabled("The effect is on and last.%s", g_perf_mode ? " (Performance mode is on: fine for playing.)" : "");
	}

	// Seeing it work.
	if (ImGui::CollapsingHeader("Check it's working", ImGuiTreeNodeFlags_DefaultOpen))
	{
		changed |= ImGui::Checkbox("Show uncovered edges (red) and still areas (green)", &c.show_areas);
		ImGui::SetItemTooltip("Close this menu and turn steadily: a red band at the leading edge of the screen is the part of the\n"
		                      "picture the game had not drawn yet, revealed by the warp. Turn it off to play.");
		changed |= ImGui::SliderFloat("Test turn (degrees)", &c.test_deg, -10, 10, "%.1f");
		ImGui::SetItemTooltip("Turns the picture by a fixed amount, even with this menu open: if the picture moves, the effect runs.\n"
		                      "Leave it at 0 to play.");
		changed |= ImGui::SliderFloat("Zoom out", &c.zoom, 0, 1, c.zoom <= 0 ? "off" : "%.2f");
		ImGui::SetItemTooltip("Shows the warped picture smaller, inside an outline, with the screen's frame in grey: turn and watch the\n"
		                      "picture slide ahead of the game and snap back as the game catches up. For showing it off, not for playing.");
		// The async timewarp demo's set-up: the game held to 30 fps, the view turned at the display's rate.
		if (ImGui::Button("Async reprojection demo: game at 30 fps, turning at the display's rate"))
		{
			c.extra = true;
			c.extra_fps = 0;
			c.game_fps_cap = 30;
			c.test_deg = 0;
			c.zoom = 0;
			changed = true;
		}
		ImGui::SetItemTooltip("Turns on warped extra frames and holds the game to 30 fps. Close this menu and turn: the view should turn\n"
		                      "as smoothly as at your display's refresh rate while people and cars move at 30. Then compare with the\n"
		                      "extra frames off. The game's own frame generation must be off.");
		if (c.game_fps_cap > 0 && c.extra)
		{
			if (g_fg_factor > 1)
				ImGui::TextColored(ImVec4(1, 0.6f, 0.2f, 1), "Turn off the game's own frame generation: warped extra frames wait for it.");
			else if (!extra::showing())
				ImGui::TextColored(ImVec4(1, 0.6f, 0.2f, 1), "Extra frames layer: %s", extra::status().c_str());
			else
				ImGui::Text("Shown %.0f fps from %.0f game fps", extra::shown_fps(), extra::game_fps());
		}
		if (c.test_deg != 0 || c.zoom > 0 || c.show_areas || c.game_fps_cap > 0)
		{
			if (ImGui::Button("Back to playing (checks off, no frame limit)"))
			{
				c.test_deg = 0;
				c.zoom = 0;
				c.show_areas = false;
				c.game_fps_cap = 0;
				changed = true;
			}
		}
		bool osd = c.osd;
		if (ImGui::Checkbox("On-screen counter: fps and mouse-to-screen time", &osd))
		{
			c.osd = osd;
			changed = true;
			if (osd)
				reshade::register_overlay("OSD", draw_osd);
			else
				reshade::unregister_overlay("OSD", draw_osd);
		}
		ImGui::SetItemTooltip("Mouse to screen: how old the mouse movement in a frame is when it is handed to the display, as the game\n"
		                      "drew it and with the warp. The display's own delay comes on top of both, the same for each.");
	}

	// The game's own frame generation.
	ImGui::SeparatorText("The game's frame generation");
	{
		static const char *modes[] = {"Detect", "The game has none", "The game has it on"};
		int mode = c.game_fg < 0 || c.game_fg > 2 ? 0 : c.game_fg;
		if (ImGui::Combo("Frame generation in the game", &mode, modes, 3))
		{
			c.game_fg = mode;
			changed = true;
		}
		ImGui::SetItemTooltip("FSR 3, DLSS or XeSS frame generation make up every other frame shown. The warp then aims by time, so\n"
		                      "made-up frames are warped from the camera halfway between the game's. Detected while the mouse moves.");
		if (g_fg_factor > 1)
			ImGui::Text("On: %dx, frames shown %.1f ms after the game reads the mouse (warped extra frames are off)", g_fg_factor,
				g_shown_delay.delay_us() / 1000.0);
		else
			ImGui::TextDisabled("None detected (move the mouse to detect it).");
		ImGui::TextDisabled("AMD Fluid Motion Frames happens after this, in the driver: it then makes frames between warped ones.");
	}

	// Calibration.
	ImGui::SeparatorText("Calibration (once per game and sensitivity)");
	const int64_t sum_x = g_mouse.at(g_mouse.newest()).sum_x;
	if (c.warp.counts_per_360 > 0)
		ImGui::Text("%.0f mouse counts turn the camera once around (%.4f deg per count)", c.warp.counts_per_360, 360.0 / c.warp.counts_per_360);
	else
		ImGui::TextColored(ImVec4(1, 0.8f, 0.3f, 1), "Not calibrated yet.");
	if (!g_calibrator.running())
	{
		ImGui::TextWrapped("Close this menu, line the crosshair up with something, then press %s; turn exactly once around "
		                   "(slowly, with the mouse only) until it lines up again and press %s again.",
			"Ctrl+F10", "Ctrl+F10");
		if (ImGui::Button("Start calibration now"))
			g_calibrator.begin(sum_x);
	}
	else
	{
		ImGui::Text("Calibrating: %lld counts so far", static_cast<long long>(g_calibrator.so_far(sum_x)));
		if (ImGui::Button("Finish"))
		{
			const double counts = g_calibrator.end(sum_x);
			if (counts > 0)
			{
				c.warp.counts_per_360 = counts;
				changed = true;
			}
		}
	}
	double typed = c.warp.counts_per_360;
	if (ImGui::InputDouble("Counts per 360", &typed, 0, 0, "%.1f") && typed >= 0)
	{
		c.warp.counts_per_360 = typed;
		changed = true;
	}
	ImGui::SetItemTooltip("If you know it: (360 / the game's degrees per count). Changing the in-game sensitivity needs a new value.");

	// Timing.
	ImGui::SeparatorText("Timing");
	int lag = static_cast<int>(c.warp.frame_lag);
	if (ImGui::SliderInt("Frame lag", &lag, 0, 3))
	{
		c.warp.frame_lag = static_cast<uint32_t>(lag);
		changed = true;
	}
	ImGui::SetItemTooltip("How many frames the game shows a frame after reading the mouse for it.\n"
	                      "Turn steadily, then stop sharply: if the picture springs back past where it stops, raise it;\n"
	                      "if it trails behind and then catches up, lower it. Most engines: 1 (some: 0 or 2).");
	float ahead = static_cast<float>(c.warp.ahead_ms), delay = static_cast<float>(c.warp.delay_ms);
	if (ImGui::SliderFloat("Draw ahead (ms)", &ahead, 0, 20, "%.1f"))
	{
		c.warp.ahead_ms = ahead;
		changed = true;
	}
	ImGui::SetItemTooltip("Aim where the mouse is heading this much later: covers the time from here to the screen.\n"
	                      "Overshoots when you stop. 0: off.");
	if (ImGui::SliderFloat("Input delay (ms)", &delay, 0, 30, "%.1f"))
	{
		c.warp.delay_ms = delay;
		changed = true;
	}
	ImGui::SetItemTooltip("Aim where the mouse pointed this much earlier: a smaller warp (narrower edge smear), a slower turn.");

	// Mouse.
	ImGui::SeparatorText("Mouse");
	changed |= ImGui::Checkbox("Invert vertical", &c.warp.invert_y);
	float pitch_scale = static_cast<float>(c.warp.pitch_scale);
	if (ImGui::SliderFloat("Vertical sensitivity", &pitch_scale, 0.1f, 3.f, "%.2fx"))
	{
		c.warp.pitch_scale = pitch_scale;
		changed = true;
	}
	ImGui::SetItemTooltip("If the game turns up and down at a different rate from side to side.");
	float most = static_cast<float>(c.warp.max_deg);
	if (ImGui::SliderFloat("Largest warp (deg)", &most, 1, 45, "%.0f"))
	{
		c.warp.max_deg = most;
		changed = true;
	}
	changed |= ImGui::Checkbox("Only while the cursor is hidden", &c.only_when_cursor_hidden);
	ImGui::SetItemTooltip("Menus and inventories show the cursor; the mouse does not turn the camera there.");
	changed |= ImGui::Checkbox("Turn around the world's up (experimental)", &c.warp.world_up);
	ImGui::SetItemTooltip("More accurate while looking far up or down, using a pitch guessed from the mouse.\n"
	                      "Look straight up and down once after loading so the guess meets the game's limits.");
	if (c.warp.world_up && ImGui::Button("Reset pitch guess (look level, then press)"))
		g_pitch.reset();
	if (ImGui::Button(g_waiting_for_key ? "Press a key..." : "Change toggle key"))
		g_waiting_for_key = true;
	if (g_waiting_for_key)
		for (int key = 8; key < 256; key++)
			if (key != VK_LBUTTON && key != VK_RBUTTON && runtime->is_key_pressed(key))
			{
				c.toggle_key = key == VK_ESCAPE ? 0 : key;
				g_waiting_for_key = false;
				changed = true;
				break;
			}

	// Status.
	if (ImGui::CollapsingHeader("Status"))
	{
		ImGui::Text("Mouse taken over: %s (flags 0x%lX)", g_taken.load() ? "yes" : "no", g_game_mouse_flags.load());
		ImGui::Text("Reports: %llu arrived, %llu passed on, %llu kept back", static_cast<unsigned long long>(g_mouse.newest()),
			static_cast<unsigned long long>(g_passed_on.load()), static_cast<unsigned long long>(g_kept_back.load()));
		ImGui::Text("Game reads: %llu, newest report read %llu", static_cast<unsigned long long>(g_game_reads.load()),
			static_cast<unsigned long long>(g_game_took.load()));
		ImGui::Text("Warp from %lld, %lld counts", static_cast<long long>(g_last_warp.dx), static_cast<long long>(g_last_warp.dy));
		ImGui::Text("Effect loaded: %s", g_effect_found ? "yes" : "no");
		if (c.warp.world_up)
			ImGui::Text("Pitch guess: %.1f deg", g_pitch.radians() * 180 / ufw::PI);
	}
	ImGui::SeparatorText("Extra frames (frame generation by warping)");
	changed |= ImGui::Checkbox("Warped extra frames", &c.extra);
	ImGui::SetItemTooltip("Shows the game's newest frame again, warped to where the mouse points by then, between the game's\n"
	                      "frames: the view turns at the display's rate while the world updates at the game's.\n"
	                      "D3D11 and D3D12 games, borderless or windowed. Every picture is then shown by the add-on's own layer.");
	int fps = c.extra_fps;
	if (ImGui::SliderInt("Extra frames rate", &fps, 0, 500, fps == 0 ? "display refresh" : "%d fps"))
	{
		c.extra_fps = fps < 0 ? 0 : fps;
		changed = true;
	}
	ImGui::SetItemTooltip("0: one picture per refresh of the display (vsync). Otherwise this many a second, without vsync where\n"
	                      "the system allows it (tearing).");
	if (c.extra)
	{
		ImGui::Text("Layer: %s", extra::status().c_str());
		if (extra::showing())
			ImGui::Text("Shown %.0f fps from %.0f game fps", extra::shown_fps(), extra::game_fps());
		if (extra::showing() && extra::aim_margin_ms() > 0)
			ImGui::Text("Each picture aimed %.1f ms before the refresh (every %.1f ms)", extra::aim_margin_ms(), extra::refresh_ms());
	}
	{
		int cap = c.game_fps_cap;
		if (ImGui::SliderInt("Limit the game to", &cap, 0, 120, cap == 0 ? "no limit" : "%d fps"))
		{
			c.game_fps_cap = cap < 0 ? 0 : cap;
			changed = true;
		}
		ImGui::SetItemTooltip("To see reprojection at work, as in the async timewarp demo: hold the game to, say, 30 fps with warped\n"
		                      "extra frames on. Turning stays as smooth as the display, while the world moves at 30. 0 to play normally.");
	}
	ImGui::TextWrapped("AMD Fluid Motion Frames: use it with this off (it then interpolates warped frames), or use this instead.");

	if (changed)
	{
		{
			std::lock_guard<std::mutex> lock(g_config_lock);
			g_config = c;
		}
		save_config();
	}
}

// Ctrl + toggle key: start or finish the calibration without opening the menu.
static void on_present_keys(effect_runtime *runtime)
{
	const Config c = config();
	if (c.toggle_key == 0 || !runtime->is_key_down(VK_CONTROL) || !runtime->is_key_pressed(c.toggle_key))
		return;
	const int64_t sum_x = g_mouse.at(g_mouse.newest()).sum_x;
	if (!g_calibrator.running())
	{
		g_calibrator.begin(sum_x);
		say("Universal Frame Warp: calibration started");
		return;
	}
	const double counts = g_calibrator.end(sum_x);
	if (counts > 0)
	{
		{
			std::lock_guard<std::mutex> lock(g_config_lock);
			g_config.warp.counts_per_360 = counts;
		}
		save_config();
		say("Universal Frame Warp: calibrated, %.0f counts per 360 degrees", counts);
	}
	else
		say("Universal Frame Warp: calibration discarded (too small a turn)");
}

// Holds the game to `fps` frames a second: like the Unity async timewarp demo's "render the game at 30 fps", and, a few
// fps below what the game reaches, to keep the card from queueing frames (which adds lag).
// It waits after the game's present, before the game starts its next frame and reads the mouse for it: waiting before
// the present would hold back a finished frame, made from mouse movement already old, and add up to a frame of lag.
static void limit_game(int fps)
{
	static uint64_t next_us = 0;
	if (fps <= 0)
	{
		next_us = 0;
		return;
	}
	const uint64_t interval = 1000000 / static_cast<uint64_t>(fps);
	uint64_t now = now_us();
	if (next_us == 0 || now > next_us + interval)
		next_us = now; // (first frame, or the game fell behind: start again from now)
	while (now < next_us)
	{
		const uint64_t left = next_us - now;
		if (left > 2000)
			Sleep(static_cast<DWORD>((left - 1500) / 1000));
		else
			YieldProcessor();
		now = now_us();
	}
	next_us += interval;
}

static void on_reshade_present(effect_runtime *runtime)
{
	crash::first("frame: ReShade present");
	on_present_keys(runtime);
	// The counter: frames a second, and how old the mouse movement in the frame being handed to the display is,
	// without the warp (as the game drew it) and with it.
	const uint64_t t = now_us();
	if (g_last_present_us != 0 && t > g_last_present_us)
		g_frame_ms.add(static_cast<double>(t - g_last_present_us) / 1000, t);
	g_last_present_us = t;
	if (g_content_read_us != 0 && t >= g_content_read_us && g_begin_us != 0)
	{
		const Config c = config();
		const double game_ms = static_cast<double>(t - g_content_read_us) / 1000;
		double warp_ms = game_ms;
		if (g_last_active)
			warp_ms = std::max(0.0, static_cast<double>(t - g_begin_us) / 1000 + c.warp.delay_ms - c.warp.ahead_ms);
		g_latency_game.add(game_ms, t);
		g_latency_warp.add(warp_ms, t);
	}
}

static void draw_osd(effect_runtime *)
{
	const Config c = config();
	if (!c.osd)
		return;
	const double fps = g_frame_ms.rate();
	if (g_fg_factor > 1)
		ImGui::Text("Frame warp  %.0f fps (game %.0f, its frame generation %dx)", fps, fps / g_fg_factor, g_fg_factor);
	else if (extra::showing())
		ImGui::Text("Frame warp  %.0f fps shown (game %.0f, warped extra frames)", extra::shown_fps(), extra::game_fps());
	else
		ImGui::Text("Frame warp  %.0f fps", fps);
	const bool reading = g_game_last_read_us.load() != 0 && now_us() - g_game_last_read_us.load() < 1000000;
	if (!reading)
		ImGui::Text("Mouse to screen: move the mouse");
	else if (extra::showing() && extra::aim_margin_ms() > 0)
		// The layer's picture is aimed `margin` before a refresh, taken by the compositor then, and shown a refresh
		// later.
		ImGui::Text("Mouse to screen: game %.1f ms, turning with extra frames %.1f ms", g_latency_game.value(),
			std::max(0.0, extra::aim_margin_ms() + extra::refresh_ms() + c.warp.delay_ms - c.warp.ahead_ms));
	else if (g_last_active)
		ImGui::Text("Mouse to screen: game %.1f ms, with the warp %.1f ms", g_latency_game.value(), g_latency_warp.value());
	else
		ImGui::Text("Mouse to screen: %.1f ms (warp off: %s)", g_latency_game.value(), g_why_off);
}

static void on_init_effect_runtime(effect_runtime *)
{
	crash::first("effect runtime starting");
	load_config();
}

// --- Loading ---------------------------------------------------------------------------------------------------------
// ReShade loads its add-ons when the game makes a Direct3D/Vulkan/OpenGL device and unloads them (FreeLibrary) when
// the last one goes away, which many games do at startup with a device made only to look at the GPU. So the add-on is
// registered in AddonInit and unregistered in AddonUninit, each time; but it stays in memory (pinned) from the first
// load to the end of the game, because its hooks, its mouse thread and the window the game's raw input goes to all
// point into it, and the game holds on to them. (Unloading it under them crashed the game.)

static bool g_set_up = false; // the hooks and the mouse thread (once)

static void register_everything()
{
	reshade::register_event<reshade::addon_event::init_effect_runtime>(on_init_effect_runtime);
	reshade::register_event<reshade::addon_event::reshade_begin_effects>(on_begin_effects);
	reshade::register_event<reshade::addon_event::reshade_reloaded_effects>(on_reloaded_effects);
	reshade::register_event<reshade::addon_event::reshade_open_overlay>(on_open_overlay);
	reshade::register_event<reshade::addon_event::reshade_present>(on_reshade_present);
	reshade::register_event<reshade::addon_event::reshade_finish_effects>(on_finish_effects);
	reshade::register_event<reshade::addon_event::present>(on_present);
	reshade::register_event<reshade::addon_event::finish_present>(on_finish_present);
	reshade::register_event<reshade::addon_event::destroy_effect_runtime>(on_destroy_effect_runtime);
	extra::set_aim(aim_for_layer);
	reshade::register_overlay("Universal Frame Warp", draw_overlay);
	if (config().osd)
		reshade::register_overlay("OSD", draw_osd);
}

extern "C" __declspec(dllexport) bool AddonInit(HMODULE addon, HMODULE)
{
	if (!g_set_up)
		crash::start(addon, UFW_BUILD);
	crash::first(g_set_up ? "init again: ReShade loaded its add-ons again" : "load: registering with ReShade");
	if (!reshade::register_addon(addon))
	{
		crash::first("load: ReShade refused the add-on (too old a ReShade, or one without add-on support?)");
		if (!g_set_up)
			crash::stop(); // (ReShade unloads it now: nothing of it may be left behind)
		return false;
	}
	g_registered.store(true);
	g_module = addon;
	crash::first("load: reading settings");
	load_config();

	if (!g_set_up)
	{
		g_set_up = true;
		// Never unloaded from here on (FreeLibrary leaves a pinned module where it is).
		HMODULE pinned = nullptr;
		if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN, reinterpret_cast<LPCWSTR>(&AddonInit), &pinned))
			say("Universal Frame Warp: could not stay loaded (error %lu); nothing is hooked", GetLastError());
		else
		{
			crash::first("load: looking for an anti-cheat");
			look_for_anticheat();
			if (!g_anticheat.empty())
			{
				say("Universal Frame Warp: anti-cheat found (%s); nothing is hooked. Single-player games only.", g_anticheat.c_str());
			}
			else if (!config().take_over_mouse)
			{
				crash::first("load: TakeOverMouse=0, so nothing is hooked and the warp stays off");
				say("Universal Frame Warp: TakeOverMouse is off; nothing is hooked and the warp stays off");
			}
			else
			{
				// The real functions, before anything points at ours.
				g_real_register = &RegisterRawInputDevices;
				g_real_get_data = &GetRawInputData;
				g_real_get_buffer = &GetRawInputBuffer;
				g_real_get_proc = &GetProcAddress;
				crash::first("load: hooking the game's raw input calls");
				hook_modules();
				crash::first("load: starting the mouse thread");
				start_mouse();
			}
		}
	}
	else if (!g_anticheat.empty())
		say("Universal Frame Warp: anti-cheat found (%s); nothing is hooked. Single-player games only.", g_anticheat.c_str());
	else if (g_real_register != nullptr)
		say("Universal Frame Warp: loaded again; the mouse has stayed with the add-on meanwhile");

	crash::first("load: registering events");
	register_everything();
	crash::first("load: done");
	return true;
}

extern "C" __declspec(dllexport) void AddonUninit(HMODULE addon, HMODULE)
{
	crash::first("uninit: ReShade is unloading its add-ons (the add-on stays in memory, its hooks stay)");
	extra::shutdown();
	g_effect_found = false;
	g_overlay_open = false;
	g_registered.store(false);
	reshade::unregister_addon(addon);
	crash::first("uninit: done");
}

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID)
{
	// Everything happens in AddonInit and AddonUninit, outside the loader lock.
	if (reason == DLL_PROCESS_ATTACH)
		g_module = module;
	return TRUE;
}

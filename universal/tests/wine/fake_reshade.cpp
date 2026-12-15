// A stand-in for ReShade, for testing the add-on outside a game: exports what an add-on looks for in ReShade's module
// (registration, events, overlays, settings, the log and Dear ImGui's function table) and lets the harness see what
// the add-on registered, change settings and draw the add-on's overlay with a real Dear ImGui context.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#define ImTextureID ImU64
#include <imgui.h>
#include <reshade.hpp>

#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

using namespace reshade;

extern const imgui_function_table_19250 init_imgui_function_table_19250();

// (More than the events ReShade has: addon_event::max exists only inside ReShade.)
static std::vector<void *> g_events[256];
static std::map<std::string, void (*)(api::effect_runtime *)> g_overlays;
static std::map<std::string, std::string> g_config;
static int g_addons = 0;
static bool g_quiet = false;

#define EXPORT extern "C" __declspec(dllexport)

EXPORT bool ReShadeRegisterAddon(void *, uint32_t version)
{
	if (version != RESHADE_API_VERSION)
	{
		printf("[fake ReShade] add-on built for API version %u, this is %u\n", version, RESHADE_API_VERSION);
		return false;
	}
	g_addons++;
	return true;
}
EXPORT void ReShadeUnregisterAddon(void *)
{
	g_addons--;
	for (auto &list : g_events)
		list.clear();
	g_overlays.clear();
}
EXPORT const void *ReShadeGetImGuiFunctionTable(uint32_t version)
{
	static const imgui_function_table_19250 table = init_imgui_function_table_19250();
	return version == 19250 ? &table : nullptr;
}
EXPORT void ReShadeRegisterEvent(addon_event ev, void *callback)
{
	if (static_cast<unsigned>(ev) >= 256)
		return;
	g_events[static_cast<int>(ev)].push_back(callback);
}
EXPORT void ReShadeUnregisterEvent(addon_event ev, void *callback)
{
	if (static_cast<unsigned>(ev) >= 256)
		return;
	auto &list = g_events[static_cast<int>(ev)];
	for (size_t i = 0; i < list.size(); i++)
		if (list[i] == callback)
			list.erase(list.begin() + i--);
}
EXPORT void ReShadeRegisterOverlay(const char *title, void (*callback)(api::effect_runtime *))
{
	g_overlays[title] = callback;
}
EXPORT void ReShadeUnregisterOverlay(const char *title, void (*)(api::effect_runtime *))
{
	g_overlays.erase(title);
}
EXPORT void ReShadeLogMessage(void *, int level, const char *message)
{
	if (!g_quiet)
		printf("  [log %d] %s\n", level, message);
}
EXPORT bool ReShadeGetConfigValue(void *, api::effect_runtime *, const char *section, const char *key, char *value, size_t *size)
{
	const auto found = g_config.find(std::string(section) + "." + key);
	if (found == g_config.end())
	{
		if (size != nullptr)
			*size = 0;
		return false;
	}
	if (value == nullptr)
	{
		*size = found->second.size() + 1;
		return true;
	}
	const size_t n = std::min(*size - 1, found->second.size());
	memcpy(value, found->second.data(), n);
	value[n] = 0;
	*size = found->second.size() + 1;
	return true;
}
EXPORT void ReShadeSetConfigValue(void *, api::effect_runtime *, const char *section, const char *key, const char *value)
{
	g_config[std::string(section) + "." + key] = value != nullptr ? value : "";
}
EXPORT void ReShadeSetConfigArray(void *, api::effect_runtime *, const char *section, const char *key, const char *value, size_t size)
{
	g_config[std::string(section) + "." + key] = std::string(value, size);
}
EXPORT bool ReShadeGetBasePath(char *path, size_t *size)
{
	if (path != nullptr && *size > 2)
		strcpy(path, ".");
	*size = 2;
	return true;
}

// --- For the harness -----------------------------------------------------------------------------------------------

EXPORT int FakeAddons()
{
	return g_addons;
}
EXPORT int FakeEvents(int ev, void ***out)
{
	if (ev < 0 || ev >= 256)
		return 0;
	*out = g_events[ev].data();
	return static_cast<int>(g_events[ev].size());
}
EXPORT void *FakeOverlay(const char *title)
{
	const auto found = g_overlays.find(title);
	return found != g_overlays.end() ? reinterpret_cast<void *>(found->second) : nullptr;
}
EXPORT void FakeSetConfig(const char *section, const char *key, const char *value)
{
	g_config[std::string(section) + "." + key] = value;
}
EXPORT const char *FakeGetConfig(const char *section, const char *key)
{
	const auto found = g_config.find(std::string(section) + "." + key);
	return found != g_config.end() ? found->second.c_str() : nullptr;
}
EXPORT void FakeQuiet(bool quiet)
{
	g_quiet = quiet;
}

// Draws one frame of an overlay in a real Dear ImGui context (fake_imgui.cpp: outside this file, whose ImGui calls
// reshade.hpp redirects through the function table an add-on is given). The number of draw commands made, or -1 if
// the overlay is missing.
int draw_in_imgui(const char *title, void (*callback)(void *), void *runtime);
EXPORT int FakeDrawOverlay(const char *title, api::effect_runtime *runtime)
{
	const auto found = g_overlays.find(title);
	if (found == g_overlays.end())
		return -1;
	return draw_in_imgui(title, reinterpret_cast<void (*)(void *)>(found->second), runtime);
}

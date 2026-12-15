// The stand-in ReShade's Dear ImGui context: one frame of an overlay, drawn with no renderer (the draw data is made and
// dropped). Kept apart from fake_reshade.cpp, where reshade.hpp turns ImGui calls into calls through an add-on's table.
#define ImTextureID ImU64
#include <imgui.h>

int draw_in_imgui(const char *title, void (*callback)(void *), void *runtime)
{
	if (ImGui::GetCurrentContext() == nullptr)
	{
		ImGui::CreateContext();
		ImGuiIO &io = ImGui::GetIO();
		io.IniFilename = nullptr;
		io.DisplaySize = ImVec2(1920, 1080);
		io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
	}
	ImGui::GetIO().DeltaTime = 1.f / 60;
	ImGui::NewFrame();
	ImGui::SetNextWindowSize(ImVec2(600, 900));
	ImGui::Begin(title);
	callback(runtime);
	ImGui::End();
	ImGui::Render();
	int commands = 0;
	if (const ImDrawData *data = ImGui::GetDrawData())
		for (const ImDrawList *list : data->CmdLists)
			commands += list->CmdBuffer.Size;
	return commands;
}

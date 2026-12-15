// Runs UniversalFrameWarp.fx's warp pass, as ReShade generates it for D3D11 (fxcheck's dump, through for_wine.py), on
// a real D3D11 implementation (under Wine), and checks its pixels: nothing changes with the warp off; the test turn
// and the add-on's warp turn the picture exactly as warp_core.h's source_of() says; the uncovered edge turns red with
// "show areas"; and zoom out shows the picture smaller inside an outline, sliding with a turn. Then all the passes in
// order, over frames of a turning world with a HUD drawn over it: the HUD is found and kept still, and a picture that
// stops turning with the mouse (a menu) is left alone, until the world turns again.
//   effect_test.exe <fx_1920x1080_mask0_perf0.hlsl>
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <map>
#include <string>
#include <vector>
#include "../../src/warp_core.h"

using Microsoft::WRL::ComPtr;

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

static const UINT W = 1920, H = 1080; // (the dump's BUFFER_WIDTH and BUFFER_HEIGHT)

struct Gpu
{
	ComPtr<ID3D11Device> device;
	ComPtr<ID3D11DeviceContext> context;
	ComPtr<ID3D11VertexShader> vs;
	ComPtr<ID3D11PixelShader> ps;
	ComPtr<ID3D11Buffer> globals;
	UINT globals_slot = 0, globals_size = 0;
	std::map<std::string, UINT> offsets; // each uniform's place in _Globals
	ComPtr<ID3D11SamplerState> sampler;
	ComPtr<ID3D11RasterizerState> no_culling; // (as ReShade draws its passes: PostProcessVS's triangle winds the other way)
	ComPtr<ID3D11ShaderResourceView> picture, depth;
	ComPtr<ID3D11Texture2D> target, readback;
	ComPtr<ID3D11RenderTargetView> rtv;
};

// The effect's uniforms, as the add-on and the effect's own settings would set them.
struct Uniforms
{
	float warp[4] = {0, 0, 0, 0};    // yaw, pitch, active, camera pitch
	float control[4] = {0, 0, 0, 0}; // test turn (rad), show areas, zoom out, -
	float fov = 90;
	int fov_axis = 0, edge_mode = 2; // black: uncovered pixels are easy to tell
	float edge_blur = 0;
};

static std::vector<float> run(Gpu &g, const Uniforms &u)
{
	std::vector<unsigned char> data(g.globals_size, 0);
	auto put = [&](const char *name, const void *value, size_t size) {
		const auto it = g.offsets.find(name);
		if (it != g.offsets.end())
			memcpy(&data[it->second], value, size);
	};
	put("V__UFW_Warp", u.warp, 16);
	put("V__UFW_Control", u.control, 16);
	put("V__UFW_FOV", &u.fov, 4);
	put("V__UFW_FovAxis", &u.fov_axis, 4);
	put("V__UFW_EdgeMode", &u.edge_mode, 4);
	put("V__UFW_EdgeBlur", &u.edge_blur, 4);
	g.context->UpdateSubresource(g.globals.Get(), 0, nullptr, data.data(), 0, 0);
	ID3D11RenderTargetView *rtv = g.rtv.Get();
	g.context->OMSetRenderTargets(1, &rtv, nullptr);
	D3D11_VIEWPORT vp = {0, 0, float(W), float(H), 0, 1};
	g.context->RSSetViewports(1, &vp);
	g.context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	g.context->RSSetState(g.no_culling.Get());
	g.context->VSSetShader(g.vs.Get(), nullptr, 0);
	g.context->PSSetShader(g.ps.Get(), nullptr, 0);
	ID3D11Buffer *cb = g.globals.Get();
	g.context->VSSetConstantBuffers(g.globals_slot, 1, &cb);
	g.context->PSSetConstantBuffers(g.globals_slot, 1, &cb);
	// t0: the back buffer, t1: depth, t2: the effect's own sampler of the back buffer.
	ID3D11ShaderResourceView *views[3] = {g.picture.Get(), g.depth.Get(), g.picture.Get()};
	g.context->PSSetShaderResources(0, 3, views);
	ID3D11SamplerState *sampler = g.sampler.Get();
	g.context->PSSetSamplers(0, 1, &sampler);
	g.context->Draw(3, 0);
	g.context->CopyResource(g.readback.Get(), g.target.Get());
	std::vector<float> out(size_t(W) * H * 4);
	D3D11_MAPPED_SUBRESOURCE map;
	if (SUCCEEDED(g.context->Map(g.readback.Get(), 0, D3D11_MAP_READ, 0, &map)))
	{
		for (UINT y = 0; y < H; y++)
			memcpy(&out[size_t(y) * W * 4], static_cast<const char *>(map.pData) + size_t(y) * map.RowPitch, W * 16);
		g.context->Unmap(g.readback.Get(), 0);
	}
	return out;
}

static const float *pixel(const std::vector<float> &out, UINT x, UINT y) { return &out[(size_t(y) * W + x) * 4]; }

// --- All the passes, in order, as ReShade runs them ------------------------------------------------------------
struct Pass
{
	ComPtr<ID3D11PixelShader> ps;
	std::vector<std::pair<std::string, UINT>> textures; // the names the pass reads, and their slots
	const char *target;                                 // a texture of the effect, or nullptr for the screen
};

struct Chain
{
	std::map<std::string, ComPtr<ID3D11Texture2D>> textures;
	std::map<std::string, ComPtr<ID3D11ShaderResourceView>> views;
	std::map<std::string, ComPtr<ID3D11RenderTargetView>> targets;
	ComPtr<ID3D11Texture2D> picture;
	ComPtr<ID3D11SamplerState> exact;
	std::vector<Pass> passes;
};

static void add_texture(Gpu &g, Chain &c, const char *name, UINT w, UINT h, DXGI_FORMAT format)
{
	D3D11_TEXTURE2D_DESC desc = {w, h, 1, 1, format, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, 0, 0};
	g.device->CreateTexture2D(&desc, nullptr, &c.textures[name]);
	g.device->CreateShaderResourceView(c.textures[name].Get(), nullptr, &c.views[name]);
	g.device->CreateRenderTargetView(c.textures[name].Get(), nullptr, &c.targets[name]);
	const float zero[4] = {0, 0, 0, 0};
	g.context->ClearRenderTargetView(c.targets[name].Get(), zero);
}

static bool add_pass(Gpu &g, Chain &c, const std::string &source, const char *entry, const char *target)
{
	ComPtr<ID3DBlob> code, errors;
	if (FAILED(D3DCompile(source.data(), source.size(), "effect", nullptr, nullptr, entry, "ps_5_0", 0, 0, &code, &errors)))
	{
		printf("FAIL: %s: %s\n", entry, errors ? (const char *)errors->GetBufferPointer() : "");
		failures++;
		return false;
	}
	Pass p;
	p.target = target;
	g.device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &p.ps);
	ComPtr<ID3D11ShaderReflection> r;
	D3DReflect(code->GetBufferPointer(), code->GetBufferSize(), IID_ID3D11ShaderReflection, reinterpret_cast<void **>(r.GetAddressOf()));
	D3D11_SHADER_DESC sd;
	r->GetDesc(&sd);
	for (UINT i = 0; i < sd.BoundResources; i++)
	{
		D3D11_SHADER_INPUT_BIND_DESC b;
		r->GetResourceBindingDesc(i, &b);
		if (b.Type == D3D_SIT_TEXTURE)
			p.textures.emplace_back(b.Name, b.BindPoint);
	}
	c.passes.push_back(p);
	return true;
}

// The effect's texture behind a sampler's name in the generated code (__V__UFW_HudB_t: the sampler UFW_HudB).
static std::string texture_of(const std::string &name)
{
	static const std::map<std::string, std::string> of = {{"__V__UFW_Prev_t", "UFW_PrevTex"}, {"__V__UFW_HudA_t", "UFW_HudATex"},
		{"__V__UFW_HudB_t", "UFW_HudBTex"}, {"__V__UFW_Blocks_t", "UFW_BlocksTex"}, {"__V__UFW_MenuA_t", "UFW_MenuATex"},
		{"__V__UFW_MenuB_t", "UFW_MenuBTex"}, {"__V__UFW_HudX_t", "UFW_HudXTex"}, {"__V__UFW_HudGrown_t", "UFW_HudGrownTex"}};
	const auto it = of.find(name);
	return it != of.end() ? it->second : "";
}

// One frame: the picture, then every pass; returns what reaches the screen.
static std::vector<float> run_chain(Gpu &g, Chain &c, const std::vector<float> &frame, const Uniforms &u)
{
	g.context->UpdateSubresource(c.picture.Get(), 0, nullptr, frame.data(), W * 16, 0);
	std::vector<unsigned char> data(g.globals_size, 0);
	auto put = [&](const char *name, const void *value, size_t size) {
		const auto it = g.offsets.find(name);
		if (it != g.offsets.end())
			memcpy(&data[it->second], value, size);
	};
	const int on = 1;
	put("V__UFW_Warp", u.warp, 16);
	put("V__UFW_Control", u.control, 16);
	put("V__UFW_FOV", &u.fov, 4);
	put("V__UFW_FovAxis", &u.fov_axis, 4);
	put("V__UFW_EdgeMode", &u.edge_mode, 4);
	put("V__UFW_EdgeBlur", &u.edge_blur, 4);
	put("V__UFW_AutoHud", &on, 4);
	put("V__UFW_AutoMenu", &on, 4);
	g.context->UpdateSubresource(g.globals.Get(), 0, nullptr, data.data(), 0, 0);
	g.context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	g.context->RSSetState(g.no_culling.Get());
	g.context->VSSetShader(g.vs.Get(), nullptr, 0);
	ID3D11Buffer *cb = g.globals.Get();
	g.context->VSSetConstantBuffers(g.globals_slot, 1, &cb);
	g.context->PSSetConstantBuffers(g.globals_slot, 1, &cb);
	ID3D11SamplerState *samplers[2] = {g.sampler.Get(), c.exact.Get()};
	g.context->PSSetSamplers(0, 2, samplers);
	for (const Pass &p : c.passes)
	{
		ID3D11ShaderResourceView *none[16] = {};
		g.context->PSSetShaderResources(0, 16, none);
		ID3D11RenderTargetView *rtv = p.target != nullptr ? c.targets[p.target].Get() : g.rtv.Get();
		D3D11_TEXTURE2D_DESC td;
		(p.target != nullptr ? c.textures[p.target].Get() : g.target.Get())->GetDesc(&td);
		g.context->OMSetRenderTargets(1, &rtv, nullptr);
		D3D11_VIEWPORT vp = {0, 0, float(td.Width), float(td.Height), 0, 1};
		g.context->RSSetViewports(1, &vp);
		for (const auto &[name, slot] : p.textures)
		{
			ID3D11ShaderResourceView *view = name.find("Depth") != std::string::npos ? g.depth.Get() : g.picture.Get();
			if (const std::string t = texture_of(name); !t.empty())
				view = c.views[t].Get();
			g.context->PSSetShaderResources(slot, 1, &view);
		}
		g.context->PSSetShader(p.ps.Get(), nullptr, 0);
		g.context->Draw(3, 0);
	}
	ID3D11RenderTargetView *none_rtv = nullptr;
	g.context->OMSetRenderTargets(1, &none_rtv, nullptr);
	g.context->CopyResource(g.readback.Get(), g.target.Get());
	std::vector<float> out(size_t(W) * H * 4);
	D3D11_MAPPED_SUBRESOURCE map;
	if (SUCCEEDED(g.context->Map(g.readback.Get(), 0, D3D11_MAP_READ, 0, &map)))
	{
		for (UINT y = 0; y < H; y++)
			memcpy(&out[size_t(y) * W * 4], static_cast<const char *>(map.pData) + size_t(y) * map.RowPitch, W * 16);
		g.context->Unmap(g.readback.Get(), 0);
	}
	return out;
}

// A world with detail everywhere (blocks of 8 pixels, each its own grey), shifted left by `shift` pixels as the camera
// turns right, with a HUD box (its own pattern, fixed on the screen) at x 100..400, y 850..1000.
static const UINT HUD_X0 = 100, HUD_X1 = 400, HUD_Y0 = 850, HUD_Y1 = 1000;
static std::vector<float> world(int shift, bool hud)
{
	auto grey = [](unsigned a, unsigned b, unsigned salt) {
		unsigned h = a * 73856093u ^ b * 19349663u ^ salt * 83492791u;
		h ^= h >> 13;
		h *= 0x5bd1e995u;
		h ^= h >> 15;
		return 0.1f + 0.8f * float(h & 1023) / 1023.f;
	};
	std::vector<float> f(size_t(W) * H * 4);
	for (UINT y = 0; y < H; y++)
		for (UINT x = 0; x < W; x++)
		{
			float *p = &f[(size_t(y) * W + x) * 4];
			const float v = grey(unsigned(int(x) + shift + 100000) / 8, y / 8, 1);
			p[0] = p[1] = p[2] = v; // (the world is grey)
			if (hud && x >= HUD_X0 && x < HUD_X1 && y >= HUD_Y0 && y < HUD_Y1)
			{
				// (The HUD is coloured, so that a copy of it anywhere else is easy to find.)
				const float h = grey(x / 4, y / 4, 2);
				p[0] = h;
				p[1] = h * 0.4f;
				p[2] = 0.1f;
			}
			p[3] = 1;
		}
	return f;
}

static void finding_hud_and_menus(Gpu &g, const std::string &source, double tan_x)
{
	Chain c;
	D3D11_TEXTURE2D_DESC desc = {W, H, 1, 1, DXGI_FORMAT_R32G32B32A32_FLOAT, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
	g.device->CreateTexture2D(&desc, nullptr, &c.picture);
	ComPtr<ID3D11ShaderResourceView> picture_view;
	g.device->CreateShaderResourceView(c.picture.Get(), nullptr, &picture_view);
	g.picture = picture_view;
	D3D11_SAMPLER_DESC sd = {};
	sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
	sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
	sd.MaxLOD = D3D11_FLOAT32_MAX;
	g.device->CreateSamplerState(&sd, &c.exact);
	add_texture(g, c, "UFW_PrevTex", W, H, DXGI_FORMAT_R8G8B8A8_UNORM);
	add_texture(g, c, "UFW_HudATex", W, H, DXGI_FORMAT_R8_UNORM);
	add_texture(g, c, "UFW_HudBTex", W, H, DXGI_FORMAT_R8_UNORM);
	add_texture(g, c, "UFW_HudXTex", W, H, DXGI_FORMAT_R8_UNORM);
	add_texture(g, c, "UFW_HudGrownTex", W, H, DXGI_FORMAT_R8_UNORM);
	add_texture(g, c, "UFW_BlocksTex", 32, 18, DXGI_FORMAT_R16G16_FLOAT);
	add_texture(g, c, "UFW_MenuATex", 1, 1, DXGI_FORMAT_R16_FLOAT);
	add_texture(g, c, "UFW_MenuBTex", 1, 1, DXGI_FORMAT_R16_FLOAT);
	add_texture(g, c, "UFW_AuxTex", W, H, DXGI_FORMAT_R16G16_FLOAT);
	const std::pair<const char *, const char *> passes[] = {{"F__PS_UniversalFrameWarpHud", "UFW_HudBTex"},
		{"F__PS_UniversalFrameWarpHudCopy", "UFW_HudATex"}, {"F__PS_UniversalFrameWarpGrowX", "UFW_HudXTex"},
		{"F__PS_UniversalFrameWarpGrowY", "UFW_HudGrownTex"}, {"F__PS_UniversalFrameWarpBlocks", "UFW_BlocksTex"},
		{"F__PS_UniversalFrameWarpMenu", "UFW_MenuBTex"}, {"F__PS_UniversalFrameWarpMenuCopy", "UFW_MenuATex"},
		{"F__PS_UniversalFrameWarpSave", "UFW_PrevTex"}, {"F__PS_UniversalFrameWarpAux", "UFW_AuxTex"}, {"F__PS_UniversalFrameWarp", nullptr}};
	for (const auto &[entry, target] : passes)
		if (!add_pass(g, c, source, entry, target))
			return;

	// Each frame, the camera turns by 20 pixels' worth.
	const float step_px = 20;
	const float turn = float(step_px * 2 * tan_x / W);
	Uniforms u;
	u.edge_mode = 0;
	u.control[3] = turn;
	// The warp turns by 3 degrees: enough to move the world, which the HUD must not follow.
	u.warp[0] = float(3 * ufw::PI / 180);
	u.warp[2] = 1;
	auto moved = [&](const std::vector<float> &in, const std::vector<float> &out, UINT x0, UINT x1, UINT y0, UINT y1) {
		int changed = 0, all = 0;
		for (UINT y = y0; y < y1; y += 3)
			for (UINT x = x0; x < x1; x += 3)
			{
				all++;
				changed += std::fabs(pixel(out, x, y)[0] - pixel(in, x, y)[0]) > 1e-3;
			}
		return all > 0 ? double(changed) / all : 0.0;
	};
	// (The HUD box, less a few pixels at its border, where the found area's soft edge lies.)
	const UINT hx0 = HUD_X0 + 4, hx1 = HUD_X1 - 4, hy0 = HUD_Y0 + 4, hy1 = HUD_Y1 - 4;

	// 1. Turning: after a few frames, the HUD stays still and the world is warped.
	int shift = 0;
	std::vector<float> frame, out;
	for (int i = 0; i < 8; i++)
	{
		shift += int(step_px);
		frame = world(shift, true);
		out = run_chain(g, c, frame, u);
	}
	const double hud_moved = moved(frame, out, hx0, hx1, hy0, hy1), world_moved = moved(frame, out, 600, 1800, 100, 800);
	// No second, moved copy of the HUD: the warp turns right, so a copy would land left of the box.
	auto copies = [&](const std::vector<float> &o) {
		int coloured = 0, all = 0;
		for (UINT y = HUD_Y0; y < HUD_Y1; y += 2)
			for (UINT x = 0; x < HUD_X0 - 2; x += 2)
			{
				all++;
				const float *p = pixel(o, x, y);
				coloured += std::fabs(p[0] - p[1]) > 0.05f;
			}
		return double(coloured) / all;
	};
	const double copy = copies(out);
	CHECK(copy < 0.01, "turning with a HUD: a moved copy of the HUD shows beside it (%.1f%% of the strip left of it)", copy * 100);
	if (copy < 0.01)
		printf("ok: no second, moved copy of the HUD beside it (%.2f%% of the strip)\n", copy * 100);
	CHECK(hud_moved < 0.02 && world_moved > 0.8, "turning with a HUD: %.0f%% of the HUD moved (want none), %.0f%% of the world (want most)",
		hud_moved * 100, world_moved * 100);
	if (hud_moved < 0.02 && world_moved > 0.8)
		printf("ok: turning, the HUD is found and kept still (%.1f%% moved) while the world is warped (%.0f%% moved)\n", hud_moved * 100,
			world_moved * 100);

	// 2. A menu: the mouse moves but the picture stays the same. Within a few frames nothing is warped.
	for (int i = 0; i < 4; i++)
		out = run_chain(g, c, frame, u);
	const double menu_moved = moved(frame, out, 0, W, 0, H);
	CHECK(menu_moved < 0.01, "in a menu, %.1f%% of the picture still moved", menu_moved * 100);
	if (menu_moved < 0.01)
		printf("ok: the mouse moves but the picture does not turn (a menu): left as it is (%.2f%% moved)\n", menu_moved * 100);

	// 3. Back in the game: the world turns again and the warp comes back.
	for (int i = 0; i < 4; i++)
	{
		shift += int(step_px);
		frame = world(shift, true);
		out = run_chain(g, c, frame, u);
	}
	const double back_world = moved(frame, out, 600, 1800, 100, 800), back_hud = moved(frame, out, hx0, hx1, hy0, hy1);
	CHECK(back_world > 0.8 && back_hud < 0.02, "back from the menu: %.0f%% of the world warped (want most), %.0f%% of the HUD (want none)",
		back_world * 100, back_hud * 100);
	if (back_world > 0.8 && back_hud < 0.02)
		printf("ok: back in the game, the warp returns (%.0f%% of the world moved, the HUD still)\n", back_world * 100);
}

int main(int argc, char **argv)
{
	if (argc < 2)
		return 2;
	FILE *f = fopen(argv[1], "rb");
	if (f == nullptr)
		return 2;
	std::string source;
	char buf[4096];
	for (size_t n; (n = fread(buf, 1, sizeof(buf), f)) > 0;)
		source.append(buf, n);
	fclose(f);

	Gpu g;
	const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
	HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, &level, 1, D3D11_SDK_VERSION, &g.device, nullptr, &g.context);
	if (FAILED(hr))
	{
		printf("no D3D11 device (0x%08lx)\n", hr);
		return 3;
	}
	ComPtr<ID3DBlob> vs, ps, errors;
	hr = D3DCompile(source.data(), source.size(), "effect", nullptr, nullptr, "F__PostProcessVS", "vs_5_0", 0, 0, &vs, &errors);
	CHECK(SUCCEEDED(hr), "vs: %s", errors ? (const char *)errors->GetBufferPointer() : "");
	hr = D3DCompile(source.data(), source.size(), "effect", nullptr, nullptr, "F__PS_UniversalFrameWarp", "ps_5_0", 0, 0, &ps, &errors);
	CHECK(SUCCEEDED(hr), "ps: %s", errors ? (const char *)errors->GetBufferPointer() : "");
	if (failures)
		return 1;
	g.device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &g.vs);
	g.device->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &g.ps);

	// Where each uniform lives in _Globals, from the compiled shader itself.
	ComPtr<ID3D11ShaderReflection> reflection;
	hr = D3DReflect(ps->GetBufferPointer(), ps->GetBufferSize(), IID_ID3D11ShaderReflection, reinterpret_cast<void **>(reflection.GetAddressOf()));
	CHECK(SUCCEEDED(hr), "no reflection (0x%08lx)", hr);
	if (failures)
		return 1;
	ID3D11ShaderReflectionConstantBuffer *globals = reflection->GetConstantBufferByName("_Globals");
	D3D11_SHADER_BUFFER_DESC gd = {};
	CHECK(globals != nullptr && SUCCEEDED(globals->GetDesc(&gd)), "no _Globals");
	if (failures)
		return 1;
	for (UINT i = 0; i < gd.Variables; i++)
	{
		D3D11_SHADER_VARIABLE_DESC vd;
		if (SUCCEEDED(globals->GetVariableByIndex(i)->GetDesc(&vd)))
			g.offsets[vd.Name] = vd.StartOffset;
	}
	D3D11_SHADER_INPUT_BIND_DESC bind;
	if (SUCCEEDED(reflection->GetResourceBindingDescByName("_Globals", &bind)))
		g.globals_slot = bind.BindPoint;
	g.globals_size = (gd.Size + 15) & ~15u;
	CHECK(g.offsets.count("V__UFW_Warp") && g.offsets.count("V__UFW_Control") && g.offsets.count("V__UFW_FOV"), "uniforms missing from _Globals");
	D3D11_BUFFER_DESC cbd = {g.globals_size, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
	g.device->CreateBuffer(&cbd, nullptr, &g.globals);
	printf("ok: the effect's warp pass compiles; %u uniforms in _Globals (%u bytes)\n", gd.Variables, gd.Size);

	D3D11_SAMPLER_DESC sd = {};
	sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
	sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
	sd.MaxLOD = D3D11_FLOAT32_MAX;
	g.device->CreateSamplerState(&sd, &g.sampler);
	D3D11_RASTERIZER_DESC rd = {};
	rd.FillMode = D3D11_FILL_SOLID;
	rd.CullMode = D3D11_CULL_NONE;
	rd.DepthClipEnable = TRUE;
	g.device->CreateRasterizerState(&rd, &g.no_culling);

	// The picture: each pixel holds its own coordinates (u, v), so the output says where it was taken from.
	std::vector<float> picture(size_t(W) * H * 4), depth(size_t(W) * H * 4, 1.f);
	for (UINT y = 0; y < H; y++)
		for (UINT x = 0; x < W; x++)
		{
			float *p = &picture[(size_t(y) * W + x) * 4];
			p[0] = (x + 0.5f) / W;
			p[1] = (y + 0.5f) / H;
			p[2] = 0.5f;
			p[3] = 1;
		}
	auto make = [&](const std::vector<float> &data) {
		D3D11_TEXTURE2D_DESC desc = {W, H, 1, 1, DXGI_FORMAT_R32G32B32A32_FLOAT, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
		D3D11_SUBRESOURCE_DATA init = {data.data(), W * 16, 0};
		ComPtr<ID3D11Texture2D> tex;
		ComPtr<ID3D11ShaderResourceView> srv;
		g.device->CreateTexture2D(&desc, &init, &tex);
		g.device->CreateShaderResourceView(tex.Get(), nullptr, &srv);
		return srv;
	};
	g.picture = make(picture);
	g.depth = make(depth);
	D3D11_TEXTURE2D_DESC td = {W, H, 1, 1, DXGI_FORMAT_R32G32B32A32_FLOAT, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
	g.device->CreateTexture2D(&td, nullptr, &g.target);
	g.device->CreateRenderTargetView(g.target.Get(), nullptr, &g.rtv);
	td.Usage = D3D11_USAGE_STAGING;
	td.BindFlags = 0;
	td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	g.device->CreateTexture2D(&td, nullptr, &g.readback);

	double tan_x, tan_y;
	ufw::lens(90, true, double(W) / H, tan_x, tan_y);

	// 1. Off: the picture as it is.
	{
		const auto out = run(g, Uniforms{});
		double worst = 0;
		for (UINT y = 0; y < H; y += 7)
			for (UINT x = 0; x < W; x += 7)
				worst = std::max(worst, std::fabs(pixel(out, x, y)[0] - (x + 0.5) / W) * W);
		CHECK(worst < 0.01, "changed %.4f px with everything off", worst);
		if (worst < 0.01)
			printf("ok: with the warp off and no test turn, the picture is left as it is\n");
	}

	// 2. A turn, from the add-on's warp and from the menu's test turn: every pixel taken from where source_of() says,
	// the uncovered edge black (edge mode) and, with show areas, tinted red.
	struct Case
	{
		const char *what;
		float warp_yaw, warp_pitch, test_deg;
		bool show;
	};
	const Case cases[] = {{"the menu's test turn of 5 deg", 0, 0, 5, false},
		{"the add-on's warp of 4 deg across, 2 up", float(4 * ufw::PI / 180), float(2 * ufw::PI / 180), 0, false},
		{"a test turn of -3 deg with show areas", 0, 0, -3, true}};
	for (const Case &k : cases)
	{
		Uniforms u;
		u.warp[0] = k.warp_yaw;
		u.warp[1] = k.warp_pitch;
		u.warp[2] = k.warp_yaw != 0 ? 1.f : 0.f;
		u.control[0] = float(k.test_deg * ufw::PI / 180);
		u.control[1] = k.show ? 1.f : 0.f;
		const auto out = run(g, u);
		const double yaw = k.warp_yaw + k.test_deg * ufw::PI / 180;
		double worst = 0;
		int inside = 0, edge = 0, red_ok = 0;
		for (UINT y = 0; y < H; y += 5)
			for (UINT x = 0; x < W; x += 5)
			{
				double su, sv;
				const double uu = (x + 0.5) / W, vv = (y + 0.5) / H;
				const bool front = ufw::source_of(uu, vv, yaw, k.warp_pitch, 0, tan_x, tan_y, su, sv);
				const float *p = pixel(out, x, y);
				// (A pixel or so either side of the edge is left out: the sampler clamps there.)
				if (front && su > 0.002 && su < 0.998 && sv > 0.002 && sv < 0.998)
				{
					worst = std::max({worst, std::fabs(p[0] - su) * W, std::fabs(p[1] - sv) * H});
					inside++;
				}
				else if (!front || su < -0.002 || su > 1.002 || sv < -0.002 || sv > 1.002)
				{
					edge++;
					const bool black = p[0] == 0 && p[1] == 0 && p[2] == 0;
					const bool red = std::fabs(p[0] - 0.4f) < 1e-3 && p[1] == 0 && p[2] == 0;
					red_ok += k.show ? red : black;
				}
			}
		CHECK(worst < 0.05 && inside > 1000 && edge > 100 && red_ok == edge, "%s: worst %.4f px over %d pixels; %d of %d uncovered pixels %s",
			k.what, worst, inside, red_ok, edge, k.show ? "red" : "black");
		if (worst < 0.05 && red_ok == edge)
			printf("ok: %s: %d pixels taken from where source_of() says (within %.4f px), %d uncovered pixels %s\n", k.what, inside, worst, edge,
				k.show ? "tinted red" : "black");
	}

	// 3. Zoom out by 0.5: the screen sees 1.5 times wider than the game's camera. Without a turn, the game's picture
	// fills the middle two thirds, with its outline around it and the dark surroundings outside; with a turn, the
	// picture slides by the turn while the grey frame of the screen's own middle stays.
	auto zoomed = [&](float test_deg, double &left_edge) {
		Uniforms u;
		u.control[0] = float(test_deg * ufw::PI / 180);
		u.control[2] = 0.5f;
		const auto out = run(g, u);
		const UINT y = H / 2;
		// The outline's first pixel along the middle row, from the left.
		left_edge = -1;
		for (UINT x = 0; x < W; x++)
		{
			const float *p = pixel(out, x, y);
			if (std::fabs(p[0] - 1) < 1e-3 && std::fabs(p[1] - 0.8f) < 1e-3 && std::fabs(p[2] - 0.2f) < 1e-3)
			{
				left_edge = x;
				break;
			}
		}
		const float *mid = pixel(out, W / 2, y);
		const float *corner = pixel(out, 4, 4);
		return std::make_pair(mid[0], corner[0]);
	};
	{
		double left = 0;
		const auto [mid, corner] = zoomed(0, left);
		// The game's picture spans the middle 1/1.5 of the screen: its left edge at (1 - 1/1.5) / 2 of the width.
		const double expected_left = (1 - 1 / 1.5) / 2 * W;
		CHECK(std::fabs(mid - 0.5f) < 1e-3, "zoomed out, the middle shows %f, not the picture's middle", mid);
		CHECK(std::fabs(corner - 0.06f) < 1e-3, "zoomed out, the corner is %f, not the dark surroundings", corner);
		CHECK(left > 0 && std::fabs(left - expected_left) < 4, "zoomed out, the outline starts at x=%.0f, expected about %.0f", left, expected_left);
		if (std::fabs(mid - 0.5f) < 1e-3 && std::fabs(corner - 0.06f) < 1e-3 && std::fabs(left - expected_left) < 4)
			printf("ok: zoom out 0.5: the picture fills the middle two thirds (outline at x=%.0f), dark around it\n", left);

		double turned_left = 0;
		zoomed(4, turned_left);
		// Turning right moves the picture left on screen: by how much the picture's left edge (u = 0) moves in the
		// 1.5x wider view, rotated 4 deg.
		const double angle_edge = std::atan(tan_x) + 4 * ufw::PI / 180; // the edge's angle from the turned view's middle
		const double expected = (0.5 - std::tan(angle_edge) / (tan_x * 1.5) * 0.5) * W;
		CHECK(turned_left >= 0 && std::fabs(turned_left - expected) < 6, "zoomed and turned 4 deg, the outline starts at x=%.0f, expected about %.0f",
			turned_left, expected);
		if (turned_left >= 0 && std::fabs(turned_left - expected) < 6)
			printf("ok: zoomed out and turned 4 deg: the picture slides left (outline from x=%.0f to x=%.0f)\n", left, turned_left);
	}

	finding_hud_and_menus(g, source, tan_x);

	printf(failures == 0 ? "effect: all checks passed\n" : "effect: %d failure(s)\n", failures);
	return failures == 0 ? 0 : 1;
}

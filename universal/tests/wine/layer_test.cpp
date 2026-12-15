// Runs the extra frames layer's shader on a real D3D11 implementation (under Wine: its own compiler and a software
// GPU) and checks every pixel against warp_core.h's source_of(), the same projection the core tests check.
//   layer_test.exe <layer.hlsl>
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <cmath>
#include <cstdio>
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

struct Constants
{
	float warp[4], lens[4], misc[4];
};

static const UINT W = 320, H = 180;

struct Gpu
{
	ComPtr<ID3D11Device> device;
	ComPtr<ID3D11DeviceContext> context;
	ComPtr<ID3D11VertexShader> vs;
	ComPtr<ID3D11PixelShader> ps;
	ComPtr<ID3D11Buffer> constants;
	ComPtr<ID3D11SamplerState> smooth, exact;
	ComPtr<ID3D11ShaderResourceView> color, aux;
	ComPtr<ID3D11Texture2D> target, readback;
	ComPtr<ID3D11RenderTargetView> rtv;
};

static ComPtr<ID3D11ShaderResourceView> texture(Gpu &g, DXGI_FORMAT format, const void *data, UINT pitch)
{
	D3D11_TEXTURE2D_DESC desc = {W, H, 1, 1, format, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
	D3D11_SUBRESOURCE_DATA init = {data, pitch, 0};
	ComPtr<ID3D11Texture2D> tex;
	ComPtr<ID3D11ShaderResourceView> srv;
	if (FAILED(g.device->CreateTexture2D(&desc, &init, &tex)) || FAILED(g.device->CreateShaderResourceView(tex.Get(), nullptr, &srv)))
		return nullptr;
	return srv;
}

// One draw; the output as float RGBA.
static std::vector<float> run(Gpu &g, const Constants &c, bool with_aux)
{
	g.context->UpdateSubresource(g.constants.Get(), 0, nullptr, &c, 0, 0);
	ID3D11RenderTargetView *rtv = g.rtv.Get();
	g.context->OMSetRenderTargets(1, &rtv, nullptr);
	D3D11_VIEWPORT vp = {0, 0, float(W), float(H), 0, 1};
	g.context->RSSetViewports(1, &vp);
	g.context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	g.context->VSSetShader(g.vs.Get(), nullptr, 0);
	g.context->PSSetShader(g.ps.Get(), nullptr, 0);
	ID3D11Buffer *cb = g.constants.Get();
	g.context->PSSetConstantBuffers(0, 1, &cb);
	ID3D11ShaderResourceView *views[2] = {g.color.Get(), with_aux ? g.aux.Get() : nullptr};
	g.context->PSSetShaderResources(0, 2, views);
	ID3D11SamplerState *samplers[2] = {g.smooth.Get(), g.exact.Get()};
	g.context->PSSetSamplers(0, 2, samplers);
	g.context->Draw(3, 0);
	g.context->CopyResource(g.readback.Get(), g.target.Get());
	std::vector<float> out(W * H * 4);
	D3D11_MAPPED_SUBRESOURCE map;
	if (SUCCEEDED(g.context->Map(g.readback.Get(), 0, D3D11_MAP_READ, 0, &map)))
	{
		for (UINT y = 0; y < H; y++)
			memcpy(&out[y * W * 4], static_cast<const char *>(map.pData) + y * map.RowPitch, W * 16);
		g.context->Unmap(g.readback.Get(), 0);
	}
	return out;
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
		hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, &level, 1, D3D11_SDK_VERSION, &g.device, nullptr, &g.context);
	if (FAILED(hr))
	{
		printf("no D3D11 device (0x%08lx)\n", hr);
		return 3;
	}
	ComPtr<ID3DBlob> vs, ps, errors;
	hr = D3DCompile(source.data(), source.size(), "layer", nullptr, nullptr, "vs", "vs_5_0", 0, 0, &vs, &errors);
	CHECK(SUCCEEDED(hr), "vs: %s", errors ? (const char *)errors->GetBufferPointer() : "");
	hr = D3DCompile(source.data(), source.size(), "layer", nullptr, nullptr, "ps", "ps_5_0", 0, 0, &ps, &errors);
	CHECK(SUCCEEDED(hr), "ps: %s", errors ? (const char *)errors->GetBufferPointer() : "");
	if (failures)
		return 1;
	printf("ok: the layer's shaders compile with D3DCompile (vs_5_0, ps_5_0)\n");
	g.device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &g.vs);
	g.device->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &g.ps);
	D3D11_BUFFER_DESC cbd = {sizeof(Constants), D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
	g.device->CreateBuffer(&cbd, nullptr, &g.constants);
	D3D11_SAMPLER_DESC sd = {};
	sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
	sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
	sd.MaxLOD = D3D11_FLOAT32_MAX;
	g.device->CreateSamplerState(&sd, &g.smooth);
	sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
	g.device->CreateSamplerState(&sd, &g.exact);

	// The picture: each pixel holds its own coordinates (u, v), so the output says where it was taken from.
	std::vector<float> picture(W * H * 4), aux(W * H * 2);
	for (UINT y = 0; y < H; y++)
		for (UINT x = 0; x < W; x++)
		{
			float *p = &picture[(y * W + x) * 4];
			p[0] = (x + 0.5f) / W;
			p[1] = (y + 0.5f) / H;
			p[2] = 0.25f;
			p[3] = 1;
			// Aux: depth 0.01 (near) in a 20x20 square at the bottom right; still (HUD) in a 40x20 strip at top left.
			aux[(y * W + x) * 2 + 0] = (x >= 280 && x < 300 && y >= 150 && y < 170) ? 0.01f : 0.9f;
			aux[(y * W + x) * 2 + 1] = (x < 40 && y < 20) ? 1.f : 0.f;
		}
	g.color = texture(g, DXGI_FORMAT_R32G32B32A32_FLOAT, picture.data(), W * 16);
	g.aux = texture(g, DXGI_FORMAT_R32G32_FLOAT, aux.data(), W * 8);
	D3D11_TEXTURE2D_DESC td = {W, H, 1, 1, DXGI_FORMAT_R32G32B32A32_FLOAT, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
	g.device->CreateTexture2D(&td, nullptr, &g.target);
	g.device->CreateRenderTargetView(g.target.Get(), nullptr, &g.rtv);
	td.Usage = D3D11_USAGE_STAGING;
	td.BindFlags = 0;
	td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	g.device->CreateTexture2D(&td, nullptr, &g.readback);
	if (!g.color || !g.aux || !g.rtv || !g.readback || !g.vs || !g.ps)
	{
		printf("setup failed\n");
		return 3;
	}

	double tan_x, tan_y;
	ufw::lens(90, true, double(W) / H, tan_x, tan_y);
	const auto pixel = [](const std::vector<float> &o, UINT x, UINT y) { return &o[(y * W + x) * 4]; };

	// 1. No warp: the picture as it is.
	{
		Constants c = {{0, 0, 0, 1}, {float(tan_x), float(tan_y), 0, 0}, {0, 0, 0, 0}};
		const auto o = run(g, c, false);
		double worst = 0;
		for (UINT y = 0; y < H; y++)
			for (UINT x = 0; x < W; x++)
				worst = std::max(worst, double(std::fabs(pixel(o, x, y)[0] - (x + 0.5f) / W) + std::fabs(pixel(o, x, y)[1] - (y + 0.5f) / H)));
		CHECK(worst < 1e-3, "worst %.5f", worst);
		printf("ok: no turn leaves the picture as it is (worst error %.6f)\n", worst);
	}

	// 2. Turns, against source_of(), for every pixel whose source is inside the picture. Edge pixels: clamped.
	struct Case
	{
		double yaw_deg, pitch_deg, camera_pitch_deg;
	} cases[] = {{3, 0, 0}, {-7.5, 0, 0}, {0, 4, 0}, {5, -3, 0}, {6, 2, 50}, {-4, -1, -60}, {12, 6, 0}};
	for (const Case &k : cases)
	{
		const double yaw = k.yaw_deg * ufw::PI / 180, pitch = k.pitch_deg * ufw::PI / 180, cam = k.camera_pitch_deg * ufw::PI / 180;
		Constants c = {{float(yaw), float(pitch), float(cam), 1}, {float(tan_x), float(tan_y), 0, 0}, {0, 0, 0, 0}};
		const auto o = run(g, c, false);
		double worst = 0, worst_edge = 0;
		UINT inside = 0, outside = 0;
		for (UINT y = 0; y < H; y++)
			for (UINT x = 0; x < W; x++)
			{
				double su, sv;
				const bool front = ufw::source_of((x + 0.5) / W, (y + 0.5) / H, yaw, pitch, cam, tan_x, tan_y, su, sv);
				if (!front)
					continue;
				const float *p = pixel(o, x, y);
				// Away from the border (where linear filtering meets the clamp) the colour is the source position.
				if (su > 1.0 / W && su < 1 - 1.0 / W && sv > 1.0 / H && sv < 1 - 1.0 / H)
				{
					worst = std::max(worst, std::fabs(p[0] - su) * W + std::fabs(p[1] - sv) * H);
					inside++;
				}
				else if (su < -0.01 || su > 1.01 || sv < -0.01 || sv > 1.01)
				{
					// Stretch mode: the nearest edge of the picture.
					const double cu = std::min(std::max(su, 0.5 / W), 1 - 0.5 / W), cv = std::min(std::max(sv, 0.5 / H), 1 - 0.5 / H);
					worst_edge = std::max(worst_edge, std::fabs(p[0] - cu) * W + std::fabs(p[1] - cv) * H);
					outside++;
				}
			}
		CHECK(worst < 0.05, "yaw %.1f pitch %.1f camera %.0f: worst %.4f px", k.yaw_deg, k.pitch_deg, k.camera_pitch_deg, worst);
		CHECK(worst_edge < 0.05, "edge, yaw %.1f pitch %.1f: worst %.4f px", k.yaw_deg, k.pitch_deg, worst_edge);
		printf("ok: turn %+5.1f/%+4.1f deg (camera pitch %+3.0f): %u pixels match source_of() within %.4f px, %u edge pixels stretched within %.4f px\n",
			k.yaw_deg, k.pitch_deg, k.camera_pitch_deg, inside, worst, outside, worst_edge);
	}

	// 3. Edge modes: black, mirror.
	{
		const double yaw = 10 * ufw::PI / 180;
		Constants c = {{float(yaw), 0, 0, 1}, {float(tan_x), float(tan_y), 2, 0}, {0, 0, 0, 0}};
		auto o = run(g, c, false);
		const float *p = pixel(o, W - 1, H / 2);
		CHECK(p[0] == 0 && p[1] == 0 && p[2] == 0, "black edge: %f %f %f", p[0], p[1], p[2]);
		c.lens[2] = 1;
		o = run(g, c, false);
		double su, sv;
		ufw::source_of((W - 0.5) / W, (H / 2 + 0.5) / H, yaw, 0, 0, tan_x, tan_y, su, sv);
		p = pixel(o, W - 1, H / 2);
		CHECK(std::fabs(p[0] - (2 - su)) * W < 0.6, "mirror: %f, expected %f", p[0], 2 - su);
		printf("ok: edge modes: black gives black, mirror reflects (%.4f vs %.4f)\n", p[0], 2 - su);
	}

	// 4. Still areas (HUD) and near pixels (weapon) stay where they are; elsewhere it warps.
	{
		const double yaw = 4 * ufw::PI / 180;
		Constants c = {{float(yaw), 0, 0, 1}, {float(tan_x), float(tan_y), 0, 0}, {0.05f, 0, 1, 0}};
		const auto o = run(g, c, true);
		const float *hud = pixel(o, 10, 10), *gun = pixel(o, 290, 160), *world = pixel(o, 160, 90);
		CHECK(std::fabs(hud[0] - 10.5f / W) < 1e-4 && std::fabs(hud[1] - 10.5f / H) < 1e-4, "HUD moved: %f %f", hud[0], hud[1]);
		CHECK(std::fabs(gun[0] - 290.5f / W) < 1e-4 && std::fabs(gun[1] - 160.5f / H) < 1e-4, "near pixel moved: %f %f", gun[0], gun[1]);
		double su, sv;
		ufw::source_of(160.5 / W, 90.5 / H, yaw, 0, 0, tan_x, tan_y, su, sv);
		CHECK(std::fabs(world[0] - su) * W < 0.05, "world did not warp: %f vs %f", world[0], su);
		printf("ok: HUD and near pixels stay put, the rest warps\n");
		// Show areas: still pixels tinted green.
		c.misc[1] = 1;
		const auto t = run(g, c, true);
		CHECK(pixel(t, 10, 10)[1] > hud[1] + 0.1, "no green tint");
		printf("ok: 'show areas' tints the still area\n");
	}

	// 5. Not active: untouched.
	{
		Constants c = {{0.2f, 0.1f, 0, 0}, {float(tan_x), float(tan_y), 0, 0}, {0, 0, 0, 0}};
		const auto o = run(g, c, false);
		CHECK(std::fabs(pixel(o, 100, 50)[0] - 100.5f / W) < 1e-4, "warped while off");
		printf("ok: nothing happens while the warp is off\n");
	}
	printf(failures == 0 ? "layer shader: all checks passed\n" : "layer shader: %d failure(s)\n", failures);
	return failures == 0 ? 0 : 1;
}

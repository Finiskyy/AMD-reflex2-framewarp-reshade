// Compiles a ReShade effect with ReShade's own FX compiler (its source, built for the host), to HLSL and SPIR-V,
// with a few screen sizes and with the optional HUD mask on and off. Exit code 0 if all compile.
//   fxcheck <shader.fx> <folder with ReShade.fxh> [folder to write the generated HLSL to]
// With the third argument, the HLSL generated for D3D11 is written out (one file per variant, with a list of its entry
// points), for compiling with D3DCompile as ReShade does (see tests/wine/hlsl_compile.cpp).
#include "effect_parser.hpp"
#include "effect_preprocessor.hpp"
#include "effect_codegen.hpp"
#include "effect_module.hpp"
#include <cstdio>
#include <fstream>
#include <memory>

static const char *g_dump = nullptr;

static bool one(const char *file, const char *include, int width, int height, bool mask, bool spirv, bool perf)
{
	reshadefx::preprocessor pp;
	pp.add_include_path(include);
	pp.add_macro_definition("__RESHADE__", "60800");
	pp.add_macro_definition("__RESHADE_PERFORMANCE_MODE__", perf ? "1" : "0");
	pp.add_macro_definition("__RENDERER__", spirv ? "0x20000" : "0xb000");
	pp.add_macro_definition("BUFFER_WIDTH", std::to_string(width));
	pp.add_macro_definition("BUFFER_HEIGHT", std::to_string(height));
	pp.add_macro_definition("BUFFER_RCP_WIDTH", "(1.0 / BUFFER_WIDTH)");
	pp.add_macro_definition("BUFFER_RCP_HEIGHT", "(1.0 / BUFFER_HEIGHT)");
	pp.add_macro_definition("BUFFER_COLOR_BIT_DEPTH", "8");
	pp.add_macro_definition("BUFFER_COLOR_SPACE", "1");
	pp.add_macro_definition("UFW_HUD_MASK", mask ? "1" : "0");
	if (!pp.append_file(file))
	{
		fprintf(stderr, "preprocessor:\n%s\n", pp.errors().c_str());
		return false;
	}
	std::unique_ptr<reshadefx::codegen> cg(spirv ? reshadefx::create_codegen_spirv(true, false, perf) : reshadefx::create_codegen_hlsl(50, false, perf));
	reshadefx::parser parser;
	if (!parser.parse(pp.output(), cg.get()))
	{
		fprintf(stderr, "parser (%dx%d mask=%d %s):\n%s\n", width, height, mask, spirv ? "spirv" : "hlsl", parser.errors().c_str());
		return false;
	}
	if (!parser.errors().empty())
		fprintf(stderr, "warnings:\n%s\n", parser.errors().c_str());
	const reshadefx::effect_module &m = cg->module();
	bool live = false;
	for (const auto &u : m.uniforms)
		live |= u.name == "UFW_Warp";
	if (!live)
	{
		fprintf(stderr, "UFW_Warp is not a live uniform (perf=%d)\n", perf);
		return false;
	}
	if (g_dump != nullptr && !spirv)
	{
		const std::string base = std::string(g_dump) + "/fx_" + std::to_string(width) + "x" + std::to_string(height) + "_mask" + std::to_string(mask) +
			"_perf" + std::to_string(perf);
		std::ofstream(base + ".hlsl") << cg->finalize_code();
		std::ofstream entries(base + ".entries");
		for (const auto &e : m.entry_points)
			entries << (e.second == reshadefx::shader_type::vertex ? "vs_5_0 " : e.second == reshadefx::shader_type::pixel ? "ps_5_0 " : "cs_5_0 ") << e.first << "\n";
	}
	printf("ok: %dx%d mask=%d %s perf=%d (%zu techniques, %zu uniforms)\n", width, height, mask, spirv ? "spirv" : "hlsl", perf, m.techniques.size(), m.uniforms.size());
	return true;
}

int main(int argc, char **argv)
{
	if (argc < 3)
		return 2;
	if (argc > 3)
		g_dump = argv[3];
	bool all = true;
	for (bool spirv : {false, true})
		for (bool mask : {false, true})
			for (bool perf : {false, true})
				all &= one(argv[1], argv[2], 2560, 1440, mask, spirv, perf);
	all &= one(argv[1], argv[2], 1920, 1080, false, false, false);
	all &= one(argv[1], argv[2], 3440, 1440, false, true, false);
	return all ? 0 : 1;
}

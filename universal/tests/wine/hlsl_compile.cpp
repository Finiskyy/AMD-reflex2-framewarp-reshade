// Compiles each entry point of HLSL files written by fxcheck with D3DCompile, the way ReShade compiles effects for
// D3D11 (shader model 5). Under Wine this is Wine's compiler, not Microsoft's: a stand-in, stricter in places.
//   hlsl_compile.exe <file.hlsl>...   (each with <file>.entries beside it)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3dcompiler.h>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>

int main(int argc, char **argv)
{
	int failures = 0, compiled = 0;
	for (int i = 1; i < argc; i++)
	{
		std::ifstream file(argv[i]);
		std::stringstream text;
		text << file.rdbuf();
		const std::string hlsl = text.str();
		std::string list = argv[i];
		list = list.substr(0, list.size() - 5) + ".entries";
		std::ifstream entries(list);
		std::string profile, name;
		while (entries >> profile >> name)
		{
			ID3DBlob *code = nullptr, *errors = nullptr;
			const HRESULT hr = D3DCompile(hlsl.data(), hlsl.size(), argv[i], nullptr, nullptr, name.c_str(), profile.c_str(), D3DCOMPILE_ENABLE_STRICTNESS, 0, &code, &errors);
			if (FAILED(hr))
			{
				printf("FAIL %s %s %s:\n%s\n", argv[i], profile.c_str(), name.c_str(), errors ? static_cast<const char *>(errors->GetBufferPointer()) : "");
				failures++;
			}
			else
				compiled++;
			if (code)
				code->Release();
			if (errors)
				errors->Release();
		}
	}
	printf(failures == 0 ? "ok: %d entry points compile with D3DCompile\n" : "%d entry points compiled, %d failed\n", compiled, failures);
	return failures == 0 ? 0 : 1;
}

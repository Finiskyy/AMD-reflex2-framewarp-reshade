// An empty DLL named like EasyAntiCheat's client module, for checking that the add-on keeps its hands off a game that
// has an anti-cheat loaded. It does nothing.
#include <windows.h>
BOOL APIENTRY DllMain(HMODULE, DWORD, LPVOID)
{
	return TRUE;
}

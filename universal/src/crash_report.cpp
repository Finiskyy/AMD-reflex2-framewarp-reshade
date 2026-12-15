// See crash_report.h. Written to work inside a crashing process: no allocation, no C runtime formatting, and every
// read of the stack checked first.
#include "crash_report.h"
#include <stdint.h>

namespace crash
{
	static HMODULE g_addon = nullptr;
	static uintptr_t g_begin = 0, g_end = 0;
	static wchar_t g_path[MAX_PATH] = L"";
	static const char *g_build = "";
	static void *g_handler = nullptr;
	static LPTOP_LEVEL_EXCEPTION_FILTER g_previous = nullptr;
	static volatile LONG g_reports = 0;
	static volatile const char *g_step = "loading";
	static CRITICAL_SECTION g_file_lock;
	static const char *g_seen[96];
	static volatile LONG g_seen_count = 0;
	static volatile LONG g_started = 0;

	// --- Text, without the C runtime ---------------------------------------------------------------------------

	struct Text
	{
		char data[8192];
		int length = 0;
		void add(const char *s)
		{
			while (s != nullptr && *s != 0 && length < static_cast<int>(sizeof(data)) - 1)
				data[length++] = *s++;
		}
		void hex(uint64_t v, int digits = 0)
		{
			char buffer[17];
			int n = 0;
			do
			{
				buffer[n++] = "0123456789ABCDEF"[v & 15];
				v >>= 4;
			} while (v != 0 || n < digits);
			add("0x");
			while (n > 0 && length < static_cast<int>(sizeof(data)) - 1)
				data[length++] = buffer[--n];
		}
		void number(uint64_t v)
		{
			char buffer[21];
			int n = 0;
			do
			{
				buffer[n++] = static_cast<char>('0' + v % 10);
				v /= 10;
			} while (v != 0);
			while (n > 0 && length < static_cast<int>(sizeof(data)) - 1)
				data[length++] = buffer[--n];
		}
	};

	static void write(const Text &text)
	{
		if (g_path[0] == 0)
			return;
		EnterCriticalSection(&g_file_lock);
		const HANDLE file = CreateFileW(g_path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (file != INVALID_HANDLE_VALUE)
		{
			DWORD written = 0;
			WriteFile(file, text.data, static_cast<DWORD>(text.length), &written, nullptr);
			FlushFileBuffers(file);
			CloseHandle(file);
		}
		LeaveCriticalSection(&g_file_lock);
	}

	static bool readable(const void *p, size_t size)
	{
		MEMORY_BASIC_INFORMATION info;
		if (VirtualQuery(p, &info, sizeof(info)) == 0 || info.State != MEM_COMMIT || (info.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0)
			return false;
		return reinterpret_cast<uintptr_t>(p) + size <= reinterpret_cast<uintptr_t>(info.BaseAddress) + info.RegionSize;
	}

	// "module.dll+0x1234" for an address.
	static void where(Text &text, uint64_t address)
	{
		HMODULE module = nullptr;
		if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
				reinterpret_cast<LPCWSTR>(address), &module) ||
			module == nullptr)
		{
			text.hex(address);
			return;
		}
		char path[MAX_PATH];
		const DWORD n = GetModuleFileNameA(module, path, MAX_PATH);
		const char *name = path;
		for (DWORD i = 0; i < n; i++)
			if (path[i] == '\\' || path[i] == '/')
				name = path + i + 1;
		text.add(n != 0 ? name : "?");
		text.add("+");
		text.hex(address - reinterpret_cast<uintptr_t>(module));
		if (module == g_addon)
			text.add("   <- this add-on");
	}

	static bool ours(uint64_t address) { return address >= g_begin && address < g_end; }

	// The call chain from the crash, by the unwind data of each function (or the return address on the stack).
	static int chain(const CONTEXT &crashed, uint64_t *out, int most)
	{
		CONTEXT context = crashed;
		int n = 0;
		while (n < most && context.Rip != 0)
		{
			out[n++] = context.Rip;
			DWORD64 base = 0;
			PRUNTIME_FUNCTION function = RtlLookupFunctionEntry(context.Rip, &base, nullptr);
			if (function == nullptr)
			{
				// A leaf function: the return address is on top of the stack.
				if (!readable(reinterpret_cast<void *>(context.Rsp), 8))
					break;
				context.Rip = *reinterpret_cast<DWORD64 *>(context.Rsp);
				context.Rsp += 8;
			}
			else
			{
				void *handler_data = nullptr;
				DWORD64 frame = 0;
				RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, context.Rip, function, &context, &handler_data, &frame, nullptr);
			}
			if (!readable(reinterpret_cast<void *>(context.Rsp), 8))
				break;
		}
		return n;
	}

	static const char *code_name(DWORD code)
	{
		switch (code)
		{
		case EXCEPTION_ACCESS_VIOLATION: return "access violation";
		case EXCEPTION_ILLEGAL_INSTRUCTION: return "illegal instruction";
		case EXCEPTION_PRIV_INSTRUCTION: return "privileged instruction";
		case EXCEPTION_INT_DIVIDE_BY_ZERO: return "integer divide by zero";
		case EXCEPTION_STACK_OVERFLOW: return "stack overflow";
		case EXCEPTION_IN_PAGE_ERROR: return "in-page error";
		case EXCEPTION_ARRAY_BOUNDS_EXCEEDED: return "array bounds exceeded";
		case 0xC0000374: return "heap corruption";
		case 0xC0000409: return "stack buffer overrun / fail fast";
		case 0xE06D7363: return "C++ exception (MSVC)";
		case 0x20474343: return "C++ exception (GCC)";
		default: return nullptr;
		}
	}

	static void report(EXCEPTION_POINTERS *info, const char *how)
	{
		if (InterlockedIncrement(&g_reports) > 3)
			return;
		Text text;
		const EXCEPTION_RECORD &record = *info->ExceptionRecord;
		text.add("\r\n=== crash (");
		text.add(how);
		text.add(") on thread ");
		text.number(GetCurrentThreadId());
		text.add("\r\nexception ");
		text.hex(record.ExceptionCode, 8);
		if (const char *name = code_name(record.ExceptionCode))
		{
			text.add(" ");
			text.add(name);
		}
		if (record.ExceptionCode == EXCEPTION_ACCESS_VIOLATION && record.NumberParameters >= 2)
		{
			text.add(record.ExceptionInformation[0] == 0 ? ", reading " : record.ExceptionInformation[0] == 1 ? ", writing " : ", executing ");
			text.hex(record.ExceptionInformation[1]);
		}
		text.add("\r\nat ");
		where(text, reinterpret_cast<uint64_t>(record.ExceptionAddress));
		text.add("\r\nthe add-on's last step: ");
		text.add(const_cast<const char *>(g_step));
		text.add("\r\ncall chain:\r\n");
		uint64_t frames[40];
		const int n = record.ExceptionCode == EXCEPTION_STACK_OVERFLOW ? 0 : chain(*info->ContextRecord, frames, 40);
		for (int i = 0; i < n; i++)
		{
			text.add("  ");
			where(text, frames[i]);
			text.add("\r\n");
		}
		const CONTEXT &c = *info->ContextRecord;
		const struct { const char *name; DWORD64 value; } registers[] = {{"rax", c.Rax}, {"rbx", c.Rbx}, {"rcx", c.Rcx}, {"rdx", c.Rdx},
			{"rsi", c.Rsi}, {"rdi", c.Rdi}, {"rbp", c.Rbp}, {"rsp", c.Rsp}, {"r8", c.R8}, {"r9", c.R9}, {"r10", c.R10}, {"r11", c.R11},
			{"r12", c.R12}, {"r13", c.R13}, {"r14", c.R14}, {"r15", c.R15}};
		text.add("registers:");
		for (int i = 0; i < 16; i++)
		{
			text.add(i % 4 == 0 ? "\r\n  " : "  ");
			text.add(registers[i].name);
			text.add("=");
			text.hex(registers[i].value, 16);
		}
		text.add("\r\n");
		write(text);
	}

	static bool fatal(DWORD code)
	{
		return code == EXCEPTION_ACCESS_VIOLATION || code == EXCEPTION_ILLEGAL_INSTRUCTION || code == EXCEPTION_PRIV_INSTRUCTION ||
			code == EXCEPTION_INT_DIVIDE_BY_ZERO || code == EXCEPTION_STACK_OVERFLOW || code == EXCEPTION_IN_PAGE_ERROR ||
			code == EXCEPTION_ARRAY_BOUNDS_EXCEEDED || code == 0xC0000374 || code == 0x20474343;
	}

	// Every exception passes here first. Games raise and handle some on purpose (engines, scripting runtimes, DRM),
	// so only one with this add-on's code on its call chain is reported here; nothing is handled.
	static LONG CALLBACK first_chance(EXCEPTION_POINTERS *info)
	{
		const DWORD code = info->ExceptionRecord->ExceptionCode;
		if (!fatal(code))
			return EXCEPTION_CONTINUE_SEARCH;
		bool involved = ours(reinterpret_cast<uint64_t>(info->ExceptionRecord->ExceptionAddress));
		if (!involved && code != EXCEPTION_STACK_OVERFLOW)
		{
			uint64_t frames[24];
			const int n = chain(*info->ContextRecord, frames, 24);
			for (int i = 0; i < n && !involved; i++)
				involved = ours(frames[i]);
		}
		if (involved)
			report(info, "the add-on's code is on the call chain");
		return EXCEPTION_CONTINUE_SEARCH;
	}

	// An exception nobody handled: the game is about to close, whoever's code it was.
	static LONG WINAPI last_chance(EXCEPTION_POINTERS *info)
	{
		report(info, "unhandled");
		return g_previous != nullptr ? g_previous(info) : EXCEPTION_CONTINUE_SEARCH;
	}

	void start(HMODULE addon, const char *build)
	{
		g_addon = addon;
		g_build = build;
		InitializeCriticalSection(&g_file_lock);
		const auto dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(addon);
		const auto nt = reinterpret_cast<const IMAGE_NT_HEADERS *>(reinterpret_cast<const BYTE *>(addon) + dos->e_lfanew);
		g_begin = reinterpret_cast<uintptr_t>(addon);
		g_end = g_begin + nt->OptionalHeader.SizeOfImage;

		const DWORD n = GetModuleFileNameW(addon, g_path, MAX_PATH);
		DWORD slash = 0;
		for (DWORD i = 0; i < n; i++)
			if (g_path[i] == L'\\' || g_path[i] == L'/')
				slash = i + 1;
		const wchar_t name[] = L"UniversalFrameWarp-debug.txt";
		if (n == 0 || slash + sizeof(name) / sizeof(wchar_t) >= MAX_PATH)
			g_path[0] = 0;
		else
		{
			for (size_t i = 0; i < sizeof(name) / sizeof(wchar_t); i++)
				g_path[slash + i] = name[i];
			DeleteFileW(g_path); // (a new file each time the game starts)
		}

		Text text;
		text.add("Universal Frame Warp ");
		text.add(build);
		text.add(", loaded at ");
		text.hex(g_begin);
		text.add(" into ");
		char exe[MAX_PATH];
		if (GetModuleFileNameA(nullptr, exe, MAX_PATH) != 0)
			text.add(exe);
		text.add("\r\nWindows ");
		// (RtlGetVersion: GetVersionEx lies to programs without a manifest.)
		using RtlGetVersionFn = LONG(WINAPI *)(OSVERSIONINFOW *);
		if (const auto get_version = reinterpret_cast<RtlGetVersionFn>(reinterpret_cast<void *>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion"))))
		{
			OSVERSIONINFOW version = {sizeof(version)};
			if (get_version(&version) == 0)
			{
				text.number(version.dwMajorVersion);
				text.add(".");
				text.number(version.dwMinorVersion);
				text.add(".");
				text.number(version.dwBuildNumber);
			}
		}
		text.add("\r\nsteps (each the first time it happens):\r\n");
		write(text);

		g_handler = AddVectoredExceptionHandler(1, first_chance);
		g_previous = SetUnhandledExceptionFilter(last_chance);
		InterlockedExchange(&g_started, 1);
	}

	void stop()
	{
		if (InterlockedExchange(&g_started, 0) == 0)
			return;
		if (g_handler != nullptr)
			RemoveVectoredExceptionHandler(g_handler);
		g_handler = nullptr;
		// (Put the previous filter back only if nobody replaced this one since.)
		const LPTOP_LEVEL_EXCEPTION_FILTER now = SetUnhandledExceptionFilter(g_previous);
		if (now != last_chance)
			SetUnhandledExceptionFilter(now);
		first("unloaded");
	}

	void step(const char *what) { g_step = what; }

	void first(const char *what)
	{
		g_step = what;
		const LONG count = g_seen_count;
		for (LONG i = 0; i < count && i < static_cast<LONG>(sizeof(g_seen) / sizeof(g_seen[0])); i++)
			if (g_seen[i] == what)
				return;
		if (g_path[0] == 0)
			return;
		EnterCriticalSection(&g_file_lock);
		bool seen = false;
		for (LONG i = 0; i < g_seen_count; i++)
			seen |= g_seen[i] == what;
		const bool add = !seen && g_seen_count < static_cast<LONG>(sizeof(g_seen) / sizeof(g_seen[0]));
		if (add)
		{
			g_seen[g_seen_count] = what;
			InterlockedIncrement(&g_seen_count);
		}
		LeaveCriticalSection(&g_file_lock);
		if (!add)
			return;
		Text text;
		text.add("  ");
		text.number(GetTickCount64() % 100000000);
		text.add(" ms  thread ");
		text.number(GetCurrentThreadId());
		text.add("  ");
		text.add(what);
		text.add("\r\n");
		write(text);
	}
}

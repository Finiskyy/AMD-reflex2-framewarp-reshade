// The stand-in ReShade's functions that return a struct, compiled with the Microsoft x64 C++ ABI
// (clang --target=x86_64-pc-windows-msvc), as the real ReShade is built with MSVC. The harness puts them in the vtables
// of its stand-in effect runtime and device, so the add-on is checked against the calling convention it meets in
// real games (a MinGW-built stand-in shares the add-on's conventions and can't catch a mismatch).
//
// The answers come from the harness (harness_answer) through a plain C call, the same in both ABIs. Nothing from
// the C or C++ library is used, so the object links into the MinGW-built harness.
typedef unsigned long long u64;

extern "C" void harness_answer(int which, void *self, void *out, u64 a, u64 b);

template <unsigned N>
struct value
{
	unsigned char bytes[N];
};

struct host
{
	// A member function returning a struct: under the Microsoft ABI the caller passes `this` in RCX, a pointer to the
	// result in RDX, and the arguments from R8 on. Every such function in ReShade takes at most two arguments that fit
	// in a register; a function taking fewer just ignores the rest.
	template <int which, unsigned N>
	value<N> get(u64 a, u64 b)
	{
		value<N> result;
		harness_answer(which, this, &result, a, b);
		return result;
	}
};

template <int which, unsigned N>
static void *address()
{
	value<N> (host::*m)(u64, u64) = &host::get<which, N>;
	static_assert(sizeof(m) == sizeof(void *), "a single-inheritance pointer to member is the code address");
	void *p;
	__builtin_memcpy(&p, &m, sizeof(p));
	return p;
}

// which: 0 find_uniform_variable, 1 find_texture_variable, 2 find_technique, 3 get_back_buffer (effect runtime);
// 4 get_resource_from_view, 5 get_resource_desc, 6 get_resource_view_desc (device). Sizes are checked by the harness.
extern "C" void *msvc_method(int which)
{
	switch (which)
	{
	case 0: return address<0, 8>();
	case 1: return address<1, 8>();
	case 2: return address<2, 8>();
	case 3: return address<3, 8>();
	case 4: return address<4, 8>();
	case 5: return address<5, 48>();
	case 6: return address<6, 24>();
	}
	return nullptr;
}

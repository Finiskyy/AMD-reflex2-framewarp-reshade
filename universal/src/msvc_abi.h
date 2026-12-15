// ReShade is built with MSVC. In the Microsoft x64 ABI, a C++ member function that returns a struct (any size) takes
// a hidden pointer to the result in RDX, after `this`, and its other arguments move one register along. GCC (MinGW)
// returns a struct of 8 bytes or less in RAX instead, and passes a larger result's pointer before `this`. So a
// MinGW build that called, say, effect_runtime::find_uniform_variable directly would hand ReShade the wrong
// registers and crash the game.
//
// UFW_RET(obj, method, args...) calls a ReShade method that returns a struct. With MSVC it's a plain call. With
// MinGW it calls the method's vtable slot as a free function: free functions pass (this, result, args...) in the
// same registers MSVC uses for the member function. Both compilers lay out the vtables of ReShade's interfaces the
// same way (single inheritance, no virtual destructors, no overloaded virtual functions within an interface;
// tests/wine/run.sh checks the add-on against a stand-in ReShade built with the Microsoft ABI).
#pragma once

#if defined(__GNUC__) && !defined(_MSC_VER)
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

namespace ufw_abi
{
	// Itanium-ABI pointer to a virtual member function: 1 + the slot's byte offset in the vtable.
	template <class M>
	inline std::size_t slot(M m)
	{
		struct { std::uintptr_t ptr; std::ptrdiff_t adj; } raw;
		static_assert(sizeof(m) == sizeof(raw));
		std::memcpy(&raw, &m, sizeof(raw));
		return (raw.ptr - 1) / sizeof(void *);
	}

	template <class R, class C, class... P>
	struct caller
	{
		template <class O, class... A>
		static R call(O *obj, std::size_t index, A... args)
		{
			C *const self = obj; // the interface that declares the method (single inheritance: same address)
			using fn = R *(*)(C *, R *, P...);
			const fn f = reinterpret_cast<fn>((*(void *const *const *)self)[index]);
			R result {};
			f(self, &result, static_cast<P>(args)...);
			return result;
		}
	};

	template <class R, class C, class... P>
	caller<R, C, P...> of(R (C::*)(P...));
	template <class R, class C, class... P>
	caller<R, const C, P...> of(R (C::*)(P...) const);
}

#define UFW_RET(obj, method, ...) \
	(decltype(ufw_abi::of(&std::remove_cvref_t<decltype(*(obj))>::method))::call((obj), \
		ufw_abi::slot(&std::remove_cvref_t<decltype(*(obj))>::method), __VA_ARGS__))
#else
#define UFW_RET(obj, method, ...) ((obj)->method(__VA_ARGS__))
#endif

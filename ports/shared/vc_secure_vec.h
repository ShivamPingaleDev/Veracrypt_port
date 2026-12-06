/*
 * Decrypted filesystem data (directory clusters, FAT/exFAT tables, file
 * chunks, listed names) lives in std::vector buffers. A plain vector frees
 * its memory without clearing it, so plaintext and file names stay in the
 * heap after close and after panic. These containers zero their storage
 * whenever it is freed, including on every growth reallocation.
 */
#ifndef VC_SECURE_VEC_H
#define VC_SECURE_VEC_H

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>
#include <vector>

static inline void vc_zero_bytes (void *p, size_t n)
{
	if (!p || n == 0)
		return;
#if defined (__GNUC__) || defined (__clang__)
	memset (p, 0, n);
	/* Keep the compiler from dropping the memset before free. */
	__asm__ __volatile__ ("" : : "r" (p) : "memory");
#else
	volatile unsigned char *v = (volatile unsigned char *) p;
	while (n--)
		*v++ = 0;
#endif
}

template <typename T>
struct VcWipingAllocator
{
	typedef T value_type;

	VcWipingAllocator () noexcept {}
	template <typename U>
	VcWipingAllocator (const VcWipingAllocator<U> &) noexcept {}

	T *allocate (size_t n)
	{
		if (n > (size_t) -1 / sizeof (T))
			throw std::bad_alloc ();
		return static_cast<T *> (::operator new (n * sizeof (T)));
	}

	void deallocate (T *p, size_t n) noexcept
	{
		vc_zero_bytes (p, n * sizeof (T));
		::operator delete (p);
	}

	template <typename U>
	bool operator== (const VcWipingAllocator<U> &) const noexcept { return true; }
	template <typename U>
	bool operator!= (const VcWipingAllocator<U> &) const noexcept { return false; }
};

template <typename T>
using vc_secure_vector = std::vector<T, VcWipingAllocator<T> >;

typedef vc_secure_vector<uint8_t> vc_bytes;

#endif

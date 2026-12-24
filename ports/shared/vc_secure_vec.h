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
#include <cstdio>
#include <cstring>
#include <new>
#include <unistd.h>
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

/* A decrypted copy that stopped part-way must not stay behind. Best effort:
 * flash storage may keep old blocks, so this is no promise of erasure. */
static inline void vc_discard_partial (const char *path)
{
	FILE *f = fopen (path, "r+b");
	if (f)
	{
		static const unsigned char zeros[65536] = { 0 };
		long long left = 0;
		if (fseeko (f, 0, SEEK_END) == 0)
			left = (long long) ftello (f);
		if (fseeko (f, 0, SEEK_SET) == 0)
			while (left > 0)
			{
				size_t n = left < (long long) sizeof (zeros) ? (size_t) left : sizeof (zeros);
				if (fwrite (zeros, 1, n, f) != n)
					break;
				left -= (long long) n;
			}
		if (fflush (f) == 0)
			(void) fsync (fileno (f));
		fclose (f);
	}
	unlink (path);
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

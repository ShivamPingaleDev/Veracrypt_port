/*
 Copyright (c) 2026 Shivam Mangesh Pingale. All rights reserved.

 Governed by the Apache License 2.0 the full text of which is
 contained in the file License.txt included in VeraCrypt binary and source
 code distribution packages.

 In-app exFAT for VeraCrypt file containers. Same on-disk layout as desktop
 mkfs.exfat so a computer can open the volume. Files may be larger than 4 GiB.
*/

#include "vc_exfat.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <unistd.h>
#include <vector>
#include "vc_secure_vec.h"
#include "vc_utf16.h"
#include "vc_dir_store.h"

namespace
{

uint16_t u16 (const uint8_t *p)
{
	return (uint16_t) (p[0] | ((uint16_t) p[1] << 8));
}

uint32_t u32 (const uint8_t *p)
{
	return p[0] | ((uint32_t) p[1] << 8) | ((uint32_t) p[2] << 16) | ((uint32_t) p[3] << 24);
}

uint64_t u64 (const uint8_t *p)
{
	return (uint64_t) u32 (p) | ((uint64_t) u32 (p + 4) << 32);
}

void put16 (uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t) v;
	p[1] = (uint8_t) (v >> 8);
}

void put32 (uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t) v;
	p[1] = (uint8_t) (v >> 8);
	p[2] = (uint8_t) (v >> 16);
	p[3] = (uint8_t) (v >> 24);
}

void put64 (uint8_t *p, uint64_t v)
{
	put32 (p, (uint32_t) v);
	put32 (p + 4, (uint32_t) (v >> 32));
}

uint16_t upcase16 (uint16_t c)
{
	if (c >= 'a' && c <= 'z')
		return (uint16_t) (c - 32);
	return c;
}

/* Largest directory read into memory. exFAT allows 256 MiB; a bigger one is
 * refused with VC_ERR_DAMAGED rather than read in part. */
const uint64_t kExDirMax = 8ull << 20;

struct Exfat
{
	uint32_t bps;
	uint32_t spc;
	uint32_t cluster_size;
	uint32_t fat_sec;
	uint32_t fat_len;
	uint32_t heap_sec;
	uint32_t cluster_count;
	uint32_t root_cluster;
	uint32_t bitmap_cluster;
	uint64_t bitmap_bytes;
	uint64_t fat_off;
	uint64_t heap_off;
};

uint64_t cluster_off (const Exfat *g, uint32_t cluster)
{
	return g->heap_off + (uint64_t) (cluster - 2) * g->cluster_size;
}

int read_all (VcVolume *v, uint64_t off, void *buf, size_t n)
{
	return vc_read (v, off, buf, n);
}

int write_all (VcVolume *v, uint64_t off, const void *buf, size_t n)
{
	return vc_write (v, off, buf, n);
}

int fat_set (VcVolume *v, const Exfat *g, uint32_t cluster, uint32_t value)
{
	uint8_t b[4];
	put32 (b, value);
	return write_all (v, g->fat_off + (uint64_t) cluster * 4, b, 4);
}

/* One FAT link. A read that fails is VC_ERR_IO, never the end of a chain
 * (#50: 0xFFFFFFFF on error read as end-of-chain). */
int fat_link (VcVolume *v, const Exfat *g, uint32_t cluster, uint32_t *next)
{
	uint8_t b[4];
	if (read_all (v, g->fat_off + (uint64_t) cluster * 4, b, 4) != VC_OK)
		return VC_ERR_IO;
	*next = u32 (b);
	return VC_OK;
}

int cluster_in_heap (const Exfat *g, uint32_t c)
{
	return c >= 2 && c < g->cluster_count + 2;
}

/* The clusters of a chain, checked (#50). count > 0: exactly that many
 * (with NoFatChain a run, which must fit in the heap). count == 0: up to
 * the end-of-chain mark, at most `cap` clusters (0 = no cap). A link that
 * leaves the heap, is free or bad, ends early, or loops is VC_ERR_DAMAGED.
 * `out` may be null to only check. */
/* Every cluster of [first, first + count) is marked used in the allocation
 * bitmap (#58). Reads the bitmap a span at a time, not a byte per cluster. */
int run_allocated (VcVolume *v, const Exfat *g, uint32_t first, uint64_t count)
{
	const uint64_t bit0 = (uint64_t) first - 2;
	const uint64_t bitEnd = bit0 + count;
	if (count == 0 || bitEnd > g->cluster_count)
		return VC_ERR_DAMAGED;
	const uint64_t byte0 = bit0 / 8;
	const uint64_t byteEnd = (bitEnd + 7) / 8;
	const uint64_t base = cluster_off (g, g->bitmap_cluster);
	uint8_t buf[4096];
	for (uint64_t at = byte0; at < byteEnd;)
	{
		const size_t n = (size_t) std::min<uint64_t> (sizeof (buf), byteEnd - at);
		if (read_all (v, base + at, buf, n) != VC_OK)
			return VC_ERR_IO;
		for (size_t i = 0; i < n; ++i)
		{
			const uint64_t b = (at + i) * 8;
			for (unsigned k = 0; k < 8; ++k)
			{
				const uint64_t bit = b + k;
				if (bit < bit0 || bit >= bitEnd)
					continue;
				if (!((buf[i] >> k) & 1))
					return VC_ERR_DAMAGED; /* the run claims a free cluster */
			}
		}
		at += n;
	}
	return VC_OK;
}

/* A FAT chain that names one cluster twice loops; with a fixed count it
 * would read the same clusters again instead of ending (#18). */
bool has_repeat (std::vector<uint32_t> list)
{
	std::sort (list.begin (), list.end ());
	return std::adjacent_find (list.begin (), list.end ()) != list.end ();
}

int chain_of (VcVolume *v, const Exfat *g, uint32_t first, uint64_t count, int no_fat, uint64_t cap,
	std::vector<uint32_t> *out)
{
	if (out)
		out->clear ();
	if (!cluster_in_heap (g, first))
		return VC_ERR_DAMAGED;
	if (no_fat)
	{
		/* A contiguous run must stay inside the heap and inside what the
		 * bitmap says is allocated, not run on into other files (#58). */
		if (count == 0 || count > (uint64_t) g->cluster_count + 2 - first)
			return VC_ERR_DAMAGED;
		int rc = run_allocated (v, g, first, count);
		if (rc != VC_OK)
			return rc;
		if (out)
			for (uint64_t i = 0; i < count; ++i)
				out->push_back (first + (uint32_t) i);
		return VC_OK;
	}
	if (count > g->cluster_count)
		return VC_ERR_DAMAGED;
	std::vector<uint32_t> local;
	std::vector<uint32_t> &list = out ? *out : local;
	uint32_t c = first;
	uint64_t n = 0;
	for (;;)
	{
		list.push_back (c);
		++n;
		if (count && n == count)
			break;
		uint32_t next = 0;
		int rc = fat_link (v, g, c, &next);
		if (rc != VC_OK)
			return rc;
		if (next == 0xFFFFFFFFu)
		{
			if (count)
				return VC_ERR_DAMAGED;
			break;
		}
		if (!cluster_in_heap (g, next) || n >= g->cluster_count || (cap && n >= cap))
			return VC_ERR_DAMAGED;
		c = next;
	}
	if (has_repeat (list))
	{
		list.clear ();
		return VC_ERR_DAMAGED;
	}
	return VC_OK;
}

uint64_t clusters_for (const Exfat *g, uint64_t bytes)
{
	return bytes ? (bytes + g->cluster_size - 1) / g->cluster_size : 1;
}

/* Read `bytes` of a chain, all of it or an error. */
int load_chain (VcVolume *v, const Exfat *g, uint32_t start, uint64_t bytes, int no_fat, vc_bytes &out,
	std::vector<uint32_t> *clusters = nullptr)
{
	out.clear ();
	if (clusters)
		clusters->clear ();
	if (start < 2 || bytes == 0)
		return VC_OK;
	if (bytes > kExDirMax)
		return VC_ERR_DAMAGED;
	std::vector<uint32_t> list;
	int rc = chain_of (v, g, start, clusters_for (g, bytes), no_fat, 0, &list);
	if (rc != VC_OK)
		return rc;
	out.resize ((size_t) bytes);
	uint64_t done = 0;
	for (uint32_t c : list)
	{
		size_t n = (size_t) std::min<uint64_t> (g->cluster_size, bytes - done);
		if (read_all (v, cluster_off (g, c), &out[(size_t) done], n) != VC_OK)
			return VC_ERR_IO;
		done += n;
	}
	if (clusters)
		*clusters = list;
	return VC_OK;
}

int bitmap_get (VcVolume *v, const Exfat *g, uint32_t cluster, int *used)
{
	if (cluster < 2 || cluster >= g->cluster_count + 2)
		return VC_ERR_FORMAT;
	uint32_t bit = cluster - 2;
	uint8_t b = 0;
	uint64_t off = cluster_off (g, g->bitmap_cluster) + bit / 8;
	if (read_all (v, off, &b, 1) != VC_OK)
		return VC_ERR_IO;
	*used = (b >> (bit % 8)) & 1;
	return VC_OK;
}

int bitmap_set (VcVolume *v, const Exfat *g, uint32_t cluster, int used)
{
	if (cluster < 2 || cluster >= g->cluster_count + 2)
		return VC_ERR_FORMAT;
	uint32_t bit = cluster - 2;
	uint8_t b = 0;
	uint64_t off = cluster_off (g, g->bitmap_cluster) + bit / 8;
	if (read_all (v, off, &b, 1) != VC_OK)
		return VC_ERR_IO;
	if (used)
		b = (uint8_t) (b | (1u << (bit % 8)));
	else
		b = (uint8_t) (b & ~(1u << (bit % 8)));
	return write_all (v, off, &b, 1);
}

int find_run (VcVolume *v, const Exfat *g, uint32_t need, uint32_t *first)
{
	uint32_t run = 0;
	uint32_t start = 0;
	for (uint32_t c = 2; c < g->cluster_count + 2; ++c)
	{
		int used = 1;
		int rc = bitmap_get (v, g, c, &used);
		if (rc != VC_OK)
			return rc;
		if (!used)
		{
			if (run == 0)
				start = c;
			run++;
			if (run >= need)
			{
				*first = start;
				return VC_OK;
			}
		}
		else
			run = 0;
	}
	return VC_ERR_MEMORY;
}

int mark_run (VcVolume *v, const Exfat *g, uint32_t first, uint32_t count, int used)
{
	for (uint32_t i = 0; i < count; ++i)
	{
		int rc = bitmap_set (v, g, first + i, used);
		if (rc != VC_OK)
			return rc;
		if (!used)
		{
			int fr = fat_set (v, g, first + i, 0);
			if (fr != VC_OK)
				return fr;
		}
	}
	if (used && count > 0)
	{
		for (uint32_t i = 0; i + 1 < count; ++i)
		{
			int rc = fat_set (v, g, first + i, first + i + 1);
			if (rc != VC_OK)
				return rc;
		}
		int rc = fat_set (v, g, first + count - 1, 0xFFFFFFFFu);
		if (rc != VC_OK)
			return rc;
	}
	return VC_OK;
}

/* Free the clusters a directory entry owns (issue #57). The chain is checked
 * first (#50): one that leaves the heap or loops frees nothing. With
 * NoFatChain the data is one contiguous run. Otherwise the FAT chain is
 * walked, so a fragmented file from a desktop volume frees its own clusters
 * and nobody else's. */
int free_clusters (VcVolume *v, const Exfat *g, uint32_t first, uint64_t bytes, int no_fat)
{
	const uint64_t count = clusters_for (g, bytes);
	int rc = chain_of (v, g, first, count, no_fat, 0, nullptr);
	if (rc != VC_OK)
		return rc;
	/* Keep going past a failed write: the name is already gone, so each
	 * cluster freed is one less lost. Report the first error. */
	uint32_t c = first;
	int err = VC_OK;
	for (uint64_t i = 0; i < count; ++i)
	{
		uint32_t next = 0;
		if (!no_fat && i + 1 < count)
		{
			rc = fat_link (v, g, c, &next);
			if (rc != VC_OK)
				return err != VC_OK ? err : rc;
		}
		if (bitmap_set (v, g, c, 0) != VC_OK && err == VC_OK)
			err = VC_ERR_IO;
		if (fat_set (v, g, c, 0) != VC_OK && err == VC_OK)
			err = VC_ERR_IO;
		c = no_fat ? c + 1 : next;
	}
	return err;
}

int load_root_dir (VcVolume *v, const Exfat *g, vc_bytes &dir, std::vector<uint32_t> *clusters = nullptr)
{
	/* The root is FAT-chained to an end-of-chain mark. Read all of it or
	 * fail (#50 #70): it used to stop at 8 MiB, 4096 clusters, or a FAT read
	 * error and report the prefix as the whole root. */
	dir.clear ();
	std::vector<uint32_t> list;
	int rc = chain_of (v, g, g->root_cluster, 0, 0, kExDirMax / g->cluster_size, &list);
	if (rc != VC_OK)
		return rc;
	dir.resize (list.size () * g->cluster_size);
	for (size_t i = 0; i < list.size (); ++i)
	{
		if (read_all (v, cluster_off (g, list[i]), &dir[i * g->cluster_size], g->cluster_size) != VC_OK)
			return VC_ERR_IO;
	}
	if (clusters)
		*clusters = list;
	return dir.empty () ? VC_ERR_FORMAT : VC_OK;
}

int parse_boot (VcVolume *v, Exfat *g)
{
	vc_bytes boot (512);
	if (read_all (v, 0, boot.data (), 512) != VC_OK)
		return VC_ERR_IO;
	if (memcmp (&boot[3], "EXFAT   ", 8) != 0)
		return 0;
	uint8_t bps_shift = boot[108];
	uint8_t spc_shift = boot[109];
	if (bps_shift != 9 || spc_shift > 12)
		return VC_ERR_FORMAT;
	g->bps = 512;
	g->spc = 1u << spc_shift;
	g->cluster_size = g->bps * g->spc;
	g->fat_sec = u32 (&boot[80]);
	g->fat_len = u32 (&boot[84]);
	g->heap_sec = u32 (&boot[88]);
	g->cluster_count = u32 (&boot[92]);
	g->root_cluster = u32 (&boot[96]);
	if (g->cluster_count < 1 || g->root_cluster < 2 || boot[104] != 0x00 || boot[105] != 0x01)
		return VC_ERR_FORMAT;
	g->fat_off = (uint64_t) g->fat_sec * g->bps;
	g->heap_off = (uint64_t) g->heap_sec * g->bps;
	g->bitmap_cluster = 0;
	g->bitmap_bytes = 0;

	/* Geometry against the decrypted volume, in 64-bit arithmetic (#18):
	 * FAT and heap inside the volume, the FAT long enough to name every
	 * cluster, the heap after the FAT(s), the root inside the heap. */
	{
		const uint64_t vsize = vc_size (v);
		const uint64_t fats = boot[110] == 2 ? 2 : 1;
		const uint64_t fatBytes = (uint64_t) g->fat_len * g->bps;
		const uint64_t heapBytes = (uint64_t) g->cluster_count * g->cluster_size;
		if (g->cluster_count > 0xFFFFFFF5u || g->fat_sec == 0 || g->fat_len == 0)
			return VC_ERR_FORMAT;
		if (fatBytes / 4 < (uint64_t) g->cluster_count + 2)
			return VC_ERR_FORMAT;
		if (g->fat_off > vsize || fats * fatBytes > vsize - g->fat_off)
			return VC_ERR_FORMAT;
		if (g->heap_off < g->fat_off + fats * fatBytes)
			return VC_ERR_FORMAT;
		if (g->heap_off > vsize || heapBytes > vsize - g->heap_off)
			return VC_ERR_FORMAT;
		if (!cluster_in_heap (g, g->root_cluster))
			return VC_ERR_FORMAT;
	}

	vc_bytes dir;
	int rc = load_root_dir (v, g, dir);
	if (rc != VC_OK)
		return rc;
	for (size_t i = 0; i + 32 <= dir.size (); i += 32)
	{
		if (dir[i] == 0)
			break;
		if (dir[i] == 0x81)
		{
			g->bitmap_cluster = u32 (&dir[i + 20]);
			g->bitmap_bytes = u64 (&dir[i + 24]);
			break;
		}
	}
	if (g->bitmap_cluster < 2)
		return VC_ERR_FORMAT;
	/* The bitmap must hold a bit for every cluster and lie in the heap. */
	{
		const uint64_t need = ((uint64_t) g->cluster_count + 7) / 8;
		if (!cluster_in_heap (g, g->bitmap_cluster) || g->bitmap_bytes < need)
			return VC_ERR_FORMAT;
		const uint64_t room = (uint64_t) (g->cluster_count + 2 - g->bitmap_cluster) * g->cluster_size;
		if (need > room)
			return VC_ERR_FORMAT;
	}
	return 1;
}

int load_geom (VcVolume *v, Exfat *g)
{
	int rc = parse_boot (v, g);
	if (rc == 1)
		return VC_OK;
	if (rc == 0)
		return VC_ERR_FORMAT;
	return rc;
}

size_t utf8_to_utf16 (const char *src, uint16_t *out, size_t max)
{
	if (!max)
		return 0;
	size_t n = vc_utf8_to_utf16_units (src, out, max - 1);
	out[n] = 0;
	return n;
}

size_t utf16_to_utf8 (const uint16_t *src, int count, char *out, size_t out_size)
{
	return vc_utf16_to_utf8_buf (src, count, 0, out, out_size);
}

uint16_t name_hash (const uint16_t *name, size_t len)
{
	uint16_t hash = 0;
	for (size_t i = 0; i < len; ++i)
	{
		uint16_t c = upcase16 (name[i]);
		hash = (uint16_t) ((((uint32_t) hash << 15) | ((uint32_t) hash >> 1)) + (c & 0xFF));
		hash = (uint16_t) ((((uint32_t) hash << 15) | ((uint32_t) hash >> 1)) + (c >> 8));
	}
	return hash;
}

int names_equal (const uint16_t *a, size_t na, const char *b)
{
	uint16_t wb[256];
	size_t nb = utf8_to_utf16 (b, wb, 256);
	if (na != nb)
		return 0;
	for (size_t i = 0; i < na; ++i)
	{
		if (upcase16 (a[i]) != upcase16 (wb[i]))
			return 0;
	}
	return 1;
}

uint32_t dos_stamp ()
{
	time_t now = time (nullptr);
	struct tm tmv;
	struct tm *pt = gmtime (&now);
	if (pt)
		tmv = *pt;
	else
		memset (&tmv, 0, sizeof (tmv));
	int year = tmv.tm_year + 1900;
	if (year < 1980)
		year = 1980;
	return ((uint32_t) (year - 1980) << 25)
		| ((uint32_t) (tmv.tm_mon + 1) << 21)
		| ((uint32_t) tmv.tm_mday << 16)
		| ((uint32_t) tmv.tm_hour << 11)
		| ((uint32_t) tmv.tm_min << 5)
		| ((uint32_t) (tmv.tm_sec / 2));
}

uint16_t set_checksum (const uint8_t *set, size_t bytes)
{
	uint16_t sum = 0;
	for (size_t i = 0; i < bytes; ++i)
	{
		if (i == 2 || i == 3)
			continue;
		sum = (uint16_t) ((((uint32_t) sum << 15) | ((uint32_t) sum >> 1)) + set[i]);
	}
	return sum;
}

int parse_dir (const uint8_t *dir, size_t bytes, VcDirEntry *entries, int max_entries, int skip)
{
	int count = 0;
	int seen = 0;
	if (skip < 0)
		skip = 0;
	for (size_t i = 0; i + 32 <= bytes && count < max_entries; )
	{
		uint8_t type = dir[i];
		if (type == 0)
			break;
		if ((type & 0x80) == 0)
		{
			i += 32;
			continue;
		}
		if (type != 0x85)
		{
			i += 32;
			continue;
		}
		uint8_t secondary = dir[i + 1];
		size_t set = 32u * (1u + secondary);
		if (i + set > bytes)
			break;
		if (secondary < 2 || dir[i + 32] != 0xC0)
		{
			i += 32;
			continue;
		}
		uint16_t name16[256];
		memset (name16, 0, sizeof (name16));
		size_t nlen = dir[i + 32 + 3];
		size_t got = 0;
		for (uint8_t s = 1; s < secondary && got < nlen; ++s)
		{
			const uint8_t *e = dir + i + 32u * (1u + s);
			if (e[0] != 0xC1)
				break;
			for (int k = 0; k < 15 && got < nlen; ++k)
				name16[got++] = u16 (e + 2 + k * 2);
		}
		if (seen++ < skip)
		{
			i += set;
			continue;
		}
		VcDirEntry *e = &entries[count];
		memset (e, 0, sizeof (*e));
		utf16_to_utf8 (name16, (int) got, e->name, sizeof (e->name));
		uint16_t attr = u16 (dir + i + 4);
		e->is_dir = (attr & 0x10) ? 1 : 0;
		e->size = u64 (dir + i + 32 + 24);
		e->first_cluster = u32 (dir + i + 32 + 20);
		uint32_t ts = u32 (dir + i + 12);
		e->dos_date = (uint16_t) (ts >> 16);
		e->dos_time = (uint16_t) (ts & 0xFFFF);
		count++;
		i += set;
	}
	return count;
}

struct Found
{
	VcDirEntry entry;
	size_t offset;
	size_t set_bytes;
	int no_fat;
};

/* Find the entry a listed name refers to (#73). An exact UTF-16 match wins;
 * without one, a single case-insensitive match is accepted. Two candidates
 * at the same rank make the name ambiguous: VC_ERR_UNSUPPORTED, so an action
 * never lands on the wrong entry. VC_ERR_FORMAT means no match. */
int find_in_dir (const uint8_t *dir, size_t bytes, const char *name, Found *out)
{
	uint16_t want[256];
	size_t nwant = utf8_to_utf16 (name, want, 256);
	size_t exactAt = 0, foldedAt = 0;
	int exactCount = 0, foldedCount = 0;
	for (size_t i = 0; i + 32 <= bytes; )
	{
		uint8_t type = dir[i];
		if (type == 0)
			break;
		if (type != 0x85)
		{
			i += 32;
			continue;
		}
		uint8_t secondary = dir[i + 1];
		size_t set = 32u * (1u + secondary);
		if (i + set > bytes)
			break;
		if (secondary < 2 || dir[i + 32] != 0xC0)
		{
			i += 32;
			continue;
		}
		uint16_t name16[256];
		memset (name16, 0, sizeof (name16));
		size_t nlen = dir[i + 32 + 3];
		size_t got = 0;
		for (uint8_t s = 1; s < secondary && got < nlen; ++s)
		{
			const uint8_t *e = dir + i + 32u * (1u + s);
			if (e[0] != 0xC1)
				break;
			for (int k = 0; k < 15 && got < nlen; ++k)
				name16[got++] = u16 (e + 2 + k * 2);
		}
		if (names_equal (name16, got, name))
		{
			if (got == nwant && memcmp (name16, want, got * 2) == 0)
			{
				if (exactCount++ == 0)
					exactAt = i;
			}
			else if (foldedCount++ == 0)
				foldedAt = i;
		}
		i += set;
	}
	size_t i;
	if (exactCount == 1)
		i = exactAt;
	else if (exactCount > 1 || foldedCount > 1)
		return VC_ERR_UNSUPPORTED;
	else if (foldedCount == 1)
		i = foldedAt;
	else
		return VC_ERR_FORMAT;
	{
		uint8_t secondary = dir[i + 1];
		size_t set = 32u * (1u + secondary);
		uint16_t name16[256];
		memset (name16, 0, sizeof (name16));
		size_t nlen = dir[i + 32 + 3];
		size_t got = 0;
		for (uint8_t s = 1; s < secondary && got < nlen; ++s)
		{
			const uint8_t *e = dir + i + 32u * (1u + s);
			if (e[0] != 0xC1)
				break;
			for (int k = 0; k < 15 && got < nlen; ++k)
				name16[got++] = u16 (e + 2 + k * 2);
		}
		{
			memset (out, 0, sizeof (*out));
			utf16_to_utf8 (name16, (int) got, out->entry.name, sizeof (out->entry.name));
			uint16_t attr = u16 (dir + i + 4);
			out->entry.is_dir = (attr & 0x10) ? 1 : 0;
			out->entry.size = u64 (dir + i + 32 + 24);
			out->entry.first_cluster = u32 (dir + i + 32 + 20);
			out->offset = i;
			out->set_bytes = set;
			out->no_fat = (dir[i + 32 + 1] & 0x02) ? 1 : 0;
			return VC_OK;
		}
	}
}

int is_root (const char *path)
{
	return !path || !path[0] || (path[0] == '/' && path[1] == 0);
}

const char *basename_of (const char *path)
{
	const char *s = path ? path : "";
	const char *slash = strrchr (s, '/');
	return slash ? slash + 1 : s;
}

int parent_of (const char *path, char *out, size_t out_sz)
{
	if (!out || out_sz < 2)
		return VC_ERR_ARGUMENT;
	const char *s = path ? path : "";
	const char *slash = strrchr (s, '/');
	if (!slash || slash == s)
	{
		out[0] = '/';
		out[1] = 0;
		return VC_OK;
	}
	size_t n = (size_t) (slash - s);
	if (n >= out_sz)
		return VC_ERR_ARGUMENT;
	memcpy (out, s, n);
	out[n] = 0;
	return VC_OK;
}

int name_bad (const char *name)
{
	if (!name || !name[0] || strcmp (name, ".") == 0 || strcmp (name, "..") == 0)
		return 1;
	if (strchr (name, '/') || strchr (name, '\\'))
		return 1;
	return 0;
}

/* A path is refused when one of its components is exactly "." or "..",
 * or holds a backslash (exFAT forbids it in names, and FAT splits on it).
 * A name that merely contains two dots, like "a..b", is an ordinary entry
 * (#82). Empty components ("a//b") are refused too. */
int path_bad (const char *path)
{
	if (!path)
		return 0;
	const char *p = path[0] == '/' ? path + 1 : path;
	if (!*p)
		return 0;
	for (;;)
	{
		const char *end = strchr (p, '/');
		size_t n = end ? (size_t) (end - p) : strlen (p);
		if (n == 0)
			return 1;
		if ((n == 1 && p[0] == '.') || (n == 2 && p[0] == '.' && p[1] == '.'))
			return 1;
		if (memchr (p, '\\', n))
			return 1;
		if (!end)
			return 0;
		p = end + 1;
	}
}

int find_path (VcVolume *v, const Exfat *g, const char *path, Found *out)
{
	if (is_root (path))
		return VC_ERR_ARGUMENT;
	if (path_bad (path))
		return VC_ERR_ARGUMENT;
	vc_bytes dir;
	int rc = load_root_dir (v, g, dir);
	if (rc != VC_OK)
		return rc;
	std::string rest = path[0] == '/' ? path + 1 : path;
	while (!rest.empty ())
	{
		size_t slash = rest.find ('/');
		std::string part = slash == std::string::npos ? rest : rest.substr (0, slash);
		if (part.empty ())
			return VC_ERR_ARGUMENT;
		Found hit;
		rc = find_in_dir (dir.data (), dir.size (), part.c_str (), &hit);
		if (rc != VC_OK)
			return rc;
		if (slash == std::string::npos)
		{
			*out = hit;
			return VC_OK;
		}
		if (!hit.entry.is_dir)
			return VC_ERR_UNSUPPORTED;
		if (hit.entry.first_cluster < 2)
		{
			dir.clear ();
			return VC_ERR_FORMAT;
		}
		rc = load_chain (v, g, hit.entry.first_cluster, hit.entry.size ? hit.entry.size : g->cluster_size,
			hit.no_fat, dir);
		if (rc != VC_OK)
			return rc;
		rest = rest.substr (slash + 1);
	}
	return VC_ERR_FORMAT;
}

void build_file_set (uint8_t *set, size_t set_bytes, const uint16_t *name, size_t nlen,
	int is_dir, uint32_t first, uint64_t size, int no_fat)
{
	memset (set, 0, set_bytes);
	uint8_t secondary = (uint8_t) (set_bytes / 32 - 1);
	set[0] = 0x85;
	set[1] = secondary;
	put16 (set + 4, is_dir ? 0x10 : 0x20);
	uint32_t ts = dos_stamp ();
	put32 (set + 8, ts);
	put32 (set + 12, ts);
	put32 (set + 16, ts);
	set[32] = 0xC0;
	set[33] = (uint8_t) (0x01 | (no_fat ? 0x02 : 0));
	set[35] = (uint8_t) nlen;
	put16 (set + 36, name_hash (name, nlen));
	put64 (set + 40, size);
	put32 (set + 52, first);
	put64 (set + 56, size);
	size_t got = 0;
	for (uint8_t s = 0; s < secondary - 1; ++s)
	{
		uint8_t *e = set + 64 + s * 32;
		e[0] = 0xC1;
		for (int k = 0; k < 15; ++k)
		{
			uint16_t c = got < nlen ? name[got++] : 0;
			put16 (e + 2 + k * 2, c);
		}
	}
	put16 (set + 2, set_checksum (set, set_bytes));
}

/* A directory as loaded: all of it, where each cluster sits, and a copy of
 * what the volume holds so only changed clusters are written. */
struct ExDir
{
	vc_bytes bytes;                 /* working copy */
	vc_bytes disk;                  /* what the volume holds now */
	std::vector<uint32_t> clusters;
	std::vector<uint64_t> units;
	Found into;                     /* the folder's own entry; zero for the root */
	std::string path;               /* the folder's path, to grow it */
	int root = 1;
};

int open_dir_at (VcVolume *v, const Exfat *g, const char *dir_path, ExDir &d)
{
	memset (&d.into, 0, sizeof (d.into));
	d.path = dir_path && dir_path[0] ? dir_path : "/";
	while (d.path.size () > 1 && d.path.back () == '/')
		d.path.pop_back ();
	int rc;
	if (is_root (d.path.c_str ()))
	{
		d.root = 1;
		rc = load_root_dir (v, g, d.bytes, &d.clusters);
	}
	else
	{
		d.root = 0;
		rc = find_path (v, g, d.path.c_str (), &d.into);
		if (rc != VC_OK)
			return rc;
		if (!d.into.entry.is_dir)
			return VC_ERR_UNSUPPORTED;
		if (d.into.entry.first_cluster < 2)
			return VC_ERR_DAMAGED;
		uint64_t bytes = d.into.entry.size ? d.into.entry.size : g->cluster_size;
		rc = load_chain (v, g, d.into.entry.first_cluster, bytes, d.into.no_fat, d.bytes, &d.clusters);
	}
	if (rc != VC_OK)
		return rc;
	if (d.bytes.empty ())
		return VC_ERR_IO;
	d.units.clear ();
	for (uint32_t c : d.clusters)
		d.units.push_back (cluster_off (g, c));
	d.disk = d.bytes;
	return VC_OK;
}

/* The folder that holds `path`'s last component. */
int open_parent (VcVolume *v, const Exfat *g, const char *path, ExDir &d)
{
	char parent[512];
	int rc = parent_of (path, parent, sizeof (parent));
	if (rc != VC_OK)
		return rc;
	return open_dir_at (v, g, parent, d);
}

int ex_flush (VcVolume *v)
{
	return vc_flush_volume (v);
}

/* Write d.bytes where it differs from d.disk, ordered as vc_dir_store.h
 * describes, then flush. On failure, put d.disk back. *clean = 1 when the
 * folder on the volume is known to match d.disk afterwards; only then may a
 * caller free clusters a new set would have named (#84). */
int ex_commit (VcVolume *v, const Exfat *g, ExDir &d, size_t key_at, int mode, int *clean)
{
	*clean = 0;
	int wrote = 0;
	int rc = vc_dir_store_units (v, d.units, g->cluster_size, d.disk.data (), d.disk.size (),
		d.bytes.data (), d.bytes.size (), key_at, mode, ex_flush, &wrote);
	if (rc == VC_OK)
		rc = ex_flush (v);
	if (rc == VC_OK)
	{
		d.disk = d.bytes;
		return VC_OK;
	}
	if (!wrote)
		*clean = 1;
	else
	{
		int back = vc_dir_store_units (v, d.units, g->cluster_size, d.bytes.data (), d.bytes.size (),
			d.disk.data (), d.disk.size (), key_at, mode == VC_DIR_ADD ? VC_DIR_REMOVE : VC_DIR_ADD,
			ex_flush, &wrote);
		if (back == VC_OK && ex_flush (v) == VC_OK)
			*clean = 1;
	}
	d.bytes = d.disk;
	return rc;
}

/* A slot for a set of set_bytes in [lo, hi) of a directory buffer, or -1.
 * Reuses a run of unused entries before the end-of-directory marker, or
 * appends at that marker. Never leaves a zero entry in front of a live set:
 * a zero type ends the directory for every reader, and the next insert
 * would treat the gap as the end and overwrite the set behind it. */
long find_set_slot (const vc_bytes &dir, size_t set_bytes, size_t lo, size_t hi)
{
	if (hi > dir.size ())
		hi = dir.size ();
	size_t end = dir.size ();
	for (size_t i = 0; i + 32 <= dir.size (); i += 32)
		if (dir[i] == 0)
		{
			end = i;
			break;
		}
	for (size_t i = lo; i + set_bytes <= hi; i += 32)
	{
		if (i > end)
			break;
		if (i == end)
			return (long) i;
		if (i + set_bytes > end)
			continue;
		int free = 1;
		for (size_t k = 0; k < set_bytes; k += 32)
			if (dir[i + k] & 0x80)
			{
				free = 0;
				break;
			}
		if (free)
			return (long) i;
	}
	return -1;
}

/* Give a full root one more zeroed cluster. Zeroed before it is linked, and
 * unlinked again if linking fails (#51). */
int grow_root (VcVolume *v, const Exfat *g, ExDir &d)
{
	if (d.clusters.empty () || d.bytes.size () + g->cluster_size > kExDirMax)
		return VC_ERR_MEMORY;
	uint32_t extra = 0;
	int rc = find_run (v, g, 1, &extra);
	if (rc != VC_OK)
		return rc;
	vc_bytes zero (g->cluster_size, 0);
	if (write_all (v, cluster_off (g, extra), zero.data (), zero.size ()) != VC_OK)
		return VC_ERR_IO;
	const uint32_t tail = d.clusters.back ();
	if (bitmap_set (v, g, extra, 1) != VC_OK || fat_set (v, g, extra, 0xFFFFFFFFu) != VC_OK
		|| fat_set (v, g, tail, extra) != VC_OK)
	{
		fat_set (v, g, tail, 0xFFFFFFFFu);
		fat_set (v, g, extra, 0);
		bitmap_set (v, g, extra, 0);
		return VC_ERR_IO;
	}
	d.clusters.push_back (extra);
	d.units.push_back (cluster_off (g, extra));
	d.bytes.insert (d.bytes.end (), zero.begin (), zero.end ());
	d.disk.insert (d.disk.end (), zero.begin (), zero.end ());
	return VC_OK;
}

/* Give a full subdirectory one more zeroed cluster and record the new size
 * in its entry in the parent folder. A contiguous folder stays contiguous
 * when the next cluster is free; otherwise its run becomes a FAT chain, as
 * the exFAT spec allows. The new cluster is zeroed before it is linked, and
 * the allocation is undone when the parent entry is not updated (#51). */
int grow_subdir (VcVolume *v, const Exfat *g, ExDir &d)
{
	Found *into = &d.into;
	if (d.root || into->entry.first_cluster < 2 || d.clusters.empty ())
		return VC_ERR_MEMORY;
	const uint64_t old_size = into->entry.size ? into->entry.size : g->cluster_size;
	const uint32_t count = (uint32_t) ((old_size + g->cluster_size - 1) / g->cluster_size);
	const uint64_t new_size = (uint64_t) (count + 1) * g->cluster_size;
	if (new_size > kExDirMax)
		return VC_ERR_MEMORY;
	const uint32_t first = into->entry.first_cluster;
	int no_fat = into->no_fat;
	uint32_t added = 0;
	int rc;
	if (no_fat)
	{
		uint32_t next = first + count;
		int used = 1;
		if (cluster_in_heap (g, next) && bitmap_get (v, g, next, &used) == VC_OK && !used)
			added = next;
	}
	const bool contiguous = added != 0;
	if (!added)
	{
		rc = find_run (v, g, 1, &added);
		if (rc != VC_OK)
			return rc;
	}
	vc_bytes zero (g->cluster_size, 0);
	if (write_all (v, cluster_off (g, added), zero.data (), zero.size ()) != VC_OK)
		return VC_ERR_IO;
	const uint32_t last = d.clusters.back ();
	auto undo = [&] () {
		if (!contiguous)
		{
			if (!no_fat)
				fat_set (v, g, last, 0xFFFFFFFFu);
			fat_set (v, g, added, 0);
		}
		bitmap_set (v, g, added, 0);
	};
	rc = bitmap_set (v, g, added, 1);
	if (rc == VC_OK && !contiguous)
	{
		/* Becomes a FAT chain: link the old run (ignored while NoFatChain is
		 * still set on disk), then the new cluster. */
		rc = fat_set (v, g, added, 0xFFFFFFFFu);
		for (size_t i = 0; rc == VC_OK && no_fat && i + 1 < d.clusters.size (); ++i)
			rc = fat_set (v, g, d.clusters[i], d.clusters[i + 1]);
		if (rc == VC_OK)
			rc = fat_set (v, g, last, added);
	}
	if (rc == VC_OK)
		rc = ex_flush (v);
	if (rc != VC_OK)
	{
		undo ();
		return VC_ERR_IO;
	}
	if (!contiguous)
		no_fat = 0;

	/* Update this folder's stream extension in its own parent. */
	ExDir p;
	rc = open_parent (v, g, d.path.c_str (), p);
	Found self;
	if (rc == VC_OK)
	{
		rc = find_in_dir (p.bytes.data (), p.bytes.size (), basename_of (d.path.c_str ()), &self);
		if (rc == VC_OK && self.entry.first_cluster != first)
			rc = VC_ERR_IO;
	}
	if (rc != VC_OK)
	{
		undo ();
		return rc;
	}
	uint8_t *e = &p.bytes[self.offset];
	uint8_t *stream = e + 32;
	stream[1] = (uint8_t) ((stream[1] & ~0x02) | (no_fat ? 0x02 : 0));
	put64 (stream + 8, new_size);
	put64 (stream + 24, new_size);
	put16 (e + 2, set_checksum (e, self.set_bytes));
	int clean = 0;
	rc = ex_commit (v, g, p, self.offset, VC_DIR_ADD, &clean);
	if (rc != VC_OK)
	{
		if (clean)
			undo ();
		return rc;
	}
	into->entry.size = new_size;
	into->no_fat = no_fat;
	d.clusters.push_back (added);
	d.units.push_back (cluster_off (g, added));
	d.bytes.resize ((size_t) new_size, 0);
	d.disk.resize ((size_t) new_size, 0);
	return VC_OK;
}

/* Put a set into d.bytes, growing the folder on disk as often as needed.
 * *slot = the set's offset (its primary entry). */
int place_set (VcVolume *v, const Exfat *g, ExDir &d, const uint8_t *set, size_t set_bytes, size_t *slot)
{
	for (int tries = 0; tries < 4; ++tries)
	{
		long at = find_set_slot (d.bytes, set_bytes, 0, d.bytes.size ());
		if (at >= 0)
		{
			memcpy (&d.bytes[(size_t) at], set, set_bytes);
			*slot = (size_t) at;
			return VC_OK;
		}
		int rc = d.root ? grow_root (v, g, d) : grow_subdir (v, g, d);
		if (rc != VC_OK)
			return rc;
	}
	return VC_ERR_MEMORY;
}

void mark_set_deleted (vc_bytes &dir, size_t offset, size_t set_bytes)
{
	for (size_t i = 0; i < set_bytes; i += 32)
		dir[offset + i] = (uint8_t) (dir[offset + i] & 0x7F);
}

int copy_file (VcVolume *v, const Exfat *g, const Found *f, void *buffer, size_t buffer_size, size_t *out_size, FILE *dest)
{
	if (f->entry.is_dir)
		return VC_ERR_UNSUPPORTED;
	uint64_t remaining = f->entry.size;
	if (remaining == 0)
		return VC_OK;
	if (f->entry.first_cluster < 2)
		return VC_ERR_FORMAT;
	{
		/* The whole run or chain is checked before a byte is copied: inside
		 * the heap, allocated, as long as the file, and no loop (#18 #58).
		 * Export used to follow the entry's size past the end of its run. */
		int crc = chain_of (v, g, f->entry.first_cluster, clusters_for (g, remaining), f->no_fat, 0, nullptr);
		if (crc != VC_OK)
			return crc;
	}
	uint32_t cluster = f->entry.first_cluster;
	size_t written = 0;
	vc_bytes chunk (g->cluster_size);
	int hops = 0;
	while (remaining && hops++ < (1 << 24))
	{
		if (vc_cancel_requested (v))
			return VC_ERR_CANCELLED;
		size_t n = remaining < g->cluster_size ? (size_t) remaining : g->cluster_size;
		if (read_all (v, cluster_off (g, cluster), chunk.data (), n) != VC_OK)
			return VC_ERR_IO;
		if (dest)
		{
			if (fwrite (chunk.data (), 1, n, dest) != n)
				return VC_ERR_IO;
		}
		else if (buffer)
		{
			size_t room = buffer_size > written ? buffer_size - written : 0;
			size_t copy = n < room ? n : room;
			if (copy)
				memcpy ((uint8_t *) buffer + written, chunk.data (), copy);
			written += copy;
			if (out_size)
				*out_size = written;
			if (written >= buffer_size)
				return VC_OK;
		}
		remaining -= n;
		if (f->entry.size)
			vc_progress_tick ((int) (((f->entry.size - remaining) * 100ull) / f->entry.size), "Reading file");
		if (remaining == 0)
			break;
		if (f->no_fat)
			cluster++;
		else
		{
			uint32_t next = 0;
			if (fat_link (v, g, cluster, &next) != VC_OK)
				return VC_ERR_IO;
			if (!cluster_in_heap (g, next))
				return VC_ERR_DAMAGED; /* chain ends before the file does (#50) */
			cluster = next;
		}
	}
	if (out_size && !dest)
		*out_size = written;
	return remaining ? VC_ERR_IO : VC_OK;
}

uint32_t boot_checksum (const uint8_t *sectors, size_t n)
{
	uint32_t checksum = 0;
	for (size_t i = 0; i < n; ++i)
	{
		if (i == 106 || i == 107 || i == 112)
			continue;
		checksum = ((checksum << 31) | (checksum >> 1)) + sectors[i];
	}
	return checksum;
}

int file_size64 (FILE *f, uint64_t *out)
{
	if (!f || !out)
		return -1;
	if (fseeko (f, 0, SEEK_END) != 0)
		return -1;
	off_t sz = ftello (f);
	if (sz < 0)
		return -1;
	*out = (uint64_t) sz;
	if (fseeko (f, 0, SEEK_SET) != 0)
		return -1;
	return 0;
}

} // namespace

int vc_exfat_probe (VcVolume *volume)
{
	if (!volume)
		return VC_ERR_ARGUMENT;
	uint8_t oem[8];
	if (vc_read (volume, 3, oem, 8) != VC_OK)
		return VC_ERR_IO;
	return memcmp (oem, "EXFAT   ", 8) == 0 ? 1 : 0;
}

int vc_exfat_format (VcVolume *volume, uint64_t data_bytes)
{
	if (!volume || data_bytes < 2ull * 1024ull * 1024ull)
		return VC_ERR_ARGUMENT;
	const uint32_t bps = 512;
	uint64_t total_sec = data_bytes / bps;
	if (total_sec < 4096)
		return VC_ERR_ARGUMENT;

	uint8_t spc_shift = 3; /* 4 KiB */
	if (data_bytes >= 32ull * 1024ull * 1024ull * 1024ull)
		spc_shift = 8; /* 128 KiB */
	else if (data_bytes >= 256ull * 1024ull * 1024ull)
		spc_shift = 5; /* 16 KiB */
	uint32_t spc = 1u << spc_shift;
	uint32_t cluster_size = bps * spc;
	uint32_t fat_offset = 24;
	uint32_t fat_len = 1;
	uint32_t heap_sec = 0;
	uint32_t cluster_count = 0;
	for (int i = 0; i < 8; ++i)
	{
		heap_sec = (fat_offset + fat_len + spc - 1) / spc * spc;
		if (heap_sec >= total_sec)
			return VC_ERR_ARGUMENT;
		cluster_count = (uint32_t) ((total_sec - heap_sec) / spc);
		if (cluster_count < 16)
			return VC_ERR_ARGUMENT;
		uint32_t need = (uint32_t) (((uint64_t) (cluster_count + 2) * 4 + bps - 1) / bps);
		if (need <= fat_len)
			break;
		fat_len = need;
	}

	uint64_t bitmap_bytes = ((uint64_t) cluster_count + 7) / 8;
	uint32_t bitmap_clusters = (uint32_t) ((bitmap_bytes + cluster_size - 1) / cluster_size);
	if (bitmap_clusters == 0)
		bitmap_clusters = 1;
	const uint32_t upcase_bytes = 128 * 1024;
	uint32_t upcase_clusters = (upcase_bytes + cluster_size - 1) / cluster_size;
	uint32_t root_clusters = 1;
	uint32_t used = bitmap_clusters + upcase_clusters + root_clusters;
	if (used + 2 >= cluster_count)
		return VC_ERR_ARGUMENT;
	uint32_t bitmap_cluster = 2;
	uint32_t upcase_cluster = bitmap_cluster + bitmap_clusters;
	uint32_t root_cluster = upcase_cluster + upcase_clusters;

	vc_bytes boot (12 * 512, 0);
	boot[0] = 0xEB;
	boot[1] = 0x76;
	boot[2] = 0x90;
	memcpy (&boot[3], "EXFAT   ", 8);
	put64 (&boot[64], 0);
	put64 (&boot[72], total_sec);
	put32 (&boot[80], fat_offset);
	put32 (&boot[84], fat_len);
	put32 (&boot[88], heap_sec);
	put32 (&boot[92], cluster_count);
	put32 (&boot[96], root_cluster);
	uint32_t serial = (uint32_t) (data_bytes ^ 0x56435054u);
	put32 (&boot[100], serial);
	boot[104] = 0x00;
	boot[105] = 0x01;
	boot[108] = 9;
	boot[109] = spc_shift;
	boot[110] = 1;
	boot[111] = 0x80;
	boot[112] = 0xFF;
	boot[510] = 0x55;
	boot[511] = 0xAA;
	for (int s = 1; s <= 8; ++s)
	{
		boot[s * 512 + 510] = 0x55;
		boot[s * 512 + 511] = 0xAA;
	}
	uint32_t sum = boot_checksum (boot.data (), 11 * 512);
	for (int i = 0; i < 128; ++i)
		put32 (&boot[11 * 512 + i * 4], sum);

	if (write_all (volume, 0, boot.data (), boot.size ()) != VC_OK)
		return VC_ERR_IO;
	if (write_all (volume, 12 * 512, boot.data (), boot.size ()) != VC_OK)
		return VC_ERR_IO;

	vc_bytes fat ((size_t) fat_len * bps, 0);
	put32 (&fat[0], 0xFFFFFFF8u);
	put32 (&fat[4], 0xFFFFFFFFu);
	auto chain = [&] (uint32_t first, uint32_t count)
	{
		for (uint32_t i = 0; i < count; ++i)
		{
			uint32_t val = (i + 1 == count) ? 0xFFFFFFFFu : first + i + 1;
			put32 (&fat[(first + i) * 4], val);
		}
	};
	chain (bitmap_cluster, bitmap_clusters);
	chain (upcase_cluster, upcase_clusters);
	chain (root_cluster, root_clusters);
	if (write_all (volume, (uint64_t) fat_offset * bps, fat.data (), fat.size ()) != VC_OK)
		return VC_ERR_IO;

	uint64_t heap_off = (uint64_t) heap_sec * bps;
	vc_bytes bitmap ((size_t) bitmap_clusters * cluster_size, 0);
	for (uint32_t c = 0; c < used; ++c)
		bitmap[c / 8] = (uint8_t) (bitmap[c / 8] | (1u << (c % 8)));
	if (write_all (volume, heap_off + (uint64_t) (bitmap_cluster - 2) * cluster_size, bitmap.data (), bitmap.size ()) != VC_OK)
		return VC_ERR_IO;

	vc_bytes up ((size_t) upcase_clusters * cluster_size, 0);
	for (uint32_t i = 0; i < 65536; ++i)
		put16 (&up[i * 2], upcase16 ((uint16_t) i));
	uint32_t up_sum = 0;
	for (uint32_t i = 0; i < upcase_bytes; ++i)
		up_sum = ((up_sum << 31) | (up_sum >> 1)) + up[i];
	if (write_all (volume, heap_off + (uint64_t) (upcase_cluster - 2) * cluster_size, up.data (), up.size ()) != VC_OK)
		return VC_ERR_IO;

	vc_bytes root (cluster_size, 0);
	root[0] = 0x81;
	put32 (&root[20], bitmap_cluster);
	put64 (&root[24], bitmap_bytes);
	root[32] = 0x82;
	put32 (&root[32 + 4], up_sum);
	put32 (&root[32 + 20], upcase_cluster);
	put64 (&root[32 + 24], upcase_bytes);
	root[64] = 0x83;
	root[65] = 7;
	const uint16_t label[] = { 'V', 'C', ' ', 'P', 'o', 'r', 't' };
	for (int i = 0; i < 7; ++i)
		put16 (&root[66 + i * 2], label[i]);
	if (write_all (volume, heap_off + (uint64_t) (root_cluster - 2) * cluster_size, root.data (), root.size ()) != VC_OK)
		return VC_ERR_IO;
	return VC_OK;
}

int vc_exfat_list_dir_from (VcVolume *volume, const char *path, VcDirEntry *entries, int max_entries, int skip)
{
	if (!volume || !entries || max_entries <= 0 || skip < 0)
		return VC_ERR_ARGUMENT;
	if (path_bad (path))
		return VC_ERR_ARGUMENT;
	Exfat g;
	int rc = load_geom (volume, &g);
	if (rc != VC_OK)
		return rc;
	vc_bytes dir;
	if (is_root (path))
		rc = load_root_dir (volume, &g, dir);
	else
	{
		Found hit;
		rc = find_path (volume, &g, path, &hit);
		if (rc != VC_OK)
			return rc;
		if (!hit.entry.is_dir)
			return VC_ERR_UNSUPPORTED;
		if (hit.entry.first_cluster < 2)
			return 0;
		rc = load_chain (volume, &g, hit.entry.first_cluster,
			hit.entry.size ? hit.entry.size : g.cluster_size, hit.no_fat, dir);
	}
	if (rc != VC_OK)
		return rc;
	return parse_dir (dir.data (), dir.size (), entries, max_entries, skip);
}

int vc_exfat_export (VcVolume *volume, const char *path, const char *dest_path, uint64_t max_bytes)
{
	if (!volume || !path || !dest_path)
		return VC_ERR_ARGUMENT;
	Exfat g;
	int rc = load_geom (volume, &g);
	if (rc != VC_OK)
		return rc;
	Found hit;
	rc = find_path (volume, &g, path, &hit);
	if (rc != VC_OK)
		return rc;
	if (hit.entry.is_dir)
		return VC_ERR_UNSUPPORTED;
	if (max_bytes && hit.entry.size > max_bytes)
		return VC_ERR_TOO_LARGE;
	FILE *out = fopen (dest_path, "wb");
	if (!out)
		return VC_ERR_IO;
	rc = copy_file (volume, &g, &hit, nullptr, 0, nullptr, out);
	if (fclose (out) != 0 && rc == VC_OK)
		rc = VC_ERR_IO;
	if (rc != VC_OK)
		vc_discard_partial (dest_path);
	return rc;
}

int vc_exfat_read_file (VcVolume *volume, const char *path, void *buffer, size_t buffer_size, size_t *out_size)
{
	if (out_size)
		*out_size = 0;
	if (!volume || !path || !buffer)
		return VC_ERR_ARGUMENT;
	Exfat g;
	int rc = load_geom (volume, &g);
	if (rc != VC_OK)
		return rc;
	Found hit;
	rc = find_path (volume, &g, path, &hit);
	if (rc != VC_OK)
		return rc;
	return copy_file (volume, &g, &hit, buffer, buffer_size, out_size, nullptr);
}

/* Order (#22 #51 #84): allocate, write the data, flush, then add the set and
 * flush. Any failure before the set frees the run; a failed set write frees
 * it only once the folder is known to be as before. */
int vc_exfat_import (VcVolume *volume, const char *dest_dir, const char *src_path, const char *dest_name)
{
	if (!src_path || !src_path[0])
		return VC_ERR_ARGUMENT;
	const char *name = dest_name && dest_name[0] ? dest_name : basename_of (src_path);
	name = basename_of (name);
	if (name_bad (name))
		return VC_ERR_ARGUMENT;
	uint16_t name16[256];
	size_t nlen = utf8_to_utf16 (name, name16, 256);
	if (nlen == 0)
		return VC_ERR_ARGUMENT;
	Exfat g;
	int rc = load_geom (volume, &g);
	if (rc != VC_OK)
		return rc;

	ExDir d;
	rc = open_dir_at (volume, &g, dest_dir, d);
	if (rc != VC_OK)
		return rc;
	Found exists;
	if (find_in_dir (d.bytes.data (), d.bytes.size (), name, &exists) != VC_ERR_FORMAT)
		return VC_ERR_FORMAT;

	FILE *in = fopen (src_path, "rb");
	if (!in)
		return VC_ERR_IO;
	uint64_t size = 0;
	if (file_size64 (in, &size) != 0)
	{
		fclose (in);
		return VC_ERR_IO;
	}

	uint32_t need = size == 0 ? 0 : (uint32_t) ((size + g.cluster_size - 1) / g.cluster_size);
	uint32_t first = 0;
	auto release = [&] () {
		if (need)
			mark_run (volume, &g, first, need, 0);
		ex_flush (volume);
	};
	if (need)
	{
		rc = find_run (volume, &g, need, &first);
		if (rc != VC_OK)
		{
			fclose (in);
			return rc;
		}
		rc = mark_run (volume, &g, first, need, 1);
		if (rc != VC_OK)
		{
			/* Part of the run may be marked (#51). */
			fclose (in);
			release ();
			return rc;
		}
		vc_bytes chunk (g.cluster_size);
		uint64_t left = size;
		uint32_t cluster = first;
		vc_progress_set (0, "Copying into volume");
		while (left)
		{
			int stop = VC_OK;
			size_t n = left < g.cluster_size ? (size_t) left : g.cluster_size;
			/* Closing. No set names the run yet, so releasing it leaves
			 * the filesystem as before the copy. */
			if (vc_cancel_requested (volume))
				stop = VC_ERR_CANCELLED;
			else
			{
				memset (chunk.data (), 0, chunk.size ());
				if (fread (chunk.data (), 1, n, in) != n
					|| write_all (volume, cluster_off (&g, cluster), chunk.data (), g.cluster_size) != VC_OK)
					stop = VC_ERR_IO;
			}
			if (stop != VC_OK)
			{
				fclose (in);
				release ();
				return stop;
			}
			left -= n;
			if (size)
				vc_progress_tick ((int) (((size - left) * 100ull) / size), "Copying into volume");
			cluster++;
		}
	}
	fclose (in);
	/* Data and allocation on the medium before any set names them. */
	if (ex_flush (volume) != VC_OK)
	{
		release ();
		return VC_ERR_IO;
	}

	uint8_t name_entries = (uint8_t) ((nlen + 14) / 15);
	size_t set_bytes = 32u * (2u + name_entries);
	vc_bytes set (set_bytes);
	build_file_set (set.data (), set_bytes, name16, nlen, 0, first, size, 1);
	size_t slot = 0;
	rc = place_set (volume, &g, d, set.data (), set_bytes, &slot);
	if (rc != VC_OK)
	{
		release ();
		return rc;
	}
	int clean = 0;
	rc = ex_commit (volume, &g, d, slot, VC_DIR_ADD, &clean);
	if (rc != VC_OK && clean)
		release ();
	/* Not clean: the set may be on disk over its complete data. Keep the run
	 * (#84) rather than risk a name over freed clusters. */
	return rc;
}

/* Drop the set for path's last component, then free its clusters (#22). The
 * chain is checked first; the set goes and is flushed before anything is
 * freed, so a failure afterwards leaks clusters instead of leaving a name
 * over freed space. */
static int remove_named (VcVolume *volume, const Exfat *g, const char *path, int want_dir)
{
	ExDir d;
	int rc = open_parent (volume, g, path, d);
	if (rc != VC_OK)
		return rc;
	Found inDir;
	rc = find_in_dir (d.bytes.data (), d.bytes.size (), basename_of (path), &inDir);
	if (rc != VC_OK)
		return rc;
	if ((inDir.entry.is_dir != 0) != (want_dir != 0))
		return VC_ERR_UNSUPPORTED;
	uint64_t bytes = inDir.entry.size;
	if (want_dir && !bytes)
		bytes = g->cluster_size;
	const bool owns = bytes && inDir.entry.first_cluster >= 2;
	if (owns)
	{
		rc = chain_of (volume, g, inDir.entry.first_cluster, clusters_for (g, bytes), inDir.no_fat, 0, nullptr);
		if (rc != VC_OK)
			return rc;
	}
	mark_set_deleted (d.bytes, inDir.offset, inDir.set_bytes);
	int clean = 0;
	rc = ex_commit (volume, g, d, inDir.offset, VC_DIR_REMOVE, &clean);
	if (rc != VC_OK || !owns)
		return rc;
	rc = free_clusters (volume, g, inDir.entry.first_cluster, bytes, inDir.no_fat);
	int fr = ex_flush (volume);
	return rc != VC_OK ? rc : fr;
}

int vc_exfat_delete (VcVolume *volume, const char *path)
{
	Exfat g;
	int rc = load_geom (volume, &g);
	if (rc != VC_OK)
		return rc;
	Found hit;
	rc = find_path (volume, &g, path, &hit);
	if (rc != VC_OK)
		return rc;
	if (hit.entry.is_dir)
		return VC_ERR_UNSUPPORTED;
	return remove_named (volume, &g, path, 0);
}

/* Order (#51 #84): zero the folder's cluster, mark it used, flush, then add
 * the set. */
int vc_exfat_mkdir (VcVolume *volume, const char *parent_dir, const char *name)
{
	if (!parent_dir || name_bad (name))
		return VC_ERR_ARGUMENT;
	uint16_t name16[256];
	size_t nlen = utf8_to_utf16 (name, name16, 256);
	if (nlen == 0)
		return VC_ERR_ARGUMENT;
	Exfat g;
	int rc = load_geom (volume, &g);
	if (rc != VC_OK)
		return rc;
	ExDir d;
	rc = open_dir_at (volume, &g, parent_dir, d);
	if (rc != VC_OK)
		return rc;
	Found exists;
	if (find_in_dir (d.bytes.data (), d.bytes.size (), name, &exists) != VC_ERR_FORMAT)
		return VC_ERR_FORMAT;
	uint32_t first = 0;
	rc = find_run (volume, &g, 1, &first);
	if (rc != VC_OK)
		return rc;
	vc_bytes empty (g.cluster_size, 0);
	if (write_all (volume, cluster_off (&g, first), empty.data (), empty.size ()) != VC_OK)
		return VC_ERR_IO; /* nothing allocated yet */
	auto release = [&] () {
		mark_run (volume, &g, first, 1, 0);
		ex_flush (volume);
	};
	if (mark_run (volume, &g, first, 1, 1) != VC_OK || ex_flush (volume) != VC_OK)
	{
		release ();
		return VC_ERR_IO;
	}
	uint8_t name_entries = (uint8_t) ((nlen + 14) / 15);
	size_t set_bytes = 32u * (2u + name_entries);
	vc_bytes set (set_bytes);
	build_file_set (set.data (), set_bytes, name16, nlen, 1, first, g.cluster_size, 1);
	size_t slot = 0;
	rc = place_set (volume, &g, d, set.data (), set_bytes, &slot);
	if (rc != VC_OK)
	{
		release ();
		return rc;
	}
	int clean = 0;
	rc = ex_commit (volume, &g, d, slot, VC_DIR_ADD, &clean);
	if (rc != VC_OK && clean)
		release ();
	return rc;
}

int vc_exfat_rmdir (VcVolume *volume, const char *path)
{
	Exfat g;
	int rc = load_geom (volume, &g);
	if (rc != VC_OK)
		return rc;
	Found hit;
	rc = find_path (volume, &g, path, &hit);
	if (rc != VC_OK)
		return rc;
	if (!hit.entry.is_dir)
		return VC_ERR_UNSUPPORTED;
	if (hit.entry.first_cluster >= 2)
	{
		/* The whole folder must be read to call it empty (#50). */
		vc_bytes child;
		uint64_t bytes = hit.entry.size ? hit.entry.size : g.cluster_size;
		rc = load_chain (volume, &g, hit.entry.first_cluster, bytes, hit.no_fat, child);
		if (rc != VC_OK)
			return rc;
		for (size_t i = 0; i + 32 <= child.size (); i += 32)
		{
			if (child[i] == 0)
				break;
			if (child[i] == 0x85)
				return VC_ERR_UNSUPPORTED;
		}
	}
	/* `hit.offset` is relative to the folder that holds the entry, which is
	 * not always the root (issue #14): remove_named looks it up there. */
	return remove_named (volume, &g, path, 1);
}

/* A rename never removes the only name before the new one is on disk (#22).
 * When the new set fits in the cluster that holds the old one, both changes
 * are one write. Otherwise the new set is written and flushed first, then
 * the old one is retired. The new set keeps the old one's attributes,
 * times, flags, sizes and cluster. */
int vc_exfat_rename (VcVolume *volume, const char *path, const char *new_name)
{
	if (name_bad (new_name))
		return VC_ERR_ARGUMENT;
	Exfat g;
	int rc = load_geom (volume, &g);
	if (rc != VC_OK)
		return rc;
	Found hit;
	rc = find_path (volume, &g, path, &hit);
	if (rc != VC_OK)
		return rc;
	/* Rename inside the folder that holds the entry, not the root (issue #14). */
	ExDir d;
	rc = open_parent (volume, &g, path, d);
	if (rc != VC_OK)
		return rc;
	Found old;
	rc = find_in_dir (d.bytes.data (), d.bytes.size (), basename_of (path), &old);
	if (rc != VC_OK)
		return rc;
	Found clash;
	if (find_in_dir (d.bytes.data (), d.bytes.size (), new_name, &clash) != VC_ERR_FORMAT)
		return VC_ERR_FORMAT;
	uint16_t name16[256];
	size_t nlen = utf8_to_utf16 (new_name, name16, 256);
	if (nlen == 0)
		return VC_ERR_ARGUMENT;
	uint8_t name_entries = (uint8_t) ((nlen + 14) / 15);
	size_t set_bytes = 32u * (2u + name_entries);
	vc_bytes set (set_bytes);
	build_file_set (set.data (), set_bytes, name16, nlen, old.entry.is_dir,
		old.entry.first_cluster, old.entry.size, old.no_fat);
	{
		const uint8_t *op = &d.bytes[old.offset];
		memcpy (&set[4], op + 4, 28);              /* attributes and times */
		set[32 + 1] = op[32 + 1];                  /* stream flags */
		memcpy (&set[32 + 8], op + 32 + 8, 24);    /* valid length, cluster, size */
		put16 (&set[2], set_checksum (set.data (), set_bytes));
	}

	/* One cluster: retire the old set and place the new one in its cluster. */
	const size_t cs = g.cluster_size;
	const size_t lo = (old.offset / cs) * cs;
	const size_t hi = lo + cs;
	if (old.offset + old.set_bytes <= hi)
	{
		vc_bytes one = d.bytes;
		mark_set_deleted (one, old.offset, old.set_bytes);
		long at = find_set_slot (one, set_bytes, lo, hi);
		if (at >= 0)
		{
			memcpy (&one[(size_t) at], set.data (), set_bytes);
			d.bytes = one;
			int clean = 0;
			return ex_commit (volume, &g, d, (size_t) at, VC_DIR_ADD, &clean);
		}
	}

	/* Two steps: the new set first, then the old one goes. */
	size_t slot = 0;
	rc = place_set (volume, &g, d, set.data (), set_bytes, &slot);
	if (rc != VC_OK)
		return rc;
	int clean = 0;
	rc = ex_commit (volume, &g, d, slot, VC_DIR_ADD, &clean);
	if (rc != VC_OK)
		return rc;
	mark_set_deleted (d.bytes, old.offset, old.set_bytes);
	rc = ex_commit (volume, &g, d, old.offset, VC_DIR_REMOVE, &clean);
	if (rc != VC_OK)
	{
		/* Both sets are on disk and share one cluster run. Take the new one
		 * back so the volume is as before. */
		mark_set_deleted (d.bytes, slot, set_bytes);
		int c2 = 0;
		ex_commit (volume, &g, d, slot, VC_DIR_REMOVE, &c2);
	}
	return rc;
}

int vc_exfat_space (VcVolume *volume, uint64_t *total_bytes, uint64_t *free_bytes)
{
	Exfat g;
	int rc = load_geom (volume, &g);
	if (rc != VC_OK)
		return rc;
	uint64_t free_n = 0;
	vc_bytes buf (64 * 1024);
	const uint64_t base = cluster_off (&g, g.bitmap_cluster);
	for (uint64_t bit = 0; bit < g.cluster_count; bit += (uint64_t) buf.size () * 8)
	{
		if (vc_cancel_requested (volume))
			return VC_ERR_CANCELLED;
		const uint64_t bits = std::min <uint64_t> ((uint64_t) buf.size () * 8, g.cluster_count - bit);
		if (read_all (volume, base + bit / 8, buf.data (), (size_t) ((bits + 7) / 8)) != VC_OK)
			return VC_ERR_IO;
		for (uint64_t i = 0; i < bits; ++i)
			if (!((buf[(size_t) (i / 8)] >> (i % 8)) & 1))
				++free_n;
	}
	*total_bytes = (uint64_t) g.cluster_count * g.cluster_size;
	*free_bytes = free_n * g.cluster_size;
	return VC_OK;
}

int vc_exfat_wipe_free (VcVolume *volume)
{
	Exfat g;
	int rc = load_geom (volume, &g);
	if (rc != VC_OK)
		return rc;
	vc_bytes z (g.cluster_size, 0);
	uint32_t free_n = 0;
	for (uint32_t c = 2; c < g.cluster_count + 2; ++c)
	{
		if ((c & 1023) == 0 && vc_cancel_requested (volume))
			return VC_ERR_CANCELLED;
		int used = 1;
		rc = bitmap_get (volume, &g, c, &used);
		if (rc != VC_OK)
			return rc;
		if (!used)
			++free_n;
	}
	vc_progress_set (0, "Wiping free space");
	if (free_n == 0)
	{
		vc_progress_set (100, "Wiping free space");
		return VC_OK;
	}
	uint32_t done = 0;
	for (uint32_t c = 2; c < g.cluster_count + 2; ++c)
	{
		if (vc_cancel_requested (volume))
			return VC_ERR_CANCELLED;
		int used = 1;
		rc = bitmap_get (volume, &g, c, &used);
		if (rc != VC_OK)
			return rc;
		if (used)
			continue;
		if (write_all (volume, cluster_off (&g, c), z.data (), z.size ()) != VC_OK)
			return VC_ERR_IO;
		++done;
		vc_progress_tick ((int) ((done * 100ull) / free_n), "Wiping free space");
	}
	vc_progress_set (100, "Wiping free space");
	return VC_OK;
}

/*
 Copyright (c) 2026 Shivam Mangesh Pingale. All rights reserved.

 Governed by the Apache License 2.0 the full text of which is
 contained in the file License.txt included in VeraCrypt binary and source
 code distribution packages.

 Ordered directory writes for FAT and exFAT (issues #22 #84).

 A directory buffer is a run of units (clusters, or sectors of a fixed FAT
 root) that sit at known places on the volume. Only units whose bytes
 changed are written. One entry decides whether a name is visible: the FAT
 short entry (after its long-name slots) and the exFAT primary 0x85 entry
 (before its secondaries). Adding a name writes every other changed unit
 first, flushes, and writes the unit holding that entry last. Removing a
 name writes that unit first, flushes, then the rest. A write that stops
 part way therefore leaves the old name or the new one, never a name whose
 long-name or stream part is missing.
*/
#ifndef VC_DIR_STORE_H
#define VC_DIR_STORE_H

#include "vc_mobile.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

enum
{
	VC_DIR_ADD = 1,    /* the key entry becomes live: write its unit last */
	VC_DIR_REMOVE = 0  /* the key entry goes away: write its unit first */
};

static inline bool vc_dir_unit_changed (const uint8_t *before, size_t before_bytes,
	const uint8_t *after, size_t from, size_t n)
{
	if (from + n > before_bytes)
		return true;
	return memcmp (before + from, after + from, n) != 0;
}

/* units[i] is the volume byte offset of buffer bytes [i*unit, (i+1)*unit).
 * `before` is what is on disk now, `after` what should be. after_bytes must
 * be covered by units. key_at is the byte offset of the deciding entry, or
 * (size_t)-1 for none. *wrote is set once any unit write was attempted, so a
 * caller knows whether the directory on disk may differ from `before`. */
static inline int vc_dir_store_units (VcVolume *v, const std::vector<uint64_t> &units, size_t unit,
	const uint8_t *before, size_t before_bytes, const uint8_t *after, size_t after_bytes,
	size_t key_at, int mode, int (*flush) (VcVolume *), int *wrote)
{
	if (wrote)
		*wrote = 0;
	if (unit == 0 || after_bytes > units.size () * unit)
		return VC_ERR_FORMAT;
	const size_t count = (after_bytes + unit - 1) / unit;
	const size_t key = key_at == (size_t) -1 ? (size_t) -1 : key_at / unit;
	std::vector<size_t> rest;
	bool keyChanged = false;
	for (size_t i = 0; i < count; ++i)
	{
		size_t from = i * unit;
		size_t n = after_bytes - from < unit ? after_bytes - from : unit;
		if (!vc_dir_unit_changed (before, before_bytes, after, from, n))
			continue;
		if (i == key)
			keyChanged = true;
		else
			rest.push_back (i);
	}
	auto put = [&] (size_t i) -> int
	{
		size_t from = i * unit;
		size_t n = after_bytes - from < unit ? after_bytes - from : unit;
		if (wrote)
			*wrote = 1;
		return vc_write (v, units[i], after + from, n) == VC_OK ? VC_OK : VC_ERR_IO;
	};
	if (mode == VC_DIR_REMOVE && keyChanged)
	{
		int rc = put (key);
		if (rc != VC_OK)
			return rc;
		if (!rest.empty () && flush && flush (v) != VC_OK)
			return VC_ERR_IO;
	}
	for (size_t i : rest)
	{
		int rc = put (i);
		if (rc != VC_OK)
			return rc;
	}
	if (mode == VC_DIR_ADD && keyChanged)
	{
		if (!rest.empty () && flush && flush (v) != VC_OK)
			return VC_ERR_IO;
		int rc = put (key);
		if (rc != VC_OK)
			return rc;
	}
	return VC_OK;
}

#endif

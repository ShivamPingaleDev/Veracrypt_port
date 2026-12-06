/*
 Copyright (c) 2026 Shivam Mangesh Pingale. All rights reserved.

 Governed by the Apache License 2.0 the full text of which is
 contained in the file License.txt included in VeraCrypt binary and source
 code distribution packages.
*/
/* UTF-8 <-> UTF-16 for FAT long names and exFAT names, with surrogate pairs.
 * Before this, 4-byte UTF-8 (emoji and other non-BMP characters) turned into
 * "????" on disk, so a file copied in as "📷.jpg" could not be found again by
 * its own name. Malformed bytes still become '?', one per bad byte. */
#ifndef VC_UTF16_H
#define VC_UTF16_H

#include <stddef.h>
#include <stdint.h>

/* Decode one code point. Returns bytes consumed (>= 1); *cp is '?' on error. */
static inline size_t vc_utf8_next (const unsigned char *p, uint32_t *cp)
{
	unsigned char c = p[0];
	if (c < 0x80)
	{
		*cp = c;
		return 1;
	}
	size_t len;
	uint32_t v, min;
	if ((c & 0xE0) == 0xC0)
	{
		len = 2;
		v = c & 0x1F;
		min = 0x80;
	}
	else if ((c & 0xF0) == 0xE0)
	{
		len = 3;
		v = c & 0x0F;
		min = 0x800;
	}
	else if ((c & 0xF8) == 0xF0)
	{
		len = 4;
		v = c & 0x07;
		min = 0x10000;
	}
	else
	{
		*cp = '?';
		return 1;
	}
	for (size_t i = 1; i < len; ++i)
	{
		if ((p[i] & 0xC0) != 0x80)
		{
			*cp = '?';
			return 1;
		}
		v = (v << 6) | (p[i] & 0x3F);
	}
	if (v < min || v > 0x10FFFF || (v >= 0xD800 && v <= 0xDFFF))
	{
		*cp = '?';
		return len;
	}
	*cp = v;
	return len;
}

/* Up to max UTF-16 units, no terminator. A pair that does not fit is dropped
 * whole, never split. Returns units written. */
static inline size_t vc_utf8_to_utf16_units (const char *src, uint16_t *out, size_t max)
{
	size_t n = 0;
	const unsigned char *p = (const unsigned char *) src;
	while (*p && n < max)
	{
		uint32_t cp;
		p += vc_utf8_next (p, &cp);
		if (cp >= 0x10000)
		{
			if (n + 2 > max)
				break;
			cp -= 0x10000;
			out[n++] = (uint16_t) (0xD800 | (cp >> 10));
			out[n++] = (uint16_t) (0xDC00 | (cp & 0x3FF));
		}
		else
			out[n++] = (uint16_t) cp;
	}
	return n;
}

/* Stops at count, a zero unit, or stop_unit (0 means none). Always
 * terminates out. A lone surrogate becomes '?'. Never splits a character. */
static inline size_t vc_utf16_to_utf8_buf (const uint16_t *src, int count, uint16_t stop_unit,
	char *out, size_t out_size)
{
	size_t o = 0;
	if (!out_size)
		return 0;
	for (int i = 0; i < count && src[i] && !(stop_unit && src[i] == stop_unit); ++i)
	{
		uint32_t c = src[i];
		if (c >= 0xD800 && c <= 0xDBFF && i + 1 < count && src[i + 1] >= 0xDC00 && src[i + 1] <= 0xDFFF)
		{
			c = 0x10000 + ((c - 0xD800) << 10) + (src[i + 1] - 0xDC00);
			++i;
		}
		else if (c >= 0xD800 && c <= 0xDFFF)
			c = '?';
		size_t need = c < 0x80 ? 1 : c < 0x800 ? 2 : c < 0x10000 ? 3 : 4;
		if (o + need >= out_size)
			break;
		if (need == 1)
			out[o++] = (char) c;
		else if (need == 2)
		{
			out[o++] = (char) (0xC0 | (c >> 6));
			out[o++] = (char) (0x80 | (c & 0x3F));
		}
		else if (need == 3)
		{
			out[o++] = (char) (0xE0 | (c >> 12));
			out[o++] = (char) (0x80 | ((c >> 6) & 0x3F));
			out[o++] = (char) (0x80 | (c & 0x3F));
		}
		else
		{
			out[o++] = (char) (0xF0 | (c >> 18));
			out[o++] = (char) (0x80 | ((c >> 12) & 0x3F));
			out[o++] = (char) (0x80 | ((c >> 6) & 0x3F));
			out[o++] = (char) (0x80 | (c & 0x3F));
		}
	}
	out[o] = 0;
	return o;
}

#endif

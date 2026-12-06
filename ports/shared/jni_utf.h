/*
 Copyright (c) 2026 Shivam Mangesh Pingale. All rights reserved.

 UTF-16 <-> UTF-8 for the JNI boundary.

 GetStringUTFChars and NewStringUTF use Java "modified UTF-8": a character
 outside the BMP (most emoji) becomes two 3-byte surrogate halves (6 bytes)
 instead of one 4-byte UTF-8 sequence, and U+0000 becomes C0 80. Desktop
 VeraCrypt hashes the password as standard UTF-8 (wxMBConvUTF8, no Unicode
 normalization), so an emoji password typed on the phone gave different key
 bytes than the same password typed on desktop. These helpers produce
 standard UTF-8. utf16_to_legacy_mutf8 keeps the old bytes so volumes and
 wraps made by earlier builds still open.

 Pure functions with no JNI types, so host tests can call them directly.
*/

#ifndef VC_JNI_UTF_H
#define VC_JNI_UTF_H

#include <stddef.h>
#include <stdint.h>
#include <string>
#include <vector>

namespace vcjni {

inline void put_utf8(std::string &out, uint32_t cp)
{
	if (cp < 0x80)
		out.push_back((char) cp);
	else if (cp < 0x800)
	{
		out.push_back((char) (0xC0 | (cp >> 6)));
		out.push_back((char) (0x80 | (cp & 0x3F)));
	}
	else if (cp < 0x10000)
	{
		out.push_back((char) (0xE0 | (cp >> 12)));
		out.push_back((char) (0x80 | ((cp >> 6) & 0x3F)));
		out.push_back((char) (0x80 | (cp & 0x3F)));
	}
	else
	{
		out.push_back((char) (0xF0 | (cp >> 18)));
		out.push_back((char) (0x80 | ((cp >> 12) & 0x3F)));
		out.push_back((char) (0x80 | ((cp >> 6) & 0x3F)));
		out.push_back((char) (0x80 | (cp & 0x3F)));
	}
}

/* Standard UTF-8, as desktop VeraCrypt produces. Returns false on a lone
 * surrogate (desktop refuses those as PasswordUTF8Invalid) or on U+0000,
 * which would cut C strings short. */
inline bool utf16_to_utf8(const uint16_t *s, size_t n, std::string &out)
{
	out.clear();
	out.reserve(n * 3);
	for (size_t i = 0; i < n; ++i)
	{
		uint32_t c = s[i];
		if (c == 0)
			return false;
		if (c >= 0xD800 && c <= 0xDBFF)
		{
			if (i + 1 >= n || s[i + 1] < 0xDC00 || s[i + 1] > 0xDFFF)
				return false;
			c = 0x10000 + ((c - 0xD800) << 10) + (s[i + 1] - 0xDC00);
			++i;
		}
		else if (c >= 0xDC00 && c <= 0xDFFF)
			return false;
		put_utf8(out, c);
	}
	return true;
}

/* Bytes earlier builds got from GetStringUTFChars: every UTF-16 unit on its
 * own, so a surrogate pair is two 3-byte sequences. */
inline void utf16_to_legacy_mutf8(const uint16_t *s, size_t n, std::string &out)
{
	out.clear();
	out.reserve(n * 3);
	for (size_t i = 0; i < n; ++i)
	{
		if (s[i] == 0)
		{
			out.push_back((char) 0xC0);
			out.push_back((char) 0x80);
		}
		else
			put_utf8(out, s[i]);
	}
}

/* True when the legacy bytes differ from standard UTF-8, i.e. the string
 * has a character outside the BMP. */
inline bool utf16_has_supplementary(const uint16_t *s, size_t n)
{
	for (size_t i = 0; i < n; ++i)
		if (s[i] >= 0xD800 && s[i] <= 0xDFFF)
			return true;
	return false;
}

/* Decode UTF-8 for NewString. Bad bytes become U+FFFD rather than handing
 * NewStringUTF input that CheckJNI aborts on. */
inline void utf8_to_utf16(const char *in, std::vector<uint16_t> &out)
{
	out.clear();
	if (!in)
		return;
	const uint8_t *p = (const uint8_t *) in;
	while (*p)
	{
		uint32_t c = *p;
		size_t len = 0;
		uint32_t min = 0;
		if (c < 0x80)
			len = 1;
		else if ((c & 0xE0) == 0xC0)
			len = 2, c &= 0x1F, min = 0x80;
		else if ((c & 0xF0) == 0xE0)
			len = 3, c &= 0x0F, min = 0x800;
		else if ((c & 0xF8) == 0xF0)
			len = 4, c &= 0x07, min = 0x10000;
		bool ok = len != 0;
		for (size_t k = 1; ok && k < len; ++k)
		{
			if ((p[k] & 0xC0) != 0x80)
				ok = false;
			else
				c = (c << 6) | (p[k] & 0x3F);
		}
		if (ok && len > 1 && (c < min || c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF)))
			ok = false;
		if (!ok)
		{
			out.push_back(0xFFFD);
			++p;
			while ((*p & 0xC0) == 0x80)
				++p;
			continue;
		}
		p += len;
		if (c >= 0x10000)
		{
			c -= 0x10000;
			out.push_back((uint16_t) (0xD800 + (c >> 10)));
			out.push_back((uint16_t) (0xDC00 + (c & 0x3FF)));
		}
		else
			out.push_back((uint16_t) c);
	}
}

} // namespace vcjni

#endif

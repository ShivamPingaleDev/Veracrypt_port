/*
 Copyright (c) 2026 Shivam Mangesh Pingale. All rights reserved.

 Individual-file wrap: Argon2id + AES-256-CTR + HMAC-SHA256.
 Passwords and generated secrets are wiped in memory and never written to logs.
*/

#include "vc_mobile.h"

#include "Crypto/Aes.h"
#include "Crypto/Sha2.h"
#include "Crypto/Argon2/include/argon2.h"
#include "Common/Tcdefs.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>
#include "vc_secure_vec.h"

#if defined(_POSIX_MEMLOCK)
#include <sys/mman.h>
#endif

#ifdef __APPLE__
#include <stdlib.h>
#endif

namespace {

const char kMagic[4] = { 'V', 'C', 'P', 'W' };
const uint8_t kVersion = 1;
const uint32_t kMemKib = 32768;
const uint32_t kTimeCost = 3;
const uint32_t kLanes = 1;
const size_t kHeaderSize = 76;
const size_t kMacSize = 32;
const size_t kSaltSize = 32;
const size_t kIvSize = 16;
const size_t kMaxNameLen = 255;
const size_t kMaxExtLen = 32;
const size_t kChunk = 64 * 1024;

struct HmacSha256
{
	sha256_ctx inner;
	sha256_ctx outer;
};

void hmac_init (HmacSha256 *h, const uint8_t *key, size_t key_len)
{
	uint8_t ipad[64];
	uint8_t opad[64];
	uint8_t khash[32];
	const uint8_t *k = key;
	size_t n = key_len;
	if (n > 64)
	{
		sha256 (khash, k, (uint_32t) n);
		k = khash;
		n = 32;
	}
	memset (ipad, 0x36, 64);
	memset (opad, 0x5c, 64);
	for (size_t i = 0; i < n; ++i)
	{
		ipad[i] = (uint8_t) (ipad[i] ^ k[i]);
		opad[i] = (uint8_t) (opad[i] ^ k[i]);
	}
	sha256_begin (&h->inner);
	sha256_hash (ipad, 64, &h->inner);
	sha256_begin (&h->outer);
	sha256_hash (opad, 64, &h->outer);
	burn (ipad, sizeof (ipad));
	burn (opad, sizeof (opad));
	burn (khash, sizeof (khash));
}

void hmac_update (HmacSha256 *h, const void *data, size_t len)
{
	if (len)
		sha256_hash ((const unsigned char *) data, (uint_32t) len, &h->inner);
}

void hmac_final (HmacSha256 *h, uint8_t out[32])
{
	uint8_t inner[32];
	sha256_end (inner, &h->inner);
	sha256_hash (inner, 32, &h->outer);
	sha256_end (out, &h->outer);
	burn (inner, sizeof (inner));
}

int ct_equal (const uint8_t *a, const uint8_t *b, size_t n)
{
	uint8_t d = 0;
	for (size_t i = 0; i < n; ++i)
		d = (uint8_t) (d | (a[i] ^ b[i]));
	return d == 0;
}

void store_u32 (uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t) v;
	p[1] = (uint8_t) (v >> 8);
	p[2] = (uint8_t) (v >> 16);
	p[3] = (uint8_t) (v >> 24);
}

uint32_t load_u32 (const uint8_t *p)
{
	return (uint32_t) p[0] | ((uint32_t) p[1] << 8) | ((uint32_t) p[2] << 16) | ((uint32_t) p[3] << 24);
}

void store_u64 (uint8_t *p, uint64_t v)
{
	for (int i = 0; i < 8; ++i)
		p[i] = (uint8_t) (v >> (8 * i));
}

uint64_t load_u64 (const uint8_t *p)
{
	uint64_t v = 0;
	for (int i = 0; i < 8; ++i)
		v |= (uint64_t) p[i] << (8 * i);
	return v;
}

int fill_random (void *buf, size_t n)
{
	if (!buf || n == 0)
		return -1;
#ifdef __APPLE__
	arc4random_buf (buf, n);
	return 0;
#else
	uint8_t *p = (uint8_t *) buf;
	size_t got = 0;
	int fd = open ("/dev/urandom", O_RDONLY);
	if (fd < 0)
		return -1;
	while (got < n)
	{
		ssize_t r = read (fd, p + got, n - got);
		if (r <= 0)
		{
			close (fd);
			return -1;
		}
		got += (size_t) r;
	}
	close (fd);
	return 0;
#endif
}

void ctr_inc (uint8_t counter[16])
{
	for (int i = 15; i >= 0; --i)
	{
		if (++counter[i])
			break;
	}
}

void ctr_xor (aes_encrypt_ctx *cx, uint8_t counter[16], uint8_t *data, size_t len)
{
	uint8_t ks[16];
	size_t i = 0;
	while (i < len)
	{
		aes_encrypt (counter, ks, cx);
		ctr_inc (counter);
		size_t n = len - i < 16 ? len - i : 16;
		for (size_t j = 0; j < n; ++j)
			data[i + j] = (uint8_t) (data[i + j] ^ ks[j]);
		i += n;
	}
	burn (ks, sizeof (ks));
}

int derive_keys (const char *password, size_t password_len, const uint8_t salt[32],
	uint32_t m_kib, uint32_t t_cost, uint32_t lanes, uint8_t aes_key[32], uint8_t mac_key[32])
{
	uint8_t okm[64];
	int rc = argon2id_hash_raw (t_cost, m_kib, lanes,
		password, password_len, salt, kSaltSize, okm, sizeof (okm), nullptr);
	if (rc != ARGON2_OK)
	{
		burn (okm, sizeof (okm));
		return VC_ERR_MEMORY;
	}
	memcpy (aes_key, okm, 32);
	memcpy (mac_key, okm + 32, 32);
	burn (okm, sizeof (okm));
	return VC_OK;
}

const char *basename_c (const char *path)
{
	const char *slash = strrchr (path, '/');
	return slash ? slash + 1 : path;
}

void sanitize_name (char *name)
{
	for (char *p = name; *p; ++p)
	{
		if (*p == '/' || *p == '\\' || *p == '\0')
			*p = '_';
	}
	if (strcmp (name, ".") == 0 || strcmp (name, "..") == 0)
		strcpy (name, "file");
}

/* Back up to the start of a UTF-8 sequence so a cut never splits a
 * character. */
size_t utf8_floor (const char *s, size_t n)
{
	while (n > 0 && ((uint8_t) s[n] & 0xC0) == 0x80)
		--n;
	return n;
}

size_t clamp_wrap_name (const char *name, size_t name_len, uint8_t out[kMaxNameLen + 1])
{
	if (name_len <= kMaxNameLen)
	{
		memcpy (out, name, name_len);
		out[name_len] = 0;
		return name_len;
	}
	/* Keep a short extension (".pdf", ".tar.gz" tail) so the restored file
	 * still opens in the right app. */
	size_t ext_len = 0;
	const char *dot = strrchr (name, '.');
	if (dot && dot != name)
	{
		size_t e = name_len - (size_t) (dot - name);
		if (e <= kMaxExtLen && !memchr (dot, '/', e))
			ext_len = e;
	}
	size_t stem = utf8_floor (name, kMaxNameLen - ext_len);
	if (stem == 0)
	{
		ext_len = 0;
		stem = utf8_floor (name, kMaxNameLen);
	}
	memcpy (out, name, stem);
	memcpy (out + stem, name + name_len - ext_len, ext_len);
	out[stem + ext_len] = 0;
	return stem + ext_len;
}

int random_u32 (uint32_t *out)
{
	return fill_random (out, sizeof (*out));
}

void lock_secret (void *p, size_t n)
{
#if defined(_POSIX_MEMLOCK)
	if (p && n)
		mlock (p, n);
#else
	(void) p;
	(void) n;
#endif
}

void unlock_secret (void *p, size_t n)
{
#if defined(_POSIX_MEMLOCK)
	if (p && n)
		munlock (p, n);
#else
	(void) p;
	(void) n;
#endif
}

} // namespace

void vc_secure_wipe (void *p, size_t n)
{
	if (p && n)
		burn (p, n);
}

int vc_generate_password (char *out, size_t out_size, int length)
{
	static const char kAlphabet[] =
		"ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz23456789!@#$%^&*-_=+";
	const int alpha_len = (int) (sizeof (kAlphabet) - 1);
	if (!out || out_size < 17 || length < 16 || length > 64 || (size_t) length + 1 > out_size)
		return VC_ERR_ARGUMENT;

	memset (out, 0, out_size);
	for (int i = 0; i < length; ++i)
	{
		uint32_t r = 0;
		uint32_t limit = 0xFFFFFFFFu - (0xFFFFFFFFu % (uint32_t) alpha_len);
		do
		{
			if (random_u32 (&r) != 0)
			{
				vc_secure_wipe (out, out_size);
				return VC_ERR_IO;
			}
		} while (r >= limit);
		out[i] = kAlphabet[r % (uint32_t) alpha_len];
	}

	// One character from each class goes in its own slot (0..3); the shuffle
	// below moves them to random places. Picking a random slot per class let
	// two classes land on the same slot, so about 1 in 14 passwords of 16
	// characters lacked a class.
	static const char kClasses[4][9] = { "ABCDEFGH", "abcdefgh", "23456789", "!@#$%^&*" };
	for (int c = 0; c < 4 && c < length; ++c)
	{
		uint32_t pick = 0;
		if (random_u32 (&pick) != 0)
		{
			vc_secure_wipe (out, out_size);
			return VC_ERR_IO;
		}
		out[c] = kClasses[c][pick % 8];
	}

	for (int i = length - 1; i > 0; --i)
	{
		uint32_t r = 0;
		if (random_u32 (&r) != 0)
		{
			vc_secure_wipe (out, out_size);
			return VC_ERR_IO;
		}
		int j = (int) (r % (uint32_t) (i + 1));
		char tmp = out[i];
		out[i] = out[j];
		out[j] = tmp;
	}
	out[length] = 0;
	return length;
}

int vc_is_wrap (const char *path)
{
	if (!path)
		return 0;
	FILE *f = fopen (path, "rb");
	if (!f)
		return 0;
	char magic[4];
	size_t n = fread (magic, 1, 4, f);
	fclose (f);
	return n == 4 && memcmp (magic, kMagic, 4) == 0;
}

namespace {

/* Everything secret one wrap or unwrap call holds. The destructor closes the
 * files, removes a partial output, and wipes keys on every return path, so an
 * early error can never leave key material on the stack or a half-written
 * (or unauthenticated) file on disk. */
struct WrapSession
{
	FILE *in = nullptr;
	FILE *out = nullptr;
	char partial[1024];
	bool partial_live = false;
	uint8_t aes_key[32];
	uint8_t mac_key[32];
	bool keys_locked = false;
	aes_encrypt_ctx cx;
	HmacSha256 hmac;
	uint8_t counter[kIvSize];
	uint8_t salt[kSaltSize];
	uint8_t iv[kIvSize];
	uint8_t mac_file[kMacSize];
	uint8_t mac_calc[kMacSize];
	uint8_t prefix[2];
	uint8_t name[kMaxNameLen + 1];
	vc_bytes chunk;

	WrapSession () : chunk (kChunk)
	{
		partial[0] = 0;
		memset (aes_key, 0, sizeof (aes_key));
		memset (mac_key, 0, sizeof (mac_key));
		memset (&cx, 0, sizeof (cx));
		memset (&hmac, 0, sizeof (hmac));
		memset (counter, 0, sizeof (counter));
		memset (salt, 0, sizeof (salt));
		memset (iv, 0, sizeof (iv));
		memset (mac_file, 0, sizeof (mac_file));
		memset (mac_calc, 0, sizeof (mac_calc));
		memset (prefix, 0, sizeof (prefix));
		memset (name, 0, sizeof (name));
	}

	void lock_keys ()
	{
		lock_secret (aes_key, sizeof (aes_key));
		lock_secret (mac_key, sizeof (mac_key));
		keys_locked = true;
	}

	/* Close the output and keep it. Returns false if the data may not be on
	 * disk (flush, fsync or close failed). */
	bool finish_out ()
	{
		if (!out)
			return false;
		bool ok = fflush (out) == 0;
		if (ok && fsync (fileno (out)) != 0)
			ok = false;
		if (fclose (out) != 0)
			ok = false;
		out = nullptr;
		return ok;
	}

	~WrapSession ()
	{
		if (in)
			fclose (in);
		if (out)
			fclose (out);
		if (partial_live)
			unlink (partial);
		burn (aes_key, sizeof (aes_key));
		burn (mac_key, sizeof (mac_key));
		if (keys_locked)
		{
			unlock_secret (aes_key, sizeof (aes_key));
			unlock_secret (mac_key, sizeof (mac_key));
		}
		burn (&cx, sizeof (cx));
		burn (&hmac, sizeof (hmac));
		burn (counter, sizeof (counter));
		burn (salt, sizeof (salt));
		burn (iv, sizeof (iv));
		burn (mac_file, sizeof (mac_file));
		burn (mac_calc, sizeof (mac_calc));
		burn (prefix, sizeof (prefix));
		burn (name, sizeof (name));
		if (!chunk.empty ())
			burn (&chunk[0], chunk.size ());
	}

private:
	WrapSession (const WrapSession &);
	WrapSession &operator= (const WrapSession &);
};

/* A private (0600) temp file next to final_path, opened for writing. The
 * name is random so nothing about the content leaks through it. */
FILE *open_partial_next_to (const char *final_path, char *partial, size_t partial_size)
{
	const char *slash = strrchr (final_path, '/');
	size_t dir_len = slash ? (size_t) (slash - final_path) : 0;
	int n;
	if (slash)
		n = snprintf (partial, partial_size, "%.*s/.vcport-partial-XXXXXX", (int) dir_len, final_path);
	else
		n = snprintf (partial, partial_size, ".vcport-partial-XXXXXX");
	if (n < 0 || (size_t) n >= partial_size)
		return nullptr;
	int fd = mkstemp (partial);
	if (fd < 0)
		return nullptr;
	if (fchmod (fd, 0600) != 0)
	{
		close (fd);
		unlink (partial);
		return nullptr;
	}
	FILE *f = fdopen (fd, "wb");
	if (!f)
	{
		close (fd);
		unlink (partial);
	}
	return f;
}

} // namespace

#ifdef VC_WRAP_TEST_HOOKS
/* Host tests only (never defined in app builds): runs between the MAC
 * check and the decrypt pass of vc_unwrap_file, so a test can change the
 * file at the worst moment. */
void (*vc_wrap_test_between_passes) (const char *src_path) = nullptr;
#endif

int vc_wrap_file (const char *src_path, const char *dest_path,
	const char *password, size_t password_len, const char *original_name)
{
	if (!src_path || !dest_path || !password || password_len == 0)
		return VC_ERR_ARGUMENT;

	WrapSession s;
	const char *name = original_name && original_name[0] ? original_name : basename_c (src_path);
	size_t name_len = strlen (name);
	if (name_len == 0)
	{
		name = "file";
		name_len = 4;
	}
	/* The header stores the name in at most kMaxNameLen bytes (unwrap rejects
	 * longer). Shorten long names here instead of overflowing the buffer. */
	name_len = clamp_wrap_name (name, name_len, s.name);

	s.in = fopen (src_path, "rb");
	if (!s.in)
		return VC_ERR_IO;
	struct stat st;
	if (fstat (fileno (s.in), &st) != 0 || !S_ISREG (st.st_mode))
		return VC_ERR_IO;
	const uint64_t file_size = (uint64_t) st.st_size;
	const uint64_t payload_size = 2 + name_len + file_size;

	if (fill_random (s.salt, sizeof (s.salt)) != 0 || fill_random (s.iv, sizeof (s.iv)) != 0)
		return VC_ERR_IO;

	vc_progress_set (-1, "Encrypting file");
	int rc = derive_keys (password, password_len, s.salt, kMemKib, kTimeCost, kLanes, s.aes_key, s.mac_key);
	if (rc != VC_OK)
		return rc;
	s.lock_keys ();

	aes_init ();
	aes_encrypt_key256 (s.aes_key, &s.cx);
	memcpy (s.counter, s.iv, kIvSize);

	uint8_t header[kHeaderSize];
	memset (header, 0, sizeof (header));
	memcpy (header, kMagic, 4);
	header[4] = kVersion;
	header[5] = 1;
	header[6] = 1;
	store_u32 (header + 8, kMemKib);
	store_u32 (header + 12, kTimeCost);
	store_u32 (header + 16, kLanes);
	memcpy (header + 20, s.salt, kSaltSize);
	memcpy (header + 52, s.iv, kIvSize);
	store_u64 (header + 68, payload_size);

	/* Written to a private temp file and renamed into place only when every
	 * byte is out: a failed wrap never leaves a truncated .vcwrap behind
	 * (nor replaces an older good one at dest_path). */
	s.out = open_partial_next_to (dest_path, s.partial, sizeof (s.partial));
	if (!s.out)
		return VC_ERR_IO;
	s.partial_live = true;

	if (fwrite (header, 1, kHeaderSize, s.out) != kHeaderSize)
		return VC_ERR_IO;
	hmac_init (&s.hmac, s.mac_key, 32);
	hmac_update (&s.hmac, header, kHeaderSize);

	s.prefix[0] = (uint8_t) name_len;
	s.prefix[1] = (uint8_t) (name_len >> 8);
	ctr_xor (&s.cx, s.counter, s.prefix, 2);
	ctr_xor (&s.cx, s.counter, s.name, name_len);
	if (fwrite (s.prefix, 1, 2, s.out) != 2 || fwrite (s.name, 1, name_len, s.out) != name_len)
		return VC_ERR_IO;
	hmac_update (&s.hmac, s.prefix, 2);
	hmac_update (&s.hmac, s.name, name_len);

	uint64_t copied = 0;
	if (file_size == 0)
		vc_progress_set (100, "Encrypting file");
	for (;;)
	{
		size_t n = fread (&s.chunk[0], 1, kChunk, s.in);
		if (n == 0)
			break;
		/* The header already promised file_size bytes. A file that grew
		 * while it was read would make a wrap that never opens. */
		if (n > file_size - copied)
			return VC_ERR_IO;
		ctr_xor (&s.cx, s.counter, &s.chunk[0], n);
		if (fwrite (&s.chunk[0], 1, n, s.out) != n)
			return VC_ERR_IO;
		hmac_update (&s.hmac, &s.chunk[0], n);
		copied += n;
		if (file_size)
			vc_progress_tick ((int) ((copied * 100ull) / file_size), "Encrypting file");
	}
	if (ferror (s.in) || copied != file_size)
		return VC_ERR_IO;

	hmac_final (&s.hmac, s.mac_calc);
	if (fwrite (s.mac_calc, 1, kMacSize, s.out) != kMacSize)
		return VC_ERR_IO;
	if (!s.finish_out ())
		return VC_ERR_IO;
	if (rename (s.partial, dest_path) != 0)
		return VC_ERR_IO;
	s.partial_live = false;
	return VC_OK;
}

int vc_unwrap_file (const char *src_path, const char *dest_dir,
	const char *password, size_t password_len, char *out_path, size_t out_path_size)
{
	if (!src_path || !dest_dir || !password || password_len == 0)
		return VC_ERR_ARGUMENT;
	if (out_path && out_path_size)
		out_path[0] = 0;

	WrapSession s;
	s.in = fopen (src_path, "rb");
	if (!s.in)
		return VC_ERR_IO;

	uint8_t header[kHeaderSize];
	if (fread (header, 1, kHeaderSize, s.in) != kHeaderSize)
		return VC_ERR_FORMAT;
	if (memcmp (header, kMagic, 4) != 0 || header[4] != kVersion || header[5] != 1 || header[6] != 1)
		return VC_ERR_FORMAT;

	/* The cost parameters come from the file, so they are attacker input.
	 * The ceiling is 8x what this app writes (32 MiB, 3 passes, 1 lane): a
	 * hostile wrap cannot ask a phone for half a gigabyte of RAM. */
	const uint32_t m_kib = load_u32 (header + 8);
	const uint32_t t_cost = load_u32 (header + 12);
	const uint32_t lanes = load_u32 (header + 16);
	memcpy (s.salt, header + 20, kSaltSize);
	memcpy (s.iv, header + 52, kIvSize);
	const uint64_t payload_size = load_u64 (header + 68);
	if (m_kib < 8 * lanes || m_kib > kMemKib * 8 || t_cost < 1 || t_cost > 16 || lanes < 1 || lanes > 4)
		return VC_ERR_FORMAT;

	if (fseeko (s.in, 0, SEEK_END) != 0)
		return VC_ERR_IO;
	const off_t total = ftello (s.in);
	if (total < (off_t) (kHeaderSize + kMacSize) ||
		payload_size < 3 ||
		(uint64_t) total != kHeaderSize + payload_size + kMacSize)
		return VC_ERR_FORMAT;

	vc_progress_set (-1, "Decrypting wrap");
	int rc = derive_keys (password, password_len, s.salt, m_kib, t_cost, lanes, s.aes_key, s.mac_key);
	if (rc != VC_OK)
		return rc;
	s.lock_keys ();

	/* Pass 1: authenticate before anything is decrypted, so a wrong password
	 * or a damaged file is refused without writing a byte. */
	if (fseeko (s.in, 0, SEEK_SET) != 0)
		return VC_ERR_IO;
	hmac_init (&s.hmac, s.mac_key, 32);
	for (uint64_t remain = kHeaderSize + payload_size; remain;)
	{
		size_t n = remain < kChunk ? (size_t) remain : kChunk;
		if (fread (&s.chunk[0], 1, n, s.in) != n)
			return VC_ERR_IO;
		hmac_update (&s.hmac, &s.chunk[0], n);
		remain -= n;
	}
	if (fread (s.mac_file, 1, kMacSize, s.in) != kMacSize)
		return VC_ERR_IO;
	hmac_final (&s.hmac, s.mac_calc);
	if (!ct_equal (s.mac_file, s.mac_calc, kMacSize))
		return VC_ERR_PASSWORD;

#ifdef VC_WRAP_TEST_HOOKS
	if (vc_wrap_test_between_passes)
		vc_wrap_test_between_passes (src_path);
#endif

	/* Pass 2: decrypt what is read now, and MAC it again. The file can be on
	 * shared storage or a USB stick and change between the passes; only
	 * bytes whose MAC matches the one pass 1 checked are ever kept. Output
	 * goes to a private temp file that is renamed into place at the end. */
	if (fseeko (s.in, 0, SEEK_SET) != 0)
		return VC_ERR_IO;
	uint8_t header2[kHeaderSize];
	if (fread (header2, 1, kHeaderSize, s.in) != kHeaderSize)
		return VC_ERR_IO;
	memset (&s.hmac, 0, sizeof (s.hmac));
	hmac_init (&s.hmac, s.mac_key, 32);
	hmac_update (&s.hmac, header2, kHeaderSize);
	/* Keys and counter come from the header pass 1 authenticated. If
	 * header2 differs, the final MAC check below fails. */
	aes_init ();
	aes_encrypt_key256 (s.aes_key, &s.cx);
	memcpy (s.counter, s.iv, kIvSize);

	if (fread (s.prefix, 1, 2, s.in) != 2)
		return VC_ERR_IO;
	hmac_update (&s.hmac, s.prefix, 2);
	ctr_xor (&s.cx, s.counter, s.prefix, 2);
	const uint16_t name_len = (uint16_t) (s.prefix[0] | (s.prefix[1] << 8));
	if (name_len == 0 || name_len > kMaxNameLen || payload_size < (uint64_t) 2 + name_len)
		return VC_ERR_FORMAT;
	if (fread (s.name, 1, name_len, s.in) != name_len)
		return VC_ERR_IO;
	hmac_update (&s.hmac, s.name, name_len);
	ctr_xor (&s.cx, s.counter, s.name, name_len);
	s.name[name_len] = 0;
	/* A name with a NUL inside is cut there; never let it become empty. */
	if (s.name[0] == 0)
		strcpy ((char *) s.name, "file");
	sanitize_name ((char *) s.name);

	char dest[1024];
	int dn = snprintf (dest, sizeof (dest), "%s/%s", dest_dir, (const char *) s.name);
	if (dn < 0 || (size_t) dn >= sizeof (dest))
		return VC_ERR_ARGUMENT;
	if (out_path && out_path_size && (size_t) dn >= out_path_size)
		return VC_ERR_ARGUMENT;

	mkdir (dest_dir, 0700);
	s.out = open_partial_next_to (dest, s.partial, sizeof (s.partial));
	if (!s.out)
		return VC_ERR_IO;
	s.partial_live = true;

	uint64_t left = payload_size - 2 - name_len;
	const uint64_t plain_size = left;
	if (plain_size == 0)
		vc_progress_set (100, "Decrypting wrap");
	while (left)
	{
		size_t n = left < kChunk ? (size_t) left : kChunk;
		if (fread (&s.chunk[0], 1, n, s.in) != n)
			return VC_ERR_IO;
		hmac_update (&s.hmac, &s.chunk[0], n);
		ctr_xor (&s.cx, s.counter, &s.chunk[0], n);
		if (fwrite (&s.chunk[0], 1, n, s.out) != n)
			return VC_ERR_IO;
		left -= n;
		if (plain_size)
			vc_progress_tick ((int) (((plain_size - left) * 100ull) / plain_size), "Decrypting wrap");
	}
	hmac_final (&s.hmac, s.mac_calc);
	/* mac_file is the tag pass 1 verified against the key. */
	if (!ct_equal (s.mac_file, s.mac_calc, kMacSize))
		return VC_ERR_FORMAT;
	if (!s.finish_out ())
		return VC_ERR_IO;
	if (rename (s.partial, dest) != 0)
		return VC_ERR_IO;
	s.partial_live = false;
	if (out_path && out_path_size)
	{
		memcpy (out_path, dest, (size_t) dn);
		out_path[dn] = 0;
	}
	return VC_OK;
}

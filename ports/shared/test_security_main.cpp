/*
 Copyright (c) 2026 Shivam Mangesh Pingale. All rights reserved.

 Governed by the Apache License 2.0 the full text of which is
 contained in the file License.txt included in VeraCrypt binary and source
 code distribution packages.

 Strict security tests for the C API both apps call (vc_mobile.h). Every
 check is about failing closed: a wrong or too-long password, a damaged or
 foreign header, a read-only or protected volume, an out-of-range offset,
 a hostile wrap. Where the call must refuse, the test also checks that the
 file on disk did not change by a single byte.

 Independent cross-checks against a second implementation (OpenSSL through
 Python) live in test_oracle.py.
*/

#include "vc_mobile.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

static int gFail = 0;
static int gPass = 0;

static void expect (bool ok, const char *msg)
{
	if (ok)
		++gPass;
	else
		++gFail;
	printf ("  %s  %s\n", ok ? "ok" : "FAIL", msg);
	fflush (stdout);
}

static const char kPw[] = "vcport-security-pw";
static const char kHiddenPw[] = "vcport-security-nested";
static const uint64_t kMiB = 1024ull * 1024ull;
static const uint64_t kGroup = 128ull * 1024ull;

static std::string temp_path (const char *tag)
{
	char buf[128];
	snprintf (buf, sizeof (buf), "/tmp/vcport-sec-%s-XXXXXX", tag);
	int fd = mkstemp (buf);
	if (fd >= 0)
		close (fd);
	return buf;
}

static std::vector<uint8_t> slurp (const std::string &p)
{
	std::vector<uint8_t> d;
	FILE *f = fopen (p.c_str (), "rb");
	if (!f)
		return d;
	uint8_t buf[65536];
	size_t n;
	while ((n = fread (buf, 1, sizeof (buf), f)) > 0)
		d.insert (d.end (), buf, buf + n);
	fclose (f);
	return d;
}

static void spit (const std::string &p, const std::vector<uint8_t> &d)
{
	FILE *f = fopen (p.c_str (), "wb");
	if (!f)
		return;
	if (!d.empty ())
		fwrite (d.data (), 1, d.size (), f);
	fclose (f);
}

static bool exists (const std::string &p)
{
	struct stat st;
	return stat (p.c_str (), &st) == 0;
}

static int create (const std::string &path, const char *pw, size_t pwLen, uint64_t size,
	uint64_t hidden = 0, const char *kdf = "HMAC-SHA-512", const char *cipher = "AES")
{
	unlink (path.c_str ());
	VcCreateOptions o = {};
	o.path = path.c_str ();
	o.password = pw;
	o.password_len = pwLen;
	o.pim = 1;
	o.size_bytes = size;
	o.cipher = cipher;
	o.kdf = kdf;
	o.filesystem = "FAT";
	if (hidden)
	{
		o.hidden_size_bytes = hidden;
		o.hidden_password = kHiddenPw;
		o.hidden_password_len = strlen (kHiddenPw);
		o.hidden_pim = 1;
	}
	return vc_create_volume (&o);
}

static VcVolume *open_vol (const std::string &path, const char *pw, size_t pwLen, int *err,
	int backup = 0, int readOnly = 0, int pim = 1)
{
	VcOpenOptions o = {};
	o.path = path.c_str ();
	o.password = pw;
	o.password_len = pwLen;
	o.pim = pim;
	o.use_backup_header = backup;
	o.read_only = readOnly;
	*err = 0;
	return vc_open (&o, err);
}

static int try_open (const std::string &path, const char *pw, int backup = 0, int pim = 1)
{
	int err = 0;
	VcVolume *v = open_vol (path, pw, strlen (pw), &err, backup, 0, pim);
	if (v)
	{
		vc_close (v);
		return VC_OK;
	}
	return err;
}

static std::vector<uint8_t> read_plain (const std::string &path, const char *pw, uint64_t off, size_t n)
{
	std::vector<uint8_t> out;
	int err = 0;
	VcVolume *v = open_vol (path, pw, strlen (pw), &err);
	if (!v)
		return out;
	out.resize (n);
	if (vc_read (v, off, out.data (), n) != VC_OK)
		out.clear ();
	vc_close (v);
	return out;
}

/* ---------------------------------------------------------------- tests */

static void test_password_rules (void)
{
	printf ("password rules\n");
	std::string p = temp_path ("pw");
	expect (create (p, kPw, strlen (kPw), 3 * kMiB) == VC_OK, "create with a normal password");
	expect (try_open (p, kPw) == VC_OK, "right password opens");
	expect (try_open (p, "vcport-security-pW") == VC_ERR_PASSWORD, "one changed letter is a wrong password");
	expect (try_open (p, "") == VC_ERR_PASSWORD, "empty password is a wrong password");
	expect (try_open (p, kPw, 0, 2) == VC_ERR_PASSWORD, "right password, wrong PIM is refused");
	{
		std::string longer = std::string (kPw) + "x";
		int err = 0;
		VcVolume *v = open_vol (p, longer.data (), longer.size (), &err);
		expect (!v && err == VC_ERR_PASSWORD, "password with one extra character is refused");
		if (v)
			vc_close (v);
		/* RFC 2104: HMAC pads a short key with zero bytes, so for every
		 * PBKDF2 KDF "pw" and "pw\0" are the same key, on desktop VeraCrypt
		 * too. Android cannot pass U+0000 (jni_utf.h refuses it), so this
		 * only documents the behaviour. */
		v = open_vol (p, kPw, strlen (kPw) + 1, &err);
		expect (v != nullptr, "trailing NUL byte is the same PBKDF2 key (HMAC zero padding, as desktop)");
		if (v)
			vc_close (v);
	}

	std::string max (128, 'x');
	expect (create (p, max.data (), max.size (), 3 * kMiB) == VC_OK, "128-byte password (desktop maximum) creates");
	expect (try_open (p, max.c_str ()) == VC_OK, "128-byte password opens");
	std::string tooLong (129, 'x');
	unlink (p.c_str ());
	expect (create (p, tooLong.data (), tooLong.size (), 3 * kMiB) == VC_ERR_ARGUMENT,
		"129-byte password is refused as an argument error, not a wrong password");
	expect (!exists (p), "refused create leaves no file");
	expect (create (p, "", 0, 3 * kMiB) == VC_ERR_ARGUMENT, "empty password without keyfiles is refused");
	expect (!exists (p), "no file after empty-password refusal");
	unlink (p.c_str ());
}

static void test_create_limits (void)
{
	printf ("create limits\n");
	std::string p = temp_path ("lim");
	unlink (p.c_str ());
	expect (create (p, kPw, strlen (kPw), 1 * kMiB) == VC_ERR_ARGUMENT, "volume under 2 MiB refused");
	expect (create (p, kPw, strlen (kPw), 8 * kMiB, UINT64_MAX - 4096) == VC_ERR_ARGUMENT,
		"nested size near 2^64 cannot wrap around the size check");
	expect (create (p, kPw, strlen (kPw), 8 * kMiB, 8 * kMiB) == VC_ERR_ARGUMENT,
		"nested volume as big as the outer refused");
	expect (!exists (p), "refused creates leave no file");
	{
		VcCreateOptions o = {};
		o.path = p.c_str ();
		o.password = kPw;
		o.password_len = strlen (kPw);
		o.size_bytes = 3 * kMiB;
		o.cipher = "ROT13";
		expect (vc_create_volume (&o) == VC_ERR_UNSUPPORTED, "unknown cipher refused");
		o.cipher = "AES";
		o.kdf = "MD5";
		expect (vc_create_volume (&o) == VC_ERR_UNSUPPORTED, "unknown KDF refused");
	}
	unlink (p.c_str ());
}

static void test_header_tamper (void)
{
	printf ("header tamper\n");
	std::string p = temp_path ("tamper");
	if (create (p, kPw, strlen (kPw), 3 * kMiB) != VC_OK)
	{
		expect (false, "create for tamper test");
		return;
	}
	const std::vector<uint8_t> good = slurp (p);
	const std::vector<uint8_t> plain0 = read_plain (p, kPw, 0, 512);
	expect (plain0.size () == 512 && plain0[510] == 0x55 && plain0[511] == 0xAA, "boot sector decrypts");

	const size_t backup = good.size () - kGroup;
	struct Flip { size_t at; const char *what; } flips[] = {
		{ 0, "salt byte 0" }, { 63, "salt byte 63" }, { 64, "first encrypted byte (magic)" },
		{ 100, "volume size field" }, { 252, "header CRC" }, { 256, "master key" },
		{ 511, "last header byte" },
	};
	for (const Flip &f : flips)
	{
		std::vector<uint8_t> d = good;
		d[f.at] ^= 0x01;
		spit (p, d);
		char msg[160];
		snprintf (msg, sizeof (msg), "primary %s flipped: primary refuses", f.what);
		expect (try_open (p, kPw) == VC_ERR_PASSWORD, msg);
		snprintf (msg, sizeof (msg), "primary %s flipped: backup header still opens", f.what);
		expect (try_open (p, kPw, 1) == VC_OK, msg);
		d[backup + f.at] ^= 0x01;
		spit (p, d);
		snprintf (msg, sizeof (msg), "both copies' %s flipped: nothing opens", f.what);
		expect (try_open (p, kPw) != VC_OK && try_open (p, kPw, 1) != VC_OK, msg);
	}

	/* XTS has no integrity tag (true for VeraCrypt everywhere). The damage
	 * from one flipped ciphertext bit must stay inside its 16-byte block. */
	{
		std::vector<uint8_t> d = good;
		const size_t dataStart = kGroup;
		d[dataStart + 37] ^= 0x80;
		spit (p, d);
		std::vector<uint8_t> after = read_plain (p, kPw, 0, 512);
		bool contained = after.size () == 512;
		size_t changed = 0;
		for (size_t i = 0; contained && i < 512; ++i)
		{
			if (after[i] != plain0[i])
			{
				++changed;
				if (i < 32 || i >= 48)
					contained = false;
			}
		}
		expect (contained && changed > 0, "one flipped data bit garbles exactly its own 16-byte block");
	}
	spit (p, good);
	expect (try_open (p, kPw) == VC_OK, "restored bytes open again");
	unlink (p.c_str ());
}

static void test_bounds_and_readonly (void)
{
	printf ("bounds and read-only\n");
	std::string p = temp_path ("bounds");
	if (create (p, kPw, strlen (kPw), 3 * kMiB) != VC_OK)
	{
		expect (false, "create for bounds test");
		return;
	}
	const std::vector<uint8_t> before = slurp (p);
	int err = 0;
	VcVolume *v = open_vol (p, kPw, strlen (kPw), &err);
	expect (v != nullptr, "open");
	if (v)
	{
		const uint64_t size = vc_size (v);
		expect (size == 3 * kMiB - 2 * kGroup, "data area is the file minus both header groups");
		uint8_t buf[1024];
		memset (buf, 0xA5, sizeof (buf));
		expect (vc_read (v, size, buf, 512) == VC_ERR_ARGUMENT, "read at the end is refused");
		expect (vc_read (v, size - 512, buf, 1024) == VC_ERR_ARGUMENT, "read across the end is refused");
		expect (vc_read (v, UINT64_MAX - 511, buf, 512) == VC_ERR_ARGUMENT, "read at 2^64-512 is refused");
		expect (vc_write (v, size, buf, 512) == VC_ERR_ARGUMENT, "write at the end is refused");
		expect (vc_write (v, UINT64_MAX - 511, buf, 512) == VC_ERR_ARGUMENT,
			"write whose offset wraps around to the header is refused");
		expect (vc_write (v, UINT64_MAX - (kGroup - 1), buf, 512) == VC_ERR_ARGUMENT,
			"write aimed at -128 KiB (the primary header) is refused");
		{
			/* Before the fix this exact call returned OK and overwrote the
			 * whole front header group: 2^64-128K + 128K wraps to 0 and
			 * passed upstream's range check. */
			std::vector<uint8_t> big (kGroup, 0);
			expect (vc_write (v, 0ull - kGroup, big.data (), big.size ()) == VC_ERR_ARGUMENT,
				"128 KiB write at 2^64-128 KiB (wraps onto the primary header) is refused");
		}
		expect (vc_read (v, 0, nullptr, 512) == VC_ERR_ARGUMENT, "null buffer refused");
		expect (vc_read (v, size - 512, buf, 512) == VC_OK, "last sector still readable");
		vc_close (v);
	}
	const std::vector<uint8_t> after = slurp (p);
	expect (before.size () == after.size ()
		&& memcmp (before.data (), after.data (), kGroup) == 0
		&& memcmp (before.data () + before.size () - kGroup, after.data () + after.size () - kGroup, kGroup) == 0,
		"both header groups byte-identical after the refused writes");

	v = open_vol (p, kPw, strlen (kPw), &err, 0, 1);
	expect (v != nullptr, "read-only open");
	if (v)
	{
		uint8_t buf[512];
		memset (buf, 0x11, sizeof (buf));
		expect (vc_write (v, 0, buf, sizeof (buf)) != VC_OK, "read-only volume refuses a raw write");
		int fd = -1;
		std::string src = temp_path ("rosrc");
		spit (src, std::vector<uint8_t> (100, 7));
		expect (vc_import_file (v, "/", src.c_str (), "X.TXT") != VC_OK, "read-only volume refuses an import");
		expect (vc_mkdir (v, "/", "D") != VC_OK, "read-only volume refuses mkdir");
		unlink (src.c_str ());
		(void) fd;
		vc_close (v);
	}
	const std::vector<uint8_t> ro = slurp (p);
	expect (ro == before, "read-only session changed no byte of the container");

	/* Stale and made-up handles. */
	v = open_vol (p, kPw, strlen (kPw), &err);
	if (v)
	{
		vc_close (v);
		uint8_t b[512];
		expect (vc_read (v, 0, b, 512) == VC_ERR_ARGUMENT, "stale handle after close is refused");
		expect (vc_size (v) == 0, "stale handle has size 0");
		vc_close (v); /* second close is harmless */
	}
	uint8_t b[512];
	expect (vc_read (reinterpret_cast<VcVolume *> ((uintptr_t) 0x12345679), 0, b, 512) == VC_ERR_ARGUMENT,
		"made-up handle is refused");
	expect (vc_read (reinterpret_cast<VcVolume *> (b), 0, b, 512) == VC_ERR_ARGUMENT,
		"a raw pointer is not a handle");
	unlink (p.c_str ());
}

static void test_hidden_protection (void)
{
	printf ("nested volume protection\n");
	std::string p = temp_path ("hidden");
	if (create (p, kPw, strlen (kPw), 8 * kMiB, 3 * kMiB) != VC_OK)
	{
		expect (false, "create outer + nested");
		return;
	}
	expect (try_open (p, kHiddenPw) == VC_OK, "nested password opens the nested volume");
	const std::vector<uint8_t> nestedBoot = read_plain (p, kHiddenPw, 0, 512);
	const std::vector<uint8_t> before = slurp (p);

	VcOpenOptions o = {};
	o.path = p.c_str ();
	o.password = kPw;
	o.password_len = strlen (kPw);
	o.pim = 1;
	o.protect_hidden = 1;
	o.hidden_password = "not-the-nested-password";
	o.hidden_password_len = strlen (o.hidden_password);
	o.hidden_pim = 1;
	int err = 0;
	VcVolume *v = vc_open (&o, &err);
	expect (!v && err == VC_ERR_PASSWORD, "protection with a wrong nested password does not mount");
	if (v)
		vc_close (v);
	o.protect_hidden = 1;
	o.hidden_password = nullptr;
	o.hidden_password_len = 0;
	v = vc_open (&o, &err);
	expect (!v && err == VC_ERR_ARGUMENT, "protection with no nested password is refused");
	if (v)
		vc_close (v);

	o.hidden_password = kHiddenPw;
	o.hidden_password_len = strlen (kHiddenPw);
	v = vc_open (&o, &err);
	expect (v != nullptr, "outer opens with nested protection");
	if (v)
	{
		const uint64_t size = vc_size (v);
		uint8_t buf[4096];
		memset (buf, 0xEE, sizeof (buf));
		expect (vc_protection_triggered (v) == 0, "protection not triggered yet");
		/* The nested data area starts hidden_size before the end of the
		 * outer data area (its reserved tail is not nested data). */
		const uint64_t nestedAt = size - 3 * kMiB + 4096;
		expect (vc_write (v, nestedAt, buf, sizeof (buf)) != VC_OK, "write into the nested area is refused");
		expect (vc_protection_triggered (v) == 1, "protection reports it was triggered");
		expect (vc_write (v, 0, buf, 512) != VC_OK, "after a trigger every write stops, even outside");
		vc_close (v);
	}
	const std::vector<uint8_t> after = slurp (p);
	expect (after == before, "container byte-identical after the refused writes");
	expect (read_plain (p, kHiddenPw, 0, 512) == nestedBoot, "nested boot sector intact");
	unlink (p.c_str ());
}

static void test_change_header (void)
{
	printf ("change password\n");
	std::string p = temp_path ("chg");
	if (create (p, kPw, strlen (kPw), 3 * kMiB) != VC_OK)
	{
		expect (false, "create for change test");
		return;
	}
	const std::vector<uint8_t> plain = read_plain (p, kPw, 0, 4096);
	const std::vector<uint8_t> before = slurp (p);
	const char newPw[] = "vcport-security-new-pw";

	VcChangeHeaderOptions c = {};
	c.path = p.c_str ();
	c.password = "wrong";
	c.password_len = 5;
	c.pim = 1;
	c.new_password = newPw;
	c.new_password_len = strlen (newPw);
	c.new_pim = 1;
	expect (vc_change_header (&c) == VC_ERR_PASSWORD, "change with a wrong old password refused");
	expect (slurp (p) == before, "refused change wrote nothing");

	std::string tooLong (129, 'n');
	c.password = kPw;
	c.password_len = strlen (kPw);
	c.new_password = tooLong.data ();
	c.new_password_len = tooLong.size ();
	expect (vc_change_header (&c) == VC_ERR_ARGUMENT, "129-byte new password refused");
	expect (slurp (p) == before, "refused change wrote nothing");

	c.new_password = newPw;
	c.new_password_len = strlen (newPw);
	expect (vc_change_header (&c) == VC_OK, "change with the right old password");
	const std::vector<uint8_t> after = slurp (p);
	expect (try_open (p, kPw) == VC_ERR_PASSWORD, "old password no longer opens the primary header");
	expect (try_open (p, kPw, 1) == VC_ERR_PASSWORD, "old password no longer opens the backup header");
	expect (try_open (p, newPw) == VC_OK, "new password opens the primary header");
	expect (try_open (p, newPw, 1) == VC_OK, "new password opens the backup header");
	expect (read_plain (p, newPw, 0, 4096) == plain, "data unchanged: master key kept");
	expect (after.size () == before.size ()
		&& memcmp (after.data (), before.data (), 64) != 0
		&& memcmp (after.data () + after.size () - kGroup, before.data () + before.size () - kGroup, 64) != 0,
		"both headers got a new salt");
	expect (memcmp (after.data (), after.data () + after.size () - kGroup, 64) != 0,
		"primary and backup salts differ from each other");
	expect (memcmp (after.data () + kGroup, before.data () + kGroup, after.size () - 2 * kGroup) == 0,
		"data area untouched by a password change");

	c.password = newPw;
	c.password_len = strlen (newPw);
	c.new_password = nullptr;
	c.new_password_len = 0;
	c.new_kdf = "HMAC-SHA-256";
	expect (vc_change_header (&c) == VC_OK, "change KDF only (keep password)");
	expect (try_open (p, newPw) == VC_OK && try_open (p, newPw, 1) == VC_OK, "same password opens after KDF change");
	c.new_kdf = "MD5";
	expect (vc_change_header (&c) == VC_ERR_UNSUPPORTED, "unknown new KDF refused");
	unlink (p.c_str ());
}

static void test_backup_restore (void)
{
	printf ("header backup and restore\n");
	std::string a = temp_path ("ra");
	std::string b = temp_path ("rb");
	std::string c = temp_path ("rc");
	std::string bak = temp_path ("bak");
	std::string bakB = temp_path ("bakb");
	std::string bakC = temp_path ("bakc");
	if (create (a, kPw, strlen (kPw), 3 * kMiB) != VC_OK || create (b, kPw, strlen (kPw), 3 * kMiB) != VC_OK
		|| create (c, kPw, strlen (kPw), 4 * kMiB) != VC_OK)
	{
		expect (false, "create volumes for restore test");
		return;
	}
	const std::vector<uint8_t> plainA = read_plain (a, kPw, 0, 4096);
	expect (vc_backup_headers (a.c_str (), bak.c_str (), "wrong", 5, 1, nullptr, 0) == VC_ERR_PASSWORD,
		"backup with a wrong password refused");
	expect (vc_backup_headers (a.c_str (), bak.c_str (), kPw, strlen (kPw), 1, nullptr, 0) == VC_OK, "backup A");
	expect (vc_backup_headers (b.c_str (), bakB.c_str (), kPw, strlen (kPw), 1, nullptr, 0) == VC_OK, "backup B");
	expect (vc_backup_headers (c.c_str (), bakC.c_str (), kPw, strlen (kPw), 1, nullptr, 0) == VC_OK, "backup C");
	{
		struct stat st;
		expect (stat (bak.c_str (), &st) == 0 && st.st_size == 2 * 65536, "backup file is two 64 KiB slots");
		expect (stat (bak.c_str (), &st) == 0 && (st.st_mode & 077) == 0, "backup file is private (0600)");
	}

	const std::vector<uint8_t> before = slurp (a);
	expect (vc_restore_headers (a.c_str (), bakB.c_str (), kPw, strlen (kPw), 1, nullptr, 0) == VC_ERR_FORMAT,
		"backup of another volume (same size, same password) is refused");
	expect (slurp (a) == before, "refused foreign restore wrote nothing");
	expect (read_plain (a, kPw, 0, 4096) == plainA, "A still decrypts to its own data");

	/* Primary damaged: the foreign-key check cannot run, the size check
	 * still stops a backup of a 4 MiB volume. */
	std::vector<uint8_t> damaged = before;
	for (size_t i = 0; i < 512; ++i)
		damaged[i] = 0;
	spit (a, damaged);
	expect (vc_restore_headers (a.c_str (), bakC.c_str (), kPw, strlen (kPw), 1, nullptr, 0) == VC_ERR_FORMAT,
		"backup of a bigger volume refused when the primary is damaged");
	expect (slurp (a) == damaged, "refused restore wrote nothing");
	expect (vc_restore_headers (a.c_str (), bak.c_str (), "wrong", 5, 1, nullptr, 0) == VC_ERR_PASSWORD,
		"restore with a wrong password refused");
	expect (vc_restore_headers (a.c_str (), bak.c_str (), kPw, strlen (kPw), 1, nullptr, 0) == VC_OK,
		"restore A's own backup over a damaged primary");
	expect (try_open (a, kPw) == VC_OK && read_plain (a, kPw, 0, 4096) == plainA, "A opens and reads after restore");

	spit (a, damaged);
	expect (vc_restore_headers (a.c_str (), nullptr, kPw, strlen (kPw), 1, nullptr, 0) == VC_OK,
		"restore from the embedded backup header");
	expect (try_open (a, kPw) == VC_OK && read_plain (a, kPw, 0, 4096) == plainA, "A opens after embedded restore");
	const std::vector<uint8_t> restored = slurp (a);
	expect (memcmp (restored.data (), before.data (), 64) != 0, "restored primary has a fresh salt");
	expect (memcmp (restored.data () + kGroup, before.data () + kGroup, restored.size () - 2 * kGroup) == 0,
		"restore never touched the data area");

	for (const std::string &s : { a, b, c, bak, bakB, bakC })
		unlink (s.c_str ());
}

static void test_wrap_hostile (void)
{
	printf ("file wrap, hostile input\n");
	char dir[] = "/tmp/vcport-sec-wrapdir-XXXXXX";
	if (!mkdtemp (dir))
	{
		expect (false, "mkdtemp");
		return;
	}
	std::string src = std::string (dir) + "/plain.bin";
	std::string w = std::string (dir) + "/plain.vcwrap";
	std::string out = std::string (dir) + "/out";
	mkdir (out.c_str (), 0700);
	std::vector<uint8_t> body (200000);
	for (size_t i = 0; i < body.size (); ++i)
		body[i] = (uint8_t) (i * 131 + 7);
	spit (src, body);
	expect (vc_wrap_file (src.c_str (), w.c_str (), kPw, strlen (kPw), "report.pdf") == VC_OK, "wrap");
	{
		struct stat st;
		expect (stat (w.c_str (), &st) == 0 && (st.st_mode & 077) == 0, "wrap file is private (0600)");
	}
	const std::vector<uint8_t> good = slurp (w);
	auto out_empty = [&] () {
		std::string cmd = "ls -A '" + out + "' | wc -l";
		FILE *pp = popen (cmd.c_str (), "r");
		int n = -1;
		if (pp)
		{
			if (fscanf (pp, "%d", &n) != 1)
				n = -1;
			pclose (pp);
		}
		return n == 0;
	};
	char path[1024];
	expect (vc_unwrap_file (w.c_str (), out.c_str (), "wrong", 5, path, sizeof (path)) == VC_ERR_PASSWORD,
		"wrong password refused");
	expect (out_empty (), "wrong password leaves no file");

	const size_t n = good.size ();
	struct Spot { size_t at; const char *what; } spots[] = {
		{ 0, "magic" }, { 4, "version" }, { 7, "reserved byte" }, { 8, "memory cost" }, { 12, "time cost" },
		{ 16, "lanes" }, { 20, "salt" }, { 52, "IV" }, { 68, "payload length" }, { 76, "name length" },
		{ 78, "name" }, { 100, "body start" }, { n / 2, "body middle" }, { n - 33, "last body byte" },
		{ n - 32, "MAC first byte" }, { n - 1, "MAC last byte" },
	};
	for (const Spot &s : spots)
	{
		std::vector<uint8_t> d = good;
		d[s.at] ^= 0x04;
		spit (w, d);
		int rc = vc_unwrap_file (w.c_str (), out.c_str (), kPw, strlen (kPw), path, sizeof (path));
		char msg[128];
		snprintf (msg, sizeof (msg), "flipped %s: refused and nothing written", s.what);
		expect (rc != VC_OK && out_empty () && path[0] == 0, msg);
	}
	{
		std::vector<uint8_t> d (good.begin (), good.end () - 1);
		spit (w, d);
		expect (vc_unwrap_file (w.c_str (), out.c_str (), kPw, strlen (kPw), path, sizeof (path)) == VC_ERR_FORMAT
			&& out_empty (), "truncated by one byte: refused");
		d = good;
		d.push_back (0);
		spit (w, d);
		expect (vc_unwrap_file (w.c_str (), out.c_str (), kPw, strlen (kPw), path, sizeof (path)) == VC_ERR_FORMAT
			&& out_empty (), "one byte appended: refused");
		d = good;
		d[8] = 0x00; d[9] = 0x00; d[10] = 0x10; d[11] = 0x00; /* 1 GiB memory cost */
		spit (w, d);
		expect (vc_unwrap_file (w.c_str (), out.c_str (), kPw, strlen (kPw), path, sizeof (path)) == VC_ERR_FORMAT
			&& out_empty (), "hostile 1 GiB Argon2 memory cost refused before any KDF");
		spit (w, std::vector<uint8_t> (good.begin (), good.begin () + 40));
		expect (vc_unwrap_file (w.c_str (), out.c_str (), kPw, strlen (kPw), path, sizeof (path)) == VC_ERR_FORMAT
			&& out_empty (), "short file refused");
	}
	spit (w, good);
	expect (vc_unwrap_file (w.c_str (), out.c_str (), kPw, strlen (kPw), path, sizeof (path)) == VC_OK,
		"untouched wrap still opens");
	expect (std::string (path) == out + "/report.pdf", "restored under its original name");
	expect (slurp (path) == body, "restored bytes match");
	{
		struct stat st;
		expect (stat (path, &st) == 0 && (st.st_mode & 077) == 0, "restored file is private (0600)");
	}
	unlink (path);

	/* A failed wrap must not leave a truncated .vcwrap or replace a good one. */
	std::string missingDir = std::string (dir) + "/nope/x.vcwrap";
	expect (vc_wrap_file (src.c_str (), missingDir.c_str (), kPw, strlen (kPw), "a") == VC_ERR_IO,
		"wrap into a missing folder fails");
	expect (vc_wrap_file (dir, w.c_str (), kPw, strlen (kPw), "a") == VC_ERR_IO, "wrapping a folder fails");
	expect (slurp (w) == good, "failed wraps left the earlier wrap byte-identical");
	std::string ls = std::string ("ls -A '") + dir + "' | grep -c partial";
	FILE *pp = popen (ls.c_str (), "r");
	int partials = -1;
	if (pp)
	{
		if (fscanf (pp, "%d", &partials) != 1)
			partials = -1;
		pclose (pp);
	}
	expect (partials == 0, "no temp files left behind");

	/* Hostile names inside an authentic wrap (made with the right password). */
	const char *names[] = { "../../escape", "..", "a/b\\c", "/etc/passwd" };
	for (const char *nm : names)
	{
		expect (vc_wrap_file (src.c_str (), w.c_str (), kPw, strlen (kPw), nm) == VC_OK, "wrap with a hostile name");
		int rc = vc_unwrap_file (w.c_str (), out.c_str (), kPw, strlen (kPw), path, sizeof (path));
		const char *slash = strrchr (path, '/');
		bool inside = rc == VC_OK && strncmp (path, out.c_str (), out.size ()) == 0
			&& slash == path + out.size () && strcmp (slash + 1, "..") != 0 && strcmp (slash + 1, ".") != 0;
		char msg[128];
		snprintf (msg, sizeof (msg), "name '%s' restored inside the target folder", nm);
		expect (inside, msg);
		if (rc == VC_OK)
			unlink (path);
	}
	unlink (src.c_str ());
	unlink (w.c_str ());
	rmdir (out.c_str ());
	rmdir (dir);
}

static void test_generators (void)
{
	printf ("password and keyfile generators\n");
	std::set<std::string> seen;
	bool ok = true, classes = true;
	const char *alpha = "ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz23456789!@#$%^&*-_=+";
	for (int i = 0; i < 3000; ++i)
	{
		int len = 16 + i % 49;
		char buf[80];
		int n = vc_generate_password (buf, sizeof (buf), len);
		if (n != len || strlen (buf) != (size_t) len)
			ok = false;
		bool up = false, lo = false, dg = false, sy = false;
		for (int k = 0; k < len; ++k)
		{
			char ch = buf[k];
			if (!strchr (alpha, ch))
				ok = false;
			up |= ch >= 'A' && ch <= 'Z';
			lo |= ch >= 'a' && ch <= 'z';
			dg |= ch >= '0' && ch <= '9';
			sy |= strchr ("!@#$%^&*-_=+", ch) != nullptr;
		}
		classes &= up && lo && dg && sy;
		seen.insert (buf);
	}
	expect (ok, "3000 passwords: right length, only the published alphabet");
	expect (classes, "every password has upper, lower, digit and symbol");
	expect (seen.size () == 3000, "no repeats in 3000 passwords");
	char small[8];
	expect (vc_generate_password (small, sizeof (small), 16) == VC_ERR_ARGUMENT, "too-small buffer refused");
	char big[80];
	expect (vc_generate_password (big, sizeof (big), 15) == VC_ERR_ARGUMENT, "under 16 characters refused");
	expect (vc_generate_password (big, sizeof (big), 65) == VC_ERR_ARGUMENT, "over 64 characters refused");

	std::string k1 = temp_path ("kf1"), k2 = temp_path ("kf2");
	expect (vc_generate_keyfile (k1.c_str (), 63) == VC_ERR_ARGUMENT, "keyfile under 64 bytes refused");
	expect (vc_generate_keyfile (k1.c_str (), 1024 * 1024 + 1) == VC_ERR_ARGUMENT, "keyfile over 1 MiB refused");
	expect (vc_generate_keyfile (k1.c_str (), 64) == VC_OK && vc_generate_keyfile (k2.c_str (), 64) == VC_OK,
		"two 64-byte keyfiles");
	std::vector<uint8_t> a = slurp (k1), b = slurp (k2);
	expect (a.size () == 64 && b.size () == 64 && a != b, "keyfiles are 64 bytes and differ");
	struct stat st;
	expect (stat (k1.c_str (), &st) == 0 && (st.st_mode & 077) == 0, "keyfile is private (0600)");
	unlink (k1.c_str ());
	unlink (k2.c_str ());

	unsigned char z[33];
	memset (z, 0xFF, sizeof (z));
	vc_secure_wipe (z, 32);
	bool zero = true;
	for (int i = 0; i < 32; ++i)
		zero &= z[i] == 0;
	expect (zero && z[32] == 0xFF, "vc_secure_wipe zeroes exactly the range");
}

static void test_self_tests (void)
{
	printf ("official self-tests\n");
	expect (vc_test_vectors () == VC_OK, "VeraCrypt cipher/XTS/KDF test vectors pass");
	expect (vc_auto_test () == VC_OK, "VeraCrypt auto self-test (ciphers, CRC-32, Argon2id) passes");
}

int main (void)
{
	vc_runtime_prepare ();
	test_self_tests ();
	test_password_rules ();
	test_create_limits ();
	test_header_tamper ();
	test_bounds_and_readonly ();
	test_hidden_protection ();
	test_change_header ();
	test_backup_restore ();
	test_wrap_hostile ();
	test_generators ();
	printf ("%d passed, %d failed\n", gPass, gFail);
	if (gFail)
	{
		printf ("SECURITY TESTS FAILED\n");
		return 1;
	}
	printf ("SECURITY TESTS PASSED\n");
	return 0;
}

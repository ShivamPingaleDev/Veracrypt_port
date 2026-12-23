/*
 Copyright (c) 2026 VC Port contributors
 Governed by the Apache License 2.0 the full text of which is
 contained in the file License.txt included in VeraCrypt binary and source
 code distribution packages.
*/
/* Every cipher through every header change, with the file inside compared
 * each time, then header changes killed part-way.
 *
 *   vc_header_matrix_test [work-dir]
 *
 * The kill test stops the process, not the phone. It proves the order of the
 * writes, not what a drive keeps when power is lost. */
#include "vc_mobile.h"
#include "vc_test_faults.h"

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

static int gFail = 0;
static int gChecks = 0;

static bool expect (bool ok, const std::string &msg)
{
	++gChecks;
	if (!ok)
	{
		printf (" FAIL %s\n", msg.c_str ());
		gFail = 1;
	}
	return ok;
}

struct Key
{
	std::string pw;
	int pim;
	std::vector<const char *> keyfiles;
};

static VcVolume *Open (const std::string &path, const Key &k, int backup, int readOnly, int *err)
{
	VcOpenOptions o = {};
	o.path = path.c_str ();
	o.password = k.pw.c_str ();
	o.password_len = k.pw.size ();
	o.pim = k.pim;
	o.keyfiles = k.keyfiles.data ();
	o.keyfile_count = k.keyfiles.size ();
	o.use_backup_header = backup;
	o.read_only = readOnly;
	*err = 0;
	return vc_open (&o, err);
}

static std::vector<unsigned char> Pattern ()
{
	std::vector<unsigned char> v (300 * 1024 + 7);
	unsigned x = 2463534242u;
	for (unsigned char &b : v)
	{
		x ^= x << 13; x ^= x >> 17; x ^= x << 5;
		b = (unsigned char) x;
	}
	return v;
}

static const std::vector<unsigned char> kData = Pattern ();

/* Opens with this key through this header, and the stored file is unchanged. */
static bool Intact (const std::string &path, const Key &k, int backup)
{
	int err = 0;
	VcVolume *v = Open (path, k, backup, 1, &err);
	if (!v)
		return false;
	std::vector<unsigned char> got (kData.size () + 16);
	size_t n = 0;
	const int rc = vc_read_file (v, "/DATA.BIN", got.data (), got.size (), &n);
	vc_close (v);
	return rc == VC_OK && n == kData.size () && memcmp (got.data (), kData.data (), n) == 0;
}

static bool Refused (const std::string &path, const Key &k)
{
	for (int backup = 0; backup < 2; ++backup)
	{
		int err = 0;
		VcVolume *v = Open (path, k, backup, 1, &err);
		if (v)
			vc_close (v);
		if (v || err != VC_ERR_PASSWORD)
			return false;
	}
	return true;
}

static int Change (const std::string &path, const Key &from, const Key &to, const char *kdf)
{
	VcChangeHeaderOptions c = {};
	c.path = path.c_str ();
	c.password = from.pw.c_str ();
	c.password_len = from.pw.size ();
	c.pim = from.pim;
	c.keyfiles = from.keyfiles.data ();
	c.keyfile_count = from.keyfiles.size ();
	c.new_password = to.pw.c_str ();
	c.new_password_len = to.pw.size ();
	c.new_pim = to.pim;
	c.new_kdf = kdf;
	c.new_keyfiles = to.keyfiles.data ();
	c.new_keyfile_count = to.keyfiles.size ();
	return vc_change_header (&c);
}

static bool Create (const std::string &path, const Key &k, const char *cipher, const std::string &src)
{
	unlink (path.c_str ());
	VcCreateOptions o = {};
	o.path = path.c_str ();
	o.password = k.pw.c_str ();
	o.password_len = k.pw.size ();
	o.pim = k.pim;
	o.size_bytes = 4ull << 20;
	o.cipher = cipher;
	o.kdf = "HMAC-SHA-512";
	o.filesystem = "FAT";
	if (vc_create_volume (&o) != VC_OK)
		return false;
	int err = 0;
	VcVolume *v = Open (path, k, 0, 0, &err);
	if (!v)
		return false;
	const int rc = vc_import_file (v, "/", src.c_str (), "DATA.BIN");
	const int fl = vc_flush_volume (v);
	vc_close (v);
	return rc == VC_OK && fl == VC_OK;
}

static bool SameCipher (const std::string &path, const Key &k, const char *cipher, const char *kdf)
{
	int err = 0;
	VcVolume *v = Open (path, k, 0, 1, &err);
	if (!v)
		return false;
	char info[512] = "";
	const int rc = vc_volume_info (v, info, sizeof (info));
	vc_close (v);
	return rc == VC_OK && strstr (info, cipher) && strstr (info, kdf);
}

static void Matrix (const std::string &dir, const std::string &src, const std::string &kf)
{
	static const char *ciphers[] = {
		"AES", "Serpent", "Twofish", "Camellia", "Kuznyechik",
		"AES(Twofish)", "AES(Twofish(Serpent))", "Camellia(Kuznyechik)", "Camellia(Serpent)",
		"Kuznyechik(AES)", "Kuznyechik(Serpent(Camellia))", "Kuznyechik(Twofish)",
		"Serpent(AES)", "Serpent(Twofish(AES))", "Twofish(Serpent)"
	};
	static const char *kdfs[] = {
		"HMAC-SHA-256", "HMAC-BLAKE2s-256", "HMAC-Whirlpool", "HMAC-Streebog", "HMAC-SHA-512"
	};
	const std::string vol = dir + "/matrix.hc", bak = dir + "/matrix.bak";
	for (size_t i = 0; i < sizeof (ciphers) / sizeof (ciphers[0]); ++i)
	{
		const char *c = ciphers[i];
		const std::string n = std::string (c) + ": ";
		const Key first = { "matrix-first", 1, {} };
		const Key second = { "matrix-second", 2, {} };
		const Key withFile = { "matrix-second", 2, { kf.c_str () } };
		if (!expect (Create (vol, first, c, src), n + "create and store a file"))
			continue;
		expect (vc_backup_headers (vol.c_str (), bak.c_str (), first.pw.c_str (), first.pw.size (),
			first.pim, nullptr, 0) == VC_OK, n + "back up header");

		expect (Change (vol, first, second, nullptr) == VC_OK, n + "change password and PIM");
		expect (Refused (vol, first), n + "old password refused by both headers");
		expect (Intact (vol, second, 0) && Intact (vol, second, 1), n + "file intact through both headers");

		const char *kdf = kdfs[i % (sizeof (kdfs) / sizeof (kdfs[0]))];
		expect (Change (vol, second, second, kdf) == VC_OK, n + "change key derivation to " + kdf);
		expect (Intact (vol, second, 0) && Intact (vol, second, 1), n + "file intact after key derivation change");
		expect (SameCipher (vol, second, c, kdf), n + "cipher kept, key derivation switched");

		expect (Change (vol, second, withFile, nullptr) == VC_OK, n + "add keyfile");
		expect (Refused (vol, second), n + "refused without the keyfile");
		expect (Intact (vol, withFile, 0) && Intact (vol, withFile, 1), n + "file intact with the keyfile");
		expect (Change (vol, withFile, second, nullptr) == VC_OK, n + "remove keyfile");
		expect (Intact (vol, second, 0) && Intact (vol, second, 1), n + "file intact after removing it");

		expect (Change (vol, first, second, nullptr) == VC_ERR_PASSWORD, n + "wrong password changes nothing");
		expect (Intact (vol, second, 0) && Intact (vol, second, 1), n + "file intact after the refused change");

		expect (vc_restore_headers (vol.c_str (), bak.c_str (), first.pw.c_str (), first.pw.size (),
			first.pim, nullptr, 0) == VC_OK, n + "restore header backup");
		expect (Intact (vol, first, 0) && Intact (vol, first, 1), n + "file intact with the first password");
		expect (Refused (vol, second), n + "later password refused after restore");
		printf ("  done %s\n", c);
	}
	unlink (vol.c_str ());
	unlink (bak.c_str ());
}

static const Key kA = { "kill-a", 1, {} };
static const Key kB = { "kill-b", 1, {} };

/* Killed at every point of the header write, and once per point the volume
 * must still open with the file intact, and be repairable to two good
 * headers. */
static void KillTest (const char *self, const std::string &dir, const std::string &src)
{
	static const struct
	{
		const char *when;
		bool a0, a1, b0, b1; /* old key primary/backup, new key primary/backup */
	} points[] = {
		{ "before anything is written", true, true, false, false },
		{ "part-way through the backup header", true, false, false, false },
		{ "between the two headers", true, false, false, true },
		{ "part-way through the main header", false, false, false, true },
		{ "after both headers", false, false, true, true },
	};
	const std::string vol = dir + "/kill.hc";
	for (int p = 0; p < 5; ++p)
	{
		const std::string n = std::string ("killed ") + points[p].when + ": ";
		if (!expect (Create (vol, kA, "AES(Twofish(Serpent))", src), n + "create and store a file"))
			return;
		const pid_t pid = fork ();
		if (pid == 0)
		{
			execl (self, self, "--die", std::to_string (p).c_str (), vol.c_str (), (char *) nullptr);
			_exit (127);
		}
		int st = 0;
		if (!expect (pid > 0 && waitpid (pid, &st, 0) == pid && WIFSIGNALED (st) && WTERMSIG (st) == SIGKILL,
			n + "the process really died there"))
			return;
		expect (Intact (vol, kA, 0) == points[p].a0 && Intact (vol, kA, 1) == points[p].a1
			&& Intact (vol, kB, 0) == points[p].b0 && Intact (vol, kB, 1) == points[p].b1,
			n + "exactly the expected headers open, file intact");
		/* Repair the way a person would. */
		const Key *k = &kA;
		if (points[p].a0)
			expect (Change (vol, kA, kA, nullptr) == VC_OK, n + "rewrite both headers");
		else
		{
			k = &kB;
			expect (vc_restore_headers (vol.c_str (), "", kB.pw.c_str (), kB.pw.size (), 1, nullptr, 0) == VC_OK,
				n + "restore from the embedded backup");
		}
		expect (Intact (vol, *k, 0) && Intact (vol, *k, 1), n + "both headers good after repair");
		printf ("  done killed %s\n", points[p].when);
		unlink (vol.c_str ());
	}
}

int main (int argc, char **argv)
{
	setvbuf (stdout, nullptr, _IOLBF, 0);
	if (argc == 4 && strcmp (argv[1], "--die") == 0)
	{
		vc_testing_die_in_header_write (atoi (argv[2]));
		Change (argv[3], kA, kB, nullptr);
		return 1; /* only reached if the kill point was missed */
	}
	std::string dir = argc > 1 ? argv[1] : (getenv ("TMPDIR") ? getenv ("TMPDIR") : "/tmp");
	dir += "/vcport-header-matrix-XXXXXX";
	if (!mkdtemp (&dir[0]))
	{
		perror ("mkdtemp");
		return 1;
	}
	const std::string src = dir + "/data.bin", kf = dir + "/key.bin";
	FILE *f = fopen (src.c_str (), "wb");
	expect (f && fwrite (kData.data (), 1, kData.size (), f) == kData.size (), "write source file");
	if (f)
		fclose (f);
	expect (vc_generate_keyfile (kf.c_str (), 64) == VC_OK, "generate keyfile");
	Matrix (dir, src, kf);
	KillTest (argv[0], dir, src);
	unlink (src.c_str ());
	unlink (kf.c_str ());
	rmdir (dir.c_str ());
	printf ("%s: %d checks\n", gFail ? "FAILED" : "PASSED", gChecks);
	return gFail;
}

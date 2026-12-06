/*
 Copyright (c) 2026 Shivam Mangesh Pingale. All rights reserved.

 Governed by the Apache License 2.0 the full text of which is
 contained in the file License.txt included in VeraCrypt binary and source
 code distribution packages.
*/
/* Builds FAT and exFAT volumes with VC Port's own code, writes emoji, long
 * and nested names, renames and deletes, then dumps each decrypted
 * filesystem to <outdir>/plain-FAT.img and plain-exFAT.img so an independent
 * checker (fsck.fat/fsck.exfat, macOS fsck_msdos/fsck_exfat, hdiutil) can
 * judge it. The images hold only test data. */
#include "vc_mobile.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

int main (int argc, char **argv)
{
	if (argc < 2)
	{
		fprintf (stderr, "usage: %s <outdir>\n", argv[0]);
		return 2;
	}
	const std::string dir = argv[1];
	const char *pw = "vcport-fsck-check";
	vc_runtime_start ();
	for (int i = 0; i < 64; ++i)
		vc_entropy_add ("0123456789abcdef0123456789abcdef", 32);
	const std::string payload = dir + "/payload.txt";
	FILE *s = fopen (payload.c_str (), "wb");
	if (!s)
		return 3;
	fputs ("payload\n", s);
	fclose (s);
	const std::string longName = std::string (120, 'L') + "-long-name-" + std::string (80, 'x') + ".txt";
	int failed = 0;
	for (const char *fs : { "FAT", "exFAT" })
	{
		std::string path = dir + "/vol-" + fs + ".hc";
		remove (path.c_str ());
		VcCreateOptions o = {};
		o.path = path.c_str ();
		o.password = pw;
		o.password_len = strlen (pw);
		o.pim = 1;
		o.size_bytes = 32ull << 20;
		o.cipher = "AES";
		o.kdf = "HMAC-SHA-512";
		o.filesystem = fs;
		if (vc_create_volume (&o) != VC_OK)
			return 4;
		VcOpenOptions oo = {};
		oo.path = path.c_str ();
		oo.password = pw;
		oo.password_len = strlen (pw);
		oo.pim = 1;
		int err = 0;
		VcVolume *v = vc_open (&oo, &err);
		if (!v)
			return 5;
		int rc = 0;
		rc |= vc_import_file (v, "/", payload.c_str (), "\xF0\x9F\x93\xB7 holiday \xF0\x9F\x8C\xB4 \xC3\x9Cn\xC3\xAF.jpg");
		rc |= vc_import_file (v, "/", payload.c_str (), longName.c_str ());
		/* A grown folder in both shapes: /Grown has a file right behind its
		 * first cluster (FAT-chain growth), /Docs below grows contiguously. */
		rc |= vc_mkdir (v, "/", "Grown");
		rc |= vc_import_file (v, "/", payload.c_str (), "blocker.txt");
		for (int i = 0; i < 150; ++i)
		{
			char n[64];
			snprintf (n, sizeof (n), "grown file %03d with a longer name.txt", i);
			rc |= vc_import_file (v, "/Grown", payload.c_str (), n);
		}
		rc |= vc_mkdir (v, "/", "Docs");
		rc |= vc_mkdir (v, "/Docs", "Inner \xF0\x9F\x8C\x8A");
		rc |= vc_import_file (v, "/Docs/Inner \xF0\x9F\x8C\x8A", payload.c_str (), "deep \xF0\x9F\xA6\x8A.txt");
		for (int i = 0; i < 40; ++i)
		{
			char n[32];
			snprintf (n, sizeof (n), "f%02d.txt", i);
			rc |= vc_import_file (v, "/Docs", payload.c_str (), n);
		}
		rc |= vc_rename (v, "/Docs/f00.txt", "renamed \xF0\x9F\x90\xB1.txt");
		rc |= vc_delete_file (v, "/Docs/f01.txt");
		printf ("%s: operations %s\n", fs, rc == 0 ? "ok" : "FAILED");
		failed |= rc != 0;
		vc_flush_volume (v);
		const uint64_t size = vc_size (v);
		std::vector<char> buf (1 << 20);
		const std::string img = dir + "/plain-" + fs + ".img";
		FILE *f = fopen (img.c_str (), "wb");
		if (!f)
			return 6;
		for (uint64_t off = 0; off < size; off += buf.size ())
		{
			size_t n = (size_t) std::min<uint64_t> (buf.size (), size - off);
			if (vc_read (v, off, buf.data (), n) != VC_OK)
				return 7;
			fwrite (buf.data (), 1, n, f);
		}
		fclose (f);
		vc_close (v);
		remove (path.c_str ());
		printf ("%s: wrote %s\n", fs, img.c_str ());
	}
	remove (payload.c_str ());
	return failed;
}

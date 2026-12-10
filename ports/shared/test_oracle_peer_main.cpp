/*
 Copyright (c) 2026 Shivam Mangesh Pingale. All rights reserved.

 Governed by the Apache License 2.0 the full text of which is
 contained in the file License.txt included in VeraCrypt binary and source
 code distribution packages.

 Thin command-line front end to vc_mobile.h for test_oracle.py, which checks
 what this library writes against an independent implementation (OpenSSL
 via Python), and the other way round. Passwords are passed in hex so any
 byte string (emoji, 128 bytes, embedded spaces) arrives exactly.
 Exit status: 0 on VC_OK, otherwise 100 - rc (so VC_ERR_PASSWORD = 102).

   create  <path> <pwhex> <pim> <kdf> <cipher> <bytes> [fs] [keyfile] [full]
   hidden  <path> <pwhex> <hiddenpwhex> <pim> <kdf> <cipher> <bytes> <hiddenbytes>
   read    <path> <pwhex> <pim> <offset> <length> <out> [keyfile] [backup]
   write   <path> <pwhex> <pim> <offset> <in>
   change  <path> <oldhex> <newhex> <pim> <newpim> [newkdf]
   wrap    <src> <dest> <pwhex> <name>
   unwrap  <src> <dir> <pwhex>
*/

#include "vc_mobile.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

static std::string unhex (const char *h)
{
	std::string out;
	size_t n = strlen (h);
	for (size_t i = 0; i + 1 < n; i += 2)
	{
		unsigned v = 0;
		sscanf (h + i, "%2x", &v);
		out.push_back ((char) v);
	}
	return out;
}

static int finish (int rc)
{
	printf ("rc=%d\n", rc);
	return rc == VC_OK ? 0 : 100 - rc;
}

static VcVolume *open_vol (const char *path, const std::string &pw, int pim, const char *keyfile, int backup, int *err)
{
	VcOpenOptions o = {};
	o.path = path;
	o.password = pw.data ();
	o.password_len = pw.size ();
	o.pim = pim;
	o.use_backup_header = backup;
	const char *kf[1] = { keyfile };
	if (keyfile && keyfile[0])
	{
		o.keyfiles = kf;
		o.keyfile_count = 1;
	}
	return vc_open (&o, err);
}

int main (int argc, char **argv)
{
	if (argc < 2)
		return 2;
	vc_runtime_prepare ();
	std::string cmd = argv[1];
	if (cmd == "create" && argc >= 8)
	{
		std::string pw = unhex (argv[3]);
		VcCreateOptions o = {};
		o.path = argv[2];
		o.password = pw.data ();
		o.password_len = pw.size ();
		o.pim = atoi (argv[4]);
		o.kdf = argv[5];
		o.cipher = argv[6];
		o.size_bytes = strtoull (argv[7], nullptr, 10);
		o.filesystem = argc > 8 ? argv[8] : "";
		const char *kf[1] = { argc > 9 ? argv[9] : "" };
		if (kf[0][0])
		{
			o.keyfiles = kf;
			o.keyfile_count = 1;
		}
		o.full_format = argc > 10 && strcmp (argv[10], "full") == 0;
		return finish (vc_create_volume (&o));
	}
	if (cmd == "hidden" && argc >= 10)
	{
		std::string pw = unhex (argv[3]), hpw = unhex (argv[4]);
		VcCreateOptions o = {};
		o.path = argv[2];
		o.password = pw.data ();
		o.password_len = pw.size ();
		o.hidden_password = hpw.data ();
		o.hidden_password_len = hpw.size ();
		o.pim = o.hidden_pim = atoi (argv[5]);
		o.kdf = argv[6];
		o.cipher = argv[7];
		o.size_bytes = strtoull (argv[8], nullptr, 10);
		o.hidden_size_bytes = strtoull (argv[9], nullptr, 10);
		o.filesystem = "FAT";
		return finish (vc_create_volume (&o));
	}
	if (cmd == "read" && argc >= 8)
	{
		std::string pw = unhex (argv[3]);
		int err = 0;
		VcVolume *v = open_vol (argv[2], pw, atoi (argv[4]), argc > 8 ? argv[8] : nullptr,
			argc > 9 && strcmp (argv[9], "backup") == 0, &err);
		if (!v)
			return finish (err ? err : VC_ERR_FORMAT);
		uint64_t off = strtoull (argv[5], nullptr, 10);
		size_t len = (size_t) strtoull (argv[6], nullptr, 10);
		std::vector<unsigned char> buf (len);
		int rc = vc_read (v, off, buf.data (), len);
		vc_close (v);
		if (rc == VC_OK)
		{
			FILE *f = fopen (argv[7], "wb");
			if (!f || fwrite (buf.data (), 1, len, f) != len)
				rc = VC_ERR_IO;
			if (f)
				fclose (f);
		}
		return finish (rc);
	}
	if (cmd == "write" && argc >= 7)
	{
		std::string pw = unhex (argv[3]);
		int err = 0;
		VcVolume *v = open_vol (argv[2], pw, atoi (argv[4]), nullptr, 0, &err);
		if (!v)
			return finish (err ? err : VC_ERR_FORMAT);
		std::vector<unsigned char> buf;
		FILE *f = fopen (argv[6], "rb");
		int c;
		while (f && (c = fgetc (f)) != EOF)
			buf.push_back ((unsigned char) c);
		if (f)
			fclose (f);
		int rc = vc_write (v, strtoull (argv[5], nullptr, 10), buf.data (), buf.size ());
		vc_close (v);
		return finish (rc);
	}
	if (cmd == "change" && argc >= 7)
	{
		std::string oldPw = unhex (argv[3]), newPw = unhex (argv[4]);
		VcChangeHeaderOptions o = {};
		o.path = argv[2];
		o.password = oldPw.data ();
		o.password_len = oldPw.size ();
		o.pim = atoi (argv[5]);
		o.new_password = newPw.data ();
		o.new_password_len = newPw.size ();
		o.new_pim = atoi (argv[6]);
		o.new_kdf = argc > 7 ? argv[7] : "";
		return finish (vc_change_header (&o));
	}
	if (cmd == "wrap" && argc >= 6)
	{
		std::string pw = unhex (argv[4]);
		return finish (vc_wrap_file (argv[2], argv[3], pw.data (), pw.size (), argv[5]));
	}
	if (cmd == "unwrap" && argc >= 5)
	{
		std::string pw = unhex (argv[4]);
		char out[1024];
		int rc = vc_unwrap_file (argv[2], argv[3], pw.data (), pw.size (), out, sizeof (out));
		if (rc == VC_OK)
			printf ("out=%s\n", out);
		return finish (rc);
	}
	fprintf (stderr, "bad command\n");
	return 2;
}

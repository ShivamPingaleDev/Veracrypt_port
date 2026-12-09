/*
 Copyright (c) 2026 VC Port contributors
 Governed by the Apache License 2.0 the full text of which is
 contained in the file License.txt included in VeraCrypt binary and source
 code distribution packages.
*/
/* Full-format throughput bench. Not a test: prints MiB/s.
 * usage: vc_format_bench <dir> <MiB> [cipher ...] */
#include "vc_mobile.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unistd.h>

static double now_s (void)
{
	return std::chrono::duration<double> (std::chrono::steady_clock::now ().time_since_epoch ()).count ();
}

static double create_once (const std::string &path, unsigned long long mib, const char *cipher, int full)
{
	unlink (path.c_str ());
	VcCreateOptions o = {};
	o.path = path.c_str ();
	o.password = "format-bench-password";
	o.password_len = strlen (o.password);
	o.pim = 1; /* small PIM keeps the KDF out of the number */
	o.size_bytes = mib << 20;
	o.cipher = cipher;
	o.kdf = "HMAC-SHA-512";
	o.full_format = full;
	double t = now_s ();
	int rc = vc_create_volume (&o);
	double dt = now_s () - t;
	if (rc != VC_OK)
	{
		fprintf (stderr, "create %s full=%d failed: %d\n", cipher, full, rc);
		exit (1);
	}
	return dt;
}

int main (int argc, char **argv)
{
	if (argc < 3)
	{
		fprintf (stderr, "usage: %s <dir> <MiB> [cipher ...]\n", argv[0]);
		return 2;
	}
	std::string path = std::string (argv[1]) + "/vcport-format-bench.hc";
	unsigned long long mib = strtoull (argv[2], nullptr, 10);
	const char *defaults[] = { "AES", "Serpent", "AES(Twofish(Serpent))" };
	const char *const *ciphers = argc > 3 ? (const char *const *) argv + 3 : defaults;
	int n = argc > 3 ? argc - 3 : 3;
	vc_runtime_prepare ();
	/* The first create runs the one-time algorithm self-test; keep it out. */
	create_once (path, 2, ciphers[0], 0);
	for (int i = 0; i < n; ++i)
	{
		/* Best of three: the fill is what changes, the rest is noise. */
		double q = 1e9, f = 1e9;
		for (int r = 0; r < 3; ++r)
		{
			q = std::min (q, create_once (path, mib, ciphers[i], 0));
			f = std::min (f, create_once (path, mib, ciphers[i], 1));
		}
		double fill = f - q;
		printf ("%-24s %6llu MiB  quick %.2fs  full %.2fs  fill %.2fs = %.0f MiB/s\n",
			ciphers[i], mib, q, f, fill, fill > 0 ? mib / fill : 0.0);
		fflush (stdout);
	}
	unlink (path.c_str ());
	return 0;
}

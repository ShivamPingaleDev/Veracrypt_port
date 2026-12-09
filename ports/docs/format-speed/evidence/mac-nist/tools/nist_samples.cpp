/* Scratch: makes NIST SP 800-22 input samples from VC Port volumes.
 *  zero <cipher> <workdir> <out>   ciphertext of an all-zero file (12.5 MB)
 *  free <workdir> <raw_out> <plain_out>  free space of a full-format AES volume
 *  hdr <workdir> <out> <seconds>    first 512 B + hidden slot 512 B of fresh volumes */
#include "vc_mobile.h"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

static const char *PW = "nist-sample-pw";
static const size_t N = 12500000;

static int mk (const std::string &p, const char *cipher, unsigned long long bytes, int full, int pim = 0)
{
	remove (p.c_str ());
	VcCreateOptions o = {};
	o.path = p.c_str ();
	o.password = PW;
	o.password_len = strlen (PW);
	o.size_bytes = bytes;
	o.cipher = cipher;
	o.kdf = "HMAC-SHA-512";
	o.filesystem = "FAT";
	o.full_format = full;
	o.pim = pim;
	return vc_create_volume (&o);
}

static VcVolume *op (const std::string &p)
{
	VcOpenOptions o = {};
	o.path = p.c_str ();
	o.password = PW;
	o.password_len = strlen (PW);
	int e = 0;
	return vc_open (&o, &e);
}

static std::vector<uint8_t> slurp (const std::string &p)
{
	FILE *f = fopen (p.c_str (), "rb");
	std::vector<uint8_t> v;
	fseek (f, 0, SEEK_END);
	v.resize (ftell (f));
	fseek (f, 0, SEEK_SET);
	fread (v.data (), 1, v.size (), f);
	fclose (f);
	return v;
}

static void put (const std::string &p, const uint8_t *d, size_t n)
{
	FILE *f = fopen (p.c_str (), "wb");
	fwrite (d, 1, n, f);
	fclose (f);
}

static std::vector<uint8_t> plain (VcVolume *v)
{
	std::vector<uint8_t> b (vc_size (v));
	for (size_t off = 0; off < b.size (); off += 1 << 20)
		if (vc_read (v, off, b.data () + off, std::min<size_t> (1 << 20, b.size () - off)) != VC_OK)
			exit (3);
	return b;
}

int main (int argc, char **argv)
{
	vc_runtime_start ();
	std::string mode = argv[1];
	if (mode == "zero")
	{
		std::string w = argv[3], p = w + "/zero.hc", z = w + "/zeros.bin";
		if (mk (p, argv[2], 32ull << 20, 1) != VC_OK) return 1;
		std::vector<uint8_t> zero (13 << 20, 0);
		put (z, zero.data (), zero.size ());
		VcVolume *v = op (p);
		if (!v || vc_import_file (v, "/", z.c_str (), "ZEROS.BIN") != VC_OK) return 2;
		std::vector<uint8_t> pl = plain (v);
		vc_close (v);
		/* longest run of all-zero 512-byte sectors = the file's clusters */
		size_t best = 0, bestStart = 0, cur = 0, curStart = 0;
		static const uint8_t zs[512] = { 0 };
		for (size_t s = 0; s < pl.size (); s += 512)
		{
			if (!memcmp (pl.data () + s, zs, 512)) { if (!cur) curStart = s; cur += 512; if (cur > best) { best = cur; bestStart = curStart; } }
			else cur = 0;
		}
		fprintf (stderr, "zero run: %zu bytes at plain offset %zu\n", best, bestStart);
		if (best < N) return 4;
		std::vector<uint8_t> raw = slurp (p);
		put (argv[4], raw.data () + 131072 + bestStart, N);
		return 0;
	}
	if (mode == "free")
	{
		std::string w = argv[2], p = w + "/free.hc";
		if (mk (p, "AES", 32ull << 20, 1) != VC_OK) return 1;
		VcVolume *v = op (p);
		if (!v) return 2;
		std::vector<uint8_t> pl = plain (v);
		vc_close (v);
		size_t start = ((pl.size () - N) / 512) * 512;
		fprintf (stderr, "data area %zu, sample from plain offset %zu\n", pl.size (), start);
		std::vector<uint8_t> raw = slurp (p);
		put (argv[3], raw.data () + 131072 + start, N);
		put (argv[4], pl.data () + start, N);
		return 0;
	}
	if (mode == "hdr")
	{
		std::string w = argv[2], p = w + "/h.hc";
		FILE *out = fopen (argv[3], "wb");
		int secs = atoi (argv[4]), n = 0, pim = argc > 5 ? atoi (argv[5]) : 0, maxn = argc > 6 ? atoi (argv[6]) : 1 << 30;
		auto t0 = std::chrono::steady_clock::now ();
		while (std::chrono::steady_clock::now () - t0 < std::chrono::seconds (secs) && n < maxn)
		{
			if (mk (p, "AES", 2ull << 20, 0, pim) != VC_OK) return 1;
			FILE *f = fopen (p.c_str (), "rb");
			uint8_t b[1024];
			fread (b, 1, 512, f);
			fseek (f, 65536, SEEK_SET);
			fread (b + 512, 1, 512, f);
			fclose (f);
			fwrite (b, 1, 1024, out);
			++n;
		}
		fclose (out);
		remove (p.c_str ());
		fprintf (stderr, "hdr: %d volumes\n", n);
		return 0;
	}
	return 9;
}

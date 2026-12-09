/* Scratch tool (not part of the repo): makes VC Port volumes with the PR's
 * library and dumps each decrypted data area, so an independent analyzer
 * can check headers against the VeraCrypt format and measure ciphertext.
 * usage: vc_crypt_gen <outdir> */
#include "vc_mobile.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

static const char *PW = "crypt-analysis-pw";

static int mk (const std::string &path, const char *cipher, const char *kdf, int pim,
	unsigned long long mib, const char *fs, int full, unsigned long long hiddenMib = 0)
{
	VcCreateOptions o = {};
	o.path = path.c_str ();
	o.password = PW;
	o.password_len = strlen (PW);
	o.pim = pim;
	o.size_bytes = mib << 20;
	o.cipher = cipher;
	o.kdf = kdf;
	o.filesystem = fs;
	o.full_format = full;
	if (hiddenMib)
	{
		o.hidden_size_bytes = hiddenMib << 20;
		o.hidden_password = "crypt-analysis-hidden";
		o.hidden_password_len = strlen (o.hidden_password);
	}
	int rc = vc_create_volume (&o);
	fprintf (stderr, "create %-28s %-22s %-18s pim=%d %s full=%d hidden=%llu -> %d\n",
		path.substr (path.rfind ('/') + 1).c_str (), cipher, kdf, pim, fs, full, hiddenMib, rc);
	return rc;
}

static VcVolume *op (const std::string &path, int pim)
{
	VcOpenOptions o = {};
	o.path = path.c_str ();
	o.password = PW;
	o.password_len = strlen (PW);
	o.pim = pim;
	int err = 0;
	VcVolume *v = vc_open (&o, &err);
	if (!v)
		fprintf (stderr, "open %s failed %d\n", path.c_str (), err);
	return v;
}

static int dump_plain (const std::string &path, int pim, const std::string &out)
{
	VcVolume *v = op (path, pim);
	if (!v)
		return 1;
	uint64_t sz = vc_size (v);
	FILE *f = fopen (out.c_str (), "wb");
	std::vector<uint8_t> b (1 << 20);
	for (uint64_t off = 0; off < sz; off += b.size ())
	{
		size_t n = (size_t) std::min<uint64_t> (b.size (), sz - off);
		if (vc_read (v, off, b.data (), n) != VC_OK)
		{
			fprintf (stderr, "read fail\n");
			return 1;
		}
		fwrite (b.data (), 1, n, f);
	}
	fclose (f);
	vc_close (v);
	return 0;
}

int main (int argc, char **argv)
{
	if (argc < 2)
		return 2;
	std::string d = argv[1];
	vc_runtime_start ();
	int bad = 0;
	struct C { const char *name, *cipher, *kdf; int pim; unsigned long long mib; const char *fs; int full; unsigned long long hid; };
	const C cs[] = {
		{ "aes-sha512-full-fat",   "AES", "HMAC-SHA-512", 0, 32, "FAT", 1, 0 },
		{ "aes-sha512-full-fat-2", "AES", "HMAC-SHA-512", 0, 32, "FAT", 1, 0 },
		{ "aes-sha256-full-exfat", "AES", "HMAC-SHA-256", 0, 64, "exFAT", 1, 0 },
		{ "aes-sha512-quick-fat",  "AES", "HMAC-SHA-512", 0, 32, "FAT", 0, 0 },
		{ "serpent-sha512-full",   "Serpent", "HMAC-SHA-512", 0, 32, "FAT", 1, 0 },
		{ "twofish-sha512-full",   "Twofish", "HMAC-SHA-512", 0, 32, "FAT", 1, 0 },
		{ "cascade-whirl-full",    "AES(Twofish(Serpent))", "HMAC-Whirlpool", 0, 32, "FAT", 1, 0 },
		{ "aes-sha512-pim7-full",  "AES", "HMAC-SHA-512", 7, 32, "FAT", 1, 0 },
		{ "aes-sha512-hidden-full","AES", "HMAC-SHA-512", 0, 48, "FAT", 1, 16 },
	};
	for (const C &c : cs)
	{
		std::string p = d + "/" + c.name + ".hc";
		remove (p.c_str ());
		if (mk (p, c.cipher, c.kdf, c.pim, c.mib, c.fs, c.full, c.hid) != VC_OK) { ++bad; continue; }
		if (dump_plain (p, c.pim, d + "/" + c.name + ".plain") != 0) ++bad;
	}
	/* Identical-plaintext test: a 2 MiB file of zeros written into a
	 * full-format volume. XTS must give every sector different ciphertext. */
	{
		std::string p = d + "/aes-sha512-full-fat.hc";
		std::string z = d + "/zeros.bin";
		FILE *f = fopen (z.c_str (), "wb");
		std::vector<uint8_t> zero (2 << 20, 0);
		fwrite (zero.data (), 1, zero.size (), f);
		fclose (f);
		VcVolume *v = op (p, 0);
		if (!v || vc_import_file (v, "/", z.c_str (), "ZEROS.BIN") != VC_OK) ++bad;
		if (v) vc_close (v);
		if (dump_plain (p, 0, d + "/aes-sha512-full-fat.after.plain") != 0) ++bad;
	}
	printf ("%s\n", bad ? "GEN FAILED" : "GEN OK");
	return bad ? 1 : 0;
}

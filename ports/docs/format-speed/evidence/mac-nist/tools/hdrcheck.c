/* Independent VeraCrypt header check (CommonCrypto + zlib, no VC code).
 * usage: hdrcheck <vol> <sha512|sha256> <pim> <password> [hiddenpw] */
#include <CommonCrypto/CommonCrypto.h>
#include <CommonCrypto/CommonKeyDerivation.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

static void aes_ecb (const unsigned char *k, int enc, const unsigned char *in, unsigned char *out)
{
	size_t n;
	CCCrypt (enc ? kCCEncrypt : kCCDecrypt, kCCAlgorithmAES, kCCOptionECBMode, k, 32, NULL, in, 16, out, 16, &n);
}

static void xts_dec (const unsigned char *k1, const unsigned char *k2, const unsigned char *in, unsigned char *out, size_t len)
{
	unsigned char t[16] = { 0 }, tw[16];
	aes_ecb (k2, 1, t, tw); /* data unit 0 */
	for (size_t b = 0; b < len; b += 16)
	{
		unsigned char x[16];
		for (int i = 0; i < 16; i++) x[i] = in[b + i] ^ tw[i];
		aes_ecb (k1, 0, x, out + b);
		for (int i = 0; i < 16; i++) out[b + i] ^= tw[i];
		int c = 0;
		for (int i = 0; i < 16; i++) { int nc = tw[i] >> 7; tw[i] = (unsigned char) ((tw[i] << 1) | c); c = nc; }
		if (c) tw[0] ^= 0x87;
	}
}

static unsigned be32 (const unsigned char *p) { return ((unsigned) p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3]; }

/* returns 1 if ok; fills salt + master key */
static int check (const char *label, const unsigned char *raw, const char *prf, int pim, const char *pw, unsigned char *mk)
{
	unsigned iters = pim ? 15000 + pim * 1000 : 500000;
	unsigned char dk[64], h[448];
	CCKeyDerivationPBKDF (kCCPBKDF2, pw, strlen (pw), raw, 64,
		strcmp (prf, "sha256") ? kCCPRFHmacAlgSHA512 : kCCPRFHmacAlgSHA256, iters, dk, 64);
	xts_dec (dk, dk + 32, raw + 64, h, 448);
	int magic = !memcmp (h, "VERA", 4);
	int kcrc = be32 (h + 8) == (unsigned) crc32 (0, h + 192, 256);
	int hcrc = be32 (h + 188) == (unsigned) crc32 (0, h, 188);
	int ok = magic && kcrc && hcrc;
	printf ("  %-4s %-22s decrypts: magic=%d keycrc=%d hdrcrc=%d\n", ok ? "ok" : "FAIL", label, magic, kcrc, hcrc);
	memcpy (mk, h + 192, 64);
	return ok;
}

int main (int argc, char **argv)
{
	FILE *f = fopen (argv[1], "rb");
	fseek (f, 0, SEEK_END);
	long sz = ftell (f);
	unsigned char *v = malloc (sz);
	fseek (f, 0, SEEK_SET);
	fread (v, 1, sz, f);
	fclose (f);
	int pim = atoi (argv[3]), bad = 0;
	const unsigned char *first = v, *last = v + sz - 131072;
	int same = !memcmp (first, last, 131072);
	printf ("%s\n  %-4s last 128 KiB != first 128 KiB\n", argv[1], same ? "FAIL" : "ok");
	bad += same;
	unsigned char m1[64], m2[64];
	bad += !check ("primary header", first, argv[2], pim, argv[4], m1);
	bad += !check ("backup header", last, argv[2], pim, argv[4], m2);
	int sd = memcmp (first, last, 64) != 0, mkeq = !memcmp (m1, m2, 64);
	printf ("  %-4s backup salt differs from primary salt\n  %-4s backup has same master key\n", sd ? "ok" : "FAIL", mkeq ? "ok" : "FAIL");
	bad += !sd + !mkeq;
	int hs = memcmp (first + 65536, last + 65536, 512) != 0;
	printf ("  %-4s hidden-header slot (65536) differs from backup hidden slot\n", hs ? "ok" : "FAIL");
	bad += !hs;
	if (argc > 5)
	{
		unsigned char h1[64], h2[64];
		bad += !check ("hidden primary header", first + 65536, argv[2], pim, argv[5], h1);
		bad += !check ("hidden backup header", last + 65536, argv[2], pim, argv[5], h2);
		int hsd = memcmp (first + 65536, last + 65536, 64) != 0;
		printf ("  %-4s hidden backup salt differs\n  %-4s hidden backup same master key\n  %-4s hidden key != outer key\n",
			hsd ? "ok" : "FAIL", !memcmp (h1, h2, 64) ? "ok" : "FAIL", memcmp (h1, m1, 64) ? "ok" : "FAIL");
		bad += !hsd + (memcmp (h1, h2, 64) != 0) + !memcmp (h1, m1, 64);
	}
	printf ("  => %s\n", bad ? "FAILURES" : "all ok");
	return bad != 0;
}

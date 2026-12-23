/*
 Copyright (c) 2026 Shivam Mangesh Pingale. All rights reserved.

 Host test: create a tiny AES/SHA-512 FAT volume, then open/list/export
 through vc_mobile. Password is only in this file.
*/

#include "vc_mobile.h"

#include "Volume/EncryptionAlgorithm.h"
#include "Volume/EncryptionModeXTS.h"
#include "Volume/Pkcs5Kdf.h"
#include "Volume/Volume.h"
#include "Volume/VolumeHeader.h"
#include "Volume/VolumeLayout.h"
#include "Volume/VolumePassword.h"
#include "Platform/File.h"

#include <algorithm>
#include <fcntl.h>
#include <cstdio>
#include <cstring>
#include <strings.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

using namespace VeraCrypt;

static const char *kPassword = "vcport-test-volume";
static const int kPim = 1;
static int gFail = 0;

static void expect (bool ok, const char *msg)
{
	if (ok)
	{
		printf ("  ok  %s\n", msg);
		return;
	}
	printf (" FAIL %s\n", msg);
	gFail = 1;
}

static void put16 (std::vector<uint8_t> &b, size_t off, uint16_t v)
{
	b[off] = (uint8_t) v;
	b[off + 1] = (uint8_t) (v >> 8);
}

static void put32 (std::vector<uint8_t> &b, size_t off, uint32_t v)
{
	b[off] = (uint8_t) v;
	b[off + 1] = (uint8_t) (v >> 8);
	b[off + 2] = (uint8_t) (v >> 16);
	b[off + 3] = (uint8_t) (v >> 24);
}

static void dirent (std::vector<uint8_t> &dir, size_t index, const char *name83, uint8_t attr, uint32_t cluster, uint32_t size)
{
	size_t o = index * 32;
	memset (&dir[o], ' ', 11);
	memcpy (&dir[o], name83, 11);
	dir[o + 11] = attr;
	put16 (dir, o + 20, (uint16_t) (cluster >> 16));
	put16 (dir, o + 26, (uint16_t) cluster);
	put32 (dir, o + 28, size);
}

static std::vector<uint8_t> make_fat16 ()
{
	const uint32_t bps = 512;
	const uint32_t spc = 1;
	const uint32_t reserved = 1;
	const uint32_t fats = 2;
	const uint32_t rootEnt = 16;
	const uint32_t fatSecs = 16;
	const uint32_t totalSecs = 2048;
	const uint32_t rootSecs = (rootEnt * 32) / bps;
	const uint32_t dataStart = reserved + fats * fatSecs + rootSecs;

	std::vector<uint8_t> img (totalSecs * bps, 0);
	img[0] = 0xEB;
	img[1] = 0x3C;
	img[2] = 0x90;
	memcpy (&img[3], "MSDOS5.0", 8);
	put16 (img, 11, (uint16_t) bps);
	img[13] = (uint8_t) spc;
	put16 (img, 14, (uint16_t) reserved);
	img[16] = (uint8_t) fats;
	put16 (img, 17, (uint16_t) rootEnt);
	put16 (img, 19, (uint16_t) totalSecs);
	img[21] = 0xF8;
	put16 (img, 22, (uint16_t) fatSecs);
	put16 (img, 24, 1);
	put16 (img, 26, 1);
	memcpy (&img[54], "FAT16   ", 8);

	auto fatAt = [&](uint32_t fatIndex, uint32_t cluster, uint16_t val)
	{
		size_t off = (reserved + fatIndex * fatSecs) * bps + cluster * 2;
		put16 (img, off, val);
	};
	for (uint32_t f = 0; f < fats; ++f)
	{
		fatAt (f, 0, 0xFFF8);
		fatAt (f, 1, 0xFFFF);
		fatAt (f, 2, 0xFFFF);
		fatAt (f, 3, 0xFFFF);
		fatAt (f, 4, 0xFFFF);
	}

	const char *hello = "hello-vc-port\n";
	const char *nested = "nested-ok\n";
	uint32_t helloLen = (uint32_t) strlen (hello);
	uint32_t nestedLen = (uint32_t) strlen (nested);

	std::vector<uint8_t> root (rootEnt * 32, 0);
	dirent (root, 0, "HELLO   TXT", 0x20, 2, helloLen);
	dirent (root, 1, "DOCS       ", 0x10, 3, 0);
	dirent (root, 2, "AAA     TXT", 0x20, 2, helloLen);
	dirent (root, 3, "BBB     TXT", 0x20, 2, helloLen);
	memcpy (&img[reserved * bps + fats * fatSecs * bps], &root[0], root.size ());

	std::vector<uint8_t> sub (bps, 0);
	dirent (sub, 0, "NESTED  TXT", 0x20, 4, nestedLen);
	memcpy (&img[(dataStart + 1) * bps], &sub[0], bps);

	memcpy (&img[dataStart * bps], hello, helloLen);
	memcpy (&img[(dataStart + 2) * bps], nested, nestedLen);
	return img;
}

static void create_volume (const char *path)
{
	const uint64 hostSize = 2 * 1024 * 1024;
	VolumeLayoutV2Normal layout;
	shared_ptr <VolumeHeader> header = layout.GetHeader ();
	SecureBuffer headerBuffer (layout.GetHeaderSize ());

	shared_ptr <VeraCrypt::EncryptionAlgorithm> ea (new VeraCrypt::AES ());
	shared_ptr <Pkcs5Kdf> kdf (new Pkcs5HmacSha512 ());
	shared_ptr <VolumePassword> password (new VolumePassword (
		reinterpret_cast <const uint8 *> (kPassword), strlen (kPassword)));

	VolumeHeaderCreationOptions opt;
	opt.EA = ea;
	opt.Kdf = kdf;
	opt.Type = VolumeType::Normal;
	opt.SectorSize = TC_SECTOR_SIZE_FILE_HOSTED_VOLUME;
	opt.VolumeDataStart = (uint64) layout.GetHeaderSize () * 2;
	opt.VolumeDataSize = layout.GetMaxDataSize (hostSize);

	SecureBuffer master (ea->GetKeySize () * 2);
	for (size_t i = 0; i < master.Size (); ++i)
		master[i] = (uint8) (i + 1);
	if (memcmp (master.Ptr (), master.Ptr () + master.Size () / 2, master.Size () / 2) == 0)
		throw ParameterIncorrect (SRC_POS);
	opt.DataKey = master;

	SecureBuffer salt (VolumeHeader::GetSaltSize ());
	for (size_t i = 0; i < salt.Size (); ++i)
		salt[i] = (uint8) (0xA5 ^ i);
	opt.Salt = salt;

	SecureBuffer headerKey (VolumeHeader::GetHeaderKeyDerivationSize (kdf));
	if (kdf->DeriveKey (headerKey, *password, kPim, salt) != 0)
		throw ParameterIncorrect (SRC_POS);
	opt.HeaderKey = headerKey;

	header->Create (headerBuffer, opt);

	File file;
	file.Open (path, File::CreateReadWrite, File::ShareNone);
	file.Write (headerBuffer);
	file.SetLength (hostSize);
	file.SeekEnd (layout.GetBackupHeaderOffset ());
	file.Write (headerBuffer);
	file.Close ();
}

static bool has_name (VcDirEntry *entries, int n, const char *name, int wantDir)
{
	for (int i = 0; i < n; ++i)
	{
		if (strcasecmp (entries[i].name, name) == 0 && entries[i].is_dir == wantDir)
			return true;
	}
	return false;
}

static const char kCompatPassword[] = "EngineCompat-password-one-OK";

static int span_is_zero (const char *path, uint64_t off, size_t n)
{
	FILE *f = fopen (path, "rb");
	if (!f)
		return -1;
	if (fseeko (f, (off_t) off, SEEK_SET) != 0)
	{
		fclose (f);
		return -1;
	}
	std::vector<unsigned char> buf (n);
	if (fread (buf.data (), 1, n, f) != n)
	{
		fclose (f);
		return -1;
	}
	fclose (f);
	for (size_t i = 0; i < n; ++i)
	{
		if (buf[i] != 0)
			return 0;
	}
	return 1;
}

static void refill_entropy (void)
{
	for (int i = 0; i < 320; ++i)
		vc_entropy_add ("0123456789abcdef0123456789abcdef", 32);
}

/* 1 MiB is past the FAT of a 2 MiB volume and before the backup headers. */
static const uint64_t kQuickSample = 1024ull * 1024ull;

/* Nested free space: host - two headers - hidden size, then past the nested FAT. */
static uint64_t nested_free_sample (uint64_t host, uint64_t hidden)
{
	const uint64_t header = 64ull * 1024ull;
	return host - 2ull * header - hidden + 256ull * 1024ull;
}

static void test_quick_and_full_format (void)
{
	const uint64_t small = 2ull * 1024ull * 1024ull;
	const uint64_t host = 8ull * 1024ull * 1024ull;
	const uint64_t hidden = 2ull * 1024ull * 1024ull;
	const char *hiddenPw = "vcport-hidden-format";
	char quickPath[] = "/tmp/vcport-quick-XXXXXX";
	char fullPath[] = "/tmp/vcport-full-XXXXXX";
	char nestQuick[] = "/tmp/vcport-nestq-XXXXXX";
	char nestFull[] = "/tmp/vcport-nestf-XXXXXX";
	int qfd = mkstemp (quickPath);
	int ffd = mkstemp (fullPath);
	int nqfd = mkstemp (nestQuick);
	int nffd = mkstemp (nestFull);
	expect (qfd >= 0 && ffd >= 0 && nqfd >= 0 && nffd >= 0, "format temp files");
	if (qfd >= 0)
		close (qfd);
	if (ffd >= 0)
		close (ffd);
	if (nqfd >= 0)
		close (nqfd);
	if (nffd >= 0)
		close (nffd);

	VcCreateOptions base = {};
	base.password = kPassword;
	base.password_len = strlen (kPassword);
	base.pim = kPim;
	base.cipher = "AES";
	base.kdf = "HMAC-SHA-512";
	base.filesystem = "FAT";

	refill_entropy ();
	base.path = quickPath;
	base.size_bytes = small;
	base.full_format = 0;
	expect (vc_create_volume (&base) == VC_OK, "create quick volume");
	expect (span_is_zero (quickPath, kQuickSample, 4096) == 1,
		"quick format left the unused part of the volume empty");

	refill_entropy ();
	base.path = fullPath;
	base.full_format = 1;
	expect (vc_create_volume (&base) == VC_OK, "create full volume");
	expect (span_is_zero (fullPath, kQuickSample, 4096) == 0,
		"full format filled the volume");

	base.size_bytes = host;
	base.hidden_size_bytes = hidden;
	base.hidden_password = hiddenPw;
	base.hidden_password_len = strlen (hiddenPw);
	base.hidden_pim = kPim;
	const uint64_t nestAt = nested_free_sample (host, hidden);

	refill_entropy ();
	base.path = nestQuick;
	base.full_format = 0;
	expect (vc_create_volume (&base) == VC_OK, "create nested volume with the quick toggle");
	/* #43: a nested volume always gets a filled outer data area. Quick
	 * format used to leave zeros around the nested volume, which showed
	 * where it was without a password. */
	expect (span_is_zero (nestQuick, nestAt, 4096) == 0,
		"nested volume: no zero hole in the nested free space even with the quick toggle (#43)");
	expect (span_is_zero (nestQuick, host / 2, 4096) == 0,
		"nested volume: no zero hole between the outer filesystem and the nested volume (#43)");

	refill_entropy ();
	base.path = nestFull;
	base.full_format = 1;
	expect (vc_create_volume (&base) == VC_OK, "create full nested volume");
	expect (span_is_zero (nestFull, nestAt, 4096) == 0,
		"full format filled the nested free space");

	VcOpenOptions opt = {};
	opt.path = nestFull;
	opt.password = hiddenPw;
	opt.password_len = strlen (hiddenPw);
	opt.pim = kPim;
	int err = 0;
	VcVolume *hiddenVol = vc_open (&opt, &err);
	expect (hiddenVol != NULL, "open full-formatted nested volume");
	if (hiddenVol)
		vc_close (hiddenVol);

	unlink (quickPath);
	unlink (fullPath);
	unlink (nestQuick);
	unlink (nestFull);
}

/* Looks like noise: no all-zero 512-byte sector, no repeated 16-byte block
 * (XTS of zeros under one key would repeat if the tweak were stuck), and a
 * byte histogram a chi-square test (255 df) does not reject. 400 is far past
 * the 1e-6 tail (about 341), so a pass is not luck and a fail is real. */
static bool looks_like_noise (const std::vector<unsigned char> &d, const char *what)
{
	if (d.size () < 512 || d.size () % 512 != 0)
		return false;
	for (size_t s = 0; s < d.size (); s += 512)
	{
		bool zero = true;
		for (size_t i = 0; i < 512 && zero; ++i)
			zero = d[s + i] == 0;
		if (zero)
		{
			fprintf (stderr, "%s: zero sector at %zu\n", what, s);
			return false;
		}
	}
	std::vector<std::string> blocks;
	blocks.reserve (d.size () / 16);
	for (size_t i = 0; i + 16 <= d.size (); i += 16)
		blocks.emplace_back ((const char *) &d[i], 16);
	std::sort (blocks.begin (), blocks.end ());
	if (std::adjacent_find (blocks.begin (), blocks.end ()) != blocks.end ())
	{
		fprintf (stderr, "%s: repeated 16-byte block\n", what);
		return false;
	}
	double count[256] = {};
	for (unsigned char c : d)
		count[c] += 1;
	const double e = (double) d.size () / 256.0;
	double chi = 0;
	for (int i = 0; i < 256; ++i)
		chi += (count[i] - e) * (count[i] - e) / e;
	if (chi > 400.0)
	{
		fprintf (stderr, "%s: chi-square %.1f\n", what, chi);
		return false;
	}
	return true;
}

static std::vector<unsigned char> read_span (const char *path, uint64_t off, size_t n)
{
	std::vector<unsigned char> buf (n);
	FILE *f = fopen (path, "rb");
	if (!f || fseeko (f, (off_t) off, SEEK_SET) != 0 || fread (buf.data (), 1, n, f) != n)
		buf.clear ();
	if (f)
		fclose (f);
	return buf;
}

/* Full format writes the desktop-style fill (zeros encrypted under a
 * throwaway key). It must be noise on disk, noise under the real key, fresh
 * per volume, cover the data area up to the backup headers, and leave a
 * working filesystem and backup header. */
static void test_full_format_fill (void)
{
	const uint64_t host = 16ull * 1024ull * 1024ull;
	const uint64_t header = 128ull * 1024ull; /* V2 header + hidden header slot */
	const uint64_t skipFs = 1024ull * 1024ull; /* FAT metadata of a 16 MiB volume */
	const char *ciphers[] = { "AES", "Serpent(AES)", "AES(Twofish(Serpent))" };
	for (const char *cipher : ciphers)
	{
		char a[] = "/tmp/vcport-fill-a-XXXXXX";
		char b[] = "/tmp/vcport-fill-b-XXXXXX";
		int fa = mkstemp (a);
		int fb = mkstemp (b);
		expect (fa >= 0 && fb >= 0, "fill temp files");
		if (fa >= 0)
			close (fa);
		if (fb >= 0)
			close (fb);
		VcCreateOptions o = {};
		o.password = kPassword;
		o.password_len = strlen (kPassword);
		o.pim = kPim;
		o.cipher = cipher;
		o.kdf = "HMAC-SHA-512";
		o.filesystem = "FAT";
		o.size_bytes = host;
		o.full_format = 1;
		refill_entropy ();
		o.path = a;
		expect (vc_create_volume (&o) == VC_OK, "full format create A");
		refill_entropy ();
		o.path = b;
		expect (vc_create_volume (&o) == VC_OK, "full format create B");

		const uint64_t rawStart = header + skipFs;
		const size_t rawLen = (size_t) (host - 2 * header - skipFs);
		std::vector<unsigned char> rawA = read_span (a, rawStart, rawLen);
		std::vector<unsigned char> rawB = read_span (b, rawStart, rawLen);
		expect (rawA.size () == rawLen && rawB.size () == rawLen, "read raw data area");
		expect (looks_like_noise (rawA, cipher), "full format: raw data area is noise");
		expect (rawA != rawB, "full format: each volume gets a fresh fill key");
		/* Last data sector, right before the backup header area. */
		std::vector<unsigned char> last = read_span (a, host - 2 * header - 512, 512);
		expect (last.size () == 512 && looks_like_noise (last, "last sector"),
			"full format reaches the end of the data area");

		VcOpenOptions opt = {};
		opt.path = a;
		opt.password = kPassword;
		opt.password_len = strlen (kPassword);
		opt.pim = kPim;
		int err = 0;
		VcVolume *v = vc_open (&opt, &err);
		expect (v != nullptr, "open full-formatted volume");
		if (v)
		{
			const uint64_t size = vc_size (v);
			expect (size == host - 2 * header, "data area size");
			std::vector<unsigned char> plain ((size_t) (size - skipFs));
			expect (vc_read (v, skipFs, plain.data (), plain.size ()) == VC_OK, "read decrypted free space");
			expect (looks_like_noise (plain, "decrypted"), "full format: free space decrypts to noise");
			const char payload[] = "full format payload";
			char src[] = "/tmp/vcport-fill-src-XXXXXX";
			int sfd = mkstemp (src);
			if (sfd >= 0)
			{
				expect (write (sfd, payload, sizeof (payload)) == (ssize_t) sizeof (payload), "write payload src");
				close (sfd);
			}
			expect (vc_import_file (v, "/", src, "P.TXT") == VC_OK, "import into full-formatted volume");
			char back[64] = {};
			size_t got = 0;
			expect (vc_read_file (v, "/P.TXT", back, sizeof (back), &got) == VC_OK
				&& got == sizeof (payload) && memcmp (back, payload, got) == 0, "read back from full-formatted volume");
			unlink (src);
			vc_close (v);
		}
		opt.use_backup_header = 1;
		v = vc_open (&opt, &err);
		expect (v != nullptr, "full format kept the backup header");
		if (v)
			vc_close (v);
		unlink (a);
		unlink (b);
	}
}

/* Desktop VeraCrypt gives the backup header its own salt and writes a
 * separate hidden-header slot at the end. A byte-identical copy of the first
 * 128 KiB at the end would mark a container as made by VC Port. Both copies
 * must still open to the same volume. */
static void test_backup_header_distinct (void)
{
	const uint64_t host = 8ull * 1024ull * 1024ull;
	const size_t area = 128u * 1024u;
	const char *hiddenPw = "vcport-backup-hidden";
	for (int withHidden = 0; withHidden < 2; ++withHidden)
	{
		char path[] = "/tmp/vcport-bkhdr-XXXXXX";
		int fd = mkstemp (path);
		expect (fd >= 0, "backup header temp file");
		if (fd >= 0)
			close (fd);
		VcCreateOptions o = {};
		o.path = path;
		o.password = kPassword;
		o.password_len = strlen (kPassword);
		o.pim = kPim;
		o.cipher = "AES";
		o.kdf = "HMAC-SHA-512";
		o.filesystem = "FAT";
		o.size_bytes = host;
		if (withHidden)
		{
			o.hidden_size_bytes = 2ull * 1024ull * 1024ull;
			o.hidden_password = hiddenPw;
			o.hidden_password_len = strlen (hiddenPw);
			o.hidden_pim = kPim;
		}
		refill_entropy ();
		expect (vc_create_volume (&o) == VC_OK, "create for backup header check");
		std::vector<unsigned char> front = read_span (path, 0, area);
		std::vector<unsigned char> back = read_span (path, host - area, area);
		expect (front.size () == area && back.size () == area, "read header areas");
		expect (memcmp (front.data (), back.data (), 64) != 0, "backup header has its own salt");
		expect (memcmp (front.data (), back.data (), 512) != 0, "backup header bytes differ");
		expect (memcmp (front.data () + 65536, back.data () + 65536, 512) != 0,
			"backup hidden-header slot differs");

		const char *pws[2] = { kPassword, hiddenPw };
		for (int which = 0; which <= withHidden; ++which)
		{
			for (int backup = 0; backup < 2; ++backup)
			{
				VcOpenOptions opt = {};
				opt.path = path;
				opt.password = pws[which];
				opt.password_len = strlen (pws[which]);
				opt.pim = kPim;
				opt.use_backup_header = backup;
				int err = 0;
				VcVolume *v = vc_open (&opt, &err);
				expect (v != nullptr, backup ? "open from backup header" : "open from primary header");
				if (!v)
					continue;
				/* Same master key either way: the FAT boot sector decrypts. */
				unsigned char boot[512] = {};
				expect (vc_read (v, 0, boot, sizeof (boot)) == VC_OK && boot[510] == 0x55 && boot[511] == 0xAA,
					"backup and primary headers unlock the same data");
				vc_close (v);
			}
		}
		unlink (path);
	}
}

static int write_compat_volume (const char *path)
{
	for (int i = 0; i < 320; ++i)
		vc_entropy_add ("0123456789abcdef0123456789abcdef", 32);
	unlink (path);
	VcCreateOptions copts = {};
	copts.path = path;
	copts.password = kCompatPassword;
	copts.password_len = strlen (kCompatPassword);
	copts.pim = 1;
	copts.size_bytes = 2ull * 1024ull * 1024ull;
	copts.cipher = "AES(Twofish(Serpent))";
	copts.kdf = "HMAC-SHA-512";
	if (vc_create_volume (&copts) != VC_OK)
	{
		fprintf (stderr, "write-compat create failed\n");
		return 1;
	}
	VcOpenOptions opt = {};
	opt.path = path;
	opt.password = kCompatPassword;
	opt.password_len = strlen (kCompatPassword);
	opt.pim = 1;
	int err = 0;
	VcVolume *vol = vc_open (&opt, &err);
	if (!vol)
	{
		fprintf (stderr, "write-compat open failed %d\n", err);
		return 1;
	}
	char memo[] = "/tmp/vcport-compat-memo-XXXXXX";
	char photo[] = "/tmp/vcport-compat-photo-XXXXXX";
	int mfd = mkstemp (memo);
	int pfd = mkstemp (photo);
	if (mfd < 0 || pfd < 0)
	{
		if (mfd >= 0)
			close (mfd);
		if (pfd >= 0)
			close (pfd);
		vc_close (vol);
		return 1;
	}
	const char *memoBody = "engine-memo-ok\n";
	if (write (mfd, memoBody, 15) != 15)
	{
		close (mfd);
		close (pfd);
		vc_close (vol);
		return 1;
	}
	close (mfd);
	std::vector<uint8_t> blob (32u * 1024u);
	for (size_t i = 0; i < blob.size (); ++i)
		blob[i] = (uint8_t) i;
	if (write (pfd, blob.data (), blob.size ()) != (ssize_t) blob.size ())
	{
		close (pfd);
		vc_close (vol);
		return 1;
	}
	close (pfd);
	int rc = vc_import_file (vol, "/", memo, "MEMO.TXT");
	if (rc == VC_OK)
		rc = vc_import_file (vol, "/", photo, "PHOTO.JPG");
	vc_close (vol);
	unlink (memo);
	unlink (photo);
	if (rc != VC_OK)
	{
		fprintf (stderr, "write-compat import failed %d\n", rc);
		return 1;
	}
	printf ("wrote %s\n", path);
	return 0;
}

int main (int argc, char **argv)
{
	if (argc >= 3 && strcmp (argv[1], "--write-compat") == 0)
		return write_compat_volume (argv[2]);

	char path[] = "/tmp/vcport-fat-fixture-XXXXXX";
	int fd = mkstemp (path);
	if (fd < 0)
	{
		perror ("mkstemp");
		return 1;
	}
	close (fd);

	try
	{
		create_volume (path);
	}
	catch (...)
	{
		fprintf (stderr, "create_volume failed\n");
		unlink (path);
		return 1;
	}

	int err = 0;
	VcOpenOptions bad = {};
	bad.path = path;
	bad.password = "wrong-password";
	bad.password_len = 14;
	bad.pim = kPim;
	expect (vc_open (&bad, &err) == nullptr && err == VC_ERR_PASSWORD, "wrong password");

	VcOpenOptions opt = {};
	opt.path = path;
	opt.password = kPassword;
	opt.password_len = strlen (kPassword);
	opt.pim = kPim;
	err = 0;
	VcVolume *vol = vc_open (&opt, &err);
	expect (vol != nullptr && err == VC_OK, "open fixture");
	if (!vol)
	{
		unlink (path);
		return 1;
	}

	std::vector<uint8_t> fat = make_fat16 ();
	expect (vc_write (vol, 0, &fat[0], fat.size ()) == VC_OK, "write FAT");

	VcDirEntry entries[32];
	int 	n = vc_list_root (vol, entries, 32);
	expect (n >= 4, "list root count");
	expect (has_name (entries, n, "HELLO.TXT", 0), "HELLO.TXT at root");
	expect (has_name (entries, n, "DOCS", 1), "DOCS folder at root");

	VcDirEntry page[2];
	n = vc_list_dir_from (vol, "/", page, 1, 0);
	expect (n == 1 && has_name (page, n, "HELLO.TXT", 0), "page 0 is HELLO.TXT");
	n = vc_list_dir_from (vol, "/", page, 1, 1);
	expect (n == 1 && has_name (page, n, "DOCS", 1), "page 1 is DOCS");
	n = vc_list_dir_from (vol, "/", page, 1, 2);
	expect (n == 1 && has_name (page, n, "AAA.TXT", 0), "page 2 is AAA.TXT");
	n = vc_list_dir_from (vol, "/", page, 2, 2);
	expect (n == 2 && has_name (page, n, "AAA.TXT", 0) && has_name (page, n, "BBB.TXT", 0), "skip 2 takes AAA+BBB");
	expect (vc_list_dir_from (vol, "/", page, 1, -1) == VC_ERR_ARGUMENT, "negative skip");
	n = vc_list_dir_from (vol, "/", page, 1, 999);
	expect (n == 0, "skip past end");

	char tmpout[] = "/tmp/vcport-export-XXXXXX";
	int ofd = mkstemp (tmpout);
	if (ofd >= 0)
		close (ofd);
	expect (vc_export_file (vol, "HELLO.TXT", tmpout) == VC_OK, "export HELLO.TXT");
	FILE *f = fopen (tmpout, "rb");
	char buf[64];
	size_t got = f ? fread (buf, 1, sizeof (buf), f) : 0;
	if (f)
		fclose (f);
	expect (got == 14 && memcmp (buf, "hello-vc-port\n", 14) == 0, "HELLO.TXT contents");

	n = vc_list_dir (vol, "DOCS", entries, 32);
	expect (n >= 1, "list DOCS");
	expect (has_name (entries, n, "NESTED.TXT", 0), "NESTED.TXT in DOCS");
	expect (vc_export_file (vol, "DOCS/NESTED.TXT", tmpout) == VC_OK, "export nested path");
	f = fopen (tmpout, "rb");
	got = f ? fread (buf, 1, sizeof (buf), f) : 0;
	if (f)
		fclose (f);
	expect (got == 10 && memcmp (buf, "nested-ok\n", 10) == 0, "NESTED.TXT contents");
	expect (vc_list_dir (vol, "..", entries, 32) < 0, "reject ..");

	uint8_t marker[8];
	memcpy (marker, "EXFAT   ", 8);
	expect (vc_write (vol, 3, marker, 8) == VC_OK, "write exFAT marker");
	expect (vc_list_root (vol, entries, 32) == VC_ERR_FORMAT, "invalid exFAT boot is not listed as FAT");

	vc_close (vol);
	unlink (path);
	unlink (tmpout);

	for (int i = 0; i < 320; ++i)
		vc_entropy_add ("0123456789abcdef0123456789abcdef", 32);
	expect (vc_entropy_percent () == 100, "entropy bar fills");
	test_quick_and_full_format ();
	test_full_format_fill ();
	test_backup_header_distinct ();

	char created[] = "/tmp/vcport-create-XXXXXX";
	int cfd = mkstemp (created);
	if (cfd >= 0)
		close (cfd);
	VcCreateOptions copts = {};
	copts.path = created;
	copts.password = kPassword;
	copts.password_len = strlen (kPassword);
	copts.pim = kPim;
	copts.size_bytes = 2ull * 1024ull * 1024ull;
	copts.cipher = "AES(Twofish(Serpent))";
	copts.kdf = "HMAC-SHA-512";
	expect (vc_create_volume (&copts) == VC_OK, "create AES(Twofish(Serpent))/HMAC-SHA-512");
	err = 0;
	VcOpenOptions createdOpt = opt;
	createdOpt.path = created;
	VcVolume *createdVol = vc_open (&createdOpt, &err);
	expect (createdVol != nullptr && err == VC_OK, "open created cascade volume");
	if (createdVol)
	{
		n = vc_list_root (createdVol, entries, 32);
		expect (n >= 0, "list created FAT");
		uint8_t boot[62];
		expect (vc_read (createdVol, 0, boot, sizeof (boot)) == VC_OK, "read created boot");
		expect (memcmp (boot + 54, "FAT12   ", 8) == 0, "2MiB volume formats FAT12");

		char srcin[] = "/tmp/vcport-fromdev-XXXXXX";
		int ifd = mkstemp (srcin);
		expect (ifd >= 0, "temp import source");
		if (ifd >= 0)
		{
			expect (write (ifd, "from-device\n", 12) == 12, "write import payload");
			close (ifd);
		}
		expect (vc_import_file (createdVol, "/", srcin, "FROMDEV.TXT") == VC_OK, "import FROMDEV.TXT");
		n = vc_list_root (createdVol, entries, 32);
		expect (n >= 1 && has_name (entries, n, "FROMDEV.TXT", 0), "FROMDEV.TXT after import");
		expect (vc_export_file (createdVol, "FROMDEV.TXT", tmpout) == VC_OK, "export imported file");
		f = fopen (tmpout, "rb");
		got = f ? fread (buf, 1, sizeof (buf), f) : 0;
		if (f)
			fclose (f);
		expect (got == 12 && memcmp (buf, "from-device\n", 12) == 0, "imported contents match");

		char photoin[] = "/tmp/vcport-photo-XXXXXX";
		int pfd = mkstemp (photoin);
		expect (pfd >= 0, "temp 32KiB PHOTO.JPG");
		std::vector<uint8_t> photo (32u * 1024u);
		for (size_t i = 0; i < photo.size (); ++i)
			photo[i] = (uint8_t) i;
		if (pfd >= 0)
		{
			expect (write (pfd, photo.data (), photo.size ()) == (ssize_t) photo.size (), "write 32KiB PHOTO.JPG");
			close (pfd);
		}
		expect (vc_import_file (createdVol, "/", photoin, "PHOTO.JPG") == VC_OK, "import 32KiB PHOTO.JPG");
		n = vc_list_root (createdVol, entries, 32);
		int photoOk = 0;
		for (int i = 0; i < n; ++i)
		{
			if (strcasecmp (entries[i].name, "PHOTO.JPG") == 0 && entries[i].size == photo.size ())
				photoOk = 1;
		}
		expect (photoOk, "PHOTO.JPG dirent size is 32KiB");
		expect (vc_export_file (createdVol, "PHOTO.JPG", tmpout) == VC_OK, "export 32KiB PHOTO.JPG");
		std::vector<uint8_t> gotPhoto (photo.size () + 16, 0);
		f = fopen (tmpout, "rb");
		size_t photoGot = f ? fread (gotPhoto.data (), 1, gotPhoto.size (), f) : 0;
		if (f)
			fclose (f);
		expect (photoGot == photo.size () && memcmp (gotPhoto.data (), photo.data (), photo.size ()) == 0,
			"32KiB PHOTO.JPG roundtrip");
		expect (vc_delete_file (createdVol, "PHOTO.JPG") == VC_OK, "delete PHOTO.JPG");
		unlink (photoin);

		expect (vc_import_file (createdVol, "/", srcin, "FROMDEV.TXT") == VC_ERR_FORMAT, "reject duplicate name");
		expect (vc_delete_file (createdVol, "FROMDEV.TXT") == VC_OK, "delete FROMDEV.TXT");
		n = vc_list_root (createdVol, entries, 32);
		expect (!has_name (entries, n, "FROMDEV.TXT", 0), "FROMDEV.TXT gone after delete");
		expect (vc_delete_file (createdVol, "FROMDEV.TXT") != VC_OK, "delete missing file fails");

		expect (vc_mkdir (createdVol, "/", "INBOX") == VC_OK, "mkdir INBOX");
		n = vc_list_root (createdVol, entries, 32);
		expect (n >= 1 && has_name (entries, n, "INBOX", 1), "INBOX folder after mkdir");
		expect (vc_import_file (createdVol, "/", srcin, "photo.jpg") == VC_OK, "import photo.jpg root");
		expect (vc_import_file (createdVol, "INBOX", srcin, "NOTE.TXT") == VC_OK, "import into INBOX");
		expect (vc_import_file (createdVol, "INBOX", srcin, "clip.mp4") == VC_OK, "import clip.mp4 into INBOX");
		expect (vc_export_file (createdVol, "INBOX/clip.mp4", tmpout) == VC_OK, "export INBOX/clip.mp4");
		expect (vc_delete_file (createdVol, "photo.jpg") == VC_OK, "delete photo.jpg");
		expect (vc_delete_file (createdVol, "INBOX/clip.mp4") == VC_OK, "delete INBOX/clip.mp4");
		expect (vc_rename (createdVol, "INBOX/NOTE.TXT", "MEMO.TXT") == VC_OK, "rename NOTE to MEMO");
		n = vc_list_dir (createdVol, "INBOX", entries, 32);
		expect (has_name (entries, n, "MEMO.TXT", 0), "MEMO.TXT after rename");
		expect (vc_rmdir (createdVol, "INBOX") == VC_ERR_FORMAT, "rmdir non-empty");
		expect (vc_delete_file (createdVol, "INBOX/MEMO.TXT") == VC_OK, "delete MEMO.TXT");
		expect (vc_rmdir (createdVol, "INBOX") == VC_OK, "rmdir empty INBOX");
		expect (vc_wipe_free_space (createdVol) == VC_OK, "wipe free space");
		unlink (srcin);

		vc_close (createdVol);
	}
	unlink (created);

	char exfatPath[] = "/tmp/vcport-exfat-XXXXXX";
	int efd = mkstemp (exfatPath);
	if (efd >= 0)
		close (efd);
	VcCreateOptions eopts = copts;
	eopts.path = exfatPath;
	eopts.size_bytes = 8ull * 1024ull * 1024ull;
	eopts.filesystem = "exFAT";
	expect (vc_create_volume (&eopts) == VC_OK, "create exFAT volume");
	err = 0;
	VcOpenOptions exOpt = opt;
	exOpt.path = exfatPath;
	VcVolume *exVol = vc_open (&exOpt, &err);
	expect (exVol != nullptr && err == VC_OK, "open created exFAT volume");
	if (exVol)
	{
		n = vc_list_root (exVol, entries, 32);
		expect (n >= 0, "list created exFAT");
		char srcin[] = "/tmp/vcport-exfat-in-XXXXXX";
		int ifd = mkstemp (srcin);
		expect (ifd >= 0, "temp exFAT import source");
		if (ifd >= 0)
		{
			expect (write (ifd, "exfat-ok\n", 9) == 9, "write exFAT payload");
			close (ifd);
		}
		expect (vc_import_file (exVol, "/", srcin, "BIGNAME.TXT") == VC_OK, "import into exFAT");
		n = vc_list_root (exVol, entries, 32);
		expect (n >= 1 && has_name (entries, n, "BIGNAME.TXT", 0), "BIGNAME.TXT on exFAT");
		expect (vc_export_file (exVol, "BIGNAME.TXT", tmpout) == VC_OK, "export exFAT file");
		f = fopen (tmpout, "rb");
		got = f ? fread (buf, 1, sizeof (buf), f) : 0;
		if (f)
			fclose (f);
		expect (got == 9 && memcmp (buf, "exfat-ok\n", 9) == 0, "exFAT contents match");
		expect (vc_mkdir (exVol, "/", "DOCS") == VC_OK, "exFAT mkdir");
		expect (vc_import_file (exVol, "DOCS", srcin, "notes.txt") == VC_OK, "import into exFAT DOCS");
		expect (vc_export_file (exVol, "DOCS/notes.txt", tmpout) == VC_OK, "export exFAT DOCS/notes.txt");
		expect (vc_delete_file (exVol, "DOCS/notes.txt") == VC_OK, "delete exFAT DOCS/notes.txt");
		expect (vc_delete_file (exVol, "BIGNAME.TXT") == VC_OK, "exFAT delete");
		expect (vc_rmdir (exVol, "DOCS") == VC_OK, "exFAT rmdir");
		expect (vc_wipe_free_space (exVol) == VC_OK, "exFAT wipe free space");
		unlink (srcin);
		vc_close (exVol);
	}
	unlink (exfatPath);

	char nested[] = "/tmp/vcport-hidden-XXXXXX";
	int nfd = mkstemp (nested);
	if (nfd >= 0)
		close (nfd);
	static const char *kHidden = "vcport-hidden-volume";
	VcCreateOptions hopts = copts;
	hopts.path = nested;
	hopts.size_bytes = 8ull * 1024ull * 1024ull;
	hopts.hidden_size_bytes = 2ull * 1024ull * 1024ull;
	hopts.hidden_password = kHidden;
	hopts.hidden_password_len = strlen (kHidden);
	hopts.hidden_pim = kPim;
	expect (vc_create_volume (&hopts) == VC_OK, "create nested hidden volume");
	err = 0;
	VcOpenOptions outerOpt = opt;
	outerOpt.path = nested;
	VcVolume *outerVol = vc_open (&outerOpt, &err);
	expect (outerVol != nullptr && err == VC_OK, "open outer of nested container");
	if (outerVol)
	{
		expect (vc_list_root (outerVol, entries, 32) >= 0, "list outer FAT");
		vc_close (outerVol);
	}
	err = 0;
	VcOpenOptions innerOpt = opt;
	innerOpt.path = nested;
	innerOpt.password = kHidden;
	innerOpt.password_len = strlen (kHidden);
	VcVolume *innerVol = vc_open (&innerOpt, &err);
	expect (innerVol != nullptr && err == VC_OK, "open nested hidden volume");
	if (innerVol)
	{
		expect (vc_list_root (innerVol, entries, 32) >= 0, "list nested FAT");
		char secret[] = "/tmp/vcport-hidden-secret-XXXXXX";
		int sfd = mkstemp (secret);
		if (sfd >= 0)
		{
			const char *body = "inner-secret-ok\n";
			write (sfd, body, 16);
			close (sfd);
		}
		expect (vc_import_file (innerVol, "/", secret, "SECRET.TXT") == VC_OK, "store secret in hidden volume");
		vc_close (innerVol);

		VcOpenOptions badProt = outerOpt;
		badProt.protect_hidden = 1;
		badProt.hidden_password = "wrong-hidden";
		badProt.hidden_password_len = strlen ("wrong-hidden");
		badProt.hidden_pim = kPim;
		err = 0;
		VcVolume *denied = vc_open (&badProt, &err);
		expect (denied == nullptr && err == VC_ERR_PASSWORD, "protect hidden rejects wrong nested password");
		if (denied)
			vc_close (denied);

		VcOpenOptions prot = outerOpt;
		prot.protect_hidden = 1;
		prot.hidden_password = kHidden;
		prot.hidden_password_len = strlen (kHidden);
		prot.hidden_pim = kPim;
		err = 0;
		VcVolume *protectedOuter = vc_open (&prot, &err);
		expect (protectedOuter != nullptr && err == VC_OK, "open outer with hidden volume protection");
		if (protectedOuter)
		{
			char info[512];
			expect (vc_volume_info (protectedOuter, info, sizeof (info)) == VC_OK
				&& strstr (info, "Hidden Volume Protected: Yes") != nullptr
				&& strstr (info, "Volume type: Outer") != nullptr, "outer reports Hidden Volume Protected");
			expect (!vc_protection_triggered (protectedOuter), "protection has not tripped yet");
			expect (vc_import_file (protectedOuter, "/", secret, "OUTER.TXT") == VC_OK,
				"small outer write stays in outer FAT and is allowed");
			expect (!vc_protection_triggered (protectedOuter), "small outer write does not trip protection");
			int wipe = vc_wipe_free_space (protectedOuter);
			expect (wipe != VC_OK && vc_protection_triggered (protectedOuter),
				"wipe outer free space is refused before it can overwrite the hidden volume");
			expect (vc_import_file (protectedOuter, "/", secret, "LATER.TXT") != VC_OK,
				"further outer writes stay blocked after protection trips");
			expect (vc_volume_info (protectedOuter, info, sizeof (info)) == VC_OK
				&& strstr (info, "damage prevented") != nullptr, "Hidden Volume Protected: Yes (damage prevented!)");
			vc_close (protectedOuter);
		}

		err = 0;
		innerVol = vc_open (&innerOpt, &err);
		expect (innerVol != nullptr && err == VC_OK, "hidden volume still opens after refused outer wipe");
		if (innerVol)
		{
			char staging[] = "/tmp/vcport-hidden-out-XXXXXX";
			int ofd = mkstemp (staging);
			if (ofd >= 0)
				close (ofd);
			expect (vc_export_file (innerVol, "SECRET.TXT", staging) == VC_OK, "export hidden SECRET.TXT");
			FILE *sf = fopen (staging, "rb");
			char buf[32];
			size_t got = sf ? fread (buf, 1, sizeof (buf), sf) : 0;
			if (sf)
				fclose (sf);
			expect (got == 16 && memcmp (buf, "inner-secret-ok\n", 16) == 0,
				"hidden file bytes intact after outer write attempt");
			vc_close (innerVol);
			unlink (staging);
		}
		unlink (secret);
	}
	unlink (nested);

	char tools[] = "/tmp/vcport-tools-XXXXXX";
	int tfd = mkstemp (tools);
	if (tfd >= 0)
		close (tfd);
	VcCreateOptions topts = copts;
	topts.path = tools;
	topts.size_bytes = 2ull * 1024ull * 1024ull;
	expect (vc_create_volume (&topts) == VC_OK, "create for header tools");

	char bak[] = "/tmp/vcport-header-XXXXXX";
	int bfd = mkstemp (bak);
	if (bfd >= 0)
		close (bfd);
	expect (vc_backup_headers (tools, bak, kPassword, strlen (kPassword), kPim, nullptr, 0) == VC_OK,
		"backup volume header");

	{
		int cfd = open (tools, O_RDWR);
		expect (cfd >= 0, "open volume to corrupt primary header");
		if (cfd >= 0)
		{
			unsigned char junk[64 * 1024];
			memset (junk, 0xFF, sizeof (junk));
			expect (write (cfd, junk, sizeof (junk)) == (ssize_t) sizeof (junk),
				"overwrite primary header");
			close (cfd);
		}
		err = 0;
		VcOpenOptions dead = opt;
		dead.path = tools;
		expect (vc_open (&dead, &err) == nullptr, "primary header corruption rejects open");
		dead.use_backup_header = 1;
		err = 0;
		VcVolume *fromBak = vc_open (&dead, &err);
		expect (fromBak != nullptr && err == VC_OK, "open with backup header after corruption");
		if (fromBak)
			vc_close (fromBak);
		expect (vc_restore_headers (tools, bak, kPassword, strlen (kPassword), kPim, nullptr, 0) == VC_OK,
			"restore after primary corruption");
		err = 0;
		dead.use_backup_header = 0;
		VcVolume *healed = vc_open (&dead, &err);
		expect (healed != nullptr && err == VC_OK, "open after restoring .bak");
		if (healed)
			vc_close (healed);
		cfd = open (tools, O_RDWR);
		expect (cfd >= 0, "reopen volume to corrupt primary header");
		if (cfd >= 0)
		{
			unsigned char junk[64 * 1024];
			memset (junk, 0xFF, sizeof (junk));
			expect (write (cfd, junk, sizeof (junk)) == (ssize_t) sizeof (junk),
				"overwrite primary header again");
			close (cfd);
		}
		expect (vc_restore_headers (tools, "", kPassword, strlen (kPassword), kPim, nullptr, 0) == VC_OK,
			"restore from embedded backup header");
		err = 0;
		healed = vc_open (&dead, &err);
		expect (healed != nullptr && err == VC_OK, "open after embedded restore");
		if (healed)
			vc_close (healed);
	}

	static const char *kNew = "vcport-test-volume-2";
	VcChangeHeaderOptions ch = {};
	ch.path = tools;
	ch.password = kPassword;
	ch.password_len = strlen (kPassword);
	ch.pim = kPim;
	ch.new_password = kNew;
	ch.new_password_len = strlen (kNew);
	ch.new_pim = kPim;
	expect (vc_change_header (&ch) == VC_OK, "change volume password");

	err = 0;
	VcOpenOptions oldOpt = opt;
	oldOpt.path = tools;
	VcVolume *oldVol = vc_open (&oldOpt, &err);
	expect (oldVol == nullptr && err == VC_ERR_PASSWORD, "old password rejected after change");
	if (oldVol)
		vc_close (oldVol);

	err = 0;
	VcOpenOptions newOpt = opt;
	newOpt.path = tools;
	newOpt.password = kNew;
	newOpt.password_len = strlen (kNew);
	VcVolume *newVol = vc_open (&newOpt, &err);
	expect (newVol != nullptr && err == VC_OK, "open with new password");
	if (newVol)
	{
		char info[256];
		expect (vc_volume_info (newVol, info, sizeof (info)) == VC_OK, "volume properties");
		expect (strstr (info, "HMAC-SHA-512") != nullptr, "info names HMAC-SHA-512");
		vc_close (newVol);
	}

	expect (vc_restore_headers (tools, bak, kPassword, strlen (kPassword), kPim, nullptr, 0) == VC_OK,
		"restore volume header");
	err = 0;
	VcVolume *restored = vc_open (&oldOpt, &err);
	expect (restored != nullptr && err == VC_OK, "open original password after restore");
	if (restored)
		vc_close (restored);

	char kf[] = "/tmp/vcport-keyfile-XXXXXX";
	int kfd = mkstemp (kf);
	if (kfd >= 0)
		close (kfd);
	expect (vc_generate_keyfile (kf, 128) == VC_OK, "keyfile generator");
	struct stat st;
	expect (stat (kf, &st) == 0 && st.st_size == 128, "generated keyfile is 128 bytes");

	{
		VcChangeHeaderOptions kdfch = {};
		kdfch.path = tools;
		kdfch.password = kPassword;
		kdfch.password_len = strlen (kPassword);
		kdfch.pim = kPim;
		kdfch.new_pim = kPim;
		kdfch.new_kdf = "HMAC-SHA-256";
		expect (vc_change_header (&kdfch) == VC_OK, "set header key derivation algorithm");
		err = 0;
		VcOpenOptions kdfOpt = opt;
		kdfOpt.path = tools;
		VcVolume *kdfVol = vc_open (&kdfOpt, &err);
		expect (kdfVol != nullptr && err == VC_OK, "open after KDF change");
		if (kdfVol)
		{
			char info[256];
			expect (vc_volume_info (kdfVol, info, sizeof (info)) == VC_OK, "volume properties after KDF");
			expect (strstr (info, "HMAC-SHA-256") != nullptr, "info names HMAC-SHA-256");
			vc_close (kdfVol);
		}
		const char *added[] = { kf };
		VcChangeHeaderOptions addkf = {};
		addkf.path = tools;
		addkf.password = kPassword;
		addkf.password_len = strlen (kPassword);
		addkf.pim = kPim;
		addkf.new_pim = kPim;
		addkf.new_keyfiles = added;
		addkf.new_keyfile_count = 1;
		expect (vc_change_header (&addkf) == VC_OK, "add keyfile to volume");
		err = 0;
		expect (vc_open (&kdfOpt, &err) == nullptr, "keyfile volume rejects password-only open");
		kdfOpt.keyfiles = added;
		kdfOpt.keyfile_count = 1;
		err = 0;
		VcVolume *withKf = vc_open (&kdfOpt, &err);
		expect (withKf != nullptr && err == VC_OK, "open with added keyfile");
		if (withKf)
			vc_close (withKf);
		VcChangeHeaderOptions dropkf = addkf;
		dropkf.keyfiles = added;
		dropkf.keyfile_count = 1;
		dropkf.new_keyfiles = nullptr;
		dropkf.new_keyfile_count = 0;
		expect (vc_change_header (&dropkf) == VC_OK, "remove all keyfiles from volume");
		kdfOpt.keyfiles = nullptr;
		kdfOpt.keyfile_count = 0;
		err = 0;
		VcVolume *noKf = vc_open (&kdfOpt, &err);
		expect (noKf != nullptr && err == VC_OK, "open after removing all keyfiles");
		if (noKf)
			vc_close (noKf);
	}

	{
		char volA[] = "/tmp/vcport-xfer-a-XXXXXX";
		char volB[] = "/tmp/vcport-xfer-b-XXXXXX";
		char payload[] = "/tmp/vcport-xfer-payload-XXXXXX";
		char staging[] = "/tmp/vcport-xfer-stage-XXXXXX";
		int afd = mkstemp (volA);
		int bfd = mkstemp (volB);
		int pfd = mkstemp (payload);
		int sfd = mkstemp (staging);
		if (afd >= 0)
			close (afd);
		if (bfd >= 0)
			close (bfd);
		if (pfd >= 0)
		{
			const char *body = "across-volumes\n";
			write (pfd, body, 16);
			close (pfd);
		}
		if (sfd >= 0)
			close (sfd);
		VcCreateOptions ax = copts;
		ax.path = volA;
		ax.size_bytes = 2ull * 1024ull * 1024ull;
		VcCreateOptions bx = ax;
		bx.path = volB;
		expect (vc_create_volume (&ax) == VC_OK, "create transfer volume A");
		expect (vc_create_volume (&bx) == VC_OK, "create transfer volume B");
		err = 0;
		VcOpenOptions oa = opt;
		oa.path = volA;
		VcOpenOptions ob = opt;
		ob.path = volB;
		VcVolume *a = vc_open (&oa, &err);
		expect (a != nullptr && err == VC_OK, "open A while B stays closed");
		err = 0;
		VcVolume *b = vc_open (&ob, &err);
		expect (a != nullptr && b != nullptr && err == VC_OK, "open A and B in one session");
		if (a && b)
		{
			expect (vc_import_file (a, "/", payload, "CROSS.TXT") == VC_OK, "import into A");
			expect (vc_export_file (a, "CROSS.TXT", staging) == VC_OK, "export A to staging");
			expect (vc_import_file (b, "/", staging, "CROSS.TXT") == VC_OK, "import staging into B");
			expect (vc_delete_file (a, "CROSS.TXT") == VC_OK, "move deletes CROSS.TXT from A");
			n = vc_list_root (a, entries, 32);
			expect (!has_name (entries, n, "CROSS.TXT", 0), "A no longer has CROSS.TXT");
			n = vc_list_root (b, entries, 32);
			expect (has_name (entries, n, "CROSS.TXT", 0), "B has CROSS.TXT");
			expect (vc_export_file (b, "CROSS.TXT", staging) == VC_OK, "export B copy");
			FILE *xf = fopen (staging, "rb");
			char xbuf[32];
			size_t xgot = xf ? fread (xbuf, 1, sizeof (xbuf), xf) : 0;
			if (xf)
				fclose (xf);
			expect (xgot == 16 && memcmp (xbuf, "across-volumes\n", 16) == 0, "moved bytes match");
			vc_close (a);
			vc_close (b);
		}
		else
		{
			if (a)
				vc_close (a);
			if (b)
				vc_close (b);
		}
		unlink (volA);
		unlink (volB);
		unlink (payload);
		unlink (staging);
	}

	expect (vc_test_vectors () == VC_OK, "test vectors");
	unlink (tools);
	unlink (bak);
	unlink (kf);

	if (gFail)
	{
		printf ("VOLUME TESTS FAILED\n");
		return 1;
	}
	printf ("VOLUME TESTS PASSED\n");
	return 0;
}

/*
 Copyright (c) 2026 Shivam Mangesh Pingale. All rights reserved.

 Governed by the Apache License 2.0 the full text of which is
 contained in the file License.txt included in VeraCrypt binary and source
 code distribution packages.

 A container read where it is (vc_inplace.h): same contents as a normal open,
 nothing on the original changes, nothing can be written, and a file that is
 changed, cut short or taken away stops the reads instead of giving wrong data.
*/

#include "vc_inplace.h"
#include "vc_mobile.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>

static int gFail = 0;
static int gPass = 0;

static void expect (bool ok, const char *msg)
{
	printf ("%s %s\n", ok ? "  ok " : " FAIL", msg);
	fflush (stdout);
	if (ok)
		++gPass;
	else
		++gFail;
}

static const char kPassword[] = "in-place test password";
static const uint64_t kVolume = 24ull * 1024 * 1024;
static const size_t kFile = 12u * 1024 * 1024;

static std::string gDir;

static std::vector <uint8_t> slurp (const std::string &path)
{
	std::vector <uint8_t> out;
	FILE *f = fopen (path.c_str (), "rb");
	if (!f)
		return out;
	uint8_t buf[65536];
	size_t n;
	while ((n = fread (buf, 1, sizeof (buf), f)) > 0)
		out.insert (out.end (), buf, buf + n);
	fclose (f);
	return out;
}

static bool spill (const std::string &path, const std::vector <uint8_t> &data)
{
	FILE *f = fopen (path.c_str (), "wb");
	if (!f)
		return false;
	bool ok = data.empty () || fwrite (data.data (), 1, data.size (), f) == data.size ();
	return fclose (f) == 0 && ok;
}

static VcVolume *open_at (const std::string &path, int read_only, int *err, const char *password = kPassword, int backup = 0)
{
	VcOpenOptions o = {};
	o.path = path.c_str ();
	o.password = password;
	o.password_len = strlen (password);
	o.pim = 1;
	o.read_only = read_only;
	o.use_backup_header = backup;
	return vc_open (&o, err);
}

/* Path for a file, through a descriptor that is closed straight away. */
static std::string pick (const std::string &file, int *rc = nullptr)
{
	char path[64] = "";
	int fd = open (file.c_str (), O_RDONLY);
	int r = vc_inplace_add (fd, path, sizeof (path));
	if (fd >= 0)
		close (fd);
	if (rc)
		*rc = r;
	return path;
}

static int open_fds ()
{
	int n = 0;
	for (int fd = 0; fd < 1024; ++fd)
		if (fcntl (fd, F_GETFD) != -1)
			++n;
	return n;
}

static bool make_container (const std::string &path, const char *fs, const std::string &payload)
{
	VcCreateOptions c = {};
	c.path = path.c_str ();
	c.password = kPassword;
	c.password_len = strlen (kPassword);
	c.pim = 1;
	c.size_bytes = kVolume;
	c.cipher = "AES";
	c.kdf = "HMAC-SHA-512";
	c.filesystem = fs;
	if (vc_create_volume (&c) != VC_OK)
		return false;
	int err = 0;
	VcVolume *v = open_at (path, 0, &err);
	bool ok = v && vc_import_file (v, "/", payload.c_str (), "big.bin") == VC_OK;
	if (v)
		vc_close (v);
	return ok;
}

static void test_same_contents (const char *fs, const std::string &box, const std::string &payload)
{
	printf ("--- %s: read where it is\n", fs);
	const std::vector <uint8_t> before = slurp (box);
	struct stat a, b;
	stat (box.c_str (), &a);

	std::string path = pick (box);
	expect (vc_inplace_is_path (path.c_str ()) && vc_inplace_ready (path.c_str ()), "the picked file gets a path");
	int err = 0;
	VcVolume *v = open_at (path, 1, &err);
	expect (v != nullptr, "opens read-only");
	vc_inplace_remove (path.c_str ());
	expect (!vc_inplace_ready (path.c_str ()), "the path is dropped");
	expect (open_at (path, 1, &err) == nullptr && err == VC_ERR_IO, "a dropped path does not open");

	VcDirEntry e[8];
	expect (vc_list_root (v, e, 8) == 1 && strcmp (e[0].name, "big.bin") == 0 && e[0].size == kFile,
		"lists the file after the path was dropped");
	const std::string out = gDir + "/out.bin";
	expect (vc_export_file (v, "big.bin", out.c_str ()) == VC_OK && slurp (out) == slurp (payload),
		"copies the file out unchanged");
	uint64_t total = 0, avail = 0;
	expect (vc_space (v, &total, &avail) == VC_OK && avail < total, "counts free space");

	expect (vc_import_file (v, "/", payload.c_str (), "new.bin") != VC_OK, "adding a file is refused");
	expect (vc_mkdir (v, "/", "dir") != VC_OK, "making a folder is refused");
	expect (vc_delete_file (v, "big.bin") != VC_OK, "deleting is refused");
	vc_close (v);
	stat (box.c_str (), &b);
	expect (slurp (box) == before, "the original is byte for byte the same");
#ifdef __APPLE__
	expect (a.st_mtimespec.tv_sec == b.st_mtimespec.tv_sec && a.st_mtimespec.tv_nsec == b.st_mtimespec.tv_nsec
		&& a.st_ctimespec.tv_sec == b.st_ctimespec.tv_sec && a.st_ctimespec.tv_nsec == b.st_ctimespec.tv_nsec,
		"and its timestamps were not set");
#else
	expect (a.st_mtim.tv_sec == b.st_mtim.tv_sec && a.st_mtim.tv_nsec == b.st_mtim.tv_nsec
		&& a.st_ctim.tv_sec == b.st_ctim.tv_sec && a.st_ctim.tv_nsec == b.st_ctim.tv_nsec,
		"and its timestamps were not set");
#endif
}

static double ms_since (std::chrono::steady_clock::time_point t)
{
	return std::chrono::duration <double, std::milli> (std::chrono::steady_clock::now () - t).count ();
}

/* Bigger than 32 bits can count. The file is sparse, so it takes no room. */
static void test_large (const std::string &payload)
{
	printf ("--- a 6 GiB container\n");
	const std::string box = gDir + "/large.hc";
	const uint64_t size = 6ull << 30;
	VcCreateOptions c = {};
	c.path = box.c_str ();
	c.password = kPassword;
	c.password_len = strlen (kPassword);
	c.pim = 1;
	c.size_bytes = size;
	c.cipher = "AES";
	c.kdf = "HMAC-SHA-512";
	c.filesystem = "exFAT";
	expect (vc_create_volume (&c) == VC_OK, "made");
	int err = 0;
	const uint64_t far = 5ull << 30;
	std::vector <uint8_t> mark (4096, 0x5C), got (4096);
	VcVolume *v = open_at (box, 0, &err);
	expect (v && vc_import_file (v, "/", payload.c_str (), "big.bin") == VC_OK, "file added");
	expect (v && vc_write (v, far, mark.data (), mark.size ()) == VC_OK, "marked past 4 GiB");
	vc_close (v);

	std::string path = pick (box);
	auto t = std::chrono::steady_clock::now ();
	v = open_at (path, 1, &err);
	VcDirEntry e[4];
	expect (v && vc_list_root (v, e, 4) == 1, "opens and lists in place");
	printf ("data large_open_and_list %.1f ms\n", ms_since (t));
	expect (v && vc_read (v, far, got.data (), got.size ()) == VC_OK && got == mark, "reads the mark past 4 GiB");
	const std::string out = gDir + "/large.bin";
	t = std::chrono::steady_clock::now ();
	expect (v && vc_export_file (v, "big.bin", out.c_str ()) == VC_OK, "copies the file out");
	printf ("data in_place_read %.0f MiB/s\n", kFile / 1048576.0 / (ms_since (t) / 1000));
	expect (slurp (out) == slurp (payload), "unchanged");
	vc_close (v);
	v = open_at (path, 1, &err, kPassword, 1);
	expect (v != nullptr, "opens from the backup header at the very end");
	vc_close (v);
	vc_inplace_remove (path.c_str ());

	v = open_at (box, 1, &err);
	t = std::chrono::steady_clock::now ();
	expect (v && vc_export_file (v, "big.bin", out.c_str ()) == VC_OK, "normal open for comparison");
	printf ("data normal_read %.0f MiB/s\n", kFile / 1048576.0 / (ms_since (t) / 1000));
	vc_close (v);
}

static void test_refusals (const std::string &box)
{
	printf ("--- refusals\n");
	int err = 0, rc = 0;
	std::string path = pick (box);
	expect (open_at (path, 0, &err) == nullptr && err == VC_ERR_ARGUMENT, "opening for writing is refused");
	expect (open_at (path, 1, &err, "wrong") == nullptr && err == VC_ERR_PASSWORD, "a wrong password is a wrong password");
	VcVolume *v = open_at (path, 1, &err, kPassword, 1);
	expect (v != nullptr, "the backup header at the end works");
	if (v)
		vc_close (v);
	const std::vector <uint8_t> before = slurp (box);
	VcChangeHeaderOptions p = {};
	p.path = path.c_str ();
	p.password = kPassword;
	p.password_len = strlen (kPassword);
	p.pim = 1;
	p.new_password = "another password here";
	p.new_password_len = strlen (p.new_password);
	p.new_pim = 1;
	expect (vc_change_header (&p) != VC_OK && slurp (box) == before, "changing the password is refused");
	vc_inplace_remove (path.c_str ());

	char out[64];
	int fd = open (box.c_str (), O_RDWR);
	expect (vc_inplace_add (fd, out, sizeof (out)) == VC_ERR_ARGUMENT, "a writable descriptor is refused");
	close (fd);
	int pipes[2];
	if (pipe (pipes) == 0)
	{
		expect (vc_inplace_add (pipes[0], out, sizeof (out)) == VC_ERR_UNSUPPORTED, "a pipe is refused as unsupported");
		close (pipes[0]);
		close (pipes[1]);
	}
	expect (vc_inplace_add (-1, out, sizeof (out)) == VC_ERR_ARGUMENT, "a bad descriptor is refused");
	const std::string empty = gDir + "/empty";
	spill (empty, std::vector <uint8_t> ());
	pick (empty, &rc);
	expect (rc == VC_ERR_IO, "an empty file is refused");
	const char *bad[] = { "/vcport-inplace/", "/vcport-inplace/0", "/vcport-inplace/-1", "/vcport-inplace/1x",
		"/vcport-inplace/99999", "/vcport-inplace/../etc/passwd" };
	bool none = true;
	for (const char *b : bad)
		none = none && open_at (b, 1, &err) == nullptr && err == VC_ERR_IO;
	expect (none, "made-up paths do not open");
}

static void test_changed (const std::string &box)
{
	printf ("--- the original changes while open\n");
	const std::vector <uint8_t> good = slurp (box);
	const std::string copy = gDir + "/changing.hc";
	const std::string out = gDir + "/out2.bin";
	VcDirEntry e[8];
	int err = 0;

	spill (copy, good);
	std::string path = pick (copy);
	VcVolume *v = open_at (path, 1, &err);
	expect (v && vc_list_root (v, e, 8) == 1, "opens before the change");
	expect (truncate (copy.c_str (), 8 * 1024 * 1024) == 0, "cut short by someone else");
	expect (v && vc_export_file (v, "big.bin", out.c_str ()) == VC_ERR_IO, "a file cut short stops the copy with an I/O error");
	expect (access (out.c_str (), F_OK) != 0, "and leaves no partial file");
	expect (open_at (path, 1, &err) == nullptr && err == VC_ERR_IO, "it does not open again under the old path");
	vc_close (v);
	vc_inplace_remove (path.c_str ());

	spill (copy, good);
	path = pick (copy);
	v = open_at (path, 1, &err);
	int fd = open (copy.c_str (), O_WRONLY);
	uint8_t flip = (uint8_t) ~good[good.size () / 2];
	/* Later than the pick on file systems with coarse timestamps. */
	usleep (20000);
	expect (pwrite (fd, &flip, 1, (off_t) (good.size () / 2)) == 1, "one byte changed by someone else");
	close (fd);
	expect (v && vc_export_file (v, "big.bin", out.c_str ()) == VC_ERR_IO, "a changed file stops the copy with an I/O error");
	vc_close (v);
	vc_inplace_remove (path.c_str ());
}

static void test_revoke (const std::string &box)
{
	printf ("--- the drive is ejected\n");
	int err = 0;
	std::string path = pick (box);
	std::string other = pick (box);
	VcVolume *v = open_at (path, 1, &err);
	VcVolume *w = open_at (other, 1, &err);
	VcDirEntry e[8];
	expect (v && w && vc_list_root (v, e, 8) == 1, "two volumes open");
	std::atomic <bool> stop (false);
	std::atomic <int> rc (VC_OK);
	const std::string out = gDir + "/out3.bin";
	std::thread copy ([&] {
		while (!stop && rc == VC_OK)
		{
			unlink (out.c_str ()); /* a finished round is not a partial file */
			rc = vc_export_file (v, "big.bin", out.c_str ());
		}
	});
	std::this_thread::sleep_for (std::chrono::milliseconds (30));
	vc_inplace_revoke (path.c_str ());
	const auto t0 = std::chrono::steady_clock::now ();
	/* A deadline, so a copy that ignores the revoke fails the test. */
	while (rc == VC_OK && std::chrono::steady_clock::now () - t0 < std::chrono::seconds (10))
		std::this_thread::sleep_for (std::chrono::milliseconds (1));
	stop = true;
	copy.join ();
	expect (rc == VC_ERR_IO, "a running copy stops with an I/O error");
	expect (access (out.c_str (), F_OK) != 0, "and leaves no partial file");
	expect (!vc_inplace_ready (path.c_str ()), "the path is gone");
	expect (vc_list_root (w, e, 8) == 1 && vc_export_file (w, "big.bin", out.c_str ()) == VC_OK, "the other volume is not touched");
	vc_close (v);
	vc_close (w);
	vc_inplace_remove (other.c_str ());
}

int main ()
{
	const char *t = getenv ("TMPDIR");
	gDir = std::string (t && t[0] ? t : "/tmp") + "/vcport-inplace-" + std::to_string ((long) getpid ());
	mkdir (gDir.c_str (), 0700);
	const std::string payload = gDir + "/payload.bin";
	std::vector <uint8_t> data (kFile);
	uint32_t x = 7;
	for (uint8_t &b : data)
	{
		x = x * 1664525u + 1013904223u;
		b = (uint8_t) (x >> 24);
	}
	spill (payload, data);

	const std::string fat = gDir + "/fat.hc", exfat = gDir + "/exfat.hc";
	expect (make_container (fat, "FAT", payload), "FAT container made");
	expect (make_container (exfat, "exFAT", payload), "exFAT container made");
	const int fds = open_fds ();
	if (!gFail)
	{
		test_same_contents ("FAT", fat, payload);
		test_same_contents ("exFAT", exfat, payload);
		test_large (payload);
		test_refusals (fat);
		test_changed (fat);
		test_revoke (exfat);
	}
	expect (open_fds () == fds, "no descriptor is left open");

	if (DIR *d = opendir (gDir.c_str ()))
	{
		while (struct dirent *e = readdir (d))
			unlink ((gDir + "/" + e->d_name).c_str ());
		closedir (d);
	}
	rmdir (gDir.c_str ());
	printf ("%d passed, %d failed\n", gPass, gFail);
	return gFail ? 1 : 0;
}

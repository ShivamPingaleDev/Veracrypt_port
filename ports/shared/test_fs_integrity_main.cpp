/*
 Copyright (c) 2026 Shivam Mangesh Pingale. All rights reserved.

 Governed by the Apache License 2.0 the full text of which is
 contained in the file License.txt included in VeraCrypt binary and source
 code distribution packages.

 Regression tests for filesystem and header integrity issues:
   #76 FAT short name starting with 0xE5 stored as a deleted slot
   #69 exFAT root import past one cluster drops the new entry
   #14 nested exFAT rename/remove edits the root at a child offset
   #57 exFAT delete must free only the file's own clusters
   #72 nested header restore overwrites the outer header slots
 Every check reopens the container so it sees what is on disk.
*/

#include "vc_mobile.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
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
}

static const char kPw[] = "vcport-integrity-pw";
static const char kHiddenPw[] = "vcport-integrity-nested";

static std::string temp_path (const char *tag)
{
	char buf[128];
	snprintf (buf, sizeof (buf), "/tmp/vcport-fsint-%s-XXXXXX", tag);
	int fd = mkstemp (buf);
	if (fd >= 0)
		close (fd);
	return buf;
}

static std::string make_src (const std::string &content)
{
	std::string p = temp_path ("src");
	FILE *f = fopen (p.c_str (), "wb");
	if (f)
	{
		fwrite (content.data (), 1, content.size (), f);
		fclose (f);
	}
	return p;
}

static void entropy (void)
{
	for (int i = 0; i < 64; ++i)
		vc_entropy_add ("0123456789abcdef0123456789abcdef", 32);
}

static int create (const std::string &path, const char *fs, uint64_t size, uint64_t hidden)
{
	entropy ();
	VcCreateOptions o = {};
	o.path = path.c_str ();
	o.password = kPw;
	o.password_len = strlen (kPw);
	o.pim = 1;
	o.size_bytes = size;
	o.cipher = "AES";
	o.kdf = "HMAC-SHA-512";
	o.filesystem = fs;
	if (hidden)
	{
		o.hidden_size_bytes = hidden;
		o.hidden_password = kHiddenPw;
		o.hidden_password_len = strlen (kHiddenPw);
		o.hidden_pim = 1;
	}
	return vc_create_volume (&o);
}

static VcVolume *open_vol (const std::string &path, const char *pw = kPw)
{
	VcOpenOptions o = {};
	o.path = path.c_str ();
	o.password = pw;
	o.password_len = strlen (pw);
	o.pim = 1;
	int err = 0;
	VcVolume *v = vc_open (&o, &err);
	return err == VC_OK ? v : nullptr;
}

static std::vector<VcDirEntry> list (VcVolume *v, const char *dir)
{
	std::vector<VcDirEntry> out (VC_LIST_UI_MAX);
	int n = vc_list_dir (v, dir, out.data (), (int) out.size ());
	out.resize (n < 0 ? 0 : (size_t) n);
	return out;
}

static bool has (const std::vector<VcDirEntry> &l, const char *name)
{
	for (const VcDirEntry &e : l)
		if (strcmp (e.name, name) == 0)
			return true;
	return false;
}

static std::string read_file (VcVolume *v, const char *path)
{
	std::vector<char> buf (1 << 20);
	size_t got = 0;
	if (vc_read_file (v, path, buf.data (), buf.size (), &got) != VC_OK)
		return "<error>";
	return std::string (buf.data (), got);
}

/* #76: a name whose UTF-8 starts with 0xE5 must not become a deleted slot. */
static void test_fat_e5 (void)
{
	printf ("\nFAT short name 0xE5 (#76)\n");
	std::string vol = temp_path ("fat");
	expect (create (vol, "FAT", 8ull << 20, 0) == VC_OK, "create FAT volume");
	VcVolume *v = open_vol (vol);
	expect (v != nullptr, "open FAT volume");
	if (!v)
		return;
	const char *e5name = "\xE5\x9C\xB0.txt"; /* U+5730, UTF-8 E5 9C B0 */
	const char *e5dir = "\xE5\x8F\xA3";      /* U+53E3 */
	std::string a = make_src ("first-file-payload\n");
	std::string b = make_src ("second-file-payload\n");
	std::string c = make_src ("third-file-payload\n");
	expect (vc_import_file (v, "/", a.c_str (), e5name) == VC_OK, "import file whose name starts with 0xE5");
	expect (vc_mkdir (v, "/", e5dir) == VC_OK, "mkdir whose name starts with 0xE5");
	expect (vc_import_file (v, "/", b.c_str (), "after.txt") == VC_OK, "import a second file");
	expect (vc_import_file (v, "/", c.c_str (), "later.txt") == VC_OK, "import a third file");
	vc_close (v);

	v = open_vol (vol);
	expect (v != nullptr, "reopen FAT volume");
	if (!v)
		return;
	auto l = list (v, "/");
	expect (has (l, e5name), "0xE5 file still listed after later imports");
	expect (has (l, e5dir), "0xE5 folder still listed after later imports");
	expect (has (l, "after.txt") && has (l, "later.txt"), "later files listed");
	expect (read_file (v, e5name) == "first-file-payload\n", "0xE5 file bytes intact");
	expect (read_file (v, "after.txt") == "second-file-payload\n", "second file bytes intact");
	expect (vc_import_file (v, "/", a.c_str (), e5name) == VC_ERR_FORMAT, "duplicate 0xE5 name refused");
	vc_close (v);
	unlink (a.c_str ());
	unlink (b.c_str ());
	unlink (c.c_str ());
	unlink (vol.c_str ());
}

/* #69: the root of a phone-made exFAT volume must grow past one cluster. */
static void test_exfat_root_growth (void)
{
	printf ("\nexFAT root growth (#69)\n");
	std::string vol = temp_path ("exroot");
	expect (create (vol, "exFAT", 16ull << 20, 0) == VC_OK, "create exFAT volume");
	VcVolume *v = open_vol (vol);
	expect (v != nullptr, "open exFAT volume");
	if (!v)
		return;
	std::string src = make_src ("x");
	const int kFiles = 300; /* 96 bytes per set: well past one root cluster */
	int ok = 0;
	for (int i = 0; i < kFiles; ++i)
	{
		char name[32];
		snprintf (name, sizeof (name), "file-%04d.bin", i);
		if (vc_import_file (v, "/", src.c_str (), name) == VC_OK)
			++ok;
	}
	expect (ok == kFiles, "300 root imports report success");
	vc_close (v);
	v = open_vol (vol);
	expect (v != nullptr, "reopen exFAT volume");
	if (!v)
		return;
	auto l = list (v, "/");
	int seen = 0;
	for (int i = 0; i < kFiles; ++i)
	{
		char name[32];
		snprintf (name, sizeof (name), "file-%04d.bin", i);
		if (has (l, name))
			++seen;
		else if (i - seen < 8)
			printf ("        missing %s\n", name);
	}
	printf ("        root lists %zu entries\n", l.size ());
	char msg[96];
	snprintf (msg, sizeof (msg), "all %d imported names listed after reopen (saw %d)", kFiles, seen);
	expect (seen == kFiles, msg);
	expect (read_file (v, "file-0299.bin") == "x", "last file readable");
	vc_close (v);
	unlink (src.c_str ());
	unlink (vol.c_str ());
}

/* #14 and #57: nested rename/delete edit the right folder and free only the
 * file's own clusters. */
static void test_exfat_nested (void)
{
	printf ("\nexFAT nested rename/remove (#14, #57)\n");
	std::string vol = temp_path ("exnest");
	expect (create (vol, "exFAT", 16ull << 20, 0) == VC_OK, "create exFAT volume");
	VcVolume *v = open_vol (vol);
	expect (v != nullptr, "open exFAT volume");
	if (!v)
		return;
	std::string big (300 * 1024, 'B');
	std::string r1 = make_src ("root-one\n");
	std::string r2 = make_src (big);
	std::string c1 = make_src ("child-one\n");
	std::string c2 = make_src (std::string (200 * 1024, 'C'));
	std::string c3 = make_src ("child-three\n");
	expect (vc_import_file (v, "/", r1.c_str (), "R1.txt") == VC_OK, "import R1 in root");
	expect (vc_mkdir (v, "/", "D") == VC_OK, "mkdir D");
	expect (vc_mkdir (v, "/", "E") == VC_OK, "mkdir E");
	expect (vc_import_file (v, "/", r2.c_str (), "R2.bin") == VC_OK, "import R2 in root");
	expect (vc_import_file (v, "/D", c1.c_str (), "C1.txt") == VC_OK, "import C1 in D");
	expect (vc_import_file (v, "/D", c2.c_str (), "C2.bin") == VC_OK, "import C2 in D");
	expect (vc_import_file (v, "/D", c3.c_str (), "C3.txt") == VC_OK, "import C3 in D");

	expect (vc_rename (v, "/D/C1.txt", "Renamed.txt") == VC_OK, "rename /D/C1.txt");
	expect (vc_delete_file (v, "/D/C2.bin") == VC_OK, "delete /D/C2.bin");
	expect (vc_rmdir (v, "/E") == VC_OK, "rmdir /E");
	vc_close (v);

	v = open_vol (vol);
	expect (v != nullptr, "reopen exFAT volume");
	if (!v)
		return;
	auto root = list (v, "/");
	auto d = list (v, "/D");
	expect (has (root, "R1.txt") && has (root, "R2.bin") && has (root, "D"), "root entries untouched by nested edits");
	expect (!has (root, "E"), "E removed from root");
	expect (!has (root, "Renamed.txt"), "rename did not add an entry to the root");
	expect (has (d, "Renamed.txt") && !has (d, "C1.txt"), "rename happened inside D only");
	expect (!has (d, "C2.bin") && has (d, "C3.txt"), "delete happened inside D only");
	expect (read_file (v, "/D/Renamed.txt") == "child-one\n", "renamed file bytes intact");
	expect (read_file (v, "/R2.bin") == big, "root file next to freed run intact");
	expect (read_file (v, "/D/C3.txt") == "child-three\n", "neighbour file in D intact");
	/* Reuse the freed space: the new file must not clobber the others. */
	std::string n1 = make_src (std::string (200 * 1024, 'N'));
	expect (vc_import_file (v, "/D", n1.c_str (), "N1.bin") == VC_OK, "import into freed space");
	expect (vc_rename (v, "/R1.txt", "R1b.txt") == VC_OK, "rename in root still works");
	vc_close (v);

	v = open_vol (vol);
	expect (v != nullptr, "reopen again");
	if (!v)
		return;
	expect (read_file (v, "/R2.bin") == big, "R2 intact after reuse");
	expect (read_file (v, "/D/N1.bin") == std::string (200 * 1024, 'N'), "N1 bytes intact");
	expect (read_file (v, "/R1b.txt") == "root-one\n", "root rename kept bytes");
	expect (has (list (v, "/D"), "Renamed.txt"), "nested rename survives a root rename");
	vc_close (v);
	for (const std::string *p : { &r1, &r2, &c1, &c2, &c3, &n1, &vol })
		unlink (p->c_str ());
}

/* #72: header backup/restore with the nested password keeps the outer volume. */
static void test_nested_header_restore (void)
{
	printf ("\nnested header restore (#72)\n");
	std::string vol = temp_path ("hid");
	expect (create (vol, "FAT", 6ull << 20, 2ull << 20) == VC_OK, "create volume with nested volume");
	std::string bak = temp_path ("bak");
	expect (vc_backup_headers (vol.c_str (), bak.c_str (), kHiddenPw, strlen (kHiddenPw), 1, nullptr, 0) == VC_OK,
		"backup headers with nested password");
	expect (vc_restore_headers (vol.c_str (), bak.c_str (), kHiddenPw, strlen (kHiddenPw), 1, nullptr, 0) == VC_OK,
		"restore that backup with nested password");
	VcVolume *outer = open_vol (vol, kPw);
	expect (outer != nullptr, "outer volume still opens after nested restore");
	if (outer)
		vc_close (outer);
	VcVolume *inner = open_vol (vol, kHiddenPw);
	expect (inner != nullptr, "nested volume opens after nested restore");
	if (inner)
		vc_close (inner);

	expect (vc_restore_headers (vol.c_str (), "", kHiddenPw, strlen (kHiddenPw), 1, nullptr, 0) == VC_OK,
		"restore nested header from the embedded backup");
	outer = open_vol (vol, kPw);
	expect (outer != nullptr, "outer still opens after embedded nested restore");
	if (outer)
		vc_close (outer);
	inner = open_vol (vol, kHiddenPw);
	expect (inner != nullptr, "nested still opens after embedded nested restore");
	if (inner)
		vc_close (inner);

	std::string bak2 = temp_path ("bak2");
	expect (vc_backup_headers (vol.c_str (), bak2.c_str (), kPw, strlen (kPw), 1, nullptr, 0) == VC_OK,
		"backup headers with outer password");
	expect (vc_restore_headers (vol.c_str (), bak2.c_str (), kPw, strlen (kPw), 1, nullptr, 0) == VC_OK,
		"restore outer backup");
	inner = open_vol (vol, kHiddenPw);
	expect (inner != nullptr, "nested still opens after outer restore");
	if (inner)
		vc_close (inner);
	unlink (bak.c_str ());
	unlink (bak2.c_str ());
	unlink (vol.c_str ());
}

/* Emoji and other non-BMP names need UTF-16 surrogate pairs on FAT and
 * exFAT. They used to come back as "????", so the file could not be found
 * again by the name it was copied in with. */
static void test_non_bmp_names (const char *fs)
{
	printf ("\n%s emoji (non-BMP) names\n", fs);
	std::string vol = temp_path ("emoji");
	expect (create (vol, fs, 16ull << 20, 0) == VC_OK, "create volume");
	VcVolume *v = open_vol (vol);
	expect (v != nullptr, "open volume");
	if (!v)
		return;
	const char *photo = "\xF0\x9F\x93\xB7 holiday \xF0\x9F\x8C\xB4 \xC3\x9Cn\xC3\xAF.jpg";
	const char *dir = "\xF0\x9F\x97\x82 Docs";
	const char *renamed = "renamed \xF0\x9F\xA6\x8A.txt";
	std::string a = make_src ("emoji-payload\n");
	expect (vc_import_file (v, "/", a.c_str (), photo) == VC_OK, "import emoji name");
	expect (vc_mkdir (v, "/", dir) == VC_OK, "mkdir emoji folder");
	std::string inner = std::string ("/") + dir;
	expect (vc_import_file (v, inner.c_str (), a.c_str (), "note.txt") == VC_OK, "import into emoji folder");
	std::string notePath = inner + "/note.txt";
	expect (vc_rename (v, notePath.c_str (), renamed) == VC_OK, "rename to emoji name in emoji folder");
	vc_close (v);

	v = open_vol (vol);
	expect (v != nullptr, "reopen volume");
	if (!v)
		return;
	auto l = list (v, "/");
	expect (has (l, photo), "emoji file listed with the exact name");
	expect (has (l, dir), "emoji folder listed with the exact name");
	expect (read_file (v, photo) == "emoji-payload\n", "emoji file found by its name");
	expect (has (list (v, inner.c_str ()), renamed), "renamed emoji file listed in its folder");
	expect (vc_import_file (v, "/", a.c_str (), photo) == VC_ERR_FORMAT, "duplicate emoji name refused");
	std::string photoPath = std::string ("/") + photo;
	expect (vc_delete_file (v, photoPath.c_str ()) == VC_OK, "delete by emoji name");
	expect (!has (list (v, "/"), photo), "emoji file gone after delete");
	vc_close (v);
	unlink (a.c_str ());
	unlink (vol.c_str ());
}

/* exFAT mkdir used to accept only the root (VC_ERR_ARGUMENT for /Docs/Inner),
 * while FAT and exFAT import already worked in any folder. */
static void test_exfat_nested_mkdir (void)
{
	printf ("\nexFAT mkdir inside a folder\n");
	std::string vol = temp_path ("exmk");
	expect (create (vol, "exFAT", 16ull << 20, 0) == VC_OK, "create exFAT volume");
	VcVolume *v = open_vol (vol);
	expect (v != nullptr, "open volume");
	if (!v)
		return;
	std::string a = make_src ("deep-payload\n");
	expect (vc_mkdir (v, "/", "Docs") == VC_OK, "mkdir /Docs");
	expect (vc_mkdir (v, "/Docs", "Inner") == VC_OK, "mkdir /Docs/Inner");
	expect (vc_mkdir (v, "Docs/Inner", "Deep") == VC_OK, "mkdir Docs/Inner/Deep (no leading slash)");
	expect (vc_mkdir (v, "/Docs", "Inner") == VC_ERR_FORMAT, "duplicate nested mkdir refused");
	expect (vc_mkdir (v, "/Missing", "X") != VC_OK, "mkdir under a missing folder fails");
	expect (vc_import_file (v, "/Docs/Inner/Deep", a.c_str (), "f.txt") == VC_OK, "import three levels down");
	vc_close (v);

	v = open_vol (vol);
	expect (v != nullptr, "reopen volume");
	if (!v)
		return;
	expect (has (list (v, "/"), "Docs") && list (v, "/").size () == 1, "root holds only Docs");
	expect (has (list (v, "/Docs"), "Inner"), "Inner listed in /Docs");
	expect (has (list (v, "/Docs/Inner"), "Deep"), "Deep listed in /Docs/Inner");
	expect (read_file (v, "/Docs/Inner/Deep/f.txt") == "deep-payload\n", "file three levels down intact");
	expect (vc_rmdir (v, "/Docs/Inner/Deep") != VC_OK, "non-empty folder not removed");
	expect (vc_delete_file (v, "/Docs/Inner/Deep/f.txt") == VC_OK, "delete deep file");
	expect (vc_rmdir (v, "/Docs/Inner/Deep") == VC_OK, "rmdir now-empty Deep");
	expect (!has (list (v, "/Docs/Inner"), "Deep"), "Deep gone");
	vc_close (v);
	unlink (a.c_str ());
	unlink (vol.c_str ());
}

/* A folder made on the phone used to keep its first cluster forever, so on
 * exFAT it took ~32 files and then every import into it failed. Grow it:
 * contiguous when the next cluster is free (/B), as a FAT chain when a file
 * already sits right behind it (/A), and keep working after reopen. */
static void test_exfat_folder_growth (void)
{
	printf ("\nexFAT folders grow past one cluster\n");
	std::string vol = temp_path ("exgrow");
	expect (create (vol, "exFAT", 32ull << 20, 0) == VC_OK, "create exFAT volume");
	VcVolume *v = open_vol (vol);
	expect (v != nullptr, "open volume");
	if (!v)
		return;
	std::string small = make_src ("x\n");
	std::string big = make_src (std::string (20000, 'b'));
	expect (vc_mkdir (v, "/", "A") == VC_OK, "mkdir /A");
	expect (vc_import_file (v, "/", big.c_str (), "blocker.bin") == VC_OK, "file right behind /A");
	expect (vc_mkdir (v, "/", "B") == VC_OK, "mkdir /B");
	int okA = 1, okB = 1;
	for (int i = 0; i < 200; ++i)
	{
		char n[64];
		snprintf (n, sizeof (n), "file number %03d with a longer name.txt", i);
		okA &= vc_import_file (v, "/A", small.c_str (), n) == VC_OK;
		okB &= vc_import_file (v, "B", small.c_str (), n) == VC_OK;
	}
	expect (okA, "200 files into /A (chain growth)");
	expect (okB, "200 files into /B (contiguous growth)");
	expect (vc_mkdir (v, "/A", "Sub") == VC_OK, "mkdir inside a grown folder");
	expect (vc_rename (v, "/A/file number 000 with a longer name.txt",
		"renamed with a much much much longer name that needs more entries.txt") == VC_OK, "rename inside a grown folder");
	vc_close (v);

	v = open_vol (vol);
	expect (v != nullptr, "reopen volume");
	if (!v)
		return;
	auto a = list (v, "/A");
	auto b = list (v, "/B");
	expect (a.size () == 201, "/A lists 200 files + Sub after reopen");
	expect (b.size () == 200, "/B lists 200 files after reopen");
	expect (read_file (v, "/A/file number 199 with a longer name.txt") == "x\n", "last file in /A intact");
	expect (read_file (v, "/B/file number 150 with a longer name.txt") == "x\n", "file in /B intact");
	expect (read_file (v, "/blocker.bin") == std::string (20000, 'b'), "file behind /A untouched");
	expect (has (a, "renamed with a much much much longer name that needs more entries.txt"), "renamed file listed");
	int del = 1;
	for (int i = 1; i < 200; ++i)
	{
		char n[80];
		snprintf (n, sizeof (n), "/A/file number %03d with a longer name.txt", i);
		del &= vc_delete_file (v, n) == VC_OK;
	}
	del &= vc_delete_file (v, "/A/renamed with a much much much longer name that needs more entries.txt") == VC_OK;
	expect (del, "delete every file in /A");
	expect (vc_rmdir (v, "/A/Sub") == VC_OK, "rmdir /A/Sub");
	expect (vc_rmdir (v, "/A") == VC_OK, "rmdir the grown, emptied /A");
	expect (!has (list (v, "/"), "A") && has (list (v, "/"), "B"), "root keeps B, A gone");
	vc_close (v);
	unlink (small.c_str ());
	unlink (big.c_str ());
	unlink (vol.c_str ());
}

/* Patch the first UTF-16LE occurrence of `from` in the volume's data area
 * to `to` (same length). Used to build a folder that holds two names which
 * differ only in case, which the app itself refuses to create. */
static bool patch_utf16 (VcVolume *v, const char *from, const char *to)
{
	size_t n = strlen (from);
	std::vector<uint8_t> pat (n * 2), rep (n * 2);
	for (size_t i = 0; i < n; ++i)
	{
		pat[i * 2] = (uint8_t) from[i];
		rep[i * 2] = (uint8_t) to[i];
	}
	std::vector<uint8_t> buf (1 << 20);
	uint64_t total = vc_size (v);
	for (uint64_t off = 0; off < total; off += buf.size () - 64)
	{
		size_t want = (size_t) std::min<uint64_t> (buf.size (), total - off);
		if (vc_read (v, off, buf.data (), want) != VC_OK)
			return false;
		for (size_t i = 0; i + pat.size () <= want; ++i)
			if (memcmp (&buf[i], pat.data (), pat.size ()) == 0)
				return vc_write (v, off + i, rep.data (), rep.size ()) == VC_OK;
		if (want < buf.size ())
			break;
	}
	return false;
}

/* #73: with "case.txt" and "CASE.txt" in one folder, an action on the
 * second row must reach the second entry, never the first. */
static void test_case_twins (const char *fs)
{
	printf ("\n%s names that differ only in case (#73)\n", fs);
	std::string vol = temp_path ("case");
	expect (create (vol, fs, 16ull << 20, 0) == VC_OK, "create volume");
	VcVolume *v = open_vol (vol);
	expect (v != nullptr, "open volume");
	if (!v)
		return;
	std::string a = make_src ("lower-case-original\n");
	std::string b = make_src ("upper-case-twin\n");
	expect (vc_import_file (v, "/", a.c_str (), "case.txt") == VC_OK, "import case.txt");
	expect (vc_import_file (v, "/", b.c_str (), "qzxw.txt") == VC_OK, "import qzxw.txt");
	vc_close (v);
	v = open_vol (vol);
	expect (v != nullptr && patch_utf16 (v, "qzxw", "CASE"), "rename the second entry to CASE.txt on disk");
	if (!v)
		return;
	vc_close (v);
	v = open_vol (vol);
	expect (v != nullptr, "reopen");
	if (!v)
		return;
	auto l = list (v, "/");
	expect (has (l, "case.txt") && has (l, "CASE.txt"), "both rows listed");
	expect (read_file (v, "CASE.txt") == "upper-case-twin\n", "preview of CASE.txt reads CASE.txt");
	expect (read_file (v, "case.txt") == "lower-case-original\n", "preview of case.txt reads case.txt");
	expect (read_file (v, "Case.txt") == "<error>", "a third spelling is refused as ambiguous");
	expect (vc_delete_file (v, "CASE.txt") == VC_OK, "delete CASE.txt");
	vc_close (v);
	v = open_vol (vol);
	expect (v != nullptr, "reopen after delete");
	if (!v)
		return;
	l = list (v, "/");
	expect (has (l, "case.txt") && !has (l, "CASE.txt"), "only CASE.txt was removed");
	expect (read_file (v, "case.txt") == "lower-case-original\n", "case.txt bytes untouched");
	vc_close (v);
	unlink (a.c_str ());
	unlink (b.c_str ());
	unlink (vol.c_str ());
}

/* #82: a name that contains two dots ("a..b") is an ordinary entry. Only a
 * path component that is exactly "." or ".." is refused. */
static void test_double_dot_names (const char *fs)
{
	printf ("\n%s names that contain two dots (#82)\n", fs);
	std::string vol = temp_path ("dots");
	expect (create (vol, fs, 16ull << 20, 0) == VC_OK, "create volume");
	VcVolume *v = open_vol (vol);
	expect (v != nullptr, "open volume");
	if (!v)
		return;
	std::string src = make_src ("two-dots-body\n");
	expect (vc_mkdir (v, "/", "a..b") == VC_OK, "mkdir a..b");
	expect (vc_import_file (v, "a..b", src.c_str (), "x..y.txt") == VC_OK, "import a..b/x..y.txt");
	expect (vc_import_file (v, "/", src.c_str (), "..lead") == VC_OK, "import ..lead");
	expect (vc_import_file (v, "/", src.c_str (), "trail..") == VC_OK, "import trail..");
	auto l = list (v, "a..b");
	expect (l.size () == 1 && has (l, "x..y.txt"), "list a..b opens the folder");
	expect (read_file (v, "a..b/x..y.txt") == "two-dots-body\n", "read a..b/x..y.txt");
	expect (read_file (v, "..lead") == "two-dots-body\n", "read ..lead");
	expect (read_file (v, "trail..") == "two-dots-body\n", "read trail..");
	std::string out = temp_path ("dots-out");
	expect (vc_export_file (v, "a..b/x..y.txt", out.c_str ()) == VC_OK, "export a..b/x..y.txt");
	unlink (out.c_str ());
	/* Real "." and ".." components stay refused, and never reach a lookup. */
	std::vector<VcDirEntry> buf (8);
	expect (vc_list_dir (v, "a..b/..", buf.data (), 8) < 0, "list a..b/.. refused");
	expect (vc_list_dir (v, "./a..b", buf.data (), 8) < 0, "list ./a..b refused");
	expect (vc_list_dir (v, "a..b/.", buf.data (), 8) < 0, "list a..b/. refused");
	expect (read_file (v, "a..b/../..lead") == "<error>", "read a..b/../..lead refused");
	expect (vc_delete_file (v, "a..b/../trail..") != VC_OK, "delete through .. refused");
	expect (vc_rename (v, "a..b/x..y.txt", "z..w.txt") == VC_OK, "rename to z..w.txt");
	expect (vc_delete_file (v, "a..b/z..w.txt") == VC_OK, "delete a..b/z..w.txt");
	expect (vc_rmdir (v, "a..b") == VC_OK, "rmdir a..b");
	expect (vc_delete_file (v, "..lead") == VC_OK, "delete ..lead");
	expect (vc_delete_file (v, "trail..") == VC_OK, "delete trail..");
	l = list (v, "/");
	expect (l.empty (), "root is empty again");
	vc_close (v);
	unlink (src.c_str ());
	unlink (vol.c_str ());
}

/* #74 #35: a crafted entry whose stored name holds a slash, a backslash or
 * is exactly "..". The listing hands the raw name to the app (which must
 * refuse to act on it), and a ".." component never resolves. */
static void test_hostile_names (const char *fs)
{
	printf ("\n%s crafted names with separators or .. (#74 #35)\n", fs);
	std::string vol = temp_path ("hostile");
	expect (create (vol, fs, 16ull << 20, 0) == VC_OK, "create volume");
	VcVolume *v = open_vol (vol);
	expect (v != nullptr, "open volume");
	if (!v)
		return;
	std::string inner = make_src ("inner-victim\n");
	std::string hostile = make_src ("hostile-entry\n");
	expect (vc_mkdir (v, "/", "ab") == VC_OK, "mkdir ab");
	expect (vc_import_file (v, "ab", inner.c_str (), "cd.txt") == VC_OK, "import ab/cd.txt");
	expect (vc_import_file (v, "/", hostile.c_str (), "abQcd.txt") == VC_OK, "import abQcd.txt");
	expect (vc_import_file (v, "/", hostile.c_str (), "eeRff.txt") == VC_OK, "import eeRff.txt");
	expect (vc_import_file (v, "/", hostile.c_str (), "zz") == VC_OK, "import zz");
	vc_close (v);
	v = open_vol (vol);
	bool patched = v != nullptr && patch_utf16 (v, "abQcd", "ab/cd") && patch_utf16 (v, "eeRff", "ee\\ff")
		&& patch_utf16 (v, "zz", "..");
	expect (patched, "store ab/cd.txt, ee\\ff.txt and .. on disk");
	if (!v)
		return;
	vc_close (v);
	v = open_vol (vol);
	expect (v != nullptr, "reopen");
	if (!v)
		return;
	auto l = list (v, "/");
	expect (has (l, "ab/cd.txt"), "listing shows the raw name ab/cd.txt");
	expect (has (l, "ee\\ff.txt"), "listing shows the raw name ee\\ff.txt");
	expect (has (l, ".."), "listing shows the raw name ..");
	std::vector<VcDirEntry> buf (8);
	expect (vc_list_dir (v, "..", buf.data (), 8) < 0, "list .. refused");
	expect (read_file (v, "..") == "<error>", "read .. refused");
	expect (vc_delete_file (v, "..") != VC_OK, "delete .. refused");
	expect (read_file (v, "ab/cd.txt") == "inner-victim\n", "a joined path walks into ab (why apps must refuse the name)");
	l = list (v, "ab");
	expect (has (l, "cd.txt"), "ab/cd.txt untouched");
	vc_close (v);
	unlink (inner.c_str ());
	unlink (hostile.c_str ());
	unlink (vol.c_str ());
}

/* vc_space: free bytes move by whole clusters with every write, come back
 * after a delete, and match a second count after a reopen. */
static void test_space (const char *fs, uint64_t size)
{
	printf ("\n%s: free space\n", fs);
	std::string path = temp_path ("space");
	expect (create (path, fs, size, 0) == VC_OK, "create");
	VcVolume *v = open_vol (path);
	if (!v)
	{
		expect (false, "open");
		return;
	}
	uint64_t total = 0, before = 0, now = 0, t2 = 0;
	expect (vc_space (v, &total, &before) == VC_OK, "count a new volume");
	expect (before > 0 && before <= total && total <= vc_size (v) && total > vc_size (v) * 9 / 10,
		"free <= total <= volume, and total is nearly the volume");
	const std::string src = make_src (std::string (300001, 'x'));
	expect (vc_import_file (v, "/", src.c_str (), "a.bin") == VC_OK, "import");
	expect (vc_space (v, &t2, &now) == VC_OK && t2 == total, "total does not change");
	const uint64_t used = before - now;
	expect (used >= 300001 && used < 300001 + 65536, "free drops by the file rounded up to clusters");
	const uint64_t after_import = now;
	vc_close (v);
	v = open_vol (path);
	expect (v && vc_space (v, &t2, &now) == VC_OK && now == after_import, "same count after reopening");
	expect (vc_delete_file (v, "/a.bin") == VC_OK && vc_space (v, &t2, &now) == VC_OK && now == before,
		"delete gives all of it back");
	expect (vc_space (v, nullptr, &now) == VC_ERR_ARGUMENT, "null argument refused");
	vc_close (v);
	expect (vc_space (v, &t2, &now) == VC_ERR_ARGUMENT, "closed handle refused");
	unlink (src.c_str ());
	unlink (path.c_str ());
}

/* An outer volume must not hint that a hidden one exists: same answer as a
 * plain volume of that size. */
static void test_space_hides_nested (void)
{
	printf ("\nfree space does not reveal a hidden volume\n");
	uint64_t t[2] = {}, f[2] = {};
	for (int i = 0; i < 2; ++i)
	{
		std::string path = temp_path ("spacehid");
		expect (create (path, "FAT", 16u << 20, i ? 4u << 20 : 0) == VC_OK, "create");
		VcVolume *v = open_vol (path);
		expect (v && vc_space (v, &t[i], &f[i]) == VC_OK, "count");
		vc_close (v);
		unlink (path.c_str ());
	}
	expect (t[0] == t[1] && f[0] == f[1], "outer volume with a hidden one reports the same numbers");
}

static void test_other_filesystems (void)
{
	printf ("\nNTFS and ext are unsupported, not damaged\n");
	std::string path = temp_path ("other");
	expect (create (path, "FAT", 4u << 20, 0) == VC_OK, "create");
	VcVolume *v = open_vol (path);
	if (!v)
	{
		expect (false, "open");
		return;
	}
	for (int kind = 0; kind < 3; ++kind)
	{
		std::vector<uint8_t> head (4096, 0);
		if (kind == 0)
		{
			memcpy (&head[3], "NTFS    ", 8);
			head[12] = 2; /* 512-byte sectors, 8 per cluster, zero FATs */
			head[13] = 8;
		}
		else if (kind == 1)
		{
			head[1024 + 56] = 0x53;
			head[1024 + 57] = 0xEF;
		}
		vc_write (v, 0, head.data (), head.size ());
		const int want = kind == 2 ? VC_ERR_FORMAT : VC_ERR_UNSUPPORTED;
		const char *name = kind == 0 ? "NTFS" : kind == 1 ? "ext" : "blank";
		VcDirEntry e[2];
		uint64_t a = 7, b = 7;
		const std::string label = name;
		expect (vc_list_dir (v, "/", e, 2) == want, (label + ": list").c_str ());
		expect (vc_space (v, &a, &b) == want && a == 7 && b == 7, (label + ": space, outputs untouched").c_str ());
		expect (vc_mkdir (v, "/", "d") == want, (label + ": nothing is written").c_str ());
	}
	vc_close (v);
	unlink (path.c_str ());
}

/* Volume Expander grows a container but not the FAT inside it. Shrinking the
 * boot sector's sector count gives the same mismatch. */
static void test_fat_smaller_than_volume (void)
{
	printf ("\nFAT smaller than its container\n");
	std::string path = temp_path ("small");
	expect (create (path, "FAT", 16u << 20, 0) == VC_OK, "create");
	VcVolume *v = open_vol (path);
	uint8_t boot[512];
	if (!v || vc_read (v, 0, boot, sizeof (boot)) != VC_OK)
	{
		expect (false, "open");
		return;
	}
	const uint32_t half = (uint32_t) (vc_size (v) / 512 / 2);
	boot[19] = (uint8_t) half;
	boot[20] = (uint8_t) (half >> 8);
	memset (boot + 32, 0, 4);
	expect (half < 65536 && vc_write (v, 0, boot, sizeof (boot)) == VC_OK, "halve the filesystem");
	const uint64_t end = (uint64_t) half * 512;
	std::vector<uint8_t> tail ((size_t) (vc_size (v) - end), 0xA5), back (tail.size ());
	vc_write (v, end, tail.data (), tail.size ());
	uint64_t total = 0, avail = 0;
	expect (vc_space (v, &total, &avail) == VC_OK && total <= end, "total stays inside the filesystem");
	const std::string src = make_src (std::string (500000, 'y'));
	int n = 0;
	for (; n < 40; ++n)
		if (vc_import_file (v, "/", src.c_str (), ("f" + std::to_string (n)).c_str ()) != VC_OK)
			break;
	expect (n > 5 && n < 40, "fills up at the filesystem's size");
	expect (vc_read (v, end, back.data (), back.size ()) == VC_OK && back == tail, "nothing written past its end");
	vc_close (v);
	unlink (src.c_str ());
	unlink (path.c_str ());
}

int main ()
{
	printf ("VC Port filesystem and header integrity\n");
	vc_runtime_start ();
	test_space ("FAT", 16u << 20);
	test_space ("FAT", 4u << 20);
	test_space ("exFAT", 16u << 20);
	test_space_hides_nested ();
	test_other_filesystems ();
	test_fat_smaller_than_volume ();
	test_fat_e5 ();
	test_exfat_root_growth ();
	test_exfat_nested ();
	test_nested_header_restore ();
	test_non_bmp_names ("FAT");
	test_non_bmp_names ("exFAT");
	test_exfat_nested_mkdir ();
	test_exfat_folder_growth ();
	test_case_twins ("FAT");
	test_case_twins ("exFAT");
	test_double_dot_names ("FAT");
	test_double_dot_names ("exFAT");
	test_hostile_names ("FAT");
	test_hostile_names ("exFAT");
	printf ("\n%d passed, %d failed\n", gPass, gFail);
	return gFail ? 1 : 0;
}

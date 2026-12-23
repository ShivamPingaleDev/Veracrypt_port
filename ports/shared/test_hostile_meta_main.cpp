/*
 Copyright (c) 2026 Shivam Mangesh Pingale. All rights reserved.

 Governed by the Apache License 2.0 the full text of which is
 contained in the file License.txt included in VeraCrypt binary and source
 code distribution packages.

 Hostile metadata tests (bundle B5: #18 #52 #58 #59; #47 is in
 vc_security_test), plus the preview export cap of #29 and the nested
 secret check of #38 (bundle B6). Everything here is data the author of a volume
 controls once the password is right: the FAT or exFAT boot sector, FAT
 links, directory entries, and the PIM field. Each test writes a crafted
 value through the C API (vc_write on the decrypted volume), then checks
 that the library refuses it with an error code instead of trusting it.

 The negative control is the code before this bundle: there the PIM that
 wraps creates a volume, a broken long-name checksum keeps the long name,
 an exFAT size past its run exports other files' clusters, and a looping
 chain exports the same clusters twice and reports success.
*/

#include "vc_mobile.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <sys/stat.h>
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
	fflush (stdout);
}

static const char kPw[] = "vcport-hostile-meta";
static const uint64_t kMiB = 1024ull * 1024ull;

static std::string temp_path (const char *tag)
{
	char buf[128];
	snprintf (buf, sizeof (buf), "/tmp/vcport-hm-%s-XXXXXX", tag);
	int fd = mkstemp (buf);
	if (fd >= 0)
		close (fd);
	return buf;
}

static bool exists (const std::string &p)
{
	struct stat st;
	return stat (p.c_str (), &st) == 0;
}

static uint16_t rd16 (const uint8_t *p) { return (uint16_t) (p[0] | (p[1] << 8)); }
static uint32_t rd32 (const uint8_t *p) { return (uint32_t) p[0] | ((uint32_t) p[1] << 8) | ((uint32_t) p[2] << 16) | ((uint32_t) p[3] << 24); }
static uint64_t rd64 (const uint8_t *p) { return (uint64_t) rd32 (p) | ((uint64_t) rd32 (p + 4) << 32); }
static void wr16 (uint8_t *p, uint16_t v) { p[0] = (uint8_t) v; p[1] = (uint8_t) (v >> 8); }
static void wr32 (uint8_t *p, uint32_t v) { for (int i = 0; i < 4; ++i) p[i] = (uint8_t) (v >> (8 * i)); }
static void wr64 (uint8_t *p, uint64_t v) { wr32 (p, (uint32_t) v); wr32 (p + 4, (uint32_t) (v >> 32)); }

static int create (const std::string &path, const char *fs, int pim = 1, uint64_t size = 8 * kMiB)
{
	unlink (path.c_str ());
	VcCreateOptions o = {};
	o.path = path.c_str ();
	o.password = kPw;
	o.password_len = strlen (kPw);
	o.pim = pim;
	o.size_bytes = size;
	o.cipher = "AES";
	o.kdf = "HMAC-SHA-512";
	o.filesystem = fs;
	return vc_create_volume (&o);
}

static VcVolume *open_vol (const std::string &path, int *err, int pim = 1)
{
	VcOpenOptions o = {};
	o.path = path.c_str ();
	o.password = kPw;
	o.password_len = strlen (kPw);
	o.pim = pim;
	*err = 0;
	return vc_open (&o, err);
}

static std::string make_src (const char *tag, size_t bytes, uint8_t seed)
{
	std::string p = temp_path (tag);
	std::vector<uint8_t> d (bytes);
	for (size_t i = 0; i < bytes; ++i)
		d[i] = (uint8_t) (seed + i * 7 + (i >> 9));
	FILE *f = fopen (p.c_str (), "wb");
	if (f)
	{
		fwrite (d.data (), 1, d.size (), f);
		fclose (f);
	}
	return p;
}

static bool list_has (VcVolume *v, const char *dir, const char *name, VcDirEntry *out = nullptr)
{
	VcDirEntry e[64];
	int n = vc_list_dir (v, dir, e, 64);
	for (int i = 0; i < n; ++i)
		if (strcmp (e[i].name, name) == 0)
		{
			if (out)
				*out = e[i];
			return true;
		}
	return false;
}

/* ---- #59: PIM range ---------------------------------------------------- */

static void test_pim_range (void)
{
	printf ("PIM range (#59)\n");
	std::string p = temp_path ("pim");
	/* 15000 + 4294968 * 1000 = 4294983000, which is 15704 after a 32-bit
	 * wrap: positive, so upstream validation passed it and PBKDF2 ran
	 * 15704 rounds instead of 4.29 billion. */
	expect (create (p, "FAT", 4294968) == VC_ERR_ARGUMENT, "create: PIM whose count wraps to a small positive is refused");
	expect (create (p, "FAT", 2147469) == VC_ERR_ARGUMENT, "create: PIM one above desktop MAX_PIM_VALUE is refused");
	expect (create (p, "FAT", -1) == VC_ERR_ARGUMENT, "create: negative PIM (unreadable field) is refused");
	expect (create (p, "FAT", 2) == VC_OK, "create: PIM 2 works");
	int err = 0;
	VcVolume *v = open_vol (p, &err, 4294968);
	expect (!v && err == VC_ERR_ARGUMENT, "open: wrapping PIM is refused before any key derivation");
	if (v)
		vc_close (v);
	v = open_vol (p, &err, -5);
	expect (!v && err == VC_ERR_ARGUMENT, "open: negative PIM is refused");
	if (v)
		vc_close (v);
	v = open_vol (p, &err, 2);
	expect (v != nullptr, "open: PIM 2 opens");
	if (v)
		vc_close (v);
	v = open_vol (p, &err, 3);
	expect (!v && err == VC_ERR_PASSWORD, "open: PIM 3 is a wrong password");

	VcChangeHeaderOptions c = {};
	c.path = p.c_str ();
	c.password = kPw;
	c.password_len = strlen (kPw);
	c.pim = 2;
	c.new_pim = 4294968;
	expect (vc_change_header (&c) == VC_ERR_ARGUMENT, "change header: wrapping new PIM is refused");
	std::string bak = temp_path ("pim-bak");
	unlink (bak.c_str ());
	expect (vc_backup_headers (p.c_str (), bak.c_str (), kPw, strlen (kPw), 4294968, nullptr, 0) == VC_ERR_ARGUMENT,
		"backup: wrapping PIM is refused");
	expect (vc_restore_headers (p.c_str (), nullptr, kPw, strlen (kPw), -1, nullptr, 0) == VC_ERR_ARGUMENT,
		"restore: negative PIM is refused");
	expect (open_vol (p, &err, 2) ? (vc_close_all (), true) : false, "volume still opens with PIM 2 after the refusals");
	unlink (p.c_str ());
	unlink (bak.c_str ());
}

/* ---- FAT16 helpers ----------------------------------------------------- */

struct Fat
{
	uint32_t bps, spc, cs, reserved, fats, rootEntries, fatSecs;
	uint64_t fatOff, rootOff, dataOff;
};

static bool fat_geom (VcVolume *v, Fat *g, std::vector<uint8_t> *bootOut = nullptr)
{
	std::vector<uint8_t> b (512);
	if (vc_read (v, 0, b.data (), 512) != VC_OK)
		return false;
	if (bootOut)
		*bootOut = b;
	g->bps = rd16 (&b[11]);
	g->spc = b[13];
	g->cs = g->bps * g->spc;
	g->reserved = rd16 (&b[14]);
	g->fats = b[16];
	g->rootEntries = rd16 (&b[17]);
	g->fatSecs = rd16 (&b[22]);
	g->fatOff = (uint64_t) g->reserved * g->bps;
	g->rootOff = g->fatOff + (uint64_t) g->fats * g->fatSecs * g->bps;
	g->dataOff = g->rootOff + (uint64_t) g->rootEntries * 32;
	return g->rootEntries != 0 && g->fatSecs != 0;
}

/* ---- #52: long names need the short-name checksum ---------------------- */

static void test_fat_lfn_checksum (void)
{
	printf ("FAT long-name checksum (#52)\n");
	std::string p = temp_path ("lfn");
	if (create (p, "FAT") != VC_OK)
	{
		expect (false, "create FAT volume");
		return;
	}
	int err = 0;
	VcVolume *v = open_vol (p, &err);
	Fat g;
	if (!v || !fat_geom (v, &g))
	{
		expect (false, "open FAT volume");
		if (v)
			vc_close (v);
		return;
	}
	std::string src = make_src ("lfn-src", 1000, 3);
	const char *longName = "Quarterly report final.txt"; /* 26 chars: two LFN slots */
	expect (vc_import_file (v, "/", src.c_str (), longName) == VC_OK, "import a file with a two-slot long name");
	expect (list_has (v, "/", longName), "listed under its long name");

	std::vector<uint8_t> root ((size_t) g.rootEntries * 32);
	vc_read (v, g.rootOff, root.data (), root.size ());
	size_t lfn0 = SIZE_MAX, sfn = SIZE_MAX;
	for (size_t i = 0; i + 32 <= root.size (); i += 32)
	{
		if (root[i] == 0)
			break;
		if (root[i] == 0xE5)
			continue;
		if (root[i + 11] == 0x0F && (root[i] & 0x40) && lfn0 == SIZE_MAX)
			lfn0 = i;
		else if (root[i + 11] != 0x0F && lfn0 != SIZE_MAX && sfn == SIZE_MAX && !(root[i + 11] & 0x08))
			sfn = i;
	}
	expect (lfn0 != SIZE_MAX && sfn != SIZE_MAX && sfn == lfn0 + 64, "found the two LFN slots and their short entry");
	if (lfn0 == SIZE_MAX || sfn == SIZE_MAX)
	{
		vc_close (v);
		return;
	}
	char shortName[13] = {0};
	{
		int n = 0;
		for (int k = 0; k < 8 && root[sfn + k] != ' '; ++k)
			shortName[n++] = (char) root[sfn + k];
		if (root[sfn + 8] != ' ')
		{
			shortName[n++] = '.';
			for (int k = 8; k < 11 && root[sfn + k] != ' '; ++k)
				shortName[n++] = (char) root[sfn + k];
		}
	}
	const std::vector<uint8_t> good (root);

	/* 1. Both slots carry a checksum of some other 8.3 name. */
	root[lfn0 + 13] ^= 0x5A;
	root[lfn0 + 32 + 13] ^= 0x5A;
	vc_write (v, g.rootOff + lfn0, &root[lfn0], 64);
	expect (!list_has (v, "/", longName), "checksum mismatch: long name is not shown");
	expect (list_has (v, "/", shortName), "checksum mismatch: entry is listed under its 8.3 name");

	/* 2. Slots out of order: the run is broken even though the checksum fits. */
	root = good;
	root[lfn0 + 32] = (uint8_t) ((root[lfn0 + 32] & 0xC0) | 3); /* second slot claims seq 3, not 1 */
	vc_write (v, g.rootOff + lfn0, &root[lfn0], 64);
	expect (!list_has (v, "/", longName) && list_has (v, "/", shortName), "out-of-order slot: listed under its 8.3 name");

	/* 3. Undamaged again: the long name is back (the check is not too strict). */
	vc_write (v, g.rootOff + lfn0, &good[lfn0], 64);
	expect (list_has (v, "/", longName), "intact run: long name shown again");

	/* 4. Delete by the 8.3 name works on a broken run and frees the entry. */
	root = good;
	root[lfn0 + 13] ^= 0x01;
	root[lfn0 + 32 + 13] ^= 0x01;
	vc_write (v, g.rootOff + lfn0, &root[lfn0], 64);
	std::string shortPath = std::string ("/") + shortName;
	expect (vc_delete_file (v, shortPath.c_str ()) == VC_OK, "a file shown by its 8.3 name can be deleted by that name");
	expect (!list_has (v, "/", shortName), "and is gone");
	vc_close (v);
	unlink (src.c_str ());
	unlink (p.c_str ());
}

/* ---- #18: FAT geometry and chains -------------------------------------- */

static void test_fat_geometry_and_loops (void)
{
	printf ("FAT geometry and chains (#18)\n");
	std::string p = temp_path ("fatgeo");
	if (create (p, "FAT") != VC_OK)
	{
		expect (false, "create FAT volume");
		return;
	}
	int err = 0;
	VcVolume *v = open_vol (p, &err);
	Fat g;
	std::vector<uint8_t> boot;
	if (!v || !fat_geom (v, &g, &boot))
	{
		expect (false, "open FAT volume");
		if (v)
			vc_close (v);
		return;
	}
	const size_t fileBytes = (size_t) g.cs * 4;
	std::string src = make_src ("fat-src", fileBytes, 9);
	expect (vc_import_file (v, "/", src.c_str (), "four.bin") == VC_OK, "import a four-cluster file");
	VcDirEntry e;
	expect (list_has (v, "/", "four.bin", &e) && e.first_cluster >= 2, "file listed");
	std::string out = temp_path ("fat-out");

	/* A loop: the third cluster links back to the first. */
	uint32_t c1 = e.first_cluster;
	uint8_t link[2];
	vc_read (v, g.fatOff + (uint64_t) c1 * 2, link, 2);
	uint32_t c2 = rd16 (link);
	vc_read (v, g.fatOff + (uint64_t) c2 * 2, link, 2);
	uint32_t c3 = rd16 (link);
	uint8_t old3[2];
	vc_read (v, g.fatOff + (uint64_t) c3 * 2, old3, 2);
	wr16 (link, (uint16_t) c1);
	vc_write (v, g.fatOff + (uint64_t) c3 * 2, link, 2);
	expect (vc_export_file (v, "/four.bin", out.c_str ()) == VC_ERR_DAMAGED, "export of a looping chain is VC_ERR_DAMAGED");
	std::vector<uint8_t> buf (fileBytes);
	size_t got = 0;
	expect (vc_read_file (v, "/four.bin", buf.data (), buf.size (), &got) == VC_ERR_DAMAGED, "read of a looping chain is VC_ERR_DAMAGED");

	/* A link past the last cluster. */
	wr16 (link, 0xFFF0);
	vc_write (v, g.fatOff + (uint64_t) c3 * 2, link, 2);
	expect (vc_export_file (v, "/four.bin", out.c_str ()) == VC_ERR_DAMAGED, "export through a link past the end is VC_ERR_DAMAGED");
	vc_write (v, g.fatOff + (uint64_t) c3 * 2, old3, 2);
	expect (vc_export_file (v, "/four.bin", out.c_str ()) == VC_OK, "restored chain exports again");

	/* Boot sector values no FAT volume can have. */
	struct Bad { size_t off; int width; uint32_t value; const char *what; };
	const Bad bads[] = {
		{ 11, 2, 3000, "bytes per sector 3000" },
		{ 11, 2, 256, "bytes per sector 256" },
		{ 13, 1, 3, "sectors per cluster 3 (not a power of two)" },
		{ 22, 2, 0xFFFF, "FAT size that runs past the volume" },
		{ 14, 2, 0xFFFF, "reserved area that runs past the volume" },
		{ 16, 1, 200, "200 FATs" },
		{ 17, 2, 0, "FAT16 with no root folder entries" },
	};
	for (const Bad &b : bads)
	{
		std::vector<uint8_t> crafted (boot);
		if (b.width == 1)
			crafted[b.off] = (uint8_t) b.value;
		else
			wr16 (&crafted[b.off], (uint16_t) b.value);
		vc_write (v, 0, crafted.data (), crafted.size ());
		VcDirEntry list[8];
		int rc = vc_list_dir (v, "/", list, 8);
		char msg[160];
		snprintf (msg, sizeof (msg), "boot sector with %s: listing is refused (rc %d)", b.what, rc);
		expect (rc == VC_ERR_FORMAT, msg);
		rc = vc_import_file (v, "/", src.c_str (), "new.bin");
		snprintf (msg, sizeof (msg), "boot sector with %s: import is refused (rc %d)", b.what, rc);
		expect (rc < 0, msg);
	}
	vc_write (v, 0, boot.data (), boot.size ());
	expect (list_has (v, "/", "four.bin"), "restored boot sector lists again");
	vc_close (v);
	unlink (src.c_str ());
	unlink (out.c_str ());
	unlink (p.c_str ());
}

/* ---- exFAT helpers ------------------------------------------------------ */

struct ExG
{
	uint32_t cs, clusterCount, rootCluster;
	uint64_t fatOff, heapOff;
};

static bool ex_geom (VcVolume *v, ExG *g, std::vector<uint8_t> *bootOut = nullptr)
{
	std::vector<uint8_t> b (512);
	if (vc_read (v, 0, b.data (), 512) != VC_OK || memcmp (&b[3], "EXFAT   ", 8) != 0)
		return false;
	if (bootOut)
		*bootOut = b;
	g->cs = 512u << b[109];
	g->fatOff = (uint64_t) rd32 (&b[80]) * 512;
	g->heapOff = (uint64_t) rd32 (&b[88]) * 512;
	g->clusterCount = rd32 (&b[92]);
	g->rootCluster = rd32 (&b[96]);
	return true;
}

static uint64_t ex_off (const ExG &g, uint32_t c)
{
	return g.heapOff + (uint64_t) (c - 2) * g.cs;
}

static uint16_t ex_set_checksum (const uint8_t *set, size_t bytes)
{
	uint16_t sum = 0;
	for (size_t i = 0; i < bytes; ++i)
	{
		if (i == 2 || i == 3)
			continue;
		sum = (uint16_t) ((((uint32_t) sum << 15) | ((uint32_t) sum >> 1)) + set[i]);
	}
	return sum;
}

/* Offset of the file set (0x85) whose stream starts at `first`, in the root
 * cluster (the test volume's root is one cluster). */
static size_t ex_find_set (const std::vector<uint8_t> &root, uint32_t first)
{
	for (size_t i = 0; i + 64 <= root.size (); i += 32)
		if (root[i] == 0x85 && root[i + 32] == 0xC0 && rd32 (&root[i + 32 + 20]) == first)
			return i;
	return SIZE_MAX;
}

static void ex_put_set (VcVolume *v, const ExG &g, std::vector<uint8_t> &root, size_t at)
{
	const size_t setBytes = (size_t) (root[at + 1] + 1) * 32;
	wr16 (&root[at + 2], ex_set_checksum (&root[at], setBytes));
	vc_write (v, ex_off (g, g.rootCluster) + at, &root[at], setBytes);
}

/* ---- #58 #18: exFAT runs, chains, geometry ----------------------------- */

static void test_exfat_runs (void)
{
	printf ("exFAT runs, chains and geometry (#58 #18)\n");
	std::string p = temp_path ("ex");
	if (create (p, "exFAT") != VC_OK)
	{
		expect (false, "create exFAT volume");
		return;
	}
	int err = 0;
	VcVolume *v = open_vol (p, &err);
	ExG g;
	std::vector<uint8_t> boot;
	if (!v || !ex_geom (v, &g, &boot))
	{
		expect (false, "open exFAT volume");
		if (v)
			vc_close (v);
		return;
	}
	const size_t fileBytes = (size_t) g.cs * 3;
	std::string a = make_src ("ex-a", fileBytes, 1);
	std::string b = make_src ("ex-b", fileBytes, 77);
	expect (vc_import_file (v, "/", a.c_str (), "a.bin") == VC_OK, "import a.bin (3 clusters)");
	expect (vc_import_file (v, "/", b.c_str (), "b.bin") == VC_OK, "import b.bin (3 clusters)");
	VcDirEntry ea, eb;
	expect (list_has (v, "/", "a.bin", &ea) && list_has (v, "/", "b.bin", &eb), "both listed");
	std::string out = temp_path ("ex-out");

	std::vector<uint8_t> root (g.cs);
	vc_read (v, ex_off (g, g.rootCluster), root.data (), root.size ());
	size_t at = ex_find_set (root, ea.first_cluster);
	expect (at != SIZE_MAX && (root[at + 32 + 1] & 0x02), "a.bin is a contiguous (NoFatChain) run");
	if (at == SIZE_MAX)
	{
		vc_close (v);
		return;
	}
	const std::vector<uint8_t> good (root);

	/* #58: a.bin's size grows by two clusters. Those clusters are b.bin's
	 * when b.bin follows it, and free after b.bin is deleted. Either way
	 * they are not a.bin's allocation. */
	auto grow_a = [&] (uint64_t bytes) {
		root = good;
		wr64 (&root[at + 32 + 8], bytes);
		wr64 (&root[at + 32 + 24], bytes);
		ex_put_set (v, g, root, at);
	};
	auto restore_a = [&] () {
		root = good;
		vc_write (v, ex_off (g, g.rootCluster) + at, &root[at], (size_t) (root[at + 1] + 1) * 32);
	};
	std::vector<uint8_t> buf (fileBytes + 4 * g.cs);
	size_t got = 0;

	/* Larger than the whole heap: refused. */
	grow_a ((uint64_t) (g.clusterCount + 4) * g.cs);
	expect (vc_export_file (v, "/a.bin", out.c_str ()) == VC_ERR_DAMAGED, "size past the end of the heap: export refused");
	restore_a ();

	/* Run into free clusters: delete b.bin first. */
	expect (vc_delete_file (v, "/b.bin") == VC_OK, "delete b.bin (its clusters are now free)");
	vc_read (v, ex_off (g, g.rootCluster), root.data (), root.size ());
	/* The delete may have moved nothing in a.bin's set; re-find it. */
	at = ex_find_set (root, ea.first_cluster);
	const std::vector<uint8_t> good2 (root);
	root = good2;
	wr64 (&root[at + 32 + 8], fileBytes + 2ull * g.cs);
	wr64 (&root[at + 32 + 24], fileBytes + 2ull * g.cs);
	ex_put_set (v, g, root, at);
	int rc = vc_export_file (v, "/a.bin", out.c_str ());
	expect (rc == VC_ERR_DAMAGED, "size past its run into free clusters: export refused (#58)");
	rc = vc_read_file (v, "/a.bin", buf.data (), buf.size (), &got);
	expect (rc == VC_ERR_DAMAGED, "size past its run: read refused (#58)");
	rc = vc_delete_file (v, "/a.bin");
	expect (rc == VC_ERR_DAMAGED, "size past its run: delete frees nothing and says damaged");
	root = good2;
	vc_write (v, ex_off (g, g.rootCluster) + at, &root[at], (size_t) (root[at + 1] + 1) * 32);
	expect (vc_export_file (v, "/a.bin", out.c_str ()) == VC_OK, "restored a.bin exports again");

	/* #18: the same file as a FAT chain that loops back to its start. */
	root = good2;
	root[at + 32 + 1] = (uint8_t) (root[at + 32 + 1] & ~0x02);
	ex_put_set (v, g, root, at);
	expect (vc_export_file (v, "/a.bin", out.c_str ()) == VC_OK, "same run read through its FAT chain exports");
	uint8_t old[4], loop[4];
	const uint32_t c2 = ea.first_cluster + 1;
	vc_read (v, g.fatOff + (uint64_t) c2 * 4, old, 4);
	wr32 (loop, ea.first_cluster);
	vc_write (v, g.fatOff + (uint64_t) c2 * 4, loop, 4);
	expect (vc_export_file (v, "/a.bin", out.c_str ()) == VC_ERR_DAMAGED, "FAT chain that loops: export refused");
	expect (vc_read_file (v, "/a.bin", buf.data (), buf.size (), &got) == VC_ERR_DAMAGED, "FAT chain that loops: read refused");
	vc_write (v, g.fatOff + (uint64_t) c2 * 4, old, 4);
	root = good2;
	vc_write (v, ex_off (g, g.rootCluster) + at, &root[at], (size_t) (root[at + 1] + 1) * 32);

	/* #18: boot-sector geometry against the decrypted volume. */
	struct Bad { size_t off; uint32_t value; const char *what; };
	const Bad bads[] = {
		{ 92, 0xFFFFFF00u, "cluster count far past the volume" },
		{ 92, g.clusterCount * 4, "cluster count 4x the heap" },
		{ 88, 0x7FFFFFFFu, "heap offset past the volume" },
		{ 80, 0x7FFFFFFFu, "FAT offset past the volume" },
		{ 84, 1, "FAT too short for its clusters" },
		{ 96, g.clusterCount + 50, "root cluster outside the heap" },
		{ 88, rd32 (&boot[80]), "heap on top of the FAT" },
	};
	for (const Bad &bd : bads)
	{
		std::vector<uint8_t> crafted (boot);
		wr32 (&crafted[bd.off], bd.value);
		vc_write (v, 0, crafted.data (), crafted.size ());
		VcDirEntry list[8];
		rc = vc_list_dir (v, "/", list, 8);
		char msg[160];
		snprintf (msg, sizeof (msg), "boot sector with %s: listing is refused (rc %d)", bd.what, rc);
		expect (rc == VC_ERR_FORMAT, msg);
		rc = vc_import_file (v, "/", b.c_str (), "c.bin");
		snprintf (msg, sizeof (msg), "boot sector with %s: import is refused (rc %d)", bd.what, rc);
		expect (rc < 0, msg);
	}
	vc_write (v, 0, boot.data (), boot.size ());
	expect (list_has (v, "/", "a.bin"), "restored boot sector lists again");
	vc_close (v);
	unlink (a.c_str ());
	unlink (b.c_str ());
	unlink (out.c_str ());
	unlink (p.c_str ());
}

/* ---- #29: preview export cap ------------------------------------------ */

static void test_export_cap (void)
{
	printf ("Preview export cap (#29)\n");
	for (const char *fs : { "FAT", "exFAT" })
	{
		std::string p = temp_path ("cap");
		if (create (p, fs) != VC_OK)
		{
			expect (false, "create volume");
			continue;
		}
		int err = 0;
		VcVolume *v = open_vol (p, &err);
		std::string src = make_src ("cap-src", 3000, 5);
		std::string out = temp_path ("cap-out");
		unlink (out.c_str ());
		char msg[128];
		expect (v && vc_import_file (v, "/", src.c_str (), "c.txt") == VC_OK, "import a 3000-byte file");
		snprintf (msg, sizeof (msg), "%s: over the cap is VC_ERR_TOO_LARGE", fs);
		expect (vc_export_file_max (v, "/c.txt", out.c_str (), 2999) == VC_ERR_TOO_LARGE, msg);
		snprintf (msg, sizeof (msg), "%s: and the destination was never created", fs);
		expect (!exists (out), msg);
		snprintf (msg, sizeof (msg), "%s: exactly the cap exports", fs);
		expect (vc_export_file_max (v, "/c.txt", out.c_str (), 3000) == VC_OK, msg);
		struct stat st;
		expect (stat (out.c_str (), &st) == 0 && st.st_size == 3000, "all 3000 bytes");
		unlink (out.c_str ());
		expect (vc_export_file_max (v, "/c.txt", out.c_str (), 0) == VC_OK, "0 means no limit");
		if (v)
			vc_close (v);
		unlink (src.c_str ());
		unlink (out.c_str ());
		unlink (p.c_str ());
	}
}

/* ---- #38: nested volume must not share the outer secret ---------------- */

static int create_nested (const std::string &path, const char *pw, const char *kf,
	const char *hpw, const char *hkf, int hpim = 1)
{
	unlink (path.c_str ());
	VcCreateOptions o = {};
	o.path = path.c_str ();
	o.password = pw;
	o.password_len = strlen (pw);
	o.pim = 1;
	o.size_bytes = 8 * kMiB;
	o.cipher = "AES";
	o.kdf = "HMAC-SHA-512";
	o.filesystem = "FAT";
	const char *outerKeys[1] = { kf };
	const char *innerKeys[1] = { hkf };
	if (kf)
	{
		o.keyfiles = outerKeys;
		o.keyfile_count = 1;
	}
	o.hidden_size_bytes = 2 * kMiB;
	o.hidden_password = hpw;
	o.hidden_password_len = strlen (hpw);
	o.hidden_pim = hpim;
	if (hkf)
	{
		o.hidden_keyfiles = innerKeys;
		o.hidden_keyfile_count = 1;
	}
	return vc_create_volume (&o);
}

static void test_nested_same_secret (void)
{
	printf ("Nested volume with the outer secret (#38)\n");
	std::string k1 = temp_path ("kf1");
	std::string k2 = temp_path ("kf2");
	expect (vc_generate_keyfile (k1.c_str (), 64) == VC_OK && vc_generate_keyfile (k2.c_str (), 64) == VC_OK,
		"two keyfiles");
	std::string p = temp_path ("nest");
	expect (create_nested (p, "", k1.c_str (), "", k1.c_str ()) == VC_ERR_NESTED_SAME,
		"empty password + the same keyfile on both: refused");
	expect (!exists (p), "and no header was written (no file)");
	expect (create_nested (p, "same-pw-123456789", nullptr, "same-pw-123456789", nullptr) == VC_ERR_NESTED_SAME,
		"the same password and no keyfiles: refused");
	expect (create_nested (p, "same-pw-123456789", k1.c_str (), "same-pw-123456789", k1.c_str ()) == VC_ERR_NESTED_SAME,
		"the same password and the same keyfile: refused");
	expect (create_nested (p, "same-pw-123456789", nullptr, "same-pw-123456789", nullptr, 2) == VC_ERR_NESTED_SAME,
		"the same password with a different PIM: still refused");
	std::string padded ("same-pw-123456789");
	padded.push_back ('\0');
	{
		/* "pw" and "pw\0" are the same HMAC key. */
		unlink (p.c_str ());
		VcCreateOptions o = {};
		o.path = p.c_str ();
		o.password = "same-pw-123456789";
		o.password_len = 17;
		o.pim = 1;
		o.size_bytes = 8 * kMiB;
		o.cipher = "AES";
		o.kdf = "HMAC-SHA-512";
		o.filesystem = "FAT";
		o.hidden_size_bytes = 2 * kMiB;
		o.hidden_password = padded.data ();
		o.hidden_password_len = padded.size ();
		o.hidden_pim = 1;
		expect (vc_create_volume (&o) == VC_ERR_NESTED_SAME, "a trailing NUL is the same secret: refused");
	}
	expect (create_nested (p, "", k1.c_str (), "", k2.c_str ()) == VC_OK, "different keyfiles: created");
	expect (create_nested (p, "same-pw-123456789", k1.c_str (), "same-pw-123456789", k2.c_str ()) == VC_OK,
		"the same password with different keyfiles: created");
	expect (create_nested (p, "outer-pw-123456789", nullptr, "inner-pw-123456789", nullptr) == VC_OK,
		"different passwords: created");
	{
		VcOpenOptions o = {};
		o.path = p.c_str ();
		o.password = "inner-pw-123456789";
		o.password_len = strlen (o.password);
		o.pim = 1;
		int err = 0;
		VcVolume *v = vc_open (&o, &err);
		expect (v != nullptr, "the nested volume opens with its own password");
		if (v)
			vc_close (v);
	}
	unlink (p.c_str ());
	unlink (k1.c_str ());
	unlink (k2.c_str ());
}

int main (void)
{
	vc_runtime_prepare ();
	test_pim_range ();
	test_fat_lfn_checksum ();
	test_fat_geometry_and_loops ();
	test_exfat_runs ();
	test_export_cap ();
	test_nested_same_secret ();
	printf ("%d passed, %d failed\n", gPass, gFail);
	if (gFail)
	{
		printf ("HOSTILE METADATA TESTS FAILED\n");
		return 1;
	}
	printf ("HOSTILE METADATA TESTS PASSED\n");
	return 0;
}

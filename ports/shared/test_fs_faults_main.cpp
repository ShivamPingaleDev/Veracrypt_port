/*
 Copyright (c) 2026 Shivam Mangesh Pingale. All rights reserved.

 Governed by the Apache License 2.0 the full text of which is
 contained in the file License.txt included in VeraCrypt binary and source
 code distribution packages.

 FAT/exFAT write ordering and whole-directory reads under injected faults:
   #22 rename/delete/import must not free or drop a name before the
       replacement is on disk; failures roll back
   #50 a failed FAT read or a directory past the cap is an error, not the end
   #51 failed import/mkdir/growth frees what it allocated
   #70 import never writes a prefix of a directory over the rest of it
   #84 a failed directory write never leaves a name over freed clusters

 For every operation the test first runs it cleanly and counts its writes,
 flushes and reads. Then, on a fresh copy each time, it fails one write
 (transient), fails every write from one point on (a crash), fails one
 flush, and fails one read. After each run it closes, reopens, and checks:
   - the file tree read back through the API is the old state or the new one,
   - an independent checker in this file (it does not use VC Port's FAT or
     exFAT code) walks the decrypted filesystem: no name over a free
     cluster, no shared clusters, chain lengths match sizes, FAT copies
     agree, exFAT set checksums are right, lost clusters are counted,
   - with VC_FSCK_FAT / VC_FSCK_EXFAT set, the OS checker passes on the
     clean states (run_fs_fault_test.sh sets them).
 Leaked (lost) clusters are allowed only where the issue text allows them:
 after a crash, and when a delete has already removed the name.
*/

#include "vc_mobile.h"
#include "vc_test_faults.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

static int gFail = 0;
static int gPass = 0;
static const char kPw[] = "vcport-fault-pw";

static void expect (bool ok, const std::string &msg)
{
	if (ok)
		++gPass;
	else
		++gFail;
	if (!ok || getenv ("VC_FAULT_VERBOSE"))
		printf ("  %s  %s\n", ok ? "ok" : "FAIL", msg.c_str ());
}

static void entropy (void)
{
	for (int i = 0; i < 64; ++i)
		vc_entropy_add ("0123456789abcdef0123456789abcdef", 32);
}

static std::string tmpdir ()
{
	const char *t = getenv ("TMPDIR");
	return t && t[0] ? t : "/tmp";
}

static std::string gWork;

static std::string path_in_work (const std::string &leaf)
{
	return gWork + "/" + leaf;
}

static bool write_file (const std::string &p, const std::string &content)
{
	FILE *f = fopen (p.c_str (), "wb");
	if (!f)
		return false;
	bool ok = fwrite (content.data (), 1, content.size (), f) == content.size ();
	return fclose (f) == 0 && ok;
}

static bool read_file (const std::string &p, std::string &out)
{
	FILE *f = fopen (p.c_str (), "rb");
	if (!f)
		return false;
	out.clear ();
	char buf[65536];
	size_t n;
	while ((n = fread (buf, 1, sizeof (buf), f)) > 0)
		out.append (buf, n);
	fclose (f);
	return true;
}

static bool copy_file (const std::string &from, const std::string &to)
{
	std::string b;
	return read_file (from, b) && write_file (to, b);
}

static VcVolume *open_vol (const std::string &path)
{
	VcOpenOptions o = {};
	o.path = path.c_str ();
	o.password = kPw;
	o.password_len = strlen (kPw);
	o.pim = 1;
	int err = 0;
	return vc_open (&o, &err);
}

static int create_vol (const std::string &path, const char *fs, uint64_t size)
{
	entropy ();
	remove (path.c_str ());
	VcCreateOptions o = {};
	o.path = path.c_str ();
	o.password = kPw;
	o.password_len = strlen (kPw);
	o.pim = 1;
	o.size_bytes = size;
	o.cipher = "AES";
	o.kdf = "HMAC-SHA-512";
	o.filesystem = fs;
	return vc_create_volume (&o);
}

static bool dump_plain (VcVolume *v, std::vector<uint8_t> &img)
{
	uint64_t size = vc_size (v);
	img.assign ((size_t) size, 0);
	const size_t step = 1 << 20;
	for (uint64_t off = 0; off < size; off += step)
	{
		size_t n = (size_t) std::min<uint64_t> (step, size - off);
		if (vc_read (v, off, &img[(size_t) off], n) != VC_OK)
			return false;
	}
	return true;
}

static std::string content_for (const std::string &tag, size_t bytes)
{
	std::string s;
	s.reserve (bytes);
	uint32_t x = 2166136261u;
	for (char c : tag)
		x = (x ^ (uint8_t) c) * 16777619u;
	while (s.size () < bytes)
	{
		x = x * 1103515245u + 12345u;
		s.push_back ((char) ('a' + (x >> 16) % 26));
	}
	return s;
}

/* ---------- independent checker (does not use vc_mobile's FAT/exFAT) ---------- */

struct Report
{
	int dangling = 0;      /* a name over a free cluster, or past the volume */
	int crosslinked = 0;   /* a cluster used twice */
	int bad_length = 0;    /* chain length does not match the size */
	int fat_mismatch = 0;  /* FAT copies differ */
	int bad_checksum = 0;  /* exFAT set checksum */
	int orphans = 0;       /* long-name / secondary entries with no owner */
	int dup_names = 0;     /* two names equal ignoring case in one folder */
	int lost = 0;          /* allocated, named by nobody */
	int structure = 0;     /* anything else that makes the walk fail */
	std::string notes;
	bool clean () const
	{
		return !dangling && !crosslinked && !bad_length && !fat_mismatch && !bad_checksum && !orphans
			&& !dup_names && !lost && !structure;
	}
	bool safe () const /* what a crash may leave: only leaks */
	{
		return !dangling && !crosslinked && !bad_length && !bad_checksum && !structure;
	}
	std::string str () const
	{
		char b[256];
		snprintf (b, sizeof (b), "dangling=%d cross=%d len=%d fatdiff=%d csum=%d orphan=%d dup=%d lost=%d struct=%d",
			dangling, crosslinked, bad_length, fat_mismatch, bad_checksum, orphans, dup_names, lost, structure);
		return std::string (b) + (notes.empty () ? "" : " " + notes);
	}
};

static uint16_t rd16 (const uint8_t *p) { return (uint16_t) (p[0] | (p[1] << 8)); }
static uint32_t rd32 (const uint8_t *p) { return (uint32_t) p[0] | ((uint32_t) p[1] << 8) | ((uint32_t) p[2] << 16) | ((uint32_t) p[3] << 24); }
static uint64_t rd64 (const uint8_t *p) { return (uint64_t) rd32 (p) | ((uint64_t) rd32 (p + 4) << 32); }

static std::string lower (std::string s)
{
	for (auto &c : s)
		c = (char) tolower ((unsigned char) c);
	return s;
}

struct FatImg
{
	const std::vector<uint8_t> &img;
	uint32_t bps, spc, cs, reserved, fats, rootEnt, fatSz, rootCluster, maxc;
	uint64_t fatOff, rootOff, dataOff;
	int type; /* 12, 16, 32 */
	explicit FatImg (const std::vector<uint8_t> &i) : img (i) {}
	bool load ()
	{
		const uint8_t *b = img.data ();
		bps = rd16 (b + 11);
		spc = b[13];
		reserved = rd16 (b + 14);
		fats = b[16];
		rootEnt = rd16 (b + 17);
		uint32_t tot = rd16 (b + 19) ? rd16 (b + 19) : rd32 (b + 32);
		fatSz = rd16 (b + 22) ? rd16 (b + 22) : rd32 (b + 36);
		rootCluster = rd32 (b + 44);
		if (!bps || !spc || !fats)
			return false;
		cs = bps * spc;
		uint32_t rootSecs = (rootEnt * 32 + bps - 1) / bps;
		fatOff = (uint64_t) reserved * bps;
		rootOff = fatOff + (uint64_t) fats * fatSz * bps;
		dataOff = rootOff + (uint64_t) rootSecs * bps;
		uint32_t dataSecs = tot - (reserved + fats * fatSz + rootSecs);
		uint32_t clusters = dataSecs / spc;
		type = clusters < 4085 ? 12 : clusters < 65525 ? 16 : 32;
		maxc = clusters + 1;
		return true;
	}
	uint32_t get (int copy, uint32_t c) const
	{
		uint64_t base = fatOff + (uint64_t) copy * fatSz * bps;
		if (type == 32)
			return rd32 (&img[base + c * 4]) & 0x0FFFFFFF;
		if (type == 16)
			return rd16 (&img[base + c * 2]);
		uint16_t v = rd16 (&img[base + c + c / 2]);
		return (c & 1) ? (v >> 4) : (v & 0xFFF);
	}
	bool eof (uint32_t v) const
	{
		return type == 32 ? v >= 0x0FFFFFF8 : type == 16 ? v >= 0xFFF8 : v >= 0xFF8;
	}
	uint64_t off (uint32_t c) const { return dataOff + (uint64_t) (c - 2) * cs; }
};

/* Walk a chain, marking clusters used. Returns the list, or empty on error. */
static std::vector<uint32_t> fat_chain (const FatImg &f, uint32_t first, std::vector<uint8_t> &used, Report &r)
{
	std::vector<uint32_t> out;
	uint32_t c = first;
	while (true)
	{
		if (c < 2 || c > f.maxc)
		{
			r.dangling++;
			return out;
		}
		if (f.get (0, c) == 0)
		{
			r.dangling++;
			return out;
		}
		if (used[c])
		{
			r.crosslinked++;
			return out;
		}
		used[c] = 1;
		out.push_back (c);
		uint32_t n = f.get (0, c);
		if (f.eof (n))
			return out;
		c = n;
	}
}

static uint8_t lfn_sum (const uint8_t *s)
{
	uint8_t sum = 0;
	for (int i = 0; i < 11; ++i)
		sum = (uint8_t) (((sum & 1) << 7) + (sum >> 1) + s[i]);
	return sum;
}

static void fat_walk (const FatImg &f, const std::vector<uint8_t> &dir, std::vector<uint8_t> &used, Report &r, int depth)
{
	if (depth > 16)
	{
		r.structure++;
		return;
	}
	std::set<std::string> names;
	int lfnPending = 0;
	int lfnSum = -1;
	std::string lfnName;
	for (size_t i = 0; i + 32 <= dir.size (); i += 32)
	{
		const uint8_t *e = &dir[i];
		if (e[0] == 0)
			break;
		if (e[0] == 0xE5)
		{
			if (lfnPending)
				r.orphans++;
			lfnPending = 0;
			continue;
		}
		if (e[11] == 0x0F)
		{
			if (e[0] & 0x40)
			{
				if (lfnPending)
					r.orphans++;
				lfnPending = e[0] & 0x3F;
				lfnSum = e[13];
				lfnName.clear ();
			}
			else if (!lfnPending)
				r.orphans++;
			std::string piece;
			const int offs[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };
			for (int k = 0; k < 13; ++k)
			{
				uint16_t ch = rd16 (e + offs[k]);
				if (ch == 0 || ch == 0xFFFF)
					break;
				piece.push_back (ch < 128 ? (char) ch : '?');
			}
			lfnName = piece + lfnName;
			continue;
		}
		if (e[11] & 0x08)
		{
			lfnPending = 0;
			continue;
		}
		std::string shortName ((const char *) e, 11);
		if (lfnPending && lfnSum != lfn_sum (e))
			r.orphans++;
		std::string name = lfnPending ? lfnName : shortName;
		lfnPending = 0;
		if (e[0] == '.')
			continue;
		if (!names.insert (lower (name)).second)
			r.dup_names++;
		uint32_t first = rd16 (e + 26) | ((uint32_t) rd16 (e + 20) << 16);
		uint32_t size = rd32 (e + 28);
		bool isDir = (e[11] & 0x10) != 0;
		if (!isDir)
		{
			if (size == 0)
			{
				if (first != 0)
					r.bad_length++;
				continue;
			}
			auto ch = fat_chain (f, first, used, r);
			if (ch.size () != (size + f.cs - 1) / f.cs)
			{
				r.bad_length++;
				r.notes += " len(" + name + ")";
			}
		}
		else
		{
			auto ch = fat_chain (f, first, used, r);
			if (ch.empty ())
				continue;
			std::vector<uint8_t> sub;
			for (uint32_t c : ch)
				sub.insert (sub.end (), f.img.begin () + f.off (c), f.img.begin () + f.off (c) + f.cs);
			fat_walk (f, sub, used, r, depth + 1);
		}
	}
	if (lfnPending)
		r.orphans++;
}

static Report check_fat (const std::vector<uint8_t> &img, bool fatCopiesMustAgree)
{
	Report r;
	FatImg f (img);
	if (!f.load ())
	{
		r.structure++;
		return r;
	}
	std::vector<uint8_t> used (f.maxc + 1, 0);
	std::vector<uint8_t> root;
	if (f.type == 32)
	{
		auto ch = fat_chain (f, f.rootCluster, used, r);
		for (uint32_t c : ch)
			root.insert (root.end (), img.begin () + f.off (c), img.begin () + f.off (c) + f.cs);
	}
	else
		root.assign (img.begin () + f.rootOff, img.begin () + f.rootOff + f.rootEnt * 32);
	fat_walk (f, root, used, r, 0);
	for (uint32_t c = 2; c <= f.maxc; ++c)
	{
		uint32_t v = f.get (0, c);
		if (v != 0 && !used[c])
			r.lost++;
		if (f.fats > 1 && v != f.get (1, c))
			r.fat_mismatch++;
	}
	if (!fatCopiesMustAgree)
		r.fat_mismatch = 0;
	return r;
}

struct ExImg
{
	const std::vector<uint8_t> &img;
	uint64_t fatOff, heapOff;
	uint32_t clusters, root, cs;
	uint32_t bitmapCluster = 0;
	explicit ExImg (const std::vector<uint8_t> &i) : img (i) {}
	bool load ()
	{
		const uint8_t *b = img.data ();
		if (memcmp (b + 3, "EXFAT   ", 8) != 0)
			return false;
		fatOff = (uint64_t) rd32 (b + 80) << b[108];
		heapOff = (uint64_t) rd32 (b + 88) << b[108];
		clusters = rd32 (b + 92);
		root = rd32 (b + 96);
		cs = 1u << (b[108] + b[109]);
		return true;
	}
	uint32_t fat (uint32_t c) const { return rd32 (&img[fatOff + (uint64_t) c * 4]); }
	uint64_t off (uint32_t c) const { return heapOff + (uint64_t) (c - 2) * cs; }
	bool bit (uint32_t c) const
	{
		uint32_t b = c - 2;
		return (img[off (bitmapCluster) + b / 8] >> (b % 8)) & 1;
	}
	bool in (uint32_t c) const { return c >= 2 && c < clusters + 2; }
};

static std::vector<uint32_t> ex_chain (const ExImg &x, uint32_t first, uint64_t n, bool noFat, std::vector<uint8_t> &used,
	Report &r, bool checkBitmap = true)
{
	std::vector<uint32_t> out;
	uint32_t c = first;
	for (uint64_t i = 0; n == 0 || i < n; ++i)
	{
		if (!x.in (c))
		{
			r.dangling++;
			return out;
		}
		if (checkBitmap && !x.bit (c))
		{
			r.dangling++;
			return out;
		}
		if (used[c])
		{
			r.crosslinked++;
			return out;
		}
		used[c] = 1;
		out.push_back (c);
		if (n && i + 1 == n)
			break;
		if (noFat)
			c++;
		else
		{
			uint32_t nx = x.fat (c);
			if (nx == 0xFFFFFFFF)
			{
				if (n)
					r.bad_length++;
				break;
			}
			c = nx;
		}
	}
	return out;
}

static uint16_t ex_sum (const uint8_t *set, size_t bytes)
{
	uint16_t s = 0;
	for (size_t i = 0; i < bytes; ++i)
	{
		if (i == 2 || i == 3)
			continue;
		s = (uint16_t) ((((uint32_t) s << 15) | ((uint32_t) s >> 1)) + set[i]);
	}
	return s;
}

static void ex_walk (const ExImg &x, const std::vector<uint8_t> &dir, std::vector<uint8_t> &used, Report &r, int depth)
{
	if (depth > 16)
	{
		r.structure++;
		return;
	}
	std::set<std::string> names;
	for (size_t i = 0; i + 32 <= dir.size ();)
	{
		uint8_t t = dir[i];
		if (t == 0)
			break;
		if (t == 0xC0 || t == 0xC1)
		{
			r.orphans++;
			i += 32;
			continue;
		}
		if (t != 0x85)
		{
			i += 32;
			continue;
		}
		size_t setBytes = 32u * (1u + dir[i + 1]);
		if (i + setBytes > dir.size () || dir[i + 1] < 2 || dir[i + 32] != 0xC0)
		{
			r.structure++;
			i += 32;
			continue;
		}
		if (ex_sum (&dir[i], setBytes) != rd16 (&dir[i + 2]))
		{
			r.bad_checksum++;
			i += setBytes;
			continue;
		}
		const uint8_t *st = &dir[i + 32];
		std::string name;
		size_t nlen = st[3];
		for (size_t s = 2; s * 32 < setBytes && name.size () < nlen; ++s)
		{
			const uint8_t *e = &dir[i + s * 32];
			for (int k = 0; k < 15 && name.size () < nlen; ++k)
			{
				uint16_t ch = rd16 (e + 2 + k * 2);
				name.push_back (ch < 128 ? (char) ch : '?');
			}
		}
		if (!names.insert (lower (name)).second)
			r.dup_names++;
		bool isDir = (rd16 (&dir[i + 4]) & 0x10) != 0;
		bool noFat = (st[1] & 0x02) != 0;
		uint32_t first = rd32 (st + 20);
		uint64_t len = rd64 (st + 24);
		if (len && first)
		{
			uint64_t n = (len + x.cs - 1) / x.cs;
			auto ch = ex_chain (x, first, n, noFat, used, r);
			if (ch.size () != n)
				r.bad_length++;
			else if (isDir)
			{
				std::vector<uint8_t> sub;
				for (uint32_t c : ch)
					sub.insert (sub.end (), x.img.begin () + x.off (c), x.img.begin () + x.off (c) + x.cs);
				sub.resize ((size_t) len);
				ex_walk (x, sub, used, r, depth + 1);
			}
		}
		i += setBytes;
	}
}

static Report check_exfat (const std::vector<uint8_t> &img)
{
	Report r;
	ExImg x (img);
	if (!x.load ())
	{
		r.structure++;
		return r;
	}
	std::vector<uint8_t> used (x.clusters + 2, 0);
	/* Root chain first, without the bitmap (it is not known yet). */
	std::vector<uint32_t> rootCh;
	{
		Report tmp;
		rootCh = ex_chain (x, x.root, 0, false, used, tmp, false);
		if (tmp.dangling || tmp.crosslinked)
		{
			r.structure++;
			return r;
		}
	}
	std::vector<uint8_t> root;
	for (uint32_t c : rootCh)
		root.insert (root.end (), img.begin () + x.off (c), img.begin () + x.off (c) + x.cs);
	uint32_t upCluster = 0;
	uint64_t bmLen = 0, upLen = 0;
	for (size_t i = 0; i + 32 <= root.size () && root[i]; i += 32)
	{
		if (root[i] == 0x81)
		{
			x.bitmapCluster = rd32 (&root[i + 20]);
			bmLen = rd64 (&root[i + 24]);
		}
		if (root[i] == 0x82)
		{
			upCluster = rd32 (&root[i + 20]);
			upLen = rd64 (&root[i + 24]);
		}
	}
	if (!x.bitmapCluster)
	{
		r.structure++;
		return r;
	}
	for (uint32_t c : rootCh)
		if (!x.bit (c))
			r.dangling++;
	ex_chain (x, x.bitmapCluster, (bmLen + x.cs - 1) / x.cs, false, used, r);
	if (upCluster)
		ex_chain (x, upCluster, (upLen + x.cs - 1) / x.cs, false, used, r);
	ex_walk (x, root, used, r, 0);
	for (uint32_t c = 2; c < x.clusters + 2; ++c)
		if (x.bit (c) && !used[c])
			r.lost++;
	return r;
}

/* ---------- state through the API ---------- */

typedef std::map<std::string, std::string> Tree; /* path -> content, "<dir>" for folders */

static bool read_tree (VcVolume *v, const std::string &dir, Tree &out, int depth = 0)
{
	if (depth > 8)
		return false;
	std::vector<VcDirEntry> e (4096);
	int n = vc_list_dir (v, dir.c_str (), e.data (), (int) e.size ());
	if (n < 0)
		return false;
	for (int i = 0; i < n; ++i)
	{
		std::string p = (dir == "/" ? "/" : dir + "/") + e[i].name;
		if (e[i].is_dir)
		{
			out[p] = "<dir>";
			if (!read_tree (v, p, out, depth + 1))
				return false;
		}
		else
		{
			std::string buf ((size_t) e[i].size, '\0');
			size_t got = 0;
			if (e[i].size && vc_read_file (v, p.c_str (), &buf[0], buf.size (), &got) != VC_OK)
				return false;
			if (got != buf.size ())
				return false;
			out[p] = buf;
		}
	}
	return true;
}

/* ---------- scenarios ---------- */

struct Fs
{
	std::string label;   /* FAT12, FAT16, FAT32, exFAT */
	std::string tmpl;    /* container with the base content */
	bool exfat = false;
	uint32_t cluster = 0;
};

static std::string gFsckFat, gFsckExfat;

static bool fsck_ok (const Fs &fs, const std::vector<uint8_t> &img, std::string &why)
{
	const std::string &cmd = fs.exfat ? gFsckExfat : gFsckFat;
	if (cmd.empty ())
		return true;
	std::string p = path_in_work ("fsck.img");
	if (!write_file (p, std::string (img.begin (), img.end ())))
	{
		why = "could not write image";
		return false;
	}
	std::string full = cmd + " '" + p + "' >'" + p + ".log' 2>&1";
	int rc = system (full.c_str ());
	if (rc != 0)
	{
		read_file (p + ".log", why);
		if (why.size () > 600)
			why = why.substr (0, 600);
		why = "(exit " + std::to_string (rc) + ") " + why;
		const char *keep = getenv ("VC_FAULT_KEEP");
		if (keep && keep[0])
		{
			static int n = 0;
			copy_file (p, std::string (keep) + "/fsck-fail-" + std::to_string (n++) + ".img");
		}
	}
	remove ((p + ".log").c_str ());
	remove (p.c_str ());
	return rc == 0;
}

static Report check_img (const Fs &fs, const std::vector<uint8_t> &img, bool strictFatCopies)
{
	return fs.exfat ? check_exfat (img) : check_fat (img, strictFatCopies);
}

struct Op
{
	std::string name;
	std::function<int (VcVolume *)> run;
	std::function<void (Tree &)> apply; /* old state -> new state */
	bool leaks_after_name_gone = false; /* delete/rmdir */
	bool may_duplicate_on_crash = false; /* two-step rename */
};

/* Open a fresh copy of the template, run `op` with a fault armed, close,
 * reopen and look. Returns false when the volume would not reopen. */
struct Outcome
{
	int rc = 0;
	Tree tree;
	bool treeOk = false;
	std::vector<uint8_t> img;
};

static bool run_once (const Fs &fs, const Op &op, int kind, long at, int sticky, Outcome &out)
{
	std::string work = path_in_work ("work.hc");
	if (!copy_file (fs.tmpl, work))
		return false;
	VcVolume *v = open_vol (work);
	if (!v)
		return false;
	vc_testing_reset_io ();
	if (kind >= 0)
		vc_testing_fail_io (kind, at, sticky);
	out.rc = op.run (v);
	vc_testing_reset_io ();
	vc_close (v);
	v = open_vol (work);
	if (!v)
		return false;
	out.tree.clear ();
	out.treeOk = read_tree (v, "/", out.tree);
	bool ok = dump_plain (v, out.img);
	vc_close (v);
	return ok;
}

static std::string desc (const Fs &fs, const Op &op, const char *mode, long k)
{
	char b[64];
	snprintf (b, sizeof (b), " %s #%ld", mode, k);
	return fs.label + " " + op.name + b;
}

static void sweep (const Fs &fs, const Op &op, const Tree &before)
{
	Tree after = before;
	op.apply (after);

	/* Clean run: counts, and the result itself. */
	std::string work = path_in_work ("work.hc");
	long writes = 0, flushes = 0, reads = 0;
	{
		copy_file (fs.tmpl, work);
		VcVolume *v = open_vol (work);
		expect (v != nullptr, fs.label + " " + op.name + ": template opens");
		if (!v)
			return;
		vc_testing_reset_io ();
		int rc = op.run (v);
		writes = vc_testing_io_count (VC_IO_WRITE);
		flushes = vc_testing_io_count (VC_IO_FLUSH);
		reads = vc_testing_io_count (VC_IO_READ);
		vc_close (v);
		expect (rc == VC_OK, fs.label + " " + op.name + ": clean run succeeds (rc " + std::to_string (rc) + ")");
	}
	Outcome clean;
	if (!run_once (fs, op, -1, 0, 0, clean))
	{
		expect (false, fs.label + " " + op.name + ": clean run reopens");
		return;
	}
	expect (clean.treeOk && clean.tree == after, fs.label + " " + op.name + ": clean run gives the new tree");
	Report cr = check_img (fs, clean.img, true);
	expect (cr.clean (), fs.label + " " + op.name + ": clean run checks clean (" + cr.str () + ")");
	std::string why;
	bool fsckOk = fsck_ok (fs, clean.img, why);
	expect (fsckOk, fs.label + " " + op.name + ": OS fsck passes the clean run " + why);

	int cases = 0, leaks = 0;
	auto judge = [&] (const char *mode, long k, bool crash, const Outcome &o) {
		++cases;
		std::string d = desc (fs, op, mode, k);
		bool isOld = o.treeOk && o.tree == before;
		bool isNew = o.treeOk && o.tree == after;
		Report r = check_img (fs, o.img, !crash);
		if (crash)
		{
			/* A crash may leave the old or the new tree and lost clusters,
			 * never a name over freed space, shared clusters, or a torn set. */
			bool dupOk = op.may_duplicate_on_crash;
			bool okTree = isOld || isNew;
			if (!okTree && dupOk && o.treeOk)
			{
				/* Both names over one chain: the only extra state allowed. */
				Tree both = after;
				for (auto &kv : before)
					both[kv.first] = kv.second;
				okTree = o.tree == both;
			}
			expect (okTree, d + ": tree is old or new");
			Report rr = r;
			if (dupOk && okTree && !isOld && !isNew)
			{
				/* Both names over one chain: the checker sees the second
				 * walk of that chain as shared and short. */
				rr.crosslinked = 0;
				rr.bad_length = 0;
			}
			rr.orphans = 0;
			expect (rr.safe (), d + ": only leaks after a crash (" + r.str () + ")");
			if (r.lost)
				++leaks;
			return;
		}
		/* One failed write, flush or read: the call reports it and the
		 * volume is as before, or (delete/rmdir, after the name went) as after
		 * with at most lost clusters. */
		if (o.rc == VC_OK)
		{
			expect (isNew, d + ": rc 0 means the new tree");
			expect (r.clean (), d + ": rc 0 checks clean (" + r.str () + ")");
			return;
		}
		if (isOld)
		{
			expect (r.clean (), d + ": rolled back cleanly, no lost clusters (" + r.str () + ")");
			return;
		}
		if (isNew && op.leaks_after_name_gone)
		{
			Report rr = r;
			rr.lost = 0;
			rr.fat_mismatch = 0;
			expect (rr.clean (), d + ": name gone, only lost clusters (" + r.str () + ")");
			if (r.lost)
				++leaks;
			return;
		}
		if (isNew)
		{
			/* The new name landed but the flush after it failed: the call
			 * must not have freed anything under it. */
			expect (r.clean (), d + ": new tree with error rc checks clean (" + r.str () + ")");
			return;
		}
		expect (false, d + ": tree is neither old nor new (rc " + std::to_string (o.rc) + ")");
	};

	for (long k = 0; k < writes; ++k)
	{
		Outcome o;
		if (!run_once (fs, op, VC_IO_WRITE, k, 0, o))
		{
			expect (false, desc (fs, op, "write", k) + ": reopens");
			continue;
		}
		expect (o.rc != VC_OK, desc (fs, op, "write", k) + ": failed write is reported");
		judge ("write", k, false, o);
	}
	for (long k = 0; k < writes; ++k)
	{
		Outcome o;
		if (!run_once (fs, op, VC_IO_WRITE, k, 1, o))
		{
			expect (false, desc (fs, op, "crash", k) + ": reopens");
			continue;
		}
		judge ("crash", k, true, o);
	}
	for (long k = 0; k < flushes; ++k)
	{
		Outcome o;
		if (!run_once (fs, op, VC_IO_FLUSH, k, 0, o))
		{
			expect (false, desc (fs, op, "flush", k) + ": reopens");
			continue;
		}
		expect (o.rc != VC_OK, desc (fs, op, "flush", k) + ": failed flush is reported");
		judge ("flush", k, false, o);
	}
	/* Reads: about 12 points spread over the call (each case opens the
	 * volume twice, and the KDF dominates the run time). */
	long step = reads > 12 ? reads / 12 : 1;
	for (long k = 0; k < reads; k += step)
	{
		Outcome o;
		if (!run_once (fs, op, VC_IO_READ, k, 0, o))
		{
			expect (false, desc (fs, op, "read", k) + ": reopens");
			continue;
		}
		judge ("read", k, false, o);
	}
	printf ("  %-6s %-34s writes %3ld flushes %2ld reads %5ld  cases %4d  leak-allowed %d\n",
		fs.label.c_str (), op.name.c_str (), writes, flushes, reads, cases, leaks);
}

/* ---------- building the base volumes ---------- */

static int import_text (VcVolume *v, const char *dir, const char *name, const std::string &content)
{
	std::string src = path_in_work ("src.bin");
	write_file (src, content);
	int rc = vc_import_file (v, dir, src.c_str (), name);
	remove (src.c_str ());
	return rc;
}

static uint32_t cluster_size_of (VcVolume *v, bool exfat)
{
	uint8_t b[512];
	if (vc_read (v, 0, b, sizeof (b)) != VC_OK)
		return 0;
	if (exfat)
		return 1u << (b[108] + b[109]);
	return (uint32_t) rd16 (b + 11) * b[13];
}

/* Base content, the same on every filesystem:
 *   /keep.txt                         untouched by every op
 *   /D/  many long names (several clusters), victim.txt, old name.txt, sub/
 *   /G/  exactly full: the next name needs a new cluster
 */
static bool populate (VcVolume *v, const Fs &fs, Tree &t)
{
	int rc = 0;
	const uint32_t cs = fs.cluster;
	t.clear ();
	auto put = [&] (const char *dir, const char *name, size_t bytes) {
		std::string p = std::string (dir) == "/" ? std::string ("/") + name : std::string (dir) + "/" + name;
		std::string c = content_for (p, bytes);
		rc |= import_text (v, dir, name, c);
		t[p] = c;
	};
	put ("/", "keep.txt", cs * 2 + 7);
	rc |= vc_mkdir (v, "/", "D");
	t["/D"] = "<dir>";
	/* Enough long names that /D spans several clusters. */
	const int many = fs.exfat ? (int) (cs / 32 / 4) + 8 : (int) (cs / 32) + 8;
	for (int i = 0; i < many; ++i)
	{
		char n[80];
		snprintf (n, sizeof (n), "member %03d of a folder with long names.txt", i);
		put ("/D", n, 10 + i);
	}
	put ("/D", "victim.txt", cs * 3 - 1);
	put ("/D", "old name.txt", cs + 3);
	rc |= vc_mkdir (v, "/D", "sub");
	t["/D/sub"] = "<dir>";
	rc |= vc_mkdir (v, "/", "G");
	t["/G"] = "<dir>";
	/* FAT: ". .." plus 2 slots per short long-name file. exFAT: 3 per set. */
	const int fill = fs.exfat ? (int) (cs / 32) / 3 : ((int) (cs / 32) - 2) / 2;
	for (int i = 0; i < fill; ++i)
	{
		char n[16];
		snprintf (n, sizeof (n), "g%03d.txt", i);
		put ("/G", n, 1);
	}
	return rc == 0;
}

static bool make_fat32 (const std::string &container, uint64_t size)
{
	/* An independent formatter writes the FAT32 layout over the plaintext
	 * area, so FAT32 (which VC Port does not create) is covered too. */
	if (create_vol (container, "FAT", size) != VC_OK)
		return false;
	VcVolume *v = open_vol (container);
	if (!v)
		return false;
	uint64_t plain = vc_size (v);
	std::string img = path_in_work ("fat32.img");
	remove (img.c_str ());
	char cmd[2048];
	snprintf (cmd, sizeof (cmd),
		"(command -v mkfs.fat >/dev/null && truncate -s %llu '%s' && mkfs.fat -F 32 -s 1 -S 512 '%s' >/dev/null 2>&1)"
		/* macOS newfs_msdos formats devices only: attach the file first. */
		" || (command -v newfs_msdos >/dev/null && dd if=/dev/zero of='%s' bs=1 count=0 seek=%llu 2>/dev/null"
		" && d=$(hdiutil attach -nomount -imagekey diskimage-class=CRawDiskImage '%s' | awk 'NR==1{print $1}')"
		" && [ -n \"$d\" ] && { newfs_msdos -F 32 -S 512 -c 1 \"$d\" >/dev/null 2>&1; r=$?; hdiutil detach \"$d\" >/dev/null 2>&1; [ $r = 0 ]; })",
		(unsigned long long) plain, img.c_str (), img.c_str (), img.c_str (), (unsigned long long) plain, img.c_str ());
	bool ok = system (cmd) == 0;
	std::string bytes;
	if (ok)
		ok = read_file (img, bytes) && bytes.size () == plain;
	if (ok)
		ok = vc_write (v, 0, bytes.data (), bytes.size ()) == VC_OK;
	vc_close (v);
	remove (img.c_str ());
	return ok;
}

/* ---------- targeted checks for #50 #70 ---------- */

static bool same_container (const std::string &a, const std::string &b)
{
	std::string x, y;
	return read_file (a, x) && read_file (b, y) && x == y;
}

/* FAT: make /D's chain longer than any valid directory (65536 entries) by
 * linking free zeroed clusters behind it, with a name in the last one. */
static void fat_past_cap (const Fs &fs)
{
	printf ("\n%s directory past the cap is refused, not cut (#50 #70)\n", fs.label.c_str ());
	std::string work = path_in_work ("cap.hc");
	copy_file (fs.tmpl, work);
	VcVolume *v = open_vol (work);
	if (!v)
	{
		expect (false, "cap: opens");
		return;
	}
	std::vector<uint8_t> img;
	dump_plain (v, img);
	FatImg f (img);
	f.load ();
	VcDirEntry e[64];
	int n = vc_list_dir (v, "/", e, 64);
	uint32_t dFirst = 0;
	for (int i = 0; i < n; ++i)
		if (strcmp (e[i].name, "G") == 0)
			dFirst = e[i].first_cluster;
	expect (dFirst >= 2, "cap: found /G");
	const uint32_t need = (65536 * 32) / f.cs + 1;
	uint32_t tail = dFirst;
	while (!f.eof (f.get (0, tail)))
		tail = f.get (0, tail);
	std::vector<uint32_t> run;
	for (uint32_t c = 2; c <= f.maxc && run.size () < need; ++c)
		if (f.get (0, c) == 0)
			run.push_back (c);
	if (run.size () < need)
	{
		printf ("  (volume too small for the cap check, skipped)\n");
		vc_close (v);
		return;
	}
	auto poke = [&] (uint32_t c, uint32_t val) {
		for (uint32_t k = 0; k < f.fats; ++k)
		{
			uint64_t base = f.fatOff + (uint64_t) k * f.fatSz * f.bps;
			if (f.type == 32)
			{
				uint8_t b[4] = { (uint8_t) val, (uint8_t) (val >> 8), (uint8_t) (val >> 16), (uint8_t) ((val >> 24) & 0x0F) };
				vc_write (v, base + c * 4, b, 4);
			}
			else if (f.type == 16)
			{
				uint8_t b[2] = { (uint8_t) val, (uint8_t) (val >> 8) };
				vc_write (v, base + c * 2, b, 2);
			}
			else
			{
				uint8_t b[2];
				vc_read (v, base + c + c / 2, b, 2);
				uint16_t old = rd16 (b);
				uint16_t neu = (c & 1) ? (uint16_t) ((old & 0x000F) | ((val & 0xFFF) << 4)) : (uint16_t) ((old & 0xF000) | (val & 0xFFF));
				b[0] = (uint8_t) neu;
				b[1] = (uint8_t) (neu >> 8);
				vc_write (v, base + c + c / 2, b, 2);
			}
		}
	};
	std::vector<uint8_t> z (f.cs, 0);
	uint32_t prev = tail;
	for (uint32_t c : run)
	{
		vc_write (v, f.off (c), z.data (), z.size ());
		poke (prev, c);
		prev = c;
	}
	poke (prev, f.type == 32 ? 0x0FFFFFFF : f.type == 16 ? 0xFFFF : 0xFFF);
	/* A short entry "LATE    TXT" in the last cluster, past 2 MiB. */
	uint8_t ent[32] = {};
	memcpy (ent, "LATE    TXT", 11);
	ent[11] = 0x20;
	vc_write (v, f.off (run.back ()), ent, 32);
	vc_flush_volume (v);
	vc_close (v);
	std::string snap = path_in_work ("cap-before.hc");
	copy_file (work, snap);

	v = open_vol (work);
	VcDirEntry big[256];
	int ln = vc_list_dir (v, "/G", big, 256);
	expect (ln == VC_ERR_DAMAGED, "cap: listing the folder says damaged (" + std::to_string (ln) + ")");
	std::string src = path_in_work ("late.txt");
	write_file (src, "a second LATE.TXT must not appear");
	int rc = vc_import_file (v, "/G", src.c_str (), "LATE.TXT");
	expect (rc == VC_ERR_DAMAGED, "cap: import of a name that exists past the cap is refused (" + std::to_string (rc) + ")");
	rc = vc_import_file (v, "/G", src.c_str (), "fresh.txt");
	expect (rc == VC_ERR_DAMAGED, "cap: import into the folder is refused (" + std::to_string (rc) + ")");
	rc = vc_mkdir (v, "/G", "nd");
	expect (rc == VC_ERR_DAMAGED, "cap: mkdir in the folder is refused (" + std::to_string (rc) + ")");
	rc = vc_rename (v, "/G/g000.txt", "g000 renamed.txt");
	expect (rc == VC_ERR_DAMAGED, "cap: rename in the folder is refused (" + std::to_string (rc) + ")");
	rc = vc_delete_file (v, "/G/g000.txt");
	expect (rc == VC_ERR_DAMAGED, "cap: delete in the folder is refused (" + std::to_string (rc) + ")");
	rc = vc_rmdir (v, "/G");
	expect (rc == VC_ERR_DAMAGED, "cap: rmdir of the folder is refused (" + std::to_string (rc) + ")");
	vc_close (v);
	remove (src.c_str ());
	expect (same_container (work, snap), "cap: container bytes unchanged by every refused call");
}

/* FAT and exFAT: a link inside a folder's chain that points at a free
 * cluster, and one that loops, are damage, not the end of the folder. */
static void broken_links (const Fs &fs)
{
	printf ("\n%s broken folder links are refused (#50)\n", fs.label.c_str ());
	for (int mode = 0; mode < 2; ++mode)
	{
		std::string work = path_in_work ("link.hc");
		copy_file (fs.tmpl, work);
		VcVolume *v = open_vol (work);
		std::vector<uint8_t> img;
		dump_plain (v, img);
		VcDirEntry e[64];
		int n = vc_list_dir (v, "/", e, 64);
		uint32_t dFirst = 0;
		for (int i = 0; i < n; ++i)
			if (strcmp (e[i].name, "D") == 0)
				dFirst = e[i].first_cluster;
		/* /D spans several clusters. Break the link out of its first one. */
		uint64_t at;
		uint8_t b[4];
		int width;
		uint32_t val;
		if (fs.exfat)
		{
			ExImg x (img);
			x.load ();
			at = x.fatOff + (uint64_t) dFirst * 4;
			width = 4;
			val = mode == 0 ? 0 : dFirst;
			/* /D was made contiguous (NoFatChain): its first set must be
			 * switched to FAT-chain mode for the link to matter. Use the
			 * root instead, which is always FAT-chained. */
			at = x.fatOff + (uint64_t) x.root * 4;
			val = mode == 0 ? 0 : x.root;
		}
		else
		{
			FatImg f (img);
			f.load ();
			width = f.type == 32 ? 4 : 2;
			at = f.fatOff + (uint64_t) dFirst * (f.type == 32 ? 4 : 2);
			val = mode == 0 ? 0 : dFirst;
			if (f.type == 12)
			{
				vc_close (v);
				printf ("  (FAT12 links are 12-bit; covered by FAT16/FAT32)\n");
				return;
			}
		}
		b[0] = (uint8_t) val;
		b[1] = (uint8_t) (val >> 8);
		b[2] = (uint8_t) (val >> 16);
		b[3] = (uint8_t) (val >> 24);
		vc_write (v, at, b, (size_t) width);
		if (!fs.exfat)
		{
			FatImg f (img);
			f.load ();
			vc_write (v, at + (uint64_t) f.fatSz * f.bps, b, (size_t) width);
		}
		vc_flush_volume (v);
		vc_close (v);
		std::string snap = path_in_work ("link-before.hc");
		copy_file (work, snap);
		v = open_vol (work);
		const char *what = mode == 0 ? "a free link" : "a loop";
		const char *dir = fs.exfat ? "/" : "/D";
		std::string src = path_in_work ("x.txt");
		write_file (src, "x");
		VcDirEntry big[512];
		int rc = vc_list_dir (v, dir, big, 512);
		if (fs.exfat)
			expect (rc < 0, fs.label + " " + what + " in the root: open/list fails (" + std::to_string (rc) + ")");
		else
			expect (rc == VC_ERR_DAMAGED, fs.label + " " + what + ": list says damaged (" + std::to_string (rc) + ")");
		rc = vc_import_file (v, dir, src.c_str (), "x.txt");
		expect (rc < 0, fs.label + " " + what + ": import refused (" + std::to_string (rc) + ")");
		if (!fs.exfat)
		{
			rc = vc_rmdir (v, "/D/sub");
			expect (rc < 0, fs.label + " " + what + ": rmdir of a child refused (" + std::to_string (rc) + ")");
		}
		if (v)
			vc_close (v);
		remove (src.c_str ());
		expect (same_container (work, snap), fs.label + " " + what + ": container unchanged");
	}
}

/* exFAT: a root chain longer than the 8 MiB read cap is refused (#70). */
static void exfat_root_past_cap (const Fs &fs)
{
	printf ("\n%s root past the read cap is refused (#70)\n", fs.label.c_str ());
	std::string work = path_in_work ("excap.hc");
	copy_file (fs.tmpl, work);
	VcVolume *v = open_vol (work);
	std::vector<uint8_t> img;
	dump_plain (v, img);
	ExImg x (img);
	x.load ();
	const uint32_t need = (uint32_t) ((8u << 20) / x.cs) + 1;
	uint32_t tail = x.root;
	while (x.fat (tail) != 0xFFFFFFFF)
		tail = x.fat (tail);
	/* bitmap location */
	std::vector<uint32_t> rootCh;
	{
		std::vector<uint8_t> used (x.clusters + 2, 0);
		Report tmp;
		rootCh = ex_chain (x, x.root, 0, false, used, tmp, false);
	}
	for (size_t i = 0; i + 32 <= x.cs; i += 32)
		if (img[x.off (x.root) + i] == 0x81)
			x.bitmapCluster = rd32 (&img[x.off (x.root) + i + 20]);
	std::vector<uint32_t> run;
	for (uint32_t c = 2; c < x.clusters + 2 && run.size () < need; ++c)
		if (!x.bit (c))
			run.push_back (c);
	if (run.size () < need)
	{
		printf ("  (volume too small, skipped)\n");
		vc_close (v);
		return;
	}
	std::vector<uint8_t> z (x.cs, 0);
	uint32_t prev = tail;
	for (uint32_t c : run)
	{
		vc_write (v, x.off (c), z.data (), z.size ());
		uint8_t b[4] = { (uint8_t) c, (uint8_t) (c >> 8), (uint8_t) (c >> 16), (uint8_t) (c >> 24) };
		vc_write (v, x.fatOff + (uint64_t) prev * 4, b, 4);
		uint32_t bit = c - 2;
		uint8_t m = 0;
		vc_read (v, x.off (x.bitmapCluster) + bit / 8, &m, 1);
		m = (uint8_t) (m | (1u << (bit % 8)));
		vc_write (v, x.off (x.bitmapCluster) + bit / 8, &m, 1);
		prev = c;
	}
	uint8_t eofb[4] = { 0xFF, 0xFF, 0xFF, 0xFF };
	vc_write (v, x.fatOff + (uint64_t) prev * 4, eofb, 4);
	vc_flush_volume (v);
	vc_close (v);
	std::string snap = path_in_work ("excap-before.hc");
	copy_file (work, snap);
	v = open_vol (work);
	std::string src = path_in_work ("x.txt");
	write_file (src, "x");
	int rc = v ? vc_import_file (v, "/", src.c_str (), "x.txt") : VC_ERR_DAMAGED;
	expect (rc < 0, "exFAT root past cap: import refused (" + std::to_string (rc) + ")");
	if (v)
		vc_close (v);
	remove (src.c_str ());
	expect (same_container (work, snap), "exFAT root past cap: container unchanged");
}

int main ()
{
	vc_runtime_start ();
	char dirt[256];
	snprintf (dirt, sizeof (dirt), "%s/vcport-faults-XXXXXX", tmpdir ().c_str ());
	if (!mkdtemp (dirt))
		return 2;
	gWork = dirt;
	if (getenv ("VC_FSCK_FAT"))
		gFsckFat = getenv ("VC_FSCK_FAT");
	if (getenv ("VC_FSCK_EXFAT"))
		gFsckExfat = getenv ("VC_FSCK_EXFAT");
	const char *only = getenv ("VC_FAULT_ONLY");

	struct Spec
	{
		const char *label;
		const char *fs;
		uint64_t size;
	} specs[] = {
		{ "FAT12", "FAT", 2ull << 20 },
		{ "FAT16", "FAT", 6ull << 20 },
		{ "FAT32", nullptr, 40ull << 20 },
		{ "exFAT", "exFAT", 12ull << 20 },
	};
	for (const Spec &sp : specs)
	{
		if (only && strcmp (only, sp.label) != 0)
			continue;
		Fs fs;
		fs.label = sp.label;
		fs.exfat = sp.fs && strcmp (sp.fs, "exFAT") == 0;
		fs.tmpl = path_in_work (std::string ("tmpl-") + sp.label + ".hc");
		printf ("\n== %s\n", sp.label);
		bool made = sp.fs ? create_vol (fs.tmpl, sp.fs, sp.size) == VC_OK : make_fat32 (fs.tmpl, sp.size);
		if (!sp.fs && !made)
		{
			printf ("  (no mkfs.fat or newfs_msdos here: FAT32 skipped)\n");
			continue;
		}
		expect (made, fs.label + ": volume created");
		if (!made)
			continue;
		VcVolume *v = open_vol (fs.tmpl);
		fs.cluster = cluster_size_of (v, fs.exfat);
		Tree base;
		expect (populate (v, fs, base), fs.label + ": base content written");
		vc_close (v);
		{
			std::vector<uint8_t> img;
			v = open_vol (fs.tmpl);
			dump_plain (v, img);
			Tree t;
			expect (read_tree (v, "/", t) && t == base, fs.label + ": base tree reads back");
			vc_close (v);
			Report r = check_img (fs, img, true);
			expect (r.clean (), fs.label + ": base volume checks clean (" + r.str () + ")");
			std::string why;
			bool fsckOk = fsck_ok (fs, img, why);
			if (!fsckOk && fs.exfat && why.find ("upcase table") != std::string::npos)
			{
				/* exfatprogs 1.2.x truncates the upcase-table size to 16 bits
				 * and rejects any full 128 KiB table (see run_fs_fsck_check.sh).
				 * That is the checker's bug; the walker above still runs. */
				printf ("  WARN  this fsck.exfat cannot read a full upcase table; exFAT OS check skipped\n");
				gFsckExfat.clear ();
				fsckOk = true;
			}
			expect (fsckOk, fs.label + ": OS fsck passes the base volume " + why);
			if (!fs.exfat)
			{
				FatImg f (img);
				f.load ();
				printf ("  FAT%d, cluster %u bytes\n", f.type, f.cs);
			}
			else
				printf ("  cluster %u bytes\n", fs.cluster);
		}

		const std::string bigName = "renamed to a name long enough that it needs many long-name slots "
			"and so cannot fit where the old short one was, which forces two steps.txt";
		std::vector<Op> ops;
		ops.push_back ({ "import into a multi-cluster folder",
			[] (VcVolume *v) { return import_text (v, "/D", "new file with a long name.txt", content_for ("/D/new file with a long name.txt", 3000)); },
			[] (Tree &t) { t["/D/new file with a long name.txt"] = content_for ("/D/new file with a long name.txt", 3000); } });
		ops.push_back ({ "import that grows a full folder",
			[] (VcVolume *v) { return import_text (v, "/G", "grows.txt", "grow"); },
			[] (Tree &t) { t["/G/grows.txt"] = "grow"; } });
		ops.push_back ({ "mkdir in a multi-cluster folder",
			[] (VcVolume *v) { return vc_mkdir (v, "/D", "newdir"); },
			[] (Tree &t) { t["/D/newdir"] = "<dir>"; } });
		ops.push_back ({ "mkdir that grows a full folder",
			[] (VcVolume *v) { return vc_mkdir (v, "/G", "grown dir"); },
			[] (Tree &t) { t["/G/grown dir"] = "<dir>"; } });
		Op del { "delete a three-cluster file",
			[] (VcVolume *v) { return vc_delete_file (v, "/D/victim.txt"); },
			[] (Tree &t) { t.erase ("/D/victim.txt"); } };
		del.leaks_after_name_gone = true;
		ops.push_back (del);
		Op rmd { "rmdir an empty folder",
			[] (VcVolume *v) { return vc_rmdir (v, "/D/sub"); },
			[] (Tree &t) { t.erase ("/D/sub"); } };
		rmd.leaks_after_name_gone = true;
		ops.push_back (rmd);
		ops.push_back ({ "rename in place",
			[] (VcVolume *v) { return vc_rename (v, "/D/old name.txt", "new name.txt"); },
			[] (Tree &t) { t["/D/new name.txt"] = t["/D/old name.txt"]; t.erase ("/D/old name.txt"); } });
		Op ren2 { "rename to a much longer name",
			[bigName] (VcVolume *v) { return vc_rename (v, "/G/g000.txt", bigName.c_str ()); },
			[bigName] (Tree &t) { t["/G/" + bigName] = t["/G/g000.txt"]; t.erase ("/G/g000.txt"); } };
		ren2.may_duplicate_on_crash = true;
		ops.push_back (ren2);

		for (const Op &op : ops)
			sweep (fs, op, base);

		if (!fs.exfat)
			fat_past_cap (fs);
		else
			exfat_root_past_cap (fs);
		broken_links (fs);
	}

	char cmd[512];
	snprintf (cmd, sizeof (cmd), "rm -rf '%s'", gWork.c_str ());
	if (system (cmd) != 0)
		printf ("could not remove %s\n", gWork.c_str ());
	printf ("\n%d passed, %d failed\n", gPass, gFail);
	return gFail == 0 ? 0 : 1;
}

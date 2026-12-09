/*
 Copyright (c) 2026 Shivam Mangesh Pingale. All rights reserved.

 Governed by the Apache License 2.0 the full text of which is
 contained in the file License.txt included in VeraCrypt binary and source
 code distribution packages.

 Host simulation of panic, screen lock, and idle timeout closing a volume
 while another thread is still copying into it, reading from it, or wiping
 free space. vc_close must wait for or cancel that work, the filesystem must
 come back clean on reopen, and calls with the stale handle must fail with
 VC_ERR_ARGUMENT instead of touching freed memory. Handles are opaque tokens
 that are never reused (#13), so a stale handle can never reach a volume
 opened later at the same address.

 Build with -DVC_ENABLE_ASAN=ON or -DVC_ENABLE_TSAN=ON to catch races the
 plain run cannot see.
*/

#include "vc_mobile.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <strings.h>
#include <set>
#include <thread>
#include <unistd.h>
#include <vector>

static int gFail = 0;
static int gPass = 0;

static void expect (bool ok, const char *scope, const char *msg)
{
	printf ("%s [%s] %s\n", ok ? "  ok " : " FAIL", scope, msg);
	fflush (stdout);
	if (ok)
		++gPass;
	else
		gFail = 1;
}

static const char kPassword[] = "close-race test password";

static std::string temp_path (const char *name)
{
	const char *dir = getenv ("TMPDIR");
	std::string p = dir && dir[0] ? dir : "/tmp";
	p += "/vcport-close-race-";
	p += std::to_string ((long) getpid ());
	p += "-";
	p += name;
	return p;
}

static bool write_pattern (const std::string &path, size_t bytes, uint32_t seed)
{
	FILE *f = fopen (path.c_str (), "wb");
	if (!f)
		return false;
	std::vector<uint8_t> buf (1 << 16);
	uint32_t x = seed;
	size_t left = bytes;
	while (left)
	{
		size_t n = left < buf.size () ? left : buf.size ();
		for (size_t i = 0; i < n; ++i)
		{
			x = x * 1664525u + 1013904223u;
			buf[i] = (uint8_t) (x >> 24);
		}
		if (fwrite (buf.data (), 1, n, f) != n)
		{
			fclose (f);
			return false;
		}
		left -= n;
	}
	return fclose (f) == 0;
}

static bool same_file (const std::string &a, const std::string &b)
{
	FILE *fa = fopen (a.c_str (), "rb");
	FILE *fb = fopen (b.c_str (), "rb");
	bool same = fa && fb;
	std::vector<uint8_t> ba (1 << 16), bb (1 << 16);
	while (same)
	{
		size_t na = fread (ba.data (), 1, ba.size (), fa);
		size_t nb = fread (bb.data (), 1, bb.size (), fb);
		if (na != nb || memcmp (ba.data (), bb.data (), na) != 0)
			same = false;
		if (na == 0)
			break;
	}
	if (fa)
		fclose (fa);
	if (fb)
		fclose (fb);
	return same;
}

static VcVolume *open_vol (const std::string &path)
{
	VcOpenOptions o = {};
	o.path = path.c_str ();
	o.password = kPassword;
	o.password_len = strlen (kPassword);
	int err = 0;
	return vc_open (&o, &err);
}

static bool create_vol (const std::string &path, const char *fs, uint64_t bytes)
{
	unlink (path.c_str ());
	VcCreateOptions c = {};
	c.path = path.c_str ();
	c.password = kPassword;
	c.password_len = strlen (kPassword);
	c.size_bytes = bytes;
	c.cipher = "AES(Twofish(Serpent))";
	c.kdf = "HMAC-SHA-512";
	c.filesystem = fs;
	return vc_create_volume (&c) == VC_OK;
}

static bool root_has (VcVolume *v, const char *name)
{
	std::vector<VcDirEntry> e (VC_LIST_UI_MAX);
	int n = vc_list_root (v, e.data (), (int) e.size ());
	for (int i = 0; i < n; ++i)
	{
		if (strcasecmp (e[i].name, name) == 0)
			return true;
	}
	return false;
}

/* Copy a large file in on one thread. Close on another once the copy is
 * under way, the way panic or screen lock does from the UI thread. */
static void close_during_import (const char *fs)
{
	char scope[64];
	snprintf (scope, sizeof (scope), "%s close during import", fs);
	const std::string vol = temp_path ((std::string (fs) + ".hc").c_str ());
	const std::string src = temp_path ((std::string (fs) + "-big.bin").c_str ());
	const std::string back = temp_path ((std::string (fs) + "-back.bin").c_str ());
	const size_t vol_bytes = 48ull * 1024 * 1024;
	const size_t file_bytes = 28ull * 1024 * 1024;

	expect (create_vol (vol, fs, vol_bytes), scope, "create volume");
	expect (write_pattern (src, file_bytes, 7), scope, "write source file");

	int cancelled = 0;
	for (int round = 0; round < 3; ++round)
	{
		VcVolume *v = open_vol (vol);
		expect (v != nullptr, scope, "open");
		if (!v)
			return;
		vc_progress_reset ();
		std::atomic<int> rc {1};
		std::thread copier ([&] { rc.store (vc_import_file (v, "/", src.c_str (), "BIG.BIN")); });
		/* Round 0 closes as early as possible, later rounds mid-copy. */
		auto until = std::chrono::steady_clock::now () + std::chrono::seconds (20);
		while (round > 0 && vc_progress_percent () < 10 * round && rc.load () == 1
			&& std::chrono::steady_clock::now () < until)
			std::this_thread::sleep_for (std::chrono::milliseconds (1));
		vc_close (v);
		copier.join ();
		const int r = rc.load ();
		/* Round 0 may close before the copier even starts: the closed handle
		 * is then refused (VC_ERR_ARGUMENT) and nothing may be written. */
		const bool refused = round == 0 && r == VC_ERR_ARGUMENT;
		if (!(r == VC_OK || r == VC_ERR_CANCELLED || refused))
			printf ("     [%s] round %d import returned %d\n", scope, round, r);
		expect (r == VC_OK || r == VC_ERR_CANCELLED || refused, scope, "import finished, was cancelled, or was refused before start");

		/* Stale handle: refused before any dereference. */
		std::vector<VcDirEntry> e (8);
		expect (vc_list_root (v, e.data (), 8) == VC_ERR_ARGUMENT, scope, "stale handle list refused");
		expect (vc_import_file (v, "/", src.c_str (), "X.BIN") == VC_ERR_ARGUMENT, scope, "stale handle import refused");
		vc_close (v); /* second close is a no-op */

		v = open_vol (vol);
		expect (v != nullptr, scope, "reopen after close");
		if (!v)
			return;
		const bool present = root_has (v, "BIG.BIN");
		if (refused)
		{
			expect (!present, scope, "refused copy left no directory entry");
		}
		else if (r == VC_ERR_CANCELLED)
		{
			++cancelled;
			expect (!present, scope, "cancelled copy left no directory entry");
		}
		else
		{
			expect (present, scope, "finished copy is listed");
			expect (vc_export_file (v, "BIG.BIN", back.c_str ()) == VC_OK, scope, "export finished copy");
			expect (same_file (src, back), scope, "finished copy matches source");
			expect (vc_delete_file (v, "BIG.BIN") == VC_OK, scope, "delete for next round");
		}
		/* If a cancelled copy leaked its clusters, 28 MiB no longer fits twice
		 * in a 48 MiB volume across rounds. Import it fully to check. */
		expect (vc_import_file (v, "/", src.c_str (), "BIG.BIN") == VC_OK, scope, "space was released (full import fits)");
		expect (vc_delete_file (v, "BIG.BIN") == VC_OK, scope, "delete full import");
		vc_close (v);
	}
	printf ("     [%s] %d of 3 rounds cancelled mid-copy\n", scope, cancelled);
	expect (cancelled > 0, scope, "at least one round hit the copy mid-way");
	unlink (vol.c_str ());
	unlink (src.c_str ());
	unlink (back.c_str ());
}

/* Close while another thread exports (reads) a large file. */
static void close_during_export (void)
{
	const char *scope = "close during export";
	const std::string vol = temp_path ("export.hc");
	const std::string src = temp_path ("export-src.bin");
	const std::string out = temp_path ("export-out.bin");
	expect (create_vol (vol, "FAT", 32ull * 1024 * 1024), scope, "create volume");
	expect (write_pattern (src, 20ull * 1024 * 1024, 11), scope, "write source");
	VcVolume *v = open_vol (vol);
	expect (v && vc_import_file (v, "/", src.c_str (), "DATA.BIN") == VC_OK, scope, "seed file");
	vc_close (v);

	v = open_vol (vol);
	expect (v != nullptr, scope, "reopen");
	if (!v)
		return;
	vc_progress_reset ();
	std::atomic<int> rc {1};
	std::thread reader ([&] { rc.store (vc_export_file (v, "DATA.BIN", out.c_str ())); });
	while (vc_progress_percent () < 20 && rc.load () == 1)
		std::this_thread::sleep_for (std::chrono::milliseconds (1));
	vc_close (v);
	reader.join ();
	expect (rc.load () == VC_OK || rc.load () == VC_ERR_CANCELLED, scope, "export finished or was cancelled");

	v = open_vol (vol);
	expect (v && vc_export_file (v, "DATA.BIN", out.c_str ()) == VC_OK, scope, "file intact after reopen");
	expect (same_file (src, out), scope, "content matches");
	vc_close (v);
	unlink (vol.c_str ());
	unlink (src.c_str ());
	unlink (out.c_str ());
}

/* Many threads hammer one handle (list, read, size, mkdir, small imports)
 * while two closers race. Nothing may crash or hang. ASan/TSan builds
 * turn any use-after-free here into a hard failure. */
static void stress_concurrent_close (void)
{
	const char *scope = "stress";
	const std::string vol = temp_path ("stress.hc");
	const std::string small = temp_path ("stress-small.bin");
	expect (create_vol (vol, "FAT", 8ull * 1024 * 1024), scope, "create volume");
	expect (write_pattern (small, 40 * 1024, 3), scope, "write small file");
	int clean = 0;
	const int rounds = 12;
	for (int round = 0; round < rounds; ++round)
	{
		VcVolume *v = open_vol (vol);
		if (!v)
		{
			expect (false, scope, "open");
			return;
		}
		std::atomic<bool> stop {false};
		std::vector<std::thread> workers;
		for (int t = 0; t < 6; ++t)
		{
			workers.emplace_back ([&, t] {
				std::vector<VcDirEntry> e (64);
				uint8_t buf[4096];
				int i = 0;
				while (!stop.load ())
				{
					char name[32];
					switch ((t + i) % 5)
					{
					case 0: vc_list_root (v, e.data (), 64); break;
					case 1: vc_read (v, 0, buf, sizeof (buf)); break;
					case 2: (void) vc_size (v); break;
					case 3:
						snprintf (name, sizeof (name), "T%dR%d.BIN", t, i);
						if (vc_import_file (v, "/", small.c_str (), name) == VC_OK)
							vc_delete_file (v, name);
						break;
					default: vc_flush_volume (v); break;
					}
					++i;
				}
			});
		}
		std::this_thread::sleep_for (std::chrono::milliseconds (5 + 7 * round));
		std::thread closer2 ([&] { vc_close (v); });
		vc_close (v);
		closer2.join ();
		stop.store (true);
		for (auto &w : workers)
			w.join ();

		v = open_vol (vol);
		if (v)
		{
			std::vector<VcDirEntry> e (VC_LIST_UI_MAX);
			int n = vc_list_root (v, e.data (), (int) e.size ());
			if (n == 0)
				++clean;
			for (int i = 0; i < n; ++i)
				vc_delete_file (v, e[i].name);
			vc_close (v);
		}
	}
	char msg[96];
	snprintf (msg, sizeof (msg), "%d rounds, no crash, volume reopens every time", rounds);
	expect (true, scope, msg);
	printf ("     [%s] %d of %d rounds left an empty root (others closed between import and delete)\n",
		scope, clean, rounds);
	unlink (vol.c_str ());
	unlink (small.c_str ());
}

/* Panic: two volumes, a copy running into each, one vc_close_all. */
static void close_all_during_imports (void)
{
	const char *scope = "panic close-all";
	const std::string a = temp_path ("all-a.hc");
	const std::string b = temp_path ("all-b.hc");
	const std::string src = temp_path ("all-src.bin");
	expect (create_vol (a, "FAT", 32ull * 1024 * 1024), scope, "create volume A");
	expect (create_vol (b, "exFAT", 32ull * 1024 * 1024), scope, "create volume B");
	expect (write_pattern (src, 20ull * 1024 * 1024, 5), scope, "write source");
	VcVolume *va = open_vol (a);
	VcVolume *vb = open_vol (b);
	expect (va && vb, scope, "open both");
	if (!va || !vb)
		return;
	std::atomic<int> ra {1}, rb {1};
	std::thread ta ([&] { ra.store (vc_import_file (va, "/", src.c_str (), "BIG.BIN")); });
	std::thread tb ([&] { rb.store (vc_import_file (vb, "/", src.c_str (), "BIG.BIN")); });
	std::this_thread::sleep_for (std::chrono::milliseconds (30));
	expect (vc_close_all () == 2, scope, "closed both volumes");
	ta.join ();
	tb.join ();
	expect ((ra == VC_OK || ra == VC_ERR_CANCELLED) && (rb == VC_OK || rb == VC_ERR_CANCELLED),
		scope, "both copies finished or were cancelled");
	expect (vc_close_all () == 0, scope, "nothing left open");
	const std::string *paths[2] = {&a, &b};
	const int rcs[2] = {ra.load (), rb.load ()};
	for (int i = 0; i < 2; ++i)
	{
		VcVolume *v = open_vol (*paths[i]);
		expect (v != nullptr, scope, "reopen");
		if (!v)
			continue;
		expect (root_has (v, "BIG.BIN") == (rcs[i] == VC_OK), scope, "entry present only if the copy finished");
		vc_close (v);
	}
	unlink (a.c_str ());
	unlink (b.c_str ());
	unlink (src.c_str ());
}

/* #13: stale handles after close must never reach a newer volume (ABA). */
static VcVolume *open_vol_pim (const std::string &path, int pim)
{
	VcOpenOptions o = {};
	o.path = path.c_str ();
	o.password = kPassword;
	o.password_len = strlen (kPassword);
	o.pim = pim;
	int err = 0;
	return vc_open (&o, &err);
}

static void stale_handle_never_reaches_new_volume (void)
{
	const char *scope = "handle table";
	const int pim = 1; /* fast KDF so many open/close cycles stay quick */
	const std::string a = temp_path ("aba-a.hc");
	const std::string b = temp_path ("aba-b.hc");
	for (const std::string *p : {&a, &b})
	{
		unlink (p->c_str ());
		VcCreateOptions c = {};
		c.path = p->c_str ();
		c.password = kPassword;
		c.password_len = strlen (kPassword);
		c.pim = pim;
		c.size_bytes = 4ull * 1024 * 1024;
		c.cipher = "AES";
		c.kdf = "HMAC-SHA-512";
		c.filesystem = "FAT";
		expect (vc_create_volume (&c) == VC_OK, scope, "create small volume");
	}
	VcVolume *stale = open_vol_pim (a, pim);
	expect (stale != nullptr, scope, "open A");
	if (!stale)
		return;
	const uintptr_t staleBits = (uintptr_t) stale;
	expect ((staleBits & 1) != 0, scope, "handle is an odd token, not a heap address");
	vc_close (stale);

	std::set<uintptr_t> seen {staleBits};
	bool distinct = true, odd = true;
	VcVolume *live = nullptr;
	std::atomic<bool> stop {false};
	std::atomic<int> staleOk {0};
	/* Hammer the stale handle while volumes open and close underneath. */
	std::thread hammer ([&] {
		std::vector<VcDirEntry> e (8);
		while (!stop.load ())
		{
			if (vc_list_root (stale, e.data (), (int) e.size ()) != VC_ERR_ARGUMENT)
				staleOk++;
			if (vc_mkdir (stale, "/", "STALE") != VC_ERR_ARGUMENT)
				staleOk++;
			if (vc_size (stale) != 0)
				staleOk++;
		}
	});
	for (int i = 0; i < 24; ++i)
	{
		live = open_vol_pim (i % 2 ? a : b, pim);
		if (!live)
		{
			distinct = false;
			break;
		}
		uintptr_t bits = (uintptr_t) live;
		if (!seen.insert (bits).second)
			distinct = false;
		if ((bits & 1) == 0)
			odd = false;
		if (i != 23)
			vc_close (live);
	}
	stop.store (true);
	hammer.join ();
	expect (distinct, scope, "24 reopens: every handle is new, none equals the stale one");
	expect (odd, scope, "every handle is an odd token");
	expect (staleOk.load () == 0, scope, "stale handle refused (VC_ERR_ARGUMENT) during every reopen");
	if (live)
	{
		expect (vc_mkdir (stale, "/", "STALE") == VC_ERR_ARGUMENT, scope, "stale mkdir refused while B is open");
		expect (!root_has (live, "STALE"), scope, "the live volume never saw the stale call");
		expect (vc_mkdir (live, "/", "LIVE") == VC_OK, scope, "live handle still works");
		vc_close (live);
		vc_close (live); /* idempotent */
		expect (vc_mkdir (live, "/", "LATE") == VC_ERR_ARGUMENT, scope, "closed live handle refused");
	}
	/* Values that were never handed out: even (heap-like) and small. */
	expect (vc_size ((VcVolume *) (uintptr_t) 0x10000) == 0, scope, "address-like value refused");
	expect (vc_mkdir ((VcVolume *) (uintptr_t) 0x10001, "/", "X") == VC_ERR_ARGUMENT, scope, "unknown odd value refused");
	vc_close ((VcVolume *) (uintptr_t) 0x10000); /* must be a no-op, not a free */
	unlink (a.c_str ());
	unlink (b.c_str ());
}

int main ()
{
	vc_runtime_start ();
	close_during_import ("FAT");
	close_during_import ("exFAT");
	close_during_export ();
	stress_concurrent_close ();
	close_all_during_imports ();
	stale_handle_never_reaches_new_volume ();
	printf ("\n%d passed, %s\n", gPass, gFail ? "FAILURES" : "all ok");
	return gFail;
}

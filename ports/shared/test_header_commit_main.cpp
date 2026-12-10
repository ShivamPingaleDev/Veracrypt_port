/*
 Copyright (c) 2026 Shivam Mangesh Pingale. All rights reserved.

 Host test for issue #41: a header change or restore that reports failure
 must leave the volume on the old header, in both slots. Faults are
 injected through vc_test_faults.h (host builds only).
*/

#include "vc_mobile.h"
#include "vc_test_faults.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

static int gFail = 0;

static void expect (bool ok, const char *msg)
{
	printf (ok ? "  ok  %s\n" : " FAIL %s\n", msg);
	if (!ok)
		gFail = 1;
}

static const char *kOld = "header-commit-old";
static const char *kNew = "header-commit-new";
static const char *kHidden = "header-commit-hidden";

static bool Opens (const char *path, const char *pw, int useBackup)
{
	VcOpenOptions o = {};
	o.path = path;
	o.password = pw;
	o.password_len = strlen (pw);
	o.pim = 1;
	o.use_backup_header = useBackup;
	o.read_only = 1;
	int err = 0;
	VcVolume *v = vc_open (&o, &err);
	if (!v)
		return false;
	vc_close (v);
	return true;
}

static int Change (const char *path, const char *from, const char *to)
{
	VcChangeHeaderOptions ch = {};
	ch.path = path;
	ch.password = from;
	ch.password_len = strlen (from);
	ch.pim = 1;
	ch.new_password = to;
	ch.new_password_len = strlen (to);
	ch.new_pim = 1;
	return vc_change_header (&ch);
}

static void ExpectOnly (const char *path, const char *good, const char *bad, const std::string &what)
{
	expect (Opens (path, good, 0), (what + ": primary opens with expected password").c_str ());
	expect (Opens (path, good, 1), (what + ": backup header opens with expected password").c_str ());
	expect (!Opens (path, bad, 0), (what + ": primary rejects other password").c_str ());
	expect (!Opens (path, bad, 1), (what + ": backup header rejects other password").c_str ());
}

int main ()
{
	char dir[] = "/tmp/vcport-hdr-XXXXXX";
	if (!mkdtemp (dir))
		return 2;
	std::string vol = std::string (dir) + "/v.hc";
	std::string bak = std::string (dir) + "/v.bak";

	VcCreateOptions c = {};
	c.path = vol.c_str ();
	c.password = kOld;
	c.password_len = strlen (kOld);
	c.pim = 1;
	c.size_bytes = 6ull * 1024ull * 1024ull;
	c.cipher = "AES";
	c.kdf = "HMAC-SHA-512";
	c.hidden_size_bytes = 2ull * 1024ull * 1024ull;
	c.hidden_password = kHidden;
	c.hidden_password_len = strlen (kHidden);
	c.hidden_pim = 1;
	expect (vc_create_volume (&c) == VC_OK, "create volume with nested volume");
	expect (vc_backup_headers (vol.c_str (), bak.c_str (), kOld, strlen (kOld), 1, nullptr, 0) == VC_OK,
		"back up outer header");

	const struct { int fault; const char *name; } faults[] = {
		{ VC_FAULT_BUILD_BACKUP, "backup header build fails" },
		{ VC_FAULT_WRITE_BACKUP, "backup header write fails" },
		{ VC_FAULT_WRITE_PRIMARY, "primary write fails after backup written" },
		{ VC_FAULT_READBACK, "read-back mismatch after both writes" },
	};
	for (const auto &f : faults)
	{
		vc_testing_set_header_fault (f.fault);
		int rc = Change (vol.c_str (), kOld, kNew);
		vc_testing_set_header_fault (VC_FAULT_NONE);
		expect (rc != VC_OK, (std::string ("change reports failure: ") + f.name).c_str ());
		ExpectOnly (vol.c_str (), kOld, kNew, std::string ("change, ") + f.name);
		expect (Opens (vol.c_str (), kHidden, 0), (std::string ("nested volume untouched: ") + f.name).c_str ());
	}

	expect (Change (vol.c_str (), kOld, kNew) == VC_OK, "change succeeds without fault");
	ExpectOnly (vol.c_str (), kNew, kOld, "after change");
	expect (Opens (vol.c_str (), kHidden, 0), "nested volume still opens after outer change");

	/* Nested volume header change goes to the nested slots. */
	vc_testing_set_header_fault (VC_FAULT_WRITE_PRIMARY);
	expect (Change (vol.c_str (), kHidden, "hidden-new") != VC_OK, "nested change reports failure");
	vc_testing_set_header_fault (VC_FAULT_NONE);
	ExpectOnly (vol.c_str (), kHidden, "hidden-new", "nested change, primary write fails");
	expect (Opens (vol.c_str (), kNew, 0), "outer untouched by failed nested change");

	/* Restore (#41 second half): the .bak holds the OLD password header. */
	for (const auto &f : faults)
	{
		vc_testing_set_header_fault (f.fault);
		int rc = vc_restore_headers (vol.c_str (), bak.c_str (), kOld, strlen (kOld), 1, nullptr, 0);
		vc_testing_set_header_fault (VC_FAULT_NONE);
		expect (rc != VC_OK, (std::string ("restore reports failure: ") + f.name).c_str ());
		ExpectOnly (vol.c_str (), kNew, kOld, std::string ("restore, ") + f.name);
	}
	expect (vc_restore_headers (vol.c_str (), bak.c_str (), kOld, strlen (kOld), 1, nullptr, 0) == VC_OK,
		"restore succeeds without fault");
	ExpectOnly (vol.c_str (), kOld, kNew, "after restore");
	expect (Opens (vol.c_str (), kHidden, 0), "nested volume still opens after restore");

	/* Wrong current password changes nothing. */
	expect (Change (vol.c_str (), "wrong", kNew) == VC_ERR_PASSWORD, "wrong password rejected");
	ExpectOnly (vol.c_str (), kOld, kNew, "after wrong-password change");

	unlink (bak.c_str ());
	unlink (vol.c_str ());
	rmdir (dir);
	printf (gFail ? "FAILED\n" : "ALL PASSED\n");
	return gFail;
}

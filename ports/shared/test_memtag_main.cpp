/*
 Memory tagging status probe (vc_memtag.cpp). Host test: checks the
 PR_GET_TAGGED_ADDR_CTRL decoding and that the probe reports honestly on a
 machine without MTE. On an MTE phone the instrumented test
 MemtagStatusTest.kt checks that Android applied the manifest's sync mode.
*/
#include "vc_mobile.h"
#include "unity_lite.h"

#include <stdlib.h>

#if defined(__linux__) && defined(__aarch64__)
#include <sys/auxv.h>
#endif


static void test_decode (void)
{
	TEST_ASSERT_EQUAL_INT (VC_MEMTAG_UNKNOWN, vc_memtag_decode (-1));
	TEST_ASSERT_EQUAL_INT (VC_MEMTAG_OFF, vc_memtag_decode (0));
	/* tagged ABI only (top-byte-ignore), no tag checks */
	TEST_ASSERT_EQUAL_INT (VC_MEMTAG_OFF, vc_memtag_decode (0x1));
	TEST_ASSERT_EQUAL_INT (VC_MEMTAG_SYNC, vc_memtag_decode (0x3));
	TEST_ASSERT_EQUAL_INT (VC_MEMTAG_ASYNC, vc_memtag_decode (0x5));
	TEST_ASSERT_EQUAL_INT (VC_MEMTAG_ASYMM, vc_memtag_decode (0x7));
	/* Real value from the NDK guide's sample tombstone
	 * (tagged_addr_ctrl: 000000000007fff3): sync, tag mask 0xfffe. */
	TEST_ASSERT_EQUAL_INT (VC_MEMTAG_SYNC, vc_memtag_decode (0x7fff3));
	TEST_ASSERT_EQUAL_INT (VC_MEMTAG_ASYNC, vc_memtag_decode (0x7fff5));
}

static void test_status_on_this_host (void)
{
	TEST_ASSERT_EQUAL_INT (VC_ERR_ARGUMENT, vc_memtag_status (NULL));
	VcMemtagStatus s;
	memset (&s, 0x5a, sizeof (s));
	TEST_ASSERT_EQUAL_INT (VC_OK, vc_memtag_status (&s));
	TEST_ASSERT_EQUAL_INT (0, s.stack_tagging_build);
#if defined(__linux__) && defined(__aarch64__)
	TEST_ASSERT_EQUAL_INT (1, s.platform_probe);
	int hw = (getauxval (AT_HWCAP2) & (1UL << 18)) ? 1 : 0;
	TEST_ASSERT_EQUAL_INT (hw, s.hw_supported);
	if (!hw)
		TEST_ASSERT_EQUAL_INT (VC_MEMTAG_OFF, s.mode);
	fprintf (stderr, "  aarch64 host: hw=%d mode=%d ctrl=%ld\n", s.hw_supported, s.mode, s.tagged_addr_ctrl);
	/* run_mte_qemu.sh sets this: the environment promised sync MTE, so the
	 * probe must see exactly that. */
	const char *expect = getenv ("VC_EXPECT_MTE");
	if (expect && strcmp (expect, "sync") == 0)
	{
		TEST_ASSERT_EQUAL_INT (1, s.hw_supported);
		TEST_ASSERT_EQUAL_INT (VC_MEMTAG_SYNC, s.mode);
		TEST_ASSERT_EQUAL_INT (1, s.top_byte_ignore);
	}
#elif defined(__linux__)
	TEST_ASSERT_EQUAL_INT (1, s.platform_probe);
	TEST_ASSERT_EQUAL_INT (0, s.hw_supported);
	TEST_ASSERT_EQUAL_INT (VC_MEMTAG_OFF, s.mode);
	TEST_ASSERT_EQUAL_INT (-1, (int) s.tagged_addr_ctrl);
#else
	TEST_ASSERT_EQUAL_INT (0, s.platform_probe);
	TEST_ASSERT_EQUAL_INT (VC_MEMTAG_UNKNOWN, s.mode);
#endif
}

static void test_status_text (void)
{
	char buf[256];
	TEST_ASSERT_EQUAL_INT (VC_ERR_ARGUMENT, vc_memtag_status_text (NULL, 10));
	TEST_ASSERT_EQUAL_INT (VC_ERR_ARGUMENT, vc_memtag_status_text (buf, 0));
	TEST_ASSERT_EQUAL_INT (VC_OK, vc_memtag_status_text (buf, sizeof (buf)));
	TEST_ASSERT_TRUE (strncmp (buf, "Memory tagging: ", 16) == 0);
	TEST_ASSERT_TRUE (strstr (buf, "VeraCrypt") == NULL);
	/* Too small: fails but stays NUL-terminated. */
	char small[8];
	memset (small, 'x', sizeof (small));
	TEST_ASSERT_EQUAL_INT (VC_ERR_ARGUMENT, vc_memtag_status_text (small, sizeof (small)));
	TEST_ASSERT_EQUAL_INT (0, small[sizeof (small) - 1]);
	fprintf (stderr, "  %s\n", buf);
}

int main ()
{
	UNITY_BEGIN ();
	RUN_TEST (test_decode);
	RUN_TEST (test_status_on_this_host);
	RUN_TEST (test_status_text);
	return UNITY_END ();
}

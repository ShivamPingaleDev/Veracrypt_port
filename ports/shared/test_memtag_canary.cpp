/*
 Proves an MTE environment really catches bugs before its test results are
 trusted (owner rule: verify, never assume). Each case runs in a child
 process that makes one deliberate heap bug; the child must die on an MTE
 tag-check fault (SIGSEGV, si_code SEGV_MTESERR in sync mode).

 Exit codes: 0 all cases caught, 1 a case was not caught, 77 MTE is not
 active in this process (a failure if VC_EXPECT_MTE is set).

 Used by run_mte_qemu.sh (QEMU MTE emulation + glibc heap tagging). Never
 linked into the app.
*/
#include "vc_mobile.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <malloc.h>
#include <unistd.h>

#ifndef SEGV_MTESERR
#define SEGV_MTESERR 9
#endif
#ifndef SEGV_MTEAERR
#define SEGV_MTEAERR 8
#endif

static void on_segv (int, siginfo_t *info, void *)
{
	_exit (info->si_code == SEGV_MTESERR ? 42 : (info->si_code == SEGV_MTEAERR ? 43 : 44));
}

static void use_after_free (void)
{
	volatile char *p = (volatile char *) malloc (32);
	p[0] = 1;
	free ((void *) p);
	(void) p[0];
}

static void overflow_into_next_granule (void)
{
	volatile char *p = (volatile char *) malloc (32);
	volatile char *q = (volatile char *) malloc (32);
	p[0] = q[0] = 1;
	/* The first byte after the block's usable size is the next granule. With
	 * glibc tagging that is the next chunk's header, which stays untagged
	 * (tag 0), so the check is deterministic. 64 bytes past landed inside
	 * the neighbour's user data, whose random tag can match (first CI run
	 * missed it), so it is not used. */
	size_t usable = malloc_usable_size ((void *) p);
	p[usable] = 2;
	free ((void *) q);
	free ((void *) p);
}

static int run_case (const char *name, void (*fn) (void))
{
	pid_t pid = fork ();
	if (pid < 0)
	{
		perror ("fork");
		return 1;
	}
	if (pid == 0)
	{
		struct sigaction sa;
		memset (&sa, 0, sizeof (sa));
		sa.sa_sigaction = on_segv;
		sa.sa_flags = SA_SIGINFO;
		sigaction (SIGSEGV, &sa, NULL);
		fn ();
		_exit (0);
	}
	int st = 0;
	waitpid (pid, &st, 0);
	int code = WIFEXITED (st) ? WEXITSTATUS (st) : 128 + WTERMSIG (st);
	const char *verdict = code == 42 ? "CAUGHT (SEGV_MTESERR, sync)"
		: code == 43 ? "CAUGHT (SEGV_MTEAERR, async)"
		: code == 44 ? "SIGSEGV but not an MTE fault"
		: code == 0 ? "NOT CAUGHT" : "child died another way";
	printf ("  %-28s %s (child exit %d)\n", name, verdict, code);
	return code == 42 || code == 43 ? 0 : 1;
}

int main ()
{
	VcMemtagStatus s;
	vc_memtag_status (&s);
	printf ("memtag: hw=%d mode=%d ctrl=0x%lx\n", s.hw_supported, s.mode, (unsigned long) s.tagged_addr_ctrl);
	const char *expect = getenv ("VC_EXPECT_MTE");
	if (!s.hw_supported || s.mode <= VC_MEMTAG_OFF)
	{
		printf ("MTE not active in this process.\n");
		return (expect && *expect) ? 1 : 77;
	}
	int fail = 0;
	fail |= run_case ("use-after-free", use_after_free);
	fail |= run_case ("overflow into next granule", overflow_into_next_granule);
	printf (fail ? "FAIL: MTE did not catch every planted bug.\n" : "OK: MTE caught every planted bug.\n");
	return fail;
}

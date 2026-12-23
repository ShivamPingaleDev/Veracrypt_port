/*
 * Hardware memory tagging status (Arm MTE on Android, MIE on iOS).
 *
 * The app does not trust the manifest or the entitlements file: it asks the
 * kernel what was actually applied to this process. See
 * ports/docs/mte/README.md for the sources this follows.
 */
#include "vc_mobile.h"

#include <stdio.h>
#include <string.h>

#if defined(__linux__) && defined(__aarch64__)
#include <sys/auxv.h>
#include <sys/prctl.h>
#endif

/* Kernel UAPI values (linux/prctl.h, asm/hwcap.h). Spelled out so an older
 * NDK sysroot cannot silently compile the probe away. */
#ifndef PR_GET_TAGGED_ADDR_CTRL
#define PR_GET_TAGGED_ADDR_CTRL 56
#endif
#ifndef PR_TAGGED_ADDR_ENABLE
#define PR_TAGGED_ADDR_ENABLE (1UL << 0)
#endif
#ifndef PR_MTE_TCF_SYNC
#define PR_MTE_TCF_SYNC (1UL << 1)
#endif
#ifndef PR_MTE_TCF_ASYNC
#define PR_MTE_TCF_ASYNC (1UL << 2)
#endif
#ifndef HWCAP2_MTE
#define HWCAP2_MTE (1UL << 18)
#endif

int vc_memtag_decode (long tagged_addr_ctrl)
{
	if (tagged_addr_ctrl < 0)
		return VC_MEMTAG_UNKNOWN;
	unsigned long v = (unsigned long) tagged_addr_ctrl;
	int sync = (v & PR_MTE_TCF_SYNC) != 0;
	int async = (v & PR_MTE_TCF_ASYNC) != 0;
	/* Both bits: the kernel picks per CPU (mte_tcf_preferred), which on
	 * Android is the asymmetric/"prefer" setup. Report it as such. */
	if (sync && async)
		return VC_MEMTAG_ASYMM;
	if (sync)
		return VC_MEMTAG_SYNC;
	if (async)
		return VC_MEMTAG_ASYNC;
	return VC_MEMTAG_OFF;
}

int vc_memtag_status (VcMemtagStatus *out)
{
	if (!out)
		return VC_ERR_ARGUMENT;
	memset (out, 0, sizeof (*out));
	out->mode = VC_MEMTAG_UNKNOWN;
	out->tagged_addr_ctrl = -1;
#ifdef VC_PORT_MEMTAG_STACK
	out->stack_tagging_build = 1;
#endif
#if defined(__linux__) && defined(__aarch64__)
	out->platform_probe = 1;
	out->hw_supported = (getauxval (AT_HWCAP2) & HWCAP2_MTE) ? 1 : 0;
	long ctrl = prctl (PR_GET_TAGGED_ADDR_CTRL, 0, 0, 0, 0);
	out->tagged_addr_ctrl = ctrl;
	out->mode = out->hw_supported ? vc_memtag_decode (ctrl) : VC_MEMTAG_OFF;
	out->top_byte_ignore = (ctrl >= 0 && ((unsigned long) ctrl & PR_TAGGED_ADDR_ENABLE)) ? 1 : 0;
#elif defined(__linux__)
	/* 32-bit ARM and x86 have no MTE. */
	out->platform_probe = 1;
	out->mode = VC_MEMTAG_OFF;
#else
	/* iOS: Apple documents no API that tells an app whether hardware memory
	 * tagging is active. Leave it unknown rather than guess. */
	out->platform_probe = 0;
#endif
	return VC_OK;
}

static const char *mode_name (int mode)
{
	switch (mode)
	{
	case VC_MEMTAG_OFF: return "off";
	case VC_MEMTAG_SYNC: return "sync";
	case VC_MEMTAG_ASYNC: return "async";
	case VC_MEMTAG_ASYMM: return "asymmetric";
	default: return "unknown";
	}
}

int vc_memtag_status_text (char *out, size_t out_size)
{
	if (!out || out_size == 0)
		return VC_ERR_ARGUMENT;
	VcMemtagStatus s;
	vc_memtag_status (&s);
	int n;
	if (!s.platform_probe)
	{
		n = snprintf (out, out_size,
			"Memory tagging: the system gives apps no documented way to check it here.%s",
			s.stack_tagging_build ? " Stack tagging build." : "");
	}
	else if (!s.hw_supported)
	{
		n = snprintf (out, out_size,
			"Memory tagging: not available on this phone (no Arm MTE). GWP-ASan sampling still runs.%s",
			s.stack_tagging_build ? " Stack tagging build." : "");
	}
	else if (s.mode == VC_MEMTAG_OFF)
	{
		n = snprintf (out, out_size,
			"Memory tagging: this phone has Arm MTE, but the system did not turn it on for VC Port (expected sync).%s",
			s.stack_tagging_build ? " Stack tagging build." : "");
	}
	else
	{
		n = snprintf (out, out_size,
			"Memory tagging: on, %s mode (Arm MTE, heap%s).",
			mode_name (s.mode), s.stack_tagging_build ? " and stack" : "");
	}
	if (n < 0 || (size_t) n >= out_size)
		return VC_ERR_ARGUMENT;
	return VC_OK;
}

/*
 Copyright (c) 2026 Shivam Mangesh Pingale. All rights reserved.

 Governed by the Apache License 2.0 the full text of which is
 contained in the file License.txt included in VeraCrypt binary and source
 code distribution packages.

 Phone glue over the VeraCrypt volume core. Both apps call vc_mobile.h.
 Containers are opened from a real cache path. This file flushes filesystem
 metadata and drops handles. Copying the cache file back to the picked URI
 is the UI's job, and Panic skips that copy. Workers start on open, create,
 header tools, and benchmark, and stop when nothing is open.
*/

#include "vc_mobile.h"
#include "vc_exfat.h"
#include "vc_utf16.h"
#include "vc_test_faults.h"
#include "vc_dir_store.h"
#include "vc_inplace.h"

/* Before VeraCrypt headers: SharedPtr.h #defines shared_ptr. */
#include <condition_variable>
#include <future>
#include <thread>

#include "Volume/Volume.h"
#include "Volume/Keyfile.h"
#include "Volume/EncryptionAlgorithm.h"
#include "Volume/EncryptionModeXTS.h"
#include "Volume/Pkcs5Kdf.h"
#include "Volume/VolumeHeader.h"
#include "Volume/VolumeLayout.h"
#include "Volume/VolumePassword.h"
#include "Volume/EncryptionThreadPool.h"
#include "Volume/EncryptionTest.h"
#include "Platform/File.h"
#include "Platform/Buffer.h"
#include "Platform/StringConverter.h"
#include "Platform/Mutex.h"
#include "Crypto/Sha2.h"
#include "Crypto/cpu.h"
#include "Common/Volumes.h"
#include "Common/Crc.h"
#include "argon2.h"

static int ensure_official_self_test (void);

#include <algorithm>
#include <new>
#include <atomic>
#include <chrono>
#include <mutex>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <memory>
#include <strings.h>
#include <string>
#include <sys/types.h>
#include <unistd.h>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "vc_secure_vec.h"
#ifdef __APPLE__
#include <stdlib.h>
#endif

using namespace VeraCrypt;

struct VcVolume
{
	shared_ptr <Volume> volume;
	string path;
	int read_only;
	/* One thread at a time works on a volume. Held for a whole public call. */
	std::recursive_mutex io;
	/* The opaque handle vc_open gave out for this volume. Never reused. */
	uintptr_t token = 0;
	/* Guarded by gVolMu. */
	int inflight = 0;
	bool closing = false;
	/* Set by vc_close. Long copy loops stop at the next cluster. */
	std::atomic <bool> cancel {false};
	/* Last vc_space answer. Any vc_write drops it. Guarded by io. */
	bool space_known = false;
	uint64_t space_total = 0;
	uint64_t space_free = 0;
};

/* Handle table (#13). vc_open does not give callers the address of its
 * VcVolume. It gives an opaque token: an odd number (heap addresses are
 * even, so a token can never be mistaken for one) built from a counter that
 * only goes up, mixed with a per-process random salt. A token is never
 * handed out twice in a process, so a stale handle kept by Java, Kotlin or
 * Swift after close can never reach a volume opened later at the same
 * address (no ABA). Every call looks the token up under gVolMu and takes a
 * lease (inflight) in the same critical section, so close cannot free the
 * volume between the lookup and the use.
 *
 * Inside a public call the library works with the real pointer. VC_ENTER
 * rebinds its argument to the real pointer, and nested public calls made
 * with that pointer are let through only on the thread that holds it. */
static std::mutex gVolMu;
static std::condition_variable gVolCv;
static std::unordered_map <uintptr_t, VcVolume *> gVols;
static uintptr_t gTokenCounter = 0;
static uintptr_t gTokenSalt = 0;
static bool gTokenSaltReady = false;
/* Volumes this thread is already inside. Internal helpers call public
 * functions (vc_read, vc_write, vc_list_dir); those nest without relocking. */
static thread_local std::vector <VcVolume *> tlHeld;

static int fill_os_rand (void *buf, size_t n);

static bool held_here (VcVolume *v)
{
	return std::find (tlHeld.begin (), tlHeld.end (), v) != tlHeld.end ();
}

static uintptr_t handle_token (VcVolume *v)
{
	return reinterpret_cast <uintptr_t> (v);
}

/* Caller holds gVolMu. Returns 0 only if the counter ran out (2^31 opens on
 * a 32-bit build, 2^63 on 64-bit), and then vc_open fails closed. */
static uintptr_t next_token_unlocked (void)
{
	if (!gTokenSaltReady)
	{
		uintptr_t salt = 0;
		if (fill_os_rand (&salt, sizeof (salt)) != 0)
			salt = 0; /* still unique, only less opaque */
		gTokenSalt = salt & ~(uintptr_t) 1;
		gTokenSaltReady = true;
	}
	const uintptr_t limit = ~(uintptr_t) 0 >> 1;
	for (;;)
	{
		if (gTokenCounter >= limit)
			return 0;
		gTokenCounter++;
		/* (counter << 1 | 1) is unique and odd; xor with an even salt keeps
		 * both properties. */
		uintptr_t token = ((gTokenCounter << 1) | 1) ^ gTokenSalt;
		/* Keep tokens well away from the small negative error codes the
		 * JNI open call returns in the same jlong. */
		const intptr_t asSigned = (intptr_t) token;
		if (asSigned > -1024 && asSigned < 1024)
			continue;
		if (gVols.find (token) == gVols.end ())
			return token;
	}
}

/* Caller holds gVolMu. The live volume for a token, or null. */
static VcVolume *lookup_unlocked (VcVolume *handle)
{
	auto it = gVols.find (handle_token (handle));
	return it == gVols.end () ? nullptr : it->second;
}

namespace {
/* Entry guard for every public call that takes a VcVolume *. Accepts a live
 * token, or the real pointer of a volume this thread is already inside. */
class VolumeUse
{
public:
	explicit VolumeUse (VcVolume *v) : v_ (nullptr), counted_ (false), entered_ (false), rc_ (VC_ERR_ARGUMENT)
	{
		if (!v)
			return;
		if (held_here (v))
		{
			/* Nested call on this thread with the real pointer. The outer
			 * guard holds the lock and the lease. */
			v_ = v;
			rc_ = VC_OK;
			return;
		}
		VcVolume *real;
		{
			std::lock_guard <std::mutex> lock (gVolMu);
			real = lookup_unlocked (v);
			if (!real)
				return;
			if (held_here (real))
			{
				/* Nested call on this thread with the token. */
				v_ = real;
				rc_ = VC_OK;
				return;
			}
			if (real->closing)
			{
				rc_ = VC_ERR_CANCELLED;
				return;
			}
			real->inflight++;
			counted_ = true;
			v_ = real;
		}
		io_ = std::unique_lock <std::recursive_mutex> (real->io);
		if (real->cancel.load ())
		{
			rc_ = VC_ERR_CANCELLED;
			return;
		}
		tlHeld.push_back (real);
		entered_ = true;
		rc_ = VC_OK;
	}
	~VolumeUse ()
	{
		if (entered_)
		{
			auto it = std::find (tlHeld.begin (), tlHeld.end (), v_);
			if (it != tlHeld.end ())
				tlHeld.erase (it);
		}
		if (io_.owns_lock ())
			io_.unlock ();
		if (counted_)
		{
			std::lock_guard <std::mutex> lock (gVolMu);
			v_->inflight--;
			gVolCv.notify_all ();
		}
	}
	bool ok () const { return rc_ == VC_OK; }
	int rc () const { return rc_; }
	/* The real volume. Valid only while this guard lives and ok() is true. */
	VcVolume *real () const { return v_; }
private:
	VolumeUse (const VolumeUse &);
	VolumeUse &operator= (const VolumeUse &);
	VcVolume *v_;
	bool counted_;
	bool entered_;
	int rc_;
	std::unique_lock <std::recursive_mutex> io_;
};
}

/* After this, `vol` is the real pointer, kept alive by the guard until the
 * function returns. Do not hand it out past the call. */
#define VC_ENTER(vol, fail) \
	VolumeUse vcUse_ (vol); \
	if (!vcUse_.ok ()) \
		return (fail); \
	(vol) = vcUse_.real ()
#define VC_ENTER_RC(vol) VC_ENTER (vol, vcUse_.rc ())

/* Only valid inside a public call (the guard keeps the handle alive). */
int vc_cancel_requested (VcVolume *volume)
{
	if (!volume || !held_here (volume))
		return 0;
	return volume->cancel.load () ? 1 : 0;
}

static std::mutex gWorkerMu;
static int gWorkerBusy = 0;
static int gLiveVolumes = 0;

/* CRYPTOPP_DISABLE_X86ASM implies CRYPTOPP_DISABLE_ASM, which compiles out
 * Sha2.c's ARMv8 SHA-256 path. Fail the build rather than ship it slow. */
#if CRYPTOPP_BOOL_ARMV8 && defined (CRYPTOPP_DISABLE_ASM)
#error "CRYPTOPP_DISABLE_ASM is set on arm64: ARMv8 SHA-256 would be compiled out (see ports/shared/CMakeLists.txt)"
#endif

static void cpu_features_once (void)
{
	static int done = 0;
	if (done)
		return;
	done = 1;
	/* Probe AES/SHA crypto extensions before any volume work. CipherAES
	 * caches HasAESNI() on first use, and Sha2.c picks its SHA-256 compress
	 * function on first use; without this, arm64 stays on table AES and
	 * portable SHA-256 even though Aes_hw_armv8.c / sha256_armv8.c are linked.
	 * SHA-512 has no ARM hardware path upstream yet. */
#if CRYPTOPP_BOOL_ARMV8
	DetectArmFeatures ();
#elif defined (CRYPTOPP_CPUID_AVAILABLE)
	DetectX86Features ();
#endif
}

static void start_pool_unlocked (void)
{
	cpu_features_once ();
	try
	{
		if (!EncryptionThreadPool::IsRunning ())
			EncryptionThreadPool::Start ();
	}
	catch (...)
	{
		/* 1 CPU or thread limit: stay on the caller thread for XTS. */
	}
}

static void stop_pool_if_idle_unlocked (void)
{
	if (gLiveVolumes != 0 || gWorkerBusy != 0)
		return;
	try
	{
		EncryptionThreadPool::Stop ();
	}
	catch (...)
	{
	}
}

void vc_runtime_prepare (void)
{
	std::lock_guard <std::mutex> lock (gWorkerMu);
	cpu_features_once ();
}

void vc_runtime_start (void)
{
	std::lock_guard <std::mutex> lock (gWorkerMu);
	start_pool_unlocked ();
}

/* Holds the pool for one call. keep() means the returned volume is still open. */
struct WorkerUse
{
	bool opened;
	WorkerUse () : opened (false)
	{
		std::lock_guard <std::mutex> lock (gWorkerMu);
		start_pool_unlocked ();
		gWorkerBusy++;
	}
	void keep () { opened = true; }
	~WorkerUse ()
	{
		std::lock_guard <std::mutex> lock (gWorkerMu);
		if (opened)
			gLiveVolumes++;
		if (gWorkerBusy > 0)
			gWorkerBusy--;
		stop_pool_if_idle_unlocked ();
	}
};

static void workers_note_closed (void)
{
	std::lock_guard <std::mutex> lock (gWorkerMu);
	if (gLiveVolumes > 0)
		gLiveVolumes--;
	stop_pool_if_idle_unlocked ();
}

/* The header decides where the data area sits (EncryptedAreaStart,
 * VolumeDataSize) and upstream Volume::Open trusts it. A crafted or damaged
 * header could point the data area at the header groups or past the end of
 * the file, and every later write would land there. A VeraCrypt file
 * container (normal or nested) always keeps its data between the front
 * header group and the backup header group, in whole sectors. */
static bool data_area_fits (uint64 hostSize, uint64 dataStart, uint64 dataSize, uint32 sectorSize)
{
	const uint64 group = TC_VOLUME_HEADER_GROUP_SIZE;
	if (sectorSize == 0 || dataSize == 0 || hostSize < 2 * group)
		return false;
	if (dataStart < group || dataStart % sectorSize != 0 || dataSize % sectorSize != 0)
		return false;
	const uint64 limit = hostSize - group;
	return dataStart <= limit && dataSize <= limit - dataStart;
}

static bool volume_geometry_ok (const shared_ptr <Volume> &volume)
{
	if (!volume || !volume->GetLayout () || !volume->GetHeader ())
		return false;
	return data_area_fits (volume->GetHostSize (),
		volume->GetLayout ()->GetDataOffset (volume->GetHostSize ()),
		volume->GetSize (), (uint32) volume->GetSectorSize ());
}

/* PIM range (#59). Desktop VeraCrypt caps the PIM at MAX_PIM_VALUE so that
 * 15000 + PIM * 1000, the HMAC iteration count upstream computes in a signed
 * 32-bit int, cannot wrap. A wrapped positive count passed validation and
 * PBKDF2 ran far fewer rounds than the PIM promised. 0 = the default. A
 * negative PIM is what the apps send for a field they could not read, so it
 * is refused rather than turned into the default. */
static const int VC_MAX_PIM = 2147468; /* src/Common/Password.h MAX_PIM_VALUE */
static bool pim_ok (int pim)
{
	return pim >= 0 && pim <= VC_MAX_PIM;
}

/* #38: the outer and nested secrets after keyfile mixing, compared in
 * constant time. Trailing zero bytes are ignored, because HMAC pads a short
 * key with zeros: "pw" and "pw\0" derive the same PBKDF2 key, so they are
 * the same secret here too. */
static bool same_secret (const VolumePassword &a, const VolumePassword &b)
{
	size_t na = a.Size (), nb = b.Size ();
	const uint8 *pa = a.DataPtr (), *pb = b.DataPtr ();
	while (na > 0 && pa[na - 1] == 0)
		--na;
	while (nb > 0 && pb[nb - 1] == 0)
		--nb;
	const size_t n = na > nb ? na : nb;
	volatile uint8 diff = (uint8) (na != nb);
	for (size_t i = 0; i < n; ++i)
	{
		const uint8 x = i < a.Size () ? pa[i] : 0;
		const uint8 y = i < b.Size () ? pb[i] : 0;
		diff |= (uint8) (x ^ y);
	}
	return diff == 0;
}

static shared_ptr <KeyfileList> MakeKeyfilesFrom (const char *const *keyfiles, size_t count)
{
	if (!keyfiles || count == 0)
		return shared_ptr <KeyfileList> ();

	shared_ptr <KeyfileList> list (new KeyfileList);
	for (size_t i = 0; i < count; ++i)
	{
		if (keyfiles[i] && keyfiles[i][0])
			list->push_back (make_shared <Keyfile> (wstring (keyfiles[i], keyfiles[i] + strlen (keyfiles[i]))));
	}
	return list;
}

static shared_ptr <KeyfileList> MakeKeyfiles (const VcOpenOptions *options)
{
	if (!options)
		return shared_ptr <KeyfileList> ();
	return MakeKeyfilesFrom (options->keyfiles, options->keyfile_count);
}

VcVolume *vc_open (const VcOpenOptions *options, int *error)
{
	if (error)
		*error = VC_OK;
	if (!options || !options->path || !pim_ok (options->pim)
		|| (options->protect_hidden && !pim_ok (options->hidden_pim)))
	{
		if (error)
			*error = VC_ERR_ARGUMENT;
		return nullptr;
	}

	/* The original file itself: nothing may be written to it. */
	if (vc_inplace_is_path (options->path) && !options->read_only)
	{
		if (error)
			*error = VC_ERR_ARGUMENT;
		return nullptr;
	}

	try
	{
		if (ensure_official_self_test () != VC_OK)
		{
			if (error)
				*error = VC_ERR_SELFTEST;
			return nullptr;
		}
		WorkerUse workers;
		vc_progress_set (-1, "Unlocking");
		const char *pw = options->password ? options->password : "";
		size_t pwLen = options->password_len;
		if (!pwLen && options->password)
			pwLen = strlen (options->password);
		shared_ptr <VolumePassword> password (new VolumePassword (
			reinterpret_cast <const uint8 *> (pw), pwLen));

		shared_ptr <Volume> volume (new Volume);

		shared_ptr <VolumePassword> protPassword;
		int protPim = 0;
		shared_ptr <KeyfileList> protKeyfiles;
		VolumeProtection::Enum protection = VolumeProtection::None;
		if (options->read_only)
			protection = VolumeProtection::ReadOnly;
		else if (options->protect_hidden)
		{
			const char *hp = options->hidden_password ? options->hidden_password : "";
			size_t hpLen = options->hidden_password_len;
			if (!hpLen && options->hidden_password)
				hpLen = strlen (options->hidden_password);
			if (hpLen == 0 && options->hidden_keyfile_count == 0)
			{
				if (error)
					*error = VC_ERR_ARGUMENT;
				return nullptr;
			}
			protPassword.reset (new VolumePassword (
				reinterpret_cast <const uint8 *> (hp), hpLen));
			protPim = options->hidden_pim;
			protKeyfiles = MakeKeyfilesFrom (options->hidden_keyfiles, options->hidden_keyfile_count);
			protection = VolumeProtection::HiddenVolumeReadOnly;
		}

		volume->Open (
			VolumePath (wstring (options->path, options->path + strlen (options->path))),
			true,
			password,
			options->pim,
			shared_ptr <Pkcs5Kdf> (),
			MakeKeyfiles (options),
			false,
			protection,
			protPassword,
			protPim,
			shared_ptr <Pkcs5Kdf> (),
			protKeyfiles,
			false,
			VolumeType::Unknown,
			options->use_backup_header != 0,
			false);
		if (!volume_geometry_ok (volume))
		{
			volume->Close ();
			if (error)
				*error = VC_ERR_FORMAT;
			return nullptr;
		}

		std::unique_ptr <VcVolume> handle (new VcVolume);
		handle->volume = volume;
		handle->path = options->path;
		handle->read_only = options->read_only != 0;
		uintptr_t token;
		{
			std::lock_guard <std::mutex> lock (gVolMu);
			token = next_token_unlocked ();
			if (token == 0)
			{
				if (error)
					*error = VC_ERR_MEMORY;
				return nullptr;
			}
			handle->token = token;
			gVols[token] = handle.release ();
		}
		workers.keep ();
		/* An opaque token, not an address. See the handle table above. */
		return reinterpret_cast <VcVolume *> (token);
	}
	catch (PasswordException &)
	{
		if (error)
			*error = VC_ERR_PASSWORD;
	}
	catch (SystemException &)
	{
		if (error)
			*error = VC_ERR_IO;
	}
	catch (...)
	{
		if (error)
			*error = VC_ERR_FORMAT;
	}
	return nullptr;
}

#ifdef VC_TEST_FAULTS
/* Host tests only (see vc_test_faults.h): count filesystem I/O and fail the
 * N-th call of a kind, once or from then on. */
static std::atomic <long> g_ioCount[3];
static std::atomic <long> g_ioFailAt[3] = { { -1 }, { -1 }, { -1 } };
static std::atomic <int> g_ioSticky[3];
extern "C" void vc_testing_fail_io (int kind, long after, int sticky)
{
	if (kind < 0 || kind > 2)
		return;
	g_ioFailAt[kind].store (after < 0 ? -1 : g_ioCount[kind].load () + after);
	g_ioSticky[kind].store (sticky ? 1 : 0);
}
extern "C" long vc_testing_io_count (int kind)
{
	return (kind < 0 || kind > 2) ? 0 : g_ioCount[kind].load ();
}
extern "C" void vc_testing_reset_io (void)
{
	for (int k = 0; k < 3; ++k)
	{
		g_ioCount[k].store (0);
		g_ioFailAt[k].store (-1);
		g_ioSticky[k].store (0);
	}
}
static bool IoFault (int kind)
{
	long n = g_ioCount[kind].fetch_add (1);
	long at = g_ioFailAt[kind].load ();
	if (at < 0)
		return false;
	if (n == at)
		return true;
	return n > at && g_ioSticky[kind].load ();
}
#else
static inline bool IoFault (int) { return false; }
#endif

static int fat_flush (VcVolume *volume);

/* Safe from any thread, any number of times, while other threads still use
 * the volume. Stops new calls, asks running copies and wipes to stop at the
 * next cluster (they free what they allocated), waits for them to return,
 * flushes, then frees. A second close waits for the first. Unknown or
 * already-closed pointers are ignored. Calling it from inside a call on the
 * same volume (same thread) is refused, since it would wait on itself.
 * Copy the cache file back after this. Panic does not. */
void vc_close (VcVolume *handle)
{
	if (!handle)
		return;
	VcVolume *volume;
	{
		std::unique_lock <std::mutex> lock (gVolMu);
		volume = lookup_unlocked (handle);
		/* Unknown, already closed, or a raw pointer (not a token). */
		if (!volume || held_here (volume))
			return;
		const uintptr_t token = volume->token;
		if (volume->closing)
		{
			/* Someone else is closing it. Return once they are done, so the
			 * caller can copy the cache file back or wipe it safely. Only the
			 * token is looked at here: the volume may be freed meanwhile. */
			gVolCv.wait (lock, [token] { return gVols.find (token) == gVols.end (); });
			return;
		}
		volume->closing = true;
		volume->cancel.store (true);
		gVolCv.wait (lock, [volume] { return volume->inflight == 0; });
	}
	/* No call is running and none can start. */
	{
		std::lock_guard <std::recursive_mutex> io (volume->io);
		fat_flush (volume);
	}
	{
		std::lock_guard <std::mutex> lock (gVolMu);
		gVols.erase (volume->token);
		gVolCv.notify_all ();
	}
	delete volume;
	workers_note_closed ();
}

/* Panic. Closes every open volume the same way vc_close does: running
 * copies and wipes stop at the next cluster, then each volume is flushed
 * and freed. Returns how many it closed. Safe from any thread. */
int vc_close_all (void)
{
	std::vector <uintptr_t> open;
	{
		std::lock_guard <std::mutex> lock (gVolMu);
		for (auto &kv : gVols)
		{
			open.push_back (kv.first);
			/* Signal every copy at once so they unwind in parallel. */
			kv.second->cancel.store (true);
		}
	}
	for (uintptr_t token : open)
		vc_close (reinterpret_cast <VcVolume *> (token));
	return (int) open.size ();
}

/* Filesystem metadata only, while the handle is still open. Does not copy
 * the container back to the picked URI and does not close. */
int vc_flush_volume (VcVolume *volume)
{
	VC_ENTER_RC (volume);
	return fat_flush (volume);
}

uint64_t vc_size (VcVolume *volume)
{
	VC_ENTER (volume, 0);
	return volume->volume ? volume->volume->GetSize () : 0;
}

uint32_t vc_sector_size (VcVolume *volume)
{
	VC_ENTER (volume, 512);
	return volume->volume ? (uint32_t) volume->volume->GetSectorSize () : 512;
}

int vc_read (VcVolume *volume, uint64_t offset, void *buffer, size_t size)
{
	VC_ENTER_RC (volume);
	if (!volume->volume || !buffer)
		return VC_ERR_ARGUMENT;
	if (size == 0)
		return VC_OK;
	/* Never reach outside the data area: no wrap-around offset can land on
	 * a header, and no read runs into the backup header group. */
	{
		const uint64_t vsize = volume->volume->GetSize ();
		if (offset > vsize || (uint64_t) size > vsize - offset)
			return VC_ERR_ARGUMENT;
	}
	if (IoFault (VC_IO_READ))
		return VC_ERR_IO;
	try
	{
		size_t sector = volume->volume->GetSectorSize ();
		if (sector == 0)
			return VC_ERR_FORMAT;
		uint64_t alignedOffset = offset - (offset % sector);
		size_t prefix = (size_t) (offset - alignedOffset);
		size_t total = prefix + size;
		total = ((total + sector - 1) / sector) * sector;
		if (prefix == 0 && total == size)
		{
			BufferPtr view (static_cast<uint8 *> (buffer), size);
			volume->volume->ReadSectors (view, alignedOffset);
			return VC_OK;
		}
		SecureBuffer buf (total);
		volume->volume->ReadSectors (buf, alignedOffset);
		memcpy (buffer, buf.Ptr () + prefix, size);
		return VC_OK;
	}
	catch (...)
	{
		return VC_ERR_IO;
	}
}

int vc_write (VcVolume *volume, uint64_t offset, const void *buffer, size_t size)
{
	VC_ENTER_RC (volume);
	if (!volume->volume || !buffer)
		return VC_ERR_ARGUMENT;
	if (size == 0)
		return VC_OK;
	/* Never reach outside the data area: no wrap-around offset can land on
	 * a header, and no read runs into the backup header group. */
	{
		const uint64_t vsize = volume->volume->GetSize ();
		if (offset > vsize || (uint64_t) size > vsize - offset)
			return VC_ERR_ARGUMENT;
	}
	volume->space_known = false;
	if (IoFault (VC_IO_WRITE))
		return VC_ERR_IO;
	try
	{
		size_t sector = volume->volume->GetSectorSize ();
		if (sector == 0)
			return VC_ERR_FORMAT;
		uint64_t alignedOffset = offset - (offset % sector);
		size_t prefix = (size_t) (offset - alignedOffset);
		size_t total = prefix + size;
		total = ((total + sector - 1) / sector) * sector;
		if (prefix == 0 && total == size)
		{
			volume->volume->WriteSectors (
				ConstBufferPtr (static_cast<const uint8 *> (buffer), size), alignedOffset);
			return VC_OK;
		}
		SecureBuffer buf (total);
		volume->volume->ReadSectors (buf, alignedOffset);
		memcpy (buf.Ptr () + prefix, buffer, size);
		volume->volume->WriteSectors (buf, alignedOffset);
		return VC_OK;
	}
	catch (...)
	{
		return VC_ERR_IO;
	}
}

static uint16_t u16le (const uint8_t *p)
{
	return (uint16_t) (p[0] | (p[1] << 8));
}

static uint32_t u32le (const uint8_t *p)
{
	return (uint32_t) p[0] | ((uint32_t) p[1] << 8) | ((uint32_t) p[2] << 16) | ((uint32_t) p[3] << 24);
}

static void put16 (uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t) v;
	p[1] = (uint8_t) (v >> 8);
}

static void put32 (uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t) v;
	p[1] = (uint8_t) (v >> 8);
	p[2] = (uint8_t) (v >> 16);
	p[3] = (uint8_t) (v >> 24);
}

struct FatGeom
{
	uint32_t bytes_per_sector;
	uint32_t sectors_per_cluster;
	uint32_t cluster_size;
	uint32_t reserved;
	uint32_t fats;
	uint32_t root_entries;
	uint32_t fat_size_sectors;
	uint32_t root_cluster;
	uint64_t fat_offset;
	uint64_t root_offset;
	uint64_t data_offset;
	int fat32;
	int fat12;
	uint32_t fsinfo_sector;
	mutable int fsinfo_done;
	/* Clusters the boot sector's own sector count has room for. */
	uint32_t clusters;
};

static int fat_parse_geom (VcVolume *volume, FatGeom *g)
{
	uint32_t sector = vc_sector_size (volume);
	if (sector < 512)
		sector = 512;
	vc_bytes boot (sector);
	if (vc_read (volume, 0, &boot[0], sector) != VC_OK)
		return VC_ERR_IO;

	if (memcmp (&boot[3], "EXFAT   ", 8) == 0)
		return VC_ERR_UNSUPPORTED;

	g->bytes_per_sector = u16le (&boot[11]);
	g->sectors_per_cluster = boot[13];
	g->reserved = u16le (&boot[14]);
	g->fats = boot[16];
	g->root_entries = u16le (&boot[17]);
	uint16_t fat16Sectors = u16le (&boot[22]);
	uint32_t fat32Sectors = u32le (&boot[36]);
	g->root_cluster = u32le (&boot[44]);
	g->fat_size_sectors = fat16Sectors ? fat16Sectors : fat32Sectors;
	g->fat32 = g->root_entries == 0;
	g->fat12 = 0;
	g->fsinfo_sector = g->fat32 ? u16le (&boot[48]) : 0;
	g->fsinfo_done = 0;

	if (g->bytes_per_sector == 0 || g->sectors_per_cluster == 0 || g->fats == 0)
		return VC_ERR_FORMAT;
	/* Geometry against the decrypted volume (#18). A crafted boot sector
	 * could ask for huge clusters, a FAT or root past the end, or a data
	 * area that starts outside the volume, and every later scan and
	 * allocation was sized from those values. */
	{
		const uint32_t bps = g->bytes_per_sector;
		const uint32_t spc = g->sectors_per_cluster;
		if ((bps != 512 && bps != 1024 && bps != 2048 && bps != 4096) || (spc & (spc - 1)) != 0)
			return VC_ERR_FORMAT;
		if ((uint64_t) bps * spc > 65536u || g->reserved == 0 || g->fats > 4 || g->fat_size_sectors == 0)
			return VC_ERR_FORMAT;
		if (g->fat32 ? (g->root_cluster < 2 || g->root_cluster > 0x0FFFFFF6u) : g->root_entries == 0)
			return VC_ERR_FORMAT;
	}

	g->cluster_size = g->bytes_per_sector * g->sectors_per_cluster;
	g->fat_offset = (uint64_t) g->reserved * g->bytes_per_sector;
	uint64_t fatBytes = (uint64_t) g->fats * g->fat_size_sectors * g->bytes_per_sector;
	if (g->root_entries)
	{
		g->root_offset = g->fat_offset + fatBytes;
		g->data_offset = g->root_offset + (uint64_t) g->root_entries * 32;
	}
	else
	{
		g->root_offset = 0;
		g->data_offset = g->fat_offset + fatBytes;
	}

	uint32_t tot16 = u16le (&boot[19]);
	uint32_t tot32 = u32le (&boot[32]);
	uint32_t totalSecs = tot16 ? tot16 : tot32;
	if (totalSecs == 0 && g->bytes_per_sector)
		totalSecs = (uint32_t) (vc_size (volume) / g->bytes_per_sector);
	uint32_t rootSecs = 0;
	if (g->root_entries)
		rootSecs = (g->root_entries * 32 + g->bytes_per_sector - 1) / g->bytes_per_sector;
	uint32_t used = g->reserved + g->fats * g->fat_size_sectors + rootSecs;
	uint32_t dataSecs = totalSecs > used ? totalSecs - used : 0;
	uint32_t clusters = g->sectors_per_cluster ? dataSecs / g->sectors_per_cluster : 0;
	g->clusters = clusters;
	/* MS FAT: CountOfClusters < 4085 is FAT12, not the OEM "FAT16" string. */
	if (!g->fat32 && clusters < 4085u)
		g->fat12 = 1;
	/* Reserved area, FATs, root folder and at least one cluster inside the
	 * volume; the FAT long enough to hold the root cluster's entry. */
	const uint64_t vsize = vc_size (volume);
	if (g->data_offset >= vsize || g->cluster_size > vsize - g->data_offset)
		return VC_ERR_FORMAT;
	if (g->fat32)
	{
		const uint64_t fatEntries = (uint64_t) g->fat_size_sectors * g->bytes_per_sector / 4;
		const uint64_t heapClusters = (vsize - g->data_offset) / g->cluster_size;
		if (g->root_cluster >= fatEntries || g->root_cluster > heapClusters + 1)
			return VC_ERR_FORMAT;
	}
	return VC_OK;
}

/* fat_next's answer when the FAT itself cannot be read. Never a valid link,
 * never free (0), and fat_step turns it into VC_ERR_IO (#50). */
/* A healthy filesystem this app does not read, not a damaged FAT. Only asked
 * once the boot sector has failed the FAT checks. NTFS has its name in the
 * boot sector; ext2/3/4 have a magic number in the superblock at 1024. */
static bool other_filesystem (VcVolume *volume)
{
	uint8_t oem[8];
	uint8_t magic[2];
	if (vc_read (volume, 3, oem, sizeof (oem)) == VC_OK && memcmp (oem, "NTFS    ", 8) == 0)
		return true;
	return vc_read (volume, 1024 + 56, magic, sizeof (magic)) == VC_OK && u16le (magic) == 0xEF53u;
}

static int fat_load_geom (VcVolume *volume, FatGeom *g)
{
	int rc = fat_parse_geom (volume, g);
	return rc == VC_ERR_FORMAT && other_filesystem (volume) ? VC_ERR_UNSUPPORTED : rc;
}

static const uint32_t VC_FAT_READ_FAILED = 0xFFFFFFFFu;

static uint32_t fat12_get (VcVolume *volume, const FatGeom *g, uint32_t cluster)
{
	uint64_t off = g->fat_offset + (uint64_t) cluster + (cluster / 2);
	uint8_t b[2];
	if (vc_read (volume, off, b, 2) != VC_OK)
		return VC_FAT_READ_FAILED;
	uint16_t v = u16le (b);
	return (cluster & 1) ? (uint32_t) (v >> 4) : (uint32_t) (v & 0x0FFFu);
}

static int fat12_poke (VcVolume *volume, const FatGeom *g, uint32_t cluster, uint32_t value)
{
	uint32_t v12 = value & 0x0FFFu;
	uint64_t fatBytes = (uint64_t) g->fat_size_sectors * g->bytes_per_sector;
	for (uint32_t f = 0; f < g->fats; ++f)
	{
		uint64_t off = g->fat_offset + (uint64_t) f * fatBytes + (uint64_t) cluster + (cluster / 2);
		uint8_t b[2];
		if (vc_read (volume, off, b, 2) != VC_OK)
			return VC_ERR_IO;
		uint16_t old = u16le (b);
		uint16_t neu = (cluster & 1)
			? (uint16_t) ((old & 0x000Fu) | (v12 << 4))
			: (uint16_t) ((old & 0xF000u) | v12);
		put16 (b, neu);
		if (vc_write (volume, off, b, 2) != VC_OK)
			return VC_ERR_IO;
	}
	return VC_OK;
}

static uint32_t fat_next (VcVolume *volume, const FatGeom *g, uint32_t cluster)
{
	if (g->fat32)
	{
		uint8_t b[4];
		if (vc_read (volume, g->fat_offset + (uint64_t) cluster * 4, b, 4) != VC_OK)
			return VC_FAT_READ_FAILED;
		return u32le (b) & 0x0FFFFFFFu;
	}
	if (g->fat12)
		return fat12_get (volume, g, cluster);
	uint8_t b[2];
	if (vc_read (volume, g->fat_offset + (uint64_t) cluster * 2, b, 2) != VC_OK)
		return VC_FAT_READ_FAILED;
	return u16le (b);
}

static int fat_is_eof (const FatGeom *g, uint32_t cluster)
{
	if (g->fat32)
		return cluster >= 0x0FFFFFF8u;
	if (g->fat12)
		return cluster >= 0x0FF8u;
	return cluster >= 0xFFF8u;
}

static uint32_t fat_max_cluster (VcVolume *volume, const FatGeom *g);

/* One link of a chain, checked (#50). A FAT read that fails is VC_ERR_IO, not
 * the end of the chain. A link to 0 (free), 1, a bad-cluster mark, or past
 * the last cluster is VC_ERR_DAMAGED. At the end, *next is an EOF mark. */
static int fat_step (VcVolume *volume, const FatGeom *g, uint32_t maxc, uint32_t cluster, uint32_t *next)
{
	uint32_t v = fat_next (volume, g, cluster);
	if (v == VC_FAT_READ_FAILED)
		return VC_ERR_IO;
	if (fat_is_eof (g, v))
	{
		*next = v;
		return VC_OK;
	}
	if (v < 2 || v > maxc)
		return VC_ERR_DAMAGED;
	*next = v;
	return VC_OK;
}

static int file_size64 (FILE *f, uint64_t *out)
{
	if (!f || !out)
		return -1;
	if (fseeko (f, 0, SEEK_END) != 0)
		return -1;
	off_t sz = ftello (f);
	if (sz < 0)
		return -1;
	*out = (uint64_t) sz;
	if (fseeko (f, 0, SEEK_SET) != 0)
		return -1;
	return 0;
}

/* FAT spec: a directory holds at most 65536 entries of 32 bytes. */
enum { VC_FAT_DIR_MAX = 65536 * 32 };

/* Read a whole directory chain, or fail (#50 #70). It used to stop at a size
 * cap, or at a FAT read error, and report success with a prefix: writing
 * that prefix back put a grown cluster over a directory cluster that was
 * never loaded, and name checks missed names past the cap. */
static int fat_read_chain (VcVolume *volume, const FatGeom *g, uint32_t start, vc_bytes &out, size_t max_bytes,
	std::vector<uint32_t> *chain = nullptr)
{
	out.clear ();
	if (chain)
		chain->clear ();
	const uint32_t maxc = fat_max_cluster (volume, g);
	if (start < 2 || start > maxc)
		return VC_ERR_DAMAGED;
	std::vector<uint32_t> list;
	uint32_t cluster = start;
	for (uint32_t hops = 0;; ++hops)
	{
		if (hops >= maxc || out.size () + g->cluster_size > max_bytes)
			return VC_ERR_DAMAGED; /* a loop, or larger than any valid directory */
		uint64_t offset = g->data_offset + (uint64_t) (cluster - 2) * g->cluster_size;
		size_t at = out.size ();
		out.resize (at + g->cluster_size);
		if (vc_read (volume, offset, &out[at], g->cluster_size) != VC_OK)
			return VC_ERR_IO;
		list.push_back (cluster);
		uint32_t next = 0;
		int rc = fat_step (volume, g, maxc, cluster, &next);
		if (rc != VC_OK)
			return rc;
		if (fat_is_eof (g, next))
			break;
		cluster = next;
	}
	/* A chain that names one cluster twice loops (#18): it would be read,
	 * and later written, as two different parts of the folder. */
	std::vector<uint32_t> sorted (list);
	std::sort (sorted.begin (), sorted.end ());
	if (std::adjacent_find (sorted.begin (), sorted.end ()) != sorted.end ())
		return VC_ERR_DAMAGED;
	if (chain)
		*chain = list;
	return VC_OK;
}

static int fat_load_root (VcVolume *volume, const FatGeom *g, vc_bytes &dir)
{
	if (!g->fat32)
	{
		dir.resize ((size_t) g->root_entries * 32);
		return vc_read (volume, g->root_offset, &dir[0], dir.size ());
	}
	return fat_read_chain (volume, g, g->root_cluster, dir, VC_FAT_DIR_MAX);
}

static size_t utf16le_to_utf8 (const uint16_t *src, int count, char *out, size_t out_size)
{
	return vc_utf16_to_utf8_buf (src, count, 0xFFFFu, out, out_size);
}

static void lfn_piece (const uint8_t *e, uint16_t *out13)
{
	int n = 0;
	for (int k = 0; k < 5; ++k)
		out13[n++] = u16le (e + 1 + k * 2);
	for (int k = 0; k < 6; ++k)
		out13[n++] = u16le (e + 14 + k * 2);
	for (int k = 0; k < 2; ++k)
		out13[n++] = u16le (e + 28 + k * 2);
}

/* Visit every live entry of a directory buffer: visit (entry, from, at)
 * where `at` is the short entry's byte offset and `from` the first long-name
 * slot that belongs to it (== at without one). Return false to stop. Dot
 * entries and volume labels are not visited. */
static uint8_t fat_lfn_checksum (const uint8_t *short11);

/* Visit every live entry of a directory buffer: visit (entry, from, at)
 * where `at` is the short entry's byte offset and `from` the first long-name
 * slot that belongs to it (== at without one). Return false to stop. Dot
 * entries and volume labels are not visited.
 *
 * A long name belongs to the short entry only when its slots run N..1 in
 * order, the first has the 0x40 "last" flag, and every slot carries the
 * checksum of that short entry's 8.3 name (#52). Otherwise the slots are
 * orphans (a damaged folder, or a tool that does not know long names
 * renamed the file) and the entry is shown under its 8.3 name, as the
 * FAT spec and desktop systems do. */
template <class F>
static void fat_walk_dir (const uint8_t *dir, size_t bytes, F visit)
{
	uint16_t lfn[260];
	memset (lfn, 0, sizeof (lfn));
	size_t lfnStart = (size_t) -1;
	int lfnNext = 0;      /* sequence number the next slot must carry, 0 = none expected */
	uint8_t lfnSum = 0;
	bool lfnOk = false;
	auto drop = [&] () {
		memset (lfn, 0, sizeof (lfn));
		lfnStart = (size_t) -1;
		lfnNext = 0;
		lfnOk = false;
	};
	VcDirEntry e;
	for (size_t i = 0; i + 32 <= bytes; i += 32)
	{
		uint8_t first = dir[i];
		if (first == 0)
			break;
		if (first == 0xE5)
		{
			drop ();
			continue;
		}

		uint8_t attr = dir[i + 11];
		if (attr == 0x0F)
		{
			int seq = first & 0x3F;
			if (seq == 0 || seq > 20)
			{
				drop ();
				continue;
			}
			if (first & 0x40)
			{
				/* Start of a run (the highest piece comes first on disk). */
				drop ();
				lfnStart = i;
				lfnSum = dir[i + 13];
				lfnOk = true;
			}
			else if (!lfnOk || seq != lfnNext || dir[i + 13] != lfnSum)
			{
				/* Out of order, or another name's slot: the run is broken. */
				drop ();
				continue;
			}
			lfnNext = seq - 1;
			uint16_t piece[13];
			lfn_piece (&dir[i], piece);
			memcpy (lfn + (seq - 1) * 13, piece, sizeof (piece));
			continue;
		}
		if ((attr & 0x08) || dir[i] == '.')
		{
			drop ();
			continue;
		}

		if (lfnStart != (size_t) -1 && (!lfnOk || lfnNext != 0 || lfnSum != fat_lfn_checksum (&dir[i])))
			drop (); /* incomplete run, or the checksum names another 8.3 entry */

		memset (&e, 0, sizeof (e));
		if (lfn[0])
			utf16le_to_utf8 (lfn, 260, e.name, sizeof (e.name));
		if (!e.name[0])
		{
			char base[9];
			char ext[4];
			memset (base, 0, sizeof (base));
			memset (ext, 0, sizeof (ext));
			memcpy (base, &dir[i], 8);
			memcpy (ext, &dir[i + 8], 3);
			if ((uint8_t) base[0] == 0x05)
				base[0] = (char) 0xE5; /* FAT stores a leading 0xE5 as 0x05 */
			for (int n = 7; n >= 0 && base[n] == ' '; --n)
				base[n] = 0;
			for (int n = 2; n >= 0 && ext[n] == ' '; --n)
				ext[n] = 0;
			strncpy (e.name, base, sizeof (e.name) - 1);
			if (ext[0])
			{
				strncat (e.name, ".", sizeof (e.name) - strlen (e.name) - 1);
				strncat (e.name, ext, sizeof (e.name) - strlen (e.name) - 1);
			}
		}
		e.is_dir = (attr & 0x10) ? 1 : 0;
		e.size = u32le (&dir[i + 28]);
		e.first_cluster = u16le (&dir[i + 26]) | ((uint32_t) u16le (&dir[i + 20]) << 16);
		e.dos_time = u16le (&dir[i + 22]);
		e.dos_date = u16le (&dir[i + 24]);
		const size_t from = lfnStart == (size_t) -1 ? i : lfnStart;
		drop ();
		if (!visit (e, from, i))
			break;
	}
	vc_secure_wipe (&e, sizeof (e));
	vc_secure_wipe (lfn, sizeof (lfn));
}

static int fat_parse_dir (const uint8_t *dir, size_t bytes, VcDirEntry *entries, int max_entries, int skip)
{
	int count = 0;
	int seen = 0;
	if (skip < 0)
		skip = 0;
	if (max_entries <= 0)
		return 0;
	fat_walk_dir (dir, bytes, [&] (const VcDirEntry &e, size_t, size_t) {
		if (seen++ < skip)
			return true;
		entries[count++] = e;
		return count < max_entries;
	});
	return count;
}

/* The one entry a listed name refers to (#73), over the whole directory. An
 * exact byte match wins. Without one, a single case-insensitive match is
 * accepted. Returns 1 found, 0 none, -2 ambiguous: two exact matches (long
 * names cut to the same 255-byte prefix) or two case-insensitive matches with
 * no exact one. An ambiguous name is refused rather than guessed. */
static int fat_find_in (const uint8_t *dir, size_t bytes, const char *name, VcDirEntry *out,
	size_t *out_from, size_t *out_at)
{
	VcDirEntry exact, folded;
	size_t exactFrom = 0, exactAt = 0, foldedFrom = 0, foldedAt = 0;
	int exactCount = 0, foldedCount = 0;
	fat_walk_dir (dir, bytes, [&] (const VcDirEntry &e, size_t from, size_t at) {
		if (strcmp (e.name, name) == 0)
		{
			if (exactCount++ == 0)
			{
				exact = e;
				exactFrom = from;
				exactAt = at;
			}
		}
		else if (strcasecmp (e.name, name) == 0)
		{
			if (foldedCount++ == 0)
			{
				folded = e;
				foldedFrom = from;
				foldedAt = at;
			}
		}
		return true;
	});
	int rc;
	if (exactCount == 1 || (exactCount == 0 && foldedCount == 1))
	{
		const bool ex = exactCount == 1;
		if (out)
			*out = ex ? exact : folded;
		if (out_from)
			*out_from = ex ? exactFrom : foldedFrom;
		if (out_at)
			*out_at = ex ? exactAt : foldedAt;
		rc = 1;
	}
	else
		rc = (exactCount > 1 || foldedCount > 1) ? -2 : 0;
	if (exactCount)
		vc_secure_wipe (&exact, sizeof (exact));
	if (foldedCount)
		vc_secure_wipe (&folded, sizeof (folded));
	return rc;
}

/* The whole directory or an error, never a prefix (#50 #70). */
static int fat_load_dir (VcVolume *volume, const FatGeom *g, uint32_t cluster, vc_bytes &dir)
{
	if (!g->fat32 && cluster < 2)
		return fat_load_root (volume, g, dir);
	if (g->fat32 && cluster < 2)
		cluster = g->root_cluster;
	return fat_read_chain (volume, g, cluster, dir, VC_FAT_DIR_MAX);
}

static int fat_is_root_path (const char *path)
{
	if (!path || !path[0])
		return 1;
	while (*path == '/' || *path == '\\')
		++path;
	return *path == 0;
}

static const char *fat_next_component (const char *path, char *out, size_t out_size)
{
	while (*path == '/' || *path == '\\')
		++path;
	if (!*path)
		return nullptr;
	size_t n = 0;
	while (path[n] && path[n] != '/' && path[n] != '\\')
		++n;
	if (n == 0 || n >= out_size)
		return nullptr;
	memcpy (out, path, n);
	out[n] = 0;
	if (strcmp (out, ".") == 0 || strcmp (out, "..") == 0)
		return nullptr;
	return path + n;
}

static int fat_find_path (VcVolume *volume, const char *path, VcDirEntry *found)
{
	if (!path || !found)
		return VC_ERR_ARGUMENT;
	if (fat_is_root_path (path))
		return VC_ERR_UNSUPPORTED;

	FatGeom geom;
	int rc = fat_load_geom (volume, &geom);
	if (rc != VC_OK)
		return rc;

	uint32_t cluster = 0;
	const char *cursor = path;
	char name[256];
	for (;;)
	{
		const char *next = fat_next_component (cursor, name, sizeof (name));
		if (!next)
			return VC_ERR_ARGUMENT;
		vc_bytes dir;
		rc = fat_load_dir (volume, &geom, cluster, dir);
		if (rc != VC_OK)
			return rc;
		if (dir.empty ())
			return VC_ERR_IO;
		VcDirEntry hit;
		int got = fat_find_in (dir.data (), dir.size (), name, &hit, nullptr, nullptr);
		if (got == -2)
			return VC_ERR_UNSUPPORTED; /* two entries answer to this name (#73) */
		if (got != 1)
			return VC_ERR_IO;
		while (*next == '/' || *next == '\\')
			++next;
		if (!*next)
		{
			*found = hit;
			vc_secure_wipe (&hit, sizeof (hit));
			return VC_OK;
		}
		const int isDir = hit.is_dir;
		cluster = hit.first_cluster;
		vc_secure_wipe (&hit, sizeof (hit));
		if (!isDir)
			return VC_ERR_UNSUPPORTED;
		if (cluster < 2)
			return VC_ERR_DAMAGED; /* a folder at cluster 0 would read as the root */
		cursor = next;
	}
}

int vc_list_root (VcVolume *volume, VcDirEntry *entries, int max_entries)
{
	return vc_list_dir (volume, "/", entries, max_entries);
}

int vc_list_dir (VcVolume *volume, const char *path, VcDirEntry *entries, int max_entries)
{
	return vc_list_dir_from (volume, path, entries, max_entries, 0);
}

static int vc_list_dir_from_unguarded (VcVolume *volume, const char *path, VcDirEntry *entries, int max_entries, int skip)
{
	VC_ENTER_RC (volume);
	if (!volume || !entries || max_entries <= 0 || skip < 0)
		return VC_ERR_ARGUMENT;
	int ex = vc_exfat_probe (volume);
	if (ex < 0)
		return ex;
	if (ex)
		return vc_exfat_list_dir_from (volume, path, entries, max_entries, skip);

	FatGeom geom;
	int rc = fat_load_geom (volume, &geom);
	if (rc != VC_OK)
		return rc;

	uint32_t cluster = 0;
	if (!fat_is_root_path (path))
	{
		VcDirEntry dirent;
		rc = fat_find_path (volume, path, &dirent);
		if (rc != VC_OK)
			return rc;
		if (!dirent.is_dir)
			return VC_ERR_UNSUPPORTED;
		if (dirent.first_cluster < 2)
			return VC_ERR_DAMAGED;
		cluster = dirent.first_cluster;
	}

	vc_bytes dir;
	rc = fat_load_dir (volume, &geom, cluster, dir);
	if (rc != VC_OK)
		return rc;
	if (dir.empty ())
		return 0;
	return fat_parse_dir (&dir[0], dir.size (), entries, max_entries, skip);
}

static int fat_copy_file (VcVolume *volume, const VcDirEntry *entry, void *buffer, size_t buffer_size, size_t *out_size, FILE *dest)
{
	if (out_size)
		*out_size = 0;
	if (entry->is_dir)
		return VC_ERR_UNSUPPORTED;

	FatGeom geom;
	int rc = fat_load_geom (volume, &geom);
	if (rc != VC_OK)
		return rc;

	uint64_t remaining = entry->size;
	if (remaining == 0)
		return VC_OK;
	if (entry->first_cluster < 2)
		return VC_ERR_FORMAT;

	/* Every link checked and every cluster visited once (#18): a link out
	 * of range, to a free cluster, or back into the chain is damage, not
	 * more file. It used to follow any link and stop only on a hop count. */
	const uint32_t maxc = fat_max_cluster (volume, &geom);
	if (entry->first_cluster > maxc)
		return VC_ERR_DAMAGED;
	std::vector<bool> visited ((size_t) maxc + 1, false);
	uint32_t cluster = entry->first_cluster;
	size_t written = 0;
	vc_bytes chunk (geom.cluster_size);
	while (remaining)
	{
		if (visited[cluster])
			return VC_ERR_DAMAGED;
		visited[cluster] = true;
		if (vc_cancel_requested (volume))
			return VC_ERR_CANCELLED;
		uint64_t offset = geom.data_offset + (uint64_t) (cluster - 2) * geom.cluster_size;
		size_t n = remaining < geom.cluster_size ? (size_t) remaining : geom.cluster_size;
		if (vc_read (volume, offset, &chunk[0], n) != VC_OK)
			return VC_ERR_IO;
		if (dest)
		{
			if (fwrite (&chunk[0], 1, n, dest) != n)
				return VC_ERR_IO;
		}
		else if (buffer)
		{
			size_t room = buffer_size > written ? buffer_size - written : 0;
			size_t copy = n < room ? n : room;
			if (copy)
				memcpy ((uint8_t *) buffer + written, &chunk[0], copy);
			written += copy;
			if (out_size)
				*out_size = written;
			if (written >= buffer_size)
				return VC_OK;
		}
		remaining -= n;
		if (entry->size)
			vc_progress_tick ((int) (((entry->size - remaining) * 100ull) / entry->size), "Reading file");
		if (remaining == 0)
			break;
		uint32_t next = 0;
		int src = fat_step (volume, &geom, maxc, cluster, &next);
		if (src != VC_OK)
			return src;
		if (fat_is_eof (&geom, next))
			return VC_ERR_DAMAGED; /* the chain ends before the file does */
		cluster = next;
	}
	if (out_size && !dest)
		*out_size = written;
	return remaining ? VC_ERR_IO : VC_OK;
}

static int vc_read_file_unguarded (VcVolume *volume, const char *path, void *buffer, size_t buffer_size, size_t *out_size)
{
	if (out_size)
		*out_size = 0;
	VC_ENTER_RC (volume);
	if (!volume || !path || !buffer)
		return VC_ERR_ARGUMENT;
	int ex = vc_exfat_probe (volume);
	if (ex < 0)
		return ex;
	if (ex)
		return vc_exfat_read_file (volume, path, buffer, buffer_size, out_size);

	VcDirEntry entry;
	int rc = fat_find_path (volume, path, &entry);
	if (rc != VC_OK)
		return rc;
	return fat_copy_file (volume, &entry, buffer, buffer_size, out_size, nullptr);
}

static int vc_export_file_unguarded (VcVolume *volume, const char *path, const char *dest_path, uint64_t max_bytes = 0)
{
	VC_ENTER_RC (volume);
	if (!volume || !path || !dest_path)
		return VC_ERR_ARGUMENT;
	int ex = vc_exfat_probe (volume);
	if (ex < 0)
		return ex;
	if (ex)
		return vc_exfat_export (volume, path, dest_path, max_bytes);

	VcDirEntry entry;
	int rc = fat_find_path (volume, path, &entry);
	if (rc != VC_OK)
		return rc;
	if (entry.is_dir)
		return VC_ERR_UNSUPPORTED;
	if (max_bytes && entry.size > max_bytes)
		return VC_ERR_TOO_LARGE;

	FILE *out = fopen (dest_path, "wb");
	if (!out)
		return VC_ERR_IO;
	rc = fat_copy_file (volume, &entry, nullptr, 0, nullptr, out);
	if (fclose (out) != 0 && rc == VC_OK)
		rc = VC_ERR_IO;
	if (rc != VC_OK)
		vc_discard_partial (dest_path);
	return rc;
}

/* FAT32 max file size. Import streams by cluster; do not add a RAM cap here. */

static uint32_t fat_eof_mark (const FatGeom *g)
{
	if (g->fat32)
		return 0x0FFFFFFFu;
	if (g->fat12)
		return 0x0FFFu;
	return 0xFFFFu;
}

static uint32_t fat_max_cluster (VcVolume *volume, const FatGeom *g)
{
	uint64_t sz = vc_size (volume);
	if (sz <= g->data_offset + g->cluster_size)
		return 2;
	uint32_t clusters = (uint32_t) ((sz - g->data_offset) / g->cluster_size);
	/* The filesystem can be smaller than the volume (Volume Expander grows the
	 * container, not a FAT inside it). Its FAT has no entries past its own
	 * last cluster, so nothing beyond that may be counted or allocated. */
	if (clusters > g->clusters)
		clusters = g->clusters;
	uint32_t maxc = clusters + 1;
	if (g->fat12 && maxc > 0xFF4u)
		maxc = 0xFF4u;
	if (!g->fat32 && !g->fat12 && maxc > 0xFFF4u)
		maxc = 0xFFF4u;
	if (g->fat32 && maxc > 0x0FFFFFF6u)
		maxc = 0x0FFFFFF6u;
	uint64_t fatBytes = (uint64_t) g->fat_size_sectors * g->bytes_per_sector;
	if (g->fat12 && fatBytes >= 3)
	{
		uint32_t byFat = (uint32_t) (((fatBytes - 1) * 2) / 3);
		if (maxc > byFat)
			maxc = byFat;
	}
	return maxc;
}

/* FAT32 keeps a free-cluster count and a next-free hint in its FSInfo
 * sector. VC Port does not maintain them, so before its first FAT change it
 * marks both unknown (0xFFFFFFFF), which the spec allows and which makes
 * the OS recount. A stale count is what fsck reports and what a computer
 * shows as free space. */
static int fat32_fsinfo_unknown (VcVolume *volume, const FatGeom *g)
{
	if (!g->fat32 || g->fsinfo_done)
		return VC_OK;
	g->fsinfo_done = 1;
	if (g->fsinfo_sector == 0 || g->fsinfo_sector == 0xFFFF || g->fsinfo_sector >= g->reserved)
		return VC_OK;
	uint64_t at = (uint64_t) g->fsinfo_sector * g->bytes_per_sector;
	uint8_t b[512];
	if (vc_read (volume, at, b, sizeof (b)) != VC_OK)
		return VC_ERR_IO;
	if (u32le (b) != 0x41615252u || u32le (b + 484) != 0x61417272u)
		return VC_OK;
	if (u32le (b + 488) == 0xFFFFFFFFu && u32le (b + 492) == 0xFFFFFFFFu)
		return VC_OK;
	put32 (b + 488, 0xFFFFFFFFu);
	put32 (b + 492, 0xFFFFFFFFu);
	return vc_write (volume, at + 488, b + 488, 8) == VC_OK ? VC_OK : VC_ERR_IO;
}

static int fat_poke (VcVolume *volume, const FatGeom *g, uint32_t cluster, uint32_t value)
{
	if (fat32_fsinfo_unknown (volume, g) != VC_OK)
		return VC_ERR_IO;
	if (g->fat12)
		return fat12_poke (volume, g, cluster, value);
	uint64_t fatBytes = (uint64_t) g->fat_size_sectors * g->bytes_per_sector;
	for (uint32_t f = 0; f < g->fats; ++f)
	{
		uint64_t base = g->fat_offset + (uint64_t) f * fatBytes;
		if (g->fat32)
		{
			uint8_t b[4];
			put32 (b, value & 0x0FFFFFFFu);
			if (vc_write (volume, base + (uint64_t) cluster * 4, b, 4) != VC_OK)
				return VC_ERR_IO;
		}
		else
		{
			uint8_t b[2];
			put16 (b, (uint16_t) value);
			if (vc_write (volume, base + (uint64_t) cluster * 2, b, 2) != VC_OK)
				return VC_ERR_IO;
		}
	}
	return VC_OK;
}

static uint32_t fat_find_free (VcVolume *volume, const FatGeom *g, uint32_t start = 2)
{
	uint32_t maxc = fat_max_cluster (volume, g);
	if (start < 2)
		start = 2;
	for (uint32_t c = start; c <= maxc; ++c)
	{
		uint32_t v = fat_next (volume, g, c);
		if (v == 0)
			return c;
	}
	for (uint32_t c = 2; c < start && c <= maxc; ++c)
	{
		uint32_t v = fat_next (volume, g, c);
		if (v == 0)
			return c;
	}
	return 0;
}

static int fat_utf8_to_utf16 (const char *s, uint16_t *out, int max)
{
	return max > 0 ? (int) vc_utf8_to_utf16_units (s, out, (size_t) max) : 0;
}

static uint8_t fat_lfn_checksum (const uint8_t *short11)
{
	uint8_t sum = 0;
	for (int i = 0; i < 11; ++i)
		sum = (uint8_t) (((sum & 1) ? 0x80 : 0) + (sum >> 1) + short11[i]);
	return sum;
}

/* One byte of a generated 8.3 name, or 0 to skip it. Bytes of a UTF-8
 * sequence become '_' (the long name carries the real text), so the short
 * entry never starts with 0xE5, the FAT deleted-entry marker (issue #76). */
static unsigned char fat_short_char (unsigned char c)
{
	if (c <= 32 || c == 0x7F || c == '.' || strchr ("\"+,:;=[]/*|\\<>?", c))
		return 0;
	if (c >= 0x80)
		return '_';
	if (c >= 'a' && c <= 'z')
		c = (unsigned char) (c - 32);
	return c;
}

static void fat_make_short11 (const char *name, uint8_t short11[11])
{
	memset (short11, ' ', 11);
	const char *dot = strrchr (name, '.');
	const char *baseEnd = dot ? dot : name + strlen (name);
	int b = 0;
	for (const char *p = name; p < baseEnd && b < 8; ++p)
	{
		unsigned char c = fat_short_char ((unsigned char) *p);
		if (!c)
			continue;
		short11[b++] = c;
	}
	if (b == 0)
	{
		short11[0] = 'F';
		short11[1] = 'I';
		short11[2] = 'L';
		short11[3] = 'E';
	}
	if (dot)
	{
		int e = 0;
		for (const char *p = dot + 1; *p && e < 3; ++p)
		{
			unsigned char c = fat_short_char ((unsigned char) *p);
			if (!c)
				continue;
			short11[8 + e++] = c;
		}
	}
}

static int fat_short_taken (const uint8_t *dir, size_t bytes, const uint8_t short11[11])
{
	for (size_t i = 0; i + 32 <= bytes; i += 32)
	{
		if (dir[i] == 0)
			break;
		if (dir[i] == 0xE5 || dir[i + 11] == 0x0F)
			continue;
		if (memcmp (&dir[i], short11, 11) == 0)
			return 1;
	}
	return 0;
}

/* Pick a free 8.3 alias. Tails used to stop at ~99, so the 100th similar
 * long name in one folder reused GROWN~99 and every later one did too:
 * duplicate short names that fsck.fat flags and Windows can mix up. Go up to
 * ~999999 (one base character kept) and fail rather than duplicate. */
static int fat_unique_short11 (const uint8_t *dir, size_t bytes, uint8_t short11[11])
{
	uint8_t base[11];
	memcpy (base, short11, 11);
	if (!fat_short_taken (dir, bytes, short11))
		return VC_OK;
	for (int n = 1; n < 1000000; ++n)
	{
		memcpy (short11, base, 11);
		char tag[8];
		snprintf (tag, sizeof (tag), "~%d", n);
		size_t tlen = strlen (tag);
		int keep = 8 - (int) tlen;
		if (keep < 1)
			keep = 1;
		/* Keep the tail directly after the base name, so "AB" gives "AB~1". */
		int used = 0;
		while (used < keep && base[used] != ' ')
			++used;
		memset (short11, ' ', 8);
		memcpy (short11, base, (size_t) used);
		memcpy (short11 + used, tag, tlen);
		if (!fat_short_taken (dir, bytes, short11))
			return VC_OK;
	}
	return VC_ERR_FORMAT;
}

static void fat_write_lfn_slot (uint8_t *e, int seq, int last, uint8_t sum, const uint16_t *utf16, int utf16n)
{
	memset (e, 0, 32);
	e[0] = (uint8_t) (seq | (last ? 0x40 : 0));
	e[11] = 0x0F;
	e[13] = sum;
	uint16_t piece[13];
	for (int i = 0; i < 13; ++i)
	{
		int src = (seq - 1) * 13 + i;
		piece[i] = (src < utf16n) ? utf16[src] : (src == utf16n ? 0 : 0xFFFF);
	}
	for (int k = 0; k < 5; ++k)
		put16 (e + 1 + k * 2, piece[k]);
	for (int k = 0; k < 6; ++k)
		put16 (e + 14 + k * 2, piece[5 + k]);
	for (int k = 0; k < 2; ++k)
		put16 (e + 28 + k * 2, piece[11 + k]);
}

static int fat_find_slots (vc_bytes &dir, int needed)
{
	int run = 0;
	int runAt = -1;
	for (size_t i = 0; i + 32 <= dir.size (); i += 32)
	{
		uint8_t first = dir[i];
		if (first == 0 || first == 0xE5)
		{
			if (run == 0)
				runAt = (int) (i / 32);
			++run;
			if (run >= needed)
				return runAt;
			if (first == 0)
			{
				size_t needBytes = (size_t) needed * 32;
				size_t from = (size_t) runAt * 32;
				if (from + needBytes <= dir.size ())
					return runAt;
				return -1;
			}
		}
		else
		{
			run = 0;
			runAt = -1;
		}
	}
	return -1;
}

static const char *fat_basename (const char *path)
{
	if (!path || !path[0])
		return "FILE";
	const char *s = path;
	for (const char *p = path; *p; ++p)
	{
		if (*p == '/' || *p == '\\')
			s = p + 1;
	}
	return *s ? s : "FILE";
}

static int fat_writable (VcVolume *volume)
{
	if (!volume || !volume->volume)
		return VC_ERR_ARGUMENT;
	if (volume->read_only)
		return VC_ERR_UNSUPPORTED;
	if (volume->volume->IsHiddenVolumeProtectionTriggered ())
		return VC_ERR_IO;
	return VC_OK;
}

static int fat_flush (VcVolume *volume)
{
	if (IoFault (VC_IO_FLUSH))
		return VC_ERR_IO;
	try
	{
		if (volume->volume && volume->volume->GetFile ())
			volume->volume->GetFile ()->Flush ();
	}
	catch (...)
	{
		/* fsync or USB SYNCHRONIZE CACHE failed: the last writes may not be
		 * on the medium. Say so instead of reporting success. */
		return VC_ERR_IO;
	}
	return VC_OK;
}

static int fat_name_bad (const char *name)
{
	if (!name || !name[0] || strcmp (name, ".") == 0 || strcmp (name, "..") == 0)
		return 1;
	return strpbrk (name, "\\/:*?\"<>|") != nullptr;
}

static void fat_dos_now (uint16_t *t, uint16_t *d)
{
	time_t now = time (nullptr);
	struct tm tm;
	memset (&tm, 0, sizeof (tm));
#ifdef _WIN32
	gmtime_s (&tm, &now);
#else
	gmtime_r (&now, &tm);
#endif
	int year = tm.tm_year + 1900;
	if (year < 1980)
		year = 1980;
	if (year > 2107)
		year = 2107;
	*d = (uint16_t) (((year - 1980) << 9) | ((tm.tm_mon + 1) << 5) | tm.tm_mday);
	*t = (uint16_t) ((tm.tm_hour << 11) | (tm.tm_min << 5) | (tm.tm_sec / 2));
}

static int fat_split_parent (const char *path, char *parent, size_t parent_sz, char *leaf, size_t leaf_sz)
{
	if (!path || !parent || !leaf || parent_sz < 2 || leaf_sz < 2)
		return VC_ERR_ARGUMENT;
	parent[0] = 0;
	leaf[0] = 0;
	const char *slash = nullptr;
	for (const char *p = path; *p; ++p)
	{
		if (*p == '/' || *p == '\\')
			slash = p;
	}
	if (!slash)
		snprintf (leaf, leaf_sz, "%s", path);
	else
	{
		size_t plen = (size_t) (slash - path);
		if (plen >= parent_sz)
			return VC_ERR_ARGUMENT;
		memcpy (parent, path, plen);
		parent[plen] = 0;
		snprintf (leaf, leaf_sz, "%s", slash + 1);
	}
	return leaf[0] ? VC_OK : VC_ERR_ARGUMENT;
}

static int fat_parent_cluster (VcVolume *volume, const char *parent, uint32_t *out)
{
	*out = 0;
	if (fat_is_root_path (parent))
		return VC_OK;
	VcDirEntry dirent;
	int rc = fat_find_path (volume, parent, &dirent);
	if (rc != VC_OK)
		return rc;
	if (!dirent.is_dir)
		return VC_ERR_UNSUPPORTED;
	if (dirent.first_cluster < 2)
		return VC_ERR_DAMAGED; /* a folder at cluster 0 would read as the root */
	*out = dirent.first_cluster;
	return VC_OK;
}

static int fat_name_exists (const vc_bytes &dir, const char *name)
{
	int hit = 0;
	fat_walk_dir (dir.data (), dir.size (), [&] (const VcDirEntry &e, size_t, size_t) {
		if (strcasecmp (e.name, name) == 0)
			hit = 1;
		return !hit;
	});
	return hit;
}

/* Free slots in [lo, hi) of a directory buffer (byte offsets), or -1. A run
 * may start at a deleted slot or at the end marker. Refused when an end
 * marker sits before lo: a name placed behind it would be invisible. */
static int fat_find_slots_in (const vc_bytes &dir, int needed, size_t lo, size_t hi)
{
	if (hi > dir.size ())
		hi = dir.size ();
	for (size_t i = 0; i < lo && i + 32 <= dir.size (); i += 32)
	{
		if (dir[i] == 0)
			return -1;
	}
	int run = 0;
	size_t runAt = 0;
	for (size_t i = lo; i + 32 <= hi; i += 32)
	{
		uint8_t first = dir[i];
		if (first == 0 || first == 0xE5)
		{
			if (run == 0)
				runAt = i;
			++run;
			if (run >= needed)
				return (int) (runAt / 32);
			if (first == 0)
				return runAt + (size_t) needed * 32 <= hi ? (int) (runAt / 32) : -1;
		}
		else
			run = 0;
	}
	return -1;
}

/* A directory as loaded: the whole of it, where each unit (cluster, or
 * sector of a fixed FAT12/16 root) sits on the volume, and a copy of what
 * the volume holds so only changed units are written. */
struct FatDir
{
	uint32_t cluster = 0;        /* 0 = fixed FAT12/16 root */
	vc_bytes bytes;              /* working copy */
	vc_bytes disk;               /* what the volume holds now */
	std::vector<uint32_t> chain; /* empty for the fixed root */
	std::vector<uint64_t> units;
	size_t unit = 512;
};

static int fat_open_dir (VcVolume *volume, const FatGeom *g, uint32_t cluster, FatDir &d)
{
	d.chain.clear ();
	d.units.clear ();
	int rc;
	if (!g->fat32 && cluster < 2)
	{
		d.cluster = 0;
		rc = fat_load_root (volume, g, d.bytes);
		if (rc != VC_OK)
			return rc;
		d.unit = g->bytes_per_sector;
		for (size_t off = 0; off < d.bytes.size (); off += d.unit)
			d.units.push_back (g->root_offset + off);
	}
	else
	{
		d.cluster = cluster < 2 ? g->root_cluster : cluster;
		rc = fat_read_chain (volume, g, d.cluster, d.bytes, VC_FAT_DIR_MAX, &d.chain);
		if (rc != VC_OK)
			return rc;
		d.unit = g->cluster_size;
		for (uint32_t c : d.chain)
			d.units.push_back (g->data_offset + (uint64_t) (c - 2) * g->cluster_size);
	}
	if (d.bytes.empty ())
		return VC_ERR_IO;
	d.disk = d.bytes;
	return VC_OK;
}

/* Write d.bytes where it differs from d.disk, in the order vc_dir_store.h
 * describes, then flush. On failure, put d.disk back. *clean is 1 when the
 * directory on the volume is known to match d.disk afterwards (nothing was
 * written, or the old bytes went back and were flushed). Only then may a
 * caller free clusters that the new entry would have named (#84). */
static int fat_dir_commit (VcVolume *volume, FatDir &d, size_t key_at, int mode, int *clean)
{
	*clean = 0;
	int wrote = 0;
	int rc = vc_dir_store_units (volume, d.units, d.unit, d.disk.data (), d.disk.size (),
		d.bytes.data (), d.bytes.size (), key_at, mode, fat_flush, &wrote);
	if (rc == VC_OK)
		rc = fat_flush (volume);
	if (rc == VC_OK)
	{
		d.disk = d.bytes;
		return VC_OK;
	}
	if (!wrote)
		*clean = 1;
	else
	{
		int back = vc_dir_store_units (volume, d.units, d.unit, d.bytes.data (), d.bytes.size (),
			d.disk.data (), d.disk.size (), key_at, mode == VC_DIR_ADD ? VC_DIR_REMOVE : VC_DIR_ADD,
			fat_flush, &wrote);
		if (back == VC_OK && fat_flush (volume) == VC_OK)
			*clean = 1;
	}
	d.bytes = d.disk;
	return rc;
}

/* Walk a chain and check every link before anything is freed: a chain that
 * leaves the volume, loops, or cannot be read is VC_ERR_DAMAGED / VC_ERR_IO
 * and nothing is touched. */
static int fat_check_chain (VcVolume *volume, const FatGeom *g, uint32_t start)
{
	const uint32_t maxc = fat_max_cluster (volume, g);
	if (start < 2 || start > maxc)
		return VC_ERR_DAMAGED;
	uint32_t c = start;
	for (uint32_t hops = 0;; ++hops)
	{
		if (hops >= maxc)
			return VC_ERR_DAMAGED;
		uint32_t next = 0;
		int rc = fat_step (volume, g, maxc, c, &next);
		if (rc != VC_OK)
			return rc;
		if (fat_is_eof (g, next))
			return VC_OK;
		c = next;
	}
}

static int fat_free_chain (VcVolume *volume, const FatGeom *g, uint32_t start)
{
	int rc = fat_check_chain (volume, g, start);
	if (rc != VC_OK)
		return rc;
	/* Keep going past a failed write: the name is already gone, so each
	 * cluster freed is one less lost. Report the first error. */
	const uint32_t maxc = fat_max_cluster (volume, g);
	uint32_t c = start;
	int first = VC_OK;
	for (;;)
	{
		uint32_t next = 0;
		rc = fat_step (volume, g, maxc, c, &next);
		if (rc != VC_OK)
			return first != VC_OK ? first : rc;
		if (fat_poke (volume, g, c, 0) != VC_OK && first == VC_OK)
			first = VC_ERR_IO;
		if (fat_is_eof (g, next))
			return first;
		c = next;
	}
}

/* Mark every listed cluster free, including one whose allocation write
 * failed half way (#51). Keeps going after an error; returns the first. */
static int fat_release (VcVolume *volume, const FatGeom *g, const std::vector<uint32_t> &clusters)
{
	int first = VC_OK;
	for (uint32_t c : clusters)
	{
		if (fat_poke (volume, g, c, 0) != VC_OK && first == VC_OK)
			first = VC_ERR_IO;
	}
	return first;
}

/* One more zeroed cluster at the end of a directory chain. The cluster is
 * zeroed before it joins the chain and the chain is put back if linking
 * fails, so a failure leaves the directory as it was (#51). */
static int fat_grow_dir (VcVolume *volume, const FatGeom *g, FatDir &d)
{
	if (d.chain.empty ())
		return VC_ERR_MEMORY; /* the fixed FAT12/16 root cannot grow */
	if (d.bytes.size () + g->cluster_size > VC_FAT_DIR_MAX)
		return VC_ERR_MEMORY;
	uint32_t extra = fat_find_free (volume, g);
	if (!extra)
		return VC_ERR_MEMORY;
	vc_bytes z (g->cluster_size, 0);
	uint64_t pos = g->data_offset + (uint64_t) (extra - 2) * g->cluster_size;
	if (vc_write (volume, pos, z.data (), z.size ()) != VC_OK)
		return VC_ERR_IO;
	if (fat_poke (volume, g, extra, fat_eof_mark (g)) != VC_OK)
	{
		fat_poke (volume, g, extra, 0);
		return VC_ERR_IO;
	}
	if (fat_poke (volume, g, d.chain.back (), extra) != VC_OK)
	{
		fat_poke (volume, g, d.chain.back (), fat_eof_mark (g));
		fat_poke (volume, g, extra, 0);
		return VC_ERR_IO;
	}
	d.chain.push_back (extra);
	d.units.push_back (pos);
	d.bytes.insert (d.bytes.end (), z.begin (), z.end ());
	d.disk.insert (d.disk.end (), z.begin (), z.end ());
	return VC_OK;
}

static int fat_entry_slots (const char *name, uint16_t *utf16, int *utf16n)
{
	*utf16n = fat_utf8_to_utf16 (name, utf16, 255);
	int lfnSlots = *utf16n <= 0 ? 0 : (*utf16n + 12) / 13;
	return lfnSlots + 1;
}

/* Write a long name and its short entry at `slot` of `dir`. With `like`, the
 * short entry keeps that entry's attributes, times, cluster and size (a
 * rename); otherwise they come from attr/first/size and now. Returns the
 * short entry's byte offset. */
static size_t fat_write_entry (vc_bytes &dir, int slot, const char *name, const uint8_t short11[11],
	uint8_t attr, uint32_t first, uint32_t size, const uint8_t *like)
{
	uint16_t utf16[260];
	int utf16n = 0;
	int lfnSlots = fat_entry_slots (name, utf16, &utf16n) - 1;
	uint8_t sum = fat_lfn_checksum (short11);
	size_t at = (size_t) slot * 32;
	for (int seq = lfnSlots; seq >= 1; --seq)
	{
		fat_write_lfn_slot (&dir[at], seq, seq == lfnSlots, sum, utf16, utf16n);
		at += 32;
	}
	if (like)
	{
		memcpy (&dir[at + 11], like + 11, 21);
	}
	else
	{
		memset (&dir[at], 0, 32);
		dir[at + 11] = attr;
		uint16_t t = 0, d = 0;
		fat_dos_now (&t, &d);
		put16 (&dir[at + 22], t);
		put16 (&dir[at + 24], d);
		put16 (&dir[at + 26], (uint16_t) first);
		put16 (&dir[at + 20], (uint16_t) (first >> 16));
		put32 (&dir[at + 28], size);
	}
	memcpy (&dir[at], short11, 11);
	vc_secure_wipe (utf16, sizeof (utf16));
	return at;
}

/* Place a new entry in d.bytes only, growing the directory on disk when it
 * has no room (the grown cluster is zeroed and empty, so it is harmless if
 * the entry is never written). *key_at = offset of the short entry. */
static int fat_place_entry (VcVolume *volume, const FatGeom *g, FatDir &d, const char *name,
	uint8_t attr, uint32_t first, uint32_t size, const uint8_t *like, size_t *key_at)
{
	if (fat_name_exists (d.bytes, name))
		return VC_ERR_FORMAT;
	uint16_t utf16[260];
	int utf16n = 0;
	int needed = fat_entry_slots (name, utf16, &utf16n);
	vc_secure_wipe (utf16, sizeof (utf16));
	int slot = fat_find_slots (d.bytes, needed);
	while (slot < 0)
	{
		int rc = fat_grow_dir (volume, g, d);
		if (rc != VC_OK)
			return rc;
		slot = fat_find_slots (d.bytes, needed);
	}
	uint8_t short11[11];
	fat_make_short11 (name, short11);
	int urc = fat_unique_short11 (d.bytes.data (), d.bytes.size (), short11);
	if (urc != VC_OK)
		return urc;
	*key_at = fat_write_entry (d.bytes, slot, name, short11, attr, first, size, like);
	return VC_OK;
}

static void fat_mark_deleted (vc_bytes &dir, size_t from, size_t at)
{
	for (size_t k = from; k <= at; k += 32)
		dir[k] = 0xE5;
}

/* Find `leaf` in a loaded directory: 1 found, VC_ERR_UNSUPPORTED when two
 * entries answer to it (#73), VC_ERR_IO when absent. */
static int fat_locate (const FatDir &d, const char *leaf, VcDirEntry *e, size_t *from, size_t *at)
{
	int got = fat_find_in (d.bytes.data (), d.bytes.size (), leaf, e, from, at);
	if (got == -2)
		return VC_ERR_UNSUPPORTED;
	return got == 1 ? VC_OK : VC_ERR_IO;
}

/* Drop the entry for `leaf`, then free its clusters (#22). The chain is
 * checked before anything is written; the name goes first and is flushed,
 * so a failure afterwards leaves lost clusters a disk checker reclaims,
 * never a name over freed space. */
static int fat_remove_named (VcVolume *volume, const FatGeom *g, FatDir &d, const char *leaf)
{
	VcDirEntry e;
	size_t from = 0, at = 0;
	int rc = fat_locate (d, leaf, &e, &from, &at);
	if (rc != VC_OK)
		return rc;
	const uint32_t first = e.first_cluster;
	vc_secure_wipe (&e, sizeof (e));
	if (first >= 2)
	{
		rc = fat_check_chain (volume, g, first);
		if (rc != VC_OK)
			return rc;
	}
	fat_mark_deleted (d.bytes, from, at);
	int clean = 0;
	rc = fat_dir_commit (volume, d, at, VC_DIR_REMOVE, &clean);
	if (rc != VC_OK)
		return rc;
	if (first < 2)
		return VC_OK;
	rc = fat_free_chain (volume, g, first);
	int fr = fat_flush (volume);
	return rc != VC_OK ? rc : fr;
}

/* src_path is a normal file in cache. FAT files over 4 GiB return
 * VC_ERR_MEMORY. The caller flushes and writes the cache container back.
 * Order (#22 #51 #84): allocate, write the data, flush, then add the name
 * and flush. Any failure before the name frees every allocated cluster; a
 * failed name write frees them only once the old directory is back. */
static int vc_import_file_unguarded (VcVolume *volume, const char *dest_dir, const char *src_path, const char *dest_name)
{
	VC_ENTER_RC (volume);
	int wr = fat_writable (volume);
	if (wr != VC_OK)
		return wr;
	int ex = vc_exfat_probe (volume);
	if (ex < 0)
		return ex;
	if (ex)
		return vc_exfat_import (volume, dest_dir, src_path, dest_name);
	if (!src_path || !src_path[0])
		return VC_ERR_ARGUMENT;
	const char *name = dest_name && dest_name[0] ? dest_name : fat_basename (src_path);
	name = fat_basename (name);
	if (fat_name_bad (name))
		return VC_ERR_ARGUMENT;

	FatGeom geom;
	int rc = fat_load_geom (volume, &geom);
	if (rc != VC_OK)
		return rc;

	uint32_t dirCluster = 0;
	rc = fat_parent_cluster (volume, dest_dir, &dirCluster);
	if (rc != VC_OK)
		return rc;

	FatDir d;
	rc = fat_open_dir (volume, &geom, dirCluster, d);
	if (rc != VC_OK)
		return rc;
	if (fat_name_exists (d.bytes, name))
		return VC_ERR_FORMAT;

	FILE *in = fopen (src_path, "rb");
	if (!in)
		return VC_ERR_IO;
	uint64_t size = 0;
	if (file_size64 (in, &size) != 0)
	{
		fclose (in);
		return VC_ERR_IO;
	}
	if (size > 0xFFFFFFFFull)
	{
		fclose (in);
		return VC_ERR_MEMORY;
	}

	uint32_t nClusters = size == 0 ? 0 : (uint32_t) ((size + geom.cluster_size - 1) / geom.cluster_size);
	std::vector<uint32_t> chain;
	chain.reserve (nClusters);
	auto undo = [&] (int code) {
		fclose (in);
		fat_release (volume, &geom, chain);
		fat_flush (volume);
		return code;
	};
	uint32_t hint = 2;
	for (uint32_t i = 0; i < nClusters; ++i)
	{
		uint32_t c = fat_find_free (volume, &geom, hint);
		if (!c)
			return undo (VC_ERR_MEMORY);
		/* Listed before the write: a half-done FAT update is undone too. */
		chain.push_back (c);
		if (fat_poke (volume, &geom, c, fat_eof_mark (&geom)) != VC_OK)
			return undo (VC_ERR_IO);
		hint = c + 1;
	}
	for (size_t i = 0; i + 1 < chain.size (); ++i)
	{
		if (fat_poke (volume, &geom, chain[i], chain[i + 1]) != VC_OK)
			return undo (VC_ERR_IO);
	}

	vc_bytes chunk (geom.cluster_size, 0);
	uint64_t remaining = size;
	vc_progress_set (0, "Copying into volume");
	for (uint32_t c : chain)
	{
		/* Closing. No name points at the chain yet, so freeing it leaves
		 * the filesystem as it was before the copy. */
		if (vc_cancel_requested (volume))
			return undo (VC_ERR_CANCELLED);
		size_t nread = remaining < geom.cluster_size ? (size_t) remaining : geom.cluster_size;
		if (nread < geom.cluster_size)
			memset (chunk.data (), 0, chunk.size ());
		if (nread && fread (chunk.data (), 1, nread, in) != nread)
			return undo (VC_ERR_IO);
		uint64_t pos = geom.data_offset + (uint64_t) (c - 2) * geom.cluster_size;
		if (vc_write (volume, pos, chunk.data (), chunk.size ()) != VC_OK)
			return undo (VC_ERR_IO);
		remaining -= nread;
		if (size)
			vc_progress_tick ((int) (((size - remaining) * 100ull) / size), "Copying into volume");
	}
	/* Data and chain on the medium before any name points at them. */
	if (fat_flush (volume) != VC_OK)
		return undo (VC_ERR_IO);
	fclose (in);

	size_t key = 0;
	rc = fat_place_entry (volume, &geom, d, name, 0x20, chain.empty () ? 0 : chain[0], (uint32_t) size, nullptr, &key);
	if (rc != VC_OK)
	{
		fat_release (volume, &geom, chain);
		fat_flush (volume);
		return rc;
	}
	int clean = 0;
	rc = fat_dir_commit (volume, d, key, VC_DIR_ADD, &clean);
	if (rc != VC_OK && clean)
	{
		/* The directory is known to be as before: nothing names the data. */
		fat_release (volume, &geom, chain);
		fat_flush (volume);
	}
	/* Not clean: the name may be on disk over its complete data. Keep the
	 * clusters (#84): a name over freed space is the corruption to avoid;
	 * lost clusters are what a disk checker reclaims. */
	return rc;
}

static int vc_delete_file_unguarded (VcVolume *volume, const char *path)
{
	VC_ENTER_RC (volume);
	int wr = fat_writable (volume);
	if (wr != VC_OK)
		return wr;
	int ex = vc_exfat_probe (volume);
	if (ex < 0)
		return ex;
	if (ex)
		return vc_exfat_delete (volume, path);
	if (!path)
		return VC_ERR_ARGUMENT;
	VcDirEntry entry;
	int rc = fat_find_path (volume, path, &entry);
	if (rc != VC_OK)
		return rc;
	if (entry.is_dir)
		return VC_ERR_UNSUPPORTED;
	FatGeom geom;
	rc = fat_load_geom (volume, &geom);
	if (rc != VC_OK)
		return rc;
	char parent[512];
	char leaf[256];
	rc = fat_split_parent (path, parent, sizeof (parent), leaf, sizeof (leaf));
	if (rc != VC_OK)
		return rc;
	uint32_t dirCluster = 0;
	rc = fat_parent_cluster (volume, parent, &dirCluster);
	if (rc != VC_OK)
		return rc;
	FatDir d;
	rc = fat_open_dir (volume, &geom, dirCluster, d);
	if (rc != VC_OK)
		return rc;
	return fat_remove_named (volume, &geom, d, leaf);
}

/* Order (#51 #84): write the new folder's cluster, mark it used, flush, then
 * add the name. A failure before the name frees the cluster; a failed name
 * write frees it only once the old directory is back. */
static int vc_mkdir_unguarded (VcVolume *volume, const char *parent_dir, const char *name)
{
	VC_ENTER_RC (volume);
	int wr = fat_writable (volume);
	if (wr != VC_OK)
		return wr;
	int ex = vc_exfat_probe (volume);
	if (ex < 0)
		return ex;
	if (ex)
		return vc_exfat_mkdir (volume, parent_dir, name);
	name = fat_basename (name);
	if (fat_name_bad (name))
		return VC_ERR_ARGUMENT;
	FatGeom geom;
	int rc = fat_load_geom (volume, &geom);
	if (rc != VC_OK)
		return rc;
	uint32_t dirCluster = 0;
	rc = fat_parent_cluster (volume, parent_dir, &dirCluster);
	if (rc != VC_OK)
		return rc;
	FatDir d;
	rc = fat_open_dir (volume, &geom, dirCluster, d);
	if (rc != VC_OK)
		return rc;
	if (fat_name_exists (d.bytes, name))
		return VC_ERR_FORMAT;
	uint32_t neu = fat_find_free (volume, &geom);
	if (!neu)
		return VC_ERR_MEMORY;
	vc_bytes body (geom.cluster_size, 0);
	memset (&body[0], ' ', 11);
	body[0] = '.';
	body[11] = 0x10;
	put16 (&body[26], (uint16_t) neu);
	put16 (&body[20], (uint16_t) (neu >> 16));
	memset (&body[32], ' ', 11);
	body[32] = '.';
	body[33] = '.';
	body[32 + 11] = 0x10;
	/* ".." names the root as cluster 0, also on FAT32. */
	uint32_t parentCl = dirCluster < 2 ? 0 : dirCluster;
	if (geom.fat32 && parentCl == geom.root_cluster)
		parentCl = 0;
	put16 (&body[32 + 26], (uint16_t) parentCl);
	put16 (&body[32 + 20], (uint16_t) (parentCl >> 16));
	uint64_t pos = geom.data_offset + (uint64_t) (neu - 2) * geom.cluster_size;
	if (vc_write (volume, pos, body.data (), body.size ()) != VC_OK)
		return VC_ERR_IO; /* nothing allocated yet */
	std::vector<uint32_t> mine (1, neu);
	if (fat_poke (volume, &geom, neu, fat_eof_mark (&geom)) != VC_OK || fat_flush (volume) != VC_OK)
	{
		fat_release (volume, &geom, mine);
		fat_flush (volume);
		return VC_ERR_IO;
	}
	size_t key = 0;
	rc = fat_place_entry (volume, &geom, d, name, 0x10, neu, 0, nullptr, &key);
	if (rc != VC_OK)
	{
		fat_release (volume, &geom, mine);
		fat_flush (volume);
		return rc;
	}
	int clean = 0;
	rc = fat_dir_commit (volume, d, key, VC_DIR_ADD, &clean);
	if (rc != VC_OK && clean)
	{
		fat_release (volume, &geom, mine);
		fat_flush (volume);
	}
	return rc;
}

static int vc_rmdir_unguarded (VcVolume *volume, const char *path)
{
	VC_ENTER_RC (volume);
	int wr = fat_writable (volume);
	if (wr != VC_OK)
		return wr;
	int ex = vc_exfat_probe (volume);
	if (ex < 0)
		return ex;
	if (ex)
		return vc_exfat_rmdir (volume, path);
	if (!path || fat_is_root_path (path))
		return VC_ERR_ARGUMENT;
	VcDirEntry entry;
	int rc = fat_find_path (volume, path, &entry);
	if (rc != VC_OK)
		return rc;
	if (!entry.is_dir)
		return VC_ERR_UNSUPPORTED;
	if (entry.first_cluster < 2)
		return VC_ERR_DAMAGED; /* would read as the root */
	FatGeom geom;
	rc = fat_load_geom (volume, &geom);
	if (rc != VC_OK)
		return rc;
	/* The whole folder must be read to call it empty (#50). */
	vc_bytes child;
	rc = fat_load_dir (volume, &geom, entry.first_cluster, child);
	if (rc != VC_OK)
		return rc;
	int any = 0;
	fat_walk_dir (child.data (), child.size (), [&] (const VcDirEntry &, size_t, size_t) {
		any = 1;
		return false;
	});
	if (any)
		return VC_ERR_FORMAT;
	char parent[512];
	char leaf[256];
	rc = fat_split_parent (path, parent, sizeof (parent), leaf, sizeof (leaf));
	if (rc != VC_OK)
		return rc;
	uint32_t dirCluster = 0;
	rc = fat_parent_cluster (volume, parent, &dirCluster);
	if (rc != VC_OK)
		return rc;
	FatDir d;
	rc = fat_open_dir (volume, &geom, dirCluster, d);
	if (rc != VC_OK)
		return rc;
	return fat_remove_named (volume, &geom, d, leaf);
}

/* A rename never removes the only name before the new one is on disk (#22).
 * When the new name fits in the directory unit that holds the old one, both
 * changes are one write. Otherwise the new name is written and flushed
 * first, then the old one is dropped. The short entry keeps its attributes,
 * times, cluster and size. */
static int vc_rename_unguarded (VcVolume *volume, const char *path, const char *new_name)
{
	VC_ENTER_RC (volume);
	int wr = fat_writable (volume);
	if (wr != VC_OK)
		return wr;
	int ex = vc_exfat_probe (volume);
	if (ex < 0)
		return ex;
	if (ex)
		return vc_exfat_rename (volume, path, new_name);
	new_name = fat_basename (new_name);
	if (!path || fat_name_bad (new_name))
		return VC_ERR_ARGUMENT;
	VcDirEntry entry;
	int rc = fat_find_path (volume, path, &entry);
	if (rc != VC_OK)
		return rc;
	char parent[512];
	char leaf[256];
	rc = fat_split_parent (path, parent, sizeof (parent), leaf, sizeof (leaf));
	if (rc != VC_OK)
		return rc;
	if (strcasecmp (leaf, new_name) == 0)
		return VC_OK;
	FatGeom geom;
	rc = fat_load_geom (volume, &geom);
	if (rc != VC_OK)
		return rc;
	uint32_t dirCluster = 0;
	rc = fat_parent_cluster (volume, parent, &dirCluster);
	if (rc != VC_OK)
		return rc;
	FatDir d;
	rc = fat_open_dir (volume, &geom, dirCluster, d);
	if (rc != VC_OK)
		return rc;
	if (fat_name_exists (d.bytes, new_name))
		return VC_ERR_FORMAT;
	VcDirEntry old;
	size_t from = 0, at = 0;
	rc = fat_locate (d, leaf, &old, &from, &at);
	vc_secure_wipe (&old, sizeof (old));
	if (rc != VC_OK)
		return rc;
	uint8_t like[32];
	memcpy (like, &d.bytes[at], 32);

	/* One unit: drop the old slots and place the new name in the same unit. */
	const size_t lo = (from / d.unit) * d.unit;
	const size_t hi = lo + d.unit;
	if (at < hi)
	{
		vc_bytes one = d.bytes;
		fat_mark_deleted (one, from, at);
		uint16_t utf16[260];
		int utf16n = 0;
		int needed = fat_entry_slots (new_name, utf16, &utf16n);
		vc_secure_wipe (utf16, sizeof (utf16));
		int slot = fat_find_slots_in (one, needed, lo, hi);
		if (slot >= 0)
		{
			uint8_t short11[11];
			fat_make_short11 (new_name, short11);
			if (fat_unique_short11 (one.data (), one.size (), short11) == VC_OK)
			{
				size_t key = fat_write_entry (one, slot, new_name, short11, 0, 0, 0, like);
				d.bytes = one;
				int clean = 0;
				return fat_dir_commit (volume, d, key, VC_DIR_ADD, &clean);
			}
		}
	}

	/* Two steps: new name first, then the old one goes. */
	size_t key = 0;
	rc = fat_place_entry (volume, &geom, d, new_name, 0, 0, 0, like, &key);
	if (rc != VC_OK)
		return rc;
	int clean = 0;
	rc = fat_dir_commit (volume, d, key, VC_DIR_ADD, &clean);
	if (rc != VC_OK)
		return rc;
	fat_mark_deleted (d.bytes, from, at);
	rc = fat_dir_commit (volume, d, at, VC_DIR_REMOVE, &clean);
	if (rc != VC_OK)
	{
		/* Both names are on disk and share one chain. Take the new one back
		 * so the volume is as before. */
		size_t nfrom = key, nat = key;
		VcDirEntry tmp;
		if (fat_find_in (d.bytes.data (), d.bytes.size (), new_name, &tmp, &nfrom, &nat) == 1)
		{
			fat_mark_deleted (d.bytes, nfrom, nat);
			int c2 = 0;
			fat_dir_commit (volume, d, nat, VC_DIR_REMOVE, &c2);
		}
		vc_secure_wipe (&tmp, sizeof (tmp));
	}
	return rc;
}

/* Free clusters, read from the FAT itself. The FAT32 FSInfo count is only a
 * hint and can be stale, so it is not used. */
static int fat_count_free (VcVolume *volume, const FatGeom *g, uint64_t *total, uint64_t *free_bytes)
{
	const uint32_t maxc = fat_max_cluster (volume, g);
	const uint64_t fatBytes = (uint64_t) g->fat_size_sectors * g->bytes_per_sector;
	uint64_t free_n = 0;
	if (g->fat12)
	{
		for (uint32_t c = 2; c <= maxc; ++c)
		{
			uint32_t v = fat12_get (volume, g, c);
			if (v == VC_FAT_READ_FAILED)
				return VC_ERR_IO;
			if (v == 0)
				++free_n;
		}
	}
	else
	{
		const uint32_t width = g->fat32 ? 4 : 2;
		const uint64_t end = ((uint64_t) maxc + 1) * width;
		if (end > fatBytes)
			return VC_ERR_FORMAT;
		vc_bytes buf (64 * 1024);
		for (uint64_t at = 0; at < end; at += buf.size ())
		{
			if (vc_cancel_requested (volume))
				return VC_ERR_CANCELLED;
			const size_t n = (size_t) std::min <uint64_t> (buf.size (), end - at);
			if (vc_read (volume, g->fat_offset + at, &buf[0], n) != VC_OK)
				return VC_ERR_IO;
			for (size_t i = at == 0 ? 2 * width : 0; i < n; i += width)
			{
				if ((g->fat32 ? (u32le (&buf[i]) & 0x0FFFFFFFu) : u16le (&buf[i])) == 0)
					++free_n;
			}
		}
	}
	*total = (uint64_t) (maxc - 1) * g->cluster_size;
	*free_bytes = free_n * g->cluster_size;
	return VC_OK;
}

static int vc_space_unguarded (VcVolume *volume, uint64_t *total_bytes, uint64_t *free_bytes)
{
	VC_ENTER_RC (volume);
	if (!total_bytes || !free_bytes)
		return VC_ERR_ARGUMENT;
	if (!volume->space_known)
	{
		uint64_t total = 0, avail = 0;
		int rc = vc_exfat_probe (volume);
		if (rc < 0)
			return rc;
		if (rc)
			rc = vc_exfat_space (volume, &total, &avail);
		else
		{
			FatGeom geom;
			rc = fat_load_geom (volume, &geom);
			if (rc == VC_OK)
				rc = fat_count_free (volume, &geom, &total, &avail);
		}
		if (rc != VC_OK)
			return rc;
		volume->space_total = total;
		volume->space_free = avail;
		volume->space_known = true;
	}
	*total_bytes = volume->space_total;
	*free_bytes = volume->space_free;
	return VC_OK;
}

static int vc_wipe_free_space_unguarded (VcVolume *volume)
{
	VC_ENTER_RC (volume);
	int wr = fat_writable (volume);
	if (wr != VC_OK)
		return wr;
	int ex = vc_exfat_probe (volume);
	if (ex < 0)
		return ex;
	if (ex)
		return vc_exfat_wipe_free (volume);
	FatGeom geom;
	int rc = fat_load_geom (volume, &geom);
	if (rc != VC_OK)
		return rc;
	vc_bytes z (geom.cluster_size, 0);
	uint32_t maxc = fat_max_cluster (volume, &geom);
	vc_progress_set (0, "Wiping free space");
	uint32_t free_n = 0;
	for (uint32_t c = 2; c <= maxc; ++c)
	{
		if ((c & 1023) == 0 && vc_cancel_requested (volume))
			return VC_ERR_CANCELLED;
		if (fat_next (volume, &geom, c) == 0)
			++free_n;
	}
	if (free_n == 0)
	{
		vc_progress_set (100, "Wiping free space");
		return fat_flush (volume);
	}
	uint32_t done = 0;
	for (uint32_t c = 2; c <= maxc; ++c)
	{
		if (vc_cancel_requested (volume))
		{
			/* Free clusters only. Stopping early leaves nothing to undo. */
			fat_flush (volume);
			return VC_ERR_CANCELLED;
		}
		if (fat_next (volume, &geom, c) != 0)
			continue;
		uint64_t pos = geom.data_offset + (uint64_t) (c - 2) * geom.cluster_size;
		if (vc_write (volume, pos, z.data (), z.size ()) != VC_OK)
			return VC_ERR_IO;
		++done;
		vc_progress_tick ((int) ((done * 100ull) / free_n), "Wiping free space");
	}
	vc_progress_set (100, "Wiping free space");
	return fat_flush (volume);
}

static Mutex gEntropyMutex;
enum { VC_ENTROPY_POOL = 320, VC_ENTROPY_NEED = 8192 };
static uint8_t gPool[VC_ENTROPY_POOL];
static size_t gPoolWrite = 0;
static size_t gPoolSinceMix = 0;
static size_t gEntropyCollected = 0;
static int gPoolReady = 0;

static int fill_os_rand (void *buf, size_t n)
{
	if (!buf || n == 0)
		return -1;
#ifdef __APPLE__
	arc4random_buf (buf, n);
	return 0;
#else
	uint8_t *p = (uint8_t *) buf;
	size_t got = 0;
	int fd = open ("/dev/urandom", O_RDONLY);
	if (fd < 0)
		return -1;
	while (got < n)
	{
		ssize_t r = read (fd, p + got, n - got);
		if (r <= 0)
		{
			close (fd);
			return -1;
		}
		got += (size_t) r;
	}
	close (fd);
	return 0;
#endif
}

static void entropy_mix_unlocked (void)
{
	uint8_t digest[SHA512_DIGEST_SIZE];
	sha512 (digest, gPool, VC_ENTROPY_POOL);
	for (size_t i = 0; i < VC_ENTROPY_POOL; ++i)
		gPool[i] ^= digest[i % SHA512_DIGEST_SIZE];
	vc_secure_wipe (digest, sizeof (digest));
}

static void entropy_ensure_unlocked (void)
{
	if (gPoolReady)
		return;
	fill_os_rand (gPool, sizeof (gPool));
	gPoolWrite = 0;
	gPoolSinceMix = 0;
	gEntropyCollected = 0;
	gPoolReady = 1;
}

void vc_entropy_reset (void)
{
	ScopeLock lock (gEntropyMutex);
	gPoolReady = 0;
	entropy_ensure_unlocked ();
	gEntropyCollected = 0;
}

void vc_entropy_add (const void *data, size_t size)
{
	if (!data || size == 0)
		return;
	ScopeLock lock (gEntropyMutex);
	entropy_ensure_unlocked ();
	const uint8_t *p = (const uint8_t *) data;
	for (size_t i = 0; i < size; ++i)
	{
		gPool[gPoolWrite] = (uint8_t) (gPool[gPoolWrite] + p[i]);
		gPoolWrite = (gPoolWrite + 1) % VC_ENTROPY_POOL;
		if (++gPoolSinceMix >= 16)
		{
			entropy_mix_unlocked ();
			gPoolSinceMix = 0;
		}
	}
	gEntropyCollected += size;
}

int vc_entropy_percent (void)
{
	ScopeLock lock (gEntropyMutex);
	if (gEntropyCollected >= VC_ENTROPY_NEED)
		return 100;
	return (int) (gEntropyCollected * 100 / VC_ENTROPY_NEED);
}

static int fill_rand (void *buf, size_t n)
{
	if (!buf || n == 0)
		return -1;
	if (fill_os_rand (buf, n) != 0)
		return -1;
	ScopeLock lock (gEntropyMutex);
	entropy_ensure_unlocked ();
	entropy_mix_unlocked ();
	uint8_t *out = (uint8_t *) buf;
	for (size_t i = 0; i < n; ++i)
		out[i] ^= gPool[i % VC_ENTROPY_POOL];
	entropy_mix_unlocked ();
	return 0;
}

static void put16_le (uint8_t *b, size_t off, uint16_t v)
{
	b[off] = (uint8_t) v;
	b[off + 1] = (uint8_t) (v >> 8);
}

static int format_empty_fat16 (VcVolume *volume, uint64_t dataBytes)
{
	const uint32_t bps = 512;
	if (!volume || dataBytes < 2048ull * bps)
		return VC_ERR_ARGUMENT;
	uint32_t totalSecs = (uint32_t) (dataBytes / bps);
	uint32_t spc = 1;
	while (spc < 128 && (totalSecs / spc) > 65524u)
		spc *= 2;
	if ((totalSecs / spc) < 16)
		return VC_ERR_ARGUMENT;
	uint32_t reserved = 1;
	uint32_t fats = 2;
	uint32_t rootEnt = 512;
	uint32_t rootSecs = (rootEnt * 32 + bps - 1) / bps;
	uint32_t fatSecs = 1;
	uint32_t clusters = 0;
	int useFat12 = 0;
	for (int iter = 0; iter < 64; ++iter)
	{
		if (reserved + fats * fatSecs + rootSecs >= totalSecs)
			return VC_ERR_ARGUMENT;
		uint32_t dataSecs = totalSecs - reserved - fats * fatSecs - rootSecs;
		clusters = dataSecs / spc;
		if (clusters < 16)
			return VC_ERR_ARGUMENT;
		useFat12 = clusters < 4085u;
		uint32_t bytes = useFat12 ? ((clusters + 2) * 3 + 1) / 2 : (clusters + 2) * 2;
		uint32_t need = (bytes + bps - 1) / bps;
		if (need <= fatSecs)
			break;
		fatSecs = need;
		if (iter == 63)
			return VC_ERR_ARGUMENT;
	}
	(void) clusters;

	vc_bytes boot (bps, 0);
	boot[0] = 0xEB;
	boot[1] = 0x3C;
	boot[2] = 0x90;
	memcpy (&boot[3], "MSDOS5.0", 8);
	put16_le (boot.data (), 11, (uint16_t) bps);
	boot[13] = (uint8_t) spc;
	put16_le (boot.data (), 14, (uint16_t) reserved);
	boot[16] = (uint8_t) fats;
	put16_le (boot.data (), 17, (uint16_t) rootEnt);
	if (totalSecs < 65536)
		put16_le (boot.data (), 19, (uint16_t) totalSecs);
	else
	{
		put16_le (boot.data (), 19, 0);
		boot[32] = (uint8_t) totalSecs;
		boot[33] = (uint8_t) (totalSecs >> 8);
		boot[34] = (uint8_t) (totalSecs >> 16);
		boot[35] = (uint8_t) (totalSecs >> 24);
	}
	boot[21] = 0xF8;
	put16_le (boot.data (), 22, (uint16_t) fatSecs);
	put16_le (boot.data (), 24, 1);
	put16_le (boot.data (), 26, 1);
	boot[38] = 0x29;
	memcpy (&boot[43], "NO NAME    ", 11);
	memcpy (&boot[54], useFat12 ? "FAT12   " : "FAT16   ", 8);
	boot[510] = 0x55;
	boot[511] = 0xAA;
	if (vc_write (volume, 0, boot.data (), boot.size ()) != VC_OK)
		return VC_ERR_IO;

	vc_bytes fat (fatSecs * bps, 0);
	fat[0] = 0xF8;
	fat[1] = 0xFF;
	fat[2] = 0xFF;
	if (!useFat12)
		fat[3] = 0xFF;
	for (uint32_t f = 0; f < fats; ++f)
	{
		uint64_t off = (uint64_t) (reserved + f * fatSecs) * bps;
		if (vc_write (volume, off, fat.data (), fat.size ()) != VC_OK)
			return VC_ERR_IO;
	}
	vc_bytes root (rootSecs * bps, 0);
	uint64_t rootOff = (uint64_t) (reserved + fats * fatSecs) * bps;
	if (vc_write (volume, rootOff, root.data (), root.size ()) != VC_OK)
		return VC_ERR_IO;
	return VC_OK;
}

static shared_ptr <VeraCrypt::EncryptionAlgorithm> FindCipher (const char *name)
{
	if (!name || !name[0])
		return shared_ptr <VeraCrypt::EncryptionAlgorithm> ();
	wstring want = StringConverter::ToWide (string (name));
	for (shared_ptr <VeraCrypt::EncryptionAlgorithm> ea : VeraCrypt::EncryptionAlgorithm::GetAvailableAlgorithms ())
	{
		if (ea->GetName (true) == want || ea->GetName (false) == want)
			return ea->GetNew ();
	}
	return shared_ptr <VeraCrypt::EncryptionAlgorithm> ();
}

static shared_ptr <Pkcs5Kdf> FindKdf (const char *name)
{
	if (!name || !name[0])
		return shared_ptr <Pkcs5Kdf> ();
	wstring want = StringConverter::ToWide (string (name));
	for (shared_ptr <Pkcs5Kdf> kdf : Pkcs5Kdf::GetAvailableAlgorithms ())
	{
		if (kdf->GetName () == want)
			return shared_ptr <Pkcs5Kdf> (kdf->Clone ());
	}
	return shared_ptr <Pkcs5Kdf> ();
}

static int BuildHeader (
	shared_ptr <VeraCrypt::EncryptionAlgorithm> ea,
	shared_ptr <Pkcs5Kdf> kdf,
	VolumeType::Enum type,
	uint64 dataStart,
	uint64 dataSize,
	const VolumePassword &password,
	int pim,
	SecureBuffer &headerBuffer,
	SecureBuffer &master,
	bool reuseMaster = false)
{
	if (!ea || !kdf || dataSize < 1024ull * 1024ull)
		return VC_ERR_ARGUMENT;
	VolumeHeader header ((uint32) headerBuffer.Size ());
	VolumeHeaderCreationOptions opt;
	opt.EA = ea;
	opt.Kdf = kdf;
	opt.Type = type;
	opt.SectorSize = TC_SECTOR_SIZE_FILE_HOSTED_VOLUME;
	opt.VolumeDataStart = dataStart;
	opt.VolumeDataSize = dataSize;

	/* reuseMaster: same volume, second copy of its header (the backup). The
	 * salt below is always fresh, so the two copies share no bytes, as on
	 * desktop VeraCrypt. */
	if (!reuseMaster)
	{
		master.Allocate (ea->GetKeySize () * 2);
		do
		{
			if (fill_rand (master.Ptr (), master.Size ()) != 0)
				return VC_ERR_IO;
		} while (memcmp (master.Ptr (), master.Ptr () + master.Size () / 2, master.Size () / 2) == 0);
	}
	else if (master.Size () != ea->GetKeySize () * 2)
		return VC_ERR_ARGUMENT;
	opt.DataKey = master;

	SecureBuffer salt (VolumeHeader::GetSaltSize ());
	if (fill_rand (salt.Ptr (), salt.Size ()) != 0)
		return VC_ERR_IO;
	opt.Salt = salt;

	SecureBuffer headerKey (VolumeHeader::GetHeaderKeyDerivationSize (kdf));
	if (kdf->DeriveKey (headerKey, password, pim, salt) != 0)
		return VC_ERR_PASSWORD;
	opt.HeaderKey = headerKey;
	header.Create (headerBuffer, opt);
	return VC_OK;
}

/* Full format, the way desktop VeraCrypt does it (Core/VolumeCreator.cpp):
 * XTS-encrypt zeros under a throwaway random key of the volume's own cipher
 * and write the result straight to the data area. Under the real key that
 * area then decrypts to noise, so free space and a nested volume look the
 * same. One cipher pass per byte, no OS RNG read per chunk, and the next
 * chunk is encrypted while the previous one is written. The throwaway key
 * lives only in this call and is wiped with the cipher objects. */
static const size_t kFillChunk = 4u * 1024u * 1024u;

/* Experimental: during the full-format fill only, encrypt each chunk on
 * every online core (up to kFillMaxThreads) instead of the pool's two phone
 * workers. Serpent, Twofish and cascades are CPU-bound there; AES is already
 * limited by storage. The pool keeps its two workers for normal use, so this
 * costs battery and heat only while a full format runs. */
static const size_t kFillMaxThreads = 8;

/* AES on its own, with AES instructions: one core already encrypts faster
 * than phone storage writes, and more threads only slow the writer down
 * (Pixel 10a, 256 MiB: 1 thread 250 MiB/s, 2 235, 8 200). */
static bool storage_limited_cipher (const VeraCrypt::EncryptionAlgorithm &ea)
{
	const CipherList &ciphers = ea.GetCiphers ();
	return ciphers.size () == 1 && typeid (*ciphers.front ()) == typeid (CipherAES)
		&& ciphers.front ()->IsHwSupportAvailable ();
}

static size_t format_fill_threads (const VeraCrypt::EncryptionAlgorithm &ea)
{
	const char *env = getenv ("VC_FORMAT_FILL_THREADS"); /* bench/test override */
	if (!(env && env[0]) && storage_limited_cipher (ea))
		return 1;
	long n = env && env[0] ? strtol (env, nullptr, 10) : sysconf (_SC_NPROCESSORS_ONLN);
	if (n < 1)
		n = 1;
	if ((size_t) n > kFillMaxThreads)
		n = (long) kFillMaxThreads;
	return (size_t) n;
}

/* Same bytes as ea->EncryptSectors: XTS data units are independent, so a
 * chunk split at unit boundaries encrypts identically. */
static bool encrypt_units_parallel (const EncryptionMode &mode, uint8 *buf, uint64 firstUnit,
	uint64 units, size_t unitSize, size_t threads)
{
	if (threads <= 1 || units < threads * 64)
	{
		mode.EncryptSectorsCurrentThread (buf, firstUnit, units, unitSize);
		return true;
	}
	std::atomic <bool> failed {false};
	auto work = [&mode, &failed, buf, firstUnit, unitSize] (uint64 from, uint64 count)
	{
		try
		{
			mode.EncryptSectorsCurrentThread (buf + from * unitSize, firstUnit + from, count, unitSize);
		}
		catch (...)
		{
			failed.store (true);
		}
	};
	std::vector <std::thread> pool;
	const uint64 per = units / threads, extra = units % threads;
	uint64 at = 0;
	for (size_t t = 0; t < threads; ++t)
	{
		const uint64 count = per + (t < extra ? 1 : 0);
		if (t + 1 == threads)
			work (at, count);
		else
		{
			try
			{
				pool.emplace_back (work, at, count);
			}
			catch (...)
			{
				work (at, count); /* no thread: do it here */
			}
		}
		at += count;
	}
	for (std::thread &th : pool)
		th.join ();
	return !failed.load ();
}

static int format_fill_data_area (VcVolume *volume, uint64_t dataBytes, uint64_t skipStart, uint64_t skipEnd)
{
	if (!volume || !volume->volume || dataBytes == 0)
		return VC_ERR_ARGUMENT;
	shared_ptr <Volume> vol = volume->volume;
	const uint64_t unit = ENCRYPTION_DATA_UNIT_SIZE;
	if (vol->GetSectorSize () != unit || dataBytes > vol->GetSize () || dataBytes % unit != 0)
		return VC_ERR_ARGUMENT;
	shared_ptr <File> file = vol->GetFile ();
	shared_ptr <VeraCrypt::EncryptionAlgorithm> volumeEa = vol->GetEncryptionAlgorithm ();
	if (!file || !volumeEa)
		return VC_ERR_FORMAT;
	const uint64_t dataOffset = vol->GetLayout ()->GetDataOffset (vol->GetHostSize ());
	if (dataOffset == 0 || dataOffset % unit != 0)
		return VC_ERR_FORMAT;

	shared_ptr <VeraCrypt::EncryptionAlgorithm> ea = volumeEa->GetNew ();
	{
		const size_t keySize = ea->GetKeySize ();
		SecureBuffer key (keySize * 2);
		do
		{
			if (fill_rand (key.Ptr (), key.Size ()) != 0)
				return VC_ERR_IO;
		} while (memcmp (key.Ptr (), key.Ptr () + keySize, keySize) == 0);
		ea->SetKey (ConstBufferPtr (key.Ptr (), keySize));
		shared_ptr <EncryptionMode> mode (new EncryptionModeXTS ());
		mode->SetKey (ConstBufferPtr (key.Ptr () + keySize, keySize));
		ea->SetMode (mode);
	}

	/* bufs outlive pending, so an early return still joins the write
	 * before its buffer is freed. */
	const size_t fillThreads = format_fill_threads (*ea);
	SecureBuffer buf0 (kFillChunk), buf1 (kFillChunk);
	SecureBuffer *bufs[2] = { &buf0, &buf1 };
	std::future <void> pending;
	int which = 0;
	uint64_t pos = 0;
	try
	{
		while (pos < dataBytes)
		{
			if (vc_cancel_requested (volume))
				return VC_ERR_IO;
			uint64_t end = pos + std::min<uint64_t> (kFillChunk, dataBytes - pos);
			if (skipEnd > skipStart && pos >= skipStart && end <= skipEnd)
			{
				pos = end;
				continue;
			}
			if (skipEnd > skipStart && pos < skipEnd && end > skipStart)
			{
				if (pos < skipStart)
					end = skipStart;
				else
				{
					pos = skipEnd;
					continue;
				}
			}
			const size_t len = (size_t) (end - pos);
			if (len % unit != 0)
				return VC_ERR_ARGUMENT;
			const uint64_t hostOffset = dataOffset + pos;
			uint8 *buf = bufs[which]->Ptr ();
			memset (buf, 0, len);
			if (!encrypt_units_parallel (*ea->GetMode (), buf, hostOffset / unit, len / unit, unit, fillThreads))
				return VC_ERR_IO;
			if (pending.valid ())
				pending.get ();
			pending = std::async (std::launch::async, [file, buf, len, hostOffset] ()
			{
				file->WriteAt (ConstBufferPtr (buf, len), hostOffset);
			});
			which ^= 1;
			pos = end;
			vc_progress_tick ((int) ((pos * 100ull) / dataBytes), "Full format");
		}
		if (pending.valid ())
			pending.get ();
	}
	catch (...)
	{
		return VC_ERR_IO;
	}
	return VC_OK;
}

static int FormatOpened (const char *path, const char *password, size_t passwordLen, int pim,
	const char *const *keyfiles, size_t keyfileCount, uint64 dataBytes, int exfat,
	int fullFormat, uint64_t skipVolStart, uint64_t skipVolEnd)
{
	VcOpenOptions openOpt = {};
	openOpt.path = path;
	openOpt.password = password;
	openOpt.password_len = passwordLen;
	openOpt.pim = pim;
	openOpt.keyfiles = keyfiles;
	openOpt.keyfile_count = keyfileCount;
	int err = 0;
	VcVolume *vol = vc_open (&openOpt, &err);
	if (!vol)
		return err != 0 ? err : VC_ERR_FORMAT;
	int rc = VC_OK;
	{
		/* The helpers below work on the real volume; hold a lease for them. */
		VolumeUse use (vol);
		if (!use.ok ())
			rc = use.rc ();
		else
		{
			VcVolume *real = use.real ();
			if (fullFormat)
			{
				vc_progress_set (0, "Full format");
				rc = format_fill_data_area (real, dataBytes, skipVolStart, skipVolEnd);
			}
			if (rc == VC_OK)
				rc = exfat ? vc_exfat_format (real, dataBytes) : format_empty_fat16 (real, dataBytes);
		}
	}
	vc_close (vol);
	return rc;
}

/* New VeraCrypt file. Empty filesystem means FAT under 4 GiB and exFAT at
 * 4 GiB and above. hidden_size_bytes 0 means no nested volume. */
int vc_create_volume (const VcCreateOptions *options)
{
	if (!options || !options->path || options->size_bytes < 2ull * 1024ull * 1024ull)
		return VC_ERR_ARGUMENT;
	if (!pim_ok (options->pim) || (options->hidden_size_bytes > 0 && !pim_ok (options->hidden_pim)))
		return VC_ERR_ARGUMENT;
	const char *pw = options->password ? options->password : "";
	size_t pwLen = options->password_len;
	if (!pwLen && options->password)
		pwLen = strlen (options->password);
	if (pwLen == 0 && options->keyfile_count == 0)
		return VC_ERR_ARGUMENT;
	/* Desktop VeraCrypt caps passwords at 128 UTF-8 bytes. Say so as a bad
	 * argument, not as a wrong password. */
	if (pwLen > VolumePassword::MaxSize)
		return VC_ERR_ARGUMENT;

	const uint64 hiddenSize = options->hidden_size_bytes;
	const char *hiddenPw = options->hidden_password ? options->hidden_password : "";
	size_t hiddenPwLen = options->hidden_password_len;
	if (!hiddenPwLen && options->hidden_password)
		hiddenPwLen = strlen (options->hidden_password);
	if (hiddenSize > 0)
	{
		if (hiddenSize < 2ull * 1024ull * 1024ull)
			return VC_ERR_ARGUMENT;
		/* Written so a huge hiddenSize cannot wrap around and pass. */
		const uint64 reserve = TC_TOTAL_VOLUME_HEADERS_SIZE + 2ull * 1024ull * 1024ull;
		if (options->size_bytes < reserve || hiddenSize > options->size_bytes - reserve)
			return VC_ERR_ARGUMENT;
		if (hiddenPwLen == 0 && options->hidden_keyfile_count == 0)
			return VC_ERR_ARGUMENT;
		if (hiddenPwLen > VolumePassword::MaxSize)
			return VC_ERR_ARGUMENT;
	}

	try
	{
		if (ensure_official_self_test () != VC_OK)
			return VC_ERR_SELFTEST;
		WorkerUse workers;
		vc_progress_set (-1, "Deriving keys");
		shared_ptr <VeraCrypt::EncryptionAlgorithm> ea = FindCipher (
			options->cipher && options->cipher[0] ? options->cipher : "AES(Twofish(Serpent))");
		shared_ptr <Pkcs5Kdf> kdf = FindKdf (
			options->kdf && options->kdf[0] ? options->kdf : "HMAC-SHA-512");
		if (!ea || !kdf)
			return VC_ERR_UNSUPPORTED;

		VolumeLayoutV2Normal outerLayout;
		SecureBuffer outerHeader (outerLayout.GetHeaderSize ());
		shared_ptr <VolumePassword> password (new VolumePassword (
			reinterpret_cast <const uint8 *> (pw), pwLen));
		shared_ptr <KeyfileList> keyfiles = MakeKeyfilesFrom (options->keyfiles, options->keyfile_count);
		if (keyfiles)
			password = Keyfile::ApplyListToPassword (keyfiles, password);

		uint64 outerDataStart = (uint64) outerLayout.GetHeaderSize () * 2;
		uint64 outerDataSize = outerLayout.GetMaxDataSize (options->size_bytes);
		SecureBuffer outerMaster;
		int rc = BuildHeader (ea->GetNew (), kdf, VolumeType::Normal, outerDataStart, outerDataSize,
			*password, options->pim, outerHeader, outerMaster);
		if (rc != VC_OK)
			return rc;
		/* Backup header: same master key, its own salt and header key. A
		 * byte-identical copy at the end would mark the file as made here. */
		SecureBuffer outerBackup (outerLayout.GetHeaderSize ());
		rc = BuildHeader (ea->GetNew (), kdf, VolumeType::Normal, outerDataStart, outerDataSize,
			*password, options->pim, outerBackup, outerMaster, true);
		if (rc != VC_OK)
			return rc;

		SecureBuffer innerHeader (outerLayout.GetHeaderSize ());
		SecureBuffer innerBackup (outerLayout.GetHeaderSize ());
		uint64 hiddenDataSize = 0;
		if (hiddenSize > 0)
		{
			VolumeLayoutV2Hidden hiddenLayout;
			hiddenDataSize = hiddenLayout.GetMaxDataSize (hiddenSize);
			uint64 hiddenDataStart = options->size_bytes - (uint64) hiddenLayout.GetHeaderSize () * 2 - hiddenSize;
			shared_ptr <VolumePassword> hiddenPassword (new VolumePassword (
				reinterpret_cast <const uint8 *> (hiddenPw), hiddenPwLen));
			shared_ptr <KeyfileList> hiddenKeys = MakeKeyfilesFrom (options->hidden_keyfiles, options->hidden_keyfile_count);
			if (hiddenKeys)
				hiddenPassword = Keyfile::ApplyListToPassword (hiddenKeys, hiddenPassword);
			/* #38: the same secret would always open the outer volume and
			 * still decrypt the nested header. Refuse before any header is
			 * written (the file is created only below). */
			if (same_secret (*password, *hiddenPassword))
				return VC_ERR_NESTED_SAME;
			shared_ptr <Pkcs5Kdf> hiddenKdf = FindKdf (
				options->kdf && options->kdf[0] ? options->kdf : "HMAC-SHA-512");
			const char *hiddenCipher = options->cipher && options->cipher[0] ? options->cipher : "AES(Twofish(Serpent))";
			SecureBuffer hiddenMaster;
			rc = BuildHeader (FindCipher (hiddenCipher),
				hiddenKdf, VolumeType::Hidden, hiddenDataStart, hiddenDataSize,
				*hiddenPassword, options->hidden_pim, innerHeader, hiddenMaster);
			if (rc != VC_OK)
				return rc;
			rc = BuildHeader (FindCipher (hiddenCipher),
				hiddenKdf, VolumeType::Hidden, hiddenDataStart, hiddenDataSize,
				*hiddenPassword, options->hidden_pim, innerBackup, hiddenMaster, true);
			if (rc != VC_OK)
				return rc;
		}
		else if (fill_rand (innerHeader.Ptr (), innerHeader.Size ()) != 0
			|| fill_rand (innerBackup.Ptr (), innerBackup.Size ()) != 0)
			return VC_ERR_IO;

		vc_progress_set (40, "Writing headers");
		File file;
		file.Open (options->path, File::CreateReadWrite, File::ShareNone);
		file.Write (outerHeader);
		file.Write (innerHeader);
		file.SetLength (options->size_bytes);
		file.SeekEnd (outerLayout.GetBackupHeaderOffset ());
		file.Write (outerBackup);
		file.SeekEnd (-TC_HIDDEN_VOLUME_HEADER_OFFSET);
		file.Write (innerBackup);
		file.Close ();

		vc_progress_set (70, "Formatting");
		int useExfat = 0;
		if (options->filesystem && options->filesystem[0])
		{
			if (strcasecmp (options->filesystem, "exfat") == 0)
				useExfat = 1;
			else
				useExfat = 0;
		}
		else
			useExfat = options->size_bytes >= 4ull * 1024ull * 1024ull * 1024ull;
		if (options->size_bytes >= 4ull * 1024ull * 1024ull * 1024ull)
			useExfat = 1;
		/* Full format covers the whole outer data area, including the nested
		 * volume. The nested call only writes its filesystem on top. Skipping
		 * that region leaves a zero hole where the nested volume sits. */
		/* #43: with a nested volume, quick format is not an option. A quick
		 * outer format left the space around the nested volume as zeros, so
		 * the nested ciphertext stood out by offset and size without any
		 * password. The outer data area is always filled with random
		 * ciphertext first. */
		const int outerFull = (options->full_format != 0 || hiddenSize > 0) ? 1 : 0;
		rc = FormatOpened (options->path, pw, pwLen, options->pim,
			options->keyfiles, options->keyfile_count, outerDataSize, useExfat,
			outerFull, 0, 0);
		if (rc != VC_OK)
			return rc;
		if (hiddenSize > 0)
		{
			vc_progress_set (85, "Formatting nested volume");
			rc = FormatOpened (options->path, hiddenPw, hiddenPwLen, options->hidden_pim,
				options->hidden_keyfiles, options->hidden_keyfile_count, hiddenDataSize, useExfat,
				0, 0, 0);
		}
		if (rc == VC_OK)
			vc_progress_set (100, "Done");
		return rc;
	}
	catch (PasswordException &)
	{
		return VC_ERR_PASSWORD;
	}
	catch (SystemException &)
	{
		return VC_ERR_IO;
	}
	catch (...)
	{
		return VC_ERR_FORMAT;
	}
}

static shared_ptr <Volume> OpenWritableVolume (const char *path, const char *password, size_t passwordLen,
	int pim, const char *const *keyfiles, size_t keyfileCount, int useBackup)
{
	shared_ptr <VolumePassword> pw (new VolumePassword (
		reinterpret_cast <const uint8 *> (password ? password : ""), passwordLen));
	shared_ptr <Volume> volume (new Volume);
	vc_runtime_start ();
	volume->Open (
		VolumePath (wstring (path, path + strlen (path))),
		true,
		pw,
		pim,
		shared_ptr <Pkcs5Kdf> (),
		MakeKeyfilesFrom (keyfiles, keyfileCount),
		false,
		VolumeProtection::None,
		shared_ptr <VolumePassword> (),
		0,
		shared_ptr <Pkcs5Kdf> (),
		shared_ptr <KeyfileList> (),
		false,
		VolumeType::Unknown,
		useBackup != 0,
		false);
	if (!volume_geometry_ok (volume))
	{
		volume->Close ();
		throw ParameterIncorrect (SRC_POS);
	}
	return volume;
}

#ifdef VC_TEST_FAULTS
static std::atomic <int> g_headerFault (VC_FAULT_NONE);
extern "C" void vc_testing_set_header_fault (int fault)
{
	g_headerFault.store (fault);
}
static std::atomic <int> g_headerDie (-1);
static std::atomic <int> g_headerDieStep (0);
extern "C" void vc_testing_die_in_header_write (int point)
{
	g_headerDieStep.store (0);
	g_headerDie.store (point);
}
static void HeaderDieStep (const File *file, const ConstBufferPtr *bytes)
{
	const int at = g_headerDieStep.fetch_add (1);
	if (g_headerDie.load () != at)
		return;
	if (file)
		file->Write (ConstBufferPtr (bytes->Get (), 256));
	raise (SIGKILL);
}
static bool HeaderFault (int which)
{
	int expected = which;
	return g_headerFault.compare_exchange_strong (expected, VC_FAULT_NONE);
}
#else
static inline bool HeaderFault (int) { return false; }
static inline void HeaderDieStep (const File *, const ConstBufferPtr *) {}
#endif

static void SeekHeaderSlot (const File &file, int offset)
{
	if (offset >= 0)
		file.SeekAt ((uint64) offset);
	else
		file.SeekEnd (offset);
}

static bool WriteHeaderSlot (const File &file, int offset, const ConstBufferPtr &bytes)
{
	try
	{
		HeaderDieStep (nullptr, nullptr);
		SeekHeaderSlot (file, offset);
		HeaderDieStep (&file, &bytes);
		file.Write (bytes);
		file.Flush ();
		return true;
	}
	catch (...)
	{
		return false;
	}
}

static bool HeaderSlotMatches (const File &file, int offset, const ConstBufferPtr &bytes)
{
	try
	{
		SecureBuffer check (bytes.Size ());
		SeekHeaderSlot (file, offset);
		if (file.Read (check) != bytes.Size ())
			return false;
		return memcmp (check.Ptr (), bytes.Get (), bytes.Size ()) == 0;
	}
	catch (...)
	{
		return false;
	}
}

/* Issues #41 and #44: a header change must never leave the volume on a
 * new password while the caller is told it failed. Both headers are built
 * in memory first. The backup slot is written before the primary, so the
 * primary write is the commit point: until it lands, the old password
 * still opens the volume normally. Each slot is read back. On any write or
 * read-back failure the original bytes of both slots are put back and the
 * call reports VC_ERR_IO. */
static int CommitHeaders (const File &file, int primaryOffset, const ConstBufferPtr &primary,
	bool hasBackup, int backupOffset, const ConstBufferPtr &backup)
{
	SecureBuffer oldPrimary (primary.Size ());
	SecureBuffer oldBackup (hasBackup ? backup.Size () : 1);
	try
	{
		SeekHeaderSlot (file, primaryOffset);
		if (file.Read (oldPrimary) != oldPrimary.Size ())
			return VC_ERR_IO;
		if (hasBackup)
		{
			SeekHeaderSlot (file, backupOffset);
			if (file.Read (oldBackup) != oldBackup.Size ())
				return VC_ERR_IO;
		}
	}
	catch (...)
	{
		return VC_ERR_IO;
	}

	bool ok = true;
	bool backupTouched = false;
	bool primaryTouched = false;
	if (hasBackup)
	{
		backupTouched = true;
		ok = !HeaderFault (VC_FAULT_WRITE_BACKUP)
			&& WriteHeaderSlot (file, backupOffset, backup)
			&& HeaderSlotMatches (file, backupOffset, backup);
	}
	if (ok)
	{
		primaryTouched = true;
		ok = !HeaderFault (VC_FAULT_WRITE_PRIMARY)
			&& WriteHeaderSlot (file, primaryOffset, primary)
			&& HeaderSlotMatches (file, primaryOffset, primary)
			&& !HeaderFault (VC_FAULT_READBACK);
	}
	if (ok)
	{
		HeaderDieStep (nullptr, nullptr);
		return VC_OK;
	}

	/* Roll back: primary first (it decides which password opens the
	 * volume), then the backup slot. Best effort; the caller still gets an
	 * error either way. */
	if (primaryTouched)
		WriteHeaderSlot (file, primaryOffset, oldPrimary);
	if (backupTouched)
		WriteHeaderSlot (file, backupOffset, oldBackup);
	return VC_ERR_IO;
}

static int EncryptHeaderCopy (shared_ptr <VolumeHeader> header, const VolumePassword &password, int pim,
	shared_ptr <Pkcs5Kdf> kdf, SecureBuffer &out)
{
	SecureBuffer salt (VolumeHeader::GetSaltSize ());
	if (fill_rand (salt.Ptr (), salt.Size ()) != 0)
		return VC_ERR_IO;
	SecureBuffer headerKey (VolumeHeader::GetHeaderKeyDerivationSize (kdf));
	if (kdf->DeriveKey (headerKey, password, pim, salt) != 0)
		return VC_ERR_PASSWORD;
	header->EncryptNew (out, salt, headerKey, kdf);
	return VC_OK;
}

static int ReEncryptOpened (shared_ptr <Volume> volume, const VolumePassword &password, int pim,
	shared_ptr <Pkcs5Kdf> kdf)
{
	shared_ptr <VolumeLayout> layout = volume->GetLayout ();
	shared_ptr <VolumeHeader> header = volume->GetHeader ();
	const bool hasBackup = layout->HasBackupHeader ();
	SecureBuffer primary (layout->GetHeaderSize ());
	SecureBuffer backup (layout->GetHeaderSize ());
	int rc = EncryptHeaderCopy (header, password, pim, kdf, primary);
	if (rc != VC_OK)
		return rc;
	if (hasBackup)
	{
		/* Own salt per slot, like desktop VeraCrypt. */
		if (HeaderFault (VC_FAULT_BUILD_BACKUP))
			return VC_ERR_IO;
		rc = EncryptHeaderCopy (header, password, pim, kdf, backup);
		if (rc != VC_OK)
			return rc;
	}
	return CommitHeaders (*volume->GetFile (), layout->GetHeaderOffset (), primary,
		hasBackup, layout->GetBackupHeaderOffset (), backup);
}

int vc_change_header (const VcChangeHeaderOptions *options)
{
	if (!options || !options->path || !pim_ok (options->pim) || !pim_ok (options->new_pim))
		return VC_ERR_ARGUMENT;
	const char *pw = options->password ? options->password : "";
	size_t pwLen = options->password_len;
	if (!pwLen && options->password)
		pwLen = strlen (options->password);
	const char *newPw = options->new_password ? options->new_password : "";
	size_t newLen = options->new_password_len;
	if (!newLen && options->new_password)
		newLen = strlen (options->new_password);
	if (!newLen)
	{
		newPw = pw;
		newLen = pwLen;
	}
	if (newLen == 0 && options->new_keyfile_count == 0)
		return VC_ERR_ARGUMENT;
	if (newLen > VolumePassword::MaxSize)
		return VC_ERR_ARGUMENT;
	try
	{
		/* Header tools write key material: refuse on a broken build, exactly
		 * like open and create. */
		if (ensure_official_self_test () != VC_OK)
			return VC_ERR_SELFTEST;
		WorkerUse workers;
		shared_ptr <Volume> volume = OpenWritableVolume (options->path, pw, pwLen, options->pim,
			options->keyfiles, options->keyfile_count, options->use_backup_header);
		shared_ptr <Pkcs5Kdf> kdf = volume->GetPkcs5Kdf ();
		if (options->new_kdf && options->new_kdf[0])
		{
			kdf = FindKdf (options->new_kdf);
			if (!kdf)
				return VC_ERR_UNSUPPORTED;
		}
		shared_ptr <VolumePassword> newPassword (new VolumePassword (
			reinterpret_cast <const uint8 *> (newPw), newLen));
		shared_ptr <KeyfileList> newKeyfiles = MakeKeyfilesFrom (options->new_keyfiles, options->new_keyfile_count);
		if (newKeyfiles)
			newPassword = Keyfile::ApplyListToPassword (newKeyfiles, newPassword);
		int rc = ReEncryptOpened (volume, *newPassword, options->new_pim, kdf);
		volume->Close ();
		return rc;
	}
	catch (PasswordException &)
	{
		return VC_ERR_PASSWORD;
	}
	catch (SystemException &)
	{
		return VC_ERR_IO;
	}
	catch (...)
	{
		return VC_ERR_FORMAT;
	}
}

int vc_backup_headers (const char *volume_path, const char *backup_path,
	const char *password, size_t password_len, int pim,
	const char *const *keyfiles, size_t keyfile_count)
{
	if (!volume_path || !backup_path || !pim_ok (pim))
		return VC_ERR_ARGUMENT;
	if (!password_len && password)
		password_len = strlen (password);
	try
	{
		if (ensure_official_self_test () != VC_OK)
			return VC_ERR_SELFTEST;
		WorkerUse workers;
		shared_ptr <Volume> volume = OpenWritableVolume (volume_path, password ? password : "",
			password_len, pim, keyfiles, keyfile_count, 0);
		shared_ptr <Pkcs5Kdf> kdf = volume->GetPkcs5Kdf ();
		shared_ptr <VolumePassword> pw (new VolumePassword (
			reinterpret_cast <const uint8 *> (password ? password : ""), password_len));
		shared_ptr <KeyfileList> keys = MakeKeyfilesFrom (keyfiles, keyfile_count);
		if (keys)
			pw = Keyfile::ApplyListToPassword (keys, pw);
		SecureBuffer salt (volume->GetSaltSize ());
		if (fill_rand (salt.Ptr (), salt.Size ()) != 0)
			return VC_ERR_IO;
		SecureBuffer headerKey (VolumeHeader::GetHeaderKeyDerivationSize (kdf));
		if (kdf->DeriveKey (headerKey, *pw, pim, salt) != 0)
			return VC_ERR_PASSWORD;
		SecureBuffer headerBuf (volume->GetLayout ()->GetHeaderSize ());
		volume->GetHeader ()->EncryptNew (headerBuf, salt, headerKey, kdf);
		SecureBuffer dummy (headerBuf.Size ());
		if (fill_rand (dummy.Ptr (), dummy.Size ()) != 0)
			return VC_ERR_IO;
		/* Same layout as a desktop backup: outer header first, nested header
		 * second, random bytes in the slot that was not opened. A nested
		 * header must never sit in the outer slot (issue #72). */
		const bool nested = volume->GetType () == VolumeType::Hidden;
		File backup;
		backup.Open (backup_path, File::CreateWrite, File::ShareNone);
		backup.Write (nested ? dummy : headerBuf);
		backup.Write (nested ? headerBuf : dummy);
		backup.Close ();
		volume->Close ();
		return VC_OK;
	}
	catch (PasswordException &)
	{
		return VC_ERR_PASSWORD;
	}
	catch (SystemException &)
	{
		return VC_ERR_IO;
	}
	catch (...)
	{
		return VC_ERR_FORMAT;
	}
}

/* VolumeHeader keeps the master key private. Its data-area cipher is keyed
 * with it, so two headers share a master key exactly when they encrypt the
 * same test sector the same way. */
static bool same_master_key (const shared_ptr <VolumeHeader> &a, const shared_ptr <VolumeHeader> &b)
{
	shared_ptr <VeraCrypt::EncryptionAlgorithm> ea = a ? a->GetEncryptionAlgorithm () : shared_ptr <VeraCrypt::EncryptionAlgorithm> ();
	shared_ptr <VeraCrypt::EncryptionAlgorithm> eb = b ? b->GetEncryptionAlgorithm () : shared_ptr <VeraCrypt::EncryptionAlgorithm> ();
	if (!ea || !eb || ea->GetName (true) != eb->GetName (true))
		return false;
	const size_t unit = ENCRYPTION_DATA_UNIT_SIZE;
	SecureBuffer x (unit * 2), y (unit * 2);
	for (size_t i = 0; i < x.Size (); ++i)
		x.Ptr ()[i] = y.Ptr ()[i] = (uint8) i;
	ea->EncryptSectors (x.Ptr (), 1, 2, unit);
	eb->EncryptSectors (y.Ptr (), 1, 2, unit);
	return memcmp (x.Ptr (), y.Ptr (), x.Size ()) == 0;
}

int vc_restore_headers (const char *volume_path, const char *backup_path,
	const char *password, size_t password_len, int pim,
	const char *const *keyfiles, size_t keyfile_count)
{
	if (!volume_path || !pim_ok (pim))
		return VC_ERR_ARGUMENT;
	if (!password_len && password)
		password_len = strlen (password);
	try
	{
		if (ensure_official_self_test () != VC_OK)
			return VC_ERR_SELFTEST;
		WorkerUse workers;
		shared_ptr <VolumePassword> pw (new VolumePassword (
			reinterpret_cast <const uint8 *> (password ? password : ""), password_len));
		shared_ptr <KeyfileList> keys = MakeKeyfilesFrom (keyfiles, keyfile_count);
		if (keys)
			pw = Keyfile::ApplyListToPassword (keys, pw);

		/* Candidate headers: the volume's two embedded backup slots, or the
		 * two 64 KiB blocks of a backup file (outer, then nested). */
		SecureBuffer cand0 (TC_VOLUME_HEADER_SIZE);
		SecureBuffer cand1 (TC_VOLUME_HEADER_SIZE);
		SecureBuffer *candidates[2] = { &cand0, &cand1 };
		bool have[2] = { false, false };
		if (!backup_path || !backup_path[0])
		{
			File volume;
			volume.Open (volume_path, File::OpenRead, File::ShareRead);
			shared_ptr <VolumeLayout> tryLayouts[2] = {
				shared_ptr <VolumeLayout> (new VolumeLayoutV2Normal ()),
				shared_ptr <VolumeLayout> (new VolumeLayoutV2Hidden ())
			};
			for (int i = 0; i < 2; ++i)
			{
				int off = tryLayouts[i]->GetBackupHeaderOffset ();
				if (off >= 0)
					volume.SeekAt ((uint64) off);
				else
					volume.SeekEnd (off);
				have[i] = volume.Read (*candidates[i]) == TC_VOLUME_HEADER_SIZE;
			}
			volume.Close ();
		}
		else
		{
			File backup;
			backup.Open (backup_path, File::OpenRead, File::ShareRead);
			uint64 len = backup.Length ();
			if (len < TC_VOLUME_HEADER_SIZE)
				return VC_ERR_FORMAT;
			have[0] = backup.Read (*candidates[0]) == TC_VOLUME_HEADER_SIZE;
			if (len >= 2 * (uint64) TC_VOLUME_HEADER_SIZE)
				have[1] = backup.Read (*candidates[1]) == TC_VOLUME_HEADER_SIZE;
			backup.Close ();
		}
		if (!have[0] && !have[1])
			return VC_ERR_IO;

		shared_ptr <VolumeHeader> header;
		for (int c = 0; c < 2 && !header; ++c)
		{
			if (!have[c])
				continue;
			shared_ptr <VolumeLayout> probe (new VolumeLayoutV2Normal ());
			shared_ptr <VolumeHeader> candidate = probe->GetHeader ();
			if (candidate->Decrypt (*candidates[c], *pw, pim, shared_ptr <Pkcs5Kdf> (),
				probe->GetSupportedKeyDerivationFunctions (),
				probe->GetSupportedEncryptionAlgorithms (),
				probe->GetSupportedEncryptionModes ()))
				header = candidate;
		}
		if (!header)
			return VC_ERR_PASSWORD;
		/* The header's own type picks the slots it is written to, never the
		 * slot it was read from (issue #72). A nested header records its own
		 * size in HiddenVolumeDataSize; an outer header has 0 there. */
		shared_ptr <VolumeLayout> found;
		if (header->GetHiddenVolumeDataSize () != 0)
			found.reset (new VolumeLayoutV2Hidden ());
		else
			found.reset (new VolumeLayoutV2Normal ());

		File volume;
		volume.Open (volume_path, File::OpenReadWrite, File::ShareNone);
		const uint64 hostSize = volume.Length ();

		/* Check before writing anything. (1) The header must describe a data
		 * area that fits this file, between the header groups. A backup of
		 * a bigger or smaller volume fails here. */
		if (!data_area_fits (hostSize, header->GetEncryptedAreaStart (), header->GetVolumeDataSize (),
			header->GetSectorSize ()))
			return VC_ERR_FORMAT;

		/* (2) If the slot we are about to overwrite still opens with this
		 * password, it must hold the same master key. Otherwise the backup
		 * belongs to another volume and writing it would make this volume's
		 * data unreadable for good. */
		{
			SecureBuffer current (TC_VOLUME_HEADER_SIZE);
			const int primaryOff = found->GetHeaderOffset ();
			if (primaryOff >= 0)
				volume.SeekAt ((uint64) primaryOff);
			else
				volume.SeekEnd (primaryOff);
			if (volume.Read (current) == TC_VOLUME_HEADER_SIZE)
			{
				shared_ptr <VolumeLayout> probe (new VolumeLayoutV2Normal ());
				shared_ptr <VolumeHeader> live = probe->GetHeader ();
				if (live->Decrypt (current, *pw, pim, shared_ptr <Pkcs5Kdf> (),
					probe->GetSupportedKeyDerivationFunctions (),
					probe->GetSupportedEncryptionAlgorithms (),
					probe->GetSupportedEncryptionModes ()))
				{
					if (!same_master_key (live, header)
						|| live->GetEncryptedAreaStart () != header->GetEncryptedAreaStart ()
						|| live->GetVolumeDataSize () != header->GetVolumeDataSize ())
						return VC_ERR_FORMAT;
				}
			}
		}

		shared_ptr <Pkcs5Kdf> kdf = header->GetPkcs5Kdf ();
		/* Build both headers before touching the volume (issue #41). */
		const bool hasBackup = found->HasBackupHeader ();
		SecureBuffer newHeader (found->GetHeaderSize ());
		SecureBuffer newBackup (found->GetHeaderSize ());
		int rc = EncryptHeaderCopy (header, *pw, pim, kdf, newHeader);
		if (rc != VC_OK)
			return rc;
		if (hasBackup)
		{
			if (HeaderFault (VC_FAULT_BUILD_BACKUP))
				return VC_ERR_IO;
			rc = EncryptHeaderCopy (header, *pw, pim, kdf, newBackup);
			if (rc != VC_OK)
				return rc;
		}

		rc = CommitHeaders (volume, found->GetHeaderOffset (), newHeader,
			hasBackup, found->GetBackupHeaderOffset (), newBackup);
		volume.Close ();
		return rc;
	}
	catch (PasswordException &)
	{
		return VC_ERR_PASSWORD;
	}
	catch (SystemException &)
	{
		return VC_ERR_IO;
	}
	catch (...)
	{
		return VC_ERR_FORMAT;
	}
}

int vc_generate_keyfile (const char *path, size_t size)
{
	if (!path || size < 64 || size > 1024 * 1024)
		return VC_ERR_ARGUMENT;
	try
	{
		SecureBuffer buf (size);
		if (fill_rand (buf.Ptr (), buf.Size ()) != 0)
			return VC_ERR_IO;
		File file;
		file.Open (path, File::CreateWrite, File::ShareNone);
		file.Write (buf);
		file.Close ();
		return VC_OK;
	}
	catch (...)
	{
		return VC_ERR_IO;
	}
}

int vc_volume_info (VcVolume *volume, char *out, size_t out_size)
{
	VC_ENTER_RC (volume);
	if (!volume || !volume->volume || !out || out_size < 8)
		return VC_ERR_ARGUMENT;
	try
	{
		string cipher = StringConverter::ToSingle (volume->volume->GetEncryptionAlgorithm ()->GetName (true));
		string kdf = StringConverter::ToSingle (volume->volume->GetPkcs5Kdf ()->GetName ());
		const char *type = "Normal";
		if (volume->volume->GetType () == VolumeType::Hidden)
			type = "Hidden";
		else if (volume->volume->GetProtectionType () == VolumeProtection::HiddenVolumeReadOnly)
			type = "Outer";
		const char *hiddenProt = "No";
		if (volume->volume->IsHiddenVolumeProtectionTriggered ())
			hiddenProt = "Yes (damage prevented!)";
		else if (volume->volume->GetProtectionType () == VolumeProtection::HiddenVolumeReadOnly)
			hiddenProt = "Yes";
		char line[512];
		snprintf (line, sizeof (line),
			"Encryption algorithm: %s\nKDF: %s\nVolume type: %s\nSize: %llu bytes\nPIM: %d\nXTS\nHidden Volume Protected: %s\nSector size: %u",
			cipher.c_str (), kdf.c_str (), type,
			(unsigned long long) volume->volume->GetSize (),
			volume->volume->GetPim (),
			hiddenProt,
			(unsigned) volume->volume->GetSectorSize ());
		snprintf (out, out_size, "%s", line);
		return VC_OK;
	}
	catch (...)
	{
		return VC_ERR_FORMAT;
	}
}

int vc_protection_triggered (VcVolume *volume)
{
	VC_ENTER (volume, 0);
	if (!volume || !volume->volume)
		return 0;
	return volume->volume->IsHiddenVolumeProtectionTriggered () ? 1 : 0;
}

int vc_benchmark (char *out, size_t out_size)
{
	if (!out || out_size < 8)
		return VC_ERR_ARGUMENT;
	try
	{
		WorkerUse workers;
		string result;
		const size_t bytes = 1024 * 1024;
		SecureBuffer buf (bytes);
		memset (buf.Ptr (), 0x5a, bytes);
		for (shared_ptr <VeraCrypt::EncryptionAlgorithm> proto : VeraCrypt::EncryptionAlgorithm::GetAvailableAlgorithms ())
		{
			if (proto->GetCiphers ().size () > 1)
				continue;
			shared_ptr <VeraCrypt::EncryptionAlgorithm> ea = proto->GetNew ();
			shared_ptr <EncryptionMode> mode (new EncryptionModeXTS ());
			if (!ea->IsModeSupported (*mode))
				continue;
			SecureBuffer key (ea->GetKeySize ());
			SecureBuffer modeKey (ea->GetKeySize ());
			if (fill_rand (key.Ptr (), key.Size ()) != 0 || fill_rand (modeKey.Ptr (), modeKey.Size ()) != 0)
				return VC_ERR_IO;
			ea->SetKey (key);
			mode->SetKey (modeKey);
			ea->SetMode (mode);
			auto start = std::chrono::steady_clock::now ();
			ea->EncryptSectors (buf.Ptr (), 0, bytes / 512, 512);
			auto ms = std::chrono::duration_cast<std::chrono::milliseconds> (
				std::chrono::steady_clock::now () - start).count ();
			if (ms < 1)
				ms = 1;
			double mbs = (1000.0 / (double) ms);
			char line[128];
			snprintf (line, sizeof (line), "%s: %.1f MiB/s\n",
				StringConverter::ToSingle (ea->GetName (true)).c_str (), mbs);
			result += line;
		}
		if (result.empty ())
			return VC_ERR_UNSUPPORTED;
		snprintf (out, out_size, "%s", result.c_str ());
		return VC_OK;
	}
	catch (...)
	{
		return VC_ERR_FORMAT;
	}
}

int vc_test_vectors (void)
{
	try
	{
		EncryptionTest::TestAll ();
		return VC_OK;
	}
	catch (...)
	{
		return VC_ERR_FORMAT;
	}
}

int vc_auto_test (void)
{
	/* Official Unix self-test (Volume/EncryptionTest.cpp) plus the CRC-32
	   and Argon2id self-tests from the VeraCrypt tree. The 256 MiB Argon2
	   cases in selftest.c are not compiled in upstream. */
	if (vc_test_vectors () != VC_OK)
		return VC_ERR_SELFTEST;
	if (!crc32_selftests ())
		return VC_ERR_SELFTEST;
	if (argon2id_selftest () != 0)
		return VC_ERR_SELFTEST;
	return VC_OK;
}

static int g_self_test_rc = VC_ERR_SELFTEST;
static std::once_flag g_self_test_once;

static int ensure_official_self_test (void)
{
	std::call_once (g_self_test_once, [] {
		g_self_test_rc = vc_auto_test ();
	});
	return g_self_test_rc;
}

/* Filesystem calls on a decrypted volume parse data the volume's author
 * controls. Whatever a malformed folder or chain still makes the C++ code
 * throw (std::bad_alloc first of all) stops at the C boundary as an error
 * code instead of unwinding into JNI or Swift, which would end the
 * process with the decrypted volume open (#18). */
template <class F>
static int vc_fs_guard (F f)
{
	try
	{
		return f ();
	}
	catch (std::bad_alloc &)
	{
		return VC_ERR_MEMORY;
	}
	catch (...)
	{
		return VC_ERR_IO;
	}
}

int vc_list_dir_from (VcVolume *volume, const char *path, VcDirEntry *entries, int max_entries, int skip)
{
	return vc_fs_guard ([&] () { return vc_list_dir_from_unguarded (volume, path, entries, max_entries, skip); });
}

int vc_read_file (VcVolume *volume, const char *path, void *buffer, size_t buffer_size, size_t *out_size)
{
	return vc_fs_guard ([&] () { return vc_read_file_unguarded (volume, path, buffer, buffer_size, out_size); });
}

int vc_export_file (VcVolume *volume, const char *path, const char *dest_path)
{
	return vc_fs_guard ([&] () { return vc_export_file_unguarded (volume, path, dest_path); });
}

int vc_import_file (VcVolume *volume, const char *dest_dir, const char *src_path, const char *dest_name)
{
	return vc_fs_guard ([&] () { return vc_import_file_unguarded (volume, dest_dir, src_path, dest_name); });
}

int vc_delete_file (VcVolume *volume, const char *path)
{
	return vc_fs_guard ([&] () { return vc_delete_file_unguarded (volume, path); });
}

int vc_mkdir (VcVolume *volume, const char *parent_dir, const char *name)
{
	return vc_fs_guard ([&] () { return vc_mkdir_unguarded (volume, parent_dir, name); });
}

int vc_rmdir (VcVolume *volume, const char *path)
{
	return vc_fs_guard ([&] () { return vc_rmdir_unguarded (volume, path); });
}

int vc_rename (VcVolume *volume, const char *path, const char *new_name)
{
	return vc_fs_guard ([&] () { return vc_rename_unguarded (volume, path, new_name); });
}

int vc_wipe_free_space (VcVolume *volume)
{
	return vc_fs_guard ([&] () { return vc_wipe_free_space_unguarded (volume); });
}

int vc_space (VcVolume *volume, uint64_t *total_bytes, uint64_t *free_bytes)
{
	return vc_fs_guard ([&] () { return vc_space_unguarded (volume, total_bytes, free_bytes); });
}

int vc_export_file_max (VcVolume *volume, const char *path, const char *dest_path, uint64_t max_bytes)
{
	return vc_fs_guard ([&] () { return vc_export_file_unguarded (volume, path, dest_path, max_bytes); });
}

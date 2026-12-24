/*
 Copyright (c) 2026 Shivam Mangesh Pingale. All rights reserved.

 Governed by the Apache License 2.0 the full text of which is
 contained in the file License.txt included in VeraCrypt binary and source
 code distribution packages.
*/

#ifndef VC_MOBILE_H
#define VC_MOBILE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct VcVolume VcVolume;

enum VcError
{
	VC_OK = 0,
	VC_ERR_IO = -1,
	VC_ERR_PASSWORD = -2,
	VC_ERR_FORMAT = -3,
	VC_ERR_ARGUMENT = -4,
	VC_ERR_MEMORY = -5,
	VC_ERR_UNSUPPORTED = -6,
	/* Official algorithm self-test failed. Open and create refuse. */
	VC_ERR_SELFTEST = -7,
	/* The volume is closing (panic, screen lock, idle, dismount). A copy
	 * or wipe stopped at a cluster boundary and freed what it allocated. */
	VC_ERR_CANCELLED = -11,
	/* A folder on the volume is damaged or larger than the filesystem
	 * allows (FAT: 65536 entries), or a cluster chain points outside the
	 * volume. The call changed nothing. Check the volume on a computer. */
	VC_ERR_DAMAGED = -12,
	/* vc_export_file_max: the file is larger than the caller's limit.
	 * Nothing was written (#29). */
	VC_ERR_TOO_LARGE = -13,
	/* vc_create_volume: the nested volume's password and keyfiles mix to
	 * the same secret as the outer volume's (#38). Nothing was written. */
	VC_ERR_NESTED_SAME = -14
	/* Predictable degradation. The same code always does the same thing.
	 *  0  OK. The operation finished.
	 * -1  IO. Stay on the current screen. Nothing new is mounted.
	 * -2  PASSWORD. Stay. The password field is kept for another try.
	 * -3  FORMAT. Stay unmounted. A partial container is discarded.
	 * -4  ARGUMENT. Stay. No file is written.
	 * -5  MEMORY. Stay. The operation stops.
	 * -6  UNSUPPORTED. Stay. That cipher or filesystem is refused.
	 * -7  SELFTEST. Open and create refuse. The rest of the app stays usable.
	 * Host only. This library never returns these:
	 * -8  Open aborted after unlock. The volume is closed.
	 * -9  Create aborted. The incomplete file is discarded.
	 * -10 Hidden protection. The outer volume stays mounted and writes stop.
	 * -11 CANCELLED. The volume closed under the call. Nothing half-written
	 *     is left in the filesystem. Treat the handle as gone.
	 * -12 DAMAGED. Stay. The folder could not be read whole, so nothing was
	 *     changed. A computer's disk checker can repair it.
	 */
};

/* In-app FAT listing cap. Path lookup, name checks and remove always read the
 * whole directory and fail with VC_ERR_DAMAGED when they cannot (#50). */
enum { VC_LIST_UI_MAX = 1024 };

typedef struct VcOpenOptions
{
	const char *path;
	const char *password; /* empty allowed when keyfiles are used */
	size_t password_len;
	int pim;
	int use_backup_header;
	const char *const *keyfiles;
	size_t keyfile_count;
	int read_only;
	/* Protect a nested (hidden) volume while the outer is open. Same as
	 * desktop Mount Options → Protect hidden volume against damage. */
	int protect_hidden;
	const char *hidden_password;
	size_t hidden_password_len;
	int hidden_pim;
	const char *const *hidden_keyfiles;
	size_t hidden_keyfile_count;
} VcOpenOptions;

typedef struct VcCreateOptions
{
	const char *path;
	const char *password;
	size_t password_len;
	int pim;
	uint64_t size_bytes;
	const char *cipher; /* GUI name, e.g. AES(Twofish(Serpent)) */
	const char *kdf;    /* e.g. HMAC-SHA-512 */
	const char *const *keyfiles;
	size_t keyfile_count;
	/* 0 = normal volume only. >0 writes a VeraCrypt hidden volume inside. */
	uint64_t hidden_size_bytes;
	const char *hidden_password;
	size_t hidden_password_len;
	int hidden_pim;
	const char *const *hidden_keyfiles;
	size_t hidden_keyfile_count;
	/* "FAT", "exFAT", or empty: FAT below 4 GiB, exFAT at 4 GiB and above. */
	const char *filesystem;
	/* 0 = quick format (default). 1 = fill data area before FAT (slow; plausible deniability).
	 * With a nested volume the outer data area is always filled (#43). */
	int full_format;
} VcCreateOptions;

/* Probe AES/SHA once. Does not start worker threads. */
void vc_runtime_prepare (void);
/* Start VeraCrypt EncryptionThreadPool (XTS + auto-detect KDF). Safe to call
 * more than once. HMAC-SHA-512 itself stays sequential per password.
 * Phone builds use two workers. The pool stops when no volume is open
 * and no call is in progress. */
void vc_runtime_start (void);

VcVolume *vc_open (const VcOpenOptions *options, int *error);
int vc_create_volume (const VcCreateOptions *options);
void vc_entropy_reset (void);
void vc_entropy_add (const void *data, size_t size);
int vc_entropy_percent (void);
/* Thread-safe. Waits for calls running on other threads (copies and wipes
 * are cancelled at the next cluster), then frees. Later calls with the same
 * pointer return VC_ERR_ARGUMENT instead of touching freed memory. */
void vc_close (VcVolume *volume);
/* Panic: vc_close on every open volume. Returns how many were closed. */
int vc_close_all (void);
int vc_flush_volume (VcVolume *volume);
uint64_t vc_size (VcVolume *volume);
uint32_t vc_sector_size (VcVolume *volume);
int vc_read (VcVolume *volume, uint64_t offset, void *buffer, size_t size);
int vc_write (VcVolume *volume, uint64_t offset, const void *buffer, size_t size);

typedef struct VcDirEntry
{
	char name[256];
	uint8_t is_dir;
	uint64_t size;
	uint32_t first_cluster;
	uint16_t dos_date;
	uint16_t dos_time;
} VcDirEntry;

/* Paths here are inside the volume ("/" or "docs/a.txt"), not the container
 * file. FAT import refuses one file over 4 GiB with VC_ERR_MEMORY. exFAT
 * does not. These calls update the open volume. They do not copy the
 * container back to the URI the person picked, and they do not close it.
 * The UI flushes, copies the cache file back, then closes. Panic closes
 * with no copy back. */
int vc_list_root (VcVolume *volume, VcDirEntry *entries, int max_entries);
int vc_list_dir (VcVolume *volume, const char *path, VcDirEntry *entries, int max_entries);
int vc_list_dir_from (VcVolume *volume, const char *path, VcDirEntry *entries, int max_entries, int skip);
int vc_read_file (VcVolume *volume, const char *path, void *buffer, size_t buffer_size, size_t *out_size);
int vc_export_file (VcVolume *volume, const char *path, const char *dest_path);
/* As vc_export_file, but refuses with VC_ERR_TOO_LARGE before dest_path is
 * created when the file is larger than max_bytes (0 = no limit). For
 * previews: a file over the cap never reaches the disk as plaintext (#29). */
int vc_export_file_max (VcVolume *volume, const char *path, const char *dest_path, uint64_t max_bytes);
int vc_import_file (VcVolume *volume, const char *dest_dir, const char *src_path, const char *dest_name);
int vc_delete_file (VcVolume *volume, const char *path);
int vc_mkdir (VcVolume *volume, const char *parent_dir, const char *name);
int vc_rmdir (VcVolume *volume, const char *path);
int vc_rename (VcVolume *volume, const char *path, const char *new_name);
int vc_wipe_free_space (VcVolume *volume);
/* Size of the filesystem's file area and how much of it is unused, counted
 * from the FAT or the exFAT bitmap, not the container's length. An outer
 * volume counts the hidden volume's area as free: its filesystem does not
 * know about it, and neither may the answer. Kept until the next write. */
int vc_space (VcVolume *volume, uint64_t *total_bytes, uint64_t *free_bytes);

int vc_wrap_file (const char *src_path, const char *dest_path,
	const char *password, size_t password_len, const char *original_name);
int vc_unwrap_file (const char *src_path, const char *dest_dir,
	const char *password, size_t password_len, char *out_path, size_t out_path_size);
int vc_is_wrap (const char *path);

int vc_generate_password (char *out, size_t out_size, int length);
void vc_secure_wipe (void *p, size_t n);

/* percent -1 = indeterminate (KDF / unlock). 0–100 = determinate. */
void vc_progress_reset (void);
void vc_progress_set (int percent, const char *phase);
void vc_progress_tick (int percent, const char *phase); /* no-op if percent unchanged */
int vc_progress_percent (void);
void vc_progress_phase (char *out, size_t out_size);

typedef struct VcChangeHeaderOptions
{
	const char *path;
	const char *password;
	size_t password_len;
	int pim;
	const char *const *keyfiles;
	size_t keyfile_count;
	int use_backup_header;
	const char *new_password;
	size_t new_password_len;
	int new_pim;
	const char *new_kdf; /* empty = keep current */
	const char *const *new_keyfiles;
	size_t new_keyfile_count;
} VcChangeHeaderOptions;

int vc_change_header (const VcChangeHeaderOptions *options);
int vc_backup_headers (const char *volume_path, const char *backup_path,
	const char *password, size_t password_len, int pim,
	const char *const *keyfiles, size_t keyfile_count);
int vc_restore_headers (const char *volume_path, const char *backup_path,
	const char *password, size_t password_len, int pim,
	const char *const *keyfiles, size_t keyfile_count);
int vc_generate_keyfile (const char *path, size_t size);
int vc_volume_info (VcVolume *volume, char *out, size_t out_size);
int vc_protection_triggered (VcVolume *volume);
int vc_benchmark (char *out, size_t out_size);
int vc_test_vectors (void);
/* EncryptionTest::TestAll, crc32_selftests, and argon2id_selftest. */
int vc_auto_test (void);

/* Hardware memory tagging, as the kernel applied it to this process (not as
 * the manifest asked). iOS has no documented probe: platform_probe is 0 and
 * mode is VC_MEMTAG_UNKNOWN there. */
enum
{
	VC_MEMTAG_UNKNOWN = -1,
	VC_MEMTAG_OFF = 0,
	VC_MEMTAG_SYNC = 1,
	VC_MEMTAG_ASYNC = 2,
	VC_MEMTAG_ASYMM = 3
};
typedef struct
{
	int platform_probe;      /* 1 when this OS lets the app check */
	int hw_supported;        /* CPU and kernel expose MTE (HWCAP2_MTE) */
	int mode;                /* VC_MEMTAG_* */
	int top_byte_ignore;     /* tagged-address ABI on (PR_TAGGED_ADDR_ENABLE) */
	int stack_tagging_build; /* built with -fsanitize=memtag (debug only) */
	long tagged_addr_ctrl;   /* raw PR_GET_TAGGED_ADDR_CTRL, -1 if unavailable */
} VcMemtagStatus;
int vc_memtag_status (VcMemtagStatus *out);
/* Decode a PR_GET_TAGGED_ADDR_CTRL value; exposed for host tests. */
int vc_memtag_decode (long tagged_addr_ctrl);
/* One plain-language line for the Tools screen. */
int vc_memtag_status_text (char *out, size_t out_size);

#ifdef __cplusplus
}
#endif

#endif

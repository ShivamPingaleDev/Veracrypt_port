/*
 Copyright (c) 2026 Shivam Mangesh Pingale. All rights reserved.

 Governed by the Apache License 2.0 the full text of which is
 contained in the file License.txt included in VeraCrypt binary and source
 code distribution packages.

 Open a picked container where it is, read-only, without copying it into app
 storage. The app hands over a descriptor it opened for reading. It gets a
 private path for vc_open, which only the read-only mode accepts.
*/

#ifndef VC_INPLACE_H
#define VC_INPLACE_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Duplicates fd, so the caller may close its own at once. VC_OK and a path in
 * `path` (at least 64 bytes), or:
 *   VC_ERR_ARGUMENT     bad argument, or fd was opened for writing
 *   VC_ERR_UNSUPPORTED  not a plain file with random access (a pipe from a
 *                       cloud provider, say): copy it instead
 *   VC_ERR_IO           the file could not be read
 *   VC_ERR_MEMORY       no descriptor left */
int vc_inplace_add (int fd, char *path, size_t path_size);
/* Drops the path. A volume already opened from it keeps working. */
void vc_inplace_remove (const char *path);
/* 1 while the path can still be opened. */
int vc_inplace_ready (const char *path);
/* The drive is going away. Drops the path, and every later read by a volume
 * opened from it fails, so a running copy stops and the volume can be closed. */
void vc_inplace_revoke (const char *path);

/* For File.cpp. */
int vc_inplace_is_path (const char *path);
/* New descriptor for the path, or -1 with errno. */
int vc_inplace_open (const char *path);
/* 0 when fd is not ours or its file is as it was when picked. -1 with errno
 * ESTALE when the file's size or modification time changed underneath, or
 * ENODEV after vc_inplace_revoke. Call it after a read, so changed data is
 * never handed on. */
int vc_inplace_check (int fd);
void vc_inplace_forget (int fd);

#ifdef __cplusplus
}
#endif

#endif

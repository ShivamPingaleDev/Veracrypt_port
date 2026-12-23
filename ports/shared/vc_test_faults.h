/*
 Copyright (c) 2026 Shivam Mangesh Pingale. All rights reserved.

 Host-test fault injection for the header write path (issue #41) and for
 filesystem I/O (issues #22 #50 #51 #70 #84).
 Compiled only when VC_TEST_FAULTS is defined, which CMake does for host
 test builds only. Android and iOS builds never define it, so phone
 binaries carry neither the hook nor the checks.
*/
#ifndef VC_TEST_FAULTS_H
#define VC_TEST_FAULTS_H

#ifdef __cplusplus
extern "C" {
#endif

enum
{
	VC_FAULT_NONE = 0,
	/* Building the backup header fails (primary already built in memory). */
	VC_FAULT_BUILD_BACKUP = 1,
	/* The backup header slot is written, then the primary write fails. */
	VC_FAULT_WRITE_PRIMARY = 2,
	/* The backup header write fails before anything else is written. */
	VC_FAULT_WRITE_BACKUP = 3,
	/* Both writes land, then the read-back sees different bytes. */
	VC_FAULT_READBACK = 4
};

enum
{
	VC_IO_WRITE = 0, /* vc_write */
	VC_IO_READ = 1,  /* vc_read */
	VC_IO_FLUSH = 2  /* fat_flush / vc_flush_volume */
};

#ifdef VC_TEST_FAULTS
void vc_testing_set_header_fault (int fault);
/* Kill this process (SIGKILL) inside a header change. The change writes the
 * backup slot (0), then the primary slot (1). point = 2 * slot dies before
 * that write, 2 * slot + 1 dies after its first 256 bytes, 4 dies after both
 * are written. Negative turns it off. */
void vc_testing_die_in_header_write (int point);
/* Let `after` more calls of `kind` succeed, then fail the next one. With
 * sticky set, every later call of that kind fails too (a crash: nothing
 * after that point reaches the disk). after < 0 turns the fault off. */
void vc_testing_fail_io (int kind, long after, int sticky);
/* Calls of `kind` since the last reset, and reset to zero. */
long vc_testing_io_count (int kind);
void vc_testing_reset_io (void);
#endif

#ifdef __cplusplus
}
#endif

#endif

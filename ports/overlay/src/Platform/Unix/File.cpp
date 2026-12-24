/*
 Derived from source code of TrueCrypt 7.1a, which is
 Copyright (c) 2008-2012 TrueCrypt Developers Association and which is governed
 by the TrueCrypt License 3.0.

 Modifications and additions to the original source code (contained in this file)
 and all other portions of this file are Copyright (c) 2013-2026 AM Crypto
 and are governed by the Apache License 2.0 the full text of which is
 contained in the file License.txt included in VeraCrypt binary and source
 code distribution packages.
*/

#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <utime.h>

#ifdef TC_LINUX
#include <sys/mount.h>
#endif

#if defined (TC_MACOSX) && !defined (TC_IOS)
#include <sys/disk.h>
#endif

#ifdef TC_BSD
#include <sys/disk.h>
#endif

#ifdef TC_OPENBSD
#include <sys/ioctl.h>
#include <sys/dkio.h>
#include <sys/disklabel.h>
#endif

#ifdef TC_SOLARIS
#include <stropts.h>
#include <sys/dkio.h>
#endif

#include <sys/file.h>
#include <sys/types.h>
#include <sys/stat.h>

#ifdef TC_FREEBSD
#include <sys/sysctl.h>
#endif

#include "Platform/File.h"
#include "Platform/TextReader.h"
#include "vc_inplace.h"
#include "vc_otg_dev.h"

namespace VeraCrypt
{
#if 0
#	define TC_TRACE_FILE_OPERATIONS

	static void TraceFileOperation (int fileHandle, FilePath filePath, bool write, uint64 length, int64 position = -1)
	{
		string path = filePath;
		if (path.empty() || path.find ("veracrypt_aux_mnt") != string::npos)
			return;

		stringstream s;
		s << path << ": " << (write ? "W " : "R ") << (position == -1 ? lseek (fileHandle, 0, SEEK_CUR) : position) << " (" << length << ")";
		SystemLog::WriteError (s.str());
	}
#endif

	void File::Close ()
	{
		if_debug (ValidateState());

		if (vc_otg_is_fd (FileHandle))
		{
			FileIsOpen = false;
			return;
		}

		if (!SharedHandle)
		{
			/* Before close: the number can be reused by another thread at once. */
			vc_inplace_forget (FileHandle);
			close (FileHandle);
			FileIsOpen = false;

			if ((mFileOpenFlags & File::PreserveTimestamps) && Path.IsFile())
			{
				struct utimbuf u;
				u.actime = AccTime;
				u.modtime = ModTime;

				try
				{
					throw_sys_sub_if (utime (string (Path).c_str(), &u) == -1, wstring (Path));
				}
				catch (...) // Suppress errors to allow using read-only files
				{
#ifdef DEBUG
					throw;
#endif
				}
			}
		}
	}

	void File::Delete ()
	{
		Close();
		Path.Delete();
	}


	void File::Flush () const
	{
		if_debug (ValidateState());
		if (vc_otg_is_fd (FileHandle))
		{
			/* SYNCHRONIZE CACHE on the stick. A failure (unplugged, I/O
			 * error) must reach the caller, the same as a failed fsync. */
			if (vc_otg_flush (vc_otg_slot_from_fd (FileHandle)) != 0)
			{
				errno = EIO;
				throw SystemException (SRC_POS, wstring (Path));
			}
			return;
		}
		throw_sys_sub_if (fsync (FileHandle) != 0, wstring (Path));
	}

	uint32 File::GetDeviceSectorSize () const
	{
		if (vc_otg_is_fd (FileHandle))
		{
			int slot = vc_otg_slot_from_fd (FileHandle);
			int n = vc_otg_sector_size (slot);
			return n > 0 ? (uint32) n : 512;
		}
		if (Path.IsDevice())
		{
#ifdef TC_LINUX
			int blockSize;
			throw_sys_sub_if (ioctl (FileHandle, BLKSSZGET, &blockSize) == -1, wstring (Path));
			return blockSize;

#elif defined (TC_MACOSX) && !defined (TC_IOS)
			uint32 blockSize;
			throw_sys_sub_if (ioctl (FileHandle, DKIOCGETBLOCKSIZE, &blockSize) == -1, wstring (Path));
			return blockSize;

#elif defined (TC_FREEBSD)
			u_int sectorSize;
			throw_sys_sub_if (ioctl (FileHandle, DIOCGSECTORSIZE, &sectorSize) == -1, wstring (Path));
			return (uint32) sectorSize;

#elif defined (TC_OPENBSD)
			struct disklabel dl;
			throw_sys_sub_if (ioctl (FileHandle, DIOCGDINFO, &dl) == -1, wstring (Path));

			if (dl.d_secsize == 0)
				throw ParameterIncorrect (SRC_POS);

			return (uint32) dl.d_secsize;

#elif defined (TC_SOLARIS)
			struct dk_minfo mediaInfo;
			throw_sys_sub_if (ioctl (FileHandle, DKIOCGMEDIAINFO, &mediaInfo) == -1, wstring (Path));
			return mediaInfo.dki_lbsize;

#elif defined (TC_IOS)
			throw ParameterIncorrect (SRC_POS);

#else
#	error GetDeviceSectorSize()
#endif
		}
		else
			throw ParameterIncorrect (SRC_POS);
	}

	uint64 File::GetPartitionDeviceStartOffset () const
	{
#ifdef TC_LINUX

		// HDIO_GETGEO ioctl is limited by the size of long
		TextReader tr ("/sys/block/" + string (Path.ToHostDriveOfPartition().ToBaseName()) + "/" + string (Path.ToBaseName()) + "/start");

		string line;
		tr.ReadLine (line);
		return StringConverter::ToUInt64 (line) * GetDeviceSectorSize();

#elif defined (TC_MACOSX) && !defined (TC_IOS)

#ifndef DKIOCGETBASE
#	define DKIOCGETBASE _IOR('d', 73, uint64)
#endif
		uint64 offset;
		throw_sys_sub_if (ioctl (FileHandle, DKIOCGETBASE, &offset) == -1, wstring (Path));
		return offset;

#elif defined (TC_FREEBSD)
		// Get the kernel GEOM configuration
		size_t sysctlDataLen, mibLen;
		int mib[4];
		mibLen = 4;
		throw_sys_sub_if (sysctlnametomib ("kern.geom.conftxt", mib, &mibLen), wstring (Path));
		throw_sys_sub_if (sysctl (mib, mibLen, NULL, &sysctlDataLen, NULL, 0), wstring (Path));
		vector<char> conftxt(sysctlDataLen);
		throw_sys_sub_if (sysctl (mib, mibLen, (void *)conftxt.data(), &sysctlDataLen, NULL, 0), wstring (Path));

		// Find the slice/partition data
		string conftxtStr (conftxt.begin(), conftxt.end());
		size_t confLoc = conftxtStr.find (Path.ToBaseName());
		throw_sys_sub_if (confLoc == string::npos, wstring (Path));

		// Skip to the ninth column
		for (int i = 0; i < 6;i++) {
			confLoc = conftxtStr.find (" ", confLoc + 1);
			throw_sys_sub_if (confLoc == string::npos, wstring (Path));
		}
		confLoc++;
		size_t end = conftxtStr.find (" ", confLoc);
		throw_sys_sub_if (end == string::npos, wstring (Path));
		return StringConverter::ToUInt64 (conftxtStr.substr (confLoc, end - confLoc));

#elif defined (TC_SOLARIS)

		struct extpart_info partInfo;
		throw_sys_sub_if (ioctl (FileHandle, DKIOCEXTPARTINFO, &partInfo) == -1, wstring (Path));
		return partInfo.p_start * GetDeviceSectorSize();

#else
		throw NotImplemented (SRC_POS);
#endif
	}

	uint64 File::Length () const
	{
		if_debug (ValidateState());

		if (vc_otg_is_fd (FileHandle))
		{
			int64_t n = vc_otg_size (vc_otg_slot_from_fd (FileHandle));
			throw_sys_sub_if (n < 0, wstring (Path));
			return (uint64) n;
		}

		// BSD does not support seeking to the end of a device
#ifdef TC_BSD
		if (Path.IsBlockDevice() || Path.IsCharacterDevice())
		{
#	if defined (TC_MACOSX) && !defined (TC_IOS)
			uint32 blockSize;
			uint64 blockCount;
			throw_sys_sub_if (ioctl (FileHandle, DKIOCGETBLOCKSIZE, &blockSize) == -1, wstring (Path));
			throw_sys_sub_if (ioctl (FileHandle, DKIOCGETBLOCKCOUNT, &blockCount) == -1, wstring (Path));
			return blockCount * blockSize;
#	elif TC_OPENBSD
			struct disklabel dl;
			struct stat statData;
			throw_sys_sub_if (ioctl (FileHandle, DIOCGDINFO, &dl) == -1, wstring (Path));
			throw_sys_sub_if (fstat (FileHandle, &statData) == -1, wstring (Path));

			if (dl.d_secsize == 0)
				throw ParameterIncorrect (SRC_POS);

			uint64 sectors;
			int partition = DISKPART (statData.st_rdev);
			if (partition == RAW_PART)
			{
				sectors = DL_GETDSIZE (&dl);
			}
			else
			{
				if (partition < 0 || partition >= dl.d_npartitions)
					throw ParameterIncorrect (SRC_POS);

				sectors = DL_GETPSIZE (&dl.d_partitions[partition]);
			}

			if (sectors > ((uint64) -1) / dl.d_secsize)
				throw ParameterIncorrect (SRC_POS);

			return sectors * dl.d_secsize;
#	else
			uint64 mediaSize;
			throw_sys_sub_if (ioctl (FileHandle, DIOCGMEDIASIZE, &mediaSize) == -1, wstring (Path));
			return mediaSize;
#	endif
		}
#endif
#ifdef TC_LINUX
		// On Linux, try to use BLKGETSIZE64 for devices
		if (Path.IsDevice())
		{
			uint64 mediaSize;
			if (ioctl (FileHandle, BLKGETSIZE64, &mediaSize) != -1)
			{
				return mediaSize;
			}
		}
#endif
		off_t current = lseek (FileHandle, 0, SEEK_CUR);
		throw_sys_sub_if (current == -1, wstring (Path));
		SeekEnd (0);
		uint64 length = lseek (FileHandle, 0, SEEK_CUR);
		SeekAt (current);
		return length;
	}

	void File::Open (const FilePath &path, FileOpenMode mode, FileShareMode shareMode, FileOpenFlags flags)
	{
		string pathStr = string (path);
		if (vc_otg_is_path (pathStr.c_str ()))
		{
			int slot = vc_otg_slot (pathStr.c_str ());
			if (slot < 0 || !vc_otg_ready (slot))
			{
				errno = ENODEV;
				throw_sys_sub_if (true, wstring (path));
			}
			Path = path;
			mFileOpenFlags = flags;
			FileHandle = vc_otg_fake_fd (slot);
			SharedHandle = true;
			FileIsOpen = true;
			vc_otg_seek (slot, 0);
			return;
		}

		/* A picked container read where it is. Never writable, and its
		 * timestamps are not ours to put back. */
		if (vc_inplace_is_path (pathStr.c_str ()))
		{
			if (mode != OpenRead)
			{
				errno = EROFS;
				throw SystemException (SRC_POS, wstring (path));
			}
			FileHandle = vc_inplace_open (pathStr.c_str ());
			throw_sys_sub_if (FileHandle == -1, wstring (path));
			Path = path;
			mFileOpenFlags = FlagsNone;
			SharedHandle = false;
			FileIsOpen = true;
			return;
		}

#ifdef TC_LINUX
		int sysFlags = O_LARGEFILE;
#else
		int sysFlags = 0;
#endif

		switch (mode)
		{
		case CreateReadWrite:
			sysFlags |= O_CREAT | O_TRUNC | O_RDWR;
			break;

		case CreateWrite:
			sysFlags |= O_CREAT | O_TRUNC | O_WRONLY;
			break;

		case OpenRead:
			sysFlags |= O_RDONLY;
			break;

		case OpenWrite:
			sysFlags |= O_WRONLY;
			break;

		case OpenReadWrite:
			sysFlags |= O_RDWR;
			break;

		default:
			throw ParameterIncorrect (SRC_POS);
		}

		if ((flags & File::PreserveTimestamps) && path.IsFile())
		{
			struct stat statData;
			throw_sys_sub_if (stat (string (path).c_str(), &statData) == -1, wstring (path));
			AccTime = statData.st_atime;
			ModTime = statData.st_mtime;
		}

		FileHandle = open (string (path).c_str(), sysFlags, S_IRUSR | S_IWUSR);
		throw_sys_sub_if (FileHandle == -1, wstring (path));

#if 0 // File locking is disabled to avoid remote filesystem locking issues
		try
		{
			struct flock fl;
			memset (&fl, 0, sizeof (fl));
			fl.l_whence = SEEK_SET;
			fl.l_start = 0;
			fl.l_len = 0;

			switch (shareMode)
			{
			case ShareNone:
				fl.l_type = F_WRLCK;
				if (fcntl (FileHandle, F_SETLK, &fl) == -1)
					throw_sys_sub_if (errno == EAGAIN || errno == EACCES, wstring (path));
				break;

			case ShareRead:
				fl.l_type = F_RDLCK;
				if (fcntl (FileHandle, F_SETLK, &fl) == -1)
					throw_sys_sub_if (errno == EAGAIN || errno == EACCES, wstring (path));
				break;

			case ShareReadWrite:
				fl.l_type = (mode == OpenRead ? F_RDLCK : F_WRLCK);
				if (fcntl (FileHandle, F_GETLK, &fl) != -1 && fl.l_type != F_UNLCK)
				{
					errno = EAGAIN;
					throw SystemException (SRC_POS, wstring (path));
				}
				break;

			case ShareReadWriteIgnoreLock:
				break;

			default:
				throw ParameterIncorrect (SRC_POS);
			}
		}
		catch (...)
		{
			close (FileHandle);
			throw;
		}
#endif // 0

		Path = path;
		mFileOpenFlags = flags;
		FileIsOpen = true;
	}

	uint64 File::Read (const BufferPtr &buffer) const
	{
		if_debug (ValidateState());

#ifdef TC_TRACE_FILE_OPERATIONS
		TraceFileOperation (FileHandle, Path, false, buffer.Size());
#endif
		if (vc_otg_is_fd (FileHandle))
		{
			int slot = vc_otg_slot_from_fd (FileHandle);
			uint64_t pos = vc_otg_tell (slot);
			int n = vc_otg_read_at (slot, pos, buffer, buffer.Size ());
			throw_sys_sub_if (n < 0, wstring (Path));
			vc_otg_seek (slot, pos + (uint64_t) n);
			return (uint64) n;
		}
		ssize_t bytesRead = read (FileHandle, buffer, buffer.Size());
		throw_sys_sub_if (bytesRead == -1, wstring (Path));
		throw_sys_sub_if (vc_inplace_check (FileHandle) != 0, wstring (Path));

		return bytesRead;
	}

	uint64 File::ReadAt (const BufferPtr &buffer, uint64 position) const
	{
		if_debug (ValidateState());

#ifdef TC_TRACE_FILE_OPERATIONS
		TraceFileOperation (FileHandle, Path, false, buffer.Size(), position);
#endif
		if (vc_otg_is_fd (FileHandle))
		{
			int n = vc_otg_read_at (vc_otg_slot_from_fd (FileHandle), position, buffer, buffer.Size ());
			throw_sys_sub_if (n < 0, wstring (Path));
			return (uint64) n;
		}
		ssize_t bytesRead = pread (FileHandle, buffer, buffer.Size(), position);
		throw_sys_sub_if (bytesRead == -1, wstring (Path));
		throw_sys_sub_if (vc_inplace_check (FileHandle) != 0, wstring (Path));

		return bytesRead;
	}

	void File::SeekAt (uint64 position) const
	{
		if_debug (ValidateState());
		if (vc_otg_is_fd (FileHandle))
		{
			vc_otg_seek (vc_otg_slot_from_fd (FileHandle), position);
			return;
		}
		throw_sys_sub_if (lseek (FileHandle, position, SEEK_SET) == -1, wstring (Path));
	}

	void File::SeekEnd (int offset) const
	{
		if_debug (ValidateState());

		if (vc_otg_is_fd (FileHandle))
		{
			int slot = vc_otg_slot_from_fd (FileHandle);
			int64_t n = vc_otg_size (slot);
			throw_sys_sub_if (n < 0, wstring (Path));
			int64_t pos = n + offset;
			throw_sys_sub_if (pos < 0, wstring (Path));
			vc_otg_seek (slot, (uint64_t) pos);
			return;
		}

		// BSD does not support seeking to the end of a device
#ifdef TC_BSD
		if (Path.IsBlockDevice() || Path.IsCharacterDevice())
		{
			SeekAt (Length() + offset);
			return;
		}
#endif

		throw_sys_sub_if (lseek (FileHandle, offset, SEEK_END) == -1, wstring (Path));
	}

	void File::SetLength (uint64 length) const
	{
		if_debug (ValidateState());
		if (vc_otg_is_fd (FileHandle))
			throw ParameterIncorrect (SRC_POS);
		throw_sys_sub_if (ftruncate (FileHandle, length) == -1, wstring (Path));
	}

	void File::Write (const ConstBufferPtr &buffer) const
	{
		if_debug (ValidateState());

#ifdef TC_TRACE_FILE_OPERATIONS
		TraceFileOperation (FileHandle, Path, true, buffer.Size());
#endif
		if (vc_otg_is_fd (FileHandle))
		{
			int slot = vc_otg_slot_from_fd (FileHandle);
			uint64_t pos = vc_otg_tell (slot);
			int n = vc_otg_write_at (slot, pos, buffer, buffer.Size ());
			throw_sys_sub_if (n != (int) buffer.Size (), wstring (Path));
			vc_otg_seek (slot, pos + (uint64_t) n);
			return;
		}
		throw_sys_sub_if (write (FileHandle, buffer, buffer.Size()) != (ssize_t) buffer.Size(), wstring (Path));
	}

	void File::WriteAt (const ConstBufferPtr &buffer, uint64 position) const
	{
		if_debug (ValidateState());

#ifdef TC_TRACE_FILE_OPERATIONS
		TraceFileOperation (FileHandle, Path, true, buffer.Size(), position);
#endif
		if (vc_otg_is_fd (FileHandle))
		{
			int n = vc_otg_write_at (vc_otg_slot_from_fd (FileHandle), position, buffer, buffer.Size ());
			throw_sys_sub_if (n != (int) buffer.Size (), wstring (Path));
			return;
		}
		throw_sys_sub_if (pwrite (FileHandle, buffer, buffer.Size(), position) != (ssize_t) buffer.Size(), wstring (Path));
	}
}

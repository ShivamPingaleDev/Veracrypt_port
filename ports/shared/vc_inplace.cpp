/*
 Copyright (c) 2026 Shivam Mangesh Pingale. All rights reserved.

 Governed by the Apache License 2.0 the full text of which is
 contained in the file License.txt included in VeraCrypt binary and source
 code distribution packages.
*/

#include "vc_inplace.h"
#include "vc_mobile.h"

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <map>
#include <mutex>
#include <sys/stat.h>
#include <unistd.h>

namespace
{
const char kPrefix[] = "/vcport-inplace/";

struct Stamp
{
	uint64_t size;
	int64_t sec, nsec;
	bool operator== (const Stamp &o) const
	{
		return size == o.size && sec == o.sec && nsec == o.nsec;
	}
};

struct Pick
{
	int fd;
	Stamp stamp;
};

std::mutex gMu;
/* Paths handed out. The number only goes up, so an old path never reaches a
 * file picked later. */
std::map <unsigned long long, Pick> gPicks;
unsigned long long gNext = 1;
struct Use
{
	unsigned long long id;
	Stamp stamp;
	bool revoked;
};
/* Descriptors in use by open volumes. */
std::map <int, Use> gOpen;

bool stamp_of (int fd, Stamp *out)
{
	struct stat st;
	if (fstat (fd, &st) != 0)
		return false;
	if (!S_ISREG (st.st_mode))
	{
		errno = ESPIPE;
		return false;
	}
	out->size = (uint64_t) st.st_size;
#ifdef __APPLE__
	out->sec = st.st_mtimespec.tv_sec;
	out->nsec = st.st_mtimespec.tv_nsec;
#else
	out->sec = st.st_mtim.tv_sec;
	out->nsec = st.st_mtim.tv_nsec;
#endif
	return true;
}

unsigned long long id_of (const char *path)
{
	if (!vc_inplace_is_path (path))
		return 0;
	const char *digits = path + sizeof (kPrefix) - 1;
	char *end = nullptr;
	if (*digits < '0' || *digits > '9')
		return 0;
	unsigned long long id = strtoull (digits, &end, 10);
	return end && *end == 0 ? id : 0;
}
}

int vc_inplace_add (int fd, char *path, size_t path_size)
{
	if (fd < 0 || !path || path_size < 64)
		return VC_ERR_ARGUMENT;
	path[0] = 0;
	const int flags = fcntl (fd, F_GETFL);
	if (flags == -1 || (flags & O_ACCMODE) != O_RDONLY)
		return VC_ERR_ARGUMENT;
	Pick p;
	if (!stamp_of (fd, &p.stamp))
		return errno == ESPIPE ? VC_ERR_UNSUPPORTED : VC_ERR_IO;
	if (p.stamp.size == 0)
		return VC_ERR_IO;
	/* The backup header is at the end. Prove the end can be read directly. */
	uint8_t last;
	const ssize_t n = pread (fd, &last, 1, (off_t) (p.stamp.size - 1));
	if (n != 1)
		return n < 0 && errno == ESPIPE ? VC_ERR_UNSUPPORTED : VC_ERR_IO;
	p.fd = fcntl (fd, F_DUPFD_CLOEXEC, 0);
	if (p.fd < 0)
		return VC_ERR_MEMORY;
	try
	{
		std::lock_guard <std::mutex> lock (gMu);
		const unsigned long long id = gNext++;
		gPicks[id] = p;
		snprintf (path, path_size, "%s%llu", kPrefix, id);
		return VC_OK;
	}
	catch (...)
	{
		close (p.fd);
		return VC_ERR_MEMORY;
	}
}

void vc_inplace_remove (const char *path)
{
	std::lock_guard <std::mutex> lock (gMu);
	auto it = gPicks.find (id_of (path));
	if (it == gPicks.end ())
		return;
	close (it->second.fd);
	gPicks.erase (it);
}

int vc_inplace_ready (const char *path)
{
	std::lock_guard <std::mutex> lock (gMu);
	return gPicks.count (id_of (path)) ? 1 : 0;
}

void vc_inplace_revoke (const char *path)
{
	vc_inplace_remove (path);
	std::lock_guard <std::mutex> lock (gMu);
	const unsigned long long id = id_of (path);
	for (auto &use : gOpen)
		if (id != 0 && use.second.id == id)
			use.second.revoked = true;
}

int vc_inplace_is_path (const char *path)
{
	return path && strncmp (path, kPrefix, sizeof (kPrefix) - 1) == 0;
}

int vc_inplace_open (const char *path)
{
	std::lock_guard <std::mutex> lock (gMu);
	auto it = gPicks.find (id_of (path));
	if (it == gPicks.end ())
	{
		errno = ENOENT;
		return -1;
	}
	int fd = fcntl (it->second.fd, F_DUPFD_CLOEXEC, 0);
	if (fd < 0)
		return -1;
	try
	{
		gOpen[fd] = Use { it->first, it->second.stamp, false };
	}
	catch (...)
	{
		close (fd);
		errno = ENOMEM;
		return -1;
	}
	return fd;
}

int vc_inplace_check (int fd)
{
	Stamp want;
	{
		std::lock_guard <std::mutex> lock (gMu);
		auto it = gOpen.find (fd);
		if (it == gOpen.end ())
			return 0;
		if (it->second.revoked)
		{
			errno = ENODEV;
			return -1;
		}
		want = it->second.stamp;
	}
	Stamp now;
	if (!stamp_of (fd, &now))
		return -1;
	if (now == want)
		return 0;
	errno = ESTALE;
	return -1;
}

void vc_inplace_forget (int fd)
{
	std::lock_guard <std::mutex> lock (gMu);
	gOpen.erase (fd);
}

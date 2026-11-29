/*
 * Copyright © The PHP Group and Contributors.
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Count successful reads under a fixture root in a dedicated benchmark run.
 */
#if defined(__APPLE__)
# define _DARWIN_C_SOURCE
#elif defined(__linux__)
# define _GNU_SOURCE
# include <dlfcn.h>
#endif

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static _Atomic uint_fast64_t source_bytes;

static void measure_read(int fd, ssize_t bytes)
{
	const char *root = getenv("PHP_CENSUS_MEASURE_ROOT");
	if (bytes <= 0 || !root || !*root) {
		return;
	}
	char path[PATH_MAX];
#ifdef __APPLE__
	if (fcntl(fd, F_GETPATH, path) == -1) {
		return;
	}
#else
	char descriptor[32];
	snprintf(descriptor, sizeof(descriptor), "/proc/self/fd/%d", fd);
	ssize_t length = readlink(descriptor, path, sizeof(path) - 1);
	if (length < 0 || (size_t) length == sizeof(path) - 1) {
		return;
	}
	path[length] = '\0';
#endif
	if (strncmp(path, root, strlen(root)) == 0) {
		atomic_fetch_add_explicit(&source_bytes, (uint_fast64_t) bytes, memory_order_relaxed);
	}
}

static ssize_t record_read(int fd, ssize_t bytes)
{
	int saved_errno = errno;
	measure_read(fd, bytes);
	errno = saved_errno;
	return bytes;
}

#ifdef __APPLE__
static ssize_t census_measured_read(int fd, void *buffer, size_t size)
{
	return record_read(fd, read(fd, buffer, size));
}

__attribute__((used, section("__DATA,__interpose")))
static const struct {
	const void *replacement;
	const void *original;
} read_interpose = {
	(const void *) census_measured_read, (const void *) read,
};
#else
ssize_t read(int fd, void *buffer, size_t size)
{
	typedef ssize_t (*read_fn)(int, void *, size_t);
	read_fn next = (read_fn) dlsym(RTLD_NEXT, "read");
	if (!next) {
		errno = ENOSYS;
		return -1;
	}
	return record_read(fd, next(fd, buffer, size));
}
#endif

__attribute__((destructor))
static void report_reads(void)
{
	dprintf(STDERR_FILENO, "Census fixture bytes read: %" PRIuFAST64 "\n",
		atomic_load_explicit(&source_bytes, memory_order_relaxed));
}

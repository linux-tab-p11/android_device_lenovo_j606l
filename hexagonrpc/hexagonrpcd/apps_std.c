/*
 * FastRPC operating system interface implementation
 *
 * Copyright (C) 2023 The Sensor Shell Contributors
 *
 * This file is part of sensh.
 *
 * Sensh is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#include <errno.h>
#include <fcntl.h>
#include <libhexagonrpc/error.h>
#include <limits.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "hexagonfs.h"
#include "interface/apps_std.h"
#include "iobuffer.h"
#include "listener.h"

/*
 * The sensor registry is the only place the DSP may write: its persist
 * directory maps to real files under <root>/sensors (the registry itself is
 * <root>/sensors/registry, served read-only by hexagonfs too). These files
 * get descriptors of their own, above the hexagonfs ones.
 */
#define PERSIST_REGISTRY	"/mnt/vendor/persist/sensors/registry"
#define PHYS_FD_BASE		0x10000
#define PHYS_MAX_FD		16

struct apps_std_ctx {
	int rootfd;
	int adsp_avs_cfg_dirfd;
	int adsp_library_dirfd;
	struct hexagonfs_fd *fds[HEXAGONFS_MAX_FD];
	char *writable_dir;
	int phys_fds[PHYS_MAX_FD];
};

/*
 * Resolves "." and ".." in an absolute path (lexically) and maps it into the
 * writable directory if it lies under PERSIST_REGISTRY.
 */
static int map_writable(const struct apps_std_ctx *ctx, const char *path,
			char *out, size_t out_size)
{
	char norm[PATH_MAX];
	size_t len = 0;
	const char *p = path;
	size_t plen = strlen(PERSIST_REGISTRY);

	if (ctx->writable_dir == NULL || path[0] != '/')
		return -EACCES;

	norm[0] = 0;
	while (*p) {
		const char *seg;
		size_t n;

		while (*p == '/')
			p++;
		seg = p;
		while (*p && *p != '/')
			p++;
		n = p - seg;

		if (n == 0 || (n == 1 && seg[0] == '.'))
			continue;
		if (n == 2 && seg[0] == '.' && seg[1] == '.') {
			while (len > 0 && norm[len - 1] != '/')
				len--;
			if (len > 0)
				len--;
			norm[len] = 0;
			continue;
		}
		if (len + 1 + n + 1 > sizeof(norm))
			return -ENAMETOOLONG;
		norm[len++] = '/';
		memcpy(&norm[len], seg, n);
		len += n;
		norm[len] = 0;
	}

	if (strncmp(norm, PERSIST_REGISTRY, plen) || norm[plen] != '/'
	 || norm[plen + 1] == 0)
		return -EACCES;

	if (snprintf(out, out_size, "%s/%s", ctx->writable_dir,
		     &norm[plen + 1]) >= (int) out_size)
		return -ENAMETOOLONG;

	return 0;
}

static int phys_get(const struct apps_std_ctx *ctx, uint32_t fd)
{
	if (fd < PHYS_FD_BASE || fd >= PHYS_FD_BASE + PHYS_MAX_FD)
		return -1;

	return ctx->phys_fds[fd - PHYS_FD_BASE];
}

static int phys_open(struct apps_std_ctx *ctx, const char *path, const char *mode)
{
	char phys[PATH_MAX];
	int flags, i, fd, ret;

	ret = map_writable(ctx, path, phys, sizeof(phys));
	if (ret)
		return ret;

	switch (mode[0]) {
	case 'w':
		flags = O_CREAT | O_TRUNC;
		break;
	case 'a':
		flags = O_CREAT | O_APPEND;
		break;
	default:
		flags = 0;
		break;
	}
	if (strchr(mode, '+'))
		flags |= O_RDWR;
	else if (mode[0] == 'r')
		flags |= O_RDONLY;
	else
		flags |= O_WRONLY;

	for (i = 0; i < PHYS_MAX_FD; i++) {
		if (ctx->phys_fds[i] < 0)
			break;
	}
	if (i == PHYS_MAX_FD)
		return -EMFILE;

	fd = open(phys, flags | O_CLOEXEC, 0660);
	if (fd < 0)
		return -errno;

	ctx->phys_fds[i] = fd;

	return PHYS_FD_BASE + i;
}

static const int apps_std_whence_table[] = {
	SEEK_SET,
	SEEK_CUR,
	SEEK_END,
};

/*
 * This is a placeholder function used to complete any I/O operations.
 * File descriptors do not have a flush operation because their reads and
 * writes are blocking.
 */
static uint32_t apps_std_fflush(void *data,
				const struct fastrpc_io_buffer *inbufs,
				struct fastrpc_io_buffer *outbufs)
{
#ifdef HEXAGONRPC_VERBOSE
	uint32_t *fd = inbufs[0].p;

	printf("ignore fflush(%u)\n", *fd);
#endif

	memset(outbufs[0].p, 0, outbufs[0].s);

	return 0;
}

static uint32_t apps_std_fclose(void *data,
				const struct fastrpc_io_buffer *inbufs,
				struct fastrpc_io_buffer *outbufs)
{
	struct apps_std_ctx *ctx = data;
	const uint32_t *first_in = inbufs[0].p;
	int ret, pfd;

	pfd = phys_get(ctx, *first_in);
	if (pfd >= 0) {
		close(pfd);
		ctx->phys_fds[*first_in - PHYS_FD_BASE] = -1;
		return 0;
	}

	ret = hexagonfs_close(ctx->fds, *first_in);
	if (ret) {
		fprintf(stderr, "Could not close: %s\n", strerror(-ret));
		return AEE_EFAILED;
	}

#ifdef HEXAGONRPC_VERBOSE
	printf("close(%u)\n", *first_in);
#endif

	return 0;
}

static uint32_t apps_std_fread(void *data,
			       const struct fastrpc_io_buffer *inbufs,
			       struct fastrpc_io_buffer *outbufs)
{
	struct apps_std_ctx *ctx = data;
	const struct {
		uint32_t fd;
		uint32_t buf_size;
	} *first_in = inbufs[0].p;
	struct {
		uint32_t written;
		uint32_t is_eof;
	} *first_out = outbufs[0].p;
	ssize_t ret;
	int pfd;

	pfd = phys_get(ctx, first_in->fd);
	if (pfd >= 0) {
		ret = read(pfd, outbufs[1].p, first_in->buf_size);
		if (ret < 0)
			ret = -errno;
	} else {
		ret = hexagonfs_read(ctx->fds, first_in->fd,
				     first_in->buf_size, outbufs[1].p);
	}
	if (ret < 0) {
		fprintf(stderr, "Could not read file: %s\n", strerror(-ret));
		return AEE_EFAILED;
	}

#ifdef HEXAGONRPC_VERBOSE
	printf("read(%u, %u) -> %ld\n", first_in->fd,
					first_in->buf_size,
					ret);
#endif

	first_out->written = ret;
	first_out->is_eof = first_out->written < first_in->buf_size;

	return 0;
}

static uint32_t apps_std_fseek(void *data,
			       const struct fastrpc_io_buffer *inbufs,
			       struct fastrpc_io_buffer *outbufs)
{
	struct apps_std_ctx *ctx = data;
	const struct {
		uint32_t fd;
		uint32_t pos;
		uint32_t whence;
	} *first_in = inbufs[0].p;
	int ret;
	int whence;
	int pfd;

	if (first_in->whence > 2)
		return AEE_EBADPARM;

	whence = apps_std_whence_table[first_in->whence];

	pfd = phys_get(ctx, first_in->fd);
	if (pfd >= 0)
		ret = lseek(pfd, (int32_t) first_in->pos, whence) < 0 ? -errno : 0;
	else
		ret = hexagonfs_lseek(ctx->fds, first_in->fd, first_in->pos, whence);
	if (ret) {
		fprintf(stderr, "Could not seek stream: %s\n", strerror(-ret));
		return AEE_EFAILED;
	}

#ifdef HEXAGONRPC_VERBOSE
	printf("lseek(%u, %d, %d)\n", first_in->fd,
				      first_in->pos,
				      first_in->whence);
#endif

	return 0;
}

static uint32_t apps_std_fopen_with_env(void *data,
					const struct fastrpc_io_buffer *inbufs,
					struct fastrpc_io_buffer *outbufs)
{
	struct apps_std_ctx *ctx = data;
	uint32_t *out = outbufs[0].p;
	char rw_mode;
	int dirfd, fd;

	// The name and environment variable must also be NULL-terminated
	if (((const char *) inbufs[1].p)[inbufs[1].s - 1] != 0
	 || ((const char *) inbufs[3].p)[inbufs[3].s - 1] != 0
	 || ((const char *) inbufs[4].p)[inbufs[4].s - 1] != 0)
		return AEE_EBADPARM;

	rw_mode = ((const char *) inbufs[4].p)[0];
	if (rw_mode == 'w' || rw_mode == 'a'
	 || strchr((const char *) inbufs[4].p, '+')) {
		fd = phys_open(ctx, inbufs[3].p, inbufs[4].p);
		if (fd < 0) {
			fprintf(stderr, "Could not open %s for writing: %s\n",
					(const char *) inbufs[3].p,
					strerror(-fd));
			return AEE_EUNSUPPORTED;
		}
		*out = fd;
		return 0;
	}

	if (!strcmp(inbufs[1].p, "ADSP_LIBRARY_PATH")) {
		dirfd = ctx->adsp_library_dirfd;
	} else if (!strcmp(inbufs[1].p, "ADSP_AVS_CFG_PATH")) {
		dirfd = ctx->adsp_avs_cfg_dirfd;
	} else {
		fprintf(stderr, "Unknown search directory %s\n",
				(const char *) inbufs[1].p);
		return AEE_EBADPARM;
	}

	if (dirfd < 0) {
		fprintf(stderr, "Could not open virtual %s: %s\n",
				(const char *) inbufs[1].p, strerror(-dirfd));
		return AEE_EFAILED;
	}

	fd = hexagonfs_openat(ctx->fds, ctx->rootfd, dirfd, inbufs[3].p);
	if (fd < 0) {
		// Files the DSP wrote next to the registry
		int pfd = phys_open(ctx, inbufs[3].p, "r");

		if (pfd >= 0) {
			*out = pfd;
			return 0;
		}
	}
	if (fd < 0) {
		fprintf(stderr, "Could not open %s: %s\n",
				(const char *) inbufs[3].p,
				strerror(errno));
		return AEE_EFAILED;
	}

#ifdef HEXAGONRPC_VERBOSE
	printf("openat($%s, %s, %c) -> %d\n", (const char *) inbufs[1].p,
					      (const char *) inbufs[3].p,
					      rw_mode,
					      fd);
#endif

	*out = fd;

	return 0;
}

static uint32_t apps_std_opendir(void *data,
				 const struct fastrpc_io_buffer *inbufs,
				 struct fastrpc_io_buffer *outbufs)
{
	struct apps_std_ctx *ctx = data;
	uint64_t *dir_out = outbufs[0].p;
	int ret;

	// The name must be NULL-terminated
	if (((const char *) inbufs[1].p)[inbufs[1].s - 1] != 0)
		return AEE_EBADPARM;

	ret = hexagonfs_openat(ctx->fds, ctx->rootfd, ctx->rootfd, inbufs[1].p);
	if (ret < 0) {
		fprintf(stderr, "Could not open %s: %s\n",
				(const char *) inbufs[1].p,
				strerror(-ret));
		return AEE_EFAILED;
	}

#ifdef HEXAGONRPC_VERBOSE
	printf("opendir(%s) -> %d\n", (const char *) inbufs[1].p, ret);
#endif

	*dir_out = ret;

	return 0;
}

static uint32_t apps_std_closedir(void *data,
				  const struct fastrpc_io_buffer *inbufs,
				  struct fastrpc_io_buffer *outbufs)
{
	struct apps_std_ctx *ctx = data;
	const uint64_t *dir = inbufs[0].p;
	int ret;

	ret = hexagonfs_close(ctx->fds, *dir);
	if (ret)
		return AEE_EFAILED;

#ifdef HEXAGONRPC_VERBOSE
	printf("closedir(%ld)\n", *dir);
#endif

	return 0;
}

static uint32_t apps_std_readdir(void *data,
				 const struct fastrpc_io_buffer *inbufs,
				 struct fastrpc_io_buffer *outbufs)
{
	struct apps_std_ctx *ctx = data;
	const uint64_t *dir = inbufs[0].p;
	struct {
		uint32_t inode;
		char name[255];
		uint32_t is_eof;
	} *first_out = outbufs[0].p;
	int ret;

	ret = hexagonfs_readdir(ctx->fds, *dir, 255, first_out->name);
	if (ret < 0) {
		fprintf(stderr, "Could not read from directory: %s\n",
				strerror(-ret));
		return AEE_EFAILED;
	}

#ifdef HEXAGONRPC_VERBOSE
	printf("readdir(%ld) -> %s\n", *dir, first_out->name);
#endif

	first_out->inode = 0;
	first_out->is_eof = (*first_out->name == '\0');

	return 0;
}

static uint32_t apps_std_stat(void *data,
			      const struct fastrpc_io_buffer *inbufs,
			      struct fastrpc_io_buffer *outbufs)
{
	struct apps_std_ctx *ctx = data;
	struct {
		uint64_t tsz; // Unknown purpose
		uint64_t dev;
		uint64_t ino;
		uint32_t mode;
		uint32_t nlink;
		uint64_t rdev;
		uint64_t size;
		int64_t atime;
		int64_t atimensec;
		int64_t mtime;
		int64_t mtimensec;
		int64_t ctime;
		int64_t ctimensec;
	} *first_out = outbufs[0].p;
	const char *pathname = inbufs[1].p;
	struct stat stats;
	int fd, ret;

	if (((const char *) inbufs[1].p)[inbufs[1].s - 1] != 0)
		return AEE_EBADPARM;

	fd = hexagonfs_openat(ctx->fds, ctx->rootfd, ctx->adsp_library_dirfd, pathname);
	if (fd < 0) {
		char phys[PATH_MAX];

		if (map_writable(ctx, pathname, phys, sizeof(phys)) == 0
		 && stat(phys, &stats) == 0)
			goto fill;

		fprintf(stderr, "Could not open %s: %s\n",
				pathname, strerror(-fd));
		return AEE_EFAILED;
	}

	ret = hexagonfs_fstat(ctx->fds, fd, &stats);
	if (ret) {
		fprintf(stderr, "Could not stat %s: %s\n",
				pathname, strerror(-fd));
		return AEE_EFAILED;
	}

	hexagonfs_close(ctx->fds, fd);

fill:

#ifdef HEXAGONRPC_VERBOSE
	printf("stat(%s)\n", pathname);
#endif

	first_out->tsz = 0;

	first_out->dev = stats.st_dev;
	first_out->ino = stats.st_ino;
	first_out->mode = stats.st_mode;
	first_out->nlink = stats.st_nlink;
	first_out->rdev = stats.st_rdev;
	first_out->size = stats.st_size;
	first_out->atime = (int64_t) stats.st_atim.tv_sec;
	first_out->atimensec = (int64_t) stats.st_atim.tv_nsec;
	first_out->mtime = (int64_t) stats.st_mtim.tv_sec;
	first_out->mtimensec = (int64_t) stats.st_mtim.tv_nsec;
	first_out->ctime = (int64_t) stats.st_ctim.tv_nsec;
	first_out->ctimensec = (int64_t) stats.st_ctim.tv_nsec;

	return 0;
}

struct fastrpc_interface *fastrpc_apps_std_init(struct hexagonfs_dirent *root,
					      const char *writable_dir)
{
	struct fastrpc_interface *iface;
	struct apps_std_ctx *ctx;

	iface = malloc(sizeof(struct fastrpc_interface));
	if (iface == NULL)
		return NULL;

	ctx = calloc(1, sizeof(struct apps_std_ctx));
	if (ctx == NULL)
		goto err_free_iface;

	memcpy(iface, &apps_std_interface, sizeof(struct fastrpc_interface));

	for (int i = 0; i < PHYS_MAX_FD; i++)
		ctx->phys_fds[i] = -1;
	ctx->writable_dir = writable_dir ? strdup(writable_dir) : NULL;

	ctx->rootfd = hexagonfs_open_root(ctx->fds, root);
	if (ctx->rootfd < 0)
		goto err_free_ctx;

	ctx->adsp_avs_cfg_dirfd = hexagonfs_openat(ctx->fds,
						   ctx->rootfd,
						   ctx->rootfd,
						   "/vendor/etc/acdbdata/");
	ctx->adsp_library_dirfd = hexagonfs_openat(ctx->fds,
						   ctx->rootfd,
						   ctx->rootfd,
						   "/usr/lib/qcom/adsp/");

	iface->data = ctx;

	return iface;

err_free_ctx:
	free(ctx);
err_free_iface:
	free(iface);

	return NULL;
}

void fastrpc_apps_std_deinit(struct fastrpc_interface *iface)
{
	struct apps_std_ctx *ctx = iface->data;
	int i;

	for (i = 0; i < HEXAGONFS_MAX_FD; i++) {
		if (ctx->fds[i] != NULL)
			hexagonfs_close(ctx->fds, i);
	}

	for (i = 0; i < PHYS_MAX_FD; i++) {
		if (ctx->phys_fds[i] >= 0)
			close(ctx->phys_fds[i]);
	}
	free(ctx->writable_dir);

	free(iface->data);
	free(iface);
}

static uint32_t apps_std_fwrite(void *data,
				const struct fastrpc_io_buffer *inbufs,
				struct fastrpc_io_buffer *outbufs)
{
	struct apps_std_ctx *ctx = data;
	const struct {
		uint32_t fd;
		uint32_t buf_size;
	} *first_in = inbufs[0].p;
	struct {
		uint32_t written;
		uint32_t is_eof;
	} *first_out = outbufs[0].p;
	int pfd = phys_get(ctx, first_in->fd);
	ssize_t ret;

	if (pfd < 0)
		return AEE_EBADPARM;

	ret = write(pfd, inbufs[1].p, inbufs[1].s);
	if (ret < 0) {
		fprintf(stderr, "Could not write file: %s\n", strerror(errno));
		return AEE_EFAILED;
	}

	first_out->written = ret;
	first_out->is_eof = 0;

	return 0;
}

static uint32_t apps_std_ftell(void *data,
			       const struct fastrpc_io_buffer *inbufs,
			       struct fastrpc_io_buffer *outbufs)
{
	struct apps_std_ctx *ctx = data;
	const uint32_t *fd = inbufs[0].p;
	uint32_t *pos = outbufs[0].p;
	int pfd = phys_get(ctx, *fd);
	off_t off;

	if (pfd < 0)
		return AEE_EUNSUPPORTED;

	off = lseek(pfd, 0, SEEK_CUR);
	if (off < 0)
		return AEE_EFAILED;

	*pos = off;

	return 0;
}

static uint32_t apps_std_flen(void *data,
			      const struct fastrpc_io_buffer *inbufs,
			      struct fastrpc_io_buffer *outbufs)
{
	struct apps_std_ctx *ctx = data;
	const uint32_t *fd = inbufs[0].p;
	uint64_t *len = outbufs[0].p;
	int pfd = phys_get(ctx, *fd);
	struct stat stats;
	int ret;

	if (pfd >= 0)
		ret = fstat(pfd, &stats) ? -errno : 0;
	else
		ret = hexagonfs_fstat(ctx->fds, *fd, &stats);
	if (ret)
		return AEE_EFAILED;

	*len = stats.st_size;

	return 0;
}

static uint32_t apps_std_fsync(void *data,
			       const struct fastrpc_io_buffer *inbufs,
			       struct fastrpc_io_buffer *outbufs)
{
	struct apps_std_ctx *ctx = data;
	const uint32_t *fd = inbufs[0].p;
	int pfd = phys_get(ctx, *fd);

	if (pfd >= 0 && fsync(pfd))
		return AEE_EFAILED;

	return 0;
}

static uint32_t apps_std_fremove(void *data,
				 const struct fastrpc_io_buffer *inbufs,
				 struct fastrpc_io_buffer *outbufs)
{
	struct apps_std_ctx *ctx = data;
	char phys[PATH_MAX];

	if (inbufs[1].s == 0 || ((const char *) inbufs[1].p)[inbufs[1].s - 1] != 0)
		return AEE_EBADPARM;

	if (map_writable(ctx, inbufs[1].p, phys, sizeof(phys))) {
		fprintf(stderr, "Refused to remove %s\n", (const char *) inbufs[1].p);
		return AEE_EUNSUPPORTED;
	}

	if (unlink(phys) && errno != ENOENT) {
		fprintf(stderr, "Could not remove %s: %s\n", phys, strerror(errno));
		return AEE_EFAILED;
	}

	return 0;
}

static uint32_t apps_std_ftrunc(void *data,
				const struct fastrpc_io_buffer *inbufs,
				struct fastrpc_io_buffer *outbufs)
{
	struct apps_std_ctx *ctx = data;
	const struct {
		uint32_t fd;
		uint32_t offset;
	} *first_in = inbufs[0].p;
	int pfd = phys_get(ctx, first_in->fd);

	if (pfd < 0)
		return AEE_EUNSUPPORTED;

	if (ftruncate(pfd, first_in->offset))
		return AEE_EFAILED;

	return 0;
}

static uint32_t apps_std_frename(void *data,
				 const struct fastrpc_io_buffer *inbufs,
				 struct fastrpc_io_buffer *outbufs)
{
	struct apps_std_ctx *ctx = data;
	char from[PATH_MAX], to[PATH_MAX];

	if (inbufs[1].s == 0 || ((const char *) inbufs[1].p)[inbufs[1].s - 1] != 0
	 || inbufs[2].s == 0 || ((const char *) inbufs[2].p)[inbufs[2].s - 1] != 0)
		return AEE_EBADPARM;

	if (map_writable(ctx, inbufs[1].p, from, sizeof(from))
	 || map_writable(ctx, inbufs[2].p, to, sizeof(to))) {
		fprintf(stderr, "Refused to rename %s to %s\n",
				(const char *) inbufs[1].p,
				(const char *) inbufs[2].p);
		return AEE_EUNSUPPORTED;
	}

	if (rename(from, to)) {
		fprintf(stderr, "Could not rename %s to %s: %s\n",
				from, to, strerror(errno));
		return AEE_EFAILED;
	}

	printf("Registry update: %s -> %s\n", from, to);
	fflush(stdout);

	return 0;
}

static const struct fastrpc_function_impl apps_std_procs[] = {
	{ .def = NULL, .impl = NULL, },
	{ .def = NULL, .impl = NULL, },
	{
		.def = &apps_std_fflush_def,
		.impl = apps_std_fflush,
	},
	{
		.def = &apps_std_fclose_def,
		.impl = apps_std_fclose,
	},
	{
		.def = &apps_std_fread_def,
		.impl = apps_std_fread,
	},
	{
		.def = &apps_std_fwrite_def,
		.impl = apps_std_fwrite,
	},
	{ .def = NULL, .impl = NULL, },
	{ .def = NULL, .impl = NULL, },
	{
		.def = &apps_std_ftell_def,
		.impl = apps_std_ftell,
	},
	{
		.def = &apps_std_fseek_def,
		.impl = apps_std_fseek,
	},
	{
		.def = &apps_std_flen_def,
		.impl = apps_std_flen,
	},
	{ .def = NULL, .impl = NULL, },
	{ .def = NULL, .impl = NULL, },
	{ .def = NULL, .impl = NULL, },
	{ .def = NULL, .impl = NULL, },
	{ .def = NULL, .impl = NULL, },
	{ .def = NULL, .impl = NULL, },
	{ .def = NULL, .impl = NULL, },
	{ .def = NULL, .impl = NULL, },
	{
		.def = &apps_std_fopen_with_env_def,
		.impl = apps_std_fopen_with_env,
	},
	{ .def = NULL, .impl = NULL, },
	{ .def = NULL, .impl = NULL, },
	{ .def = NULL, .impl = NULL, },
	{
		.def = &apps_std_fsync_def,
		.impl = apps_std_fsync,
	},
	{
		.def = &apps_std_fremove_def,
		.impl = apps_std_fremove,
	},
	{ .def = NULL, .impl = NULL, },
	{
		.def = &apps_std_opendir_def,
		.impl = apps_std_opendir,
	},
	{
		.def = &apps_std_closedir_def,
		.impl = apps_std_closedir,
	},
	{
		.def = &apps_std_readdir_def,
		.impl = apps_std_readdir,
	},
	{ .def = NULL, .impl = NULL, },
	{ .def = NULL, .impl = NULL, },
	{
		.def = &apps_std_stat_def,
		.impl = apps_std_stat,
	},
	{
		.def = &apps_std_ftrunc_def,
		.impl = apps_std_ftrunc,
	},
	{
		.def = &apps_std_frename_def,
		.impl = apps_std_frename,
	},
};

const struct fastrpc_interface apps_std_interface = {
	.name = "apps_std",
	.n_procs = 34,
	.procs = apps_std_procs,
};

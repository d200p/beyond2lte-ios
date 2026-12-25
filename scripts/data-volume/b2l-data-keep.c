/* SPDX-License-Identifier: MIT
 * A place kept inside the data volume (round 152): one file whose blocks lie together, for iOS's system on APFS to live
 * in them (xnu-overlay/bsd/dev/b2l_data_volume.h). The data volume knows them as that file's and gives them to nothing
 * else; nobody opens it.
 *
 *   b2l-data-keep NAME BLOCKS FROM CONTAINER
 *
 * NAME is the file to make in the volume's first folder, of BLOCKS blocks, looked for from block FROM on; CONTAINER is the
 * container's size in blocks. The container is on the phone: this program asks for what it reads and says what is to be
 * written, on its standard output, and data-volume.py answers and keeps (numbers in decimal, one line each):
 *
 *   r OFFSET LENGTH        the bytes there are expected on the standard input
 *   w OFFSET LENGTH        these bytes, which follow the line, go there
 *   f                      what was said so far must be on the flash before the rest
 *   k BLOCK BLOCKS         a run of the file, in the container; then
 *   e                      the end: nothing has been written until data-volume.py does it
 *
 * The volume is changed by the same code that writes it on the phone (xnu-overlay/bsd/miscfs/apfs, hakios').
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "apfs_fsw.h"

#define BS 4096u
#define KEPT_FLAGS 0x00028000u          /* SF_IMMUTABLE | UF_HIDDEN: not written, not renamed, not removed, not shown */

static uint64_t container;

static void
fail(const char *what, int error, const char *why)
{
	fprintf(stderr, "b2l-data-keep: %s: %d%s%s\n", what, error, why != NULL ? ": " : "", why != NULL ? why : "");
	exit(1);
}

static void
all(int f, uint8_t *in, const uint8_t *out, size_t n)
{
	while (n != 0) {
		const ssize_t did = in != NULL ? read(f, in, n) : write(f, out, n);

		if (did <= 0) {
			fail("the other end", EIO, NULL);
		}
		in = in != NULL ? in + did : NULL;
		out = out != NULL ? out + did : NULL;
		n -= (size_t)did;
	}
}

static void
say(const char *line)
{
	all(1, NULL, (const uint8_t *)line, strlen(line));
}

static int
dev_read(void *ctx, uint64_t off, void *buf, size_t len)
{
	char line[64];

	(void)ctx;
	if (off % BS != 0 || len % BS != 0 || off / BS + len / BS > container) {
		return EINVAL;
	}
	snprintf(line, sizeof(line), "r %llu %llu\n", (unsigned long long)off, (unsigned long long)len);
	say(line);
	all(0, buf, NULL, len);
	return 0;
}

static int
dev_write(void *ctx, uint64_t off, const void *buf, size_t len)
{
	char line[64];

	(void)ctx;
	if (off % BS != 0 || len % BS != 0 || off / BS + len / BS > container) {
		return EINVAL;
	}
	snprintf(line, sizeof(line), "w %llu %llu\n", (unsigned long long)off, (unsigned long long)len);
	say(line);
	all(1, NULL, buf, len);
	return 0;
}

static int
dev_flush(void *ctx)
{
	(void)ctx;
	say("f\n");
	return 0;
}

int
main(int argc, char **argv)
{
	static struct apfs_w w;
	static struct apfs_wvol v;
	struct apfs_dev dev = { .ctx = NULL, .read = dev_read, .write = dev_write, .flush = dev_flush };
	struct apfs_fs_attr a = { .mode = S_IFREG | 0400, .bsd_flags = KEPT_FLAGS };
	uint64_t blocks, id = 0, run_at = 0, run = 0;
	char line[64];
	int error;

	if (argc != 5 || (blocks = strtoull(argv[2], NULL, 10)) == 0 || (container = strtoull(argv[4], NULL, 10)) == 0) {
		fprintf(stderr, "usage: b2l-data-keep NAME BLOCKS FROM CONTAINER\n");
		return 2;
	}
	dev.size = container * BS;
	if ((error = apfs_w_open(&w, &dev)) != 0) {
		fail("the container does not open", error, w.why);
	}
	if (w.block_count != container) {
		fail("the container", EINVAL, "of another size");
	}
	if ((error = apfs_wvol_open(&w, 0, &v)) != 0) {
		fail("the volume does not open", error, w.why);
	}
	if (apfs_w_space(&w) < blocks + blocks / 64 + 4096) {
		fail("the container", ENOSPC, "too little is free");
	}
	v.now = (uint64_t)time(NULL) * 1000000000ull;
	a.btime = a.mtime = a.ctime = a.atime = v.now;
	if ((error = apfs_fs_make(&v, APFS_ROOT_DIR_INO_NUM, argv[1], strlen(argv[1]), APFS_SET_MODE | APFS_SET_OWNER | APFS_SET_GROUP |
	    APFS_SET_MTIME | APFS_SET_ATIME | APFS_SET_CTIME | APFS_SET_BTIME, &a, NULL, 0, &id)) != 0 ||
	    (error = apfs_fs_truncate(&v, id, blocks * BS)) != 0) {
		fail(argv[1], error, w.why);
	}
	w.hint = strtoull(argv[3], NULL, 10);
	for (uint64_t b = 0; b < blocks;) {
		uint64_t p = 0, got = 0;

		if ((error = apfs_fs_map(&v, id, b, blocks - b, true, &p, &got)) != 0) {
			fail("its blocks", error, w.why);
		}
		if (run != 0 && run_at + run == p) {
			run += got;
		} else {
			if (run != 0) {
				snprintf(line, sizeof(line), "k %llu %llu\n", (unsigned long long)run_at, (unsigned long long)run);
				say(line);
			}
			run_at = p;
			run = got;
		}
		b += got;
	}
	/* Last: what makes it one nobody writes to, and its times */
	if ((error = apfs_fs_setattr(&v, id, APFS_SET_FLAGS | APFS_SET_MTIME | APFS_SET_CTIME, &a)) != 0 ||
	    (error = apfs_wvol_flush(&v)) != 0 || (error = apfs_w_commit(&w)) != 0) {
		fail("the transaction", error, w.why);
	}
	snprintf(line, sizeof(line), "k %llu %llu\n", (unsigned long long)run_at, (unsigned long long)run);
	say(line);
	say("e\n");
	apfs_wvol_close(&v);
	apfs_w_close(&w);
	return 0;
}

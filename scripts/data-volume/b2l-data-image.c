/* SPDX-License-Identifier: MIT
 * iOS's data as an APFS volume, made on the computer (round 142), and its system (round 152).
 *
 *   b2l-data-image [-c COPIES] TREE CONTENT PACK MAP BLOCKS
 *
 * TREE is the list of what the volume is to hold, as data-volume.py writes it from the HFS root; CONTENT is the file
 * the bytes of its files are in, at the places TREE names. PACK and MAP are the container: PACK its blocks one after
 * another in the order they were first written, MAP for each of its BLOCKS blocks a little-endian 32-bit number: the
 * block's place in PACK, 0xffffffff never written, 0xfffffffe written with zeroes. They hold an empty container when
 * this begins (data-volume.py's, by mkapfs.py) and the full one when it ends well.
 *
 * With -c the bytes of the files stay where they are, on the phone: TREE names their places there, the files get their
 * blocks here, and COPIES says what goes where: for each run three little-endian 64-bit numbers, the place it comes from,
 * its place in the container, its length in bytes (whole blocks, but for a file's last run). CONTENT has the rest: the
 * links' targets and the attributes.
 *
 * The volume is written by the same code that writes it on the phone (xnu-overlay/bsd/miscfs/apfs, hakios').
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "apfs_fsw.h"

#define BS         4096u
#define ABSENT     0xffffffffu
#define ZEROES     0xfffffffeu
#define COPY       (1u << 20)
#define ATTRIBUTES (APFS_SET_MODE | APFS_SET_OWNER | APFS_SET_GROUP | APFS_SET_FLAGS | \
	                 APFS_SET_MTIME | APFS_SET_ATIME | APFS_SET_CTIME | APFS_SET_BTIME)

static int pack, content, copies = -1;
static uint64_t copied;
static uint32_t *map, held;
static uint64_t blocks;

static void
fail(const char *what, int error, const char *why)
{
	fprintf(stderr, "b2l-data-image: %s: %d%s%s\n", what, error, why != NULL ? ": " : "", why != NULL ? why : "");
	exit(1);
}

static int
zeroes(const uint8_t *p)
{
	return p[0] == 0 && memcmp(p, p + 1, BS - 1) == 0;
}

static int
dev_read(void *ctx, uint64_t off, void *buf, size_t len)
{
	uint8_t *p = buf;

	(void)ctx;
	if (off % BS != 0 || len % BS != 0 || off / BS + len / BS > blocks) {
		return EINVAL;
	}
	for (uint64_t b = off / BS; len != 0; ) {
		const uint32_t at = map[b];
		size_t n = 1;

		while (n * BS < len && (at >= ZEROES ? map[b + n] >= ZEROES : map[b + n] == at + n)) {
			n++;
		}
		if (at >= ZEROES) {
			memset(p, 0, n * BS);
		} else if (pread(pack, p, n * BS, (off_t)at * BS) != (ssize_t)(n * BS)) {
			return EIO;
		}
		b += n;
		p += n * BS;
		len -= n * BS;
	}
	return 0;
}

static int
dev_write(void *ctx, uint64_t off, const void *buf, size_t len)
{
	const uint8_t *p = buf;

	(void)ctx;
	if (off % BS != 0 || len % BS != 0 || off / BS + len / BS > blocks) {
		return EINVAL;
	}
	for (uint64_t b = off / BS; len != 0; ) {
		size_t n = 0;

		/* as many new blocks as there are, in one write */
		while (n * BS < len && map[b + n] >= ZEROES && !zeroes(p + n * BS)) {
			map[b + n] = held + (uint32_t)n;
			n++;
		}
		if (n != 0) {
			if (pwrite(pack, p, n * BS, (off_t)held * BS) != (ssize_t)(n * BS)) {
				return EIO;
			}
			held += (uint32_t)n;
		} else {
			n = 1;
			if (map[b] >= ZEROES) {
				map[b] = ZEROES;
			} else if (pwrite(pack, p, BS, (off_t)map[b] * BS) != (ssize_t)BS) {
				return EIO;
			}
		}
		b += n;
		p += n * BS;
		len -= n * BS;
	}
	return 0;
}

/* ---- the list ---- */

static uint8_t *tree, *at, *end;

static const uint8_t *
take(size_t n)
{
	const uint8_t *p = at;

	if ((size_t)(end - at) < n) {
		fail("the list ends too soon", EINVAL, NULL);
	}
	at += n;
	return p;
}

static uint64_t
number(unsigned bytes)
{
	const uint8_t *p = take(bytes);
	uint64_t v = 0;

	for (unsigned i = 0; i < bytes; i++) {
		v |= (uint64_t)p[i] << (8 * i);
	}
	return v;
}

/* A name of the list, copied and ended by a zero */
static size_t
name_of(char *out, size_t room)
{
	const size_t n = (size_t)number(2);

	if (n >= room) {
		fail("a name is too long", ENAMETOOLONG, NULL);
	}
	memcpy(out, take(n), n);
	out[n] = '\0';
	return n;
}

/* The bytes the list names next: count of pieces, then each one's place in CONTENT and length. TO gets them by COPY. */
static uint64_t
bytes_of(uint64_t size, int (*to)(void *ctx, uint64_t off, const uint8_t *p, uint32_t n), void *ctx)
{
	static uint8_t buf[COPY];
	const uint32_t pieces = (uint32_t)number(4);
	uint64_t done = 0;
	uint32_t have = 0;

	for (uint32_t i = 0; i < pieces; i++) {
		uint64_t from = number(8), left = number(8);

		while (left != 0 && done + have < size) {
			uint64_t n = COPY - have;

			if (n > left) {
				n = left;
			}
			if (n > size - done - have) {
				n = size - done - have;
			}
			if (pread(content, buf + have, (size_t)n, (off_t)from) != (ssize_t)n) {
				fail("the contents end too soon", EIO, NULL);
			}
			have += (uint32_t)n;
			from += n;
			left -= n;
			if (have == COPY || done + have == size) {
				const int error = to(ctx, done, buf, have);

				if (error != 0) {
					fail("a file's bytes", error, NULL);
				}
				done += have;
				have = 0;
			}
		}
	}
	return done;
}

struct writing {
	struct apfs_wvol *v;
	uint64_t id;
};

static int
into_file(void *ctx, uint64_t off, const uint8_t *p, uint32_t n)
{
	struct writing *w = ctx;

	return apfs_fs_write(w->v, w->id, off, p, n);
}

static int
into_memory(void *ctx, uint64_t off, const uint8_t *p, uint32_t n)
{
	memcpy((uint8_t *)ctx + off, p, n);
	return 0;
}

/* ---- the volume ---- */

static struct apfs_w w;
static struct apfs_wvol v;
static uint64_t now, transactions;

/* One run of a file's bytes, for the phone to copy */
static void
copy_run(uint64_t from, uint64_t to, uint64_t bytes)
{
	static uint8_t buf[24 * 4096];
	static size_t have;
	const uint64_t n[3] = { from, to, bytes };

	for (unsigned i = 0; bytes != 0 && i < 24; i++) {
		buf[have++] = (uint8_t)(n[i / 8] >> (8 * (i % 8)));
	}
	if (have == sizeof(buf) || bytes == 0) {
		if (pwrite(copies, buf, have, (off_t)copied) != (ssize_t)have) {
			fail("the copies", EIO, NULL);
		}
		copied += have;
		have = 0;
	}
}

/* File ID of SIZE bytes: its blocks, and what goes into them (the pieces the list names next) */
static void
places_of(uint64_t id, uint64_t size)
{
	const uint32_t pieces = (uint32_t)number(4);
	uint64_t block = 0, left = size;
	int error = size != 0 ? apfs_fs_truncate(&v, id, size) : 0;

	for (uint32_t i = 0; i < pieces && error == 0; i++) {
		uint64_t from = number(8), n = number(8);

		if (from % BS != 0 || n > left || (n % BS != 0 && n != left)) {
			fail("a file's piece", EINVAL, "not of whole blocks");
		}
		left -= n;
		while (n != 0 && error == 0) {
			uint64_t to = 0, run = 0, part;

			if ((error = apfs_fs_map(&v, id, block, (n + BS - 1) / BS, true, &to, &run)) == 0) {
				part = run * BS < n ? run * BS : n;
				copy_run(from, to * BS, part);
				from += part;
				n -= part;
				block += run;
			}
		}
	}
	if (error != 0 || left != 0) {
		fail("a file's blocks", error, w.why);
	}
}

static void
begin(void)
{
	const int error = apfs_wvol_open(&w, 0, &v);

	if (error != 0) {
		fail("the volume does not open", error, w.why);
	}
	v.now = now;
}

static void
finish(void)
{
	int error = apfs_wvol_flush(&v);

	if (error == 0) {
		error = apfs_w_commit(&w);
	}
	if (error != 0) {
		fail("a transaction", error, w.why);
	}
	apfs_wvol_close(&v);
	apfs_w_trim(&w, 4096);
	transactions++;
}

int
main(int argc, char **argv)
{
	static uint64_t *made;                  /* the HFS root's number of a file or folder: the volume's */
	struct apfs_dev dev = { .ctx = NULL, .read = dev_read, .write = dev_write };
	uint64_t counts[256] = { 0 }, room, written = 0, since = 0, attributes = 0;
	struct { uint64_t id; struct apfs_fs_attr a; } *folders = NULL;
	size_t nfolders = 0, folders_room = 0;
	char name[1024], target[2048];
	int f, error;
	off_t size = 0;

	if (argc == 8 && strcmp(argv[1], "-c") == 0) {
		if ((copies = open(argv[2], O_RDWR | O_CREAT | O_TRUNC, 0600)) < 0) {
			fail(argv[2], errno, NULL);
		}
		argv += 2;
		argc -= 2;
	}
	if (argc != 6) {
		fprintf(stderr, "usage: b2l-data-image [-c COPIES] TREE CONTENT PACK MAP BLOCKS\n");
		return 2;
	}
	blocks = strtoull(argv[5], NULL, 10);
	if ((f = open(argv[1], O_RDONLY)) < 0 || (size = lseek(f, 0, SEEK_END)) < 32 ||
	    (tree = malloc((size_t)size)) == NULL) {
		fail(argv[1], errno, NULL);
	}
	for (off_t done = 0; done < size; ) {
		const size_t n = size - done > COPY ? COPY : (size_t)(size - done);

		if (pread(f, tree + done, n, done) != (ssize_t)n) {
			fail(argv[1], EIO, NULL);
		}
		done += (off_t)n;
	}
	close(f);
	at = tree;
	end = tree + size;
	if (memcmp(take(8), "B2LTREE1", 8) != 0) {
		fail(argv[1], EINVAL, "not a list");
	}
	room = number(8);                       /* one more than the greatest number the HFS root gave */
	now = number(8);
	(void)number(8);
	if (room == 0 || room > UINT32_MAX || (made = calloc((size_t)room, sizeof(made[0]))) == NULL) {
		fail("the numbers", ENOMEM, NULL);
	}
	if ((content = open(argv[2], O_RDONLY)) < 0) {
		fail(argv[2], errno, NULL);
	}
	if ((pack = open(argv[3], O_RDWR)) < 0) {
		fail(argv[3], errno, NULL);
	}
	held = (uint32_t)(lseek(pack, 0, SEEK_END) / BS);
	if (blocks == 0 || blocks >= ZEROES || (map = malloc((size_t)blocks * 4)) == NULL ||
	    (f = open(argv[4], O_RDWR)) < 0) {
		fail(argv[4], errno, NULL);
	}
	for (uint64_t b = 0; b < blocks; b += COPY / 4) {
		const size_t n = (size_t)(blocks - b > COPY / 4 ? COPY / 4 : blocks - b) * 4;

		if (pread(f, map + b, n, (off_t)b * 4) != (ssize_t)n) {
			fail(argv[4], EIO, NULL);
		}
	}
	dev.size = blocks * BS;
	if ((error = apfs_w_open(&w, &dev)) != 0) {
		fail("the container does not open", error, w.why);
	}
	begin();
	for (;;) {
		const uint8_t kind = (uint8_t)number(1);
		struct apfs_fs_attr a = { 0 };
		uint64_t parent, number_there, id = 0, bytes = 0;
		uint32_t rdev, attrs;
		size_t len;

		if (kind == 'E') {
			break;
		}
		parent = number(4);
		number_there = number(4);
		len = name_of(name, sizeof(name));
		if (number_there >= room || parent >= room || (kind != 'R' && made[parent] == 0)) {
			fail(name, EINVAL, "its folder is not there");
		}
		counts[kind]++;
		if (kind == 'H') {                      /* another name of a file made already */
			struct apfs_fs_inode was;

			if (made[number_there] == 0 || (error = apfs_fs_stat(&v, made[number_there], &was)) != 0 ||
			    (error = apfs_fs_link(&v, made[number_there], made[parent], name, len)) != 0) {
				fail(name, error, w.why);
			}
			a.ctime = was.ctime;            /* (a new name moves it) */
			if ((error = apfs_fs_setattr(&v, made[number_there], APFS_SET_CTIME, &a)) != 0) {
				fail(name, error, w.why);
			}
			goto next;
		}
		a.mode = (uint16_t)number(2);
		a.owner = (uint32_t)number(4);
		a.group = (uint32_t)number(4);
		a.bsd_flags = (uint32_t)number(4);
		rdev = (uint32_t)number(4);
		a.btime = number(8);
		a.mtime = number(8);
		a.ctime = number(8);
		a.atime = number(8);
		if (kind == 'R') {                      /* the volume's own first folder */
			id = APFS_ROOT_DIR_INO_NUM;
		} else {
			if (kind == 'L') {
				(void)name_of(target, sizeof(target));
			}
			error = apfs_fs_make(&v, made[parent], name, len, ATTRIBUTES, &a, kind == 'L' ? target : NULL, rdev, &id);
			if (error != 0) {
				fail(name, error, w.why);
			}
		}
		made[number_there] = id;
		if (kind == 'F') {
			struct writing to = { &v, id };

			bytes = number(8);
			written += bytes;
			if (copies >= 0) {
				places_of(id, bytes);
				bytes = 0;              /* (nothing of them is in the transaction) */
			} else if (bytes_of(bytes, into_file, &to) != bytes) {
				fail(name, EINVAL, "its bytes are not all there");
			}
		}
		attrs = (uint32_t)number(2);
		attributes += attrs;
		for (uint32_t i = 0; i < attrs; i++) {
			char attr[512];
			uint8_t *value;
			uint32_t n;

			(void)name_of(attr, sizeof(attr));
			n = (uint32_t)number(4);
			if ((value = malloc((size_t)n + 1)) == NULL) {
				fail(attr, ENOMEM, NULL);
			}
			if (number(1) != 0) {
				if (bytes_of(n, into_memory, value) != n) {
					fail(attr, EINVAL, "its bytes are not all there");
				}
			} else {
				memcpy(value, take(n), n);
			}
			if ((error = apfs_fs_setxattr(&v, id, attr, value, n, 0)) != 0) {
				fail(attr, error, w.why);
			}
			bytes += n;
			free(value);
		}
		/* Last: writing a file's bytes and attributes moved its times. A folder's move with every name in it. */
		if (kind == 'D' || kind == 'R') {
			if (nfolders == folders_room) {
				folders_room = folders_room != 0 ? 2 * folders_room : 4096;
				if ((folders = realloc(folders, folders_room * sizeof(folders[0]))) == NULL) {
					fail(name, ENOMEM, NULL);
				}
			}
			folders[nfolders].id = id;
			folders[nfolders++].a = a;
		} else if ((error = apfs_fs_setattr(&v, id, ATTRIBUTES, &a)) != 0) {
			fail(name, error, w.why);
		}
next:
		since += 1 + bytes / 65536;
		if (since > 4000 || apfs_w_queues_full(&w)) {
			finish();
			begin();
			since = 0;
		}
	}
	for (size_t i = 0; i < nfolders; i++) {
		if ((error = apfs_fs_setattr(&v, folders[i].id, ATTRIBUTES, &folders[i].a)) != 0) {
			fail("a folder's attributes", error, w.why);
		}
		if (i % 4000 == 3999 || apfs_w_queues_full(&w)) {
			finish();
			begin();
		}
	}
	if (at != end) {
		fail("the list goes on after its end", EINVAL, NULL);
	}
	finish();
	apfs_w_close(&w);
	if (copies >= 0) {
		copy_run(0, 0, 0);
		close(copies);
	}
	for (uint64_t b = 0; b < blocks; b += COPY / 4) {
		const size_t n = (size_t)(blocks - b > COPY / 4 ? COPY / 4 : blocks - b) * 4;

		if (pwrite(f, map + b, n, (off_t)b * 4) != (ssize_t)n) {
			fail(argv[4], EIO, NULL);
		}
	}
	close(f);
	close(pack);
	printf("b2l-data-image: %llu folders, %llu files (%llu bytes), %llu links, %llu further names, %llu others, "
	    "%llu attributes; %llu transactions, %u blocks of the container written\n",
	    (unsigned long long)(counts['D'] + counts['R']), (unsigned long long)counts['F'], (unsigned long long)written,
	    (unsigned long long)counts['L'], (unsigned long long)counts['H'], (unsigned long long)counts['O'],
	    (unsigned long long)attributes, (unsigned long long)transactions, held);
	return 0;
}

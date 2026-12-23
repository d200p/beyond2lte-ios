/* SPDX-License-Identifier: MIT
 * A volume as large as the phone's, filled, emptied in patches and filled again (tests/test_apfs_volume.py).
 *
 *   apfs_volume_test PACK MAP BLOCKS DEFERRED
 *
 * Only the metadata is written: the files' blocks are given out and taken back, not filled. DEFERRED does the commits
 * as the kernel does (apfs_rw.c): built, then written while the next transaction goes on.
 */
#define main image_main
#include "../scripts/data-volume/b2l-data-image.c"
#undef main

static struct apfs_wiolist *writing;
static struct apfs_dev device = { .ctx = NULL, .read = dev_read, .write = dev_write };
static uint64_t least = ~0ULL, ops, most_moved;

static void
written(void)
{
	if (writing != NULL) {
		apfs_w_io_done(&w, writing, apfs_w_io_write(&device, w.bs, writing));
		writing = NULL;
	}
}

static void
commit(int deferred)
{
	if (w.nbm_dirty > most_moved) {
		most_moved = w.nbm_dirty;
	}
	written();
	finish();
	if (deferred) {
		writing = apfs_w_take_io(&w);
	}
	if (ops < least) {
		least = ops;
	}
	ops = 0;
	begin();
}

static void
after(int error, const char *what, int deferred)
{
	if (error != 0) {
		fail(what, error, w.why);
	}
	ops++;
	if (apfs_w_queues_full(&w)) {
		commit(deferred);
	}
}

static void
file(const char *name, uint64_t count, int deferred)
{
	uint64_t id, pblk, run, at_block = 0;

	after(apfs_fs_create(&v, APFS_ROOT_DIR_INO_NUM, name, 0644, &id), name, deferred);
	while (at_block < count) {
		const uint64_t want = count - at_block > 4096 ? 4096 : count - at_block;

		after(apfs_fs_map(&v, id, at_block, want, true, &pblk, &run), name, deferred);
		at_block += run;
	}
	after(apfs_fs_grow(&v, id, count * BS), name, deferred);
}

int
main(int argc, char **argv)
{
	const int deferred = argc == 5 && argv[4][0] == '1';
	char name[64];
	uint64_t chunks, begun, full;
	int f, error;

	if (argc != 5) {
		return 2;
	}
	blocks = strtoull(argv[3], NULL, 10);
	chunks = (blocks + 32767) / 32768;
	if ((pack = open(argv[1], O_RDWR)) < 0 || (f = open(argv[2], O_RDWR)) < 0 ||
	    (map = malloc((size_t)blocks * 4)) == NULL) {
		fail(argv[1], errno, NULL);
	}
	held = (uint32_t)(lseek(pack, 0, SEEK_END) / BS);
	for (uint64_t b = 0; b < blocks; b += 1u << 18) {
		const size_t n = (size_t)(blocks - b > 1u << 18 ? 1u << 18 : blocks - b) * 4;

		if (pread(f, map + b, n, (off_t)b * 4) != (ssize_t)n) {
			fail(argv[2], EIO, NULL);
		}
	}
	device.size = blocks * BS;
	if ((error = apfs_w_open(&w, &device)) != 0) {
		fail("open", error, w.why);
	}
	apfs_w_set_deferred(&w, deferred);
	begin();
	begun = apfs_w_space(&w);
	{       /* names: kept by the hash Apple's fsck_apfs works out (boot 146's round: it was 0), and only of UTF-8 */
		static const struct { const char *name; uint32_t hash; } good[] = {
			{ "cafe\xcc\x81 \xe6\x97\xa5\xe6\x9c\xac", 0x261b5e },
		};
		static const char *const bad[] = { "\xff", "\xc3", "a\xe2\x82", "\xed\xa0\x80", "\xc0\x80", "\xf4\x90\x80\x80", "\x80" };
		struct apfs_fs_attr a = { .mode = 0100644 };
		uint32_t hash = 0;
		uint64_t id = 0;

		if (!apfs_name_hash(good[0].name, strlen(good[0].name), false, &hash) || hash != good[0].hash) {
			fail("a name's hash", (int)hash, NULL);
		}
		for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
			if (apfs_name_hash(bad[i], strlen(bad[i]), false, &hash) ||
			    apfs_fs_make(&v, APFS_ROOT_DIR_INO_NUM, bad[i], strlen(bad[i]), APFS_SET_MODE, &a, NULL, 0, &id) != EILSEQ) {
				fail("a name that is not UTF-8", (int)i, NULL);
			}
		}
	}
	/* three quarters full of files of 400 MiB */
	for (uint64_t i = 0; i < begun * 3 / 4 / 102400; i++) {
		snprintf(name, sizeof(name), "large-%llu", (unsigned long long)i);
		file(name, 102400, deferred);
	}
	/* small ones, each in another chunk */
	for (uint64_t i = 0; i < 4 * chunks; i++) {
		snprintf(name, sizeof(name), "small-%llu", (unsigned long long)i);
		w.hint = (i * 7919 % chunks) * 32768 + i % 20000;
		file(name, 1 + i % 9, deferred);
	}
	full = apfs_w_space(&w);
	/* what lies all over the disk goes at once, and half of the large files */
	for (uint64_t i = 0; i < 4 * chunks; i++) {
		snprintf(name, sizeof(name), "small-%llu", (unsigned long long)i);
		after(apfs_fs_unlink(&v, APFS_ROOT_DIR_INO_NUM, name), name, deferred);
	}
	for (uint64_t i = 0; i < begun * 3 / 4 / 102400; i += 2) {
		snprintf(name, sizeof(name), "large-%llu", (unsigned long long)i);
		after(apfs_fs_unlink(&v, APFS_ROOT_DIR_INO_NUM, name), name, deferred);
	}
	/* the blocks come back, a part with each transaction */
	for (int i = 0; i < 12; i++) {
		commit(deferred);
	}
	if (apfs_w_space(&w) < full + (begun - full) / 3) {
		fail("the freed blocks did not come back", ENOSPC, NULL);
	}
	for (uint64_t i = 0; i < 40; i++) {
		snprintf(name, sizeof(name), "again-%llu", (unsigned long long)i);
		file(name, 50000 + i, deferred);
	}
	commit(deferred);
	written();
	apfs_w_set_deferred(&w, false);
	finish();
	apfs_w_close(&w);
	for (uint64_t b = 0; b < blocks; b += 1u << 18) {
		const size_t n = (size_t)(blocks - b > 1u << 18 ? 1u << 18 : blocks - b) * 4;

		if (pwrite(f, map + b, n, (off_t)b * 4) != (ssize_t)n) {
			fail(argv[2], EIO, NULL);
		}
	}
	close(f);
	close(pack);
	printf("%llu transactions, %llu chunks moved by one at the most, of %llu\n", (unsigned long long)transactions,
	    (unsigned long long)most_moved, (unsigned long long)chunks);
	return transactions > 400;
}

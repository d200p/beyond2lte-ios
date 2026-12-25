/* SPDX-License-Identifier: MIT
 * The pieces of compressed files (xnu-overlay/bsd/miscfs/apfs/apfs_unpack.c), packed by tests/test_apfs_unpack.py:
 * what comes out is what went in, and of pieces damaged on purpose nothing is read or written that is not theirs.
 *
 *   apfs_unpack_test PIECES ROUNDS : one after another KIND, SIZE, N, GOOD (32 bits each), N bytes packed, SIZE bytes plain
 */
#include "apfs_unpack.h"

/* (libdeflate's: in the driver, apfs_lib.c's) */
void *
apfs_deflate_malloc(size_t n)
{
	return malloc(n);
}

void
apfs_deflate_free(void *p)
{
	free(p);
}

static uint32_t seed = 153;

static uint32_t
rnd(uint32_t n)
{
	seed = seed * 1103515245u + 12345u;
	return (uint32_t)(((uint64_t)(seed >> 1) * n) >> 31);
}

#define EDGE 64

int
main(int argc, char **argv)
{
	FILE *f = argc == 3 ? fopen(argv[1], "rb") : NULL;
	uint32_t h[4], pieces = 0, damaged = 0, taken = 0;

	if (f == NULL) {
		return 2;
	}
	while (fread(h, 4, 4, f) == 4) {
		uint8_t *src = malloc(h[2] ? h[2] : 1), *plain = malloc(h[1] ? h[1] : 1), *out = malloc(h[1] + 2 * EDGE);
		int err;

		if (fread(src, 1, h[2], f) != h[2] || fread(plain, 1, h[1], f) != h[1]) {
			fprintf(stderr, "the list of pieces is cut short\n");
			return 1;
		}
		memset(out, 0xa5, h[1] + 2 * EDGE);
		err = apfs_unpack(h[0], src, h[2], out + EDGE, h[1]);
		if ((err == 0) != (h[3] != 0) || (err == 0 && memcmp(out + EDGE, plain, h[1]) != 0)) {
			fprintf(stderr, "piece %u: kind %u, %u bytes from %u: %d\n", pieces, h[0], h[1], h[2], err);
			return 1;
		}
		pieces++;
		for (int round = 0; round < atoi(argv[2]) && h[2] != 0; round++) {
			/* (some of its bytes others, or fewer of them, or more or less asked for; each in a block of its own length) */
			uint32_t n = rnd(4) ? h[2] : rnd(h[2]) + 1, size = rnd(4) || h[1] == 0 ? h[1] : rnd(h[1]) + 1;
			uint8_t *bad = malloc(n);

			memcpy(bad, src, n);
			for (uint32_t i = rnd(6); i-- > 0;) {
				bad[rnd(rnd(2) ? n : n < 64 ? n : 64)] = (uint8_t)rnd(256);
			}
			taken += apfs_unpack(rnd(8) ? h[0] : rnd(16), bad, n, out + EDGE, size) == 0;
			damaged++;
			free(bad);
			for (uint32_t i = 0; i < EDGE; i++) {
				if (out[i] != 0xa5 || out[EDGE + h[1] + i] != 0xa5) {
					fprintf(stderr, "piece %u, damaged: bytes written that are not its own\n", pieces);
					return 1;
				}
			}
		}
		free(src);
		free(plain);
		free(out);
	}
	fclose(f);
	printf("%u pieces unpacked, %u damaged ones (%u gave something)\n", pieces, damaged, taken);
	return 0;
}

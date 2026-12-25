/* SPDX-License-Identifier: MIT
 * Runs of a partition copied to other places of it, on the phone (round 152): the system's files, from the HFS+ root to
 * the APFS volume b2l-data-image made for them. Twenty gigabytes that would take an hour each way to a computer.
 *
 *   b2l-copy copy    LIST DEVICE LO HI [SOURCE]
 *   b2l-copy compare LIST DEVICE LO HI [SOURCE]
 *   b2l-copy gather  LIST DEVICE LO HI
 *
 * LIST is a file of three little-endian 64-bit numbers a run: from, to, bytes. From and to are of whole blocks, and so
 * are the bytes but for a file's last run, whose last block is filled up with zeroes. Everything written lies between LO
 * and HI, and nothing read does: a list that says otherwise is refused before the first byte moves. compare reads both
 * places again (the caches emptied by whoever calls it) and says at which run they differ, if they do. gather writes
 * nothing there: it sends the bytes the runs come from to its standard output, one after the other, and no words.
 * With SOURCE the bytes come from that file, not from the device.
 *
 * For the recovery, on arm64: no library, Linux system calls only.
 *   clang --target=aarch64-linux-gnu -O2 -nostdlib -ffreestanding -fno-stack-protector -static -c, then ld.lld
 */
typedef unsigned long u64;
typedef unsigned char u8;
#define BLOCK 4096ul
#define PART  (4ul << 20)
#define MOST  2000000ul                 /* runs of a list */

static u8 one[PART] __attribute__((aligned(4096))), two[PART] __attribute__((aligned(4096)));
static u64 list[3 * MOST];

static inline __attribute__((always_inline)) long
call(long n, long a, long b, long c, long d)
{
	register long x8 __asm__("x8") = n, x0 __asm__("x0") = a, x1 __asm__("x1") = b, x2 __asm__("x2") = c, x3 __asm__("x3") = d;

	__asm__ volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2), "r"(x3) : "memory", "cc");
	return x0;
}

static void
say(const char *text, u64 v, int with)
{
	char out[160];
	unsigned n = 0, k = 0;
	char digits[20];

	while (*text && n < 120) {
		out[n++] = *text++;
	}
	if (with) {
		do {
			digits[k++] = (char)('0' + v % 10);
			v /= 10;
		} while (v);
		while (k) {
			out[n++] = digits[--k];
		}
	}
	out[n++] = '\n';
	call(64, 1, (long)out, n, 0);
}

static __attribute__((noreturn)) void
end(const char *text, u64 v, int with, int code)
{
	say(text, v, with);
	for (;;) {
		call(94, code, 0, 0, 0);
	}
}

static u64
number(const char *s)
{
	u64 n = 0;
	int k = 0;

	for (; *s; s++, k++) {
		if (*s < '0' || *s > '9' || k > 17) {
			end("not a number", 0, 0, 2);
		}
		n = n * 10 + (u64)(*s - '0');
	}
	return n;
}

/* All of N bytes at AT, or the end */
static void
transfer(int f, u8 *p, u64 at, u64 n, int out)
{
	while (n) {
		const long did = call(out ? 68 : 67, f, (long)p, (long)n, (long)at);    /* pwrite64, pread64 */

		if (did <= 0) {
			end(out ? "not written at " : "not read at ", at, 1, 4);
		}
		p += did;
		at += (u64)did;
		n -= (u64)did;
	}
}

static int
same(const u8 *a, const u8 *b, u64 n)
{
	const u64 *x = (const u64 *)(const void *)a, *y = (const u64 *)(const void *)b;
	u64 k = 0;

	for (; k + 8 <= n; k += 8) {
		if (*x++ != *y++) {
			return 0;
		}
	}
	for (; k < n; k++) {
		if (a[k] != b[k]) {
			return 0;
		}
	}
	return 1;
}

__attribute__((used)) static void
run(long *sp)
{
	char **v = (char **)(sp + 1);
	u64 lo, hi, runs = 0, bytes = 0, wrong = 0;
	long f, d, s, got, have = 0;
	int copy, gather;

	if ((sp[0] != 6 && sp[0] != 7) || !((gather = v[1][0] == 'g') || (v[1][0] == 'c' && v[1][1] == 'o' && (v[1][2] == 'p' || v[1][2] == 'm')))) {
		end("usage: b2l-copy copy|compare|gather LIST DEVICE LO HI [SOURCE]", 0, 0, 2);
	}
	copy = !gather && v[1][2] == 'p';
	lo = number(v[4]);
	hi = number(v[5]);
	if ((f = call(56, -100, (long)v[2], 0, 0)) < 0) {
		end("no list", 0, 0, 3);
	}
	while ((got = call(63, f, (long)((u8 *)list + have), (long)(sizeof(list) - (u64)have), 0)) > 0) {
		have += got;
	}
	if (got < 0 || have == 0 || have % 24 || (u64)have == sizeof(list)) {
		end("the list is not one", 0, 0, 3);
	}
	runs = (u64)have / 24;
	for (u64 i = 0; i < runs; i++) {
		const u64 from = list[3 * i], to = list[3 * i + 1], n = list[3 * i + 2], all = (n + BLOCK - 1) / BLOCK * BLOCK;

		if (gather ? !n || from % BLOCK :
		    !n || (from | to | lo | hi) % BLOCK || to < lo || to >= hi || all > hi - to || (sp[0] == 6 && from < hi && from + all > lo)) {
			end("a run out of its place: ", i, 1, 5);
		}
	}
	if ((d = call(56, -100, (long)v[3], (copy ? 2 : 0) | 02000000, 0)) < 0) {
		end("no device", 0, 0, 3);
	}
	s = d;
	if (sp[0] == 7 && (s = call(56, -100, (long)v[6], 0, 0)) < 0) {
		end("no source", 0, 0, 3);
	}
	for (u64 i = 0; i < runs; i++) {
		u64 from = list[3 * i], to = list[3 * i + 1], n = list[3 * i + 2];

		while (n) {
			const u64 part = n < PART ? n : PART, all = (part + BLOCK - 1) / BLOCK * BLOCK;

			transfer((int)s, one, from, all, 0);
			if (gather) {
				for (u64 k = 0; k < part;) {
					if ((got = call(64, 1, (long)(one + k), (long)(part - k), 0)) <= 0) {
						call(94, 6, 0, 0, 0);
					}
					k += (u64)got;
				}
				from += all;
				n -= part;
				continue;
			}
			for (u64 k = part; k < all; k++) {
				one[k] = 0;
			}
			if (copy) {
				transfer((int)d, one, to, all, 1);
			} else {
				transfer((int)d, two, to, all, 0);
				if (!same(one, two, all)) {
					if (!wrong++) {
						say("first difference in run ", i, 1);
					}
				}
			}
			bytes += part;
			from += all;
			to += all;
			n -= part;
		}
	}
	if (gather) {
		call(94, 0, 0, 0, 0);
	}
	if (copy && call(82, d, 0, 0, 0)) {
		end("the flash did not keep it", 0, 0, 6);
	}
	say(copy ? "runs copied: " : "runs compared: ", runs, 1);
	say("bytes: ", bytes, 1);
	end("differences: ", wrong, 1, wrong ? 7 : 0);
}

__attribute__((naked, used, section(".text.a"))) void _start(void)
{
	__asm__("mov x0, sp\n\tb run");
}

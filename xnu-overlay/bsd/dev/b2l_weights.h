/* SPDX-License-Identifier: BSD-2-Clause
 * Round 177: the weights of iOS's neural networks, for a phone without a neural engine (docs/photos-analysis.md).
 *
 * An iPhone's image has the plan of each network and a program for Apple's engine, and for a hundred of 429 networks no weights that a
 * processor could use: iOS falls back to the processor, and finds no file. macOS has them, for it also runs without that engine. The owner takes them from
 * their own copy of macOS and sends them over the cable in one pack (scripts/weights-pack.py, scripts/usb-install.ps1).
 *
 * Here is what is done with such a pack, without the kernel: b2l_usb_send.c has the files, tests/test_weights.py runs it on made-up ones.
 * - Only a file of weights, beside the plan it belongs to, in one of the two folders of iOS's frameworks. The plan must have the length the
 *   pack names, or it is another version's.
 * - Nothing of iOS's own is ever written to or taken away: what is made here has a mark, and only what has it is touched.
 * - All of the pack is looked at before the first byte is written.
 * - A file nobody may read until it is whole. One that was not finished is begun again.
 *
 * The pack: "B2LW", 1, how many (three words); then for each: bytes of its path, bytes of its plan's name, the plan's length, its own length
 * (four words), the path, the plan's name, the bytes. A length of 0: what was put there goes away. Little endian, nothing between them.
 */
#ifndef B2L_WEIGHTS_H
#define B2L_WEIGHTS_H
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define B2L_WEIGHTS_NAME        "weights.b2lw"          /* the name it is sent under */
#define B2L_WEIGHTS_MAGIC       0x574c3242u             /* "B2LW" */
#define B2L_WEIGHTS_MOST        256u                    /* files of a pack */
#define B2L_WEIGHTS_LARGEST     (256u << 20)            /* of one of them */
#define B2L_WEIGHTS_PATH        512u                    /* a path, with its end */
#define B2L_WEIGHTS_SPARE       (512ull << 20)          /* left free on the system's volume */

/* what is at a path */
enum { B2L_WEIGHTS_NOTHING, B2L_WEIGHTS_WHOLE /* ours */, B2L_WEIGHTS_PART /* ours, not finished */, B2L_WEIGHTS_THEIRS, B2L_WEIGHTS_UNKNOWN };

struct b2l_weights_ops {
	int (*read)(uint64_t at, void *to, uint32_t n);                 /* of the pack */
	int (*look)(const char *path, uint64_t *bytes);                 /* one of the five */
	uint64_t (*room)(void);                                         /* free bytes where they go */
	int (*begin)(const char *path);                                 /* made or emptied, marked, for nobody to read */
	int (*write)(uint64_t at, const void *from, uint32_t n);
	int (*end)(bool whole);                                         /* on the disk, and then for all to read; or left as a part */
	int (*remove)(const char *path);
};

struct b2l_weights_said {
	uint32_t files, made, there, gone;
	uint64_t bytes;                 /* written */
	const char *wrong;              /* NULL: nothing */
	uint32_t at;                    /* the file it was with, from 1; 0: the pack itself */
	int error;
};

struct b2l_weights_file {
	uint32_t path_bytes, plan_bytes, plan_size, size;
};

static inline bool
b2l_weights_ends(const char *s, size_t n, const char *end)
{
	const size_t k = strlen(end);

	return n > k && memcmp(s + n - k, end, k) == 0;
}

/* May a file be put there? The path of one file of weights in iOS's frameworks, with no way out of them, and its plan's name beside it. */
static inline bool
b2l_weights_may(const char *path, uint32_t n, const char *plan, uint32_t p)
{
	static const char *const under[] = { "/System/Library/Frameworks/", "/System/Library/PrivateFrameworks/" };
	bool in = false;

	for (unsigned i = 0; i < 2; i++) {
		const size_t k = strlen(under[i]);

		in = in || (n > k && memcmp(path, under[i], k) == 0);
	}
	if (!in || !(b2l_weights_ends(path, n, ".espresso.weights") || b2l_weights_ends(path, n, ".espresso.weights_nonane"))) {
		return false;
	}
	for (uint32_t i = 0; i < n; i++) {
		if ((uint8_t)path[i] <= 0x20 || (uint8_t)path[i] >= 0x7f) {
			return false;
		}
		/* (no "//", and nothing that begins with a point: neither "." nor ".." nor what is hidden) */
		if (path[i] == '/' && (i + 1 == n || path[i + 1] == '/' || path[i + 1] == '.')) {
			return false;
		}
	}
	if (!b2l_weights_ends(plan, p, ".espresso.net") || plan[0] == '.') {
		return false;
	}
	for (uint32_t i = 0; i < p; i++) {
		if ((uint8_t)plan[i] <= 0x20 || (uint8_t)plan[i] >= 0x7f || plan[i] == '/') {
			return false;
		}
	}
	return true;
}

/* `piece' has room for `room' bytes, B2L_WEIGHTS_PATH of three at least. `bytes' is the pack's length. */
static inline struct b2l_weights_said
b2l_weights_run(const struct b2l_weights_ops *o, uint64_t bytes, uint8_t *piece, uint32_t room)
{
	struct b2l_weights_said said = { .wrong = NULL };
	char *const path = (char *)piece, *const plan = path + B2L_WEIGHTS_PATH, *const beside = plan + B2L_WEIGHTS_PATH;
	uint32_t head[3];
	uint64_t need = 0;

#define B2L_WEIGHTS_STOP(why, code) do { said.wrong = (why); said.error = (code); return said; } while (0)
	if (room < 3 * B2L_WEIGHTS_PATH || bytes < sizeof(head) || (said.error = o->read(0, head, sizeof(head))) != 0) {
		B2L_WEIGHTS_STOP("cannot be read", said.error);
	}
	if (head[0] != B2L_WEIGHTS_MAGIC || head[1] != 1 || head[2] == 0 || head[2] > B2L_WEIGHTS_MOST) {
		B2L_WEIGHTS_STOP("is no pack of weights", 0);
	}
	said.files = head[2];
	/* first all of it is looked at, and only then written */
	for (unsigned turn = 0; turn < 2; turn++) {
		uint64_t at = sizeof(head);

		for (said.at = 1; said.at <= said.files; said.at++) {
			struct b2l_weights_file f;
			uint64_t have = 0;
			int error;

			if (bytes - at < sizeof(f) || (error = o->read(at, &f, sizeof(f))) != 0) {
				B2L_WEIGHTS_STOP("ends too early", 0);
			}
			at += sizeof(f);
			if (f.path_bytes == 0 || f.path_bytes >= B2L_WEIGHTS_PATH || f.plan_bytes == 0 || f.plan_bytes >= B2L_WEIGHTS_PATH ||
			    f.size > B2L_WEIGHTS_LARGEST || bytes - at < (uint64_t)f.path_bytes + f.plan_bytes + f.size) {
				B2L_WEIGHTS_STOP("ends too early", 0);
			}
			if ((error = o->read(at, path, f.path_bytes)) != 0 || (error = o->read(at + f.path_bytes, plan, f.plan_bytes)) != 0) {
				B2L_WEIGHTS_STOP("cannot be read", error);
			}
			path[f.path_bytes] = plan[f.plan_bytes] = 0;
			at += (uint64_t)f.path_bytes + f.plan_bytes;
			if (!b2l_weights_may(path, f.path_bytes, plan, f.plan_bytes)) {
				B2L_WEIGHTS_STOP("names a place that is not for weights", 0);
			}
			if (f.size != 0) {
				uint32_t folder = f.path_bytes;         /* (it has a stroke, or it had not come here) */

				while (path[folder - 1] != '/') {
					folder--;
				}
				if (folder + f.plan_bytes >= B2L_WEIGHTS_PATH) {
					B2L_WEIGHTS_STOP("names a place that is not for weights", 0);
				}
				memcpy(beside, path, folder);
				memcpy(beside + folder, plan, f.plan_bytes + 1);
				if (o->look(beside, &have) != B2L_WEIGHTS_THEIRS || have != f.plan_size) {
					B2L_WEIGHTS_STOP("is of another version of iOS: the network's plan is not the same", 0);
				}
			}
			const int is = o->look(path, &have);

			if (is == B2L_WEIGHTS_THEIRS || is == B2L_WEIGHTS_UNKNOWN) {
				B2L_WEIGHTS_STOP("would touch a file of iOS's own", 0);
			}
			if (is == B2L_WEIGHTS_WHOLE && f.size != 0 && have == f.size) {
				said.there += turn;
				at += f.size;
				continue;
			}
			if (turn == 0) {
				need += f.size;
				at += f.size;
				continue;
			}
			if (f.size == 0) {
				if (is != B2L_WEIGHTS_NOTHING) {
					if ((error = o->remove(path)) != 0) {
						B2L_WEIGHTS_STOP("a file does not go away", error);
					}
					said.gone++;
				}
				continue;
			}
			if ((error = o->begin(path)) != 0) {
				B2L_WEIGHTS_STOP("a file cannot be made", error);
			}
			for (uint32_t done = 0, n; done < f.size && error == 0; done += n) {
				n = f.size - done < room ? f.size - done : room;        /* (the names are not needed any more) */
				if ((error = o->read(at + done, piece, n)) == 0) {
					error = o->write(done, piece, n);
				}
			}
			const int closed = o->end(error == 0);

			if (error != 0 || closed != 0) {
				B2L_WEIGHTS_STOP("a file cannot be written", error != 0 ? error : closed);
			}
			said.made++;
			said.bytes += f.size;
			at += f.size;
		}
		said.at = 0;
		if (at != bytes) {
			B2L_WEIGHTS_STOP("has more in it than it says", 0);
		}
		if (turn == 0 && need != 0 && o->room() < need + B2L_WEIGHTS_SPARE) {
			B2L_WEIGHTS_STOP("has no room on the system's volume", 0);
		}
	}
#undef B2L_WEIGHTS_STOP
	return said;
}
#endif /* B2L_WEIGHTS_H */

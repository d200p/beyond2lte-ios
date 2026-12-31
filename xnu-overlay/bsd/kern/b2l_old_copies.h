/* SPDX-License-Identifier: BSD-2-Clause
 * Our own old libraries on the system volume (round 177).
 *
 * Each build writes its libraries under names that carry their hash (b2l_userspace_seed.h, b2l_mesa_seed.h), first as
 * /usr/local/lib/.b2l-KIND-HASH, then linked as b2l-KIND-HASH.dylib: two names of one file. Nobody took the older ones away: 235 names,
 * 540 MB or, where a copy of the volume made two files of the two names, twice that. Of each kind this build's stay, and the newest others,
 * the last build's: going back to it finds its own, and an older one still writes what it lacks.
 *
 * Only a name of exactly that form is ever looked at: the known kinds, twelve hexadecimal digits, nothing before or after. The marks beside
 * them (.b2l-gpu-rest, .b2l-lens-0 ...) are none. A kind of which this build's own is not there is left alone. Ten minutes after the start, so
 * a build that does not get so far takes nothing away; some names a start. In the log once, with the count. b2l_old_copies=0: never; N: at most N a start.
 *
 * tests/test_old_copies.py runs the choice, and the walk over a made-up folder.
 */
#ifndef B2L_OLD_COPIES_H
#define B2L_OLD_COPIES_H
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define B2L_OLD_FOLDER          "/usr/local/lib"
#define B2L_OLD_TAG             12u             /* digits */
#define B2L_OLD_MOST            512u            /* names looked at */
#define B2L_OLD_A_START         48u
#define B2L_OLD_AFTER_S         600u

static const char *const b2l_old_kinds[] = { "mesa", "gpu", "bluetool", "cam", "vtenc", "ipa", "gnss", "nfc" };
#define B2L_OLD_KINDS           (sizeof(b2l_old_kinds) / sizeof(b2l_old_kinds[0]))

struct b2l_old_name {
	uint8_t kind;
	bool staging, goes;
	char tag[B2L_OLD_TAG];
	int64_t made;           /* seconds, whatever clock */
};

/* Is it one of ours? The name alone, without its folder. */
static inline bool
b2l_old_parse(const char *name, size_t length, struct b2l_old_name *out)
{
	const bool staging = length > 0 && name[0] == '.';
	const char *at = name + staging, *const end = name + length;

	if ((size_t)(end - at) < 4 || memcmp(at, "b2l-", 4) != 0) {
		return false;
	}
	at += 4;
	for (unsigned k = 0; k < B2L_OLD_KINDS; k++) {
		const size_t n = strlen(b2l_old_kinds[k]), rest = 1 + B2L_OLD_TAG + (staging ? 0 : 6);
		if ((size_t)(end - at) != n + rest || memcmp(at, b2l_old_kinds[k], n) != 0 || at[n] != '-') {
			continue;
		}
		const char *const tag = at + n + 1;
		for (unsigned i = 0; i < B2L_OLD_TAG; i++) {
			if (!((tag[i] >= '0' && tag[i] <= '9') || (tag[i] >= 'a' && tag[i] <= 'f'))) {
				return false;
			}
		}
		if (!staging && memcmp(tag + B2L_OLD_TAG, ".dylib", 6) != 0) {
			return false;
		}
		out->kind = (uint8_t)k;
		out->staging = staging;
		out->goes = false;
		out->made = 0;
		memcpy(out->tag, tag, B2L_OLD_TAG);
		return true;
	}
	return false;
}

/*
 * Which go. `mine': of each kind the tag this build has, or NULL. How many. A tag is as new as the newest of its names.
 */
static inline unsigned
b2l_old_choose(struct b2l_old_name *all, unsigned count, const char *const mine[B2L_OLD_KINDS])
{
	unsigned going = 0;

	for (unsigned k = 0; k < B2L_OLD_KINDS; k++) {
		const struct b2l_old_name *newest = NULL;
		bool there = false;
		for (unsigned i = 0; mine[k] != NULL && i < count; i++) {
			if (all[i].kind != k) {
				continue;
			}
			if (memcmp(all[i].tag, mine[k], B2L_OLD_TAG) == 0) {
				there = there || !all[i].staging;
			} else if (newest == NULL || all[i].made > newest->made) {
				newest = &all[i];
			}
		}
		for (unsigned i = 0; there && newest != NULL && i < count; i++) {
			if (all[i].kind == k && memcmp(all[i].tag, mine[k], B2L_OLD_TAG) != 0 && memcmp(all[i].tag, newest->tag, B2L_OLD_TAG) != 0) {
				all[i].goes = true;
				going++;
			}
		}
	}
	return going;
}

/* The oldest of those that go and have not gone; NULL: none. */
static inline struct b2l_old_name *
b2l_old_next(struct b2l_old_name *all, unsigned count)
{
	struct b2l_old_name *oldest = NULL;

	for (unsigned i = 0; i < count; i++) {
		if (all[i].goes && (oldest == NULL || all[i].made < oldest->made ||
		    (all[i].made == oldest->made && (all[i].kind < oldest->kind ||
		    (all[i].kind == oldest->kind && memcmp(all[i].tag, oldest->tag, B2L_OLD_TAG) < 0))))) {
			oldest = &all[i];
		}
	}
	return oldest;
}

/* Its path, whole; `to' has 80 bytes. */
static inline void
b2l_old_path(const struct b2l_old_name *n, char *to, size_t room)
{
	_Static_assert(B2L_OLD_TAG == 12, "as printed here");
	snprintf(to, room, "%s/%sb2l-%s-%.12s%s", B2L_OLD_FOLDER, n->staging ? "." : "", b2l_old_kinds[n->kind], n->tag, n->staging ? "" : ".dylib");
}

/* The hash in a path the generated headers name; NULL: it is not of that form (then its kind is left alone). */
static inline const char *
b2l_old_tag_of(const char *path)
{
	struct b2l_old_name n;
	const size_t folder = sizeof(B2L_OLD_FOLDER "/") - 1;

	if (strncmp(path, B2L_OLD_FOLDER "/", folder) != 0 || !b2l_old_parse(path + folder, strlen(path + folder), &n) || n.staging) {
		return NULL;
	}
	return path + strlen(path) - 6 - B2L_OLD_TAG;
}

#ifndef B2L_OLD_COPIES_RULES_ONLY
#include <kern/kalloc.h>
#include <kern/thread.h>
#include <mach/thread_act.h>
#include <sys/dirent.h>
#include <sys/kernel.h>
int unlink1(vfs_context_t, vnode_t, user_addr_t, enum uio_seg, int);    /* bsd/vfs/vfs_syscalls.c */

/* The folder's names that are ours. */
static unsigned
b2l_old_list(struct b2l_old_name *all, vfs_context_t ctx)
{
	const size_t room = 16384;
	char *buffer = kalloc_data(room, Z_WAITOK);
	unsigned count = 0;
	vnode_t folder = NULLVP;
	off_t from = 0;

	if (buffer == NULL) {
		return 0;
	}
	if (vnode_open(B2L_OLD_FOLDER, FREAD, 0, VNODE_LOOKUP_NOFOLLOW, &folder, ctx) != 0) {
		kfree_data(buffer, room);
		return 0;
	}
	for (unsigned turn = 0, ended = 0; turn < 64 && !ended && vnode_isdir(folder); turn++) {
		int whole = 0, entries = 0;
		uio_t uio = uio_create(1, from, UIO_SYSSPACE, UIO_READ);
		if (uio == NULL) {
			break;
		}
		uio_addiov(uio, CAST_USER_ADDR_T(buffer), room);
		const int error = VNOP_READDIR(folder, uio, 0, &whole, &entries, ctx);
		const size_t got = room - (size_t)uio_resid(uio);
		from = uio_offset(uio);
		uio_free(uio);
		if (error != 0 || got == 0) {
			break;
		}
		for (size_t at = 0; at + __offsetof(struct dirent, d_name) < got;) {
			const struct dirent *const d = (const struct dirent *)(const void *)(buffer + at);
			if (d->d_reclen < __offsetof(struct dirent, d_name) || at + d->d_reclen > got) {
				break;
			}
			if (d->d_ino != 0 && d->d_type == DT_REG && __offsetof(struct dirent, d_name) + d->d_namlen <= d->d_reclen && count < B2L_OLD_MOST &&
			    b2l_old_parse(d->d_name, d->d_namlen, &all[count])) {
				count++;
			}
			at += d->d_reclen;
		}
		ended = whole != 0;
	}
	(void)vnode_close(folder, FREAD, ctx);
	kfree_data(buffer, room);
	return count;
}

/* One file: when it was made, how large, and how many names it has. Not ours when it is not root's. */
static int
b2l_old_look(const char *path, int64_t *made, uint64_t *bytes, uint64_t *names, vfs_context_t ctx)
{
	struct vnode_attr va;
	vnode_t vp = NULLVP;
	int error = vnode_lookup(path, VNODE_LOOKUP_NOFOLLOW_ANY, &vp, ctx);

	if (error != 0) {
		return error;
	}
	VATTR_INIT(&va);
	VATTR_WANTED(&va, va_uid);
	VATTR_WANTED(&va, va_nlink);
	VATTR_WANTED(&va, va_data_size);
	VATTR_WANTED(&va, va_modify_time);
	error = vnode_isreg(vp) ? vnode_getattr(vp, &va, ctx) : EINVAL;
	vnode_put(vp);
	if (error == 0 && (!VATTR_IS_SUPPORTED(&va, va_uid) || !VATTR_IS_SUPPORTED(&va, va_nlink) || !VATTR_IS_SUPPORTED(&va, va_data_size) ||
	    !VATTR_IS_SUPPORTED(&va, va_modify_time) || va.va_uid != 0)) {
		error = EPERM;
	}
	*made = va.va_modify_time.tv_sec;
	*bytes = va.va_data_size;
	*names = va.va_nlink;
	return error;
}

static void
b2l_old_main(void *mine, wait_result_t w)
{
	(void)w;
	const vfs_context_t ctx = vfs_context_kernel();
	const char *const *const tags = (const char *const *)mine;
	const size_t size = B2L_OLD_MOST * sizeof(struct b2l_old_name);
	uint32_t most = B2L_OLD_A_START;
	unsigned gone = 0, refused = 0;
	uint64_t freed = 0;
	char path[80];

	PE_parse_boot_argn("b2l_old_copies", &most, sizeof(most));
	for (unsigned s = 0; most != 0 && s < B2L_OLD_AFTER_S; s += 60) {
		(void)tsleep(&b2l_old_main, PWAIT, "b2l_old", 60 * hz);
	}
	struct b2l_old_name *all = most != 0 && rootvnode != NULLVP && !vfs_isrdonly(vnode_mount(rootvnode)) ? kalloc_data(size, Z_WAITOK) : NULL;
	if (all != NULL) {
		const unsigned found = b2l_old_list(all, ctx);
		unsigned count = 0;
		for (unsigned i = 0; i < found; i++) {
			struct b2l_old_name n = all[i];
			uint64_t bytes = 0, names = 0;
			b2l_old_path(&n, path, sizeof(path));
			if (b2l_old_look(path, &n.made, &bytes, &names, ctx) == 0) {
				all[count++] = n;       /* (what is not root's, or cannot be looked at, is as if it were not there) */
			}
		}
		const unsigned going = b2l_old_choose(all, count, tags);
		struct b2l_old_name *n;
		while (gone + refused < most && (n = b2l_old_next(all, count)) != NULL) {
			int64_t made = 0;
			uint64_t bytes = 0, names = 0;
			n->goes = false;
			b2l_old_path(n, path, sizeof(path));
			if (b2l_old_look(path, &made, &bytes, &names, ctx) == 0 && made == n->made &&
			    unlink1(ctx, NULLVP, CAST_USER_ADDR_T(path), UIO_SYSSPACE, VNODE_REMOVE_NODELETEBUSY) == 0) {
				gone++;
				freed += names <= 1 ? bytes : 0;        /* the last name takes the file with it */
			} else {
				refused++;
			}
			(void)tsleep(&b2l_old_main, PWAIT, "b2l_old", hz);
		}
		if (going != 0) {
			printf("B2L OLD COPIES: %u names of ours in " B2L_OLD_FOLDER ", %u of builds before the last: %u gone, %llu MB free again, %u not (in use), %u at the next start\n",
			    count, going, gone, freed >> 20, refused, going - gone - refused);
		}
		kfree_data(all, size);
	}
	thread_terminate(current_thread());
}

/* Once, after the publications: `mine' stays. */
static void
b2l_old_start(const char **mine)
{
	thread_t thread;

	if (kernel_thread_start(b2l_old_main, mine, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
	}
}
#endif
#endif

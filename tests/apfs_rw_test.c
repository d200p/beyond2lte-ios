/* SPDX-License-Identifier: MIT
 * The data volume's vnode layer (xnu-overlay/bsd/miscfs/apfs/apfs_rw.c) on this computer, over a model of the kernel
 * (apfs_kernel_model.h); tests/test_apfs_rw.py builds and runs it and looks at the volume it leaves.
 *
 *   apfs_rw_test PACK MAP BLOCKS CASE [SEED [ROUNDS]]
 *
 * PACK and MAP are an empty container as data-volume.py makes it, and get the volume as the test left it. CASE is one of
 * the names at the end of this file, or "random": programs that write, truncate, rename, copy and delete in a volume that
 * is often full, with crashes between; what fsync(2) or a commit said is on the device must be there afterwards, and
 * nothing but the device's own errors may stop the volume.
 */
#include "apfs_kernel_model.h"
#define printf model_printf
#include "apfs_fsw.h"
#include "apfs_rw_body.h"               /* (apfs_rw.c less its #includes and what only a real kernel can use) */
#undef printf

/* ---- the kernel's Unicode, as far as a few letters: e with an acute accent, one character or two ---- */

int utf8_normalizeOptCaseFoldAndHash(const char *s, size_t n, bool sensitive, void (*feed)(void *, size_t, void *), void *ctx);
int utf8_normalizeOptCaseFoldAndCompare(const char *a, size_t an, const char *b, size_t bn, bool sensitive, bool *equal);

static int
decompose(const char *s, size_t n, int32_t *out, size_t *count)
{
	size_t k = 0;

	for (size_t i = 0; i < n; i++) {
		const uint8_t c = (uint8_t)s[i], d = i + 1 < n ? (uint8_t)s[i + 1] : 0;

		if (c < 0x80) {
			out[k++] = c;
		} else if (c >= 0xc2 && c < 0xe0 && (d & 0xc0) == 0x80) {
			const int32_t cp = (c & 0x1f) << 6 | (d & 0x3f);

			if (cp == 0xe9) {
				out[k++] = 'e';
				out[k++] = 0x301;
			} else {
				out[k++] = cp;
			}
			i++;
		} else {
			return EILSEQ;
		}
	}
	*count = k;
	return 0;
}

int
utf8_normalizeOptCaseFoldAndHash(const char *s, size_t n, bool sensitive, void (*feed)(void *, size_t, void *), void *ctx)
{
	int32_t u[512];
	size_t count;
	const int error = decompose(s, n, u, &count);

	(void)sensitive;
	if (error == 0) {
		feed(u, count * 4, ctx);
	}
	return error;
}

int
utf8_normalizeOptCaseFoldAndCompare(const char *a, size_t an, const char *b, size_t bn, bool sensitive, bool *equal)
{
	int32_t u[512], v[512];
	size_t uc, vc;

	(void)sensitive;
	if (decompose(a, an, u, &uc) != 0 || decompose(b, bn, v, &vc) != 0) {
		return EILSEQ;
	}
	*equal = uc == vc && memcmp(u, v, uc * 4) == 0;
	return 0;
}

/* ---- the volume ---- */

static struct mount mnt;
static struct vnode devnode;
static vnode_t root;
#define VOLUME RM(&mnt)
#define SPACE() apfs_w_space(&VOLUME->rm_w)

static int
mount_it(void)
{
	int error = apfs_rw_mount(&mnt, (devnode.io++, &devnode), "disk1s2", 0, NULL);

	if (error == 0) {
		CHECK(apfs_rw_root(&mnt, &root, NULL) == 0);
		root->use++;
	}
	return error;
}

static void
unmount_it(void)
{
	int error;

	vnode_put(root);
	if ((error = apfs_rw_unmount(&mnt, MNT_FORCE, NULL)) != 0) {
		DIE("unmounting: %d", error);
	}
}

/* The power gone: what was not flushed is there or not, memory is not */
static void
crash(void)
{
	disk_settle(false);
	for (vnode_t vp = vnodes, next; vp != NULL; vp = next) {
		struct apfs_rwnode *node = NODE(vp);

		next = vp->next;
		vp->size = 0;
		(void)ubc_setsize(vp, 0);
		free(node);
		free(vp);
	}
	vnodes = NULL;
	apfs_rw_mounts = NULL;
	rw_free(VOLUME);
	mnt.fs = NULL;
}

/* ---- what a program calls ---- */

static struct componentname
cn(const char *name, int op)
{
	return (struct componentname){ .cn_nameiop = (uint32_t)op, .cn_flags = ISLASTCN, .cn_nameptr = (char *)(uintptr_t)name,
		.cn_namelen = (int)strlen(name) };
}

static int
lookup(vnode_t dvp, const char *name, int op, vnode_t *vpp)
{
	struct componentname c = cn(name, op);
	struct vnop_lookup_args a = { .a_dvp = dvp, .a_vpp = vpp, .a_cnp = &c };

	return apfs_rw_lookup(&a);
}

static int
make(vnode_t dvp, const char *name, enum vtype type, vnode_t *vpp)
{
	struct componentname c = cn(name, CREATE);
	struct vnode_attr va;

	VATTR_INIT(&va);
	VATTR_SET(&va, va_type, type);
	VATTR_SET(&va, va_mode, 0644);
	return rw_make(dvp, vpp, &c, &va, type, NULL);
}

static vnode_t
opened(vnode_t dvp, const char *name, enum vtype type)
{
	vnode_t vp = NULLVP;
	int error = lookup(dvp, name, CREATE, &vp);

	if (error == EJUSTRETURN) {
		error = make(dvp, name, type, &vp);
	}
	if (error != 0) {
		DIE("%s: %d", name, error);
	}
	return vp;
}

static int
put_bytes(vnode_t vp, uint64_t off, const void *p, uint64_t n, int flags)
{
	struct uio u = { .p = (uint8_t *)(uintptr_t)p, .off = (int64_t)off, .resid = (int64_t)n, .write = true };
	struct vnop_write_args a = { .a_vp = vp, .a_uio = &u, .a_ioflag = flags };

	return apfs_rw_write(&a);
}

static int64_t
get_bytes(vnode_t vp, uint64_t off, void *p, uint64_t n)
{
	struct uio u = { .p = p, .off = (int64_t)off, .resid = (int64_t)n };
	struct vnop_read_args a = { .a_vp = vp, .a_uio = &u };
	const int error = apfs_rw_read(&a);

	return error != 0 ? -error : (int64_t)n - u.resid;
}

static int
set_size(vnode_t vp, uint64_t size)
{
	struct vnode_attr va;
	struct vnop_setattr_args a = { .a_vp = vp, .a_vap = &va };

	VATTR_INIT(&va);
	VATTR_SET(&va, va_data_size, size);
	return apfs_rw_setattr(&a);
}

static int
unlink_name(vnode_t dvp, const char *name)
{
	vnode_t vp;
	int error = lookup(dvp, name, 2, &vp);

	if (error == 0) {
		struct componentname c = cn(name, 2);
		struct vnop_remove_args a = { .a_dvp = dvp, .a_vp = vp, .a_cnp = &c };
		struct vnop_rmdir_args d = { .a_dvp = dvp, .a_vp = vp, .a_cnp = &c };

		error = vp->type == VDIR ? apfs_rw_rmdir(&d) : apfs_rw_remove(&a);
		vnode_put(vp);
	}
	return error;
}

/* rename(2), renamex_np(2): the names looked up again when the file system says they have moved */
static int
rename_names(vnode_t fdvp, const char *from, vnode_t tdvp, const char *to, uint32_t flags)
{
	int error = ERECYCLE;

	for (int tries = 0; error == ERECYCLE; tries++) {
		struct componentname f = cn(from, 2), t = cn(to, RENAME);
		vnode_t fvp, tvp = NULLVP;

		CHECK(tries < 4);
		if ((error = lookup(fdvp, from, 2, &fvp)) != 0) {
			return error;
		}
		error = lookup(tdvp, to, RENAME, &tvp);
		if (error == 0 && tvp == fvp) {
			/* (VFS's own answer) */
		} else if (error == 0 || error == EJUSTRETURN) {
			struct vnop_renamex_args x = { .a_fdvp = fdvp, .a_fvp = fvp, .a_fcnp = &f, .a_tdvp = tdvp, .a_tvp = tvp, .a_tcnp = &t,
				.a_flags = flags };
			struct vnop_rename_args r = { .a_fdvp = fdvp, .a_fvp = fvp, .a_fcnp = &f, .a_tdvp = tdvp, .a_tvp = tvp, .a_tcnp = &t };

			error = flags != 0 ? apfs_rw_renamex(&x) : apfs_rw_rename(&r);
		}
		if (tvp != NULLVP) {
			vnode_put(tvp);
		}
		vnode_put(fvp);
	}
	return error;
}

static int
clone_name(vnode_t fvp, vnode_t dvp, const char *name, vnode_t *vpp)
{
	struct componentname c = cn(name, CREATE);
	struct vnode_attr va;
	struct vnop_clonefile_args a = { .a_fvp = fvp, .a_dvp = dvp, .a_vpp = vpp, .a_cnp = &c, .a_vap = &va };

	VATTR_INIT(&va);
	VATTR_SET(&va, va_mode, 0644);
	return apfs_rw_clonefile(&a);
}

static int
fsync_it(vnode_t vp)
{
	struct vnop_fsync_args a = { .a_vp = vp, .a_waitfor = MNT_WAIT };

	return apfs_rw_fsync(&a);
}

static int
set_attribute(vnode_t vp, const char *name, const void *p, uint32_t n)
{
	struct uio u = { .p = (uint8_t *)(uintptr_t)p, .resid = n, .write = true };
	struct vnop_setxattr_args a = { .a_vp = vp, .a_name = name, .a_uio = &u };

	return apfs_rw_setxattr(&a);
}

static uint64_t
attribute(vnode_t vp, int which)
{
	struct vnode_attr va;
	struct vnop_getattr_args a = { .a_vp = vp, .a_vap = &va };

	VATTR_INIT(&va);
	VATTR_WANTED(&va, va_data_size);
	VATTR_WANTED(&va, va_modify_time);
	VATTR_WANTED(&va, va_data_alloc);
	CHECK(apfs_rw_getattr(&a) == 0);
	return which == 0 ? va.va_data_size : which == 1 ? (uint64_t)va.va_modify_time.tv_sec * NSEC_PER_SEC +
	       (uint64_t)va.va_modify_time.tv_nsec : va.va_data_alloc / DB;
}

static int
dirty_pages(void)
{
	int n = 0;

	for (vnode_t vp = vnodes; vp != NULL; vp = vp->next) {
		for (int c = 0; c < PAGE_CHAINS; c++) {
			for (struct page *p = vp->pages[c]; p != NULL; p = p->next) {
				n += p->dirty && p->index * PAGE_SIZE < vp->size;
			}
		}
	}
	return n;
}

/* The committer's turn, and the pageout daemon's */
static void
others(void)
{
	struct apfs_rwmount *rm = VOLUME;

	if (rm->rm_dirty && (rm->rm_commit_now || rnd(20) == 0)) {
		rm->rm_commit_now = false;
		(void)rw_commit(rm, true);
	}
	if (rnd(10) == 0) {
		privileged = true;
		lock_busy = rnd(4) == 0;
		for (vnode_t vp = vnodes; vp != NULL; vp = vp->next) {
			for (int c = 0; c < PAGE_CHAINS; c++) {
				for (struct page *p = vp->pages[c]; p != NULL; p = p->next) {
					if (p->dirty && p->index * PAGE_SIZE < vp->size && rnd(4) == 0) {
						struct vnop_pageout_args a = { .a_vp = vp, .a_pl = vp, .a_f_offset = (int64_t)(p->index * PAGE_SIZE),
							.a_size = PAGE_SIZE };

						(void)apfs_rw_pageout(&a);
					}
				}
			}
		}
		privileged = lock_busy = false;
	}
}

static uint8_t bytes[1 << 20];

/* Fills the volume with a file NAME until no more than KEEP blocks are free */
static void
fill(const char *name, uint64_t keep)
{
	vnode_t vp = opened(root, name, VREG);
	uint64_t at = attribute(vp, 0);
	int error = 0;

	CHECK(set_size(vp, at + disk_blocks * DB) == 0);
	CHECK(apfs_rw_sync(&mnt, 0, NULL) == 0);
	while (error == 0 && SPACE() > keep) {
		/* (its blocks alone: what they hold does not matter) */
		uint64_t p, run;

		rw_lock(VOLUME);
		rw_begin(VOLUME);
		error = rw_changed(VOLUME, apfs_fs_map(&VOLUME->rm_v, NODE(vp)->n_id, at / DB, MIN(SPACE() - keep, 4096ull), true, &p, &run),
		    "filling");
		rw_unlock(VOLUME);
		at += run * DB;
		if (VOLUME->rm_commit_now) {
			VOLUME->rm_commit_now = false;
			CHECK(rw_commit(VOLUME, true) == 0);
		}
	}
	if (error != 0 || (error = set_size(vp, at)) != 0) {
		DIE("filling: %d, %llu blocks free", error, (unsigned long long)SPACE());
	}
	vnode_put(vp);
	CHECK(apfs_rw_sync(&mnt, 0, NULL) == 0);
}

/* ---- the cases ---- */

#define ALIVE() CHECK(!VOLUME->rm_broken)

/* A directory moved below itself had the whole of it cut off the tree */
static void
case_cycle(void)
{
	vnode_t a = opened(root, "a", VDIR), b = opened(a, "b", VDIR), c = opened(b, "c", VDIR), d = opened(root, "d", VDIR), vp;

	CHECK(rename_names(root, "a", c, "a", 0) == EINVAL);
	CHECK(rename_names(root, "a", a, "a", 0) == EINVAL);
	CHECK(rename_names(root, "a", b, "c", VFS_RENAME_SWAP) == EINVAL);
	CHECK(rename_names(b, "c", root, "a", VFS_RENAME_SWAP) == EINVAL);
	CHECK(lookup(root, "a", 0, &vp) == 0 && vp == a);
	vnode_put(vp);
	CHECK(rename_names(b, "c", d, "c", 0) == 0);            /* (what is not below it goes where it is told) */
	CHECK(rename_names(root, "d", b, "d", 0) == 0);
	CHECK(rename_names(root, "a", c, "a", 0) == EINVAL);
	vnode_put(a), vnode_put(b), vnode_put(c), vnode_put(d);
	ALIVE();
}

static uint32_t
class_of(vnode_t vp)
{
	struct vnode_attr va;
	struct vnop_getattr_args a = { .a_vp = vp, .a_vap = &va };

	VATTR_INIT(&va);
	VATTR_WANTED(&va, va_dataprotect_class);
	CHECK(apfs_rw_getattr(&a) == 0 && ((va.supported >> Bva_dataprotect_class) & 1));
	return va.va_dataprotect_class;
}

static void
set_class(vnode_t vp, uint32_t class)
{
	struct vnode_attr va;
	struct vnop_setattr_args a = { .a_vp = vp, .a_vap = &va };

	VATTR_INIT(&va);
	VATTR_SET(&va, va_dataprotect_class, class);
	CHECK(apfs_rw_setattr(&a) == 0 && ((va.supported >> Bva_dataprotect_class) & 1));
}

/*
 * PosterBoard's store was never good: made None, copied without its class (copyfile() asks for one only where the mount has
 * MNT_CPROTECT), and the copy was C. spotlightknowledged's folder: made C, and a file made in it has to be C.
 */
static void
case_classes(void)
{
	const uint32_t none = PROTECTION_CLASS_D;
	vnode_t store = opened(root, "59", VDIR), copy = opened(root, "60", VDIR), knowledge = opened(root, "knowledge", VDIR), vp, dst;

	CHECK(class_of(root) == none && class_of(store) == none);
	set_class(store, none);
	set_class(knowledge, PROTECTION_CLASS_C);
	for (int again = 0; again < 2; again++) {
		CHECK(class_of(store) == none && class_of(copy) == none && class_of(knowledge) == PROTECTION_CLASS_C);
		vp = opened(store, "database", VREG);
		CHECK(class_of(vp) == none);
		vnode_put(vp);
		vp = opened(copy, "database", VREG);
		CHECK(class_of(vp) == none);
		vnode_put(vp);
		vp = opened(knowledge, "folder", VDIR);
		CHECK(class_of(vp) == PROTECTION_CLASS_C);
		vnode_put(vp);
		vp = opened(knowledge, "probe", VREG);
		CHECK(class_of(vp) == PROTECTION_CLASS_C);
		/* a clone has the class of what it is a clone of, not of where it is put; and a class can be changed */
		if (again == 0) {
			CHECK(clone_name(vp, store, "clone", &dst) == 0);
			CHECK(class_of(dst) == PROTECTION_CLASS_C);
			set_class(dst, none);
		} else {
			CHECK(lookup(store, "clone", 0, &dst) == 0);
		}
		CHECK(class_of(dst) == none);
		vnode_put(dst);
		vnode_put(vp);
		vnode_put(store);
		vnode_put(copy);
		vnode_put(knowledge);
		CHECK(apfs_rw_sync(&mnt, 0, NULL) == 0);
		if (again == 0) {
			crash();
			CHECK(mount_it() == 0);
			store = opened(root, "59", VDIR);
			copy = opened(root, "60", VDIR);
			knowledge = opened(root, "knowledge", VDIR);
		}
	}
	ALIVE();
}

/* A name that is not UTF-8 stopped the volume until the next start */
static void
case_names(void)
{
	vnode_t vp = opened(root, "Perche\xcc\x81.txt", VREG), again = NULLVP;

	CHECK(make(root, "\xff", VREG, &again) == EILSEQ);
	CHECK(rename_names(root, "Perche\xcc\x81.txt", root, "a\xff", 0) != 0);
	ALIVE();
	/* HFS+ kept the accent as a character of its own; a program that writes the letter as one is asking for the same file */
	CHECK(lookup(root, "Perch\xc3\xa9.txt", 0, &again) == 0 && again == vp);
	vnode_put(again);
	CHECK(make(root, "Perch\xc3\xa9.txt", VREG, &again) == EEXIST);
	CHECK(rename_names(root, "Perch\xc3\xa9.txt", root, "x", 0) == 0);
	CHECK(lookup(root, "Perche\xcc\x81.txt", 0, &again) == ENOENT);
	CHECK(rename_names(root, "x", root, "\xc3\xa9", 0) == 0);
	CHECK(unlink_name(root, "e\xcc\x81") == 0);
	vnode_put(vp);
	ALIVE();
}

/* A full volume: write(2) says so, what it took is kept, and everything can still be deleted */
static void
case_full(void)
{
	vnode_t vp = opened(root, "log", VREG), other = opened(root, "other", VREG);
	uint64_t at = 0;
	int error = 0;

	CHECK(put_bytes(other, 0, bytes, 65536, 0) == 0 && fsync_it(other) == 0);
	fill("big", 3000);
	while (error == 0) {
		memset(bytes, (int)(at / 65536 + 1), 65536);
		if ((error = put_bytes(vp, at, bytes, 65536, 0)) == 0) {
			at += 65536;
		}
	}
	CHECK(error == ENOSPC && at > 1000 * DB);
	CHECK(put_bytes(other, 5, "over", 4, 0) == 0);          /* (in blocks it has) */
	CHECK(apfs_rw_sync(&mnt, 0, NULL) == 0);
	CHECK(dirty_pages() == 0);
	ALIVE();
	for (uint64_t i = 0; i < at; i += 65536) {
		CHECK(get_bytes(vp, i, bytes, 65536) == 65536 && bytes[0] == (uint8_t)(i / 65536 + 1) && bytes[65535] == bytes[0]);
	}
	/* what a page out finds when the volume is fuller still: no room, and nothing lost */
	fill("rest", APFS_RW_RESERVE_FREE + 30);
	{
		struct page *pg;

		CHECK(set_size(other, 65536 + PAGE_SIZE) != 0);
		CHECK(page_get(other, 1, 65536, false, &pg) == 0);
		pg->dirty = pg->cluster = true;                 /* (it has its blocks: that there are few others is nothing to it) */
		CHECK(fsync_it(other) == 0 && !pg->dirty);
	}
	ALIVE();
	CHECK(unlink_name(root, "rest") == 0);
	CHECK(unlink_name(root, "log") == 0);
	CHECK(put_bytes(other, 65536, bytes, 65536, 0) == ENOSPC || SPACE() > APFS_RW_RESERVE);
	vnode_put(vp);
	CHECK(unlink_name(root, "big") == 0);
	CHECK(put_bytes(other, 65536, bytes, 65536, 0) == 0);   /* (at once: what was deleted can be used) */
	CHECK(SPACE() > disk_blocks / 2);
	vnode_put(other);
	ALIVE();
}

/* Pages a full volume has no blocks for wait in memory, fsync(2) says so, and they go out when there is room */
static void
case_late(void)
{
	vnode_t vp = opened(root, "mapped", VREG);
	struct page *pg;

	CHECK(set_size(vp, 4 * PAGE_SIZE) == 0);
	fill("big", APFS_RW_RESERVE_DATA);
	CHECK(page_get(vp, 2, 4 * PAGE_SIZE, false, &pg) == 0);
	memset(pg->data, 7, PAGE_SIZE);
	pg->dirty = pg->cluster = true;
	CHECK(apfs_rw_sync(&mnt, 0, NULL) == 0);
	CHECK(pg->dirty && SPACE() >= APFS_RW_RESERVE_FREE);
	pg->cluster = false;
	CHECK(fsync_it(vp) == ENOSPC && fsync_it(vp) == ENOSPC && pg->dirty);
	ALIVE();
	CHECK(unlink_name(root, "big") == 0);
	CHECK(fsync_it(vp) == 0 && !pg->dirty);
	vnode_put(vp);
	ALIVE();
}

/* A length APFS has no room for in an extent, a byte far away, the bytes on both sides of a hole */
static void
case_lengths(void)
{
	vnode_t vp = opened(root, "holes", VREG);
	const uint64_t far = 100ull << 30, before = SPACE();
	uint8_t b[40];

	CHECK(set_size(vp, (1ull << 56) + 4096) == EFBIG);
	CHECK(put_bytes(vp, 1ull << 56, "x", 1, 0) == EFBIG);
	CHECK(put_bytes(vp, 0, "0123456789", 10, 0) == 0);
	CHECK(put_bytes(vp, 20, "abc", 3, 0) == 0);             /* (in the same page) */
	CHECK(put_bytes(vp, far + 10, "far", 3, 0) == 0);
	CHECK(attribute(vp, 0) == far + 13);
	CHECK(fsync_it(vp) == 0);
	CHECK(before - SPACE() < 100 && attribute(vp, 2) <= 12);
	vnode_put(vp);
	unmount_it();
	CHECK(mount_it() == 0);
	vp = opened(root, "holes", VREG);
	CHECK(get_bytes(vp, 0, b, 40) == 40 && memcmp(b, "0123456789\0\0\0\0\0\0\0\0\0\0abc\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0", 40) == 0);
	CHECK(get_bytes(vp, far, b, 40) == 13 && memcmp(b, "\0\0\0\0\0\0\0\0\0\0far", 13) == 0);
	CHECK(set_size(vp, 5) == 0 && put_bytes(vp, 8, "z", 1, 0) == 0);
	CHECK(get_bytes(vp, 0, b, 40) == 9 && memcmp(b, "01234\0\0\0z", 9) == 0);
	CHECK(put_bytes(vp, 0, "end", 3, IO_APPEND) == 0 && get_bytes(vp, 0, b, 40) == 12 && memcmp(b + 8, "zend", 4) == 0);
	CHECK(put_bytes(vp, 0, "S", 1, IO_SYNC) == 0 && !VOLUME->rm_dirty && dirty_pages() == 0);
	vnode_put(vp);
	ALIVE();
}

static bool behind_commits, behind_dies;

static void
write_behind(vnode_t vp, uint64_t from, uint64_t to)
{
	for (uint64_t i = from / PAGE_SIZE; i < round_page_64(to) / PAGE_SIZE; i++) {
		struct page *pg = *page_slot(vp, i);

		if (behind_commits || rnd(2)) {
			pg->dirty = page_io(vp, pg, MAX(to, vp->size), true) != 0;
		}
	}
	if (behind_commits || rnd(8) == 0) {
		(void)rw_commit(VOLUME, false);
		power_gone = power_gone || behind_dies || (!behind_commits && rnd(4) == 0);
	}
}

/* A crash between a write's bytes and its length leaves blocks past the end: what the file grows by later reads as zeroes */
static void
case_tails(void)
{
	uint8_t *b = malloc(400000);
	vnode_t vp;

	memset(bytes, 0xaa, sizeof(bytes));
	for (int how = 0; how < 4; how++) {
		vp = opened(root, "log", VREG);
		CHECK(set_size(vp, 0) == 0 && put_bytes(vp, 0, "0123456789", 10, 0) == 0 && fsync_it(vp) == 0);
		behind = write_behind;
		behind_commits = behind_dies = true;
		CHECK(put_bytes(vp, 10, bytes, 200000, 0) == 0);
		behind = NULL;
		vnode_put(vp);
		crash();
		CHECK(mount_it() == 0);
		vp = opened(root, "log", VREG);
		CHECK(attribute(vp, 0) == 10 && attribute(vp, 2) > 40);
		if (how == 0) {
			CHECK(set_size(vp, 300000) == 0);
		} else if (how == 1) {
			CHECK(put_bytes(vp, 299999, "", 1, 0) == 0);
		} else if (how == 2) {
			CHECK(put_bytes(vp, 5000, "", 1, 0) == 0 && set_size(vp, 300000) == 0);
		} else {
			vnode_t dst;

			CHECK(clone_name(vp, root, "copy", &dst) == 0 && set_size(dst, 300000) == 0);
			vnode_put(vp);
			vp = dst;
		}
		CHECK(fsync_it(vp) == 0);
		(void)rw_commit(VOLUME, true);
		vnode_put(vp);
		vnodes_reuse(100);
		vp = opened(root, how == 3 ? "copy" : "log", VREG);
		CHECK(get_bytes(vp, 0, b, 400000) == 300000 && memcmp(b, "0123456789", 10) == 0);
		for (int i = 10; i < 300000; i++) {
			if (b[i] != 0) {
				DIE("way %d: byte %d is %#x", how, i, b[i]);
			}
		}
		vnode_put(vp);
	}
	free(b);
	ALIVE();
}

/* fsync(2) of bytes written over others, their transaction committed for somebody else meanwhile */
static void
case_flush(void)
{
	vnode_t vp = opened(root, "base", VREG);
	uint8_t b[8192];

	memset(bytes, 1, 8192);
	CHECK(put_bytes(vp, 0, bytes, 8192, 0) == 0 && fsync_it(vp) == 0);
	for (int i = 2; i < 30; i++) {
		memset(bytes, i, 8192);
		CHECK(put_bytes(vp, 0, bytes, 8192, 0) == 0);
		CHECK(rw_commit(VOLUME, false) == 0);           /* (its extents and times; its pages are still in memory) */
		CHECK(fsync_it(vp) == 0);
		vnode_put(vp);
		crash();
		CHECK(mount_it() == 0);
		vp = opened(root, "base", VREG);
		CHECK(get_bytes(vp, 0, b, 8192) == 8192 && memcmp(b, bytes, 8192) == 0);
	}
	vnode_put(vp);
}

/* The name looked up says another file by the time it is removed, or renamed over: that one is not to be lost */
static void
case_races(void)
{
	vnode_t old = opened(root, "settings", VREG), new = opened(root, "settings.new", VREG), vp, third;
	struct componentname c = cn("settings", 2), n = cn("settings.new", 2), x = cn("x", RENAME);

	CHECK(put_bytes(new, 0, "new", 3, 0) == 0);
	CHECK(rename_names(root, "settings.new", root, "settings", 0) == 0);
	{
		struct vnop_remove_args a = { .a_dvp = root, .a_vp = old, .a_cnp = &c };

		CHECK(apfs_rw_remove(&a) == ENOENT);            /* (it held the file the name had before) */
	}
	vnode_put(old);
	CHECK(lookup(root, "settings", 0, &vp) == 0 && vp == new);
	vnode_put(vp);
	/* "x" was free when RENAME_EXCL looked, and is not now */
	third = opened(root, "x", VREG);
	{
		struct vnop_renamex_args a = { .a_fdvp = root, .a_fvp = new, .a_fcnp = &c, .a_tdvp = root, .a_tvp = NULLVP, .a_tcnp = &x,
			.a_flags = VFS_RENAME_EXCL };

		CHECK(apfs_rw_renamex(&a) == ERECYCLE);
		CHECK(rename_names(root, "settings", root, "x", VFS_RENAME_EXCL) == EEXIST);
	}
	/* a source that is another file now */
	{
		struct vnop_rename_args a = { .a_fdvp = root, .a_fvp = new, .a_fcnp = &n, .a_tdvp = root, .a_tvp = third, .a_tcnp = &x };

		vp = opened(root, "settings.new", VREG);
		CHECK(apfs_rw_rename(&a) == ERECYCLE);
		vnode_put(vp);
	}
	CHECK(lookup(root, "x", 0, &vp) == 0 && vp == third);
	vnode_put(vp);
	vnode_put(third), vnode_put(new);
	ALIVE();
}

static vnode_t busy;
static bool busy_alone;

static void
while_copying(void)
{
	/* (another thread's append, or a write past the end, would get the lock if this did not have it) */
	CHECK(!busy_alone ? NODE(busy)->n_size.shared == 1 : NODE(busy)->n_size.excl == 1);
}

/* The length is one thread's at a time: two appends had both read the same end */
static void
case_appends(void)
{
	busy = opened(root, "log", VREG);
	copying = while_copying;
	busy_alone = true;
	CHECK(put_bytes(busy, 0, bytes, 100, IO_APPEND) == 0 && put_bytes(busy, 50, bytes, 100, 0) == 0);
	busy_alone = false;
	CHECK(put_bytes(busy, 50, bytes, 100, 0) == 0);
	copying = NULL;
	CHECK(attribute(busy, 0) == 150);
	vnode_put(busy);
	ALIVE();
}

/* PIECES of file NAME that touch no other */
static void
pieces(const char *name, uint64_t count)
{
	vnode_t vp = opened(root, name, VREG), gap = opened(root, "gap", VREG);

	CHECK(set_size(vp, count * DB) == 0 && set_size(gap, count * DB) == 0);
	for (uint64_t i = 0; i < count; i++) {
		uint64_t p, run;

		rw_lock(VOLUME);
		CHECK(rw_may_change(VOLUME, 2) == 0);
		rw_begin(VOLUME);
		CHECK(rw_changed(VOLUME, apfs_fs_map(&VOLUME->rm_v, NODE(vp)->n_id, i, 1, true, &p, &run), "pieces") == 0);
		rw_begin(VOLUME);
		CHECK(rw_changed(VOLUME, apfs_fs_map(&VOLUME->rm_v, NODE(gap)->n_id, i, 1, true, &p, &run), "pieces") == 0);
		rw_unlock(VOLUME);
	}
	CHECK(attribute(vp, 2) == count && attribute(gap, 2) == count);
	vnode_put(vp), vnode_put(gap);
}

/*
 * The kernel's swap file (round 152, the system's volume): its blocks are there from the first moment, and its pages go
 * out and come back whoever has the volume's lock
 */
static int
set_aside(vnode_t vp, uint64_t size, int flags, void *who)
{
	struct vnode_attr va;
	struct vnop_setattr_args a = { .a_vp = vp, .a_vap = &va, .a_context = who };

	VATTR_INIT(&va);
	VATTR_SET(&va, va_data_size, size);
	va.va_vaflags = flags;
	return apfs_rw_setattr(&a);
}

static void
case_swap(void)
{
	const uint64_t size = 64ull << 20, before = SPACE();
	vnode_t vp;
	uint64_t seen = 0;

	(void)pieces("a", 1000);                                /* (free blocks one by one, so that it is in many pieces) */
	CHECK(unlink_name(root, "gap") == 0);
	CHECK(apfs_rw_sync(&mnt, 0, NULL) == 0 && apfs_rw_sync(&mnt, 0, NULL) == 0);
	vp = opened(root, "swapfile0", VREG);
	CHECK(set_aside(vp, size, 0, NULL) == 0 && NODE(vp)->n_fixed == NULL && attribute(vp, 2) == 0);
	CHECK(set_size(vp, 0) == 0);
	CHECK(set_aside(vp, size, IO_NOZEROFILL, &vp) == 0 && NODE(vp)->n_fixed == NULL && attribute(vp, 2) == 0);
	CHECK(set_size(vp, 0) == 0);
	privileged = true;                                      /* (the thread that makes it is one of the compressor's) */
	CHECK(set_aside(vp, size, IO_NOZEROFILL, NULL) == 0);
	CHECK(NODE(vp)->n_fixed != NULL && attribute(vp, 0) == size && attribute(vp, 2) == size / DB);
	vp->swap = true;
	lock_busy = true;
	for (int write = 0; write < 2; write++) {
		for (uint64_t at = 0; at < size;) {
			daddr64_t block = -1;
			size_t run = 0;
			struct vnop_blockmap_args a = { .a_vp = vp, .a_foffset = (int64_t)at, .a_size = 256 << 10, .a_bpn = &block,
				.a_run = &run, .a_flags = write ? VNODE_WRITE : 0 };
			uint64_t p = 0, r = 0;

			CHECK(apfs_rw_blockmap(&a) == 0 && block > 0 && run != 0 && run % DB == 0);
			lock_busy = false;
			CHECK(apfs_fs_map(&VOLUME->rm_v, NODE(vp)->n_id, at / DB, 1, false, &p, &r) == 0);
			lock_busy = true;
			CHECK(p != 0 && (uint64_t)block * VOLUME->rm_devblock == p * DB);
			seen += p;
			at += run;
		}
	}
	CHECK(seen != 0);
	{
		struct vnop_pageout_args a = { .a_vp = vp, .a_pl = vp, .a_f_offset = 40 * PAGE_SIZE, .a_size = PAGE_SIZE };
		struct page *pg;

		CHECK(page_get(vp, 40, size, true, &pg) == 0);
		memset(pg->data, 0x5a, PAGE_SIZE);
		pg->dirty = true;
		CHECK(apfs_rw_pageout(&a) == 0 && !pg->dirty);  /* (another file's page would be told EAGAIN) */
	}
	privileged = lock_busy = false;
	CHECK(apfs_rw_sync(&mnt, 0, NULL) == 0);
	/* a shorter one, and none: nothing is remembered of the old places */
	CHECK(set_size(vp, 1 << 20) == 0 && NODE(vp)->n_fixed == NULL);
	CHECK(set_aside(vp, size, IO_NOZEROFILL, NULL) == 0 && NODE(vp)->n_fixed != NULL);
	vnode_put(vp);
	CHECK(unlink_name(root, "swapfile0") == 0 && unlink_name(root, "a") == 0);
	CHECK(apfs_rw_sync(&mnt, 0, NULL) == 0 && apfs_rw_sync(&mnt, 0, NULL) == 0);
	CHECK(SPACE() + 64 > before);
	/* one there is no room for is refused, and leaves nothing broken */
	vp = opened(root, "swapfile1", VREG);
	CHECK(set_aside(vp, disk_blocks * DB, IO_NOZEROFILL, NULL) == ENOSPC && NODE(vp)->n_fixed == NULL);
	vnode_put(vp);
	CHECK(unlink_name(root, "swapfile1") == 0);
	ALIVE();
}

/* A file of more pieces than one transaction's free queue has records: deleted, truncated, found an orphan at a mount */
static void
case_pieces(void)
{
	const uint64_t count = 30000, before = SPACE();
	vnode_t vp;

	pieces("a", count);
	CHECK(rename_names(root, "gap", root, "b", 0) == 0);
	CHECK(apfs_rw_sync(&mnt, 0, NULL) == 0);
	vp = opened(root, "a", VREG);
	vp->use++;
	CHECK(unlink_name(root, "a") == 0);
	CHECK(rw_commit(VOLUME, true) == 0);
	crash();                                                /* (while it was open: the next mount finds it) */
	CHECK(mount_it() == 0);
	CHECK(VOLUME->rm_purged == 1);
	ALIVE();
	vp = opened(root, "b", VREG);
	CHECK(set_size(vp, 10 * DB + 5) == 0 && attribute(vp, 0) == 10 * DB + 5 && attribute(vp, 2) == 11);
	vnode_put(vp);
	CHECK(unlink_name(root, "b") == 0);
	for (int i = 0; i < 4; i++) {
		(void)make(root, "z", VREG, &vp);
		CHECK(rw_commit(VOLUME, true) == 0);
		vnode_put(vp);
		(void)unlink_name(root, "z");
	}
	CHECK(rw_commit(VOLUME, true) == 0);
	CHECK(SPACE() + 40 > before);
	ALIVE();
}

/* An orphan that cannot be purged does not keep the volume from mounting */
static void
case_orphan(void)
{
	vnode_t vp = opened(root, "kept", VREG);

	CHECK(put_bytes(vp, 0, "kept", 4, 0) == 0);
	vnode_put(vp);
	vp = opened(root, "gone", VREG);
	CHECK(put_bytes(vp, 0, bytes, sizeof(bytes), 0) == 0);
	CHECK(apfs_rw_sync(&mnt, 0, NULL) == 0);
	vp->use++;
	CHECK(unlink_name(root, "gone") == 0);
	CHECK(rw_commit(VOLUME, true) == 0);
	crash();
	fail_writes = 0;                                        /* (the purge's commit does not go out) */
	CHECK(mount_it() == 0);
	fail_writes = -1;
	ALIVE();
	vp = opened(root, "kept", VREG);
	CHECK(get_bytes(vp, 0, bytes, 10) == 4 && memcmp(bytes, "kept", 4) == 0);
	vnode_put(vp);
	unmount_it();
	CHECK(mount_it() == 0 && VOLUME->rm_purged == 1);
}

/* clonefile(2): long names of attributes, the times, a full volume, a name that is taken, a device that does not read */
static void
case_clone(void)
{
	vnode_t vp = opened(root, "photo", VREG), dst = NULLVP;
	uint8_t *copy = malloc(sizeof(bytes));
	char name[128];
	uint64_t when, before;

	for (size_t i = 0; i < sizeof(bytes); i++) {
		bytes[i] = (uint8_t)(i * 7 + i / 4096);
	}
	for (int i = 0; i < 9; i++) {
		CHECK(put_bytes(vp, (uint64_t)i * 2 * sizeof(bytes), bytes, sizeof(bytes), 0) == 0);
	}
	for (int i = 0; i < 200; i++) {
		(void)snprintf(name, sizeof(name), "com.example.%0100d", i);
		CHECK(set_attribute(vp, name, bytes, (uint32_t)(i == 7 ? 60000 : 10)) == 0);
	}
	when = attribute(vp, 1);
	CHECK(clone_name(vp, root, "copy", &dst) == 0);
	CHECK(attribute(dst, 1) == when && attribute(dst, 0) == 17 * sizeof(bytes) && attribute(dst, 2) == 9 * sizeof(bytes) / DB);
	for (int i = 0; i < 17; i++) {
		CHECK(get_bytes(dst, (uint64_t)i * sizeof(bytes), copy, sizeof(bytes)) == (int64_t)sizeof(bytes));
		CHECK(i % 2 ? copy[0] == 0 && memcmp(copy, copy + 1, sizeof(bytes) - 1) == 0 : memcmp(copy, bytes, sizeof(bytes)) == 0);
	}
	{
		size_t size = 0;
		struct vnop_listxattr_args a = { .a_vp = dst, .a_size = &size };
		struct vnop_getxattr_args g = { .a_vp = dst, .a_size = &size };

		CHECK(apfs_rw_listxattr(&a) == 0 && size == 200 * 113);
		(void)snprintf(name, sizeof(name), "com.example.%0100d", 7);
		g.a_name = name;
		CHECK(apfs_rw_getxattr(&g) == 0 && size == 60000);
	}
	vnode_put(dst);
	CHECK(clone_name(vp, root, "copy", &dst) == EEXIST);
	ALIVE();
	CHECK(apfs_rw_sync(&mnt, 0, NULL) == 0);
	fill("big", 9 * sizeof(bytes) / DB);
	before = SPACE();
	CHECK(clone_name(vp, root, "copy2", &dst) == ENOSPC && lookup(root, "copy2", 0, &dst) == ENOENT);
	ALIVE();
	CHECK(SPACE() + 20 > before && unlink_name(root, "big") == 0);
	/* the bytes do not go out: the copy is not there, the volume is */
	CHECK(apfs_rw_sync(&mnt, 0, NULL) == 0);
	fail_writes = 3;
	CHECK(clone_name(vp, root, "copy3", &dst) == EIO && lookup(root, "copy3", 0, &dst) == ENOENT);
	fail_writes = -1;
	ALIVE();
	vnode_put(vp);
	free(copy);
}

/* A truncation refused leaves the file as it was */
static void
case_refused(void)
{
	vnode_t vp = opened(root, "f", VREG);
	uint8_t b[8];

	CHECK(put_bytes(vp, 0, "12345678", 8, 0) == 0);
	VOLUME->rm_broken = true;                               /* (any refusal will do) */
	CHECK(set_size(vp, 2) == EROFS);
	VOLUME->rm_broken = false;
	CHECK(attribute(vp, 0) == 8 && get_bytes(vp, 0, b, 8) == 8 && memcmp(b, "12345678", 8) == 0);
	vnode_put(vp);
	/* an attribute of a file that is no more */
	vp = opened(root, "g", VREG);
	vp->use++;
	CHECK(unlink_name(root, "g") == 0);
	rw_lock(VOLUME);
	CHECK(rw_purge_id(VOLUME, NODE(vp)->n_id) == 0);
	rw_begin(VOLUME);
	CHECK(rw_changed(VOLUME, apfs_fs_setxattr(&VOLUME->rm_v, NODE(vp)->n_id, "a", "b", 1, 0), "") == ENOENT);
	{
		uint32_t n;

		CHECK(apfs_fs_getxattr(&VOLUME->rm_v, NODE(vp)->n_id, "a", b, 8, &n) != 0);
	}
	rw_unlock(VOLUME);
	NODE(vp)->n_orphan = false;
	NODE(vp)->n_gone = true;
	CHECK(set_attribute(vp, "a", "b", 1) == ENOENT);
	vp->use--;
	vnode_put(vp);
	ALIVE();
}

/* Every block a volume had given out given back, and one asked for again: the tree of them had been left without a leaf */
static void
case_emptied(void)
{
	char name[32];
	vnode_t vp;

	for (int turn = 0; turn < 2; turn++) {
		for (int i = 0; i < 1500; i++) {
			(void)snprintf(name, sizeof(name), "f%d", i);
			vp = opened(root, name, VREG);
			CHECK(put_bytes(vp, 0, "x", 1, 0) == 0 && fsync_it(vp) == 0);
			vnode_put(vp);
		}
		for (int i = 0; i < 1500; i++) {
			(void)snprintf(name, sizeof(name), "f%d", i);
			CHECK(unlink_name(root, name) == 0);
		}
	}
	vp = opened(root, "after", VREG);
	CHECK(put_bytes(vp, 0, "x", 1, 0) == 0 && fsync_it(vp) == 0);
	vnode_put(vp);
	ALIVE();
}

/* ---- programs at random, and crashes ---- */

#define FILES 24
#define DIRS  4
#define BIG   (300u * 1024)
static struct file {
	bool     there, sure;           /* sure: as it is here, it is on the device */
	uint32_t size;
	uint8_t *data;
} files[DIRS][FILES];
static uint64_t counts[8];

static vnode_t
directory(int d)
{
	char name[8];

	if (d == 0) {
		root->io++;
		return root;
	}
	(void)snprintf(name, sizeof(name), "d%d", d);
	return opened(root, name, VDIR);
}

static void
compare(int d, int f, bool all)
{
	struct file *m = &files[d][f];
	vnode_t dvp = directory(d), vp = NULLVP;
	static uint8_t b[BIG + 1];
	char name[8];
	int error;

	(void)snprintf(name, sizeof(name), "f%d", f);
	error = lookup(dvp, name, 0, &vp);
	if (all || m->sure) {
		if (error != (m->there ? 0 : ENOENT)) {
			DIE("d%d/f%d: lookup says %d, it should be %s", d, f, error, m->there ? "there" : "gone");
		}
		if (m->there) {
			const int64_t n = get_bytes(vp, 0, b, sizeof(b));

			if (n != (int64_t)m->size || memcmp(b, m->data, m->size) != 0) {
				uint32_t k = 0;

				while (k < m->size && b[k] == m->data[k]) {
					k++;
				}
				DIE("d%d/f%d: %lld bytes, should be %u; the first different at %u", d, f, (long long)n, m->size, k);
			}
		}
	} else {
		/* as it is now, it is what the next steps begin with */
		m->there = error == 0;
		if (error == 0) {
			const int64_t n = get_bytes(vp, 0, b, sizeof(b));

			CHECK(n >= 0 && n <= BIG);
			m->size = (uint32_t)n;
			memset(m->data, 0, BIG);
			memcpy(m->data, b, (size_t)n);
		} else {
			CHECK(error == ENOENT);
		}
	}
	if (vp != NULLVP) {
		vnode_put(vp);
	}
	vnode_put(dvp);
}

static void
all_sure(void)
{
	for (int d = 0; d < DIRS; d++) {
		for (int f = 0; f < FILES; f++) {
			files[d][f].sure = true;
		}
	}
}

/* An operation's end: done, or refused for want of room, and then the file is what it was (or what can be read) */
static bool
went(int error, int d, int f)
{
	if (error == 0) {
		return true;
	}
	if (error != ENOSPC) {
		DIE("d%d/f%d: %d", d, f, error);
	}
	counts[7]++;
	return false;
}

static void
step(void)
{
	const int d = (int)rnd(DIRS), f = (int)rnd(FILES), what = (int)rnd(100);
	struct file *m = &files[d][f];
	vnode_t dvp = directory(d), vp = NULLVP;
	char name[8], to[8];
	int error;

	(void)snprintf(name, sizeof(name), "f%d", f);
	error = lookup(dvp, name, CREATE, &vp);
	if (error != (m->there ? 0 : EJUSTRETURN)) {
		DIE("d%d/f%d: lookup says %d, it should be %s", d, f, error, m->there ? "there" : "gone");
	}
	if (!m->there) {
		if (went(make(dvp, name, VREG, &vp), d, f)) {
			m->there = true;
			m->sure = false;
			m->size = 0;
			memset(m->data, 0, BIG);
		}
	} else if (what < 50) {
		uint32_t off = rnd(3) ? rnd(m->size + 1) : rnd(BIG), n = 1 + rnd(rnd(3) ? 9000 : 120000);
		const int flags = rnd(8) == 0 ? IO_APPEND : 0;

		off = flags ? m->size : off;
		n = MIN(n, BIG - off);
		if (n != 0) {
			for (uint32_t i = 0; i < n; i++) {
				bytes[i] = (uint8_t)rnd(256);
			}
			m->sure = false;
			if (went(put_bytes(vp, off, bytes, n, flags), d, f)) {
				memcpy(m->data + off, bytes, n);
				m->size = MAX(m->size, off + n);
			}
			counts[0]++;
		}
	} else if (what < 60) {
		const uint32_t size = rnd(3) ? rnd(m->size + 1) : rnd(BIG);

		m->sure = false;
		if (went(set_size(vp, size), d, f)) {
			if (size < m->size) {
				memset(m->data + size, 0, m->size - size);
			}
			m->size = size;
		}
		counts[1]++;
	} else if (what < 68) {
		const bool open = rnd(3) == 0;

		vp->use += open;                                /* (deleted while open: purged when it is closed) */
		m->sure = false;
		if (went(unlink_name(dvp, name), d, f)) {
			m->there = false;
		}
		vp->use -= open;
		counts[2]++;
	} else if (what < 82) {
		const int d2 = (int)rnd(DIRS), f2 = (int)rnd(FILES), kind = (int)rnd(4);
		struct file *n = &files[d2][f2], t;
		vnode_t tvp = directory(d2);
		const uint32_t flags = kind == 0 ? VFS_RENAME_SWAP : kind == 1 ? VFS_RENAME_EXCL : 0;

		(void)snprintf(to, sizeof(to), "f%d", f2);
		error = rename_names(dvp, name, tvp, to, flags);
		if (n == m) {
			CHECK(error == 0);
		} else if ((flags == VFS_RENAME_SWAP && !n->there)) {
			CHECK(error == ENOENT);
		} else if (flags == VFS_RENAME_EXCL && n->there) {
			CHECK(error == EEXIST);
		} else if (went(error, d, f)) {
			t = *n;
			*n = *m;
			*m = t;
			if (flags != VFS_RENAME_SWAP) {
				m->there = false;
			}
			m->sure = n->sure = false;
		}
		vnode_put(tvp);
		counts[3]++;
	} else if (what < 88) {
		const int d2 = (int)rnd(DIRS), f2 = (int)rnd(FILES);
		struct file *n = &files[d2][f2];
		vnode_t tvp = directory(d2), cvp = NULLVP;

		(void)snprintf(to, sizeof(to), "f%d", f2);
		error = clone_name(vp, tvp, to, &cvp);
		if (n->there) {
			CHECK(error == EEXIST || error == ENOSPC);
		} else if (went(error, d, f)) {
			n->there = true;
			n->sure = false;
			n->size = m->size;
			memcpy(n->data, m->data, BIG);
			vnode_put(cvp);
		}
		vnode_put(tvp);
		counts[4]++;
	} else if (what < 92) {
		char attr[24];

		(void)snprintf(attr, sizeof(attr), "a%u", rnd(6));
		(void)went(set_attribute(vp, attr, bytes, rnd(12000)), d, f);
	} else if (what < 97) {
		if ((error = fsync_it(vp)) != 0) {
			DIE("fsync d%d/f%d: %d (%s), %llu free, %llu promised", d, f, error, VOLUME->rm_w.why ? VOLUME->rm_w.why : "",
			    (unsigned long long)SPACE(), (unsigned long long)VOLUME->rm_promised);
		}
		m->sure = !power_gone;                          /* (its bytes; its name goes with the same transaction) */
		counts[5]++;
	} else {
		compare(d, f, true);
	}
	if (vp != NULLVP) {
		vnode_put(vp);
	}
	vnode_put(dvp);
	others();
	if (VOLUME->rm_broken) {
		DIE("the volume stopped: %s (%s)", VOLUME->rm_broken_why, VOLUME->rm_w.why ? VOLUME->rm_w.why : "");
	}
	vnodes_reuse(1);
}

static void
case_random(int rounds)
{
	uint64_t steps = 0;

	for (int d = 0; d < DIRS; d++) {
		vnode_put(directory(d));
		for (int f = 0; f < FILES; f++) {
			files[d][f] = (struct file){ .sure = true, .data = calloc(1, BIG) };
		}
	}
	CHECK(apfs_rw_sync(&mnt, 0, NULL) == 0);
	for (int r = 0; r < rounds; r++) {
		const int n = 100 + (int)rnd(500);
		uint64_t promised = 0;

		if (r % 3 == 1) {
			(void)unlink_name(root, "big");         /* (the power may have gone before its turn) */
			fill("big", 200 + rnd(3000));
		}
		power_left = rnd(3) ? 1 + rnd(4000) : 0;
		behind = write_behind;
		behind_commits = behind_dies = false;
		for (int i = 0; i < n && !power_gone; i++, steps++) {
			step();
		}
		behind = NULL;
		if (r % 3 == 2 && !power_gone) {
			CHECK(unlink_name(root, "big") == 0);
		}
		for (vnode_t vp = vnodes; vp != NULL; vp = vp->next) {
			CHECK(NODE(vp)->n_writing == 0);
			promised += NODE(vp)->n_promised;
		}
		CHECK(promised == VOLUME->rm_promised);
		if (rnd(2) && !power_gone) {
			power_left = 0;
			CHECK(apfs_rw_sync(&mnt, 0, NULL) == 0);
			if (dirty_pages() != 0) {
				DIE("%d pages written by programs have no room: %llu free", dirty_pages(), (unsigned long long)SPACE());
			}
			CHECK(VOLUME->rm_promised == 0);
			for (int d = 0; d < DIRS; d++) {
				for (int f = 0; f < FILES; f++) {
					compare(d, f, true);
				}
			}
			all_sure();
		}
		crash();
		if (mount_it() != 0) {
			DIE("it does not mount after a crash");
		}
		for (int d = 0; d < DIRS; d++) {
			for (int f = 0; f < FILES; f++) {
				compare(d, f, false);
			}
		}
		CHECK(apfs_rw_sync(&mnt, 0, NULL) == 0);
		all_sure();
	}
	fprintf(stdout, "%llu steps, %d crashes; %llu writes, %llu truncations, %llu removals, %llu renames, %llu clones, %llu fsyncs, "
	    "%llu refused for want of room; %llu blocks written\n", (unsigned long long)steps, rounds, (unsigned long long)counts[0],
	    (unsigned long long)counts[1], (unsigned long long)counts[2], (unsigned long long)counts[3], (unsigned long long)counts[4],
	    (unsigned long long)counts[5], (unsigned long long)counts[7], (unsigned long long)dev_writes);
}

int
main(int argc, char **argv)
{
	static const struct { const char *name; void (*run)(void); } cases[] = {
		{ "cycle", case_cycle }, { "names", case_names }, { "full", case_full }, { "late", case_late }, { "lengths", case_lengths },
		{ "tails", case_tails }, { "flush", case_flush },
		{ "races", case_races }, { "appends", case_appends }, { "pieces", case_pieces }, { "orphan", case_orphan },
		{ "clone", case_clone }, { "refused", case_refused }, { "emptied", case_emptied },
		{ "classes", case_classes }, { "swap", case_swap },
	};
	const uint32_t absent = 0xffffffffu, zeroes = 0xfffffffeu;
	uint32_t *map, held = 0;
	FILE *f;
	bool found = false;

	if (argc < 5) {
		return 2;
	}
	disk_blocks = strtoull(argv[3], NULL, 10);
	seed = argc > 5 ? (uint32_t)strtoul(argv[5], NULL, 10) : 1;
	quiet = argc > 6;
	disk = calloc(disk_blocks, DB);
	map = calloc(disk_blocks, 4);
	CHECK(disk != NULL && map != NULL && (f = fopen(argv[2], "rb")) != NULL);
	CHECK(fread(map, 4, disk_blocks, f) == disk_blocks);
	fclose(f);
	CHECK((f = fopen(argv[1], "rb")) != NULL);
	for (uint64_t b = 0; b < disk_blocks; b++) {
		if (map[b] < zeroes) {
			CHECK(fseek(f, (long)(map[b] * DB), SEEK_SET) == 0 && fread(disk + b * DB, DB, 1, f) == 1);
		}
	}
	fclose(f);
	CHECK((stable = malloc(disk_blocks * DB)) != NULL);
	memcpy(stable, disk, disk_blocks * DB);
	CHECK(mount_it() == 0);
	if (strcmp(argv[4], "random") == 0) {
		case_random(argc > 6 ? atoi(argv[6]) : 12);
		found = true;
	}
	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		if (strcmp(argv[4], cases[i].name) == 0) {
			cases[i].run();
			found = true;
		}
	}
	CHECK(found);
	unmount_it();
	CHECK(strstr(model_log, "BROKEN") == NULL);
	CHECK((f = fopen(argv[1], "wb")) != NULL);
	for (uint64_t b = 0; b < disk_blocks; b++) {
		const uint8_t *p = disk + b * DB;

		if (p[0] == 0 && memcmp(p, p + 1, DB - 1) == 0) {
			map[b] = map[b] == absent ? absent : zeroes;
		} else {
			map[b] = held++;
			CHECK(fwrite(p, DB, 1, f) == 1);
		}
	}
	CHECK(fclose(f) == 0 && (f = fopen(argv[2], "wb")) != NULL && fwrite(map, 4, disk_blocks, f) == disk_blocks && fclose(f) == 0);
	return 0;
}

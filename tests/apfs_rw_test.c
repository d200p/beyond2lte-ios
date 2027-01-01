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
#include "apfs_unpack.h"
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

static struct mount mnt = { .st.f_mntonname = "/private/var" };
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

/* ---- the key store (B2LKeyStore.cpp), as far as the vault asks it: a key of 32 bytes wrapped, and only once the code was entered ---- */

static bool code_set, code_entered;
static uint8_t class_key[32] = { 7 };

int
b2l_code_vault(bool wrap, uint8_t key[32], uint8_t item[B2L_VAULT_ITEM])
{
	static const uint8_t head[8] = { 'i', 't', 'e', 'm' };
	struct b2l_aes k;

	if (code_set && !code_entered) {
		return EPERM;
	}
	b2l_aes_key(&k, class_key);
	if (wrap) {
		memset(item, 0, B2L_VAULT_ITEM);
		b2l_aes_wrap(&k, head, key, 32, item);
		return 0;
	}
	return b2l_aes_unwrap(&k, head, item, 32, key) ? 0 : ESTALE;
}

bool
b2l_code_there(void)
{
	return code_set;
}

/* The phone starts, and the code is asked for; and is entered */
static void
locked_start(void)
{
	code_entered = false;
	(void)b2l_ufs_seal_key(B2L_SEAL_FILES, NULL);           /* (memory is gone) */
	(void)b2l_ufs_seal_key(B2L_SEAL_SWAP, NULL);
	apfs_rw_early = code_set;
}

static void
enter_code(void)
{
	code_entered = true;
	apfs_rw_vault_unlock();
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

/* A file mapped for others to see, writable: what mmap(2) says of it, a program's stores, and the last munmap(2) */
static void
map_file(vnode_t vp)
{
	struct vnop_mmap_args a = { .a_vp = vp, .a_fflags = PROT_WRITE };

	CHECK(apfs_rw_mmap(&a) == 0);
	vp->use += !vp->mapped;                 /* (ubc_map: one reference for all of its mappings) */
	vp->mapped = true;
}

static void
unmap_file(vnode_t vp)
{
	struct vnop_mnomap_args a = { .a_vp = vp };

	CHECK(vp->mapped && apfs_rw_mnomap(&a) == 0);
	vp->mapped = false;
	vp->use--;
}

static void
store(vnode_t vp, uint64_t off, const void *from, uint32_t n)
{
	const uint8_t *p = from;

	CHECK(vp->mapped && off + n <= vp->size);
	while (n != 0) {
		const uint32_t in = (uint32_t)(off % PAGE_SIZE), some = MIN(n, (uint32_t)PAGE_SIZE - in);
		struct page *pg;

		CHECK(page_get(vp, off / PAGE_SIZE, vp->size, false, &pg) == 0);
		memcpy(pg->data + in, p, some);
		pg->dirty = true;               /* (in no cluster: fsync(2) does not look for it) */
		p += some, off += some, n -= some;
	}
}

/* Pages of VP that only a mapping wrote and nobody has sent out yet */
static bool
stored_only(vnode_t vp)
{
	for (int c = 0; c < PAGE_CHAINS; c++) {
		for (struct page *p = vp->pages[c]; p != NULL; p = p->next) {
			if (p->dirty && p->index * PAGE_SIZE < vp->size) {
				return true;
			}
		}
	}
	return false;
}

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
		error = rw_changed(VOLUME, NODE(vp), apfs_fs_map(&VOLUME->rm_v, NODE(vp)->n_id, at / DB, MIN(SPACE() - keep, 4096ull), true, &p, &run),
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
	map_file(vp);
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
	unmap_file(vp);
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

/* unlinkat(AT_REMOVEDIR | AT_SYSTEM_DISCARDED): a directory that comes as a file does (rmdirat_internal()); without the flag it is none */
static void
case_discarded(void)
{
	vnode_t dir = opened(root, "discarded", VDIR), in = opened(dir, "in", VREG), vp;
	struct componentname c = cn("discarded", 2);
	struct vnop_remove_args a = { .a_dvp = root, .a_vp = dir, .a_cnp = &c };

	vnode_put(in);
	CHECK(apfs_rw_remove(&a) == EPERM);
	a.a_flags = VNODE_REMOVE_SYSTEM_DISCARDED;
	CHECK(apfs_rw_remove(&a) == ENOTEMPTY && lookup(root, "discarded", 0, &vp) == 0);
	vnode_put(vp);
	CHECK(unlink_name(dir, "in") == 0 && apfs_rw_remove(&a) == 0);
	CHECK(lookup(root, "discarded", 0, &vp) == ENOENT && apfs_rw_remove(&a) != 0);
	vnode_put(dir);
	unmount_it();
	CHECK(mount_it() == 0 && lookup(root, "discarded", 0, &vp) == ENOENT);
	ALIVE();
}

static int
ioctl_it(vnode_t vp, uint32_t command, void *data)
{
	struct vnop_ioctl_args a = { .a_vp = vp, .a_command = command, .a_data = data };

	return apfs_rw_ioctl(&a);
}

static unsigned
pages_of(vnode_t vp)
{
	unsigned n = 0;

	for (int c = 0; c < PAGE_CHAINS; c++) {
		for (struct page *p = vp->pages[c]; p != NULL; p = p->next) {
			n++;
		}
	}
	return n;
}

/* A file read ahead of its reader (what runningboardd asks for an app's pages), and how much room is little (round 153) */
static void
case_ahead(void)
{
	static uint8_t bytes[10 * PAGE_SIZE + 77], back[sizeof(bytes)];
	vnode_t vp = opened(root, "ahead", VREG);
	struct radvisory ra = { 0, (int)sizeof(bytes) };
	fspecread_t fs = { 0, 0, 3 * PAGE_SIZE, 2 * PAGE_SIZE };
	struct apfs_rwmount *rm = NODE(vp)->n_mount;
	uint32_t blocks[4], level;
	const uint32_t get[4] = { RW_HFSIOC_GET_VERY_LOW_DISK, RW_HFSIOC_GET_LOW_DISK, RW_APFSIOC_GET_NEAR_LOW_DISK, RW_HFSIOC_GET_DESIRED_DISK };

	for (size_t i = 0; i < sizeof(bytes); i++) {
		bytes[i] = (uint8_t)rnd(256);
	}
	CHECK(ioctl_it(vp, F_RDADVISE, &ra) == EFBIG);          /* (nothing in it yet) */
	CHECK(put_bytes(vp, 0, bytes, sizeof(bytes), 0) == 0);
	vnode_put(vp);
	unmount_it();
	CHECK(mount_it() == 0 && lookup(root, "ahead", 0, &vp) == 0 && pages_of(vp) == 0);
	CHECK(ioctl_it(vp, F_SPECULATIVE_READ, &fs) == 0 && pages_of(vp) == 2);
	CHECK(ioctl_it(vp, F_RDADVISE, &ra) == 0 && pages_of(vp) == 11);
	ra.ra_offset = 10 * PAGE_SIZE;          /* (more than there is: up to the end; from the end on: none) */
	CHECK(ioctl_it(vp, F_RDADVISE, &ra) == 0);
	ra.ra_offset = sizeof(bytes);
	CHECK(ioctl_it(vp, F_RDADVISE, &ra) == EFBIG && pages_of(vp) == 11);
	ra.ra_offset = -1;
	CHECK(ioctl_it(vp, F_RDADVISE, &ra) == EINVAL && ioctl_it(root, F_RDADVISE, &ra) == EINVAL);
	CHECK(get_bytes(vp, 0, back, sizeof(back)) == (int64_t)sizeof(back) && memcmp(back, bytes, sizeof(back)) == 0);
	CHECK(ioctl_it(vp, 0x12345678, &ra) == ENOTTY);

	rm = NODE(vp)->n_mount;
	for (int i = 0; i < 4; i++) {
		CHECK(ioctl_it(root, get[i], &blocks[i]) == 0 && (i == 0 || blocks[i] > blocks[i - 1]));
	}
	const uint32_t left = (uint32_t)apfs_w_space(&rm->rm_w);

	/* the level iOS clears at: between the two, and on the phone's own volume what CacheDelete reckons by itself */
	CHECK(ioctl_it(root, RW_APFSIOC_GET_IDLE_DISK, &level) == 0 && level > blocks[2] && level < blocks[3]);
	rm->rm_room[2] = 262144, rm->rm_room[3] = 524288;
	CHECK(ioctl_it(root, RW_APFSIOC_GET_IDLE_DISK, &level) == 0 && level * 4096ull == 1937768448ull);

	/* down a step at a time, each said once; up again, only when there is enough */
	rm->rm_room[0] = 1, rm->rm_room[1] = 2, rm->rm_room[2] = 3, rm->rm_room[3] = 4;
	room_count = 0;
	rw_say_room(rm);
	CHECK(room_count == 0);
	level = left + 20;
	CHECK(ioctl_it(root, RW_HFSIOC_SET_DESIRED_DISK, &level) == 0);
	rm->rm_room[2] = left - 30;             /* (the middle is under what is left) */
	rw_say_room(rm);
	CHECK(room_count == 0);
	rm->rm_room[2] = left - 10;
	rw_say_room(rm);
	rw_say_room(rm);
	CHECK(room_count == 1 && room_events[0] == VQ_IDLE_PURGE_NOTIFY);
	room_count = 0;
	level = left + 10;
	CHECK(ioctl_it(root, RW_APFSIOC_SET_NEAR_LOW_DISK, &level) == 0);
	rw_say_room(rm);
	rw_say_room(rm);
	CHECK(room_count == 1 && room_events[0] == VQ_NEARLOWDISK);
	level = left + 5;
	CHECK(ioctl_it(root, RW_HFSIOC_SET_LOW_DISK, &level) == 0);
	rw_say_room(rm);
	CHECK(room_count == 2 && room_events[1] == (VQ_NEARLOWDISK | VQ_LOWDISK));
	level = left + 5;
	CHECK(ioctl_it(root, RW_HFSIOC_SET_VERY_LOW_DISK, &level) == EINVAL);
	level = left + 1;
	CHECK(ioctl_it(root, RW_HFSIOC_SET_VERY_LOW_DISK, &level) == 0);
	rw_say_room(rm);
	CHECK(room_count == 3 && room_events[2] == (VQ_NEARLOWDISK | VQ_LOWDISK | VQ_VERYLOWDISK));
	CHECK(ioctl_it(root, RW_HFSIOC_VOLUME_STATUS, &level) == 0 && level == room_events[2]);
	rm->rm_room[0] = 1;
	rw_say_room(rm);
	CHECK(room_count == 4 && room_events[3] == (VQ_NEARLOWDISK | VQ_LOWDISK));
	rm->rm_room[1] = 2, rm->rm_room[2] = 3;
	rw_say_room(rm);
	CHECK(room_count == 4);
	rm->rm_room[3] = 4;
	rw_say_room(rm);
	CHECK(room_count == 5 && room_events[4] == (VQ_UPDATE | VQ_DESIRED_DISK));
	vnode_put(vp);
	ALIVE();
}

/* ---- files kept compressed (round 153) ---- */

#define FORK "com.apple.ResourceFork"
#define HEAD "com.apple.decmpfs"

static int
fork_io(vnode_t vp, uint64_t at, void *p, uint64_t n, int options, bool write, uint64_t *moved)
{
	struct uio u = { .p = p, .off = (int64_t)at, .resid = (int64_t)n, .write = write };
	struct vnop_setxattr_args s = { .a_vp = vp, .a_name = FORK, .a_uio = &u, .a_options = options };
	struct vnop_getxattr_args g = { .a_vp = vp, .a_name = FORK, .a_uio = &u, .a_options = options };
	int error = write ? apfs_rw_setxattr(&s) : apfs_rw_getxattr(&g);

	if (moved != NULL) {
		*moved = n - (uint64_t)u.resid;
	}
	return error;
}

static int
attr_size(vnode_t vp, const char *name, int options, size_t *size)
{
	struct vnop_getxattr_args g = { .a_vp = vp, .a_name = name, .a_size = size, .a_options = options };

	return apfs_rw_getxattr(&g);
}

static size_t
names_size(vnode_t vp, int options)
{
	size_t size = 0;
	struct vnop_listxattr_args a = { .a_vp = vp, .a_size = &size, .a_options = options };

	CHECK(apfs_rw_listxattr(&a) == 0);
	return size;
}

static uint32_t
flags_of(vnode_t vp)
{
	struct vnode_attr va;
	struct vnop_getattr_args a = { .a_vp = vp, .a_vap = &va };

	VATTR_INIT(&va);
	VATTR_WANTED(&va, va_flags);
	CHECK(apfs_rw_getattr(&a) == 0);
	return va.va_flags;
}

static int
chflags_it(vnode_t vp, uint32_t flags)
{
	struct vnode_attr va;
	struct vnop_setattr_args a = { .a_vp = vp, .a_vap = &va };

	VATTR_INIT(&va);
	VATTR_SET(&va, va_flags, flags);
	return apfs_rw_setattr(&a);
}

static uint8_t plain_bytes[300000];

static void
head_put(vnode_t vp, uint32_t kind, uint64_t size, const void *more, uint32_t n)
{
	uint8_t head[4000] = "fpmc";

	memcpy(head + 4, &kind, 4);
	memcpy(head + 8, &size, 8);
	memcpy(head + 16, more, n);
	CHECK(set_attribute(vp, HEAD, head, 16 + n) == 0);
}

/* The fork of the first SIZE bytes, every piece as it is behind a byte that says so; given in PARTS bytes at a time, the last first */
static uint32_t
fork_put(vnode_t vp, uint32_t kind, uint32_t size, uint32_t parts)
{
	const uint32_t count = (size + 65535) / 65536;
	uint8_t *fork = calloc(1, 400000);
	uint32_t at = kind == 4 ? 4 + 8 * count : 4 * (count + 1), base = kind == 4 ? 260 : 0;

	if (kind == 4) {
		fork[2] = 1;
		memcpy(fork + base, &count, 4);
	}
	for (uint32_t i = 0; i < count; i++) {
		const uint32_t n = MIN(65536u, size - i * 65536), n1 = n + 1, end = at + n1;

		if (kind == 4) {
			memcpy(fork + base + 4 + 8 * i, &at, 4);
			memcpy(fork + base + 8 + 8 * i, &n1, 4);
		} else {
			memcpy(fork + 4 * i, &at, 4);
			memcpy(fork + 4 * i + 4, &end, 4);
		}
		fork[base + at] = kind == 8 ? 6 : 0xff;
		memcpy(fork + base + at + 1, plain_bytes + i * 65536, n);
		at = end;
	}
	at += base;
	for (uint32_t i = (at + parts - 1) / parts; i-- > 0;) {
		CHECK(fork_io(vp, i * parts, fork + i * parts, MIN(parts, at - i * parts), 0, true, NULL) == 0);
	}
	{
		uint8_t *back = malloc(400000);
		uint64_t got;
		size_t whole;

		CHECK(attr_size(vp, FORK, 0, &whole) == 0 && whole == at);
		CHECK(fork_io(vp, 0, back, 400000, 0, false, &got) == 0 && got == at && memcmp(back, fork, at) == 0);
		CHECK(at < 5077 || (fork_io(vp, 5000, back, 77, 0, false, &got) == 0 && got == 77 && memcmp(back, fork + 5000, 77) == 0));
		CHECK(fork_io(vp, at, back, 77, 0, false, &got) == 0 && got == 0);
		free(back);
	}
	free(fork);
	return at;
}

static void
is_plain_bytes(vnode_t vp, uint64_t size)
{
	uint8_t *b = malloc(sizeof(plain_bytes) + 1);

	CHECK(attribute(vp, 0) == size);
	CHECK(get_bytes(vp, 0, b, sizeof(plain_bytes)) == (int64_t)size && memcmp(b, plain_bytes, size) == 0);
	for (int i = 0; i < 20 && size != 0; i++) {
		const uint64_t at = rnd((uint32_t)size), n = 1 + rnd(40000);

		CHECK(get_bytes(vp, at, b, n) == (int64_t)MIN(n, size - at) && memcmp(b, plain_bytes + at, MIN(n, size - at)) == 0);
	}
	free(b);
}

static vnode_t
packed_file(const char *name, uint32_t kind, uint32_t size)
{
	vnode_t vp = opened(root, name, VREG);
	uint8_t inside[3000];

	if (kind & 1) {
		inside[0] = kind == 7 ? 6 : kind == 9 ? 0xcc : 0xff;
		memcpy(inside + 1, plain_bytes, size);
		head_put(vp, kind, size, inside, size + 1);
	} else {
		(void)fork_put(vp, kind, size, 50000);
		head_put(vp, kind, size, "", 0);
	}
	CHECK(flags_of(vp) == 0 && chflags_it(vp, UF_COMPRESSED | UF_NODUMP) == 0);
	return vp;
}

static void
case_packed(void)
{
	static const struct { uint32_t kind, size; } all[] = { { 3, 2500 }, { 7, 2500 }, { 9, 2500 }, { 11, 1 }, { 13, 2500 },
		{ 4, 200000 }, { 8, 200000 }, { 10, 65536 }, { 12, 300000 }, { 14, 65537 }, { 12, 0 }, { 9, 0 } };
	vnode_t vp, dst;
	size_t n;

	for (size_t i = 0; i < sizeof(plain_bytes); i++) {
		plain_bytes[i] = (uint8_t)(rnd(256));
	}
	for (int i = 0; i < 12; i++) {
		char name[16], other[16];
		uint64_t when;

		(void)snprintf(name, sizeof(name), "p%d", i);
		(void)snprintf(other, sizeof(other), "c%d", i);
		vp = packed_file(name, all[i].kind, all[i].size);
		for (int round = 0; round < 2; round++) {
			CHECK(flags_of(vp) == (UF_COMPRESSED | UF_NODUMP));
			is_plain_bytes(vp, all[i].size);
			CHECK(attr_size(vp, HEAD, 0, &n) == ENOATTR && attr_size(vp, FORK, 0, &n) == ENOATTR && names_size(vp, 0) == 0);
			CHECK(fork_io(vp, 0, plain_bytes, 0, 0, false, NULL) == ENOATTR);
			CHECK(attr_size(vp, HEAD, XATTR_SHOWCOMPRESSION, &n) == 0 && n >= 16);
			CHECK(names_size(vp, XATTR_SHOWCOMPRESSION) == sizeof(HEAD) + (all[i].kind & 1 || all[i].size == 0 && i != 10 ? 0 : sizeof(FORK)));
			CHECK(!(all[i].kind & 1) || attribute(vp, 2) == 0);
			CHECK((all[i].kind & 1) || all[i].size == 0 || attribute(vp, 2) >= all[i].size / DB);
			vnode_put(vp);
			if (round == 0) {
				if (i % 2) {
					unmount_it();
				} else {
					CHECK(apfs_rw_sync(&mnt, 0, NULL) == 0);
					crash();
				}
				CHECK(mount_it() == 0);
				vp = opened(root, name, VREG);
			}
		}
		/* a clone is compressed too, and each of the two goes its own way */
		vp = opened(root, name, VREG);
		when = attribute(vp, 1);
		CHECK(clone_name(vp, root, other, &dst) == 0 && flags_of(dst) == UF_COMPRESSED && attribute(dst, 1) == when);
		is_plain_bytes(dst, all[i].size);
		CHECK(chflags_it(dst, UF_NODUMP) == 0 && flags_of(dst) == UF_NODUMP && names_size(dst, XATTR_SHOWCOMPRESSION) == 0);
		CHECK(attribute(dst, 1) == when && attribute(dst, 2) == (all[i].size + DB - 1) / DB);
		is_plain_bytes(dst, all[i].size);
		vnode_put(dst);
		is_plain_bytes(vp, all[i].size);
		vnode_put(vp);
	}
	unmount_it();
	CHECK(mount_it() == 0);
	vp = opened(root, "c8", VREG);
	is_plain_bytes(vp, 300000);
	vnode_put(vp);
	ALIVE();
}

/* Whoever changes a compressed file changes a plain one; and what cannot be unpacked is not taken for one that can */
static void
case_unpacked(void)
{
	uint8_t b[100], *all = malloc(400000);
	vnode_t vp, other;
	size_t n;

	for (size_t i = 0; i < sizeof(plain_bytes); i++) {
		plain_bytes[i] = (uint8_t)(rnd(256));
	}
	/* written to in the middle */
	vp = packed_file("w", 12, 200000);
	CHECK(put_bytes(vp, 70000, "changed", 7, 0) == 0 && flags_of(vp) == UF_NODUMP && names_size(vp, XATTR_SHOWCOMPRESSION) == 0);
	CHECK(attribute(vp, 0) == 200000 && get_bytes(vp, 0, all, 400000) == 200000 && memcmp(all + 70000, "changed", 7) == 0);
	memcpy(all + 70000, plain_bytes + 70000, 7);
	CHECK(memcmp(all, plain_bytes, 200000) == 0);
	vnode_put(vp);
	/* added to */
	vp = packed_file("a", 9, 2500);
	CHECK(put_bytes(vp, 0, "more", 4, IO_APPEND) == 0 && attribute(vp, 0) == 2504 && flags_of(vp) == UF_NODUMP);
	CHECK(get_bytes(vp, 2490, b, 100) == 14 && memcmp(b, plain_bytes + 2490, 10) == 0 && memcmp(b + 10, "more", 4) == 0);
	vnode_put(vp);
	/* cut, made longer, cut to nothing */
	vp = packed_file("t", 4, 200000);
	CHECK(set_size(vp, 100000) == 0 && flags_of(vp) == UF_NODUMP);
	is_plain_bytes(vp, 100000);
	CHECK(set_size(vp, 0) == 0 && attribute(vp, 0) == 0);
	vnode_put(vp);
	vp = packed_file("t0", 12, 300000);
	CHECK(set_size(vp, 0) == 0 && attribute(vp, 0) == 0 && attribute(vp, 2) == 0 && names_size(vp, XATTR_SHOWCOMPRESSION) == 0);
	CHECK(put_bytes(vp, 0, "new", 3, 0) == 0 && get_bytes(vp, 0, b, 100) == 3);
	vnode_put(vp);
	vp = packed_file("t+", 14, 65537);
	CHECK(set_size(vp, 65600) == 0 && get_bytes(vp, 65530, b, 100) == 70 && memcmp(b, plain_bytes + 65530, 7) == 0 && b[7] == 0);
	vnode_put(vp);
	/* mapped to be written, or not */
	vp = packed_file("m", 12, 200000);
	{
		struct vnop_mmap_args m = { .a_vp = vp, .a_fflags = 1 };

		CHECK(apfs_rw_mmap(&m) == 0 && flags_of(vp) == (UF_COMPRESSED | UF_NODUMP));
		m.a_fflags = PROT_WRITE | 1;
		CHECK(apfs_rw_mmap(&m) == 0 && flags_of(vp) == UF_NODUMP);
	}
	is_plain_bytes(vp, 200000);
	vnode_put(vp);
	/* its attributes given or taken away */
	vp = packed_file("x", 12, 200000);
	{
		struct vnop_removexattr_args r = { .a_vp = vp, .a_name = FORK };

		CHECK(apfs_rw_removexattr(&r) == ENOATTR && flags_of(vp) == (UF_COMPRESSED | UF_NODUMP));
		r.a_options = XATTR_SHOWCOMPRESSION;
		CHECK(apfs_rw_removexattr(&r) == 0 && flags_of(vp) == UF_NODUMP);
	}
	is_plain_bytes(vp, 200000);
	vnode_put(vp);
	vp = packed_file("y", 12, 200000);
	CHECK(set_attribute(vp, FORK, "mine", 4) == 0 && flags_of(vp) == UF_NODUMP && attr_size(vp, FORK, 0, &n) == 0 && n == 4);
	is_plain_bytes(vp, 200000);
	/* the flag again: nothing says how, so it is not taken, and the file is what it was */
	CHECK(chflags_it(vp, UF_COMPRESSED) == 0 && flags_of(vp) == 0);
	is_plain_bytes(vp, 200000);
	head_put(vp, 5, 200000, "", 0);
	CHECK(chflags_it(vp, UF_COMPRESSED) == ENOTSUP && flags_of(vp) == 0);
	head_put(vp, 12, 200000, "", 0);                        /* (a fork of four bytes) */
	CHECK(chflags_it(vp, UF_COMPRESSED) == EIO && flags_of(vp) == 0);
	is_plain_bytes(vp, 200000);
	/* a plain file becomes a compressed one: what it held goes, whatever it was */
	(void)fork_put(vp, 12, 200000, 65536);
	CHECK(apfs_rw_sync(&mnt, 0, NULL) == 0 && dirty_pages() == 0 && put_bytes(vp, 0, "old", 3, 0) == 0);
	CHECK(chflags_it(vp, UF_COMPRESSED) == 0);
	CHECK(dirty_pages() == 0);
	is_plain_bytes(vp, 200000);
	vnode_put(vp);
	/* a hole before the first bytes of a fork, and one that is asked to be too far */
	vp = opened(root, "h", VREG);
	CHECK(fork_io(vp, 10000, "end", 3, 0, true, NULL) == 0 && attr_size(vp, FORK, 0, &n) == 0 && n == 10003);
	CHECK(fork_io(vp, 0, all, 400000, 0, false, NULL) == 0 && all[0] == 0 && memcmp(all, all + 1, 9999) == 0 && memcmp(all + 10000, "end", 3) == 0);
	CHECK(fork_io(vp, 1ull << 30, "end", 3, 0, true, NULL) == EFBIG);
	CHECK(fork_io(vp, 0, "x", 1, XATTR_CREATE, true, NULL) == EEXIST);
	vnode_put(vp);
	vp = opened(root, "h2", VREG);
	CHECK(fork_io(vp, 0, "x", 1, XATTR_REPLACE, true, NULL) == ENOATTR);
	CHECK(fork_io(vp, 3, "abc", 3, 0, true, NULL) == 0 && fork_io(vp, 0, "12", 2, 0, true, NULL) == 0);
	CHECK(fork_io(vp, 0, all, 100, 0, false, NULL) == 0 && memcmp(all, "12\0abc", 6) == 0);
	vnode_put(vp);
	ALIVE();
	/* the power gone, or no room, while one is unpacked: it is the compressed one still, or the plain one, and the bytes the same */
	for (int i = 0; i < 40; i++) {
		char name[16];

		(void)snprintf(name, sizeof(name), "k%d", i);
		vp = packed_file(name, 12, 300000);
		CHECK(apfs_rw_sync(&mnt, 0, NULL) == 0);
		fail_writes = 1 + i * 3;
		{
			const int error = chflags_it(vp, 0);

			fail_writes = -1;
			CHECK(error == 0 || error == EIO);
			if (!VOLUME->rm_broken) {
				CHECK((flags_of(vp) & UF_COMPRESSED) == (error == 0 ? 0 : UF_COMPRESSED));
				is_plain_bytes(vp, 300000);
			}
		}
		crash();
		CHECK(mount_it() == 0);
		CHECK(lookup(root, name, 0, &vp) == 0);
		is_plain_bytes(vp, 300000);
		vnode_put(vp);
		CHECK(unlink_name(root, name) == 0);
	}
	vp = packed_file("full", 12, 300000);
	fill("big", 560);
	CHECK(chflags_it(vp, 0) == ENOSPC && flags_of(vp) == (UF_COMPRESSED | UF_NODUMP));
	is_plain_bytes(vp, 300000);
	CHECK(unlink_name(root, "big") == 0 && chflags_it(vp, 0) == 0);
	is_plain_bytes(vp, 300000);
	/* another's bytes are not touched by any of this */
	other = opened(root, "a", VREG);
	CHECK(get_bytes(other, 2490, b, 100) == 14 && memcmp(b + 10, "more", 4) == 0);
	vnode_put(other);
	vnode_put(vp);
	free(all);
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
		CHECK(rw_changed(VOLUME, NODE(vp), apfs_fs_map(&VOLUME->rm_v, NODE(vp)->n_id, i, 1, true, &p, &run), "pieces") == 0);
		rw_begin(VOLUME);
		CHECK(rw_changed(VOLUME, NODE(gap), apfs_fs_map(&VOLUME->rm_v, NODE(gap)->n_id, i, 1, true, &p, &run), "pieces") == 0);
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

/* Clones that share their blocks (round 176): the volume says it has them, as the console's "clones on" makes it */
static void
share_on(void)
{
	apfs_rw_share = 1;
	if (!apfs_fs_shares(&VOLUME->rm_v)) {
		rw_lock(VOLUME);
		rw_begin(VOLUME);
		apfs_fs_set_shares(&VOLUME->rm_v, true);
		CHECK(rw_changed(VOLUME, NULL, 0, "clones") == 0);
		rw_unlock(VOLUME);
		CHECK(rw_commit(VOLUME, false) == 0);
	}
}

static uint64_t
shared_blocks(void)
{
	uint64_t n = 0;

	rw_lock(VOLUME);
	CHECK(apfs_fs_shared(&VOLUME->rm_v, &n) == 0);
	rw_unlock(VOLUME);
	return n;
}

/* VP's pages out of memory, what a program wrote of them on the disk first */
static void
forget(vnode_t vp)
{
	CHECK(vp->size == 0 || ubc_msync(vp, 0, (int64_t)vp->size, NULL, UBC_PUSHDIRTY | UBC_SYNC) == 0);
	for (int c = 0; c < PAGE_CHAINS; c++) {
		for (struct page *p = vp->pages[c], *next; p != NULL; p = next) {
			next = p->next;
			free(p);
		}
		vp->pages[c] = NULL;
	}
}

/* What block B of VP begins with, read from the disk */
static uint8_t
on_disk(vnode_t vp, uint64_t b)
{
	uint8_t is[DB];

	forget(vp);
	CHECK(get_bytes(vp, b * DB, is, DB) == DB);
	return is[0];
}

/* The file NAME is M bytes long and has WHAT's, with BYTE all through from FROM to TO */
static void
is_so(const char *name, const uint8_t *what, uint64_t m, uint64_t from, uint64_t to, uint8_t byte)
{
	static uint8_t got[sizeof(bytes)];
	vnode_t vp;

	CHECK(lookup(root, name, 0, &vp) == 0 && attribute(vp, 0) == m);
	forget(vp);
	CHECK(get_bytes(vp, 0, got, sizeof(got)) == (int64_t)m);
	for (uint64_t i = 0; i < m; i++) {
		const uint8_t is = i >= from && i < to ? byte : what[i];

		if (got[i] != is) {
			DIE("%s: byte %llu is %02x, it should be %02x", name, (unsigned long long)i, got[i], is);
		}
	}
	vnode_put(vp);
}

static void
fork_at(vnode_t vp, uint32_t off, const void *p, uint32_t n)
{
	struct uio u = { .p = (uint8_t *)(uintptr_t)p, .off = off, .resid = n, .write = true };
	struct vnop_setxattr_args a = { .a_vp = vp, .a_name = APFS_RSRC_FORK_XATTR_NAME, .a_uio = &u };

	CHECK(apfs_rw_setxattr(&a) == 0);
}

static void
fork_is(vnode_t vp, const uint8_t *p, uint32_t n)
{
	static uint8_t got[sizeof(bytes)];
	size_t size = 0;
	struct uio u = { .p = got, .resid = sizeof(got) };
	struct vnop_getxattr_args a = { .a_vp = vp, .a_name = APFS_RSRC_FORK_XATTR_NAME, .a_uio = &u, .a_size = &size };

	CHECK(apfs_rw_getxattr(&a) == 0 && sizeof(got) - (size_t)u.resid == n && memcmp(got, p, n) == 0);
}

/* Round 178: of which clones a file is one, and what is asked about them */
static uint64_t
clones_of(vnode_t vp, uint32_t *users)
{
	struct vnode_attr va;
	struct vnop_getattr_args a = { .a_vp = vp, .a_vap = &va };

	VATTR_INIT(&va);
	VATTR_WANTED(&va, va_clone_id);
	VATTR_WANTED(&va, va_clone_refcnt);
	CHECK(apfs_rw_getattr(&a) == 0);
	CHECK((((va.supported >> Bva_clone_id) & 1) != 0) == (apfs_rw_clone_map != 0) &&
	    ((va.supported >> Bva_clone_refcnt) & 1) == ((va.supported >> Bva_clone_id) & 1));
	*users = va.va_clone_refcnt;
	return va.va_clone_id;
}

static void
case_mapped(void)
{
	vnode_t one = opened(root, "one", VREG), other = opened(root, "other", VREG), two = NULLVP, three = NULLVP;
	struct rw_purgeable_files files = { .filled = 120000, .buffer = 1 };
	struct rw_purgeable_tagged tagged = { .next = 9, .filled = 9, .buffer = 1 };
	uint8_t some[232], first[DB];
	uint32_t users;
	uint64_t id;

	memset(some, 5, sizeof(some));
	memset(first, 5, sizeof(first));
	CHECK(clones_of(one, &users) == NODE(one)->n_id && users == 1);          /* (no block yet) */
	CHECK(clones_of(root, &users) == NODE(root)->n_id && users == 1);
	CHECK(put_bytes(one, 0, bytes, 6 * DB, 0) == 0 && put_bytes(other, 0, bytes, 6 * DB, 0) == 0);
	CHECK(clones_of(one, &users) == NODE(one)->n_id && users == 1);
	CHECK(clone_name(one, root, "copy", &two) == 0);                          /* a copy: each its own */
	CHECK(clones_of(one, &users) != clones_of(two, &users) && users == 1);
	vnode_put(two);
	share_on();
	CHECK(apfs_rw_sync(&mnt, 0, NULL) == 0);
	CHECK(clone_name(one, root, "two", &two) == 0 && clone_name(two, root, "three", &three) == 0);
	id = clones_of(one, &users);
	CHECK(users == 3 && id != NODE(one)->n_id && id != NODE(two)->n_id && id != NODE(three)->n_id);
	CHECK(clones_of(two, &users) == id && users == 3 && clones_of(three, &users) == id && users == 3);
	CHECK(clones_of(other, &users) == NODE(other)->n_id && users == 1);
	/* one that is written to at its beginning is none any more */
	CHECK(put_bytes(two, 0, first, DB, 0) == 0 && apfs_rw_sync(&mnt, 0, NULL) == 0);
	CHECK(clones_of(two, &users) == NODE(two)->n_id && users == 1);
	CHECK(clones_of(three, &users) == id && users == 2);
	apfs_rw_clone_map = 0;
	CHECK(clones_of(three, &users) == 0 && users == 0);
	apfs_rw_clone_map = 1;
	/* purgeable files: none; groups of clones and what was fetched ahead: nobody keeps a list */
	CHECK(ioctl_it(root, RW_APFSIOC_PURGEABLE_FILES, &files) == 0 && files.filled == 0 && files.buffer == 1);
	CHECK(ioctl_it(root, RW_APFSIOC_PURGEABLE_TAGGED, &tagged) == 0 && tagged.filled == 0 && tagged.next == 0 && tagged.buffer == 1);
	CHECK(ioctl_it(root, RW_APFSIOC_PURGEABLE_BYTES, some) == 0 && some[0] == 0 && some[0x80] == 0 && some[231] == 0);
	CHECK(ioctl_it(root, RW_APFSIOC_PURGEABLE_ABOVE, &(struct rw_purgeable_above){ 1, 5ull << 30 }) == 0);
	CHECK(ioctl_it(root, RW_APFSIOC_PURGEABLE_ABOVE, &(struct rw_purgeable_above){ 0, 0 }) == ENOTSUP);
	CHECK(ioctl_it(root, RW_APFSIOC_CLONE_GROUP, some) == ENOTSUP && ioctl_it(root, RW_APFSIOC_FETCHED_AHEAD, some) == ENOTSUP);
	vnode_put(three);
	vnode_put(two);
	vnode_put(other);
	vnode_put(one);
}

/* Round 179: two files are one and the same only while all their bytes are; and what else iOS asked in vain */
static uint64_t
twin_of(vnode_t vp)
{
	struct rw_twin t = { 9, 9 };

	CHECK(ioctl_it(vp, RW_APFSIOC_TWIN, &t) == 0 && (t.flags == RW_TWIN || (t.flags == 0 && t.number == NODE(vp)->n_id)));
	return t.flags == 0 ? 0 : t.number;
}

static int64_t
seek_to(vnode_t dir, const char *name)
{
	fsioc_dirlseek_t dl = { .nameptr = (char *)(uintptr_t)name, .namelen = strlen(name), .offset = -7 };
	const int error = ioctl_it(dir, FSIOC_DIRLSEEK, &dl);

	return error == 0 ? dl.offset : -error;
}

struct walked {
	char     after[40];             /* the entry whose follower is looked for */
	char     names[700][40];
	uint64_t next[700];
	int      n;
};

static int
walked_cb(void *ctx, const char *name, size_t len, uint64_t id, uint8_t dtype, uint64_t next)
{
	struct walked *w = ctx;

	(void)id;
	(void)dtype;
	CHECK(w->n < 700 && len < 40);
	memcpy(w->names[w->n], name, len);
	w->names[w->n][len] = 0;
	w->next[w->n++] = next;
	return 0;
}

static void
case_twins(void)
{
	static struct walked all, rest;
	vnode_t one = opened(root, "one", VREG), two = NULLVP, three = NULLVP, same = opened(root, "same", VREG), dir = opened(root, "dir", VDIR), vp;
	fsioc_get_graft_info_t gi = { .ggi_count = 5, .ggi_graft_index = 5, .ggi_is_in_graft = 5 };
	uint64_t id, zero[4] = { 0 }, made;
	uint8_t byte = 99;
	char name[40];

	CHECK(twin_of(one) == 0 && twin_of(root) == 0);                         /* (no block, and no file) */
	CHECK(put_bytes(one, 0, bytes, 40 * DB + 9, 0) == 0 && put_bytes(one, 90 * DB, bytes, 20 * DB, 0) == 0);
	CHECK(put_bytes(same, 0, bytes, 40 * DB + 9, 0) == 0 && put_bytes(same, 90 * DB, bytes, 20 * DB, 0) == 0);
	CHECK(twin_of(one) == 0);
	share_on();
	CHECK(apfs_rw_sync(&mnt, 0, NULL) == 0);
	CHECK(clone_name(one, root, "two", &two) == 0 && clone_name(two, root, "three", &three) == 0);
	id = twin_of(one);
	CHECK(id != 0 && twin_of(two) == id && twin_of(three) == id && twin_of(same) == 0);
	/* one byte of the last block, still in memory: the blocks are as they were, and the file is not */
	CHECK(put_bytes(two, 109 * DB + 5, &byte, 1, 0) == 0);
	CHECK(twin_of(two) == 0 && twin_of(one) == id && twin_of(three) == id);
	/* the same blocks and another length */
	CHECK(set_size(three, 109 * DB + 100) == 0 && apfs_rw_sync(&mnt, 0, NULL) == 0);
	CHECK(twin_of(three) != id);
	CHECK(unlink_name(root, "three") == 0);
	vnode_put(three);
	apfs_rw_clone_map = 0;
	CHECK(ioctl_it(one, RW_APFSIOC_TWIN, zero) == ENOTTY);
	apfs_rw_clone_map = 1;
	zero[0] = zero[1] = 0;

	/* after a name of a directory: what the walk gives after it, and nothing twice */
	for (int i = 0; i < 600; i++) {
		(void)snprintf(name, sizeof(name), "n%d", i * 7919);
		vp = opened(dir, name, VREG);
		vnode_put(vp);
	}
	CHECK(apfs_fs_readdir(&VOLUME->rm_v, NODE(dir)->n_id, APFS_COOKIE_FIRST, walked_cb, &all) == 0 && all.n == 600);
	for (int i = 0; i < 600; i += 37) {
		const int64_t at = seek_to(dir, all.names[i]);

		CHECK(at > 0 && (uint64_t)at == all.next[i]);
		rest.n = 0;
		CHECK(apfs_fs_readdir(&VOLUME->rm_v, NODE(dir)->n_id, (uint64_t)at, walked_cb, &rest) == 0 && rest.n == 599 - i);
		CHECK(rest.n == 0 || strcmp(rest.names[0], all.names[i + 1]) == 0);
	}
	CHECK(seek_to(dir, ".") == 1 && seek_to(dir, "..") == APFS_COOKIE_FIRST);
	CHECK(seek_to(dir, "nobody") == -ENOENT && seek_to(one, "one") == -ENOTDIR);

	CHECK(ioctl_it(one, FSIOC_GET_GRAFT_INFO, &gi) == 0 && gi.ggi_is_in_graft == 0 && gi.ggi_count == 0 && gi.ggi_graft_index == 0);
	CHECK(ioctl_it(one, RW_APFSIOC_PURGEABLE_FLAGS, zero) == 0 && zero[0] == 0);
	CHECK(ioctl_it(root, RW_APFSIOC_UNMARK_BELOW, zero) == 0 && ioctl_it(root, RW_APFSIOC_SYNC_ROOT, zero) == 0);
	CHECK(ioctl_it(root, RW_APFSIOC_SYNC_ROOT_ABOVE, zero) == 0 && zero[0] == 0 && zero[1] == 0 && zero[2] == 0 && zero[3] == 0);
	CHECK(ioctl_it(one, F_ASSERT_BG_ACCESS, zero) == 0 && ioctl_it(one, F_RELEASE_BG_ACCESS, NULL) == 0);
	CHECK(ioctl_it(root, RW_HFSIOC_CREATED, &made) == 0 && made <= VOLUME->rm_mount_time && made > 1500000000);
	vnode_put(dir);
	vnode_put(same);
	vnode_put(two);
	vnode_put(one);
}

static void
case_shared(void)
{
	const uint64_t all = sizeof(bytes), many = all / DB;
	uint8_t *was = malloc(all), seven[3 * DB];
	vnode_t vp = opened(root, "model", VREG), dst = NULLVP;
	uint64_t before, empty, written;

	CHECK(apfs_rw_sync(&mnt, 0, NULL) == 0 && apfs_rw_sync(&mnt, 0, NULL) == 0);
	empty = SPACE();
	for (size_t i = 0; i < all; i++) {
		was[i] = bytes[i] = (uint8_t)(i * 7 + i / 4096);
	}
	memset(seven, 7, sizeof(seven));
	CHECK(put_bytes(vp, 0, was, all, 0) == 0);
	fork_at(vp, 0, was, 300000);
	/* a volume that does not say so: a copy, as it always was */
	CHECK(clone_name(vp, root, "copy", &dst) == 0 && shared_blocks() == 0 && !NODE(vp)->n_cloned && unlink_name(root, "copy") == 0);
	vnode_put(dst);
	share_on();
	CHECK(apfs_rw_sync(&mnt, 0, NULL) == 0 && apfs_rw_sync(&mnt, 0, NULL) == 0);
	before = SPACE();
	written = dev_writes;
	CHECK(clone_name(vp, root, "one", &dst) == 0);
	CHECK(dev_writes - written < 40);
	/* (nothing of the file's was written, and no room was taken but for names and records; the resource fork is shared too) */
	CHECK(SPACE() + 60 > before && shared_blocks() == many + (300000 + DB - 1) / DB);
	fork_is(dst, was, 300000);
	CHECK(attribute(dst, 2) == attribute(vp, 2) && NODE(dst)->n_cloned && NODE(vp)->n_cloned);
	/* written to: the one that is written, and not the other; bytes of a block as well as whole ones */
	CHECK(put_bytes(vp, 100, seven, 50, 0) == 0 && put_bytes(dst, 5 * DB + 9, seven, 2 * DB, 0) == 0);
	CHECK(apfs_rw_sync(&mnt, 0, NULL) == 0);
	is_so("model", was, all, 100, 150, 7);
	is_so("one", was, all, 5 * DB + 9, 7 * DB + 9, 7);
	/* the forks go their own way, in the middle and past the end */
	fork_at(dst, 299000, seven, 5000);
	fork_is(vp, was, 300000);
	fork_at(vp, 10, seven, 10);
	{
		uint8_t *other = malloc(304000);

		memcpy(other, was, 304000);
		memset(other + 299000, 7, 5000);
		fork_is(dst, other, 304000);
		memcpy(other, was, 304000);
		memset(other + 10, 7, 10);
		fork_is(vp, other, 300000);
		free(other);
	}
	vnode_put(dst);
	ALIVE();
	/* cut in the middle of a block that is shared, and grown again: zeroes there, and the other as it was */
	CHECK(clone_name(vp, root, "two", &dst) == 0 && set_size(dst, 50 * DB + 77) == 0 && set_size(dst, all) == 0);
	CHECK(apfs_rw_sync(&mnt, 0, NULL) == 0);
	is_so("model", was, all, 100, 150, 7);
	{
		uint8_t *two = calloc(1, all);

		memcpy(two, was, 50 * DB + 77);
		is_so("two", two, all, 100, 150, 7);
		free(two);
	}
	vnode_put(dst);
	/* a clone of a clone; then the first two go, and what they shared is still there */
	{
		vnode_t one;

		CHECK(lookup(root, "one", 0, &one) == 0 && clone_name(one, root, "three", &dst) == 0);
		vnode_put(one);
		vnode_put(dst);
	}
	vnode_put(vp);
	CHECK(unlink_name(root, "model") == 0 && unlink_name(root, "one") == 0 && apfs_rw_sync(&mnt, 0, NULL) == 0);
	is_so("three", was, all, 5 * DB + 9, 7 * DB + 9, 7);
	CHECK(shared_blocks() > 60 && shared_blocks() < 74);    /* (of "two" and "three", and only their forks have any) */
	/* a file that is written through a mapping is copied: a page of it may be on its way */
	vp = opened(root, "three", VREG);
	map_file(vp);
	before = shared_blocks();
	CHECK(clone_name(vp, root, "four", &dst) == 0 && shared_blocks() == before);
	vnode_put(dst);
	unmap_file(vp);
	/* ...and one that is mapped after is not: what is stored goes to blocks of its own */
	CHECK(clone_name(vp, root, "five", &dst) == 0 && shared_blocks() > before);
	map_file(vp);
	store(vp, 20 * DB, seven, DB);
	CHECK(apfs_rw_sync(&mnt, 0, NULL) == 0);
	unmap_file(vp);
	is_so("five", was, all, 5 * DB + 9, 7 * DB + 9, 7);
	CHECK(get_bytes(vp, 20 * DB, seven, 10) == 10 && seven[0] == 7 && seven[9] == 7);
	/* the pageout daemon neither reads nor writes for it: the page waits for the committer */
	CHECK(get_bytes(vp, 100 * DB, was, 0) == 0);
	map_file(vp);
	store(vp, 100 * DB, seven, DB);
	unmap_file(vp);
	{
		struct vnop_pageout_args a = { .a_vp = vp, .a_pl = vp, .a_f_offset = (int64_t)(100 * DB / PAGE_SIZE * PAGE_SIZE), .a_size = PAGE_SIZE };

		privileged = true;
		written = VOLUME->rm_w.copied;
		CHECK(apfs_rw_pageout(&a) == EAGAIN && VOLUME->rm_w.copied == written && VOLUME->rm_commit_now);
		privileged = false;
		VOLUME->rm_commit_now = false;
		CHECK(rw_commit(VOLUME, true) == 0 && VOLUME->rm_w.copied > written && dirty_pages() == 0);
	}
	vnode_put(dst);
	vnode_put(vp);
	ALIVE();
	/* all gone: every block is back */
	CHECK(unlink_name(root, "two") == 0 && unlink_name(root, "three") == 0 && unlink_name(root, "four") == 0 && unlink_name(root, "five") == 0);
	CHECK(apfs_rw_sync(&mnt, 0, NULL) == 0 && apfs_rw_sync(&mnt, 0, NULL) == 0);
	CHECK(shared_blocks() == 0 && SPACE() + 60 > empty);
	free(was);
}

/*
 * A block two files had and one has now, the other's letting go of it not on the disk yet: a crash brings that other back, with
 * whatever the block holds then. And the way back, for a kernel that knows of no clones.
 */
static void
case_apart(void)
{
	const uint64_t all = sizeof(bytes);
	uint8_t seven[DB];
	vnode_t vp = opened(root, "a", VREG), dst = NULLVP;

	memset(seven, 7, sizeof(seven));
	for (size_t i = 0; i < all; i++) {
		bytes[i] = (uint8_t)(i * 11 + i / 4096);
	}
	share_on();
	CHECK(put_bytes(vp, 0, bytes, all, 0) == 0 && clone_name(vp, root, "b", &dst) == 0);
	CHECK(apfs_rw_sync(&mnt, 0, NULL) == 0 && apfs_rw_sync(&mnt, 0, NULL) == 0);
	/* A lets go of its block 30 (and those around it), then B writes there, and its bytes reach the disk: no commit yet */
	CHECK(put_bytes(vp, 30 * DB, seven, DB, 0) == 0 && ubc_msync(vp, 0, (int64_t)all, NULL, UBC_PUSHDIRTY | UBC_SYNC) == 0);
	CHECK(put_bytes(dst, 30 * DB, seven, DB, 0) == 0 && ubc_msync(dst, 0, (int64_t)all, NULL, UBC_PUSHDIRTY | UBC_SYNC) == 0);
	disk_settle(true);
	vnode_put(vp);
	vnode_put(dst);
	crash();
	CHECK(mount_it() == 0);
	is_so("a", bytes, all, 0, 0, 0);
	is_so("b", bytes, all, 0, 0, 0);
	/* the same with the commit made: then B's blocks are its own, and are written where they are */
	CHECK(lookup(root, "a", 0, &vp) == 0 && lookup(root, "b", 0, &dst) == 0);
	CHECK(put_bytes(vp, 30 * DB, seven, DB, 0) == 0 && apfs_rw_sync(&mnt, 0, NULL) == 0);
	{
		const uint64_t copied = VOLUME->rm_w.copied;

		CHECK(copied != 0 && put_bytes(dst, 30 * DB, seven, DB, 0) == 0 && apfs_rw_sync(&mnt, 0, NULL) == 0 && VOLUME->rm_w.copied == copied);
	}
	/*
	 * Where a block is, kept in memory. A program's last write before the clone: the next one asks again. Looked for to be read:
	 * not there any more once a write near it has moved it too, and B may write where it was.
	 */
	CHECK(on_disk(vp, 40) == bytes[40 * DB] && put_bytes(vp, 250 * DB, bytes + 250 * DB, DB, 0) == 0);
	{
		vnode_t c = NULLVP;

		CHECK(clone_name(vp, root, "e", &c) == 0 && put_bytes(vp, 250 * DB, seven, DB, 0) == 0);
		forget(vp);
		CHECK(on_disk(c, 250) == bytes[250 * DB] && on_disk(vp, 250) == 7);
		CHECK(put_bytes(vp, 250 * DB, bytes + 250 * DB, DB, 0) == 0 && on_disk(vp, 40) == bytes[40 * DB]);
		CHECK(put_bytes(vp, 30 * DB, seven, DB, 0) == 0 && apfs_rw_sync(&mnt, 0, NULL) == 0);
		CHECK(put_bytes(c, 40 * DB, seven, DB, 0) == 0 && on_disk(c, 40) == 7 && on_disk(vp, 40) == bytes[40 * DB]);
		vnode_put(c);
		CHECK(unlink_name(root, "e") == 0);
	}
	/* taken apart while the two are open, then written where they are (and read where they are now) */
	CHECK(on_disk(vp, 100) == bytes[100 * DB] && on_disk(dst, 100) == bytes[100 * DB]);
	CHECK(shared_blocks() != 0 && rw_part(VOLUME, "here") == 0 && shared_blocks() == 0 && !apfs_fs_shares(&VOLUME->rm_v));
	{
		const uint64_t copied = VOLUME->rm_w.copied;

		CHECK(put_bytes(vp, 200 * DB, seven, DB, 0) == 0 && put_bytes(dst, 201 * DB, seven, DB, 0) == 0 && fsync_it(vp) == 0 && fsync_it(dst) == 0);
		CHECK(VOLUME->rm_w.copied == copied);
	}
	CHECK(put_bytes(dst, 100 * DB, seven, DB, 0) == 0 && on_disk(dst, 100) == 7 && on_disk(vp, 100) == bytes[100 * DB]);
	CHECK(put_bytes(dst, 100 * DB, bytes + 100 * DB, DB, 0) == 0 && put_bytes(vp, 100 * DB, seven, DB, 0) == 0);
	CHECK(on_disk(vp, 100) == 7 && on_disk(dst, 100) == bytes[100 * DB] && put_bytes(vp, 100 * DB, bytes + 100 * DB, DB, 0) == 0);
	/* blocks that come right after those two files share are the first's alone */
	{
		vnode_t next = opened(root, "next", VREG), c = NULLVP, f = opened(root, "f", VREG);
		uint64_t p = 0, run = 0, q = 0;

		share_on();
		CHECK(put_bytes(f, 0, bytes, 64 * DB, 0) == 0 && ubc_msync(f, 0, 64 * DB, NULL, UBC_PUSHDIRTY | UBC_SYNC) == 0);
		CHECK(put_bytes(next, 0, bytes, 64 * DB, 0) == 0 && ubc_msync(next, 0, 64 * DB, NULL, UBC_PUSHDIRTY | UBC_SYNC) == 0);
		vnode_put(next);
		CHECK(unlink_name(root, "next") == 0 && apfs_rw_sync(&mnt, 0, NULL) == 0 && apfs_rw_sync(&mnt, 0, NULL) == 0);
		CHECK(clone_name(f, root, "g", &c) == 0 && apfs_fs_map(&VOLUME->rm_v, NODE(f)->n_id, 63, 1, false, &p, &run) == 0);
		VOLUME->rm_w.hint = p + 1;
		CHECK(put_bytes(f, 64 * DB, seven, DB, 0) == 0 && on_disk(f, 64) == 7);
		CHECK(apfs_fs_map(&VOLUME->rm_v, NODE(f)->n_id, 64, 1, false, &q, &run) == 0 && q == p + 1 && shared_blocks() == 64);
		vnode_put(c);
		vnode_put(f);
		CHECK(unlink_name(root, "f") == 0 && unlink_name(root, "g") == 0 && rw_part(VOLUME, "here") == 0);
	}
	/* no clone shares now; and with it on again, taken apart at the next start by boot-arg */
	vnode_put(dst);
	CHECK(clone_name(vp, root, "c", &dst) == 0 && shared_blocks() == 0);
	vnode_put(dst);
	share_on();
	CHECK(clone_name(vp, root, "d", &dst) == 0 && shared_blocks() == all / DB);
	vnode_put(dst);
	vnode_put(vp);
	unmount_it();
	apfs_rw_share = 0;
	CHECK(mount_it() == 0 && shared_blocks() == 0 && !apfs_fs_shares(&VOLUME->rm_v));
	apfs_rw_share = 1;
	for (int f = 0; f < 4; f++) {
		static const char *const names[] = { "a", "b", "c", "d" };
		uint8_t *is = malloc(all);

		memcpy(is, bytes, all);
		memset(is + 30 * DB, 7, DB);
		is_so(names[f], is, all, (f == 1 ? 201 : 200) * DB, (f == 1 ? 202 : 201) * DB, 7);
		free(is);
	}
	ALIVE();
}

/*
 * A file cloned while a program is at it (round 172, a download handed over with its last writes still to come): they are in
 * the clone. A program that never stops does not hold it up for ever, and nobody waits for a file that is written by no one.
 */
static vnode_t being_written;
static int writes_left, times_slept;

static void
write_meanwhile(const char *what)
{
	CHECK(strcmp(what, "apfs-rw-settle") == 0);
	times_slept++;
	if (writes_left != 0) {
		writes_left--;
		CHECK(put_bytes(being_written, attribute(being_written, 0), bytes, 76351, 0) == 0);
	}
}

static void
case_settled(void)
{
	vnode_t vp = opened(root, "download", VREG), dst = NULLVP;
	uint8_t *copy = malloc(sizeof(bytes));
	uint64_t size;

	for (size_t i = 0; i < sizeof(bytes); i++) {
		bytes[i] = (uint8_t)(i * 5 + i / 4096);
	}
	being_written = vp;
	for (int i = 0; i < 5; i++) {
		CHECK(put_bytes(vp, (uint64_t)i * sizeof(bytes), bytes, sizeof(bytes), 0) == 0);
	}
	/* two writes late: the clone has them */
	vp->v_writecount = 1;
	model_meanwhile = write_meanwhile;
	writes_left = 2;
	CHECK(clone_name(vp, root, "handed over", &dst) == 0);
	size = 5 * sizeof(bytes) + 2 * 76351;
	CHECK(attribute(vp, 0) == size && attribute(dst, 0) == size && writes_left == 0 && times_slept >= 5 && times_slept <= 9);
	CHECK(get_bytes(dst, size - 76351, copy, 76351) == 76351 && memcmp(copy, bytes, 76351) == 0);
	vnode_put(dst);
	/* one that writes for ever */
	writes_left = -1;
	times_slept = 0;
	CHECK(put_bytes(vp, 0, bytes, 100, 0) == 0);
	CHECK(clone_name(vp, root, "of a log", &dst) == 0);
	CHECK(attribute(dst, 0) == attribute(vp, 0) && times_slept >= 45 && times_slept <= 51);
	vnode_put(dst);
	/* a small file is not waited for, whoever writes it */
	{
		vnode_t small = opened(root, "settings", VREG);

		CHECK(put_bytes(small, 0, bytes, 448, 0) == 0);
		small->v_writecount = 1;
		times_slept = 0;
		CHECK(clone_name(small, root, "settings now", &dst) == 0 && times_slept == 0 && attribute(dst, 0) == 448);
		vnode_put(dst);
		small->v_writecount = 0;
		vnode_put(small);
	}
	/* one that stopped long ago with the file still open; and one that has closed it just now */
	model_now += 50 * NSEC_PER_MSEC;
	times_slept = 0;
	CHECK(clone_name(vp, root, "still open", &dst) == 0 && times_slept == 0);
	vnode_put(dst);
	CHECK(put_bytes(vp, 0, bytes, 100, 0) == 0);
	vp->v_writecount = 0;
	CHECK(clone_name(vp, root, "closed", &dst) == 0 && times_slept == 0);
	vnode_put(dst);
	model_meanwhile = NULL;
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
	CHECK(rw_changed(VOLUME, NODE(vp), apfs_fs_setxattr(&VOLUME->rm_v, NODE(vp)->n_id, "a", "b", 1, 0), "") == ENOENT);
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

/* The list of the files that may have pages to write is whole; when all are out, only what is mapped is in it */
static void
listed(void)
{
	struct apfs_rwmount *rm = VOLUME;
	struct apfs_rwnode **end = &rm->rm_marked;
	uint64_t last = 0;
	uint32_t n = 0;

	for (struct apfs_rwnode *node = rm->rm_marked; node != NULL; node = node->n_mark_next, n++) {
		CHECK(node->n_marked && node->n_mark_order > last && NODE(node->n_vp) == node);
		CHECK(node->n_mapped == node->n_vp->mapped && (node->n_mapped || node->n_late));
		last = node->n_mark_order;
		end = &node->n_mark_next;
	}
	CHECK(rm->rm_marked_end == end && rm->rm_nmarked == n && rm->rm_missed == 0);
	for (vnode_t vp = vnodes; vp != NULL; vp = vp->next) {
		CHECK(vp->hold == 0 && (!vp->mapped || NODE(vp)->n_marked));
	}
}

static vnode_t meanwhile_vp;
static int meanwhile_does;

/* Another thread's write, or its store and munmap(2), as soon as the file's pages are out and before the list is looked at */
static void
meanwhile(vnode_t vp)
{
	const int what = meanwhile_does;

	if (vp != meanwhile_vp || what == 0) {
		return;
	}
	meanwhile_does = 0;
	if (what == 1) {
		CHECK(put_bytes(vp, 5, "meanwhile", 9, 0) == 0);
	} else {
		store(vp, 5, "meanwhile", 9);
		unmap_file(vp);
	}
}

static void
sync_as_it_grows(vnode_t vp)
{
	if (vp == meanwhile_vp) {
		meanwhile_vp = NULL;
		CHECK(apfs_rw_sync(&mnt, 0, NULL) == 0);
	}
}

/* Round 161: a commit and sync(2) ask for the pages of the files that may have some, and never miss one */
static void
case_listed(void)
{
	struct apfs_rwmount *rm;
	vnode_t vp[60], a, b;
	uint8_t got[32];
	char name[16];

	/* sixty files that are there, and nothing to write: nobody is asked; three are written: three are */
	for (int i = 0; i < 60; i++) {
		(void)snprintf(name, sizeof(name), "r%d", i);
		vp[i] = opened(root, name, VREG);
		CHECK(put_bytes(vp[i], 0, "0123456789abcdefghij", 20, 0) == 0);
	}
	rm = VOLUME;
	CHECK(rm->rm_nmarked == 60 && apfs_rw_sync(&mnt, 0, NULL) == 0 && rm->rm_nmarked == 0 && dirty_pages() == 0);
	msyncs = 0;
	CHECK(apfs_rw_sync(&mnt, 0, NULL) == 0 && msyncs == 0);
	for (int i = 10; i < 40; i += 10) {
		CHECK(put_bytes(vp[i], 3, "XYZ", 3, 0) == 0 && put_bytes(vp[i], 9, "W", 1, 0) == 0);
	}
	CHECK(rm->rm_nmarked == 3 && apfs_rw_sync(&mnt, 0, NULL) == 0 && msyncs == 3 && rm->rm_nmarked == 0 && dirty_pages() == 0);
	listed();
	/* a mapping nobody can write through is none; one that somebody can stays in the list, and so does what was stored last */
	{
		struct vnop_mmap_args m = { .a_vp = vp[1], .a_fflags = 1 };

		CHECK(apfs_rw_mmap(&m) == 0 && rm->rm_nmarked == 0);
	}
	map_file(vp[2]), map_file(vp[3]), map_file(vp[3]);
	CHECK(rm->rm_nmarked == 2 && apfs_rw_sync(&mnt, 0, NULL) == 0 && rm->rm_nmarked == 2);
	store(vp[2], 5, "mapped", 6), store(vp[3], 5, "MAPPED", 6);
	unmap_file(vp[3]);
	CHECK(rm->rm_nmarked == 2 && apfs_rw_sync(&mnt, 0, NULL) == 0 && dirty_pages() == 0);
	listed();
	CHECK(rm->rm_nmarked == 1 && NODE(vp[2])->n_marked);
	store(vp[2], 5, "again!", 6);
	CHECK(apfs_rw_sync(&mnt, 0, NULL) == 0 && dirty_pages() == 0);
	/* written again while its pages go out, or stored into and unmapped: it stays for the next time */
	pushed = meanwhile;
	for (int what = 1; what <= 2; what++) {
		meanwhile_vp = what == 1 ? vp[4] : vp[2];
		meanwhile_does = what;
		CHECK(what == 2 || put_bytes(vp[4], 0, "4", 1, 0) == 0);
		CHECK(apfs_rw_sync(&mnt, 0, NULL) == 0 && meanwhile_does == 0 && rm->rm_nmarked == 3 - (uint32_t)what && dirty_pages() == 1);
		CHECK(NODE(meanwhile_vp)->n_marked && apfs_rw_sync(&mnt, 0, NULL) == 0 && dirty_pages() == 0);
	}
	pushed = NULL;
	CHECK(rm->rm_nmarked == 0);
	/*
	 * Round 163: a file in the list grows, and a commit comes when its new pages are in memory and its length does not say so:
	 * it pushes the file as long as it was. The file is in the list afterwards, for the pages past that.
	 */
	lengthened = sync_as_it_grows;
	CHECK(put_bytes(vp[45], 0, "4", 1, 0) == 0);
	meanwhile_vp = vp[45];
	CHECK(put_bytes(vp[45], PAGE_SIZE + 7, "longer", 6, 0) == 0 && meanwhile_vp == NULL && dirty_pages() != 0 && NODE(vp[45])->n_marked);
	lengthened = NULL;
	CHECK(apfs_rw_sync(&mnt, 0, NULL) == 0 && dirty_pages() == 0 && rm->rm_nmarked == 0);
	/* files that go while they are in it: the first, one in the middle, the last; and one more after them */
	for (int i = 50; i < 60; i++) {
		CHECK(put_bytes(vp[i], 0, "gone", 4, 0) == 0);
	}
	for (int i = 50; i < 60; i += i == 50 ? 4 : 5) {
		vnode_put(vp[i]);
		vnode_end(vp[i]);
	}
	CHECK(rm->rm_nmarked == 7 && put_bytes(vp[5], 0, "five", 4, 0) == 0 && rm->rm_nmarked == 8);
	msyncs = 0;
	CHECK(apfs_rw_sync(&mnt, 0, NULL) == 0 && msyncs == 8 && dirty_pages() == 0);
	listed();
	/* no room for a page: its file stays until there is, and is out then */
	CHECK(set_size(vp[6], 4 * PAGE_SIZE) == 0);
	map_file(vp[6]);
	fill("big", APFS_RW_RESERVE_DATA - 60);
	store(vp[6], 2 * PAGE_SIZE, "late", 4);
	unmap_file(vp[6]);
	CHECK(apfs_rw_sync(&mnt, 0, NULL) == 0 && dirty_pages() == 1 && NODE(vp[6])->n_marked);
	CHECK(unlink_name(root, "big") == 0 && apfs_rw_sync(&mnt, 0, NULL) == 0 && dirty_pages() == 0);
	CHECK(fsync_it(vp[6]) == 0 && apfs_rw_sync(&mnt, 0, NULL) == 0);
	listed();
	CHECK(rm->rm_nmarked == 0);
	/* a page nobody told of is found when all files are looked at, and said; not before, and not when nothing changed since */
	store((vp[7]->mapped = true, vp[7]), 1, "lost", 4);
	vp[7]->mapped = false;
	CHECK(rm->rm_ops != rm->rm_walk_ops && apfs_rw_sync(&mnt, 0, NULL) == 0 && dirty_pages() == 1 && rm->rm_missed == 0 && rm->rm_n_walk == 0);
	model_now += 301 * NSEC_PER_SEC;
	msyncs = 0;
	CHECK(apfs_rw_sync(&mnt, 0, NULL) == 0 && dirty_pages() == 0 && rm->rm_missed == 1 && rm->rm_n_walk == 1 && msyncs >= 57);
	model_now += 301 * NSEC_PER_SEC;
	rm->rm_walk_ops = rm->rm_ops;
	CHECK(apfs_rw_sync(&mnt, 0, NULL) == 0 && rm->rm_n_walk == 1);
	/* (round 165, boot 177) nor is one whose pages went out by themselves and that was cut to nothing afterwards, a database's log */
	CHECK(set_size(vp[10], 0) == 0 && apfs_rw_sync(&mnt, 0, NULL) == 0 && !NODE(vp[10])->n_marked);
	NODE(vp[10])->n_written = true;
	/* a file that is in the list is not one it missed */
	CHECK(put_bytes(vp[8], 0, "eight", 5, 0) == 0);
	map_file(vp[9]);
	store(vp[9], 0, "nine!", 5);
	CHECK(apfs_rw_sync(&mnt, 0, NULL) == 0 && rm->rm_n_walk == 2 && rm->rm_missed == 1);
	unmap_file(vp[9]);
	/* the phone goes off: all of them, whatever the time */
	store((vp[7]->mapped = true, vp[7]), 10, "last", 4);
	vp[7]->mapped = false;
	CHECK(put_bytes(vp[8], 5, "8", 1, 0) == 0);
	apfs_rw_sync_all();
	CHECK(dirty_pages() == 0 && rm->rm_n_walk == 3 && !rm->rm_dirty);
	/* b2l_apfs_marks=0: every file, every time, as before */
	apfs_rw_marks = 0;
	msyncs = 0;
	CHECK(put_bytes(vp[8], 6, "8", 1, 0) == 0 && apfs_rw_sync(&mnt, 0, NULL) == 0 && msyncs >= 56 && dirty_pages() == 0 && rm->rm_missed == 2);
	apfs_rw_marks = 1;
	CHECK(apfs_rw_sync(&mnt, 0, NULL) == 0);
	for (int i = 0; i < 60; i++) {
		if (i != 50 && i != 54 && i != 59) {
			vnode_put(vp[i]);
		}
	}
	/* and all of it is there without power */
	crash();
	CHECK(mount_it() == 0);
	a = opened(root, "r2", VREG), b = opened(root, "r4", VREG);
	CHECK(get_bytes(a, 0, got, 20) == 20 && memcmp(got, "01234meanwhileefghij", 20) == 0);
	CHECK(get_bytes(b, 0, got, 20) == 20 && memcmp(got, "41234meanwhileefghij", 20) == 0);
	vnode_put(a), vnode_put(b);
	a = opened(root, "r3", VREG), b = opened(root, "r54", VREG);
	CHECK(get_bytes(a, 0, got, 20) == 20 && memcmp(got, "01234MAPPEDbcdefghij", 20) == 0);
	CHECK(get_bytes(b, 0, got, 20) == 20 && memcmp(got, "gone456789abcdefghij", 20) == 0);
	vnode_put(a), vnode_put(b);
	a = opened(root, "r7", VREG), b = opened(root, "r9", VREG);
	CHECK(get_bytes(a, 0, got, 20) == 20 && memcmp(got, "0lost56789lastefghij", 20) == 0);
	CHECK(get_bytes(b, 0, got, 20) == 20 && memcmp(got, "nine!56789abcdefghij", 20) == 0);
	vnode_put(a), vnode_put(b);
	ALIVE();
}

/* ---- files sealed under the unlock code (round 179) ---- */

static const uint32_t none_class = PROTECTION_CLASS_D;
static char answer[4096], paper[B2L_VAULT_TEXT], written_down[B2L_VAULT_TEXT];

/* The console's word, and how its answer begins (after "vault: ") */
static bool
vault(const char *verb, const char *arg, const char *says)
{
	apfs_rw_vault("/private/var", verb, arg, answer, sizeof(answer), paper);
	if (paper[0] != 0) {
		memcpy(written_down, paper, sizeof(paper));
	}
	return strncmp(answer, "vault: ", 7) == 0 && strncmp(answer + 7, says, strlen(says)) == 0;
}

static bool wipe_little;        /* (the free blocks at the container's end alone: the others are as many and no different) */

/* The vault's thread, as long as it has something to do; how often it had to wait for longer */
static uint32_t
vault_works(void)
{
	uint32_t waits = 0;

	for (uint32_t ms, steps = 0; (ms = rw_vault_step(VOLUME)) != 0; steps++) {
		CHECK(steps < 100000);
		if (wipe_little && VOLUME->rm_vault.head.state == B2L_VAULT_WIPING) {
			VOLUME->rm_vault.at = MAX(VOLUME->rm_vault.at, disk_blocks - 4096);
		}
		model_now += (uint64_t)ms * NSEC_PER_MSEC;
		if (ms > 1000) {
			return ++waits;
		}
		if (power_gone) {
			break;
		}
	}
	return waits;
}

/* Is WHAT (16 bytes that are nowhere else) on the device as it is? */
static uint32_t
found_on_disk(const void *what)
{
	uint32_t n = 0;

	for (uint64_t at = 0; at < disk_blocks * DB; at += 16) {
		n += memcmp(disk + at, what, 16) == 0;
	}
	return n;
}

static struct apfs_fs_sealed
sealed_now(void)
{
	struct apfs_fs_sealed s;
	uint64_t at = 0;

	memset(&s, 0, sizeof(s));
	do {
		CHECK(apfs_fs_sealed(&VOLUME->rm_v, &at, 1 + rnd(50), false, &s) == 0);
	} while (at != 0);
	return s;
}

static int
open_it(vnode_t vp)
{
	struct vnop_open_args a = { .a_vp = vp };

	return apfs_rw_open(&a);
}

static int
change_class(vnode_t vp, uint32_t pclass)
{
	struct vnode_attr va;
	struct vnop_setattr_args a = { .a_vp = vp, .a_vap = &va };

	VATTR_INIT(&va);
	VATTR_SET(&va, va_dataprotect_class, pclass);
	return apfs_rw_setattr(&a);
}

static void
start_again(bool entered)
{
	CHECK(apfs_rw_sync(&mnt, 0, NULL) == 0);
	crash();
	locked_start();
	CHECK(mount_it() == 0);
	if (entered) {
		enter_code();
	}
}

static const char secret[17] = "a word of mine!!", open_word[17] = "a word for all!!", long_word[17] = "in an attribute!", old_word[17] = "before the vault";

static vnode_t
with_words(vnode_t dvp, const char *name, const char *word, uint32_t n)
{
	vnode_t vp = opened(dvp, name, VREG);

	for (uint32_t i = 0; i < n; i++) {
		bytes[i] = (uint8_t)word[i % 16];
	}
	CHECK(put_bytes(vp, 0, bytes, n, 0) == 0);
	return vp;
}

static bool
has_words(vnode_t vp, const char *word, uint32_t n)
{
	static uint8_t b[1 << 20];

	if (get_bytes(vp, 0, b, sizeof(b)) != (int64_t)n) {
		return false;
	}
	for (uint32_t i = 0; i < n; i++) {
		if (b[i] != (uint8_t)word[i % 16]) {
			return false;
		}
	}
	return true;
}

/*
 * From a volume without a code to one with its files sealed, through starts, and back: what is on the device, what can be read and when.
 */
static void
case_vault(void)
{
	vnode_t folder = opened(root, "mine", VDIR), vp, dst, all, kernels;
	static uint8_t attr[9000], b[9000];
	struct apfs_fs_sealed s;
	size_t n;

	set_class(folder, PROTECTION_CLASS_C);
	vp = with_words(folder, "old", old_word, 300000);
	for (uint32_t i = 0; i < sizeof(attr); i++) {
		attr[i] = (uint8_t)long_word[i % 16];
	}
	CHECK(set_attribute(vp, "long", attr, sizeof(attr)) == 0 && set_attribute(vp, "short", "value", 5) == 0);
	all = with_words(root, "everybody's", open_word, 100000);
	kernels = with_words(folder, ".b2l-code", open_word, 8192);
	CHECK(class_of(kernels) == PROTECTION_CLASS_C);
	CHECK(apfs_rw_sync(&mnt, 0, NULL) == 0);

	/* no code: not to be had. And nothing at all without the word */
	CHECK(vault("status", "", "off\n") && strstr(answer, "class C (protected): 2 files") != NULL);
	CHECK(vault("on", "encrypt", "there is no unlock code") && vault("off", "decrypt", "it is not on") && vault("key", "", "it is not on"));
	code_set = code_entered = true;
	processor_has_aes = false;
	CHECK(vault("on", "encrypt", "this processor"));
	processor_has_aes = true;
	CHECK(vault("on", "", "this seals your files") && vault("on", "yes", "this seals your files") && paper[0] == 0);
	apfs_rw_vault_on = 0;
	CHECK(vault("on", "encrypt", "b2l_vault=0"));
	apfs_rw_vault_on = 1;
	{
		struct apfs_superblock *vsb = VSBW(VOLUME);

		CHECK(!VOLUME->rm_vault.there && !(vsb->apfs_incompatible_features & APFS_INCOMPAT_B2L_SEALED));
		s = sealed_now();
		for (int c = 0; c < 9; c++) {
			CHECK(s.blocks[c][1] == 0);
		}
	}
	/* (a device that does not seal what it is told to: found out before anything depends on it) */
	dead_seal = true;
	CHECK(vault("on", "encrypt", "refused (5)") && paper[0] == 0 && !VOLUME->rm_vault.there);
	dead_seal = false;

	CHECK(vault("on", "encrypt", "it is on") && strlen(paper) == 44 && vault("on", "encrypt", "it is on") && paper[0] == 0);
	/* what is written from now on is sealed, what was there is not yet */
	dst = with_words(folder, "new", secret, 200000);
	CHECK(apfs_rw_sync(&mnt, 0, NULL) == 0 && found_on_disk(secret) == 0 && found_on_disk(old_word) != 0 && found_on_disk(long_word) != 0);
	CHECK(has_words(dst, secret, 200000) && has_words(vp, old_word, 300000));
	vnode_put(dst);
	CHECK(vault_works() == 0 && VOLUME->rm_vault.head.state == B2L_VAULT_ON);
	s = sealed_now();
	CHECK(s.wrong == 0 && s.files[3] == 3 && s.blocks[3][1] == 74 + 3 + 49 && s.blocks[3][0] == 2 && s.blocks[8][1] == 0 && s.blocks[4][1] == 0);
	CHECK(apfs_rw_sync(&mnt, 0, NULL) == 0);
	/* (the free blocks were written over: nothing of it is anywhere any more) */
	CHECK(found_on_disk(secret) == 0 && found_on_disk(old_word) == 0 && found_on_disk(long_word) == 0 && found_on_disk(open_word) != 0);
	CHECK(has_words(vp, old_word, 300000) && attr_size(vp, "long", 0, &n) == 0 && n == sizeof(attr) && attr_size(vp, "short", 0, &n) == 0 && n == 5);
	vnode_put(vp);
	vnode_put(all);
	vnode_put(kernels);
	vnode_put(folder);

	/* the phone starts: until the code is entered the protected files can be seen, renamed and deleted, and not opened */
	start_again(false);
	folder = opened(root, "mine", VDIR);
	vp = opened(folder, "old", VREG);
	all = opened(root, "everybody's", VREG);
	kernels = opened(folder, ".b2l-code", VREG);
	CHECK(open_it(vp) == EPERM && attribute(vp, 0) == 300000 && open_it(all) == 0 && has_words(all, open_word, 100000));
	CHECK(open_it(kernels) == 0 && has_words(kernels, open_word, 8192) && put_bytes(kernels, 0, open_word, 16, IO_SYNC) == 0);
	CHECK(set_size(vp, 5) == EPERM && set_size(vp, 0) == EPERM && make(folder, "another", VREG, &dst) == EPERM && clone_name(vp, root, "x", &dst) == EPERM);
	CHECK(change_class(vp, none_class) == EPERM && change_class(all, PROTECTION_CLASS_C) == EPERM && class_of(vp) == PROTECTION_CLASS_C);
	{
		struct uio u = { .p = b, .resid = sizeof(b) };
		struct vnop_getxattr_args g = { .a_vp = vp, .a_name = "long", .a_uio = &u };

		CHECK(apfs_rw_getxattr(&g) == EPERM && set_attribute(vp, "long", attr, sizeof(attr)) == EPERM && set_attribute(vp, "short", "other", 5) == 0);
	}
	CHECK(get_bytes(vp, 0, b, 100) == -EPERM);              /* (who has it open all the same gets nothing) */
	CHECK(rename_names(folder, "old", folder, "renamed", 0) == 0 && unlink_name(folder, "new") == 0);
	CHECK(vault("status", "", "on; SHUT") && vault("off", "decrypt", "it is shut") && vault("paper", "", "it is shut"));
	CHECK(strstr(answer, "before") == NULL && vault("status", "", "on") && strstr(answer, "before the code: a program, class 3") != NULL);
	ALIVE();
	/* (with the number on paper; one that was not copied right, or another's, does not) */
	{
		char text[B2L_VAULT_TEXT];

		memcpy(text, written_down, sizeof(text));
		text[7] = text[7] == 'A' ? 'B' : 'A';
		CHECK(vault("key", text, "that number was not copied right") && vault("key", "", "that number was not copied right"));
	}
	enter_code();
	CHECK(open_it(vp) == 0 && has_words(vp, old_word, 300000) && vault("status", "", "on; open") && !apfs_rw_early);
	{
		struct uio u = { .p = b, .resid = sizeof(b) };
		struct vnop_getxattr_args g = { .a_vp = vp, .a_name = "long", .a_uio = &u };

		CHECK(apfs_rw_getxattr(&g) == 0 && memcmp(b, attr, sizeof(b)) == 0);
	}
	/* the classes changed: the bytes with them, in one transaction; mapped to be written: the one that matters is refused */
	CHECK(change_class(all, PROTECTION_CLASS_C) == 0 && vault_works() == 0 && has_words(all, open_word, 100000));
	s = sealed_now();
	CHECK(s.wrong == 0 && s.blocks[3][1] == 74 + 3 + 25);
	map_file(vp);
	store(vp, 32, "stored", 6);
	CHECK(change_class(vp, none_class) == EBUSY && class_of(vp) == PROTECTION_CLASS_C);
	unmap_file(vp);
	CHECK(change_class(vp, none_class) == 0 && class_of(vp) == none_class && apfs_rw_sync(&mnt, 0, NULL) == 0 && found_on_disk(old_word) != 0);
	CHECK(get_bytes(vp, 32, b, 6) == 6 && memcmp(b, "stored", 6) == 0 && put_bytes(vp, 32, old_word, 6, 0) == 0);
	map_file(vp);
	CHECK(change_class(vp, PROTECTION_CLASS_C) == 0 && class_of(vp) == PROTECTION_CLASS_C && VOLUME->rm_vault.head.state == B2L_VAULT_SEALING);
	CHECK(vault_works() == 1);      /* (in use: later) */
	unmap_file(vp);
	CHECK(vault_works() == 0 && VOLUME->rm_vault.head.state == B2L_VAULT_ON && sealed_now().wrong == 0);
	CHECK(apfs_rw_sync(&mnt, 0, NULL) == 0 && found_on_disk(old_word) == 0 && has_words(vp, old_word, 300000));
	vnode_put(vp);
	vnode_put(all);
	vnode_put(kernels);
	vnode_put(folder);

	/* the code forgotten: the key store begins anew, and the number on paper opens it, now and from then on the code does */
	class_key[3]++;
	start_again(true);
	folder = opened(root, "mine", VDIR);
	vp = opened(folder, "renamed", VREG);
	CHECK(strstr(model_log, "its keys are new ones") != NULL && open_it(vp) == EPERM && vault("status", "", "on; SHUT"));
	CHECK(vault("key", written_down, "open") && open_it(vp) == 0 && has_words(vp, old_word, 300000));
	{
		char before[B2L_VAULT_TEXT];

		memcpy(before, written_down, sizeof(before));
		CHECK(vault("paper", "", "the number on paper is this") && strlen(paper) == 44 && strcmp(before, written_down) != 0);
		vnode_put(vp);
		vnode_put(folder);
		start_again(false);
		CHECK(vault("key", before, "refused (13)") && vault("key", written_down, "open"));
	}
	start_again(true);
	folder = opened(root, "mine", VDIR);
	vp = opened(folder, "renamed", VREG);
	CHECK(open_it(vp) == 0 && has_words(vp, old_word, 300000));

	/* one head damaged, then the other: either is enough */
	for (int which = 0; which < 2; which++) {
		struct b2l_vault_head h;

		rw_lock(VOLUME);
		rw_begin(VOLUME);
		apfs_fs_vault_head(&VOLUME->rm_v, 0, (uint8_t *)&h);
		CHECK(b2l_vault_whole(&h));
		h.code[5] ^= 1;
		if (which == 0) {
			memcpy(VOLUME->rm_v.vsb + 4096 - sizeof(h), &h, sizeof(h));
			VOLUME->rm_w.changes++;
			CHECK(rw_changed(VOLUME, NULL, 0, "damage") == 0);
		} else {
			uint8_t whole[256];

			memcpy(whole, VOLUME->rm_v.vsb + 4096 - sizeof(h), sizeof(h));
			CHECK(rw_changed(VOLUME, NULL, apfs_fs_set_vault_head(&VOLUME->rm_v, (uint8_t *)&h), "damage") == 0);
			memcpy(VOLUME->rm_v.vsb + 4096 - sizeof(h), whole, sizeof(h));
		}
		rw_unlock(VOLUME);
		vnode_put(vp);
		vnode_put(folder);
		start_again(true);
		CHECK(strstr(model_log, which == 0 ? "first DAMAGED, second whole" : "first whole, second DAMAGED") != NULL);
		folder = opened(root, "mine", VDIR);
		vp = opened(folder, "renamed", VREG);
		CHECK(open_it(vp) == 0 && has_words(vp, old_word, 300000));
		CHECK(vault("paper", "", "the number on paper is this"));       /* (both are written) */
	}

	/* the way out */
	CHECK(vault("off", "", "every file is written in the clear again") && vault("off", "decrypt", "the files are being opened"));
	dst = with_words(folder, "new", secret, 200000);
	CHECK(vault("on", "encrypt", "it is being switched off"));
	CHECK(vault_works() == 0 && !VOLUME->rm_vault.there && vault("status", "", "off\n") && has_words(vp, old_word, 300000));
	s = sealed_now();
	for (int c = 0; c < 9; c++) {
		CHECK(s.blocks[c][1] == 0);
	}
	vnode_put(dst);
	vnode_put(vp);
	vnode_put(folder);
	start_again(false);                                     /* (and a start needs nothing) */
	CHECK(!VOLUME->rm_vault.there && !(VSBW(VOLUME)->apfs_incompatible_features & APFS_INCOMPAT_B2L_SEALED));
	folder = opened(root, "mine", VDIR);
	vp = opened(folder, "renamed", VREG);
	CHECK(open_it(vp) == 0 && has_words(vp, old_word, 300000));
	for (uint32_t i = 4096 - 256; i < 4096; i++) {
		CHECK(VOLUME->rm_v.vsb[i] == 0);
	}
	code_set = apfs_rw_early = false;
	vnode_put(vp);
	vnode_put(folder);
	ALIVE();
}

/* What is not a plain file with its blocks in a row, sealed: compressed ones, one with holes, cut and lengthened, clones, the swap */
static void
case_kinds(void)
{
	static const struct { uint32_t kind, size; } all[] = { { 7, 2500 }, { 4, 200000 }, { 8, 200000 }, { 10, 65536 }, { 12, 300000 } };
	static uint8_t b[400000];
	const uint64_t size = 8ull << 20;
	vnode_t vp, dst, other;
	struct page *pg;

	for (size_t i = 0; i < sizeof(plain_bytes); i++) {
		plain_bytes[i] = (uint8_t)(rnd(256));
	}
	rw_lock(VOLUME);
	apfs_fs_set_shares(&VOLUME->rm_v, true);
	rw_mark_dirty(VOLUME);
	rw_unlock(VOLUME);
	for (int i = 0; i < 5; i++) {
		char name[16];

		(void)snprintf(name, sizeof(name), "p%d", i);
		vp = packed_file(name, all[i].kind, all[i].size);
		set_class(vp, PROTECTION_CLASS_C);
		vnode_put(vp);
	}
	vp = opened(root, "holes", VREG);
	set_class(vp, PROTECTION_CLASS_C);
	CHECK(put_bytes(vp, 100000, secret, 16, 0) == 0 && put_bytes(vp, 3000000, secret, 16, 0) == 0);
	vnode_put(vp);
	code_set = code_entered = true;
	CHECK(vault("on", "encrypt", "it is on") && vault_works() == 0 && sealed_now().wrong == 0);

	/* a clone has the same sealed blocks; each of the two goes its own way, and is cut and lengthened as ever */
	vp = opened(root, "holes", VREG);
	CHECK(attribute(vp, 2) <= 8 && clone_name(vp, root, "twin", &dst) == 0 && apfs_rw_sync(&mnt, 0, NULL) == 0);
	CHECK(put_bytes(dst, 100016, secret, 16, 0) == 0 && get_bytes(vp, 100000, b, 40) == 40 && memcmp(b, secret, 16) == 0 && b[16] == 0);
	CHECK(set_size(dst, 100008) == 0 && set_size(dst, 100032) == 0 && apfs_rw_sync(&mnt, 0, NULL) == 0);
	CHECK(get_bytes(dst, 100000, b, 100) == 32 && memcmp(b, secret, 8) == 0 && b[8] == 0 && b[31] == 0);
	CHECK(get_bytes(vp, 2999990, b, 100) == 26 && b[9] == 0 && memcmp(b + 10, secret, 16) == 0);
	CHECK(found_on_disk(secret) == 0 && sealed_now().wrong == 0);
	/* (and where the class of the one is changed the other's blocks stay as they are) */
	CHECK(change_class(dst, none_class) == 0 && vault_works() == 0 && sealed_now().wrong == 0 && apfs_rw_sync(&mnt, 0, NULL) == 0);
	CHECK(get_bytes(vp, 100000, b, 16) == 16 && memcmp(b, secret, 16) == 0 && found_on_disk(secret) == 0);
	vnode_put(vp);
	vnode_put(dst);

	/* a start: how a compressed file is kept cannot be read either, and is when the code was entered, by who met it before too */
	start_again(false);
	other = opened(root, "p4", VREG);
	CHECK(open_it(other) == EPERM && get_bytes(other, 0, b, 100) == -EPERM && flags_of(other) == (UF_COMPRESSED | UF_NODUMP));
	CHECK(chflags_it(other, UF_NODUMP) == EPERM && clone_name(other, root, "no", &dst) == EPERM && put_bytes(other, 5, "x", 1, 0) == EPERM);
	CHECK(flags_of(other) == (UF_COMPRESSED | UF_NODUMP));
	ALIVE();

	/* the swap of a start with a vault: its pages go out sealed, whoever holds the volume's lock */
	vp = opened(root, "swapfile0", VREG);
	privileged = true;
	CHECK(set_aside(vp, size, IO_NOZEROFILL, NULL) == 0 && NODE(vp)->n_fixed != NULL && NODE(vp)->n_swap_sealed);
	vp->swap = true;
	lock_busy = true;
	{
		struct vnop_pageout_args a = { .a_vp = vp, .a_pl = vp, .a_f_offset = 40 * PAGE_SIZE, .a_size = PAGE_SIZE };

		CHECK(page_get(vp, 40, size, true, &pg) == 0);
		for (uint32_t i = 0; i < PAGE_SIZE; i++) {
			pg->data[i] = (uint8_t)open_word[i % 16];
		}
		pg->dirty = true;
		CHECK(apfs_rw_pageout(&a) == 0 && !pg->dirty);
	}
	lock_busy = privileged = false;
	CHECK(apfs_rw_sync(&mnt, 0, NULL) == 0 && found_on_disk(open_word) == 0);
	forget(vp);
	CHECK(page_get(vp, 40, size, false, &pg) == 0);
	for (uint32_t i = 0; i < PAGE_SIZE; i++) {
		CHECK(pg->data[i] == (uint8_t)open_word[i % 16]);
	}
	vp->swap = false;
	vnode_put(vp);
	CHECK(unlink_name(root, "swapfile0") == 0);

	enter_code();
	CHECK(open_it(other) == 0);
	is_plain_bytes(other, all[4].size);
	vnode_put(other);
	for (int i = 0; i < 5; i++) {
		char name[16];

		(void)snprintf(name, sizeof(name), "p%d", i);
		vp = opened(root, name, VREG);
		CHECK(open_it(vp) == 0);
		is_plain_bytes(vp, all[i].size);
		vnode_put(vp);
	}
	/* unpacked by who writes to it, and then as sealed as it was */
	vp = opened(root, "p4", VREG);
	CHECK(put_bytes(vp, 70000, secret, 16, 0) == 0 && flags_of(vp) == UF_NODUMP && apfs_rw_sync(&mnt, 0, NULL) == 0);
	CHECK(found_on_disk(secret) == 0 && sealed_now().wrong == 0);
	vnode_put(vp);
	CHECK(vault("off", "decrypt", "the files are being opened") && vault_works() == 0 && !VOLUME->rm_vault.there);
	vp = opened(root, "p3", VREG);
	is_plain_bytes(vp, all[3].size);
	vnode_put(vp);
	code_set = apfs_rw_early = false;
	ALIVE();
}

/*
 * The power gone after every single write of a vault switched on, of its files sealed, and of the way back: nothing is lost, whether the
 * volume has a vault then or not, and what was begun comes to its end.
 */
static void
case_cuts(void)
{
	static const struct { const char *name; uint32_t pclass, n; } f[] = {
		{ "one", PROTECTION_CLASS_C, 30000 }, { "two", 1, 9000 }, { "three", PROTECTION_CLASS_D, 20000 }, { "four", 2, 100 }, { "five", PROTECTION_CLASS_C, 66000 },
	};
	uint8_t *const save = malloc(disk_blocks * DB);
	static uint8_t attr[9000], b[9000];
	uint32_t cut = 1, with = 0, without = 0, states[B2L_VAULT_OPENING + 1] = { 0 };
	vnode_t vp, hole;

	for (uint32_t i = 0; i < 5; i++) {
		vp = opened(root, f[i].name, VREG);
		set_class(vp, f[i].pclass);
		vnode_put(vp);
		vnode_put(with_words(root, f[i].name, i % 2 ? old_word : secret, f[i].n));
	}
	memset(attr, 'x', sizeof(attr));
	vp = opened(root, "two", VREG);
	CHECK(set_attribute(vp, "long", attr, sizeof(attr)) == 0);
	hole = opened(root, "hole", VREG);
	set_class(hole, PROTECTION_CLASS_C);
	CHECK(put_bytes(hole, 200000, "the end", 7, 0) == 0);
	CHECK(rw_commit(VOLUME, true) == 0);
	rw_lock(VOLUME);
	apfs_fs_set_shares(&VOLUME->rm_v, true);
	rw_mark_dirty(VOLUME);
	rw_unlock(VOLUME);
	vnode_put(vp);
	vp = opened(root, "five", VREG);
	CHECK(clone_name(vp, root, "six", &vp) == 0);           /* (five's blocks) */
	vnode_put(vp);
	vnode_put(hole);
	CHECK(apfs_rw_sync(&mnt, 0, NULL) == 0);
	code_set = true;
	crash();
	memcpy(save, stable, disk_blocks * DB);
	quiet = true;
	apfs_rw_grave_ms = 0;
	wipe_little = true;
	for (bool gone = true; gone; cut++) {
		memcpy(disk, save, disk_blocks * DB);
		memcpy(stable, save, disk_blocks * DB);
		model_log[0] = 0;
		code_entered = true;
		written_down[0] = 0;
		CHECK(mount_it() == 0);
		power_left = cut;
		CHECK(vault("on", "encrypt", "it is on"));
		(void)vault_works();
		vnode_put(with_words(root, "seven", open_word, 5000));
		CHECK(apfs_rw_sync(&mnt, 0, NULL) == 0);
		if (!power_gone && VOLUME->rm_vault.head.state == B2L_VAULT_ON) {
			CHECK(vault("off", "decrypt", "the files are being opened"));
			(void)vault_works();
		}
		gone = power_gone;
		crash();
		locked_start();
		CHECK(mount_it() == 0);
		if (VOLUME->rm_vault.there) {
			with++;
			states[VOLUME->rm_vault.head.state]++;
			vp = opened(root, "one", VREG);
			CHECK(open_it(vp) == EPERM);
			vnode_put(vp);
			if (cut % 3 == 0) {
				class_key[0]++;
				enter_code();
				CHECK(vault("key", written_down, "open"));
			} else {
				enter_code();
			}
		} else {
			without++;
			code_entered = true;
		}
		for (int again = 0; again < 2; again++) {
			for (uint32_t i = 0; i < 5; i++) {
				vp = opened(root, f[i].name, VREG);
				CHECK(class_of(vp) == f[i].pclass && open_it(vp) == 0 && has_words(vp, i % 2 ? old_word : secret, f[i].n));
				if (i == 1) {
					struct uio u = { .p = b, .resid = sizeof(b) };
					struct vnop_getxattr_args g = { .a_vp = vp, .a_name = "long", .a_uio = &u };

					CHECK(apfs_rw_getxattr(&g) == 0 && memcmp(b, attr, sizeof(b)) == 0);
				}
				vnode_put(vp);
			}
			vp = opened(root, "six", VREG);
			CHECK(open_it(vp) == 0 && has_words(vp, secret, 66000));
			vnode_put(vp);
			hole = opened(root, "hole", VREG);
			CHECK(attribute(hole, 0) == 200007 && get_bytes(hole, 199990, b, 100) == 17 && memcmp(b + 10, "the end", 7) == 0 && attribute(hole, 2) <= 4);
			vnode_put(hole);
			CHECK(vault_works() == 0 && sealed_now().wrong == 0);
		}
		ALIVE();
		CHECK(apfs_rw_sync(&mnt, 0, NULL) == 0);
		crash();
	}
	fprintf(stdout, "the power cut %u times, up to write %u: %u times there was a vault then (sealing %u, writing over %u, on %u, opening %u), %u times none",
	    with + without, cut, with, states[1], states[2], states[3], states[4], without);
	quiet = false;
	code_entered = true;
	CHECK(mount_it() == 0);
	enter_code();
	free(save);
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
static uint64_t counts[8], stores;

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

static bool cloning;    /* clones share their blocks (round 176) */
static bool sealing;    /* a vault, switched on and off, and files that change their class (round 179) */
static uint64_t class_changes, class_refused;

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
	} else if (what < 7 && m->size != 0) {
		const uint32_t off = rnd(m->size), some = 1 + rnd(40000), n = MIN(some, m->size - off);
		uint64_t p = 0, run = 0, b = off / 4096;

		/* through a mapping, where the file has its blocks (nobody promises a store any); it may stay mapped for long */
		while (b <= (off + n - 1) / 4096 && apfs_fs_map_own(&VOLUME->rm_v, NODE(vp)->n_id, b, 1, &p, &run) == 0 && p != 0) {
			b++;
		}
		map_file(vp);
		if (b > (off + n - 1) / 4096) {
			for (uint32_t i = 0; i < n; i++) {
				bytes[i] = (uint8_t)rnd(256);
			}
			store(vp, off, bytes, n);
			memcpy(m->data + off, bytes, n);
			m->sure = false;
			stores++;
		}
		if (rnd(2)) {
			unmap_file(vp);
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
	} else if (what < (cloning ? 94 : 88)) {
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
	} else if (what < (cloning ? 95 : 92)) {
		char attr[24];

		(void)snprintf(attr, sizeof(attr), "a%u", rnd(6));
		(void)went(set_attribute(vp, attr, bytes, rnd(12000)), d, f);
	} else if (sealing && what < (cloning ? 96 : 95)) {
		/* (its bytes go to other blocks, or not: what was sure is sure) */
		error = change_class(vp, rnd(2) ? PROTECTION_CLASS_C : none_class);
		if (error != 0) {
			CHECK(error == EBUSY || error == ENOSPC || error == EAGAIN);
			class_refused++;
		}
		class_changes++;
	} else if (what < 97) {
		if ((error = fsync_it(vp)) != 0) {
			DIE("fsync d%d/f%d: %d (%s), %llu free, %llu promised", d, f, error, VOLUME->rm_w.why ? VOLUME->rm_w.why : "",
			    (unsigned long long)SPACE(), (unsigned long long)VOLUME->rm_promised);
		}
		m->sure = !power_gone && !stored_only(vp);      /* (its bytes; its name goes with the same transaction) */
		counts[5]++;
	} else {
		compare(d, f, true);
	}
	if (vp != NULLVP) {
		vnode_put(vp);
	}
	vnode_put(dvp);
	others();
	if (sealing && !power_gone && rnd(2)) {
		(void)rw_vault_step(VOLUME);
		if (rnd(200) == 0) {
			const bool on = VOLUME->rm_vault.there && VOLUME->rm_vault.head.state != B2L_VAULT_OPENING;

			apfs_rw_vault("/private/var", on ? "off" : "on", on ? "decrypt" : "encrypt", answer, sizeof(answer), paper);
			CHECK(strncmp(answer, "vault: refused (28)", 19) == 0 || strncmp(answer, "vault: it is", 12) == 0 || strncmp(answer, "vault: the files are", 20) == 0);
		}
	}
	for (vnode_t v = vnodes; v != NULL; v = v->next) {
		if (v->mapped && rnd(60) == 0) {
			unmap_file(v);
		}
	}
	if (VOLUME->rm_broken) {
		DIE("the volume stopped: %s (%s)", VOLUME->rm_broken_why, VOLUME->rm_w.why ? VOLUME->rm_w.why : "");
	}
	vnodes_reuse(1);
}

static int
cas_flags(vnode_t vp, uint32_t was, uint32_t now, uint32_t *is)
{
	struct fsioc_cas_bsdflags c = { was, now, 0xdeadbeef };
	const int error = ioctl_it(vp, 0xc00c4114u, &c);

	*is = c.actual_flags;
	return error;
}

/* What FileProvider asks of a document and of a folder before Files opens it (round 154) */
static void
case_marks(void)
{
	vnode_t vp = opened(root, "document", VREG), dir = opened(root, "folder", VDIR), other = opened(root, "second", VREG);
	uint32_t is, id = 7, id2 = 7;
	uint64_t stats[5] = { 1 }, none = 0;

	/* st_dev is the volume's device: FileProvider stops at one that is not more than nothing */
	{
		struct vnode_attr va;
		struct vnop_getattr_args g = { .a_vp = vp, .a_vap = &va };

		VATTR_INIT(&va);
		VATTR_WANTED(&va, va_fsid);
		CHECK(apfs_rw_getattr(&g) == 0 && va.va_fsid == 0x0e000002);
	}
	/* a mark: the number that tells this document from the others comes with it, and stays */
	CHECK(put_bytes(vp, 0, "what it holds", 13, 0) == 0);
	CHECK(ioctl_it(vp, RAMFSIOC_GET_DOCID, &id) == 0 && id == 0);
	CHECK(cas_flags(vp, 0, UF_TRACKED, &is) == 0 && is == 0 && flags_of(vp) == UF_TRACKED);
	CHECK(ioctl_it(vp, RAMFSIOC_GET_DOCID, &id) == 0 && id >= 3);
	/* not what the program read: nothing changes, and it is told what they are */
	CHECK(cas_flags(vp, 0, UF_TRACKED | UF_NODUMP, &is) == 0 && is == UF_TRACKED && flags_of(vp) == UF_TRACKED);
	CHECK(cas_flags(vp, UF_TRACKED, UF_TRACKED | UF_NODUMP, &is) == 0 && is == UF_TRACKED && flags_of(vp) == (UF_TRACKED | UF_NODUMP));
	CHECK(ioctl_it(vp, RAMFSIOC_GET_DOCID, &id2) == 0 && id2 == id);
	CHECK(cas_flags(other, 0, UF_TRACKED, &is) == 0 && ioctl_it(other, RAMFSIOC_GET_DOCID, &id2) == 0 && id2 > id);
	CHECK(cas_flags(dir, 0, UF_TRACKED, &is) == 0 && ioctl_it(dir, RAMFSIOC_GET_DOCID, &id2) == 0 && id2 > id && flags_of(dir) == UF_TRACKED);
	/* the statistics of a folder: "nobody counts here" is an answer, and a file has none to keep */
	CHECK(ioctl_it(dir, 0xc0284a20u, stats) == ENOTSUP && ioctl_it(vp, 0xc0284a20u, stats) == ENOTSUP);
	CHECK(ioctl_it(dir, 0x80084a02u, &none) == 0 && ioctl_it(vp, 0x80084a02u, &none) == EINVAL);
	vnode_put(other);
	vnode_put(dir);
	vnode_put(vp);
	/* the flag that makes a file a compressed one, and a plain one again, both ways the same as chflags() */
	vp = packed_file("squeezed", 12, 200000);
	CHECK(flags_of(vp) == (UF_COMPRESSED | UF_NODUMP));
	CHECK(cas_flags(vp, UF_NODUMP, 0, &is) == 0 && is == (UF_COMPRESSED | UF_NODUMP) && flags_of(vp) == is);
	is_plain_bytes(vp, 200000);
	CHECK(cas_flags(vp, UF_COMPRESSED | UF_NODUMP, UF_NODUMP | UF_TRACKED, &is) == 0 && flags_of(vp) == (UF_NODUMP | UF_TRACKED));
	is_plain_bytes(vp, 200000);
	CHECK(cas_flags(vp, UF_NODUMP | UF_TRACKED, UF_COMPRESSED | UF_NODUMP | UF_TRACKED, &is) == 0 && flags_of(vp) == (UF_NODUMP | UF_TRACKED));
	(void)fork_put(vp, 12, 200000, 65536);                  /* (nothing said how: not taken, until something does) */
	head_put(vp, 12, 200000, "", 0);
	CHECK(cas_flags(vp, UF_NODUMP | UF_TRACKED, UF_COMPRESSED | UF_TRACKED, &is) == 0 && flags_of(vp) == (UF_COMPRESSED | UF_TRACKED));
	is_plain_bytes(vp, 200000);
	vnode_put(vp);
	unmount_it();
	CHECK(mount_it() == 0);
	vp = opened(root, "document", VREG);
	CHECK(flags_of(vp) == (UF_TRACKED | UF_NODUMP) && ioctl_it(vp, RAMFSIOC_GET_DOCID, &id2) == 0 && id2 == id);
	CHECK(unlink_name(root, "document") == 0 && cas_flags(vp, UF_TRACKED | UF_NODUMP, 0, &is) == 0);
	vnode_put(vp);
	ALIVE();
}

/*
 * fsync(2) without a commit (round 157): of a file of which only bytes are new, over others. And with one as soon as anything
 * else of it is: each of these is on the device after the crash that follows.
 */
static bool
synced_with(vnode_t vp, uint64_t commits)
{
	static int turn;
	const uint64_t was = VOLUME->rm_commits, spared = VOLUME->rm_spared, flushes = VOLUME->rm_n_flush;
	const bool dirty = VOLUME->rm_dirty;

	CHECK((turn++ % 3 == 0 ? fsync_it(vp) : ioctl_it(vp, turn % 3 == 0 ? F_FULLFSYNC : F_BARRIERFSYNC, NULL)) == 0);
	CHECK(VOLUME->rm_n_flush > flushes);            /* (never without a flush) */
	return VOLUME->rm_commits == was + commits && VOLUME->rm_spared == spared + (commits == 0 && dirty);
}

/* How much is in a directory (round 177): what Settings says each app takes */
static struct rw_dir_stats
sums(vnode_t dir)
{
	struct rw_dir_stats ds = { .version = 1, .flags = RW_DS_NUMBERS };

	CHECK(ioctl_it(dir, RW_APFSIOC_COUNT_DIR, &ds) == 0);
	CHECK((ds.flags & RW_DS_COUNTED) && !(ds.flags & 0x10) && (ds.counts & 0xb) == 0xb && ds.above == 0 && ds.cloned == 0 && ds.purgeable == 0);
	CHECK(ds.origin == NODE(dir)->n_id && ds.key == ds.origin);
	return ds;
}

static void
case_sums(void)
{
	static uint8_t bytes[300000];
	vnode_t app = opened(root, "app", VDIR), in = opened(app, "in", VDIR), many = opened(in, "many", VDIR), out = opened(root, "out", VDIR);
	vnode_t vp, dst;
	struct rw_dir_stats ds = { .version = 1, .op = 1, .flags = 0x11c };
	uint64_t want = 0;

	CHECK(ioctl_it(app, RW_APFSIOC_COUNT_DIR, &ds) == 0);                   /* (to begin: taken) */
	CHECK(sums(app).names == 2 && sums(app).bytes == 0 && sums(many).names == 0);
	memset(bytes, 7, sizeof(bytes));
	/* more names than are read at a time, and more directories than there is room for at first */
	for (int i = 0; i < 1500; i++) {
		char name[16];

		(void)snprintf(name, sizeof(name), "n%d", i);
		vp = opened(many, name, i % 3 == 0 ? VREG : VDIR);
		if (i % 3 == 0) {
			CHECK(put_bytes(vp, 0, bytes, 5000 + (uint64_t)i * 10, 0) == 0);
			want += (5000 + (uint64_t)i * 10 + DB - 1) / DB;
		}
		vnode_put(vp);
	}
	vp = opened(in, "with a hole", VREG);
	CHECK(put_bytes(vp, 48 * DB, bytes, DB, 0) == 0);
	want += 1;
	vnode_put(vp);
	CHECK(apfs_rw_sync(&mnt, MNT_WAIT, NULL) == 0 && rw_commit(VOLUME, false) == 0);
	CHECK(sums(app).names == 1503 && sums(app).bytes == want * DB && sums(in).names == 1502 && sums(many).names == 1500);
	/* a compressed file is in its attributes */
	for (size_t i = 0; i < sizeof(plain_bytes); i++) {
		plain_bytes[i] = (uint8_t)(rnd(256));
	}
	vp = packed_file("packed", 12, 200000);
	const uint64_t packed = attribute(vp, 2);
	CHECK(packed >= 200000 / DB);
	vnode_put(vp);
	CHECK(rename_names(root, "packed", app, "packed", 0) == 0);
	want += packed;
	CHECK(sums(app).names == 1504 && sums(app).bytes == want * DB);
	/* a file of three names, one of them elsewhere: once, where its first is */
	CHECK(lookup(app, "packed", 0, &vp) == 0);
	rw_lock(VOLUME);
	rw_begin(VOLUME);
	CHECK(apfs_fs_link(&VOLUME->rm_v, NODE(vp)->n_id, NODE(app)->n_id, "again", 5) == 0);
	CHECK(apfs_fs_link(&VOLUME->rm_v, NODE(vp)->n_id, NODE(out)->n_id, "elsewhere", 9) == 0);
	CHECK(rw_changed(VOLUME, NULL, 0, "links") == 0);
	rw_unlock(VOLUME);
	CHECK(sums(app).names == 1505 && sums(app).bytes == want * DB && sums(out).names == 1 && sums(out).bytes == 0);
	/* a copy counts whole */
	CHECK(clone_name(vp, out, "copy", &dst) == 0);
	vnode_put(dst);
	CHECK(sums(out).names == 2 && sums(out).bytes == packed * DB);
	vnode_put(vp);
	/* what is refused, and what is only asked whether it is counted */
	CHECK(lookup(app, "packed", 0, &vp) == 0);
	ds = (struct rw_dir_stats){ .version = 1, .flags = RW_DS_NUMBERS };
	CHECK(ioctl_it(vp, RW_APFSIOC_COUNT_DIR, &ds) == ENOTDIR && ds.flags == RW_DS_NUMBERS);
	vnode_put(vp);
	/* by a number, of any directory: which count is its, and whose a count is; no sums with it, and it says so */
	ds = (struct rw_dir_stats){ .version = 1, .flags = RW_DS_NUMBERS | RW_DS_BY_ORIGIN, .origin = NODE(app)->n_id };
	CHECK(ioctl_it(root, RW_APFSIOC_COUNT_DIR, &ds) == 0 && ds.key == NODE(app)->n_id);
	CHECK(ds.flags == (RW_DS_BY_ORIGIN | RW_DS_COUNTED) && ds.names == 0 && ds.bytes == 0);
	ds = (struct rw_dir_stats){ .version = 1, .flags = RW_DS_NUMBERS | RW_DS_BY_KEY, .key = NODE(app)->n_id };
	CHECK(ioctl_it(root, RW_APFSIOC_COUNT_DIR, &ds) == 0 && ds.origin == NODE(app)->n_id);
	ds = (struct rw_dir_stats){ .version = 1, .flags = RW_DS_NUMBERS | RW_DS_BY_KEY, .key = 1ull << 40 };
	CHECK(ioctl_it(root, RW_APFSIOC_COUNT_DIR, &ds) == ENOENT);
	CHECK(lookup(app, "packed", 0, &vp) == 0);
	ds = (struct rw_dir_stats){ .version = 1, .flags = RW_DS_NUMBERS | RW_DS_BY_ORIGIN, .origin = NODE(vp)->n_id };
	CHECK(ioctl_it(root, RW_APFSIOC_COUNT_DIR, &ds) == ENOTDIR);
	vnode_put(vp);
	ds.flags = 0;
	CHECK(ioctl_it(app, RW_APFSIOC_COUNT_DIR, &ds) == 0 && ds.flags == RW_DS_COUNTED && ds.names == 0 && ds.key == NODE(app)->n_id);
	ds.flags = RW_DS_NUMBERS;
	model_ended = true;
	CHECK(ioctl_it(app, RW_APFSIOC_COUNT_DIR, &ds) == EINTR);
	model_ended = false;
	apfs_rw_sums = 0;
	ds = (struct rw_dir_stats){ .version = 1, .flags = RW_DS_NUMBERS };
	CHECK(ioctl_it(app, RW_APFSIOC_COUNT_DIR, &ds) == 0 && ds.flags == RW_DS_NUMBERS && ds.names == 0);     /* (as before the round) */
	apfs_rw_sums = 1;
	vnode_put(out);
	vnode_put(many);
	vnode_put(in);
	vnode_put(app);
	ALIVE();
}

static vnode_t
after_crash(vnode_t vp, const char *name)
{
	vnode_put(vp);
	crash();
	CHECK(mount_it() == 0);
	CHECK(lookup(root, name, 0, &vp) == 0);
	return vp;
}

static void
case_spared(void)
{
	static uint8_t is[70000], b[70000];
	vnode_t vp = opened(root, "log", VREG), other = opened(root, "other", VREG), tvp;
	struct vnode_attr va;
	struct vnop_setattr_args set = { .a_vap = &va };
	struct vnop_getattr_args get = { .a_vap = &va };
	uint64_t time;
	uint32_t flags;
	size_t n;

	memset(is, 1, 65536);
	CHECK(put_bytes(vp, 0, is, 65536, 0) == 0 && synced_with(vp, 1));
	CHECK(put_bytes(other, 0, is, 100, 0) == 0 && apfs_rw_sync(&mnt, 0, NULL) == 0);
	for (int i = 2; i < 60; i++) {
		const uint32_t off = rnd(60000), len = 1 + rnd(5000);

		memset(is + off, i, len);
		CHECK(put_bytes(vp, off, is + off, len, 0) == 0);
		if (i % 3 == 0) {                       /* (somebody else's file grows: that is not this one's business) */
			CHECK(put_bytes(other, 0, "x", 1, IO_APPEND) == 0);
		}
		if (i % 7 == 0) {
			CHECK(rw_commit(VOLUME, false) == 0);
		}
		if (i % 5 == 0) {                       /* (written with IO_SYNC: the same) */
			const uint64_t was = VOLUME->rm_commits;

			CHECK(put_bytes(vp, off, is + off, len, IO_SYNC) == 0 && VOLUME->rm_commits == was);
		} else {
			CHECK(synced_with(vp, 0));
		}
		if (i % 4 == 0) {
			vnode_put(other);
			vp = after_crash(vp, "log");
			other = opened(root, "other", VREG);
			CHECK(get_bytes(vp, 0, b, sizeof(b)) == 65536 && memcmp(b, is, 65536) == 0);
			/* (a node that has just come: nobody knows what was done to its file before, so once with a commit) */
			CHECK(put_bytes(vp, 0, is, 1, 0) == 0 && synced_with(vp, 1));
		}
	}
	/* the time of such a write comes with the next commit */
	CHECK(put_bytes(vp, 0, is, 1, 0) == 0 && synced_with(vp, 0));
	time = attribute(vp, 1);
	CHECK(rw_commit(VOLUME, true) == 0);
	vnode_put(other);
	vp = after_crash(vp, "log");
	CHECK(attribute(vp, 1) == time);
	for (int op = 0; op < 17; op++) {
		CHECK(put_bytes(vp, 5, "before", 6, 0) == 0 && fsync_it(vp) == 0 && apfs_rw_sync(&mnt, 0, NULL) == 0);
		CHECK(put_bytes(vp, 5, "before", 6, 0) == 0 && synced_with(vp, 0));
		switch (op) {
		case 0:         /* longer; and not twice for the same */
			CHECK(put_bytes(vp, 0, "0123456789", 10, IO_APPEND) == 0 && synced_with(vp, 1) && synced_with(vp, 0));
			vp = after_crash(vp, "log");
			CHECK(attribute(vp, 0) == 65546 && get_bytes(vp, 65536, b, 100) == 10 && memcmp(b, "0123456789", 10) == 0);
			break;
		case 1:         /* longer, and committed for somebody else meanwhile */
			CHECK(put_bytes(vp, 0, is, 5000, IO_APPEND) == 0 && rw_commit(VOLUME, false) == 0);
			CHECK(synced_with(vp, 1));      /* (its last block came with the push) */
			CHECK(put_bytes(vp, 0, "0123456789", 10, IO_APPEND) == 0 && rw_commit(VOLUME, false) == 0);
			CHECK(synced_with(vp, 0));      /* (in that block: the length is out, the bytes go now) */
			CHECK(put_bytes(vp, 70546, "ABC", 3, 0) == 0 && rw_commit(VOLUME, true) == 0 && synced_with(vp, 0));
			vp = after_crash(vp, "log");
			CHECK(get_bytes(vp, 70546, b, 100) == 10 && memcmp(b, "ABC3456789", 10) == 0);
			CHECK(get_bytes(vp, 65546, b, 5000) == 5000 && memcmp(b, is, 5000) == 0);
			/* longer within the block it has: nothing but the length says so */
			CHECK(put_bytes(vp, 0, is, 1, 0) == 0 && fsync_it(vp) == 0 && put_bytes(vp, 0, is, 1, 0) == 0 && synced_with(vp, 0));
			CHECK(put_bytes(vp, 0, "more", 4, IO_APPEND) == 0 && synced_with(vp, 1));
			vp = after_crash(vp, "log");
			CHECK(attribute(vp, 0) == 70560 && get_bytes(vp, 70546, b, 100) == 14 && memcmp(b, "ABC3456789more", 14) == 0);
			break;
		case 2:         /* shorter */
			CHECK(set_size(vp, 30000) == 0 && synced_with(vp, 1));
			vp = after_crash(vp, "log");
			CHECK(attribute(vp, 0) == 30000);
			break;
		case 3:         /* a hole; bytes in it: blocks, and no other length */
			CHECK(set_size(vp, 900000) == 0 && synced_with(vp, 1));
			CHECK(put_bytes(vp, 500000, "in the hole", 11, 0) == 0 && synced_with(vp, 1));
			CHECK(put_bytes(vp, 500003, "THE", 3, 0) == 0 && synced_with(vp, 0));
			vp = after_crash(vp, "log");
			CHECK(attribute(vp, 0) == 900000 && get_bytes(vp, 500000, b, 11) == 11 && memcmp(b, "in THE hole", 11) == 0);
			break;
		case 4:
			CHECK(set_attribute(vp, "mark", "value", 5) == 0 && synced_with(vp, 1));
			vp = after_crash(vp, "log");
			CHECK(attr_size(vp, "mark", 0, &n) == 0 && n == 5);
			CHECK(put_bytes(vp, 0, is, 1, 0) == 0 && fsync_it(vp) == 0 && put_bytes(vp, 0, is, 1, 0) == 0 && synced_with(vp, 0));
			CHECK(set_attribute(vp, "com.apple.ResourceFork", is, 9000) == 0 && synced_with(vp, 1));
			vp = after_crash(vp, "log");
			CHECK(attr_size(vp, "com.apple.ResourceFork", 0, &n) == 0 && n == 9000);
			break;
		case 5: {
			struct vnop_removexattr_args r = { .a_vp = vp, .a_name = "mark" };

			CHECK(apfs_rw_removexattr(&r) == 0 && synced_with(vp, 1));
			vp = after_crash(vp, "log");
			CHECK(attr_size(vp, "mark", 0, &n) == ENOATTR);
			break;
		}
		case 6:         /* who may, and a time that a program sets */
			VATTR_INIT(&va);
			VATTR_SET(&va, va_mode, 0600);
			set.a_vp = vp;
			CHECK(apfs_rw_setattr(&set) == 0 && synced_with(vp, 1));
			vp = after_crash(vp, "log");
			VATTR_INIT(&va);
			VATTR_WANTED(&va, va_mode);
			get.a_vp = vp;
			CHECK(apfs_rw_getattr(&get) == 0 && (va.va_mode & 07777) == 0600);
			break;
		case 7:
			VATTR_INIT(&va);
			VATTR_SET(&va, va_modify_time, ((struct timespec){ 1234567, 0 }));
			set.a_vp = vp;
			CHECK(apfs_rw_setattr(&set) == 0 && synced_with(vp, 1));
			vp = after_crash(vp, "log");
			CHECK(attribute(vp, 1) == 1234567ull * NSEC_PER_SEC);
			break;
		case 8:
			CHECK(cas_flags(vp, 0, UF_TRACKED, &flags) == 0 && synced_with(vp, 1));
			vp = after_crash(vp, "log");
			CHECK(flags_of(vp) == UF_TRACKED);
			break;
		case 9:
			flags = 77;
			CHECK(ioctl_it(vp, RAMFSIOC_SET_GENCOUNT, &flags) == 0 && synced_with(vp, 1));
			vp = after_crash(vp, "log");
			CHECK(ioctl_it(vp, RAMFSIOC_GET_GENCOUNT, &flags) == 0 && flags == 77);
			break;
		case 10: {      /* another name, and that one gone */
			struct componentname c = cn("log2", CREATE);
			struct vnop_link_args l = { .a_vp = vp, .a_tdvp = root, .a_cnp = &c };

			CHECK(apfs_rw_link(&l) == 0 && synced_with(vp, 1));
			vp = after_crash(vp, "log2");
			CHECK(put_bytes(vp, 0, is, 1, 0) == 0 && fsync_it(vp) == 0 && put_bytes(vp, 0, is, 1, 0) == 0 && synced_with(vp, 0));
			CHECK(unlink_name(root, "log2") == 0 && synced_with(vp, 1));
			vp = after_crash(vp, "log");
			CHECK(lookup(root, "log2", 0, &tvp) == ENOENT);
			break;
		}
		case 11:
			CHECK(rename_names(root, "log", root, "moved", 0) == 0 && synced_with(vp, 1));
			vp = after_crash(vp, "moved");
			CHECK(lookup(root, "log", 0, &tvp) == ENOENT && rename_names(root, "moved", root, "log", 0) == 0);
			break;
		case 12:        /* two names exchanged: either file's fsync has it */
		case 13:
			tvp = opened(root, "second", VREG);
			CHECK(put_bytes(tvp, 0, "second", 6, 0) == 0 && apfs_rw_sync(&mnt, 0, NULL) == 0);
			CHECK(rename_names(root, "log", root, "second", VFS_RENAME_SWAP) == 0 && synced_with(op == 12 ? vp : tvp, 1));
			vnode_put(tvp);
			vp = after_crash(vp, "log");
			CHECK(attribute(vp, 0) == 6 && rename_names(root, "log", root, "second", VFS_RENAME_SWAP) == 0);
			vnode_put(vp);
			vp = opened(root, "log", VREG);
			CHECK(attribute(vp, 0) == 900000);
			break;
		case 14:        /* a new file: its bytes, and that it is there */
			tvp = opened(root, "new", VREG);
			CHECK(put_bytes(tvp, 0, "new", 3, 0) == 0 && synced_with(tvp, 1));
			vnode_put(tvp);
			vnode_put(after_crash(vp, "new"));
			vp = opened(root, "log", VREG);
			break;
		case 15:        /* its node gone and come again, with what was not committed */
			CHECK(put_bytes(vp, 0, "end", 3, IO_APPEND) == 0);
			vnode_put(vp);
			vnodes_reuse(100);
			vp = opened(root, "log", VREG);
			CHECK(synced_with(vp, 1));
			vp = after_crash(vp, "log");
			CHECK(attribute(vp, 0) == 900003);
			break;
		case 16:        /* a folder: always; b2l_apfs_spare=0: everything, always */
			for (int way = 0; way < 3; way++) {
				CHECK(put_bytes(vp, 0, "x", 1, 0) == 0 && synced_with(root, 1));
			}
			apfs_rw_spare = 0;
			CHECK(put_bytes(vp, 0, "x", 1, 0) == 0 && synced_with(vp, 1));
			apfs_rw_spare = 1;
			break;
		}
		CHECK(vp->type == VREG);
		ALIVE();
	}
	vnode_put(vp);
	/* a compressed file made a plain one, and a plain one that is said to be compressed */
	vp = packed_file("squeezed", 12, 200000);
	CHECK(fsync_it(vp) == 0 && put_bytes(other = opened(root, "other", VREG), 0, "x", 1, 0) == 0 && synced_with(vp, 0));
	vnode_put(other);
	CHECK(put_bytes(vp, 7, plain_bytes + 7, 1, 0) == 0 && synced_with(vp, 1));      /* (written to: a plain one first) */
	vp = after_crash(vp, "squeezed");
	CHECK(flags_of(vp) == UF_NODUMP);
	is_plain_bytes(vp, 200000);
	(void)fork_put(vp, 12, 200000, 65536);
	head_put(vp, 12, 200000, "", 0);
	CHECK(fsync_it(vp) == 0 && put_bytes(vp, 0, plain_bytes, 1, 0) == 0 && synced_with(vp, 0));
	CHECK(cas_flags(vp, UF_NODUMP, UF_COMPRESSED | UF_NODUMP, &flags) == 0 && synced_with(vp, 1));
	vp = after_crash(vp, "squeezed");
	CHECK(flags_of(vp) == (UF_COMPRESSED | UF_NODUMP));
	is_plain_bytes(vp, 200000);
	vnode_put(vp);
}

/* A program that keeps a database: bytes over others in a file that stays as long, and fsync(2); the others go on meanwhile */
static bool syncing;
static uint64_t synced;

static void
database(void)
{
	const int d = (int)rnd(DIRS), f = (int)rnd(FILES);
	struct file *m = &files[d][f];
	vnode_t dvp, vp = NULLVP;
	char name[8];

	if (!m->there || m->size == 0 || power_gone) {
		return;
	}
	dvp = directory(d);
	(void)snprintf(name, sizeof(name), "f%d", f);
	CHECK(lookup(dvp, name, 0, &vp) == 0);
	for (int times = 1 + (int)rnd(4); times > 0 && !power_gone; times--) {
		const bool longer = rnd(5) == 0 && m->size <= BIG - 300;        /* (by little: often within its last block) */
		const uint32_t off = longer ? m->size : rnd(m->size), some = 1 + rnd(longer ? 300 : 9000),
		    n = longer ? some : MIN(some, m->size - off);

		for (uint32_t i = 0; i < n; i++) {
			bytes[i] = (uint8_t)rnd(256);
		}
		m->sure = false;
		if (went(put_bytes(vp, off, bytes, n, 0), d, f)) {
			memcpy(m->data + off, bytes, n);
			m->size = MAX(m->size, off + n);
		}
		if (rnd(4) != 0) {
			CHECK(fsync_it(vp) == 0);
			m->sure = !power_gone && !stored_only(vp);
			synced++;
		}
	}
	vnode_put(vp);
	vnode_put(dvp);
}

/* A tree of three levels and more: names made and removed at random, commits and crashes between, every one asked for after */
static void
case_deep(void)
{
	enum { FOLDERS = 8, NAMES = 1500 };
	static uint8_t there[FOLDERS][NAMES], saved[FOLDERS][NAMES], b[300];
	char name[64];
	vnode_t dir[FOLDERS], vp;

	for (int d = 0; d < FOLDERS; d++) {
		snprintf(name, sizeof(name), "folder-%d", d);
		dir[d] = opened(root, name, VDIR);
	}
	for (int round = 0; round < 14; round++) {
		const bool making = round % 2 == 0;

		for (int n = 0; n < 5000; n++) {
			const int d = (int)rnd(FOLDERS), i = (int)rnd(NAMES), what = (int)rnd(10);

			snprintf(name, sizeof(name), "a file of some name %d.plist", i * 7919 % 100003);
			if (making ? what < 8 : what < 1) {
				vp = opened(dir[d], name, VREG);
				if (rnd(3) == 0) {
					CHECK(put_bytes(vp, 0, b, 1 + rnd(299), 0) == 0);
				}
				if (rnd(4) == 0) {
					CHECK(set_attribute(vp, "user.some", b, rnd(200)) == 0);
				}
				vnode_put(vp);
				there[d][i] = 1;
			} else if (there[d][i]) {
				CHECK(unlink_name(dir[d], name) == 0);
				there[d][i] = 0;
			}
			if (rnd(90) == 0) {
				CHECK(rw_commit(VOLUME, true) == 0);
				memcpy(saved, there, sizeof(there));
			}
		}
		if (round % 3 == 2) {
			CHECK(rw_commit(VOLUME, true) == 0);
			memcpy(saved, there, sizeof(there));
			for (int n = 0; n < 50; n++) {          /* (lost with the power) */
				snprintf(name, sizeof(name), "lost %d", n);
				vnode_put(opened(dir[0], name, VREG));
			}
			for (int d = 0; d < FOLDERS; d++) vnode_put(dir[d]);
			crash();
			CHECK(mount_it() == 0);
			memcpy(there, saved, sizeof(there));
			for (int d = 0; d < FOLDERS; d++) {
				snprintf(name, sizeof(name), "folder-%d", d);
				dir[d] = opened(root, name, VDIR);
			}
		}
		for (int d = 0; d < FOLDERS; d++) {
			for (int i = 0; i < NAMES; i++) {
				uint64_t id;
				uint8_t type;
				snprintf(name, sizeof(name), "a file of some name %d.plist", i * 7919 % 100003);
				vp = NULLVP;
				const int error = lookup(dir[d], name, 0, &vp);
				CHECK(there[d][i] ? error == 0 : error == ENOENT);
				if (vp != NULLVP) vnode_put(vp);
			}
		}
		CHECK(rw_commit(VOLUME, true) == 0);
		memcpy(saved, there, sizeof(there));
	}
	for (int d = 0; d < FOLDERS; d++) vnode_put(dir[d]);
}

static void
case_random(int rounds)
{
	uint64_t steps = 0;

	if (sealing) {
		code_set = code_entered = true;
		apfs_rw_grave_ms = rnd(2);
	}
	for (int d = 0; d < DIRS; d++) {
		vnode_t dvp = directory(d);

		if (sealing && d % 2 != 0) {
			set_class(dvp, PROTECTION_CLASS_C);
		}
		vnode_put(dvp);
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
			if (syncing) {
				database();
			}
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
			listed();
			for (int d = 0; d < DIRS; d++) {
				for (int f = 0; f < FILES; f++) {
					compare(d, f, true);
				}
			}
			all_sure();
		}
		crash();
		apfs_rw_share = !cloning || rnd(5) != 0;        /* (now and then the clones there are are taken apart) */
		if (sealing) {
			locked_start();
		}
		if (mount_it() != 0) {
			DIE("it does not mount after a crash");
		}
		if (sealing) {
			/* (until the code is entered: a protected file is shut, the others are what they were) */
			for (int d = 0; d < DIRS; d++) {
				for (int f = 0; f < FILES; f++) {
					vnode_t dvp = directory(d), vp;
					char name[8];

					(void)snprintf(name, sizeof(name), "f%d", f);
					if (lookup(dvp, name, 0, &vp) == 0) {
						const bool shut = VOLUME->rm_vault.there && class_of(vp) == PROTECTION_CLASS_C;

						CHECK(open_it(vp) == (shut ? EPERM : 0));
						vnode_put(vp);
						if (!shut && files[d][f].sure) {
							compare(d, f, false);
						}
					}
					vnode_put(dvp);
				}
			}
			enter_code();
			code_entered = true;
		}
		CHECK(apfs_rw_share || !apfs_fs_shares(&VOLUME->rm_v) || VOLUME->rm_broken == false);
		if (cloning) {
			share_on();
		}
		for (int d = 0; d < DIRS; d++) {
			for (int f = 0; f < FILES; f++) {
				compare(d, f, false);
			}
		}
		CHECK(apfs_rw_sync(&mnt, 0, NULL) == 0);
		all_sure();
	}
	if (sealing) {
		for (vnode_t v = vnodes; v != NULL; v = v->next) {
			if (v->mapped) {
				unmap_file(v);
			}
		}
		(void)unlink_name(root, "big");
		CHECK(apfs_rw_sync(&mnt, 0, NULL) == 0);
		if (!VOLUME->rm_vault.there) {
			CHECK(vault("on", "encrypt", "it is on"));
		}
		(void)vault_works();
		for (int d = 0; d < DIRS; d++) {
			for (int f = 0; f < FILES; f++) {
				compare(d, f, true);
			}
		}
		rw_vault_status(VOLUME, answer, sizeof(answer));
		CHECK(VOLUME->rm_vault.head.state != B2L_VAULT_ON || sealed_now().wrong == 0);
		fprintf(stdout, "%llu classes changed (%llu refused), state %u at the end; ", (unsigned long long)class_changes, (unsigned long long)class_refused,
		    VOLUME->rm_vault.head.state);
	}
	fprintf(stdout, "%llu steps, %d crashes; %llu writes, %llu truncations, %llu removals, %llu renames, %llu clones, %llu fsyncs, "
	    "%llu refused for want of room; %llu stores; %llu blocks written\n", (unsigned long long)steps, rounds, (unsigned long long)counts[0],
	    (unsigned long long)counts[1], (unsigned long long)counts[2], (unsigned long long)counts[3], (unsigned long long)counts[4],
	    (unsigned long long)(counts[5] + synced), (unsigned long long)counts[7], (unsigned long long)stores, (unsigned long long)dev_writes);
}

int
main(int argc, char **argv)
{
	static const struct { const char *name; void (*run)(void); } cases[] = {
		{ "cycle", case_cycle }, { "names", case_names }, { "full", case_full }, { "late", case_late }, { "lengths", case_lengths }, { "discarded", case_discarded },
		{ "ahead", case_ahead },
		{ "packed", case_packed }, { "unpacked", case_unpacked },
		{ "tails", case_tails }, { "flush", case_flush },
		{ "races", case_races }, { "appends", case_appends }, { "pieces", case_pieces }, { "orphan", case_orphan },
		{ "clone", case_clone }, { "mapped", case_mapped }, { "twins", case_twins }, { "shared", case_shared }, { "apart", case_apart }, { "settled", case_settled }, { "refused", case_refused }, { "emptied", case_emptied },
		{ "classes", case_classes }, { "vault", case_vault }, { "cuts", case_cuts }, { "kinds", case_kinds }, { "swap", case_swap }, { "marks", case_marks },
		{ "spared", case_spared }, { "listed", case_listed }, { "deep", case_deep }, { "sums", case_sums },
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
	if (strcmp(argv[4], "random") == 0 || (syncing = strcmp(argv[4], "synced") == 0) || (cloning = strcmp(argv[4], "cloned") == 0) ||
	    (sealing = strcmp(argv[4], "sealed") == 0)) {
		cloning |= sealing && seed % 2 == 0;
		syncing |= cloning && seed % 2 == 0;
		if (cloning) {
			share_on();
		}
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

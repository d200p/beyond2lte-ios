/*
 * Writing APFS: a volume's files. See apfs_fsw.h.
 */

#include "apfs_fsw.h"

#define VSB(v)  ((struct apfs_superblock *)(void *)(v)->vsb)

#ifdef ENOATTR
#define ENOATTR_APFS ENOATTR
#else
#define ENOATTR_APFS ENODATA
#endif
#define NXSB(w) ((struct apfs_nx_superblock *)(void *)(w)->nxsb)
#ifndef MIN
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#endif
#ifndef MAX
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#endif

static inline uint64_t
jkey(uint64_t id, uint8_t type)
{
	return (id & APFS_OBJ_ID_MASK) | (uint64_t)type << APFS_OBJ_TYPE_SHIFT;
}

static int
fail(struct apfs_wvol *v, int err, const char *why)
{
	v->w->why = why;
	apfs_log("write: %s\n", why);
	return err;
}

/* ---- the volume ---- */

int
apfs_wvol_open(struct apfs_w *w, uint32_t index, struct apfs_wvol *v)
{
	struct apfs_nx_superblock *nx = NXSB(w);
	struct apfs_superblock *vsb;
	struct apfs_omap_phys *om;
	uint8_t *blk;
	int err;

	memset(v, 0, sizeof(*v));
	v->w = w;
	v->index = index;
	if (index >= APFS_NX_MAX_FILE_SYSTEMS || nx->nx_fs_oid[index] == 0) {
		return fail(v, ENOENT, "no such volume");
	}
	v->vsb_oid = nx->nx_fs_oid[index];
	v->vsb = apfs_alloc(w->bs);
	v->omap_phys = apfs_alloc(w->bs);
	v->nx_omap_phys = apfs_alloc(w->bs);
	if (v->vsb == NULL || v->omap_phys == NULL || v->nx_omap_phys == NULL) {
		apfs_wvol_close(v);
		return ENOMEM;
	}
	/* the container's object map, which says where the volume superblock is */
	v->nx_omap_addr = (uint64_t)nx->nx_omap_oid;
	if ((err = apfs_w_read(w, v->nx_omap_addr, &blk)) != 0) {
		goto out;
	}
	memcpy(v->nx_omap_phys, blk, w->bs);
	om = (struct apfs_omap_phys *)(void *)v->nx_omap_phys;
	v->nx_omap = (struct apfs_wtree){ .w = w, .subtype = APFS_OBJECT_TYPE_OMAP, .physical = true, .root = om->om_tree_oid,
		.key_size = 16, .val_size = 16, .cmp = apfs_cmp_omap };
	if ((err = apfs_omap_lookup(&v->nx_omap, v->vsb_oid, &v->vsb_addr)) != 0 || (err = apfs_w_read(w, v->vsb_addr, &blk)) != 0) {
		goto out;
	}
	memcpy(v->vsb, blk, w->bs);
	vsb = VSB(v);
	if (vsb->apfs_magic != APFS_MAGIC_VOL || (vsb->apfs_incompatible_features & ~(APFS_INCOMPAT_CASE_INSENSITIVE |
	    APFS_INCOMPAT_NORMALIZATION_INSENSITIVE | APFS_INCOMPAT_B2L_SHARED | APFS_INCOMPAT_B2L_SEALED)) != 0 || vsb->apfs_num_snapshots != 0 ||
	    (vsb->apfs_fs_flags & 1) == 0 /* APFS_FS_UNENCRYPTED */) {
		err = fail(v, ENOTSUP, "a volume this writer does not change: sealed, encrypted, with snapshots, or of features unknown");
		goto out;
	}
	v->case_fold = (vsb->apfs_incompatible_features & APFS_INCOMPAT_CASE_INSENSITIVE) != 0;
	v->vault = (vsb->apfs_incompatible_features & APFS_INCOMPAT_B2L_SEALED) != 0;
	/* its object map and trees */
	v->omap_addr = (uint64_t)vsb->apfs_omap_oid;
	if ((err = apfs_w_read(w, v->omap_addr, &blk)) != 0) {
		goto out;
	}
	memcpy(v->omap_phys, blk, w->bs);
	om = (struct apfs_omap_phys *)(void *)v->omap_phys;
	if (om->om_snap_count != 0) {
		err = fail(v, ENOTSUP, "a volume with snapshots in its object map");
		goto out;
	}
	v->omap = (struct apfs_wtree){ .w = w, .subtype = APFS_OBJECT_TYPE_OMAP, .physical = true, .root = om->om_tree_oid,
		.key_size = 16, .val_size = 16, .cmp = apfs_cmp_omap };
	v->fs = (struct apfs_wtree){ .w = w, .subtype = APFS_OBJECT_TYPE_FSTREE, .physical = false, .omap = &v->omap,
		.root = vsb->apfs_root_tree_oid, .cmp = apfs_cmp_fs };
	v->extref = (struct apfs_wtree){ .w = w, .subtype = APFS_OBJECT_TYPE_BLOCKREFTREE, .physical = true,
		.root = vsb->apfs_extentref_tree_oid, .cmp = apfs_cmp_fs };
	return 0;
out:
	apfs_wvol_close(v);
	return err;
}

void
apfs_wvol_close(struct apfs_wvol *v)
{
	uint32_t bs = v->w != NULL ? v->w->bs : 4096;

	if (v->vsb != NULL) {
		apfs_free(v->vsb, bs);
	}
	if (v->omap_phys != NULL) {
		apfs_free(v->omap_phys, bs);
	}
	if (v->nx_omap_phys != NULL) {
		apfs_free(v->nx_omap_phys, bs);
	}
	memset(v, 0, sizeof(*v));
}

/* A physical object's new copy, CONTENT as its contents: in a new block (the old one freed), or where it is if fresh */
static int
put_physical(struct apfs_w *w, uint64_t *addr, const uint8_t *content, uint32_t type, uint32_t subtype)
{
	uint8_t *blk;
	uint64_t to;
	int err;

	if ((err = apfs_w_cow(w, *addr, &to, &blk)) != 0) {
		return err;
	}
	memcpy(blk, content, w->bs);
	apfs_w_obj_init(blk, to, w->xid, type, subtype);
	apfs_w_dirty(w, to);
	*addr = to;
	return 0;
}

int
apfs_wvol_flush(struct apfs_wvol *v)
{
	struct apfs_w *w = v->w;
	struct apfs_superblock *vsb = VSB(v);
	struct apfs_omap_phys *om = (struct apfs_omap_phys *)(void *)v->omap_phys;
	uint8_t *blk;
	uint64_t to;
	int err;

	/* the volume's object map object: where its tree's root is now (counted to the volume, as its own blocks are) */
	{
		int64_t delta = 0;

		w->account = &delta;
		om->om_tree_oid = v->omap.root;
		err = put_physical(w, &v->omap_addr, v->omap_phys, APFS_OBJ_PHYSICAL | APFS_OBJECT_TYPE_OMAP, 0);
		w->account = NULL;
		vsb->apfs_fs_alloc_count += (uint64_t)delta;
		if (err != 0) {
			return err;
		}
	}
	/* the volume superblock: a virtual object, written anew and placed through the container's object map */
	vsb->apfs_omap_oid = v->omap_addr;
	vsb->apfs_extentref_tree_oid = v->extref.root;
	vsb->apfs_last_mod_time = v->now;
	if ((err = apfs_w_alloc(w, &to, &blk)) != 0) {
		return err;
	}
	memcpy(blk, v->vsb, w->bs);
	apfs_w_obj_init(blk, v->vsb_oid, w->xid, APFS_OBJ_VIRTUAL | APFS_OBJECT_TYPE_FS, 0);
	apfs_w_dirty(w, to);
	if ((err = apfs_omap_set(&v->nx_omap, v->vsb_oid, to, true)) != 0) {
		return err;
	}
	v->vsb_addr = to;
	/* the container's object map object, and the container superblock naming it */
	((struct apfs_omap_phys *)(void *)v->nx_omap_phys)->om_tree_oid = v->nx_omap.root;
	if ((err = put_physical(w, &v->nx_omap_addr, v->nx_omap_phys, APFS_OBJ_PHYSICAL | APFS_OBJECT_TYPE_OMAP, 0)) != 0) {
		return err;
	}
	NXSB(w)->nx_omap_oid = v->nx_omap_addr;
	return 0;
}

const char *
apfs_wvol_name(struct apfs_wvol *v)
{
	return (const char *)VSB(v)->apfs_volname;
}

/* ---- an operation: the blocks it allocates and frees counted to the volume ---- */

static void
op_begin(struct apfs_wvol *v)
{
	if (v->depth++ == 0) {
		v->delta = 0;
		v->w->account = &v->delta;
	}
}

static int
op_end(struct apfs_wvol *v, int err)
{
	if (--v->depth == 0) {
		v->w->account = NULL;
		VSB(v)->apfs_fs_alloc_count += (uint64_t)v->delta;
		v->delta = 0;
	}
	return err;
}

#define S_TYPE(m)       ((m) & 0170000)
#define S_DIR           0040000
#define S_REG           0100000
#define S_LNK           0120000

static uint8_t
dtype_of(uint16_t mode)
{
	return (uint8_t)(S_TYPE(mode) >> 12);   /* (DT_* are S_IF* shifted down: DT_DIR 4, DT_REG 8, DT_LNK 10 ...) */
}

/* ---- an inode, in memory ---- */

#define XF_MAX 16

struct xfield {
	uint8_t        type, flags;
	uint16_t       size;
	const uint8_t *data;
};

struct ino {
	uint64_t             id;
	uint8_t             *val;               /* bs bytes: the record's value as read, then as last stored */
	uint32_t             len;
	struct xfield        other[XF_MAX];     /* the fields not taken apart below, kept as they are */
	int                  nother;
	bool                 has_ds;
	struct apfs_j_dstream ds;
	uint64_t             sparse;            /* SPARSE_BYTES; 0: no such field */
	uint32_t             docid;             /* DOCUMENT_ID; 0: none */
	bool                 has_rdev;
	uint32_t             rdev;
	bool                 has_name;
	char                 name[256];
};

#define IV(i)   ((struct apfs_j_inode_val *)(void *)(i)->val)

static int
ino_parse(struct ino *i)
{
	const uint32_t fixed = (uint32_t)sizeof(struct apfs_j_inode_val);
	uint16_t num, used;
	uint32_t data;

	i->nother = 0;
	i->has_ds = i->has_rdev = i->has_name = false;
	i->sparse = 0;
	i->docid = 0;
	memset(&i->ds, 0, sizeof(i->ds));
	if (i->len < fixed) {
		return EIO;
	}
	if (i->len == fixed) {
		return 0;
	}
	if (i->len < fixed + 4) {
		return EIO;
	}
	memcpy(&num, i->val + fixed, 2);
	memcpy(&used, i->val + fixed + 2, 2);
	data = fixed + 4 + 4u * num;
	if (num > XF_MAX || data + used > i->len) {
		return EIO;
	}
	for (uint16_t k = 0; k < num; k++) {
		const uint8_t *h = i->val + fixed + 4 + 4u * k;
		struct xfield x = { h[0], h[1], 0, i->val + data };

		memcpy(&x.size, h + 2, 2);
		if (data + x.size > i->len) {
			return EIO;
		}
		data += (x.size + 7u) & ~7u;
		switch (x.type) {
		case APFS_INO_EXT_TYPE_DSTREAM:
			if (x.size < sizeof(i->ds)) {
				return EIO;
			}
			memcpy(&i->ds, x.data, sizeof(i->ds));
			i->has_ds = true;
			break;
		case APFS_INO_EXT_TYPE_SPARSE_BYTES:
			if (x.size >= 8) {
				memcpy(&i->sparse, x.data, 8);
			}
			break;
		case APFS_INO_EXT_TYPE_DOCUMENT_ID:
			if (x.size >= 4) {
				memcpy(&i->docid, x.data, 4);
			}
			break;
		case APFS_INO_EXT_TYPE_RDEV:
			if (x.size >= 4) {
				memcpy(&i->rdev, x.data, 4);
				i->has_rdev = true;
			}
			break;
		case APFS_INO_EXT_TYPE_NAME:
			if (x.size == 0 || x.size > sizeof(i->name) || x.data[x.size - 1] != 0) {
				return EIO;
			}
			memcpy(i->name, x.data, x.size);
			i->has_name = true;
			break;
		default:
			i->other[i->nother++] = x;
			break;
		}
	}
	return 0;
}

static void
ino_free(struct apfs_wvol *v, struct ino *i)
{
	if (i->val != NULL) {
		apfs_free(i->val, v->w->bs);
		i->val = NULL;
	}
}

static int
ino_load(struct apfs_wvol *v, uint64_t id, struct ino *i)
{
	uint64_t key = jkey(id, APFS_TYPE_INODE);
	int err;

	memset(i, 0, sizeof(*i));
	i->id = id;
	if ((i->val = apfs_alloc(v->w->bs)) == NULL) {
		return ENOMEM;
	}
	if ((err = apfs_bt_get(&v->fs, &key, 8, i->val, v->w->bs, &i->len)) != 0 ||
	    (err = (i->len > v->w->bs ? EIO : ino_parse(i))) != 0) {
		ino_free(v, i);
		return err == EIO ? fail(v, EIO, "an inode record that does not hold together") : err;
	}
	return 0;
}

/* A new inode in memory, its fixed part zero */
static int
ino_new(struct apfs_wvol *v, uint64_t id, struct ino *i)
{
	memset(i, 0, sizeof(*i));
	i->id = id;
	if ((i->val = apfs_alloc(v->w->bs)) == NULL) {
		return ENOMEM;
	}
	i->len = (uint32_t)sizeof(struct apfs_j_inode_val);
	return 0;
}

static void
xf_add(struct xfield *xs, int *n, uint8_t type, uint8_t flags, const void *data, uint16_t size)
{
	xs[*n] = (struct xfield){ type, flags, size, (const uint8_t *)data };
	(*n)++;
}

/* The inode written back: its fields put together (in type order), its flags made to agree with them */
static int
ino_store(struct apfs_wvol *v, struct ino *i)
{
	const uint32_t fixed = (uint32_t)sizeof(struct apfs_j_inode_val), bs = v->w->bs;
	struct xfield xs[XF_MAX + 8];
	uint8_t *out;
	uint64_t key = jkey(i->id, APFS_TYPE_INODE);
	uint32_t at, used = 0;
	uint16_t u16;
	int n = 0, err;

	for (int k = 0; k < i->nother; k++) {
		xs[n++] = i->other[k];
	}
	if (i->docid != 0) {
		xf_add(xs, &n, APFS_INO_EXT_TYPE_DOCUMENT_ID, APFS_XF_DO_NOT_COPY, &i->docid, 4);
	}
	if (i->has_name) {
		xf_add(xs, &n, APFS_INO_EXT_TYPE_NAME, APFS_XF_DO_NOT_COPY, i->name, (uint16_t)(strlen(i->name) + 1));
	}
	if (i->has_ds) {
		xf_add(xs, &n, APFS_INO_EXT_TYPE_DSTREAM, APFS_XF_SYSTEM_FIELD, &i->ds, (uint16_t)sizeof(i->ds));
	}
	if (i->sparse != 0) {
		xf_add(xs, &n, APFS_INO_EXT_TYPE_SPARSE_BYTES, APFS_XF_SYSTEM_FIELD | APFS_XF_CHILDREN_INHERIT, &i->sparse, 8);
		IV(i)->internal_flags |= APFS_INODE_IS_SPARSE;
	} else {
		IV(i)->internal_flags &= ~(uint64_t)APFS_INODE_IS_SPARSE;
	}
	if (i->has_rdev) {
		xf_add(xs, &n, APFS_INO_EXT_TYPE_RDEV, 0, &i->rdev, 4);
	}
	for (int a = 1; a < n; a++) {
		for (int b = a; b > 0 && xs[b - 1].type > xs[b].type; b--) {
			struct xfield t = xs[b];

			xs[b] = xs[b - 1];
			xs[b - 1] = t;
		}
	}
	for (int k = 0; k < n; k++) {
		used += (xs[k].size + 7u) & ~7u;
	}
	if (fixed + (n ? 4u + 4u * n + used : 0) > bs) {
		return fail(v, EIO, "an inode's fields do not fit");
	}
	if ((out = apfs_alloc(bs)) == NULL) {
		return ENOMEM;
	}
	memcpy(out, i->val, fixed);
	at = fixed;
	if (n != 0) {
		u16 = (uint16_t)n;
		memcpy(out + fixed, &u16, 2);
		u16 = (uint16_t)used;
		memcpy(out + fixed + 2, &u16, 2);
		at = fixed + 4 + 4u * n;
		for (int k = 0; k < n; k++) {
			uint8_t *h = out + fixed + 4 + 4u * k;

			h[0] = xs[k].type;
			h[1] = xs[k].flags;
			memcpy(h + 2, &xs[k].size, 2);
			memcpy(out + at, xs[k].data, xs[k].size);
			at += (xs[k].size + 7u) & ~7u;
		}
	}
	err = apfs_bt_put(&v->fs, &key, 8, out, at);
	if (err == 0) {
		memcpy(i->val, out, at);
		memset(i->val + at, 0, bs - at);
		i->len = at;
		err = ino_parse(i);
	}
	apfs_free(out, bs);
	return err;
}

static void
touch(struct apfs_wvol *v, struct ino *i, bool modified)
{
	IV(i)->change_time = v->now;
	if (modified) {
		IV(i)->mod_time = v->now;
		if (++IV(i)->write_generation_counter == 0) {
			IV(i)->write_generation_counter = 1;
		}
	}
}

int
apfs_fs_stat(struct apfs_wvol *v, uint64_t id, struct apfs_fs_inode *o)
{
	struct ino i;
	int err;

	if ((err = ino_load(v, id, &i)) != 0) {
		return err;
	}
	memset(o, 0, sizeof(*o));
	o->id = id;
	o->parent = IV(&i)->parent_id;
	o->stream = IV(&i)->private_id;
	o->mode = IV(&i)->mode;
	o->owner = IV(&i)->owner;
	o->group = IV(&i)->group;
	o->bsd_flags = IV(&i)->bsd_flags;
	o->pclass = IV(&i)->default_protection_class;
	o->gencount = IV(&i)->write_generation_counter;
	o->docid = i.docid;
	o->rdev = i.has_rdev ? i.rdev : 0;
	o->nlink = IV(&i)->nlink;
	o->btime = IV(&i)->create_time;
	o->mtime = IV(&i)->mod_time;
	o->ctime = IV(&i)->change_time;
	o->atime = IV(&i)->access_time;
	o->internal_flags = IV(&i)->internal_flags;
	o->size = i.has_ds ? i.ds.size : 0;
	o->alloced = i.has_ds ? i.ds.alloced_size : 0;
	o->sparse = i.sparse;
	if (i.has_name) {
		memcpy(o->name, i.name, sizeof(o->name));
	}
	ino_free(v, &i);
	return 0;
}

int
apfs_fs_setattr(struct apfs_wvol *v, uint64_t id, uint32_t mask, const struct apfs_fs_attr *a)
{
	struct ino i;
	int err;

	op_begin(v);
	if ((err = ino_load(v, id, &i)) != 0) {
		return op_end(v, err);
	}
	if (mask & APFS_SET_MODE) {
		IV(&i)->mode = (uint16_t)(S_TYPE(IV(&i)->mode) | (a->mode & 07777));
	}
	if (mask & APFS_SET_OWNER) {
		IV(&i)->owner = a->owner;
	}
	if (mask & APFS_SET_GROUP) {
		IV(&i)->group = a->group;
	}
	if (mask & APFS_SET_FLAGS) {
		IV(&i)->bsd_flags = a->bsd_flags;
	}
	if (mask & APFS_SET_PACKED) {
		IV(&i)->uncompressed_size = a->packed ? a->unpacked : 0;
		if (a->packed) {
			IV(&i)->internal_flags |= APFS_INODE_HAS_UNCOMPRESSED_SIZE;
		} else {
			IV(&i)->internal_flags &= ~(uint64_t)APFS_INODE_HAS_UNCOMPRESSED_SIZE;
		}
	}
	if (mask & APFS_SET_PCLASS) {
		IV(&i)->default_protection_class = a->pclass;
		IV(&i)->internal_flags |= APFS_INODE_PROT_CLASS_EXPLICIT;
	}
	if (mask & APFS_SET_GENCOUNT) {
		IV(&i)->write_generation_counter = a->gencount;
	}
	if (mask & APFS_SET_DOCID) {
		i.docid = a->docid;
		if (a->docid >= VSB(v)->apfs_next_doc_id) {
			VSB(v)->apfs_next_doc_id = a->docid + 1;
		}
	}
	if (mask & APFS_SET_MTIME) {
		IV(&i)->mod_time = a->mtime;
	}
	if (mask & APFS_SET_ATIME) {
		IV(&i)->access_time = a->atime;
	}
	if (mask & APFS_SET_BTIME) {
		IV(&i)->create_time = a->btime;
	}
	IV(&i)->change_time = (mask & APFS_SET_CTIME) ? a->ctime : v->now;
	err = ino_store(v, &i);
	ino_free(v, &i);
	return op_end(v, err);
}

/* ---- directory records ---- */

struct drec {
	uint64_t id;
	uint64_t date_added;
	uint16_t flags;         /* the d_type in the low four bits */
	uint64_t sibling;       /* 0: none */
};

#define DREC_KEY_MAX (12 + 256)

/* Why a name was refused by drec_key() */
static int
name_refused(const char *name, size_t len)
{
	return len > 255 ? ENAMETOOLONG : len == 0 || memchr(name, 0, len) != NULL ? EINVAL : EILSEQ;
}

/*
 * A directory record's key for NAME (LEN bytes) in PARENT into KEY, its length; 0 for a name of no or too many bytes,
 * and for one that is not UTF-8, which has no hash: with a zero in its place (round 142) nobody would find it again,
 * and fsck_apfs calls it damage.
 */
static uint32_t
drec_key(struct apfs_wvol *v, uint64_t parent, const char *name, size_t len, uint8_t *key)
{
	uint32_t hash = 0, nlh;
	uint64_t hdr = jkey(parent, APFS_TYPE_DIR_REC);

	if (len == 0 || len > 255) {
		return 0;
	}
	for (size_t k = 0; k < len; k++) {
		if (name[k] == 0) {
			return 0;
		}
	}
	if (!apfs_name_hash(name, len, v->case_fold, &hash)) {
		return 0;
	}
	memcpy(key, &hdr, 8);
	nlh = (hash << APFS_J_DREC_HASH_SHIFT) | (uint32_t)((len + 1) & APFS_J_DREC_LEN_MASK);
	memcpy(key + 8, &nlh, 4);
	memcpy(key + 12, name, len);
	key[12 + len] = 0;
	return (uint32_t)(12 + len + 1);
}

static int
drec_decode(const uint8_t *val, uint32_t vlen, struct drec *d)
{
	if (vlen < 18) {
		return EIO;
	}
	memset(d, 0, sizeof(*d));
	memcpy(&d->id, val, 8);
	memcpy(&d->date_added, val + 8, 8);
	memcpy(&d->flags, val + 16, 2);
	if (vlen >= 18 + 4 + 4 + 8 && val[18 + 4] == APFS_DREC_EXT_TYPE_SIBLING_ID) {
		memcpy(&d->sibling, val + 18 + 8, 8);
	}
	return 0;
}

static int
drec_get(struct apfs_wvol *v, const uint8_t *key, uint32_t klen, struct drec *d)
{
	uint8_t val[64];
	uint32_t vlen;
	int err;

	if ((err = apfs_bt_get(&v->fs, key, klen, val, sizeof(val), &vlen)) != 0) {
		return err;
	}
	return drec_decode(val, vlen > sizeof(val) ? sizeof(val) : vlen, d) != 0 ? fail(v, EIO, "a short directory record") : 0;
}

static int
drec_put(struct apfs_wvol *v, const uint8_t *key, uint32_t klen, const struct drec *d)
{
	uint8_t val[18 + 4 + 4 + 8];
	uint32_t vlen = 18;

	memset(val, 0, sizeof(val));
	memcpy(val, &d->id, 8);
	memcpy(val + 8, &d->date_added, 8);
	memcpy(val + 16, &d->flags, 2);
	if (d->sibling != 0) {
		uint16_t num = 1, used = 8, size = 8;

		memcpy(val + 18, &num, 2);
		memcpy(val + 20, &used, 2);
		val[22] = APFS_DREC_EXT_TYPE_SIBLING_ID;
		val[23] = 0;
		memcpy(val + 24, &size, 2);
		memcpy(val + 26, &d->sibling, 8);
		vlen = sizeof(val);
	}
	return apfs_bt_put(&v->fs, key, klen, val, vlen);
}

/* What drec_find() looks for among the records of one hash, and the key it found it under */
struct same_ctx {
	const uint8_t *key;             /* the name's own key */
	uint32_t       klen;
	bool           fold, found;
	uint8_t       *out;
	uint32_t       olen;
	struct drec    d;
};

static int
same_cb(void *c, const uint8_t *key, uint32_t klen, const uint8_t *val, uint32_t vlen)
{
	struct same_ctx *sc = c;
	uint32_t nlh, want;

	if (klen < 13 || klen > DREC_KEY_MAX || memcmp(key, sc->key, 8) != 0) {
		return -1;
	}
	memcpy(&nlh, key + 8, 4);
	memcpy(&want, sc->key + 8, 4);
	if ((nlh ^ want) & ~(uint32_t)APFS_J_DREC_LEN_MASK) {
		return -1;              /* (past the hash's) */
	}
	if (!apfs_names_equal((const char *)key + 12, strnlen((const char *)key + 12, klen - 12), (const char *)sc->key + 12,
	    sc->klen - 13, sc->fold)) {
		return 0;
	}
	if (drec_decode(val, vlen, &sc->d) != 0) {
		return EIO;
	}
	memcpy(sc->out, key, klen);
	sc->olen = klen;
	sc->found = true;
	return -1;
}

/*
 * S10 port: the record of the name whose own key is KEY, and in KEY the one it is under: the same bytes, or another
 * spelling of the name. A name typed on the phone comes composed; what HFS+ kept is decomposed: without this the file
 * was not there, and another of the same name could be made beside it. (Plain ASCII has one spelling: no second look.)
 */
static int
drec_find(struct apfs_wvol *v, uint8_t *key, uint32_t *klen, struct drec *d)
{
	int err = drec_get(v, key, *klen, d);
	uint8_t own[DREC_KEY_MAX], lo[12];
	struct same_ctx sc = { .key = own, .klen = *klen, .fold = v->case_fold, .out = key };
	bool ascii = !v->case_fold;

	for (uint32_t i = 12; i < *klen && ascii; i++) {
		ascii = key[i] < 0x80;
	}
	if (err != ENOENT || ascii) {
		return err;
	}
	memcpy(own, key, *klen);
	memcpy(lo, key, 12);
	err = apfs_bt_walk(&v->fs, lo, 12, NULL, 0, same_cb, &sc);
	if (err != 0 && err != -1) {
		return err;
	}
	if (!sc.found) {
		return ENOENT;
	}
	*klen = sc.olen;
	*d = sc.d;
	return 0;
}

int
apfs_fs_lookup(struct apfs_wvol *v, uint64_t parent, const char *name, size_t len, uint64_t *id, uint8_t *dtype)
{
	uint8_t key[DREC_KEY_MAX];
	uint32_t klen = drec_key(v, parent, name, len, key);
	struct drec d;
	int err;

	if (klen == 0) {
		return len > 255 ? ENAMETOOLONG : ENOENT;
	}
	if ((err = drec_find(v, key, &klen, &d)) != 0) {
		return err;
	}
	*id = d.id;
	*dtype = (uint8_t)(d.flags & APFS_DREC_TYPE_MASK);
	return 0;
}

struct rd_ctx {
	uint64_t          dir;
	uint32_t          hash;             /* the hash the walk starts at, and how many of it to pass over */
	uint32_t          skip;
	uint32_t          last_hash, run;   /* the hash of the entry before, and how many of it there were */
	bool              started;
	apfs_fs_dirent_cb cb;
	void             *ctx;
	int               stopped;
};

static int
rd_cb(void *c, const uint8_t *key, uint32_t klen, const uint8_t *val, uint32_t vlen)
{
	struct rd_ctx *rc = c;
	struct drec d;
	uint64_t hdr;
	uint32_t nlh, h;
	int r;

	memcpy(&hdr, key, 8);
	if ((hdr & APFS_OBJ_ID_MASK) != rc->dir || (uint8_t)(hdr >> APFS_OBJ_TYPE_SHIFT) != APFS_TYPE_DIR_REC) {
		return -1;
	}
	if (klen < 13 || drec_decode(val, vlen, &d) != 0) {
		return EIO;
	}
	memcpy(&nlh, key + 8, 4);
	h = nlh & ~(uint32_t)APFS_J_DREC_LEN_MASK;
	if (rc->started && h == rc->last_hash) {
		rc->run++;
	} else {
		rc->last_hash = h;
		rc->run = 0;
		rc->started = true;
	}
	if (h == rc->hash && rc->run < rc->skip) {
		return 0;               /* (given out before) */
	}
	r = rc->cb(rc->ctx, (const char *)key + 12, strnlen((const char *)key + 12, klen - 12), d.id,
	    (uint8_t)(d.flags & APFS_DREC_TYPE_MASK), APFS_COOKIE_FIRST + (((uint64_t)h << 16) | (rc->run + 1)));
	if (r != 0) {
		rc->stopped = r;
		return r;
	}
	return 0;
}

int
apfs_fs_readdir(struct apfs_wvol *v, uint64_t dir, uint64_t cookie, apfs_fs_dirent_cb cb, void *ctx)
{
	struct rd_ctx rc;
	uint8_t lo[12];
	uint64_t hdr = jkey(dir, APFS_TYPE_DIR_REC), hi = jkey(dir, APFS_TYPE_DIR_REC + 1);
	int err;

	if (cookie >= APFS_COOKIE_END) {
		return 0;
	}
	memset(&rc, 0, sizeof(rc));
	rc.dir = dir;
	rc.cb = cb;
	rc.ctx = ctx;
	if (cookie > APFS_COOKIE_FIRST) {
		cookie -= APFS_COOKIE_FIRST;
		rc.hash = (uint32_t)(cookie >> 16) & ~(uint32_t)APFS_J_DREC_LEN_MASK;
		rc.skip = (uint32_t)(cookie & 0xffff);
	}
	memcpy(lo, &hdr, 8);
	memcpy(lo + 8, &rc.hash, 4);
	/* (a key of the hash alone, no name: not after any entry of that hash) */
	err = apfs_bt_walk(&v->fs, lo, 12, &hi, 8, rd_cb, &rc);
	if (rc.stopped != 0) {
		return rc.stopped;
	}
	return err == -1 ? 0 : err;
}

struct dirseek {
	uint64_t hash, id;
	uint64_t found;
};

static int
dirseek_cb(void *ctx, const char *name, size_t len, uint64_t id, uint8_t dtype, uint64_t next)
{
	struct dirseek *ds = ctx;

	(void)name;
	(void)len;
	(void)dtype;
	if (next - APFS_COOKIE_FIRST > ((ds->hash << 16) | 0xffff)) {
		return 1;               /* (past all of its hash) */
	}
	if (id == ds->id) {
		ds->found = next;
		return 1;
	}
	return 0;
}

int
apfs_fs_dirseek(struct apfs_wvol *v, uint64_t dir, const char *name, size_t len, uint64_t *cookie)
{
	uint8_t key[DREC_KEY_MAX];
	uint32_t klen = drec_key(v, dir, name, len, key), nlh;
	struct dirseek ds = { 0 };
	struct drec d;
	int err;

	if (klen == 0) {
		return len > 255 ? ENAMETOOLONG : ENOENT;
	}
	if ((err = drec_find(v, key, &klen, &d)) != 0) {
		return err;
	}
	memcpy(&nlh, key + 8, 4);
	ds.hash = nlh & ~(uint32_t)APFS_J_DREC_LEN_MASK;
	ds.id = d.id;
	if ((err = apfs_fs_readdir(v, dir, APFS_COOKIE_FIRST + (ds.hash << 16), dirseek_cb, &ds)) != 0 && err != 1) {
		return err;
	}
	if (ds.found == 0) {
		return ENOENT;
	}
	*cookie = ds.found;
	return 0;
}

/* ---- siblings: the names of an inode with several ---- */

static int
sib_put(struct apfs_wvol *v, uint64_t id, uint64_t sid, uint64_t parent, const char *name)
{
	uint8_t key[16], val[8 + 2 + 256];
	uint64_t h = jkey(id, APFS_TYPE_SIBLING_LINK), mk = jkey(sid, APFS_TYPE_SIBLING_MAP);
	uint16_t nl = (uint16_t)(strlen(name) + 1);
	int err;

	memcpy(key, &h, 8);
	memcpy(key + 8, &sid, 8);
	memcpy(val, &parent, 8);
	memcpy(val + 8, &nl, 2);
	memcpy(val + 10, name, nl);
	if ((err = apfs_bt_put(&v->fs, key, 16, val, 10u + nl)) != 0) {
		return err;
	}
	return apfs_bt_put(&v->fs, &mk, 8, &id, 8);
}

static int
sib_del(struct apfs_wvol *v, uint64_t id, uint64_t sid)
{
	uint8_t key[16];
	uint64_t h = jkey(id, APFS_TYPE_SIBLING_LINK), mk = jkey(sid, APFS_TYPE_SIBLING_MAP);
	int err;

	memcpy(key, &h, 8);
	memcpy(key + 8, &sid, 8);
	if ((err = apfs_bt_del(&v->fs, key, 16)) != 0) {
		return err;
	}
	return apfs_bt_del(&v->fs, &mk, 8);
}

struct sib_first {
	uint64_t id;
	uint64_t sid, parent;
	uint32_t count;
	char     name[256];
};

static int
sib_cb(void *c, const uint8_t *key, uint32_t klen, const uint8_t *val, uint32_t vlen)
{
	struct sib_first *sf = c;
	uint64_t h, sid, parent;
	uint16_t nl;

	memcpy(&h, key, 8);
	if ((h & APFS_OBJ_ID_MASK) != sf->id || (uint8_t)(h >> APFS_OBJ_TYPE_SHIFT) != APFS_TYPE_SIBLING_LINK) {
		return -1;
	}
	if (klen < 16 || vlen < 11) {
		return EIO;
	}
	memcpy(&sid, key + 8, 8);
	memcpy(&parent, val, 8);
	memcpy(&nl, val + 8, 2);
	if (sf->count++ == 0) {
		sf->sid = sid;
		sf->parent = parent;
		if (nl == 0 || nl > sizeof(sf->name) || 10u + nl > vlen) {
			return EIO;
		}
		memcpy(sf->name, val + 10, nl);
		sf->name[nl - 1] = 0;
	}
	return 0;
}

/* The inode's sibling of the lowest id (the primary link), and how many there are */
static int
sib_first(struct apfs_wvol *v, uint64_t id, struct sib_first *sf)
{
	uint8_t lo[16];
	uint64_t h = jkey(id, APFS_TYPE_SIBLING_LINK), z = 0, hi = jkey(id, APFS_TYPE_SIBLING_LINK + 1);
	int err;

	memset(sf, 0, sizeof(*sf));
	sf->id = id;
	memcpy(lo, &h, 8);
	memcpy(lo + 8, &z, 8);
	err = apfs_bt_walk(&v->fs, lo, 16, &hi, 8, sib_cb, sf);
	return err == -1 ? 0 : err;
}

/* The inode's parent and name made its primary link's (the lowest sibling's), when it has siblings */
static void
sib_primary(struct ino *i, const struct sib_first *sf)
{
	if (sf->count != 0) {
		IV(i)->parent_id = sf->parent;
		strlcpy(i->name, sf->name, sizeof(i->name));
		i->has_name = true;
	}
}

/* ---- a data stream's extents ---- */

struct extent {
	uint64_t logical;       /* bytes */
	uint64_t length;        /* bytes */
	uint64_t phys;          /* block; 0: a hole */
	bool     sealed;        /* round 179: its bytes are, on the device */
};

struct extents {
	struct extent *e;
	uint32_t       n, room;
};

/* One more at the end of the list */
static int
extents_add(struct extents *xs, struct extent x)
{
	if (xs->n == xs->room) {
		uint32_t room = xs->room ? xs->room * 2 : 16;
		struct extent *e = apfs_alloc(room * sizeof(*e));

		if (e == NULL) {
			return ENOMEM;
		}
		if (xs->e != NULL) {
			memcpy(e, xs->e, xs->n * sizeof(*e));
			apfs_free(xs->e, xs->room * sizeof(*e));
		}
		xs->e = e;
		xs->room = room;
	}
	xs->e[xs->n++] = x;
	return 0;
}

static void
extents_free(struct extents *xs)
{
	if (xs->e != NULL) {
		apfs_free(xs->e, xs->room * sizeof(*xs->e));
	}
	memset(xs, 0, sizeof(*xs));
}

/* The extent of STREAM that holds byte AT: ENOENT if none (past the end) */
static int
extent_at(struct apfs_wvol *v, uint64_t stream, uint64_t at, struct extent *e)
{
	uint8_t key[16], kout[16], val[24];
	uint64_t h = jkey(stream, APFS_TYPE_FILE_EXTENT), hdr, lf;
	uint32_t kl, vl;
	int err;

	memcpy(key, &h, 8);
	memcpy(key + 8, &at, 8);
	if ((err = apfs_bt_floor(&v->fs, key, 16, kout, sizeof(kout), &kl, val, sizeof(val), &vl)) != 0) {
		return err;
	}
	memcpy(&hdr, kout, 8);
	if (hdr != h || kl < 16 || vl < 24) {
		return ENOENT;
	}
	memcpy(&e->logical, kout + 8, 8);
	memcpy(&lf, val, 8);
	memcpy(&e->phys, val + 8, 8);
	memcpy(&hdr, val + 16, 8);
	e->length = lf & APFS_J_FILE_EXTENT_LEN_MASK;
	e->sealed = v->vault && hdr == APFS_CRYPTO_B2L && e->phys != 0;
	return at < e->logical + e->length ? 0 : ENOENT;
}

static int
ext_put(struct apfs_wvol *v, uint64_t stream, uint64_t logical, uint64_t length, uint64_t phys, bool sealed)
{
	uint8_t key[16];
	uint64_t h = jkey(stream, APFS_TYPE_FILE_EXTENT);
	struct apfs_j_file_extent_val fe = { length, phys, sealed ? APFS_CRYPTO_B2L : 0 };

	memcpy(key, &h, 8);
	memcpy(key + 8, &logical, 8);
	return apfs_bt_put(&v->fs, key, 16, &fe, (uint32_t)sizeof(fe));
}

static int
ext_del(struct apfs_wvol *v, uint64_t stream, uint64_t logical)
{
	uint8_t key[16];
	uint64_t h = jkey(stream, APFS_TYPE_FILE_EXTENT);

	memcpy(key, &h, 8);
	memcpy(key + 8, &logical, 8);
	return apfs_bt_del(&v->fs, key, 16);
}

static int
ref_put(struct apfs_wvol *v, uint64_t phys, uint64_t blocks, uint64_t owner)
{
	uint64_t key = jkey(phys, APFS_TYPE_EXTENT);
	struct apfs_j_phys_ext_val pe;

	memset(&pe, 0, sizeof(pe));
	pe.len_and_kind = blocks | ((uint64_t)1 << APFS_PEXT_KIND_SHIFT);   /* (APFS_KIND_NEW) */
	pe.owning_obj_id = owner;
	pe.refcnt = 1;
	return apfs_bt_put(&v->extref, &key, 8, &pe, (uint32_t)sizeof(pe));
}

/*
 * S10 port, round 176: the extent-reference records, which count who uses a run of blocks. A clone shares its blocks with
 * what it was made of: one record, two references. A record is cut where only a part of it changes hands; an extent of a file
 * may lie across several of them.
 */
struct phys {
	uint64_t at, blocks, owner;
	int32_t  refs;
};

/* The record that counts block AT */
static int
phys_at(struct apfs_wvol *v, uint64_t at, struct phys *p)
{
	struct apfs_j_phys_ext_val pe;
	uint64_t key = jkey(at, APFS_TYPE_EXTENT), first;
	uint32_t kl, vl;
	int err = apfs_bt_floor(&v->extref, &key, 8, &first, 8, &kl, &pe, (uint32_t)sizeof(pe), &vl);

	if (err != 0 && err != ENOENT) {
		return err;
	}
	if (err == 0 && kl == 8 && vl == sizeof(pe) && first >> APFS_OBJ_TYPE_SHIFT == APFS_TYPE_EXTENT) {
		p->at = first & APFS_OBJ_ID_MASK;
		p->blocks = pe.len_and_kind & APFS_PEXT_LEN_MASK;
		p->owner = pe.owning_obj_id;
		p->refs = pe.refcnt;
		if (at - p->at < p->blocks && p->refs > 0) {
			return 0;
		}
	}
	return fail(v, EIO, "blocks of a file that nobody counts");
}

static int
phys_put(struct apfs_wvol *v, const struct phys *p)
{
	uint64_t key = jkey(p->at, APFS_TYPE_EXTENT);
	struct apfs_j_phys_ext_val pe;

	memset(&pe, 0, sizeof(pe));
	pe.len_and_kind = p->blocks | ((uint64_t)1 << APFS_PEXT_KIND_SHIFT);        /* (APFS_KIND_NEW) */
	pe.owning_obj_id = p->owner;
	pe.refcnt = p->refs;
	return apfs_bt_put(&v->extref, &key, 8, &pe, (uint32_t)sizeof(pe));
}

/* BLOCKS blocks from AT on have MORE references (1 or -1): with none left they are free */
static int
refs_change(struct apfs_wvol *v, uint64_t at, uint64_t blocks, int more)
{
	int err = 0;

	while (blocks > 0 && err == 0) {
		struct phys whole, part;
		uint64_t n;

		if ((err = phys_at(v, at, &whole)) != 0) {
			break;
		}
		n = MIN(blocks, whole.at + whole.blocks - at);
		part = (struct phys){ at, n, whole.owner, whole.refs + more };
		if (at > whole.at) {
			err = phys_put(v, &(struct phys){ whole.at, at - whole.at, whole.owner, whole.refs });
		}
		if (err == 0 && at + n < whole.at + whole.blocks) {
			err = phys_put(v, &(struct phys){ at + n, whole.at + whole.blocks - at - n, whole.owner, whole.refs });
		}
		if (err == 0 && part.refs > 0) {
			err = phys_put(v, &part);
			if (err == 0 && part.refs == 1 && more < 0) {
				err = apfs_w_lone(v->w, at, n);
			}
		} else if (err == 0) {
			if (at == whole.at) {
				uint64_t key = jkey(at, APFS_TYPE_EXTENT);

				err = apfs_bt_del(&v->extref, &key, 8);
			}
			if (err == 0) {
				err = apfs_w_free(v->w, at, n);
			}
		}
		at += n;
		blocks -= n;
	}
	return err;
}

/* A stream's state as its owner keeps it: an inode's data stream and sparse count, or an xattr's (no holes) */
struct stream {
	uint64_t              id;
	struct apfs_j_dstream *ds;
	uint64_t             *sparse;       /* NULL: holes are not allowed (an xattr's) */
	bool                  dsid;         /* it has a DSTREAM_ID record (an inode's) */
	bool                  seal;         /* round 179: what it gets new is sealed */
};

/* ---- sealed files (round 179, docs/vault.md) ---- */

/* BLOCKS of a file's bytes at P: what is SEALED there goes another way (never as it is, when there is none) */
static int
data_io(struct apfs_wvol *v, bool write, bool sealed, uint64_t p, void *buf, uint64_t blocks)
{
	const struct apfs_dev *d = &v->w->dev;
	const uint32_t bs = v->w->bs;

	if (sealed) {
		return d->sealed != NULL ? d->sealed(d->ctx, write, p * bs, buf, blocks * bs) : EPERM;
	}
	return write ? d->write(d->ctx, p * bs, buf, blocks * bs) : d->read(d->ctx, p * bs, buf, blocks * bs);
}

bool
apfs_fs_protects(uint32_t pclass, const char *name)
{
	return ((pclass >= 1 && pclass <= 3) || pclass == 7) && strncmp(name, ".b2l-", 5) != 0;         /* (A, B, C, and CX: PROTECTION_CLASS_...) */
}

/* Is what I gets new to be sealed? */
static bool
wants_seal(const struct apfs_wvol *v, const struct ino *i)
{
	return v->seal && S_TYPE(IV(i)->mode) == S_REG && apfs_fs_protects(IV(i)->default_protection_class, i->has_name ? i->name : "");
}

/*
 * May these blocks of the stream be read and written now (FRESH: and new ones got)? EPERM without the key, when one of them is
 * sealed or a new one would be. Asked before anything is changed: a refusal half-way would stop the volume.
 */
static int
locked(struct apfs_wvol *v, const struct stream *s, uint64_t lblk, uint64_t want, bool fresh)
{
	const uint32_t bs = v->w->bs;

	if (!v->vault || v->key) {
		return 0;
	}
	if (fresh && s->seal) {
		return EPERM;
	}
	for (uint64_t at = lblk * bs; at < (lblk + want) * bs;) {
		struct extent e;
		const int err = extent_at(v, s->id, at, &e);

		if (err != 0) {
			return err == ENOENT ? 0 : err;
		}
		if (e.sealed) {
			return EPERM;
		}
		at = e.logical + e.length;
	}
	return 0;
}

/* *PBLK, of the stream's block LBLK, with the bit that says it is sealed if it is */
static int
sealed_at(struct apfs_wvol *v, uint64_t stream, uint64_t lblk, uint64_t *pblk)
{
	struct extent e;
	int err = 0;

	if (v->vault && *pblk != 0 && (err = extent_at(v, stream, lblk * v->w->bs, &e)) == 0 && e.sealed) {
		*pblk |= APFS_FS_SEALED;
	}
	return err;
}

static int
dsid_put(struct apfs_wvol *v, uint64_t stream, bool on)
{
	uint64_t k = jkey(stream, APFS_TYPE_DSTREAM_ID);
	struct apfs_j_dstream_id_val dv = { 1 };

	return on ? apfs_bt_put(&v->fs, &k, 8, &dv, (uint32_t)sizeof(dv)) : apfs_bt_del(&v->fs, &k, 8);
}

/* The stream's allocated end made END blocks (more), with a hole: the extent before it lengthened if it is one */
static int
stream_extend(struct apfs_wvol *v, struct stream *s, uint64_t end)
{
	uint32_t bs = v->w->bs;
	uint64_t have = s->ds->alloced_size / bs;
	struct extent last;
	int err;

	if (end <= have) {
		return 0;
	}
	if (s->sparse == NULL) {
		return fail(v, EINVAL, "a hole in a stream that cannot have one");
	}
	if (have != 0 && extent_at(v, s->id, have * bs - 1, &last) == 0 && last.phys == 0) {
		err = ext_put(v, s->id, last.logical, last.length + (end - have) * bs, 0, false);
	} else {
		if (have == 0 && s->dsid && (err = dsid_put(v, s->id, true)) != 0) {
			return err;
		}
		err = ext_put(v, s->id, have * bs, (end - have) * bs, 0, false);
	}
	if (err == 0) {
		*s->sparse += (end - have) * bs;
		s->ds->alloced_size = end * bs;
	}
	return err;
}

/* N new blocks from P on put at LBLK of the stream, where no record is: one extent with what is before, if they come right after it */
static int
stream_place(struct apfs_wvol *v, struct stream *s, uint64_t lblk, uint64_t p, uint64_t n)
{
	const uint32_t bs = v->w->bs;
	struct extent prev;
	struct phys r;
	int err;

	if (lblk == 0 || (err = extent_at(v, s->id, lblk * bs - 1, &prev)) == ENOENT || (err == 0 && (prev.phys == 0 || prev.phys + prev.length / bs != p || prev.sealed != s->seal))) {
		if ((err = ext_put(v, s->id, lblk * bs, n * bs, p, s->seal)) != 0) {
			return err;
		}
		return ref_put(v, p, n, s->id);
	}
	if (err != 0 || (err = ext_put(v, s->id, prev.logical, prev.length + n * bs, prev.phys, prev.sealed)) != 0 || (err = phys_at(v, p - 1, &r)) != 0) {
		return err;
	}
	/* (and one record with theirs, when they are nobody else's) */
	if (r.refs != 1 || r.owner != s->id || r.at + r.blocks != p) {
		return ref_put(v, p, n, s->id);
	}
	r.blocks += n;
	return phys_put(v, &r);
}

/* How many of N blocks from AT on are of one file alone, and may be written over where they are */
static int
blocks_own(struct apfs_wvol *v, uint64_t at, uint64_t n, uint64_t *own)
{
	int err = 0;

	n = apfs_w_not_lone(v->w, at, n);
	for (*own = 0; *own < n;) {
		struct phys r;

		if ((err = phys_at(v, at + *own, &r)) != 0 || r.refs != 1) {
			break;
		}
		*own = MIN(n, r.at + r.blocks - at);
	}
	return err;
}

/*
 * S10 port, round 176: the stream's blocks from LBLK on, WANT at most, for somebody who writes over them: *PHYS the first, *GOT
 * how many. Those it shares with a clone get a copy first, on the device before anything names it, and the stream has the copy:
 * then the write goes where every write goes. (Some more than asked, with v->widen: who writes one page writes the next.)
 */
#define OWN_STEP 64u
static int
stream_own(struct apfs_wvol *v, struct stream *s, uint64_t lblk, uint64_t want, uint64_t *phys, uint64_t *got)
{
	struct apfs_w *w = v->w;
	const uint32_t bs = w->bs;
	const uint64_t before = w->changes;
	struct extent e;
	struct phys r;
	uint64_t hs, he, at, from, to, n, p;
	uint8_t *buf;
	int err;

	if ((err = extent_at(v, s->id, lblk * bs, &e)) != 0 || e.phys == 0) {
		return err == ENOENT || err == 0 ? fail(v, EIO, "no blocks where some should be") : err;
	}
	hs = e.logical / bs;
	he = (e.logical + e.length) / bs;
	at = e.phys + (lblk - hs);
	if ((err = blocks_own(v, at, MIN(want, he - lblk), got)) != 0) {
		return err;
	}
	if (*got != 0) {
		*phys = at;
		return 0;
	}
	if ((err = phys_at(v, at, &r)) != 0) {
		return err;
	}
	from = lblk;
	to = lblk + MIN(want, 4 * OWN_STEP);
	/* (only what is shared: nobody writes there now. In a run of its own a neighbour may be on its way to the device) */
	if (v->widen && r.refs > 1) {
		from -= from % OWN_STEP;
		to += (OWN_STEP - to % OWN_STEP) % OWN_STEP;
	}
	/* (one record's, and one extent's) */
	from = MAX(from, MAX(hs, r.at > e.phys ? hs + (r.at - e.phys) : hs));
	to = MIN(to, MIN(he, lblk + (r.at + r.blocks - at)));
	if ((err = apfs_w_alloc_most(w, to - from, &p, &n)) != 0) {
		return err;
	}
	if (n < to - from) {
		from = lblk < from + n ? from : lblk + 1 - n;
		to = from + n;
	}
	at = e.phys + (from - hs);
	if ((buf = apfs_alloc(OWN_STEP * bs)) == NULL) {
		err = ENOMEM;
	}
	for (uint64_t done = 0; done < n && err == 0; done += OWN_STEP) {
		const uint64_t some = MIN(n - done, OWN_STEP);

		if ((err = data_io(v, false, e.sealed, at + done, buf, some)) == 0) {
			err = data_io(v, true, s->seal, p + done, buf, some);
		}
	}
	if (buf != NULL) {
		apfs_free(buf, OWN_STEP * bs);
	}
	if (err != 0) {
		/* (nobody's yet: back they go, and nothing is half done) */
		const int e2 = apfs_w_free(w, p, n);

		if (e2 == 0) {
			w->changes = before;
		}
		return err;
	}
	if ((err = from > hs ? ext_put(v, s->id, e.logical, (from - hs) * bs, e.phys, e.sealed) : ext_del(v, s->id, e.logical)) != 0 ||
	    (to < he && (err = ext_put(v, s->id, to * bs, (he - to) * bs, e.phys + (to - hs), e.sealed)) != 0) ||
	    (err = stream_place(v, s, from, p, n)) != 0 || (err = refs_change(v, at, n, -1)) != 0) {
		return err;
	}
	w->copied += n;
	*phys = p + (lblk - from);
	*got = MIN(want, to - lblk);
	return 0;
}

/* Blocks for the hole at LBLK: at most WANT of them, as many as lie together; *PHYS the first, *GOT how many */
static int
stream_fill(struct apfs_wvol *v, struct stream *s, uint64_t lblk, uint64_t want, uint64_t *phys, uint64_t *got)
{
	uint32_t bs = v->w->bs;
	struct extent h;
	uint64_t hs, he, n, p;
	int err;

	if ((err = extent_at(v, s->id, lblk * bs, &h)) != 0) {
		return err == ENOENT ? fail(v, EIO, "no extent where one should be") : err;
	}
	if (h.phys != 0) {
		return stream_own(v, s, lblk, want, phys, got);
	}
	hs = h.logical / bs;
	he = (h.logical + h.length) / bs;
	if ((err = apfs_w_alloc_most(v->w, MIN(want, he - lblk), &p, &n)) != 0) {
		return err;
	}
	/* the hole's record goes; what is left of it before and after, and the blocks, take its place */
	if ((err = ext_del(v, s->id, h.logical)) != 0) {
		return err;
	}
	if (lblk > hs && (err = ext_put(v, s->id, hs * bs, (lblk - hs) * bs, 0, false)) != 0) {
		return err;
	}
	if ((err = stream_place(v, s, lblk, p, n)) != 0) {
		return err;
	}
	if (lblk + n < he && (err = ext_put(v, s->id, (lblk + n) * bs, (he - lblk - n) * bs, 0, false)) != 0) {
		return err;
	}
	*s->sparse -= n * bs;
	*phys = p;
	*got = n;
	return 0;
}

/* Blocks appended (a stream with no holes, an xattr's): COUNT of them, in runs as long as there are */
static int
stream_append(struct apfs_wvol *v, struct stream *s, uint64_t count)
{
	uint32_t bs = v->w->bs;

	while (count > 0) {
		uint64_t n, p, at = s->ds->alloced_size / bs;
		int err;

		if ((err = apfs_w_alloc_most(v->w, count, &p, &n)) != 0 || (err = ext_put(v, s->id, at * bs, n * bs, p, s->seal)) != 0 || (err = ref_put(v, p, n, s->id)) != 0) {
			return err;
		}
		s->ds->alloced_size += n * bs;
		count -= n;
	}
	return 0;
}

/*
 * The stream cut to KEEP blocks: extents past it given back, the one across shortened. S10 port: with MOST not zero no
 * more than MOST extents, from the last back: what is left then is a whole stream, only longer than asked.
 */
static int
stream_shrink(struct apfs_wvol *v, struct stream *s, uint64_t keep, uint32_t most)
{
	uint32_t bs = v->w->bs;
	uint64_t left = s->ds->alloced_size, end;
	struct extents ex = { NULL, 0, 0 };
	int err = 0;

	if (keep * bs >= left) {
		return 0;
	}
	while (left > keep * bs && (most == 0 || ex.n < most) && err == 0) {
		struct extent e;

		if ((err = extent_at(v, s->id, left - 1, &e)) == ENOENT) {
			err = fail(v, EIO, "no extent where one should be");
		} else if (err == 0) {
			e.length = left - e.logical;
			if (e.phys != 0) {
				/* round 176: no more of it at once than one record counts (a clone's lies across many) */
				struct phys r;

				if ((err = phys_at(v, e.phys + e.length / bs - 1, &r)) == 0 && r.at > e.phys) {
					const uint64_t before = r.at - e.phys;

					e = (struct extent){ e.logical + before * bs, e.length - before * bs, r.at, e.sealed };
				}
			}
			if (err == 0 && (err = extents_add(&ex, e)) == 0) {
				left = e.logical;
			}
		}
	}
	end = MAX(left, keep * bs);
	/* the extents past the new end go, the one across it is made shorter */
	for (uint64_t at = s->ds->alloced_size; at > end && err == 0;) {
		struct extent e;

		if ((err = extent_at(v, s->id, at - 1, &e)) == 0) {
			err = e.logical >= end ? ext_del(v, s->id, e.logical) : ext_put(v, s->id, e.logical, end - e.logical, e.phys, e.sealed);
			at = e.logical;
		}
	}
	/* (in the order of the file: the free queue takes blocks in order best) */
	for (uint32_t k = ex.n; k-- > 0 && err == 0;) {
		const struct extent *e = &ex.e[k];
		const uint64_t cut = e->logical < end ? end - e->logical : 0;

		if (e->phys != 0) {
			err = refs_change(v, e->phys + cut / bs, (e->length - cut) / bs, -1);
		} else if (s->sparse != NULL) {
			*s->sparse -= e->length - cut;
		}
	}
	extents_free(&ex);
	if (err == 0) {
		s->ds->alloced_size = end;
		if (s->ds->alloced_size == 0 && s->dsid) {
			err = dsid_put(v, s->id, false);
		}
	}
	return err;
}

/* Bytes of the stream at OFF read from the device (holes and past the end read as zeroes) */
static int
stream_read(struct apfs_wvol *v, uint64_t stream, uint64_t off, uint8_t *buf, uint64_t len)
{
	struct apfs_w *w = v->w;
	uint32_t bs = w->bs;
	uint8_t *blk = apfs_alloc(bs);
	int err = 0;

	if (blk == NULL) {
		return ENOMEM;
	}
	while (len > 0 && err == 0) {
		struct extent e;
		uint64_t in = off % bs, take = MIN(len, (uint64_t)bs - in);

		if ((err = extent_at(v, stream, off, &e)) == ENOENT || (err == 0 && e.phys == 0)) {
			memset(buf, 0, take);
			err = 0;
		} else if (err == 0) {
			uint64_t pb = e.phys + (off - e.logical) / bs;

			if ((err = data_io(v, false, e.sealed, pb, blk, 1)) == 0) {
				memcpy(buf, blk + in, take);
			}
		}
		off += take;
		buf += take;
		len -= take;
	}
	apfs_free(blk, bs);
	return err;
}

/* Bytes of the stream at OFF written to its blocks, which are there: whole blocks as they are, the others read first */
static int
stream_put_bytes(struct apfs_wvol *v, uint64_t stream, uint64_t off, const uint8_t *buf, uint64_t len)
{
	struct apfs_w *w = v->w;
	uint32_t bs = w->bs;
	uint8_t *blk = apfs_alloc(bs);
	int err = 0;

	if (blk == NULL) {
		return ENOMEM;
	}
	while (len > 0 && err == 0) {
		struct extent e;
		uint64_t in = off % bs, take = MIN(len, (uint64_t)bs - in), pb;

		if ((err = extent_at(v, stream, off, &e)) != 0 || e.phys == 0) {
			err = fail(v, EIO, "a block written that has not been allocated");
			break;
		}
		pb = e.phys + (off - e.logical) / bs;
		if (take == bs) {
			err = data_io(v, true, e.sealed, pb, (void *)(uintptr_t)buf, 1);
		} else if ((err = data_io(v, false, e.sealed, pb, blk, 1)) == 0) {
			memcpy(blk + in, buf, take);
			err = data_io(v, true, e.sealed, pb, blk, 1);
		}
		off += take;
		buf += take;
		len -= take;
	}
	apfs_free(blk, bs);
	return err;
}

/* ---- a regular file's contents ---- */

static int
file_stream(struct apfs_wvol *v, struct ino *i, struct stream *s)
{
	if (S_TYPE(IV(i)->mode) != S_REG) {
		return S_TYPE(IV(i)->mode) == S_DIR ? EISDIR : EINVAL;
	}
	if (!i->has_ds) {
		memset(&i->ds, 0, sizeof(i->ds));
	}
	s->id = IV(i)->private_id;
	s->ds = &i->ds;
	s->sparse = &i->sparse;
	s->dsid = true;
	s->seal = wants_seal(v, i);
	return 0;
}

/* locked(), for a file's blocks by its number; FRESH: whether it may get new ones too */
static int
file_locked(struct apfs_wvol *v, uint64_t id, uint64_t lblk, uint64_t want, bool fresh)
{
	struct stream s;
	struct ino i;
	int err;

	if (!v->vault || v->key) {
		return 0;
	}
	if ((err = ino_load(v, id, &i)) == 0) {
		if ((err = file_stream(v, &i, &s)) == 0) {
			err = locked(v, &s, lblk, want, fresh);
		}
		ino_free(v, &i);
	}
	return err;
}

int
apfs_fs_map(struct apfs_wvol *v, uint64_t id, uint64_t lblk, uint64_t want, bool alloc, uint64_t *pblk, uint64_t *run)
{
	uint32_t bs = v->w->bs;
	struct stream s;
	struct extent e;
	struct ino i;
	int err;

	if (want == 0) {
		want = 1;
	}
	if (!alloc) {
		struct apfs_fs_inode st;

		/* (no inode loaded beyond what the stream's id needs: the hot path of reads) */
		if ((err = apfs_fs_stat(v, id, &st)) != 0) {
			return err;
		}
		if ((err = extent_at(v, st.stream, lblk * bs, &e)) == ENOENT) {
			*pblk = 0;
			*run = want;
			return 0;
		}
		if (err != 0) {
			return err;
		}
		*pblk = e.phys == 0 ? 0 : (e.phys + (lblk * bs - e.logical) / bs) | (e.sealed ? APFS_FS_SEALED : 0);
		*run = MIN(want, (e.logical + e.length) / bs - lblk);
		return 0;
	}
	if (lblk > APFS_FS_SIZE_MAX / bs || want > APFS_FS_SIZE_MAX / bs - lblk) {
		return EFBIG;
	}
	op_begin(v);
	if ((err = ino_load(v, id, &i)) != 0) {
		return op_end(v, err);
	}
	if ((err = file_stream(v, &i, &s)) == 0 && (err = locked(v, &s, lblk, want, true)) == 0 &&
	    (err = stream_extend(v, &s, lblk + want)) == 0 && (err = stream_fill(v, &s, lblk, want, pblk, run)) == 0 &&
	    (err = sealed_at(v, s.id, lblk, pblk)) == 0) {
		i.has_ds = true;
		err = ino_store(v, &i);
	}
	ino_free(v, &i);
	return op_end(v, err);
}

static int
resize(struct apfs_wvol *v, uint64_t id, uint64_t size, bool shrink, bool touch_always)
{
	uint32_t bs = v->w->bs;
	struct stream s;
	struct ino i;
	int err;

	if (size > APFS_FS_SIZE_MAX) {
		return EFBIG;
	}
	op_begin(v);
	if ((err = ino_load(v, id, &i)) != 0) {
		return op_end(v, err);
	}
	if ((err = file_stream(v, &i, &s)) != 0) {
		goto out;
	}
	if (shrink && (size != i.ds.size || i.ds.alloced_size / bs > (i.ds.size + bs - 1) / bs)) {
		/*
		 * S10 port: longer too: what a write put past the end, and a crash left there before the length was moved,
		 * goes first. The new length would have made it the file's.
		 */
		const uint64_t end = MIN(size, i.ds.size);

		/* (round 179: the block the end falls in is read and written: not without its key, and nothing is changed then) */
		if (end % bs != 0 && size != i.ds.size && (err = locked(v, &s, end / bs, 1, false)) != 0) {
			goto out;
		}
		err = stream_shrink(v, &s, (end + bs - 1) / bs, 0);
		/* the last block's bytes past the end: zeroes, for a later growth to find */
		if (err == 0 && end % bs != 0 && size != i.ds.size) {
			struct extent e;

			if (extent_at(v, s.id, end, &e) == 0 && e.phys != 0) {
				uint8_t *z = apfs_alloc(bs - end % bs);

				if (z == NULL) {
					err = ENOMEM;
				} else {
					uint64_t p, run;

					/* (a block shared with a clone is not written over) */
					if ((err = stream_own(v, &s, end / bs, 1, &p, &run)) == 0) {
						err = stream_put_bytes(v, s.id, end, z, bs - end % bs);
					}
					apfs_free(z, bs - end % bs);
				}
			}
		}
	} else if (!touch_always && size <= i.ds.size) {
		goto out;
	} else if (size < i.ds.size) {
		size = i.ds.size;               /* (written within: the length stays) */
	}
	if (err == 0 && size > i.ds.size) {
		/* longer: a hole to the new end (past what is allocated already) */
		err = stream_extend(v, &s, (size + bs - 1) / bs);
	}
	if (err == 0) {
		i.ds.size = size;
		i.has_ds = i.ds.size != 0 || i.ds.alloced_size != 0;
		touch(v, &i, true);
		err = ino_store(v, &i);
	}
out:
	ino_free(v, &i);
	return op_end(v, err);
}

int
apfs_fs_truncate(struct apfs_wvol *v, uint64_t id, uint64_t size)
{
	return resize(v, id, size, true, false);
}

int
apfs_fs_cut(struct apfs_wvol *v, uint64_t id, uint64_t size, uint32_t most, bool *more)
{
	const uint32_t bs = v->w->bs;
	const uint64_t keep = size / bs + (size % bs != 0);
	struct stream s;
	struct ino i;
	int err;

	*more = false;
	op_begin(v);
	if ((err = ino_load(v, id, &i)) != 0) {
		return op_end(v, err);
	}
	if (S_TYPE(IV(&i)->mode) == S_REG && i.has_ds && i.ds.alloced_size / bs > keep + most && (err = file_stream(v, &i, &s)) == 0 &&
	    (err = stream_shrink(v, &s, keep, most)) == 0) {
		*more = i.ds.alloced_size / bs > keep;
		i.ds.size = MIN(i.ds.size, i.ds.alloced_size);
		i.has_ds = i.ds.size != 0 || i.ds.alloced_size != 0;
		err = ino_store(v, &i);
	}
	ino_free(v, &i);
	return op_end(v, err);
}

int
apfs_fs_grow(struct apfs_wvol *v, uint64_t id, uint64_t size)
{
	return resize(v, id, size, false, false);
}

int
apfs_fs_written(struct apfs_wvol *v, uint64_t id, uint64_t size)
{
	return resize(v, id, size, false, true);
}

int
apfs_fs_write(struct apfs_wvol *v, uint64_t id, uint64_t off, const void *buf, uint64_t len)
{
	uint32_t bs = v->w->bs;
	uint64_t first = off / bs, last;
	int err = 0;

	if (len == 0) {
		return 0;
	}
	last = (off + len - 1) / bs;
	if ((err = file_locked(v, id, first, last + 1 - first, true)) != 0) {
		return err;
	}
	op_begin(v);
	/* blocks where there are none; a new one the write covers only in part is zeroed first (it reads as zeroes) */
	for (uint64_t b = first; b <= last && err == 0;) {
		uint64_t p, run;

		if ((err = apfs_fs_map(v, id, b, last + 1 - b, false, &p, &run)) != 0) {
			break;
		}
		if (p != 0) {
			err = apfs_fs_map(v, id, b, run, true, &p, &run);       /* (its own from now on) */
		} else if ((err = apfs_fs_map(v, id, b, last + 1 - b, true, &p, &run)) == 0) {
			for (uint64_t x = b; x < b + run && err == 0; x = (x == first && last > x && b + run - 1 > x) ? MAX(x + 1, last) : x + 1) {
				if (off > x * bs || off + len < (x + 1) * bs) {
					uint8_t *z = apfs_alloc(bs);

					if (z == NULL) {
						err = ENOMEM;
					} else {
						err = data_io(v, true, (p & APFS_FS_SEALED) != 0, (p & ~APFS_FS_SEALED) + (x - b), z, 1);
						apfs_free(z, bs);
					}
				}
			}
		}
		b += run;
	}
	if (err == 0) {
		struct apfs_fs_inode st;

		if ((err = apfs_fs_stat(v, id, &st)) == 0 && (err = stream_put_bytes(v, st.stream, off, buf, len)) == 0) {
			struct ino i;

			if ((err = ino_load(v, id, &i)) == 0) {
				if (off + len > i.ds.size) {
					i.ds.size = off + len;
				}
				i.ds.total_bytes_written += len;
				i.has_ds = true;
				touch(v, &i, true);
				err = ino_store(v, &i);
				ino_free(v, &i);
			}
		}
	}
	return op_end(v, err);
}

int
apfs_fs_read(struct apfs_wvol *v, uint64_t id, uint64_t off, void *buf, uint64_t len, uint64_t *got)
{
	struct apfs_fs_inode st;
	int err;

	*got = 0;
	if ((err = apfs_fs_stat(v, id, &st)) != 0) {
		return err;
	}
	if (off >= st.size) {
		return 0;
	}
	len = MIN(len, st.size - off);
	if ((err = stream_read(v, st.stream, off, buf, len)) == 0) {
		*got = len;
	}
	return err;
}

int
apfs_fs_copy_data(struct apfs_wvol *v, uint64_t src, uint64_t dst, uint64_t *at, uint64_t most)
{
	struct apfs_w *w = v->w;
	const uint32_t bs = w->bs;
	const uint64_t chunk = 64;      /* blocks a read and a write */
	const uint64_t before = w->changes;
	struct apfs_fs_inode st;
	bool whole = false;             /* (an error between two operations: nothing half done) */
	uint8_t *buf;
	int err;

	if ((err = apfs_fs_stat(v, src, &st)) != 0 || (err = file_locked(v, src, 0, (st.size + bs - 1) / bs, false)) != 0 ||
	    (err = file_locked(v, dst, 0, 1, true)) != 0) {
		return err;
	}
	if ((buf = apfs_alloc(chunk * bs)) == NULL) {
		return ENOMEM;
	}
	op_begin(v);
	/* the length first (a hole all through), then blocks where SRC has them */
	if (*at == 0) {
		err = apfs_fs_grow(v, dst, st.size);
	}
	while (err == 0 && most != 0 && *at != UINT64_MAX) {
		const uint64_t lb = *at / bs;
		struct extent e;
		uint64_t n, p, run;

		if (*at >= st.size || (err = extent_at(v, st.stream, *at, &e)) == ENOENT) {
			err = 0;
			*at = UINT64_MAX;
			break;
		}
		if (err == 0 && e.phys == 0) {
			*at = e.logical + e.length;
			continue;
		}
		n = err != 0 ? 0 : MIN(MIN(chunk, most), (MIN(e.logical + e.length, st.size) + bs - 1) / bs - lb);
		if (err != 0 || (err = data_io(v, false, e.sealed, e.phys + (*at - e.logical) / bs, buf, n)) != 0) {
			whole = true;
			break;
		}
		for (uint64_t done = 0; done < n && err == 0; done += run) {
			if ((err = apfs_fs_map(v, dst, lb + done, n - done, true, &p, &run)) == 0) {
				whole = (err = data_io(v, true, (p & APFS_FS_SEALED) != 0, p & ~APFS_FS_SEALED, buf + done * bs, run)) != 0;
			}
		}
		*at += n * bs;
		most -= n;
	}
	apfs_free(buf, chunk * bs);
	if (err != 0 && whole) {
		w->changes = before;
	}
	return op_end(v, err);
}

int
apfs_fs_map_own(struct apfs_wvol *v, uint64_t id, uint64_t lblk, uint64_t want, uint64_t *pblk, uint64_t *run)
{
	int err = apfs_fs_map(v, id, lblk, want, false, pblk, run);
	uint64_t own;

	if (err == 0 && *pblk != 0 && (err = blocks_own(v, *pblk & ~APFS_FS_SEALED, *run, &own)) == 0) {
		if (own == 0) {
			*pblk = 0;
			*run = 1;
		} else {
			*run = own;
		}
	}
	return err;
}

/* TO, whose blocks end at *AT, gets those of FROM from there to END (bytes, whole blocks), MOST runs at most: *AT where it is then */
static int
stream_share(struct apfs_wvol *v, const struct stream *from, struct stream *to, uint64_t *at, uint64_t end, uint32_t most)
{
	const uint32_t bs = v->w->bs;
	int err = 0;

	for (uint32_t n = 0; n < most && *at < end && err == 0; n++) {
		struct extent e, last;
		struct phys r;
		uint64_t some, p;

		if ((err = extent_at(v, from->id, *at, &e)) != 0) {
			return err == ENOENT ? fail(v, EIO, "no extent where one should be") : err;
		}
		some = MIN(e.logical + e.length, end) - *at;
		if (e.phys == 0) {
			err = stream_extend(v, to, (*at + some) / bs);
			*at += some;
			continue;
		}
		p = e.phys + (*at - e.logical) / bs;
		if ((err = phys_at(v, p, &r)) != 0) {
			return err;
		}
		some = MIN(some, (r.at + r.blocks - p) * bs);
		if (*at == 0 && to->dsid && (err = dsid_put(v, to->id, true)) != 0) {
			return err;
		}
		if (*at != 0 && extent_at(v, to->id, *at - 1, &last) == 0 && last.phys != 0 && last.phys + last.length / bs == p &&
		    last.sealed == e.sealed) {
			err = ext_put(v, to->id, last.logical, last.length + some, last.phys, last.sealed);
		} else {
			err = ext_put(v, to->id, *at, some, p, e.sealed);
		}
		if (err == 0) {
			err = refs_change(v, p, some / bs, 1);
		}
		*at += some;
		to->ds->alloced_size = *at;
	}
	return err;
}

bool
apfs_fs_shares(struct apfs_wvol *v)
{
	return (VSB(v)->apfs_incompatible_features & APFS_INCOMPAT_B2L_SHARED) != 0;
}

void
apfs_fs_set_shares(struct apfs_wvol *v, bool on)
{
	if (on) {
		VSB(v)->apfs_incompatible_features |= APFS_INCOMPAT_B2L_SHARED;
	} else {
		VSB(v)->apfs_incompatible_features &= ~APFS_INCOMPAT_B2L_SHARED;
	}
	v->w->changes++;
}

/* A block's number beside those of inodes, which are given one after the other from 16 on */
#define CLONE_BY_BLOCK  (1ull << 62)

int
apfs_fs_clone(struct apfs_wvol *v, uint64_t id, uint64_t *clone, uint32_t *users)
{
	struct phys r;
	uint64_t at, run;
	int err = apfs_fs_map(v, id, 0, 1, false, &at, &run);

	at &= ~APFS_FS_SEALED;
	*clone = id;
	*users = 1;
	if (err != 0 || at == 0 || apfs_w_not_lone(v->w, at, 1) == 0) {
		return err;
	}
	if ((err = phys_at(v, at, &r)) == 0 && r.refs > 1) {
		*clone = CLONE_BY_BLOCK | at;
		*users = (uint32_t)r.refs;
	}
	return err;
}

/* FNV-1a, 64 bits: of the blocks a file is made of */
static uint64_t
twin_mix(uint64_t h, uint64_t n)
{
	for (unsigned i = 0; i < 8; i++) {
		h = (h ^ (uint8_t)(n >> (8 * i))) * 0x100000001b3ull;
	}
	return h;
}

#define TWIN_MOST 4096u         /* pieces: a file of more is said to be none, rather than walked through */

int
apfs_fs_twin(struct apfs_wvol *v, uint64_t id, uint64_t *number)
{
	struct apfs_fs_inode st;
	const uint32_t bs = v->w->bs;
	uint64_t h = 0xcbf29ce484222325ull, at = 0, blocks;
	bool any = false;
	int err = apfs_fs_stat(v, id, &st);

	*number = 0;
	if (err != 0) {
		return err;
	}
	blocks = (st.size + bs - 1) / bs;
	h = twin_mix(h, st.size);
	for (uint32_t n = 0; at < blocks; n++) {
		uint64_t p, run;
		struct phys r;

		if (n == TWIN_MOST) {
			return 0;
		}
		if ((err = apfs_fs_map(v, id, at, blocks - at, false, &p, &run)) != 0) {
			return err;
		}
		if (run == 0) {
			return 0;
		}
		run = MIN(run, blocks - at);
		if (p != 0) {
			if (apfs_w_not_lone(v->w, p, 1) == 0) {
				return 0;
			}
			if ((err = phys_at(v, p, &r)) != 0) {
				return err;
			}
			if (r.refs < 2) {
				return 0;
			}
			run = MIN(run, r.at + r.blocks - p);
			any = true;
		}
		/* (one block at a time would be the same number however the pieces lie, but slow: a piece goes on where the last ended) */
		h = twin_mix(twin_mix(h, at), p);
		h = twin_mix(h, run);
		at += run;
	}
	if (any) {
		*number = h != 0 ? h : 1;
	}
	return 0;
}

/* The records of the extent-reference tree with more than one user, their blocks added up */
static int
shared_cb(void *ctx, const uint8_t *key, uint32_t klen, const uint8_t *val, uint32_t vlen)
{
	struct apfs_j_phys_ext_val pe;

	(void)key;
	(void)klen;
	if (vlen == sizeof(pe)) {
		memcpy(&pe, val, sizeof(pe));
		if (pe.refcnt > 1) {
			*(uint64_t *)ctx += pe.len_and_kind & APFS_PEXT_LEN_MASK;
		}
	}
	return 0;
}

int
apfs_fs_shared(struct apfs_wvol *v, uint64_t *blocks)
{
	uint64_t lo = jkey(0, 0);

	*blocks = 0;
	return apfs_bt_walk(&v->extref, &lo, 8, NULL, 0, shared_cb, blocks);
}

/* The extents of files from a key on, as many as there is room for */
#define APART_ROOM 256u
struct apart {
	struct {
		uint64_t stream, logical, length, phys;
		bool     sealed;
	}        e[APART_ROOM];
	uint32_t n;
};

static int
apart_cb(void *ctx, const uint8_t *key, uint32_t klen, const uint8_t *val, uint32_t vlen)
{
	struct apfs_j_file_extent_val fe;
	struct apart *a = ctx;
	uint64_t h, at;

	memcpy(&h, key, 8);
	if (h >> APFS_OBJ_TYPE_SHIFT != APFS_TYPE_FILE_EXTENT || klen != 16 || vlen != sizeof(fe)) {
		return 0;
	}
	if (a->n == APART_ROOM) {
		return -1;
	}
	memcpy(&at, key + 8, 8);
	memcpy(&fe, val, sizeof(fe));
	a->e[a->n].stream = h & APFS_OBJ_ID_MASK;
	a->e[a->n].logical = at;
	a->e[a->n].length = fe.len_and_flags & APFS_J_FILE_EXTENT_LEN_MASK;
	a->e[a->n].phys = fe.phys_block_num;
	a->e[a->n].sealed = fe.crypto_id == APFS_CRYPTO_B2L;    /* (asked only on a volume that has such) */
	a->n++;
	return 0;
}

int
apfs_fs_part(struct apfs_wvol *v, uint64_t at[2], uint64_t most, bool *more)
{
	const uint32_t bs = v->w->bs;
	struct apart *a = apfs_alloc(sizeof(*a));
	uint8_t lo[16];
	uint64_t h = jkey(at[0], APFS_TYPE_FILE_EXTENT);
	int err;

	if (a == NULL) {
		return ENOMEM;
	}
	a->n = 0;
	memcpy(lo, &h, 8);
	memcpy(lo + 8, &at[1], 8);
	if ((err = apfs_bt_walk(&v->fs, lo, 16, NULL, 0, apart_cb, a)) == -1) {
		err = 0;
	}
	*more = a->n == APART_ROOM;
	op_begin(v);
	for (uint32_t i = 0; i < a->n && err == 0; i++) {
		struct stream s = { a->e[i].stream, NULL, NULL, false, v->vault && a->e[i].sealed };

		for (uint64_t b = 0; b < a->e[i].length / bs && a->e[i].phys != 0 && err == 0;) {
			struct phys r;
			uint64_t p = 0, got = 0;

			if ((err = phys_at(v, a->e[i].phys + b, &r)) != 0) {
				break;
			}
			got = MIN(a->e[i].length / bs - b, r.at + r.blocks - (a->e[i].phys + b));
			if (r.refs > 1) {
				if (most == 0) {
					*more = true;
					at[0] = a->e[i].stream;
					at[1] = a->e[i].logical;
					goto out;
				}
				if ((err = stream_own(v, &s, a->e[i].logical / bs + b, MIN(got, most), &p, &got)) == 0) {
					most -= MIN(most, got);
				}
			}
			b += got;
		}
		at[0] = a->e[i].stream;
		at[1] = a->e[i].logical + a->e[i].length;
	}
out:
	apfs_free(a, sizeof(*a));
	return op_end(v, err);
}

int
apfs_fs_share_data(struct apfs_wvol *v, uint64_t src, uint64_t dst, uint64_t *at, uint32_t most)
{
	const uint32_t bs = v->w->bs;
	struct stream from, to;
	struct ino a, b;
	uint64_t end;
	int err;

	op_begin(v);
	if ((err = ino_load(v, src, &a)) != 0) {
		return op_end(v, err);
	}
	if ((err = ino_load(v, dst, &b)) != 0) {
		ino_free(v, &a);
		return op_end(v, err);
	}
	if ((err = file_stream(v, &a, &from)) != 0 || (err = file_stream(v, &b, &to)) != 0) {
		goto out;
	}
	if (to.ds->alloced_size != *at) {
		err = fail(v, EINVAL, "a clone that does not begin where it was left");
		goto out;
	}
	if (!(IV(&a)->internal_flags & APFS_INODE_WAS_EVER_CLONED)) {
		IV(&a)->internal_flags |= APFS_INODE_WAS_EVER_CLONED;
		if ((err = ino_store(v, &a)) != 0) {
			goto out;
		}
	}
	end = (a.ds.size + bs - 1) / bs * bs;
	if ((err = stream_share(v, &from, &to, at, end, most)) == 0) {
		b.ds.size = MIN(*at, a.ds.size);
		b.has_ds = b.ds.size != 0;
		IV(&b)->internal_flags |= APFS_INODE_WAS_CLONED | APFS_INODE_WAS_EVER_CLONED;
		touch(v, &b, true);
		err = ino_store(v, &b);
		if (*at >= end) {
			*at = UINT64_MAX;
		}
	}
out:
	ino_free(v, &b);
	ino_free(v, &a);
	return op_end(v, err);
}

/* ---- extended attributes ---- */

#define XATTR_KEY_MAX (10 + 256)
#define XATTR_VAL_MAX (4 + APFS_XATTR_MAX_EMBEDDED_SIZE)

static uint32_t
xattr_key(uint64_t id, const char *name, uint8_t *key)
{
	size_t len = strlen(name) + 1;
	uint64_t h = jkey(id, APFS_TYPE_XATTR);
	uint16_t nl = (uint16_t)len;

	if (len < 2 || len > 256) {
		return 0;
	}
	memcpy(key, &h, 8);
	memcpy(key + 8, &nl, 2);
	memcpy(key + 10, name, len);
	return (uint32_t)(10 + len);
}

/* The record of an attribute: its flags, and its value or its stream */
struct xrec {
	uint16_t                    flags;
	uint16_t                    len;
	uint8_t                     data[APFS_XATTR_MAX_EMBEDDED_SIZE];
	struct apfs_j_xattr_dstream xs;         /* a stream's */
};

static int
xrec_get(struct apfs_wvol *v, const uint8_t *key, uint32_t klen, struct xrec *x)
{
	uint8_t *val = apfs_alloc(XATTR_VAL_MAX);
	uint32_t vlen;
	int err;

	if (val == NULL) {
		return ENOMEM;
	}
	if ((err = apfs_bt_get(&v->fs, key, klen, val, XATTR_VAL_MAX, &vlen)) == 0) {
		memcpy(&x->flags, val, 2);
		memcpy(&x->len, val + 2, 2);
		if (vlen < 4 || vlen > XATTR_VAL_MAX || 4u + x->len > vlen) {
			err = fail(v, EIO, "an xattr record that does not hold together");
		} else if (x->flags & APFS_XATTR_DATA_STREAM) {
			if (x->len < sizeof(x->xs)) {
				err = fail(v, EIO, "an xattr's stream that does not hold together");
			} else {
				memcpy(&x->xs, val + 4, sizeof(x->xs));
			}
		} else {
			memcpy(x->data, val + 4, x->len);
		}
	}
	apfs_free(val, XATTR_VAL_MAX);
	return err;
}

/* An attribute's stream given back: its extents and their blocks */
static int
xstream_free(struct apfs_wvol *v, struct apfs_j_xattr_dstream *xd)
{
	struct stream s = { xd->xattr_obj_id, &xd->dstream, NULL, false, false };

	return stream_shrink(v, &s, 0, 0);
}

static int
xattr_set(struct apfs_wvol *v, uint64_t id, const char *name, const void *data, uint32_t len, uint16_t flags, bool seal)
{
	uint8_t key[XATTR_KEY_MAX], *val;
	uint32_t klen = xattr_key(id, name, key), vlen;
	struct xrec *old = apfs_alloc(sizeof(*old));
	int err = 0;

	if (old == NULL) {
		return ENOMEM;
	}
	if (klen == 0) {
		apfs_free(old, sizeof(*old));
		return ENAMETOOLONG;
	}
	if (seal && !v->key && len > APFS_XATTR_MAX_EMBEDDED_SIZE) {
		apfs_free(old, sizeof(*old));
		return EPERM;
	}
	if ((val = apfs_alloc(XATTR_VAL_MAX)) == NULL) {
		apfs_free(old, sizeof(*old));
		return ENOMEM;
	}
	/* a stream the attribute had goes */
	if (xrec_get(v, key, klen, old) == 0 && (old->flags & APFS_XATTR_DATA_STREAM)) {
		err = xstream_free(v, &old->xs);
	}
	if (err == 0 && len <= APFS_XATTR_MAX_EMBEDDED_SIZE) {
		uint16_t f = (uint16_t)(flags | APFS_XATTR_DATA_EMBEDDED), l = (uint16_t)len;

		memcpy(val, &f, 2);
		memcpy(val + 2, &l, 2);
		memcpy(val + 4, data, len);
		vlen = 4 + len;
		err = apfs_bt_put(&v->fs, key, klen, val, vlen);
	} else if (err == 0) {
		/* a stream of its own: blocks enough, the bytes, the record saying where */
		struct apfs_j_xattr_dstream xd;
		struct stream s = { 0, &xd.dstream, NULL, false, seal };
		uint32_t bs = v->w->bs;
		uint16_t f = (uint16_t)(flags | APFS_XATTR_DATA_STREAM), l = (uint16_t)sizeof(xd);

		memset(&xd, 0, sizeof(xd));
		xd.xattr_obj_id = VSB(v)->apfs_next_obj_id++;
		s.id = xd.xattr_obj_id;
		if ((err = stream_append(v, &s, ((uint64_t)len + bs - 1) / bs)) == 0 &&
		    (err = stream_put_bytes(v, s.id, 0, data, len)) == 0) {
			xd.dstream.size = len;
			xd.dstream.total_bytes_written = len;
			memcpy(val, &f, 2);
			memcpy(val + 2, &l, 2);
			memcpy(val + 4, &xd, sizeof(xd));
			err = apfs_bt_put(&v->fs, key, klen, val, 4 + (uint32_t)sizeof(xd));
		}
	}
	apfs_free(val, XATTR_VAL_MAX);
	apfs_free(old, sizeof(*old));
	return err;
}

/*
 * Three attributes have a flag of the inode's that says they are there (apfsck holds the two to each other): the
 * resource fork, the ACL (VFS's extended security keeps it in com.apple.system.Security), the Finder's information.
 */
struct xflag_ctx {
	uint64_t flags;
};

static int
xflag_cb(void *ctx, const char *name, size_t len)
{
	struct xflag_ctx *xf = ctx;

	(void)len;
	if (strcmp(name, "com.apple.ResourceFork") == 0) {
		xf->flags |= APFS_INODE_HAS_RSRC_FORK;
	} else if (strcmp(name, "com.apple.system.Security") == 0) {
		xf->flags |= APFS_INODE_HAS_SECURITY_EA;
	} else if (strcmp(name, "com.apple.FinderInfo") == 0) {
		xf->flags |= APFS_INODE_HAS_FINDER_INFO;
	}
	return 0;
}

static int xattr_walk_names(struct apfs_wvol *v, uint64_t id, int (*cb)(void *, const char *, size_t), void *ctx);

/* Inode I's flags made to say which of the three it has (its other flags kept) */
static int
xattr_flags_sync(struct apfs_wvol *v, struct ino *i)
{
	struct xflag_ctx xf = { 0 };
	const uint64_t mask = APFS_INODE_HAS_RSRC_FORK | APFS_INODE_HAS_SECURITY_EA | APFS_INODE_HAS_FINDER_INFO;
	int err;

	if ((err = xattr_walk_names(v, i->id, xflag_cb, &xf)) != 0) {
		return err;
	}
	IV(i)->internal_flags = (IV(i)->internal_flags & ~(mask | APFS_INODE_NO_RSRC_FORK)) | xf.flags;
	if (!(xf.flags & APFS_INODE_HAS_RSRC_FORK)) {
		IV(i)->internal_flags |= APFS_INODE_NO_RSRC_FORK;      /* (one of the two, always: apfsck) */
	}
	return 0;
}

int
apfs_fs_setxattr(struct apfs_wvol *v, uint64_t id, const char *name, const void *val, uint32_t len, int xflags)
{
	uint8_t key[XATTR_KEY_MAX], tmp[8];
	uint32_t klen = xattr_key(id, name, key), tl;
	struct ino i;
	bool exists;
	int err;

	if (klen == 0) {
		return ENAMETOOLONG;
	}
	exists = apfs_bt_get(&v->fs, key, klen, tmp, sizeof(tmp), &tl) == 0;
	if ((xflags & APFS_XATTR_CREATE) && exists) {
		return EEXIST;
	}
	if ((xflags & APFS_XATTR_REPLACE) && !exists) {
		return ENOATTR_APFS;
	}
	op_begin(v);
	/* (S10 port: the inode first: an attribute of a file that is gone would be nobody's) */
	if ((err = ino_load(v, id, &i)) == 0) {
		if ((err = xattr_set(v, id, name, val, len, 0, wants_seal(v, &i))) != 0) {
			ino_free(v, &i);
			return op_end(v, err);
		}
		touch(v, &i, false);
		if ((err = xattr_flags_sync(v, &i)) == 0) {
			err = ino_store(v, &i);
		}
		ino_free(v, &i);
	}
	return op_end(v, err);
}

static int
xattr_remove(struct apfs_wvol *v, uint64_t id, const char *name)
{
	uint8_t key[XATTR_KEY_MAX];
	uint32_t klen = xattr_key(id, name, key);
	struct xrec *x = apfs_alloc(sizeof(*x));
	int err;

	if (x == NULL) {
		return ENOMEM;
	}
	if (klen == 0) {
		err = ENAMETOOLONG;
	} else if ((err = xrec_get(v, key, klen, x)) == 0) {
		if ((x->flags & APFS_XATTR_DATA_STREAM) == 0 || (err = xstream_free(v, &x->xs)) == 0) {
			err = apfs_bt_del(&v->fs, key, klen);
		}
	}
	apfs_free(x, sizeof(*x));
	return err == ENOENT ? ENOATTR_APFS : err;
}

int
apfs_fs_removexattr(struct apfs_wvol *v, uint64_t id, const char *name)
{
	struct ino i;
	int err;

	op_begin(v);
	if ((err = ino_load(v, id, &i)) == 0) {
		if ((err = xattr_remove(v, id, name)) != 0) {
			ino_free(v, &i);
			return op_end(v, err);
		}
		touch(v, &i, false);
		if ((err = xattr_flags_sync(v, &i)) == 0) {
			err = ino_store(v, &i);
		}
		ino_free(v, &i);
	}
	return op_end(v, err);
}

int
apfs_fs_getxattr(struct apfs_wvol *v, uint64_t id, const char *name, void *buf, uint32_t room, uint32_t *len)
{
	uint8_t key[XATTR_KEY_MAX];
	uint32_t klen = xattr_key(id, name, key);
	struct xrec *x;
	int err;

	if (klen == 0) {
		return ENAMETOOLONG;
	}
	if ((x = apfs_alloc(sizeof(*x))) == NULL) {
		return ENOMEM;
	}
	if ((err = xrec_get(v, key, klen, x)) == 0) {
		bool stream = (x->flags & APFS_XATTR_DATA_STREAM) != 0;
		uint64_t size = stream ? x->xs.dstream.size : x->len;

		*len = (uint32_t)size;
		if (buf != NULL && size > room) {
			err = ERANGE;
		} else if (buf != NULL) {
			if (stream) {
				err = stream_read(v, x->xs.xattr_obj_id, 0, buf, size);
			} else {
				memcpy(buf, x->data, size);
			}
		}
	}
	apfs_free(x, sizeof(*x));
	return err == ENOENT ? ENOATTR_APFS : err;
}

int
apfs_fs_xattr_read(struct apfs_wvol *v, uint64_t id, const char *name, uint64_t off, void *buf, uint64_t len, uint64_t *got,
    uint64_t *size)
{
	uint8_t key[XATTR_KEY_MAX];
	uint32_t klen = xattr_key(id, name, key);
	struct xrec *x;
	int err;

	*got = 0;
	if (klen == 0) {
		return ENAMETOOLONG;
	}
	if ((x = apfs_alloc(sizeof(*x))) == NULL) {
		return ENOMEM;
	}
	if ((err = xrec_get(v, key, klen, x)) == 0) {
		const bool stream = (x->flags & APFS_XATTR_DATA_STREAM) != 0;

		*size = stream ? x->xs.dstream.size : x->len;
		*got = off < *size ? MIN(len, *size - off) : 0;
		if (*got != 0 && stream) {
			err = stream_read(v, x->xs.xattr_obj_id, off, buf, *got);
		} else if (*got != 0) {
			memcpy(buf, x->data + off, *got);
		}
	}
	apfs_free(x, sizeof(*x));
	return err == ENOENT ? ENOATTR_APFS : err;
}

/* The value of KEY, OLD's (or none), as a stream long enough for LEN bytes at OFF, and those in it */
static int
xstream_write(struct apfs_wvol *v, const uint8_t *key, uint32_t klen, struct xrec *old, bool exists, uint64_t off, const void *buf,
    uint32_t len, bool seal)
{
	const bool stream = exists && (old->flags & APFS_XATTR_DATA_STREAM) != 0;
	const uint64_t was = !exists ? 0 : stream ? old->xs.dstream.size : old->len, end = MAX(was, off + len);
	const uint32_t bs = v->w->bs, room = 65536;
	struct apfs_j_xattr_dstream xd;
	struct stream s = { 0, &xd.dstream, NULL, false, seal };
	uint8_t val[4 + sizeof(xd)];
	const uint16_t f = (uint16_t)((exists ? old->flags & ~APFS_XATTR_DATA_EMBEDDED : 0) | APFS_XATTR_DATA_STREAM), l = (uint16_t)sizeof(xd);
	int err;

	if (stream) {
		const uint64_t from = MIN(was, off) / bs;

		xd = old->xs;
		s.id = xd.xattr_obj_id;
		if ((err = locked(v, &s, from, (off + len + bs - 1) / bs - from, false)) != 0) {
			return err;
		}
	}
	if (seal && !v->key) {
		return EPERM;
	}
	if (!stream) {
		memset(&xd, 0, sizeof(xd));
		xd.xattr_obj_id = VSB(v)->apfs_next_obj_id++;
	}
	s.id = xd.xattr_obj_id;
	if ((end + bs - 1) / bs > xd.dstream.alloced_size / bs &&
	    (err = stream_append(v, &s, (end + bs - 1) / bs - xd.dstream.alloced_size / bs)) != 0) {
		return err;
	}
	if (!stream && was != 0 && (err = stream_put_bytes(v, s.id, 0, old->data, was)) != 0) {
		return err;
	}
	/* (round 176: a clone may have the same blocks: those written now, and the zeroes before them, are its own first) */
	for (uint64_t b = MIN(was, off) / bs, p, got; stream && b < (off + len + bs - 1) / bs; b += got) {
		if ((err = stream_own(v, &s, b, (off + len + bs - 1) / bs - b, &p, &got)) != 0) {
			return err;
		}
	}
	if (off > was) {
		uint8_t *zero = apfs_alloc(room);

		if (zero == NULL) {
			return ENOMEM;
		}
		err = 0;
		for (uint64_t at = was; at < off && err == 0; at += room) {
			err = stream_put_bytes(v, s.id, at, zero, MIN(off - at, (uint64_t)room));
		}
		apfs_free(zero, room);
		if (err != 0) {
			return err;
		}
	}
	if ((err = stream_put_bytes(v, s.id, off, buf, len)) != 0) {
		return err;
	}
	xd.dstream.size = end;
	xd.dstream.total_bytes_written += len;
	memcpy(val, &f, 2);
	memcpy(val + 2, &l, 2);
	memcpy(val + 4, &xd, sizeof(xd));
	return apfs_bt_put(&v->fs, key, klen, val, (uint32_t)sizeof(val));
}

int
apfs_fs_xattr_write(struct apfs_wvol *v, uint64_t id, const char *name, uint64_t off, const void *buf, uint32_t len, int xflags)
{
	uint8_t key[XATTR_KEY_MAX];
	uint32_t klen = xattr_key(id, name, key);
	struct xrec *old;
	struct ino i;
	bool exists;
	int err;

	if (klen == 0) {
		return ENAMETOOLONG;
	}
	if (off > UINT32_MAX || len > UINT32_MAX - off) {
		return EFBIG;                   /* (what a resource fork's own numbers can say) */
	}
	if ((old = apfs_alloc(sizeof(*old))) == NULL) {
		return ENOMEM;
	}
	if ((err = xrec_get(v, key, klen, old)) != 0 && err != ENOENT) {
		goto out;
	}
	exists = err == 0;
	if ((xflags & APFS_XATTR_CREATE) && exists) {
		err = EEXIST;
		goto out;
	}
	if ((xflags & APFS_XATTR_REPLACE) && !exists) {
		err = ENOATTR_APFS;
		goto out;
	}
	op_begin(v);
	if ((err = ino_load(v, id, &i)) == 0) {
		if ((!exists || (old->flags & APFS_XATTR_DATA_STREAM) == 0) && off + len <= APFS_XATTR_MAX_EMBEDDED_SIZE) {
			/* (it stays in the record: OLD's bytes, zeroes after them, and these) */
			const uint32_t was = exists ? old->len : 0;

			memset(old->data + was, 0, sizeof(old->data) - was);
			memcpy(old->data + off, buf, len);
			err = xattr_set(v, id, name, old->data, MAX(was, (uint32_t)off + len), 0, false);
		} else {
			err = xstream_write(v, key, klen, old, exists, off, buf, len, wants_seal(v, &i));
		}
		if (err == 0) {
			touch(v, &i, false);
			if ((err = xattr_flags_sync(v, &i)) == 0) {
				err = ino_store(v, &i);
			}
		}
		ino_free(v, &i);
	}
	err = op_end(v, err);
out:
	apfs_free(old, sizeof(*old));
	return err;
}

struct xl_ctx {
	uint64_t id;
	int    (*cb)(void *, const char *, size_t);
	void    *ctx;
	bool     all;           /* the file system's own too */
	bool     lengthy;       /* (round 179) only those with a stream of their own */
	int      stopped;
	/* (or: names collected, for a removal or copy after the walk) */
	char    *names;
	size_t   used, room;
	bool     more;
};

static int
xl_cb(void *c, const uint8_t *key, uint32_t klen, const uint8_t *val, uint32_t vlen)
{
	struct xl_ctx *xl = c;
	uint64_t h;
	uint16_t nl, flags = 0;

	memcpy(&h, key, 8);
	if ((h & APFS_OBJ_ID_MASK) != xl->id || (uint8_t)(h >> APFS_OBJ_TYPE_SHIFT) != APFS_TYPE_XATTR) {
		return -1;
	}
	if (klen < 11) {
		return EIO;
	}
	memcpy(&nl, key + 8, 2);
	if (vlen >= 2) {
		memcpy(&flags, val, 2);
	}
	if (nl == 0 || 10u + nl > klen) {
		return EIO;
	}
	if (((flags & APFS_XATTR_FILE_SYSTEM_OWNED) && !xl->all) || (xl->lengthy && !(flags & APFS_XATTR_DATA_STREAM))) {
		return 0;
	}
	if (xl->cb != NULL) {
		int r = xl->cb(xl->ctx, (const char *)key + 10, nl - 1u);

		if (r != 0) {
			xl->stopped = r;
		}
		return r;
	}
	if (xl->names == NULL) {
		xl->used += nl;         /* (S10 port: counted only) */
		return 0;
	}
	if (xl->used + nl > xl->room) {
		xl->more = true;
		return -1;
	}
	memcpy(xl->names + xl->used, key + 10, nl);
	xl->names[xl->used + nl - 1] = 0;
	xl->used += nl;
	return 0;
}

static int
xattr_walk(struct apfs_wvol *v, struct xl_ctx *xl)
{
	uint64_t lo = jkey(xl->id, APFS_TYPE_XATTR), hi = jkey(xl->id, APFS_TYPE_XATTR + 1);
	int err = apfs_bt_walk(&v->fs, &lo, 8, &hi, 8, xl_cb, xl);

	if (xl->stopped != 0) {
		return xl->stopped;
	}
	return err == -1 ? 0 : err;
}

int
apfs_fs_listxattr(struct apfs_wvol *v, uint64_t id, int (*cb)(void *ctx, const char *name, size_t len), void *ctx)
{
	struct xl_ctx xl = { .id = id, .cb = cb, .ctx = ctx };

	return xattr_walk(v, &xl);
}

/* (the names given NUL-terminated: copied out of the key first) */
struct xwn_ctx {
	int  (*cb)(void *, const char *, size_t);
	void *ctx;
};

static int
xwn_cb(void *c, const char *name, size_t len)
{
	struct xwn_ctx *x = c;
	char nm[256];

	if (len >= sizeof(nm)) {
		return 0;
	}
	memcpy(nm, name, len);
	nm[len] = 0;
	return x->cb(x->ctx, nm, len);
}

static int
xattr_walk_names(struct apfs_wvol *v, uint64_t id, int (*cb)(void *, const char *, size_t), void *ctx)
{
	struct xwn_ctx x = { cb, ctx };

	return apfs_fs_listxattr(v, id, xwn_cb, &x);
}

/* Every attribute of ID removed (the file going), the file system's own too */
static int
xattrs_free(struct apfs_wvol *v, uint64_t id)
{
	struct xl_ctx xl = { .id = id, .all = true, .room = 4096 };
	int err = 0;

	if ((xl.names = apfs_alloc(xl.room)) == NULL) {
		return ENOMEM;
	}
	do {
		xl.used = 0;
		xl.more = false;
		if ((err = xattr_walk(v, &xl)) != 0) {
			break;
		}
		for (size_t at = 0; at < xl.used && err == 0; at += strlen(xl.names + at) + 1) {
			err = xattr_remove(v, id, xl.names + at);
		}
	} while (err == 0 && xl.more);
	apfs_free(xl.names, xl.room);
	return err;
}

/* S10 port, round 176: attribute NAME of SRC, a long one with blocks of its own, given to DST: the same blocks. ENOATTR: it has none */
#define XATTR_SHARE_FROM 65536u
static int
xattr_share(struct apfs_wvol *v, uint64_t src, uint64_t dst, const char *name)
{
	uint8_t key[XATTR_KEY_MAX], val[4 + sizeof(struct apfs_j_xattr_dstream)];
	const uint16_t f = APFS_XATTR_DATA_STREAM, l = (uint16_t)sizeof(struct apfs_j_xattr_dstream);
	uint32_t klen = xattr_key(src, name, key);
	struct xrec *x = apfs_alloc(sizeof(*x));
	int err;

	if (x == NULL) {
		return ENOMEM;
	}
	if ((err = xrec_get(v, key, klen, x)) != 0 || !(x->flags & APFS_XATTR_DATA_STREAM)) {
		err = err == 0 || err == ENOENT ? ENOATTR_APFS : err;
	} else {
		const struct stream from = { x->xs.xattr_obj_id, &x->xs.dstream, NULL, false, false };
		struct apfs_j_xattr_dstream xd;
		struct stream to = { 0, &xd.dstream, NULL, false, false };
		uint64_t at = 0;

		memset(&xd, 0, sizeof(xd));
		xd.xattr_obj_id = to.id = VSB(v)->apfs_next_obj_id++;
		xd.dstream.size = xd.dstream.total_bytes_written = x->xs.dstream.size;
		if ((err = stream_share(v, &from, &to, &at, (xd.dstream.size + v->w->bs - 1) / v->w->bs * v->w->bs, UINT32_MAX)) == 0) {
			klen = xattr_key(dst, name, key);
			memcpy(val, &f, 2);
			memcpy(val + 2, &l, 2);
			memcpy(val + 4, &xd, sizeof(xd));
			err = apfs_bt_put(&v->fs, key, klen, val, (uint32_t)sizeof(val));
		}
	}
	apfs_free(x, sizeof(*x));
	return err;
}

int
apfs_fs_copy_xattrs(struct apfs_wvol *v, uint64_t src, uint64_t dst, bool with_acl, bool share)
{
	struct xl_ctx xl = { .id = src, .all = false };
	uint8_t *buf = NULL;
	const uint32_t room = 16u << 20;
	const uint64_t before = v->w->changes;
	bool whole = true, seal;
	struct ino of;
	int err = 0;

	if ((err = ino_load(v, dst, &of)) != 0) {
		return err;
	}
	seal = wants_seal(v, &of);
	ino_free(v, &of);
	if (seal && !v->key) {
		return EPERM;
	}
	/* (S10 port: the names counted first, then room for all of them: 16 KiB was not enough for every file) */
	if ((err = xattr_walk(v, &xl)) != 0) {
		return err;
	}
	xl.room = xl.used + 1;
	xl.used = 0;
	if ((xl.names = apfs_alloc(xl.room)) == NULL) {
		return ENOMEM;
	}
	op_begin(v);
	err = xattr_walk(v, &xl);
	for (size_t at = 0; at < xl.used && err == 0; at += strlen(xl.names + at) + 1) {
		const char *name = xl.names + at;
		uint32_t len;

		if (!with_acl && strcmp(name, "com.apple.system.Security") == 0) {
			continue;
		}
		if ((err = apfs_fs_getxattr(v, src, name, NULL, 0, &len)) != 0) {
			break;
		}
		if (share && len >= XATTR_SHARE_FROM && (err = xattr_share(v, src, dst, name)) != ENOATTR_APFS) {
			whole = err == 0;
			continue;
		}
		if (len > room) {
			/* (S10 port: a long one, a compressed file's fork, a part at a time) */
			uint64_t off = 0, got = 0, all = len;

			if ((buf = apfs_alloc(1u << 20)) == NULL) {
				err = ENOMEM;
				break;
			}
			while (off < all && err == 0) {
				if ((err = apfs_fs_xattr_read(v, src, name, off, buf, 1u << 20, &got, &all)) == 0 && got == 0) {
					err = EIO;
				}
				if (err == 0) {
					whole = (err = apfs_fs_xattr_write(v, dst, name, off, buf, (uint32_t)got, 0)) == 0;
					off += got;
				}
			}
			apfs_free(buf, 1u << 20);
			buf = NULL;
			continue;
		}
		if ((buf = apfs_alloc(len ? len : 1)) == NULL) {
			err = ENOMEM;
			break;
		}
		if ((err = apfs_fs_getxattr(v, src, name, buf, len, &len)) == 0) {
			whole = (err = xattr_set(v, dst, name, buf, len, 0, seal)) == 0;
		}
		apfs_free(buf, len ? len : 1);
		buf = NULL;
	}
	apfs_free(xl.names, xl.room);
	if (err != 0 && whole) {
		v->w->changes = before;         /* (an attribute that was not read: those before it are there, whole) */
	}
	if (err == 0) {
		struct ino i;

		if ((err = ino_load(v, dst, &i)) == 0) {
			if ((err = xattr_flags_sync(v, &i)) == 0) {
				err = ino_store(v, &i);
			}
			ino_free(v, &i);
		}
	}
	return op_end(v, err);
}

struct xb_ctx {
	uint64_t id, bytes;
};

static int
xb_cb(void *c, const uint8_t *key, uint32_t klen, const uint8_t *val, uint32_t vlen)
{
	struct xb_ctx *xb = c;
	struct apfs_j_xattr_dstream xs;
	uint64_t h;
	uint16_t flags;

	(void)klen;
	memcpy(&h, key, 8);
	if ((h & APFS_OBJ_ID_MASK) != xb->id || (uint8_t)(h >> APFS_OBJ_TYPE_SHIFT) != APFS_TYPE_XATTR) {
		return -1;
	}
	if (vlen >= 4 + sizeof(xs)) {
		memcpy(&flags, val, 2);
		memcpy(&xs, val + 4, sizeof(xs));
		xb->bytes += (flags & APFS_XATTR_DATA_STREAM) ? xs.dstream.alloced_size : 0;
	}
	return 0;
}

int
apfs_fs_xattr_blocks(struct apfs_wvol *v, uint64_t id, uint64_t *blocks)
{
	struct xb_ctx xb = { .id = id };
	uint64_t lo = jkey(id, APFS_TYPE_XATTR), hi = jkey(id, APFS_TYPE_XATTR + 1);
	int err = apfs_bt_walk(&v->fs, &lo, 8, &hi, 8, xb_cb, &xb);

	*blocks = xb.bytes / v->w->bs;
	return err == -1 ? 0 : err;
}

int
apfs_fs_readlink(struct apfs_wvol *v, uint64_t id, char *buf, uint32_t room, uint32_t *len)
{
	uint32_t l;
	int err = apfs_fs_getxattr(v, id, APFS_SYMLINK_EA_NAME, buf, room, &l);

	if (err == 0) {
		*len = l != 0 && buf[l - 1] == 0 ? l - 1 : l;
	}
	return err;
}

/* ---- making and removing ---- */

static int
dir_count(struct apfs_wvol *v, uint64_t dir, int delta)
{
	struct ino i;
	int err;

	if ((err = ino_load(v, dir, &i)) != 0) {
		return err;
	}
	IV(&i)->nchildren += delta;
	touch(v, &i, true);
	err = ino_store(v, &i);
	ino_free(v, &i);
	return err;
}

static void
count_kind(struct apfs_wvol *v, uint16_t mode, int delta)
{
	struct apfs_superblock *vsb = VSB(v);

	switch (S_TYPE(mode)) {
	case S_DIR:
		vsb->apfs_num_directories += (uint64_t)(int64_t)delta;
		break;
	case S_REG:
		vsb->apfs_num_files += (uint64_t)(int64_t)delta;
		break;
	case S_LNK:
		vsb->apfs_num_symlinks += (uint64_t)(int64_t)delta;
		break;
	default:
		vsb->apfs_num_other_fsobjects += (uint64_t)(int64_t)delta;
		break;
	}
}

int
apfs_fs_make(struct apfs_wvol *v, uint64_t parent, const char *name, size_t len, uint32_t mask,
    const struct apfs_fs_attr *a, const char *target, uint32_t rdev, uint64_t *out)
{
	struct apfs_superblock *vsb = VSB(v);
	uint8_t key[DREC_KEY_MAX];
	uint32_t klen = drec_key(v, parent, name, len, key);
	uint16_t mode = a->mode;
	struct drec d;
	struct ino p, i;
	uint64_t id;
	int err;

	if (klen == 0) {
		return name_refused(name, len);
	}
	if (S_TYPE(mode) == 0 || (S_TYPE(mode) == S_LNK && (target == NULL || strlen(target) + 1 > 1024))) {
		return EINVAL;
	}
	op_begin(v);
	memset(&p, 0, sizeof(p));
	memset(&i, 0, sizeof(i));
	if ((err = ino_load(v, parent, &p)) != 0) {
		goto out;
	}
	if (S_TYPE(IV(&p)->mode) != S_DIR) {
		err = ENOTDIR;
		goto out;
	}
	{
		uint8_t there[DREC_KEY_MAX];
		uint32_t tl = klen;

		memcpy(there, key, klen);
		if ((err = drec_find(v, there, &tl, &d)) != ENOENT) {
			err = err != 0 ? err : EEXIST;
			goto out;
		}
	}
	id = vsb->apfs_next_obj_id++;
	if ((err = ino_new(v, id, &i)) != 0) {
		goto out;
	}
	IV(&i)->parent_id = parent;
	IV(&i)->private_id = id;
	IV(&i)->create_time = (mask & APFS_SET_BTIME) ? a->btime : v->now;
	IV(&i)->mod_time = (mask & APFS_SET_MTIME) ? a->mtime : v->now;
	IV(&i)->change_time = (mask & APFS_SET_CTIME) ? a->ctime : v->now;
	IV(&i)->access_time = (mask & APFS_SET_ATIME) ? a->atime : v->now;
	IV(&i)->internal_flags = APFS_INODE_NO_RSRC_FORK;
	if (S_TYPE(mode) == S_DIR) {
		IV(&i)->nchildren = 0;
	} else {
		IV(&i)->nlink = 1;
	}
	IV(&i)->default_protection_class = (mask & APFS_SET_PCLASS) ? a->pclass : 0;
	if (mask & APFS_SET_PCLASS) {
		IV(&i)->internal_flags |= APFS_INODE_PROT_CLASS_EXPLICIT;
	}
	IV(&i)->write_generation_counter = (mask & APFS_SET_GENCOUNT) ? a->gencount : 1;
	IV(&i)->bsd_flags = (mask & APFS_SET_FLAGS) ? a->bsd_flags : 0;
	IV(&i)->owner = (mask & APFS_SET_OWNER) ? a->owner : 0;
	IV(&i)->group = (mask & APFS_SET_GROUP) ? a->group : 0;
	IV(&i)->mode = mode;
	memcpy(i.name, name, len);
	i.name[len] = 0;
	i.has_name = true;
	if (mask & APFS_SET_DOCID) {
		i.docid = a->docid;
		if (a->docid >= vsb->apfs_next_doc_id) {
			vsb->apfs_next_doc_id = a->docid + 1;
		}
	}
	if (S_TYPE(mode) == 0020000 || S_TYPE(mode) == 0060000) {
		i.has_rdev = true;
		i.rdev = rdev;
	}
	if ((err = ino_store(v, &i)) != 0) {
		goto out;
	}
	if (S_TYPE(mode) == S_LNK &&
	    (err = xattr_set(v, id, APFS_SYMLINK_EA_NAME, target, (uint32_t)strlen(target) + 1, APFS_XATTR_FILE_SYSTEM_OWNED, false)) != 0) {
		goto out;
	}
	memset(&d, 0, sizeof(d));
	d.id = id;
	d.date_added = v->now;
	d.flags = dtype_of(mode);
	if ((err = drec_put(v, key, klen, &d)) != 0) {
		goto out;
	}
	IV(&p)->nchildren++;
	touch(v, &p, true);
	if ((err = ino_store(v, &p)) != 0) {
		goto out;
	}
	count_kind(v, mode, 1);
	*out = id;
out:
	ino_free(v, &p);
	ino_free(v, &i);
	return op_end(v, err);
}

int
apfs_fs_mkdir(struct apfs_wvol *v, uint64_t parent, const char *name, uint16_t mode, uint64_t *id)
{
	struct apfs_fs_attr a = { .mode = (uint16_t)(S_DIR | (mode & 07777)) };

	return apfs_fs_make(v, parent, name, strlen(name), 0, &a, NULL, 0, id);
}

int
apfs_fs_create(struct apfs_wvol *v, uint64_t parent, const char *name, uint16_t mode, uint64_t *id)
{
	struct apfs_fs_attr a = { .mode = (uint16_t)(S_REG | (mode & 07777)) };

	return apfs_fs_make(v, parent, name, strlen(name), 0, &a, NULL, 0, id);
}

int
apfs_fs_symlink(struct apfs_wvol *v, uint64_t parent, const char *name, const char *target, uint64_t *id)
{
	struct apfs_fs_attr a = { .mode = (uint16_t)(S_LNK | 0755) };

	return apfs_fs_make(v, parent, name, strlen(name), 0, &a, target, 0, id);
}

int
apfs_fs_link(struct apfs_wvol *v, uint64_t id, uint64_t parent, const char *name, size_t len)
{
	struct apfs_superblock *vsb = VSB(v);
	uint8_t key[DREC_KEY_MAX], okey[DREC_KEY_MAX];
	uint32_t klen = drec_key(v, parent, name, len, key), oklen;
	struct sib_first sf;
	struct drec d, od;
	struct ino i;
	int err;

	if (klen == 0) {
		return name_refused(name, len);
	}
	op_begin(v);
	if ((err = ino_load(v, id, &i)) != 0) {
		return op_end(v, err);
	}
	if (S_TYPE(IV(&i)->mode) == S_DIR) {
		err = EPERM;
		goto out;
	}
	memcpy(okey, key, klen);
	oklen = klen;
	if ((err = drec_find(v, okey, &oklen, &d)) != ENOENT) {
		err = err != 0 ? err : EEXIST;
		goto out;
	}
	if ((err = sib_first(v, id, &sf)) != 0) {
		goto out;
	}
	if (sf.count == 0) {
		/* the name it has becomes a sibling first: its record says so, and the records of siblings name it */
		uint64_t sid = vsb->apfs_next_obj_id++;

		if (!i.has_name || (oklen = drec_key(v, IV(&i)->parent_id, i.name, strlen(i.name), okey)) == 0) {
			err = fail(v, EIO, "a file with no name of its own to link from");
			goto out;
		}
		if ((err = drec_get(v, okey, oklen, &od)) != 0) {
			goto out;
		}
		od.sibling = sid;
		if ((err = drec_put(v, okey, oklen, &od)) != 0 || (err = sib_put(v, id, sid, IV(&i)->parent_id, i.name)) != 0) {
			goto out;
		}
	}
	memset(&d, 0, sizeof(d));
	d.id = id;
	d.date_added = v->now;
	d.flags = dtype_of(IV(&i)->mode);
	d.sibling = vsb->apfs_next_obj_id++;
	{
		char nm[256];

		memcpy(nm, name, len);
		nm[len] = 0;
		if ((err = drec_put(v, key, klen, &d)) != 0 || (err = sib_put(v, id, d.sibling, parent, nm)) != 0) {
			goto out;
		}
	}
	IV(&i)->nlink++;
	touch(v, &i, false);
	if ((err = ino_store(v, &i)) == 0) {
		err = dir_count(v, parent, 1);
	}
out:
	ino_free(v, &i);
	return op_end(v, err);
}

static char *
orphan_name(uint64_t id, char *buf, size_t room)
{
	snprintf(buf, room, "0x%llx-dead", (unsigned long long)id);
	return buf;
}

/* The private directory, made if the volume has none yet */
static int
priv_dir(struct apfs_wvol *v)
{
	struct ino i;
	int err;

	if ((err = ino_load(v, APFS_PRIV_DIR_INO_NUM, &i)) == 0) {
		ino_free(v, &i);
		return 0;
	}
	if (err != ENOENT || (err = ino_new(v, APFS_PRIV_DIR_INO_NUM, &i)) != 0) {
		return err;
	}
	IV(&i)->parent_id = 1;          /* (APFS_ROOT_DIR_PARENT) */
	IV(&i)->private_id = APFS_PRIV_DIR_INO_NUM;
	IV(&i)->create_time = IV(&i)->mod_time = IV(&i)->change_time = IV(&i)->access_time = v->now;
	IV(&i)->internal_flags = APFS_INODE_NO_RSRC_FORK;
	IV(&i)->mode = S_DIR | 0755;
	IV(&i)->write_generation_counter = 1;
	strlcpy(i.name, "private-dir", sizeof(i.name));
	i.has_name = true;
	err = ino_store(v, &i);
	ino_free(v, &i);
	if (err == 0) {
		VSB(v)->apfs_num_directories++;
	}
	return err;
}

/* What a file is when its last name has gone: its data, its attributes, its inode */
static int
destroy(struct apfs_wvol *v, struct ino *i, bool counted)
{
	uint64_t ik = jkey(i->id, APFS_TYPE_INODE);
	int err = 0;

	if (S_TYPE(IV(i)->mode) == S_REG && i->has_ds) {
		struct stream s;

		if ((err = file_stream(v, i, &s)) == 0) {
			err = stream_shrink(v, &s, 0, 0);
		}
	}
	if (err == 0) {
		err = xattrs_free(v, i->id);
	}
	if (err == 0) {
		err = apfs_bt_del(&v->fs, &ik, 8);
	}
	if (err == 0 && counted) {
		count_kind(v, IV(i)->mode, -1);
	}
	return err;
}

/* The name KEY (of NAME in PARENT, its record D) taken from inode I; what follows from that */
static int
unname(struct apfs_wvol *v, uint64_t parent, const char *name, const uint8_t *key, uint32_t klen, const struct drec *d,
    struct ino *i, bool keep, bool *orphaned)
{
	int err;

	*orphaned = false;
	if ((err = apfs_bt_del(&v->fs, key, klen)) != 0 || (err = dir_count(v, parent, -1)) != 0) {
		return err;
	}
	if (S_TYPE(IV(i)->mode) == S_DIR) {
		return destroy(v, i, true);
	}
	if (d->sibling != 0) {
		struct sib_first sf;

		if ((err = sib_del(v, i->id, d->sibling)) != 0 || (err = sib_first(v, i->id, &sf)) != 0) {
			return err;
		}
		sib_primary(i, &sf);
	}
	if (IV(i)->nlink > 1) {
		IV(i)->nlink--;
		touch(v, i, false);
		return ino_store(v, i);
	}
	if (!keep) {
		return destroy(v, i, true);
	}
	/* open: an orphan, named in the private directory, its own parent and name kept */
	{
		char oname[32];
		uint8_t okey[DREC_KEY_MAX];
		uint32_t oklen;
		struct drec od = *d;

		(void)name;
		orphan_name(i->id, oname, sizeof(oname));
		if ((err = priv_dir(v)) != 0) {
			return err;
		}
		oklen = drec_key(v, APFS_PRIV_DIR_INO_NUM, oname, strlen(oname), okey);
		od.sibling = 0;
		if ((err = drec_put(v, okey, oklen, &od)) != 0 || (err = dir_count(v, APFS_PRIV_DIR_INO_NUM, 1)) != 0) {
			return err;
		}
		IV(i)->nlink = 0;       /* (an orphan has no link count, and is in no count of the volume's: apfsck) */
		count_kind(v, IV(i)->mode, -1);
		touch(v, i, false);
		*orphaned = true;
		return ino_store(v, i);
	}
}

int
apfs_fs_remove(struct apfs_wvol *v, uint64_t parent, const char *name, size_t len, bool keep, bool *orphaned)
{
	uint8_t key[DREC_KEY_MAX];
	uint32_t klen = drec_key(v, parent, name, len, key);
	struct drec d;
	struct ino i;
	char nm[256];
	int err;

	*orphaned = false;
	if (klen == 0) {
		return len > 255 ? ENAMETOOLONG : ENOENT;
	}
	op_begin(v);
	if ((err = drec_find(v, key, &klen, &d)) != 0 || (err = ino_load(v, d.id, &i)) != 0) {
		return op_end(v, err);
	}
	if (S_TYPE(IV(&i)->mode) == S_DIR && IV(&i)->nchildren != 0) {
		err = ENOTEMPTY;
	} else {
		memcpy(nm, name, len);
		nm[len] = 0;
		err = unname(v, parent, nm, key, klen, &d, &i, keep, orphaned);
	}
	ino_free(v, &i);
	return op_end(v, err);
}

int
apfs_fs_unlink(struct apfs_wvol *v, uint64_t parent, const char *name)
{
	bool orphaned;

	return apfs_fs_remove(v, parent, name, strlen(name), false, &orphaned);
}

int
apfs_fs_purge(struct apfs_wvol *v, uint64_t id)
{
	char oname[32];
	uint8_t key[DREC_KEY_MAX];
	uint32_t klen;
	struct ino i;
	int err;

	orphan_name(id, oname, sizeof(oname));
	klen = drec_key(v, APFS_PRIV_DIR_INO_NUM, oname, strlen(oname), key);
	op_begin(v);
	if ((err = apfs_bt_del(&v->fs, key, klen)) == 0 && (err = dir_count(v, APFS_PRIV_DIR_INO_NUM, -1)) == 0 &&
	    (err = ino_load(v, id, &i)) == 0) {
		err = destroy(v, &i, false);   /* (an orphan is in no count of the volume's) */
		ino_free(v, &i);
	}
	return op_end(v, err);
}

int
apfs_fs_make_orphan(struct apfs_wvol *v, uint32_t mask, const struct apfs_fs_attr *a, uint64_t *id)
{
	char oname[32];
	struct ino i;
	int err;

	if (S_TYPE(a->mode) != S_REG) {
		return EINVAL;
	}
	op_begin(v);
	if ((err = priv_dir(v)) == 0) {
		/* (the number apfs_fs_make gives it: the next) */
		orphan_name(VSB(v)->apfs_next_obj_id, oname, sizeof(oname));
		err = apfs_fs_make(v, APFS_PRIV_DIR_INO_NUM, oname, strlen(oname), mask, a, NULL, 0, id);
	}
	if (err == 0 && (err = ino_load(v, *id, &i)) == 0) {
		IV(&i)->nlink = 0;      /* (as unname() leaves one) */
		count_kind(v, IV(&i)->mode, -1);
		err = ino_store(v, &i);
		ino_free(v, &i);
	}
	return op_end(v, err);
}

int
apfs_fs_adopt(struct apfs_wvol *v, uint64_t id, uint64_t parent, const char *name, size_t len)
{
	char oname[32];
	uint8_t key[DREC_KEY_MAX], okey[DREC_KEY_MAX];
	uint32_t klen = drec_key(v, parent, name, len, key), oklen;
	struct drec d;
	struct ino p, i;
	int err;

	if (klen == 0) {
		return name_refused(name, len);
	}
	op_begin(v);
	memset(&p, 0, sizeof(p));
	memset(&i, 0, sizeof(i));
	if ((err = ino_load(v, parent, &p)) != 0) {
		goto out;
	}
	if (S_TYPE(IV(&p)->mode) != S_DIR) {
		err = ENOTDIR;
		goto out;
	}
	memcpy(okey, key, klen);
	oklen = klen;
	if ((err = drec_find(v, okey, &oklen, &d)) != ENOENT) {
		err = err != 0 ? err : EEXIST;
		goto out;
	}
	orphan_name(id, oname, sizeof(oname));
	oklen = drec_key(v, APFS_PRIV_DIR_INO_NUM, oname, strlen(oname), okey);
	if ((err = ino_load(v, id, &i)) != 0 || (err = drec_get(v, okey, oklen, &d)) != 0 ||
	    (err = apfs_bt_del(&v->fs, okey, oklen)) != 0 || (err = dir_count(v, APFS_PRIV_DIR_INO_NUM, -1)) != 0) {
		goto out;
	}
	d.date_added = v->now;
	if ((err = drec_put(v, key, klen, &d)) != 0 || (err = dir_count(v, parent, 1)) != 0) {
		goto out;
	}
	IV(&i)->parent_id = parent;
	IV(&i)->nlink = 1;
	memcpy(i.name, name, len);
	i.name[len] = 0;
	i.has_name = true;
	touch(v, &i, false);
	count_kind(v, IV(&i)->mode, 1);
	err = ino_store(v, &i);
out:
	ino_free(v, &p);
	ino_free(v, &i);
	return op_end(v, err);
}

struct orph_ctx {
	uint64_t ids[64];
	uint32_t n;
	bool     more;
};

static int
orph_cb(void *c, const char *name, size_t len, uint64_t id, uint8_t dtype, uint64_t next)
{
	struct orph_ctx *oc = c;

	(void)dtype;
	(void)next;
	if (len > 7 && memcmp(name, "0x", 2) == 0 && memcmp(name + len - 5, "-dead", 5) == 0) {
		if (oc->n == 64) {
			oc->more = true;
			return 1;
		}
		oc->ids[oc->n++] = id;
	}
	return 0;
}

int
apfs_fs_orphans(struct apfs_wvol *v, int (*cb)(void *ctx, uint64_t id), void *ctx)
{
	struct orph_ctx *oc = apfs_alloc(sizeof(*oc));
	int err = 0;

	if (oc == NULL) {
		return ENOMEM;
	}
	do {
		oc->n = 0;
		oc->more = false;
		err = apfs_fs_readdir(v, APFS_PRIV_DIR_INO_NUM, APFS_COOKIE_FIRST, orph_cb, oc);
		if (err == 1) {
			err = 0;
		}
		for (uint32_t k = 0; k < oc->n && err == 0; k++) {
			err = cb(ctx, oc->ids[k]);
		}
	} while (err == 0 && oc->more);
	apfs_free(oc, sizeof(*oc));
	return err == ENOENT ? 0 : err;
}

/* ---- renaming ---- */

/* Inode I's name NAME in PARENT moved to DNAME in DPARENT (its record D): the inode's or its sibling's record told */
static int
renamed(struct apfs_wvol *v, struct ino *i, const struct drec *d, uint64_t dparent, const char *dname)
{
	int err;

	if (d->sibling != 0) {
		struct sib_first sf;

		if ((err = sib_put(v, i->id, d->sibling, dparent, dname)) != 0 || (err = sib_first(v, i->id, &sf)) != 0) {
			return err;
		}
		sib_primary(i, &sf);
	} else {
		IV(i)->parent_id = dparent;
		strlcpy(i->name, dname, sizeof(i->name));
		i->has_name = true;
	}
	touch(v, i, false);
	return ino_store(v, i);
}

/*
 * S10 port: may directory TOP go into directory DIR? EINVAL if DIR is TOP or somewhere under it: the tree below TOP would
 * hang from itself and from nothing else, and all of it be out of reach. (VFS looks only at the parents one step up and
 * leaves the rest to the file system.) So many steps up and no more: ENAMETOOLONG.
 */
static int
not_under(struct apfs_wvol *v, uint64_t dir, uint64_t top)
{
	for (uint32_t k = 0; k < 16384; k++) {
		struct ino i;
		int err;

		if (dir == top) {
			return EINVAL;
		}
		if (dir <= APFS_ROOT_DIR_INO_NUM) {
			return 0;
		}
		if ((err = ino_load(v, dir, &i)) != 0) {
			return err;
		}
		dir = IV(&i)->parent_id;
		ino_free(v, &i);
	}
	return ENAMETOOLONG;
}

int
apfs_fs_rename(struct apfs_wvol *v, uint64_t sparent, const char *sname, size_t slen, uint64_t dparent,
    const char *dname, size_t dlen, uint32_t flags, bool keep_target, uint64_t *orphaned)
{
	/* (DKEY the new name's, TKEY the one a target is under now: another spelling of it, perhaps) */
	uint8_t skey[DREC_KEY_MAX], dkey[DREC_KEY_MAX], tkey[DREC_KEY_MAX];
	uint32_t sl = drec_key(v, sparent, sname, slen, skey), dl = drec_key(v, dparent, dname, dlen, dkey), tl = dl;
	char sn[256], dn[256];
	struct drec sd, dd;
	struct ino si, di;
	bool have_target;
	int err;

	*orphaned = 0;
	if (sl == 0 || dl == 0) {
		return sl == 0 ? name_refused(sname, slen) : name_refused(dname, dlen);
	}
	memcpy(sn, sname, slen);
	sn[slen] = 0;
	memcpy(dn, dname, dlen);
	dn[dlen] = 0;
	op_begin(v);
	memset(&si, 0, sizeof(si));
	memset(&di, 0, sizeof(di));
	if ((err = drec_find(v, skey, &sl, &sd)) != 0) {
		return op_end(v, err);
	}
	memcpy(tkey, dkey, dl);
	if ((err = drec_find(v, tkey, &tl, &dd)) != 0 && err != ENOENT) {
		return op_end(v, err);
	}
	have_target = err == 0;
	if (sl == dl && memcmp(skey, dkey, sl) == 0) {
		return op_end(v, 0);
	}
	if (have_target && sl == tl && memcmp(skey, tkey, sl) == 0) {
		if (flags & APFS_RENAME_SWAP) {
			return op_end(v, 0);
		}
		have_target = false;            /* (the same name, spelled another way from now on) */
	}
	if ((err = ino_load(v, sd.id, &si)) != 0) {
		goto out;
	}
	if (sparent != dparent && S_TYPE(IV(&si)->mode) == S_DIR && (err = not_under(v, dparent, sd.id)) != 0) {
		goto out;
	}
	if (flags & APFS_RENAME_SWAP) {
		if (!have_target) {
			err = ENOENT;
			goto out;
		}
		if (sd.id == dd.id) {
			goto out;               /* (two names of one file: exchanged, they name what they named) */
		}
		if ((err = ino_load(v, dd.id, &di)) != 0) {
			goto out;
		}
		if (sparent != dparent && S_TYPE(IV(&di)->mode) == S_DIR && (err = not_under(v, sparent, dd.id)) != 0) {
			goto out;
		}
		/* each record names the other's file; each file is told where it is now (the names stay as they are spelled) */
		memcpy(sn, skey + 12, sl - 12);
		memcpy(dn, tkey + 12, tl - 12);
		{
			struct drec a = sd, b = dd;

			a.date_added = b.date_added = v->now;
			if ((err = drec_put(v, tkey, tl, &a)) != 0 || (err = drec_put(v, skey, sl, &b)) != 0) {
				goto out;
			}
			if ((err = renamed(v, &si, &sd, dparent, dn)) != 0 || (err = renamed(v, &di, &dd, sparent, sn)) != 0) {
				goto out;
			}
		}
		if (sparent != dparent && S_TYPE(IV(&si)->mode) != S_TYPE(IV(&di)->mode)) {
			/* (a directory's count of children is of names, which do not change in number) */
		}
		if ((err = dir_count(v, sparent, 0)) == 0) {
			err = dir_count(v, dparent, 0);
		}
		goto out;
	}
	if (have_target) {
		bool orph = false;

		if (dd.id == sd.id) {
			goto out;               /* (two names of one file: nothing to do) */
		}
		if ((err = ino_load(v, dd.id, &di)) != 0) {
			goto out;
		}
		if ((S_TYPE(IV(&si)->mode) == S_DIR) != (S_TYPE(IV(&di)->mode) == S_DIR)) {
			err = S_TYPE(IV(&si)->mode) == S_DIR ? ENOTDIR : EISDIR;
			goto out;
		}
		if (S_TYPE(IV(&di)->mode) == S_DIR && IV(&di)->nchildren != 0) {
			err = ENOTEMPTY;
			goto out;
		}
		/* a safe save: the new copy takes the document ID of the tracked file it replaces (HFS's and APFS's way) */
		if (di.docid != 0 && si.docid == 0 && (IV(&di)->bsd_flags & 0x40 /* UF_TRACKED */)) {
			si.docid = di.docid;
			IV(&si)->bsd_flags |= 0x40;
		}
		if ((err = unname(v, dparent, dn, tkey, tl, &dd, &di, keep_target, &orph)) != 0) {
			goto out;
		}
		if (orph) {
			*orphaned = dd.id;
		}
		if (sparent == dparent || S_TYPE(IV(&si)->mode) != S_DIR) {
			/* (the parent was counted down with the target; it is counted up again below) */
		}
	}
	if ((err = apfs_bt_del(&v->fs, skey, sl)) != 0) {
		goto out;
	}
	sd.date_added = v->now;
	if ((err = drec_put(v, dkey, dl, &sd)) != 0 || (err = renamed(v, &si, &sd, dparent, dn)) != 0) {
		goto out;
	}
	if (sparent != dparent) {
		if ((err = dir_count(v, sparent, -1)) == 0) {
			err = dir_count(v, dparent, 1);
		}
	} else {
		err = dir_count(v, sparent, 0);
	}
out:
	ino_free(v, &si);
	ino_free(v, &di);
	return op_end(v, err);
}

/* ---- the vault (round 179, docs/vault.md) ---- */

#define HEAD_XATTR "com.b2l.vault"

void
apfs_fs_set_vault(struct apfs_wvol *v, bool on)
{
	if (on) {
		VSB(v)->apfs_incompatible_features |= APFS_INCOMPAT_B2L_SEALED;
	} else {
		VSB(v)->apfs_incompatible_features &= ~APFS_INCOMPAT_B2L_SEALED;
	}
	v->vault = on;
	v->w->changes++;
}

/* (the first at the end of the superblock's block, where nobody has anything; the other as an attribute of the private directory) */
void
apfs_fs_vault_head(struct apfs_wvol *v, uint32_t copy, uint8_t *head)
{
	uint32_t len = 0;

	memset(head, 0, APFS_FS_HEAD);
	if (copy == 0) {
		memcpy(head, v->vsb + v->w->bs - APFS_FS_HEAD, APFS_FS_HEAD);
	} else if (apfs_fs_getxattr(v, APFS_PRIV_DIR_INO_NUM, HEAD_XATTR, head, APFS_FS_HEAD, &len) != 0 || len != APFS_FS_HEAD) {
		memset(head, 0, APFS_FS_HEAD);
	}
}

int
apfs_fs_set_vault_head(struct apfs_wvol *v, const uint8_t *head)
{
	int err;

	op_begin(v);
	if (head == NULL) {
		if ((err = xattr_remove(v, APFS_PRIV_DIR_INO_NUM, HEAD_XATTR)) == ENOATTR_APFS) {
			err = 0;
		}
		memset(v->vsb + v->w->bs - APFS_FS_HEAD, 0, APFS_FS_HEAD);
	} else if ((err = priv_dir(v)) == 0 && (err = xattr_set(v, APFS_PRIV_DIR_INO_NUM, HEAD_XATTR, head, APFS_FS_HEAD, 0, false)) == 0) {
		memcpy(v->vsb + v->w->bs - APFS_FS_HEAD, head, APFS_FS_HEAD);
	}
	v->w->changes++;
	return op_end(v, err);
}

/* The blocks of a stream, in the clear and sealed */
struct seal_sum {
	uint64_t h, blocks[2];
	uint32_t bs;
};

static int
seal_cb(void *ctx, const uint8_t *key, uint32_t klen, const uint8_t *val, uint32_t vlen)
{
	struct apfs_j_file_extent_val fe;
	struct seal_sum *s = ctx;
	uint64_t h;

	memcpy(&h, key, 8);
	if (h != s->h || klen != 16 || vlen != sizeof(fe)) {
		return -1;
	}
	memcpy(&fe, val, sizeof(fe));
	if (fe.phys_block_num != 0) {
		s->blocks[fe.crypto_id == APFS_CRYPTO_B2L] += (fe.len_and_flags & APFS_J_FILE_EXTENT_LEN_MASK) / s->bs;
	}
	return 0;
}

static int
seal_stream(struct apfs_wvol *v, uint64_t stream, uint64_t blocks[2])
{
	struct seal_sum s = { jkey(stream, APFS_TYPE_FILE_EXTENT), { 0, 0 }, v->w->bs };
	uint8_t lo[16];
	int err;

	memcpy(lo, &s.h, 8);
	memset(lo + 8, 0, 8);
	err = apfs_bt_walk(&v->fs, lo, 16, NULL, 0, seal_cb, &s);
	blocks[0] += s.blocks[0];
	blocks[1] += s.blocks[1];
	return err == -1 ? 0 : err;
}

/* The names of ID's attributes with a stream of their own, one after the other in XL (xl.names, freed by the caller: xl.room) */
static int
long_names(struct apfs_wvol *v, uint64_t id, struct xl_ctx *xl)
{
	int err;

	*xl = (struct xl_ctx){ .id = id, .lengthy = true };
	if ((err = xattr_walk(v, xl)) != 0 || xl->used == 0) {
		return err;
	}
	xl->room = xl->used + 1;
	xl->used = 0;
	if ((xl->names = apfs_alloc(xl->room)) == NULL) {
		return ENOMEM;
	}
	return xattr_walk(v, xl);
}

static void
names_free(struct xl_ctx *xl)
{
	if (xl->names != NULL) {
		apfs_free(xl->names, xl->room);
		xl->names = NULL;
	}
}

/* What blocks inode I has, in its contents and its long attributes, in the clear and sealed */
static int
seal_file(struct apfs_wvol *v, const struct ino *i, uint64_t blocks[2])
{
	struct xrec *x = NULL;
	struct xl_ctx xl;
	int err = 0;

	blocks[0] = blocks[1] = 0;
	if (i->has_ds) {
		err = seal_stream(v, IV(i)->private_id, blocks);
	}
	if (err == 0) {
		err = long_names(v, i->id, &xl);
		if (err == 0 && xl.used != 0 && (x = apfs_alloc(sizeof(*x))) == NULL) {
			err = ENOMEM;
		}
		for (size_t at = 0; at < xl.used && err == 0; at += strlen(xl.names + at) + 1) {
			uint8_t key[XATTR_KEY_MAX];
			const uint32_t klen = xattr_key(i->id, xl.names + at, key);

			if ((err = xrec_get(v, key, klen, x)) == 0) {
				err = seal_stream(v, x->xs.xattr_obj_id, blocks);
			}
		}
		names_free(&xl);
	}
	if (x != NULL) {
		apfs_free(x, sizeof(*x));
	}
	return err;
}

int
apfs_fs_seal_wrong(struct apfs_wvol *v, uint64_t id, uint64_t *blocks)
{
	uint64_t have[2];
	struct ino i;
	int err;

	*blocks = 0;
	if ((err = ino_load(v, id, &i)) != 0) {
		return err;
	}
	if (S_TYPE(IV(&i)->mode) == S_REG && (err = seal_file(v, &i, have)) == 0) {
		*blocks = have[wants_seal(v, &i) ? 0 : 1];
	}
	ino_free(v, &i);
	return err;
}

/* Regular files' numbers, in the tree's order */
#define INODES_ROOM 128u
struct inodes {
	uint64_t id[INODES_ROOM], last;
	uint32_t n, seen, most;
};

static int
inodes_cb(void *ctx, const uint8_t *key, uint32_t klen, const uint8_t *val, uint32_t vlen)
{
	struct inodes *l = ctx;
	uint64_t h;

	(void)klen;
	memcpy(&h, key, 8);
	if (l->seen++ == l->most || l->n == INODES_ROOM) {
		return -1;
	}
	l->last = h & APFS_OBJ_ID_MASK;
	if (h >> APFS_OBJ_TYPE_SHIFT == APFS_TYPE_INODE && vlen >= sizeof(struct apfs_j_inode_val)) {
		struct apfs_j_inode_val iv;

		memcpy(&iv, val, sizeof(iv));
		if (S_TYPE(iv.mode) == S_REG) {
			l->id[l->n++] = l->last;
		}
	}
	return 0;
}

int
apfs_fs_sealed(struct apfs_wvol *v, uint64_t *at, uint32_t most, bool stop, struct apfs_fs_sealed *sum)
{
	struct inodes *l = apfs_alloc(sizeof(*l));
	uint64_t lo = jkey(*at, APFS_TYPE_INODE);
	int err;

	if (l == NULL) {
		return ENOMEM;
	}
	l->most = most;
	l->last = *at;
	err = apfs_bt_walk(&v->fs, &lo, 8, NULL, 0, inodes_cb, l);
	*at = err == -1 ? l->last + 1 : 0;
	err = err == -1 ? 0 : err;
	sum->next = 0;
	for (uint32_t k = 0; k < l->n && err == 0; k++) {
		uint64_t have[2];
		struct ino i;

		if ((err = ino_load(v, l->id[k], &i)) != 0) {
			break;
		}
		if ((err = seal_file(v, &i, have)) == 0) {
			const uint32_t pc = IV(&i)->default_protection_class, c = pc == 0 || pc > 7 ? 8 : pc;

			sum->files[c]++;
			sum->blocks[c][0] += have[0];
			sum->blocks[c][1] += have[1];
			if (have[wants_seal(v, &i) ? 0 : 1] != 0) {
				sum->wrong++;
				if (stop) {
					sum->next = l->id[k];
					*at = l->id[k] + 1;
				}
			}
		}
		ino_free(v, &i);
		if (sum->next != 0) {
			break;
		}
	}
	apfs_free(l, sizeof(*l));
	return err;
}

static int
seal_count_cb(void *ctx, const uint8_t *key, uint32_t klen, const uint8_t *val, uint32_t vlen)
{
	struct apfs_j_file_extent_val fe;
	uint64_t h;

	memcpy(&h, key, 8);
	if (h >> APFS_OBJ_TYPE_SHIFT == APFS_TYPE_FILE_EXTENT && klen == 16 && vlen == sizeof(fe)) {
		memcpy(&fe, val, sizeof(fe));
		if (fe.crypto_id == APFS_CRYPTO_B2L && fe.phys_block_num != 0) {
			*(uint64_t *)ctx += (fe.len_and_flags & APFS_J_FILE_EXTENT_LEN_MASK) / 4096;
		}
	}
	return 0;
}

int
apfs_fs_seal_count(struct apfs_wvol *v, uint64_t *blocks)
{
	uint64_t lo = jkey(0, 0);

	*blocks = 0;
	return apfs_bt_walk(&v->fs, &lo, 8, NULL, 0, seal_count_cb, blocks);
}

/* Attribute NAME of A and of B, records and all: each other's (SWAP), or only looked at: EAGAIN when they are not equally long */
static int
xattr_exchange(struct apfs_wvol *v, uint64_t a, uint64_t b, const char *name, bool swap)
{
	uint8_t ka[XATTR_KEY_MAX], kb[XATTR_KEY_MAX], *va = apfs_alloc(2 * XATTR_VAL_MAX), *vb = va + XATTR_VAL_MAX;
	const uint32_t na = xattr_key(a, name, ka), nb = xattr_key(b, name, kb);
	struct xrec *x = apfs_alloc(sizeof(*x));
	uint32_t la, lb, size;
	int err;

	if (va == NULL || x == NULL) {
		err = ENOMEM;
	} else if ((err = xrec_get(v, ka, na, x)) == 0) {
		size = x->flags & APFS_XATTR_DATA_STREAM ? (uint32_t)x->xs.dstream.size : x->len;
		if ((err = xrec_get(v, kb, nb, x)) == ENOENT ||
		    (err == 0 && size != (x->flags & APFS_XATTR_DATA_STREAM ? (uint32_t)x->xs.dstream.size : x->len))) {
			err = EAGAIN;
		}
	}
	if (err == 0 && swap && (err = apfs_bt_get(&v->fs, ka, na, va, XATTR_VAL_MAX, &la)) == 0 &&
	    (err = apfs_bt_get(&v->fs, kb, nb, vb, XATTR_VAL_MAX, &lb)) == 0 && (err = apfs_bt_put(&v->fs, ka, na, vb, lb)) == 0) {
		err = apfs_bt_put(&v->fs, kb, nb, va, la);
	}
	if (x != NULL) {
		apfs_free(x, sizeof(*x));
	}
	if (va != NULL) {
		apfs_free(va, 2 * XATTR_VAL_MAX);
	}
	return err;
}

int
apfs_fs_swap_data(struct apfs_wvol *v, uint64_t a, uint64_t b)
{
	struct xl_ctx xl = { .id = a };
	struct ino i, j;
	int err;

	op_begin(v);
	if ((err = ino_load(v, a, &i)) != 0) {
		return op_end(v, err);
	}
	if ((err = ino_load(v, b, &j)) != 0) {
		ino_free(v, &i);
		return op_end(v, err);
	}
	if (S_TYPE(IV(&i)->mode) != S_REG || S_TYPE(IV(&j)->mode) != S_REG) {
		err = EINVAL;
	} else if (i.ds.size != j.ds.size) {
		err = EAGAIN;
	} else {
		err = long_names(v, a, &xl);
	}
	for (int swap = 0; swap < 2; swap++) {
		for (size_t at = 0; at < xl.used && err == 0; at += strlen(xl.names + at) + 1) {
			err = xattr_exchange(v, a, b, xl.names + at, swap != 0);
		}
	}
	names_free(&xl);
	if (err == 0) {
		const uint64_t stream = IV(&i)->private_id, sparse = i.sparse;
		const struct apfs_j_dstream ds = i.ds;
		const bool has = i.has_ds;

		IV(&i)->private_id = IV(&j)->private_id;
		i.ds = j.ds;
		i.has_ds = j.has_ds;
		i.sparse = j.sparse;
		IV(&j)->private_id = stream;
		j.ds = ds;
		j.has_ds = has;
		j.sparse = sparse;
		if ((err = ino_store(v, &i)) == 0) {
			err = ino_store(v, &j);
		}
	}
	ino_free(v, &j);
	ino_free(v, &i);
	return op_end(v, err);
}

int
apfs_fs_take_free(struct apfs_wvol *v, uint64_t id, uint64_t *from, uint64_t most, uint64_t *pblk, uint64_t *got)
{
	const uint32_t bs = v->w->bs;
	struct stream s;
	struct ino i;
	int err;

	op_begin(v);
	if ((err = ino_load(v, id, &i)) != 0) {
		return op_end(v, err);
	}
	if ((err = file_stream(v, &i, &s)) == 0 && (err = apfs_w_alloc_next(v->w, *from, most, pblk, got)) == 0) {
		const uint64_t at = s.ds->alloced_size;

		if ((at != 0 || (err = dsid_put(v, s.id, true)) == 0) && (err = ext_put(v, s.id, at, *got * bs, *pblk, false)) == 0 &&
		    (err = ref_put(v, *pblk, *got, s.id)) == 0) {
			i.ds.alloced_size = i.ds.size = at + *got * bs;
			i.has_ds = true;
			err = ino_store(v, &i);
			*from = *pblk + *got;
		}
	}
	ino_free(v, &i);
	return op_end(v, err);
}

int
apfs_fs_copy_long(struct apfs_wvol *v, uint64_t a, uint64_t b, uint32_t *which, uint64_t *at, uint32_t most)
{
	struct xl_ctx xl;
	uint8_t *buf;
	uint32_t k = 0;
	size_t n = 0;
	int err;

	if ((err = long_names(v, a, &xl)) != 0) {
		return err;
	}
	while (n < xl.used && k < *which) {
		n += strlen(xl.names + n) + 1;
		k++;
	}
	if (n >= xl.used) {
		*which = UINT32_MAX;
		names_free(&xl);
		return 0;
	}
	if ((buf = apfs_alloc(most)) == NULL) {
		err = ENOMEM;
	} else {
		uint64_t got = 0, size = 0;

		if ((err = apfs_fs_xattr_read(v, a, xl.names + n, *at, buf, most, &got, &size)) == 0 && got != 0) {
			err = apfs_fs_xattr_write(v, b, xl.names + n, *at, buf, (uint32_t)got, 0);
		}
		*at += got;
		if (err == 0 && (got == 0 || *at >= size)) {
			*at = 0;
			++*which;
		}
		apfs_free(buf, most);
	}
	names_free(&xl);
	return err;
}

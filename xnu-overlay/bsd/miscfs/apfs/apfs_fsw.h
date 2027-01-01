/*
 * Writing APFS: a volume's files, in a container's transaction (apfs_w.h, apfs_bt.h).
 *
 * The volume superblock is a virtual object of the container's object map; it is written anew once a transaction,
 * at apfs_wvol_flush, with its object map's new place and its counts. Its object map (a physical tree, under a
 * physical omap_phys object), its file-system tree (virtual) and its extent-reference tree (physical) change as the
 * operations below go. apfs_wvol_flush must come before apfs_w_commit, for every volume changed: it is what makes the
 * container's object map, and through it the container superblock, name the volume's new state.
 *
 * Reading goes through the same trees (apfs_fs_stat, _lookup, _readdir, _getxattr, _map ...): what the transaction
 * has changed is what they see, before any commit.
 *
 * A file's contents are a data stream: file-extent records one after another from logical byte 0, every one either
 * blocks of the container (with an extent-reference record of its own) or a hole (physical block 0, counted in the
 * inode's sparse-bytes field and flag) -- apfsck wants the run unbroken and as long as the stream's allocated size.
 * The stream's blocks are allocated as they are first written (apfs_fs_map with ALLOC), not before: a file grown by
 * truncate is a hole up to its end.
 *
 * Hard links: every name of an inode with two or more is a sibling -- its directory record says its sibling id, a
 * sibling-link record (the inode's) says its parent and name, a sibling-map record maps the id back -- and the
 * inode's own parent and name are those of the sibling with the lowest id.
 *
 * A file whose last name goes while it is open is an orphan: its name is moved into the private directory as
 * "0x<inode>-dead" (Apple's and the Linux driver's convention, which apfsck knows), the inode keeps the parent and
 * name it had, and apfs_fs_purge removes it when it is closed for good -- or at the next mount, after a crash.
 */
#ifndef _MISCFS_APFS_APFS_FSW_H_
#define _MISCFS_APFS_APFS_FSW_H_

#include "apfs_bt.h"

struct apfs_wvol {
	struct apfs_w     *w;
	uint32_t           index;               /* in the container's nx_fs_oid */
	uint64_t           vsb_oid;
	uint8_t           *vsb;                 /* struct apfs_superblock, as it will be written */
	uint64_t           vsb_addr;
	uint8_t           *omap_phys;           /* the volume's struct apfs_omap_phys */
	uint64_t           omap_addr;
	struct apfs_wtree  omap;                /* its tree */
	struct apfs_wtree  fs;                  /* the file-system tree */
	struct apfs_wtree  extref;              /* the extent-reference tree */
	struct apfs_wtree  nx_omap;             /* the container's object map's tree */
	uint8_t           *nx_omap_phys;
	uint64_t           nx_omap_addr;
	bool               case_fold;           /* names compared case-insensitively (and so hashed) */
	uint64_t           now;                 /* nanoseconds since 1970, for the times written */
	/* (the blocks an operation allocates and frees, counted to the volume: apfs_fsw.c's op_begin/op_end) */
	int                depth;
	int64_t            delta;
	bool               widen;               /* S10 port, round 176: there is room to copy more than is written (stream_own) */
	/*
	 * Round 179, files sealed under the unlock code (docs/vault.md): the volume has sealed blocks; new ones of files of a
	 * class that is protected are; and the key is here. (The last two are the caller's to set, again after every open.)
	 */
	bool               vault, seal, key;
};

int apfs_wvol_open(struct apfs_w *w, uint32_t index, struct apfs_wvol *v);
void apfs_wvol_close(struct apfs_wvol *v);

/* The volume's new superblock and object maps put into the transaction (before apfs_w_commit) */
int apfs_wvol_flush(struct apfs_wvol *v);

/* The volume's name, and how many blocks its files take (the superblock's counts) */
const char *apfs_wvol_name(struct apfs_wvol *v);

/* ---- attributes ---- */

#define APFS_SET_MODE     0x001
#define APFS_SET_OWNER    0x002
#define APFS_SET_GROUP    0x004
#define APFS_SET_MTIME    0x008
#define APFS_SET_ATIME    0x010
#define APFS_SET_CTIME    0x020
#define APFS_SET_BTIME    0x040
#define APFS_SET_FLAGS    0x080
#define APFS_SET_PCLASS   0x100
#define APFS_SET_GENCOUNT 0x200
#define APFS_SET_DOCID    0x400
#define APFS_SET_PACKED   0x800         /* S10 port: kept compressed, or no more (apfs_unpack.h) */

struct apfs_fs_attr {
	uint16_t mode;          /* making: the whole mode (S_IFMT and the permissions); changing: the permission bits */
	uint32_t owner, group, bsd_flags, pclass, gencount, docid;
	uint64_t mtime, atime, ctime, btime;    /* nanoseconds since 1970 */
	bool     packed;
	uint64_t unpacked;      /* PACKED: the length of what it gives */
};

/* What an inode says */
struct apfs_fs_inode {
	uint64_t id, parent, stream;
	uint16_t mode;
	uint32_t owner, group, bsd_flags, pclass, gencount, docid, rdev;
	int32_t  nlink;         /* a directory: its children */
	uint64_t btime, mtime, ctime, atime, internal_flags;
	uint64_t size, alloced, sparse;
	char     name[256];     /* the primary link's */
};

int apfs_fs_stat(struct apfs_wvol *v, uint64_t id, struct apfs_fs_inode *out);
int apfs_fs_setattr(struct apfs_wvol *v, uint64_t id, uint32_t mask, const struct apfs_fs_attr *a);

/* ---- names ---- */

/*
 * NAME (LEN bytes) in directory PARENT: its inode and its d_type; ENOENT. S10 port: a name is found by any of its
 * spellings (an accent in one character or in two: the volume is normalization-insensitive), here and below; the
 * record keeps the one it was made with.
 */
int apfs_fs_lookup(struct apfs_wvol *v, uint64_t parent, const char *name, size_t len, uint64_t *id, uint8_t *dtype);

/*
 * The entries of DIR from COOKIE on (APFS_COOKIE_FIRST: from the start), in the tree's order, to CB with each one's
 * cookie after it; CB returning nonzero stops the walk (and that is returned). Cookies stay good while entries come
 * and go: one is the entry's hash and how many entries of that hash came before it.
 */
#define APFS_COOKIE_FIRST 2ULL
#define APFS_COOKIE_END   (1ULL << 62)
typedef int (*apfs_fs_dirent_cb)(void *ctx, const char *name, size_t len, uint64_t id, uint8_t dtype, uint64_t next);
int apfs_fs_readdir(struct apfs_wvol *v, uint64_t dir, uint64_t cookie, apfs_fs_dirent_cb cb, void *ctx);
/* The cookie that the entry NAME of DIR is given out with: the one after it is next (round 179); ENOENT */
int apfs_fs_dirseek(struct apfs_wvol *v, uint64_t dir, const char *name, size_t len, uint64_t *cookie);

/*
 * A new inode NAME (LEN bytes) in PARENT: A's mode says what (a directory, a regular file, a symbolic link to TARGET,
 * a socket, a FIFO, a device of RDEV); its owner, group, flags and protection class too, the times of MASK's bits
 * (now for the others). *ID its number.
 */
int apfs_fs_make(struct apfs_wvol *v, uint64_t parent, const char *name, size_t len, uint32_t mask,
    const struct apfs_fs_attr *a, const char *target, uint32_t rdev, uint64_t *id);
/*
 * S10 port: a regular file with no name yet, an orphan as below -- to be filled, and then given its NAME in PARENT
 * (EEXIST; its kind and links counted from then on). A crash before that, and the next mount purges it.
 */
int apfs_fs_make_orphan(struct apfs_wvol *v, uint32_t mask, const struct apfs_fs_attr *a, uint64_t *id);
int apfs_fs_adopt(struct apfs_wvol *v, uint64_t id, uint64_t parent, const char *name, size_t len);
int apfs_fs_mkdir(struct apfs_wvol *v, uint64_t parent, const char *name, uint16_t mode, uint64_t *id);
int apfs_fs_create(struct apfs_wvol *v, uint64_t parent, const char *name, uint16_t mode, uint64_t *id);
int apfs_fs_symlink(struct apfs_wvol *v, uint64_t parent, const char *name, const char *target, uint64_t *id);

/* Another name for inode ID (not a directory): NAME in PARENT */
int apfs_fs_link(struct apfs_wvol *v, uint64_t id, uint64_t parent, const char *name, size_t len);

/*
 * NAME in PARENT removed: an empty directory, or a name of a file. The last name of a file goes with the file
 * (its data, its attributes), unless KEEP: then the file is made an orphan (*ORPHANED), to be purged later.
 */
int apfs_fs_remove(struct apfs_wvol *v, uint64_t parent, const char *name, size_t len, bool keep, bool *orphaned);
int apfs_fs_unlink(struct apfs_wvol *v, uint64_t parent, const char *name);

/* An orphan removed for good (its data and attributes); and the orphans a crash left, to CB */
int apfs_fs_purge(struct apfs_wvol *v, uint64_t id);
int apfs_fs_orphans(struct apfs_wvol *v, int (*cb)(void *ctx, uint64_t id), void *ctx);

/*
 * NAME in SPARENT renamed DNAME in DPARENT. A target there is removed first (an empty directory for a directory, a
 * file's name for anything else) -- unless KEEP_TARGET says it is open: then, if it was its file's last name, the
 * file is made an orphan (*ORPHANED its number). SWAP: the two names exchange what they name. S10 port: EINVAL for a
 * directory that would go under itself.
 */
#define APFS_RENAME_SWAP 1
int apfs_fs_rename(struct apfs_wvol *v, uint64_t sparent, const char *sname, size_t slen, uint64_t dparent,
    const char *dname, size_t dlen, uint32_t flags, bool keep_target, uint64_t *orphaned);

/* ---- contents ---- */

/*
 * Where block LBLK of regular file ID's contents is: *PBLK its block in the container (0: a hole, or past the
 * allocated end), *RUN how many blocks from there on lie one after another, at most WANT. With ALLOC, a hole or
 * what is past the end gets blocks (at most WANT, as many as lie together): for a write that follows. S10 port, round 176: and what
 * is shared with a clone gets a copy of its own, for the same reason.
 */
int apfs_fs_map(struct apfs_wvol *v, uint64_t id, uint64_t lblk, uint64_t want, bool alloc, uint64_t *pblk,
    uint64_t *run);

/* Round 179: of the numbers of blocks these two give, one whose bytes are sealed has this bit too (struct apfs_dev's SEALED) */
#define APFS_FS_SEALED (1ULL << 59)

/* The same without ALLOC, for who would write there: *PBLK 0 too where the blocks are not this file's alone */
int apfs_fs_map_own(struct apfs_wvol *v, uint64_t id, uint64_t lblk, uint64_t want, uint64_t *pblk, uint64_t *run);

/*
 * The longest a file may be (S10 port): EFBIG past it. A hole is one extent, whose length has 56 bits: a longer one was
 * cut short without a word, and the next write to such a file stopped the volume.
 */
#define APFS_FS_SIZE_MAX (1ULL << 55)

/*
 * The length made SIZE: blocks past it given back, a hole after the old end (and the last block's tail zeroed). S10 port:
 * blocks past the old end too, of a write that a crash came before the end of: with SIZE the length it has, only those.
 */
int apfs_fs_truncate(struct apfs_wvol *v, uint64_t id, uint64_t size);

/*
 * S10 port: a step towards that, or towards the file's end altogether (SIZE 0): the MOST extents that come last given
 * back, the length made no more than what is left; *MORE: call again. Nothing is done, and there is no more, once what
 * is past SIZE is MOST blocks or fewer: the truncation or the purge that follows does the rest. What frees a file calls
 * this first, a transaction committed between two steps when it must be: one transaction's free queue holds so many
 * records and no more, and an orphan of too many pieces stopped the volume at every mount.
 */
int apfs_fs_cut(struct apfs_wvol *v, uint64_t id, uint64_t size, uint32_t most, bool *more);

/* The length made SIZE when it is more, nothing else */
int apfs_fs_grow(struct apfs_wvol *v, uint64_t id, uint64_t size);

/* After a write through the page cache: the length made SIZE if that is more, the times and write generation moved */
int apfs_fs_written(struct apfs_wvol *v, uint64_t id, uint64_t size);

/* LEN bytes at OFF written (the file grown as needed), or read (zeroes for holes and past the end; *GOT the bytes) */
int apfs_fs_write(struct apfs_wvol *v, uint64_t id, uint64_t off, const void *buf, uint64_t len);
int apfs_fs_read(struct apfs_wvol *v, uint64_t id, uint64_t off, void *buf, uint64_t len, uint64_t *got);

/*
 * DST (a new regular file) given a copy of SRC's contents: blocks of its own, holes where SRC has them. S10 port: a
 * part at a time, from byte *AT on, MOST blocks at most; *AT where the next begins, UINT64_MAX when there is none (0 to
 * begin with: DST gets SRC's length then) -- so that a big file is copied in many transactions, and who else wants the
 * volume has it between two. When it is the reading or writing of the bytes that fails, what is there of DST is whole,
 * only short, and the writer's CHANGES says nothing was left half done: DST can be removed.
 */
int apfs_fs_copy_data(struct apfs_wvol *v, uint64_t src, uint64_t dst, uint64_t *at, uint64_t most);

/*
 * S10 port, round 176: DST (a new regular file) made a clone of SRC: the same blocks, each counted once more, no byte read or
 * written. A part at a time, from byte *AT on, MOST runs of them at most; *AT where the next begins, UINT64_MAX when there is none
 * (0 to begin with). Whoever writes either of the two gets a copy of the blocks written then (apfs_fs_map with ALLOC). All the
 * bytes a program wrote to SRC are on the device before, and none is on its way there. Only on a volume that says it has such
 * files (apfs_fs_shares, set by apfs_fs_set_shares): a kernel before this one takes the blocks of a file for its own.
 */
int apfs_fs_share_data(struct apfs_wvol *v, uint64_t src, uint64_t dst, uint64_t *at, uint32_t most);
bool apfs_fs_shares(struct apfs_wvol *v);
void apfs_fs_set_shares(struct apfs_wvol *v, bool on);

/*
 * Round 178: of which clones a file is one, by its first block: *USERS files have it, and *CLONE is a number all of them have in
 * common and nobody else. A file that shares nothing there, or has no block: 1, and its own.
 */
int apfs_fs_clone(struct apfs_wvol *v, uint64_t id, uint64_t *clone, uint32_t *users);

/*
 * Round 179: is a file a whole clone still: all its blocks have another user, and nothing was written to it since. *NUMBER is then
 * the same for two files of the same length and the same blocks, which are two files of the same bytes, and for no others: an
 * archive keeps the second by naming the first. 0 otherwise. What a program wrote and is still in memory the caller has sent out.
 */
int apfs_fs_twin(struct apfs_wvol *v, uint64_t id, uint64_t *number);

/* How many blocks have more than one user (every record of the extent-reference tree is looked at) */
int apfs_fs_shared(struct apfs_wvol *v, uint64_t *blocks);

/*
 * The way back: files that share blocks get their own, from AT on (a stream and a byte; zeroes to begin with), a part at a time,
 * about MOST blocks of it; *MORE: there is more to look at.
 */
int apfs_fs_part(struct apfs_wvol *v, uint64_t at[2], uint64_t most, bool *more);

/*
 * Round 179, sealed files (docs/vault.md). A file of class 1 to 3 (and 7) is sealed, one of class 4, of no class, or called
 * ".b2l-..." (the kernel's own, read before anybody can enter a code) is not.
 *
 * Whether the volume may have sealed blocks is a bit that kernels before this one refuse it for.
 */
void apfs_fs_set_vault(struct apfs_wvol *v, bool on);
bool apfs_fs_protects(uint32_t pclass, const char *name);
/* The vault's head (b2l_vault.h), in the two places it has: read into HEAD, or written from it (APFS_FS_HEAD bytes; NULL: none any more) */
#define APFS_FS_HEAD 256u
void apfs_fs_vault_head(struct apfs_wvol *v, uint32_t copy, uint8_t *head);
int apfs_fs_set_vault_head(struct apfs_wvol *v, const uint8_t *head);

/* What is sealed and what is not: files and blocks (holes left out) by class, [8]: no class; the second index: 0 in the clear, 1 sealed */
struct apfs_fs_sealed {
	uint64_t files[9], blocks[9][2];
	uint64_t wrong;         /* files with blocks that are not as their class has them (with SEAL as the volume has it) */
	uint64_t next;          /* the first of those from the inode asked for on, 0: none */
};
/*
 * The inodes from *AT on, MOST records of the tree at most, added to SUM (*AT the next, 0: that was the last; 0 to begin with). Stops at a
 * file with blocks that are not as they should be when STOP says so: SUM's NEXT.
 */
int apfs_fs_sealed(struct apfs_wvol *v, uint64_t *at, uint32_t most, bool stop, struct apfs_fs_sealed *sum);
/* Has file ID blocks that are not as they should be (BLOCKS of them, and how many bytes long it is)? */
int apfs_fs_seal_wrong(struct apfs_wvol *v, uint64_t id, uint64_t *blocks);
/* Every sealed block of the volume, whoever's it is */
int apfs_fs_seal_count(struct apfs_wvol *v, uint64_t *blocks);
/*
 * File A's contents and long attributes change places with those of B, an orphan with a copy of them: EAGAIN, and nothing
 * changed, when they are not equally long.
 */
int apfs_fs_swap_data(struct apfs_wvol *v, uint64_t a, uint64_t b);
/*
 * The first run of free blocks at or after *FROM, MOST at most, given to orphan ID at its end: *PBLK the first, *GOT how many, *FROM what
 * is after them; ENOENT when there is none up to the container's end. (To write over what free blocks hold.)
 */
int apfs_fs_take_free(struct apfs_wvol *v, uint64_t id, uint64_t *from, uint64_t most, uint64_t *pblk, uint64_t *got);
/* A's long attributes copied to B, from attribute *WHICH and byte *AT on, MOST bytes; *WHICH UINT32_MAX when that was all */
int apfs_fs_copy_long(struct apfs_wvol *v, uint64_t a, uint64_t b, uint32_t *which, uint64_t *at, uint32_t most);

/* ---- extended attributes ---- */

#define APFS_XATTR_CREATE  1
#define APFS_XATTR_REPLACE 2
/* (values up to 3804 bytes are kept in the record, longer ones in a data stream of their own) */
int apfs_fs_setxattr(struct apfs_wvol *v, uint64_t id, const char *name, const void *val, uint32_t len, int xflags);
int apfs_fs_removexattr(struct apfs_wvol *v, uint64_t id, const char *name);
/* NAME's value into BUF (room ROOM; BUF NULL: only its length); *LEN its length; ENOATTR, ERANGE */
int apfs_fs_getxattr(struct apfs_wvol *v, uint64_t id, const char *name, void *buf, uint32_t room, uint32_t *len);
/*
 * S10 port: a part of NAME's value, as the resource fork's is asked for and given: LEN bytes at OFF into BUF (*GOT of them
 * there are), *SIZE its whole length; or written, the value as long as it has to be for that and never made shorter,
 * what is between its end and OFF zeroes.
 */
int apfs_fs_xattr_read(struct apfs_wvol *v, uint64_t id, const char *name, uint64_t off, void *buf, uint64_t len, uint64_t *got,
    uint64_t *size);
int apfs_fs_xattr_write(struct apfs_wvol *v, uint64_t id, const char *name, uint64_t off, const void *buf, uint32_t len,
    int xflags);
/* Every attribute's name to CB, the file system's own (a link's target) left out */
int apfs_fs_listxattr(struct apfs_wvol *v, uint64_t id, int (*cb)(void *ctx, const char *name, size_t len), void *ctx);
/*
 * DST given copies of SRC's attributes (its ACL too with WITH_ACL); one that cannot be read: as with the bytes above. SHARE: the
 * long ones, a compressed file's bytes, as apfs_fs_share_data
 */
int apfs_fs_copy_xattrs(struct apfs_wvol *v, uint64_t src, uint64_t dst, bool with_acl, bool share);
/* The blocks ID's attributes with streams of their own take (S10 port: what a copy of them will) */
int apfs_fs_xattr_blocks(struct apfs_wvol *v, uint64_t id, uint64_t *blocks);

/* A symbolic link's target into BUF (room ROOM), *LEN its length without the terminating zero */
int apfs_fs_readlink(struct apfs_wvol *v, uint64_t id, char *buf, uint32_t room, uint32_t *len);

#endif /* _MISCFS_APFS_APFS_FSW_H_ */

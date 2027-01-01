/* SPDX-License-Identifier: MIT
 * Minimal native BSD view over the inherited Samsung UFS transport.
 * Only the selected, validated HFS root view is writable, and since round 142 the data
 * volume's disk and since round 152 the system volume's (b2l_data_volume.h), in place of
 * the HFS root's; whole-LU and other views remain read-only even when they overlap the
 * authorized physical range.
 */
#include <sys/param.h>
#include <sys/buf.h>
#include <sys/conf.h>
#include <sys/disk.h>
#include <sys/errno.h>
#include <sys/fcntl.h>
#include <sys/proc.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <kern/locks.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <pexpert/pexpert.h>
#include <miscfs/devfs/devfs.h>
#include "b2l_ufs_disk.h"
#include "b2l_ufs_core.h"
#include "b2l_ufs_transport.h"
#include "b2l_ufs_aux.h"
#include "b2l_root_slot.h"
#include "b2l_data_volume.h"
#include <arm64/b2l_persistent_log.h>
#include "../kern/b2l_native_cache.h"
#include "b2l_build_profile.h"
#include "../kern/b2l_cache_core.h"
#include <kern/kalloc.h>
#include <os/atomic_private.h>
extern void thread_set_thread_name(thread_t, const char *);

struct b2l_ufs_view {
	uint64_t base, size;
	uint32_t sector_size;
	int ready, writable;
	void *block_node, *char_node;
};

static LCK_GRP_DECLARE(b2l_ufs_disk_group, "b2l-ufs-disk");
/*
 * Round 140: requests of whole device blocks run side by side, holding this lock shared; the transport tells them
 * apart. A request that begins or ends inside a block goes through the one scratch block, and a write of that kind
 * reads the block, changes a part and writes it back: it holds the lock alone, so that no other write of the same
 * block falls in between.
 */
static LCK_RW_DECLARE(b2l_ufs_disk_lock, &b2l_ufs_disk_group);
static uint64_t b2l_io_edges, b2l_io_later, b2l_io_full;
static struct b2l_ufs_reader b2l_reader;
static unsigned char b2l_read_scratch[B2L_UFS_MAX_BLOCK_SIZE];
static struct b2l_gpt b2l_partitions;
/* The whole disk, the partitions by their index, then the data volume's disk and the system volume's. */
#define B2L_DATA_VIEW (B2L_GPT_MAX_ENTRIES + 1)
#define B2L_SYSTEM_VIEW (B2L_GPT_MAX_ENTRIES + 2)
static struct b2l_ufs_view b2l_views[B2L_GPT_MAX_ENTRIES + 3];
/* One reader a piece, each allowed to write that piece and nothing else. */
static struct b2l_data_volume b2l_data, b2l_system;
static struct b2l_ufs_reader b2l_data_reader[B2L_DATA_PIECES], b2l_system_reader[B2L_DATA_PIECES];
static int b2l_system_no;       /* its volume did not mount: the HFS root starts */
static int b2l_block_major = -1, b2l_char_major = -1;
static unsigned b2l_root_index, b2l_aux_cache_index;
static uint64_t b2l_aux_cache_size;

_Static_assert(B2L_UFS_DISK_PERF_COUNT == B2L_UFS_PERF_COUNT + 3, "B2L UFS PERF");
_Static_assert(B2L_UFS_MAX_IO_BYTES == B2L_UFS_MAX_TRANSFER_BYTES, "one request");

static struct b2l_ufs_view *
b2l_view(dev_t dev)
{
	unsigned n = (unsigned)minor(dev);
	return n <= B2L_SYSTEM_VIEW && b2l_views[n].ready ? &b2l_views[n] : NULL;
}

/* All reads and writes of a view once the disk is in use. */
static int
b2l_io(struct b2l_ufs_reader *r, uint64_t base, uint64_t size, uint64_t offset, size_t count, int write, void *data,
    size_t *done)
{
	const uint32_t block = r->block_size;
	const int whole = block && !(base % block) && !(size % block) && !(offset % block) && !(count % block);
	int error;

	if (whole) {
		lck_rw_lock_shared(&b2l_ufs_disk_lock);
	} else {
		lck_rw_lock_exclusive(&b2l_ufs_disk_lock);
		b2l_io_edges++;
	}
	error = write ? b2l_ufs_write_view(r, base, size, offset, count, data, done) :
	    b2l_ufs_read_view(r, base, size, offset, count, 0, data, done);
	if (whole) {
		lck_rw_unlock_shared(&b2l_ufs_disk_lock);
	} else {
		lck_rw_unlock_exclusive(&b2l_ufs_disk_lock);
	}
	return error;
}

/* A view made of pieces (b2l_data_volume.h) */
static int
b2l_view_pieces(const struct b2l_ufs_view *v)
{
	return v == &b2l_views[B2L_DATA_VIEW] || v == &b2l_views[B2L_SYSTEM_VIEW];
}

/* The same for a view: the two volumes' are made of pieces, and a request may run over from one to the next. */
static int
b2l_view_io(const struct b2l_ufs_view *v, uint64_t offset, size_t count, int write, void *data, size_t *done)
{
	const int system = v == &b2l_views[B2L_SYSTEM_VIEW];
	struct b2l_ufs_reader *const reader = system ? b2l_system_reader : b2l_data_reader;
	int error = 0;

	if (!b2l_view_pieces(v)) {
		return b2l_io(&b2l_reader, v->base, v->size, offset, count, write, data, done);
	}
	*done = 0;
	if (offset > v->size) return EINVAL;
	if (count > v->size - offset) {
		if (write) return EINVAL;
		count = (size_t)(v->size - offset);
	}
	while (*done < count && !error) {
		uint64_t within = 0, run = 0;
		size_t did = 0, n = count - *done;
		const int i = b2l_data_volume_piece(system ? &b2l_system : &b2l_data, offset + *done, &within, &run);

		if (i < 0) return EIO;
		if (n > run) n = (size_t)run;
		error = b2l_io(&reader[i], reader[i].writable_base, reader[i].writable_size, within, n, write,
		    (unsigned char *)data + *done, &did);
		*done += did;
		if (!error && did != n) error = EIO;
	}
	return error;
}

/* Round 179: blocks sealed under the owner's unlock code */
#include "b2l_ufs_seal.h"

static int
b2l_sealed_view_io(const void *view, uint64_t offset, size_t count, int write, void *data, size_t *done)
{
	return b2l_view_io((const struct b2l_ufs_view *)view, offset, count, write, data, done);
}

static int
b2l_open(dev_t dev, int flags, __unused int type, __unused struct proc *p)
{
	if (!b2l_view(dev)) return ENXIO;
	return (flags & FWRITE) && !b2l_view(dev)->writable ? EROFS : 0;
}

static int
b2l_close(__unused dev_t dev, __unused int flags, __unused int type,
    __unused struct proc *p)
{
	return 0;
}

static void
b2l_strategy_now(struct buf *bp)
{
	struct b2l_ufs_view *v = b2l_view(buf_device(bp));
	uint32_t count = buf_count(bp);
	size_t done = 0;
	caddr_t data = NULL;
	int error = 0;
	buf_setresid(bp, count);
	if (!v) {
		error = ENXIO;
	} else if (!(buf_flags(bp) & B_READ) && !v->writable) {
		error = EROFS;
	} else if (buf_blkno(bp) < 0) {
		error = EINVAL;
	} else {
		const uint32_t sector = v->sector_size;
		uint64_t block = (uint64_t)buf_blkno(bp);
		const int write = !(buf_flags(bp) & B_READ);
		/* (who calls itself so and is not one of ours gets an error and no bytes: nobody else has this number) */
		const uint64_t mark = bufattr_cpoff(buf_attr(bp));
		if (block > UINT64_MAX / sector) {
			error = EINVAL;
		} else if ((error = buf_map_range_with_prot(bp, &data,
		    write ? VM_PROT_READ : VM_PROT_READ | VM_PROT_WRITE)) == 0) {
			/*
			 * The range, not buf_map: the pieces of one long request share their list of pages (the UPL), and
			 * XNU maps such a list once at a time. buf_map takes the whole list: with two threads on two of its
			 * pieces the second is refused, that piece fails, and the pages of the pieces that are over are freed
			 * while the first thread still has them mapped (boot 144: a panic in pmap_assert_free as launchd
			 * started). buf_map_range maps this piece's pages alone, and a second thread waits for its turn. The
			 * same thread must undo it, before buf_biodone gives the pages back.
			 *
			 * Round 149: pages on their way out are mapped to be read, no more. XNU takes a page's "modified"
			 * mark off before it is written (vm_object_upl_request) and leaves what it finds afterwards, which is
			 * how it knows of a change made meanwhile; and a page the kernel maps writable is marked modified there
			 * and then (pmap_construct_pte: nothing would tell it later). So every page written was one to be
			 * written, again, for as long as it was in memory: 28 MB a second for hours, 400 GB in boot 157
			 * (docs/apfs-data-volume.md).
			 */
			error = (mark & ~0xffull) != B2L_SEAL_MARK ? b2l_view_io(v, block * sector, count, write, data, &done) :
			    b2l_seal_request(b2l_sealed_view_io, v, mark, block * sector, count, write, data, &done);
			(void)buf_unmap_range(bp);
		}
	}
	buf_setresid(bp, count - (uint32_t)done);
	if (error) buf_seterror(bp, error);
	buf_biodone(bp);
}

/*
 * Round 140: a request nobody is waiting for at once (B_ASYNC: what a reader will want next, a file's pages on their
 * way out, the pieces of a long read whose thread then waits for all of them) is done by one of a few threads, and
 * the one that asked goes on. With no room in the list it does it itself, as every request until here.
 *
 * Round 171: a list for the reads and one for the writes. Somebody will soon want what is being read, and nobody waits for
 * pages on their way out, of which a download or the swap sends sixty in a row: reads first, one write for every
 * B2L_IO_READS_FIRST of them, and never more than B2L_IO_WRITERS of the threads writing (Samsung's kernel: four).
 */
#define B2L_IO_THREADS 6
#define B2L_IO_WRITERS 4
#define B2L_IO_READS_FIRST 8
#define B2L_IO_ROOM 64
static LCK_MTX_DECLARE(b2l_io_lock, &b2l_ufs_disk_group);
static struct { struct buf *bp[B2L_IO_ROOM]; unsigned first, held; } b2l_io_list[2];    /* reads, writes */
static unsigned b2l_io_threads, b2l_io_writers, b2l_io_passed;

/* The next one, or none that may be done now: whoever ends a write asks again. */
static struct buf *
b2l_io_next(int *write)
{
	const int writes = b2l_io_list[1].held && b2l_io_writers < B2L_IO_WRITERS;
	struct buf *bp;

	*write = writes && (!b2l_io_list[0].held || b2l_io_passed >= B2L_IO_READS_FIRST);
	if (!b2l_io_list[*write].held) {
		return NULL;
	}
	bp = b2l_io_list[*write].bp[b2l_io_list[*write].first];
	b2l_io_list[*write].first = (b2l_io_list[*write].first + 1) % B2L_IO_ROOM;
	b2l_io_list[*write].held--;
	b2l_io_writers += (unsigned)*write;
	b2l_io_passed = *write || !b2l_io_list[1].held ? 0 : b2l_io_passed + 1;
	return bp;
}

static void
b2l_io_thread(__unused void *argument, __unused wait_result_t result)
{
	/* Pages on their way out pass here: like the threads that ask for it, this one may use the last of the memory. */
	(void)set_vm_privilege(TRUE);
	for (int write = 0;;) {
		struct buf *bp;
		lck_mtx_lock(&b2l_io_lock);
		b2l_io_writers -= (unsigned)write;      /* the one it has just ended */
		while ((bp = b2l_io_next(&write)) == NULL)
			lck_mtx_sleep(&b2l_io_lock, LCK_SLEEP_DEFAULT, (event_t)&b2l_io_list, THREAD_UNINT);
		lck_mtx_unlock(&b2l_io_lock);
		b2l_strategy_now(bp);
	}
}

static void
b2l_io_start(void)
{
	if (!b2l_ufs_transport_queued()) return;
	for (unsigned i = 0; i < B2L_IO_THREADS; i++) {
		thread_t thread;
		if (kernel_thread_start(b2l_io_thread, NULL, &thread) != KERN_SUCCESS) break;
		thread_set_thread_name(thread, "b2l disk");
		thread_deallocate(thread);
		b2l_io_threads++;
	}
	printf("B2L UFS: %u threads for the requests nobody waits for\n", b2l_io_threads);
}

static void
b2l_strategy(struct buf *bp)
{
	if ((buf_flags(bp) & B_ASYNC) && b2l_io_threads) {
		const int write = !(buf_flags(bp) & B_READ);
		int taken = 0;
		lck_mtx_lock(&b2l_io_lock);
		if (b2l_io_list[write].held < B2L_IO_ROOM) {
			b2l_io_list[write].bp[(b2l_io_list[write].first + b2l_io_list[write].held++) % B2L_IO_ROOM] = bp;
			b2l_io_later++;
			taken = 1;
			thread_wakeup_one((event_t)&b2l_io_list);
		} else {
			b2l_io_full++;
		}
		lck_mtx_unlock(&b2l_io_lock);
		if (taken) return;
	}
	b2l_strategy_now(bp);
}

/* For the periodic lines of the log: the transport's counts, then this file's three. */
void
b2l_ufs_disk_perf(uint64_t out[B2L_UFS_DISK_PERF_COUNT])
{
	b2l_ufs_transport_perf(out);
	out[B2L_UFS_PERF_COUNT] = b2l_io_later;
	out[B2L_UFS_PERF_COUNT + 1] = b2l_io_full;
	out[B2L_UFS_PERF_COUNT + 2] = b2l_io_edges;
}

static int
b2l_read(dev_t dev, struct uio *uio, __unused int flags)
{
	struct b2l_ufs_view *v = b2l_view(dev);
	if (!v) return ENXIO;
	if (uio_rw(uio) != UIO_READ) return EROFS;
	if (uio_offset(uio) < 0 || uio_resid(uio) < 0) return EINVAL;
	unsigned char scratch[B2L_UFS_MAX_BLOCK_SIZE];
	int error = 0;
	while (uio_resid(uio) > 0) {
		size_t n = (size_t)uio_resid(uio) > sizeof(scratch) ?
		    sizeof(scratch) : (size_t)uio_resid(uio);
		size_t done = 0;
		error = b2l_view_io(v, (uint64_t)uio_offset(uio), n, 0, scratch, &done);
		/* Preserve completed bytes even if the next physical read failed. */
		if (done) {
			/* No disk mutex across copyout/user faults. */
			int move_error = uiomove((caddr_t)scratch, (int)done, uio);
			if (move_error) { error = move_error; break; }
		}
		if (error || !done) break;
	}
	return error;
}

static int
b2l_write(dev_t dev, struct uio *uio, __unused int flags)
{
	struct b2l_ufs_view *v = b2l_view(dev);
	if (!v) return ENXIO;
	if (!v->writable) return EROFS;
	if (!uio || uio_rw(uio) != UIO_WRITE || uio_offset(uio) < 0 ||
	    uio_resid(uio) < 0) return EINVAL;
	int error = 0;
	if (!b2l_view_pieces(v)) {
		error = b2l_ufs_write_bounds(&b2l_reader, v->base, v->size,
		    (uint64_t)uio_offset(uio), (size_t)uio_resid(uio));
	} else if ((uint64_t)uio_offset(uio) > v->size || (uint64_t)uio_resid(uio) > v->size - (uint64_t)uio_offset(uio)) {
		error = EINVAL;
	}
	if (error || !uio_resid(uio)) return error;
	struct uio *copy = uio_duplicate(uio);
	if (!copy) return ENOMEM;
	unsigned char scratch[B2L_UFS_MAX_BLOCK_SIZE];
	while (uio_resid(uio) > 0) {
		/* uio_update advances one iovec, not an arbitrary writev span. */
		uio_update(uio, 0);
		size_t current = (size_t)uio_curriovlen(uio);
		if (!current) { error = EINVAL; break; }
		size_t n = (size_t)uio_resid(uio) > sizeof(scratch) ? sizeof(scratch) : (size_t)uio_resid(uio);
		if (n > current) n = current;
		size_t done = 0;
		/* copyin and user faults must never run while holding the disk mutex. */
		error = uiomove((caddr_t)scratch, (int)n, copy);
		if (error) break;
		error = b2l_view_io(v, (uint64_t)uio_offset(uio), n, 1, scratch, &done);
		if (done) uio_update(uio, done);
		if (error || !done) break;
	}
	uio_free(copy);
	return error;
}

static int
b2l_ioctl_common(dev_t dev, u_long cmd, caddr_t data, int is_char)
{
	struct b2l_ufs_view *v = b2l_view(dev);
	if (!v) return ENXIO;
	int error = 0;
	/* The no-argument SYNCHRONIZECACHE form legitimately passes NULL. No lock
	 * of this file's: the reads that go on meanwhile do not wait for it. */
	if (cmd == DKIOCSYNCHRONIZE || cmd == DKIOCSYNCHRONIZECACHE) {
		return v->writable ? b2l_ufs_transport_sync() : EROFS;
	}
	if (!data) return EINVAL;
	lck_rw_lock_exclusive(&b2l_ufs_disk_lock);
	switch (cmd) {
	case DKIOCGETBLOCKSIZE:
		*(uint32_t *)data = v->sector_size; break;
	case DKIOCGETPHYSICALBLOCKSIZE:
		/* Minimum native UFS I/O granule, not the NAND erase-page geometry. */
		*(uint32_t *)data = b2l_reader.block_size; break;
	case DKIOCGETBLOCKCOUNT:
		*(uint64_t *)data = v->size / v->sector_size; break;
	case DKIOCSETBLOCKSIZE:
		if (is_char) error = ENODEV;
		else if (*(uint32_t *)data != 512 && *(uint32_t *)data != b2l_reader.block_size)
			error = EINVAL;
		else v->sector_size = *(uint32_t *)data;
		break;
	case DKIOCISWRITABLE:
		*(uint32_t *)data = v->writable ? 1 : 0; break;
	case DKIOCISSOLIDSTATE:
		*(uint32_t *)data = 1; break;
	case DKIOCGETBASE:
		*(uint64_t *)data = v->base; break;
	case DKIOCGETFEATURES:
		*(uint32_t *)data = 0; break;
	/* Until round 139 the answers were 64 KB and one segment, and nothing came of them: the kernel gives up on
	 * the whole list at the first question that has no answer (the size of a segment, below) and keeps its own
	 * 512 KB in 32 pages. Now all are answered, with those same figures. */
	case DKIOCGETMAXBLOCKCOUNTREAD:
		*(uint64_t *)data = B2L_UFS_MAX_IO_BYTES / v->sector_size; break;
	case DKIOCGETMAXBYTECOUNTREAD:
		*(uint64_t *)data = B2L_UFS_MAX_IO_BYTES; break;
	case DKIOCGETMAXSEGMENTCOUNTREAD:
		*(uint64_t *)data = B2L_UFS_MAX_IO_BYTES / PAGE_SIZE; break;
	case DKIOCGETMAXSEGMENTBYTECOUNTREAD:
	case DKIOCGETMAXSEGMENTBYTECOUNTWRITE:
	case DKIOCGETMINSEGMENTALIGNMENTBYTECOUNT:
		*(uint64_t *)data = 0; break;           /* no limit of its own: the memory is copied */
	case DKIOCGETCOMMANDPOOLSIZE:
		*(uint32_t *)data = b2l_ufs_transport_queued() ? B2L_IO_THREADS : 1; break;
	case DKIOCGETMAXBLOCKCOUNTWRITE:
		*(uint64_t *)data = v->writable ? B2L_UFS_MAX_IO_BYTES / v->sector_size : 0; break;
	case DKIOCGETMAXBYTECOUNTWRITE:
		*(uint64_t *)data = v->writable ? B2L_UFS_MAX_IO_BYTES : 0; break;
	case DKIOCGETMAXSEGMENTCOUNTWRITE:
		*(uint64_t *)data = v->writable ? B2L_UFS_MAX_IO_BYTES / PAGE_SIZE : 0; break;
	default:
		/* Unknown controls include all media modification operations. */
		error = ENOTTY; break;
	}
	lck_rw_unlock_exclusive(&b2l_ufs_disk_lock);
	return error;
}

static int
b2l_bioctl(dev_t dev, u_long cmd, caddr_t data, __unused int flags,
    __unused struct proc *p)
{
	return b2l_ioctl_common(dev, cmd, data, 0);
}

static int
b2l_cioctl(dev_t dev, u_long cmd, caddr_t data, __unused int flags,
    __unused struct proc *p)
{
	return b2l_ioctl_common(dev, cmd, data, 1);
}

static const struct bdevsw b2l_bdevsw = {
	.d_open = b2l_open, .d_close = b2l_close, .d_strategy = b2l_strategy,
	.d_ioctl = b2l_bioctl, .d_dump = eno_dump, .d_psize = eno_psize,
	.d_type = D_DISK,
};
static const struct cdevsw b2l_cdevsw = {
	.d_open = b2l_open, .d_close = b2l_close, .d_read = b2l_read,
	.d_write = b2l_write, .d_ioctl = b2l_cioctl, .d_stop = eno_stop,
	.d_reset = eno_reset, .d_ttys = NULL, .d_select = eno_select,
	.d_mmap = eno_mmap, .d_strategy = eno_strat, .d_reserved_1 = eno_getc,
	.d_reserved_2 = eno_putc, .d_type = D_DISK,
};

static int
b2l_publish(unsigned index, uint64_t base, uint64_t size)
{
	struct b2l_ufs_view *v = &b2l_views[index];
	if (index && index == b2l_aux_cache_index) size = b2l_aux_cache_size;
	if (index && index == b2l_root_index) {
		/* The authorized volume: the whole partition, or one of its two roots. */
		base = b2l_reader.writable_base;
		size = b2l_reader.writable_size;
	}
	v->base = base; v->size = size; v->sector_size = 512;
	/* (the HFS root with a system volume beside it is only read: b2l_ufs_system_refused) */
	v->writable = index && ((index == b2l_root_index && !b2l_system.pieces) || b2l_view_pieces(v));
	if (b2l_view_pieces(v)) {
		/* Names iOS's programs can read a disk and a volume from. Their blocks are the containers'. */
		const int volume = index == B2L_SYSTEM_VIEW ? 1 : 2;
		v->sector_size = B2L_DATA_BLOCK;
		v->block_node = devfs_make_node(makedev(b2l_block_major, index), DEVFS_BLOCK,
		    UID_ROOT, GID_OPERATOR, 0600, "disk1s%d", volume);
		v->char_node = devfs_make_node(makedev(b2l_char_major, index), DEVFS_CHAR,
		    UID_ROOT, GID_OPERATOR, 0600, "rdisk1s%d", volume);
	} else if (!index) {
		v->block_node = devfs_make_node(makedev(b2l_block_major, index), DEVFS_BLOCK,
		    UID_ROOT, GID_OPERATOR, 0400, "b2lufs0");
		v->char_node = devfs_make_node(makedev(b2l_char_major, index), DEVFS_CHAR,
		    UID_ROOT, GID_OPERATOR, 0400, "rb2lufs0");
	} else {
		v->block_node = devfs_make_node(makedev(b2l_block_major, index), DEVFS_BLOCK,
		    UID_ROOT, GID_OPERATOR, v->writable ? 0600 : 0400, "b2lufs0p%u", index);
		v->char_node = devfs_make_node(makedev(b2l_char_major, index), DEVFS_CHAR,
		    UID_ROOT, GID_OPERATOR, v->writable ? 0600 : 0400, "rb2lufs0p%u", index);
	}
	if (!v->block_node || !v->char_node) {
		if (v->block_node) devfs_remove(v->block_node);
		if (v->char_node) devfs_remove(v->char_node);
		memset(v, 0, sizeof(*v));
		return ENOMEM;
	}
	v->ready = 1;
	return 0;
}

/*
 * The data volume's disk, when one is described (b2l_data_volume.h). The root's
 * view, until here all of the partition after it, ends then where its volume does.
 */
static void
b2l_probe_data(uint64_t partition, uint64_t size, int slot, const unsigned char *first, const unsigned char *second,
    uint64_t *root_size)
{
	static unsigned char description[B2L_DATA_LEN];         /* (once, at boot: not on its small stack) */
	const uint64_t volume = b2l_root_slot_hfs_bytes(slot ? second : first);
	size_t done = 0;

	if (b2l_ufs_read_view(&b2l_reader, partition, size, B2L_DATA_AT, sizeof(description), 0, description, &done) ||
	    done != sizeof(description)) {
		printf("B2L UFS: data volume's description unreadable\n");
		return;
	}
	const char *why = b2l_data_volume_read(description, first, second, slot, size, &b2l_data);
	if (!why && (!volume || volume > *root_size)) why = "the root's own size is not known";
	if (!why && !b2l_reader.write) why = "nothing is written by this kernel";
	if (!why && b2l_reader.block_size > B2L_DATA_BLOCK) why = "the disk's blocks are larger than its own";
	if (why) {
		if (*why) printf("B2L UFS: data volume not used: %s\n", why);
		memset(&b2l_data, 0, sizeof(b2l_data));
		return;
	}
	*root_size = volume;
	for (unsigned i = 0; i < b2l_data.pieces; i++) {
		b2l_data_reader[i] = b2l_reader;
		b2l_data_reader[i].writable_base = partition + b2l_data.piece[i].offset;
		b2l_data_reader[i].writable_size = b2l_data.piece[i].bytes;
	}
	printf("B2L UFS: data volume: %llu MiB in %u pieces, from %llu MiB of USERDATA\n", b2l_data.bytes >> 20,
	    b2l_data.pieces, b2l_data.piece[0].offset >> 20);
}

/*
 * The system volume's disk, when one is described (round 152), wanted (boot-arg b2l_root_apfs=0 asks for the HFS root)
 * and there: a container's first block says so.
 */
static void
b2l_probe_system(uint64_t partition, uint64_t size, int slot, const unsigned char *first, const unsigned char *second)
{
	static unsigned char block[B2L_DATA_LEN];
	size_t done = 0;
	int wanted = 1;

	(void)PE_parse_boot_argn("b2l_root_apfs", &wanted, sizeof(wanted));
	if (b2l_ufs_read_view(&b2l_reader, partition, size, B2L_SYSTEM_AT, sizeof(block), 0, block, &done) ||
	    done != sizeof(block)) {
		printf("B2L UFS: system volume's description unreadable\n");
		return;
	}
	const char *why = b2l_system_volume_read(block, first, second, slot, size, &b2l_data, &b2l_system);
	if (!why && !wanted) why = "b2l_root_apfs=0";
	if (!why && !b2l_reader.write) why = "nothing is written by this kernel";
	if (!why && b2l_reader.block_size > B2L_DATA_BLOCK) why = "the disk's blocks are larger than its own";
	if (!why && (b2l_ufs_read_view(&b2l_reader, partition, size, b2l_system.piece[0].offset, sizeof(block), 0, block, &done) ||
	    done != sizeof(block) || memcmp(block + 32, "NXSB", 4) != 0)) why = "no container in its place";
	if (why) {
		if (*why) printf("B2L UFS: system volume not used, the HFS root starts: %s\n", why);
		memset(&b2l_system, 0, sizeof(b2l_system));
		return;
	}
	for (unsigned i = 0; i < b2l_system.pieces; i++) {
		b2l_system_reader[i] = b2l_reader;
		b2l_system_reader[i].writable_base = partition + b2l_system.piece[i].offset;
		b2l_system_reader[i].writable_size = b2l_system.piece[i].bytes;
	}
	printf("B2L UFS: system volume: %llu MiB in %u pieces, from %llu MiB of USERDATA; the HFS root is only read\n",
	    b2l_system.bytes >> 20, b2l_system.pieces, b2l_system.piece[0].offset >> 20);
}

/* Narrows USERDATA to one of its two roots (b2l_root_slot.h); unreadable or
 * absent selectors leave the whole partition. */
static void
b2l_select_root_slot(uint64_t *base, uint64_t *size)
{
	unsigned char selector[B2L_ROOT_SLOT_LEN], first[512], second[512];
	uint64_t offset, bytes;
	size_t done = 0;
	if (*size <= B2L_ROOT_SLOT_SECOND + 1024 + sizeof(second)) return;
	if (b2l_ufs_read_view(&b2l_reader, *base, *size, B2L_ROOT_SLOT_SELECTOR,
	    sizeof(selector), 0, selector, &done) || done != sizeof(selector) ||
	    b2l_root_slot_selector(selector) < 0) return;
	if (b2l_ufs_read_view(&b2l_reader, *base, *size, 1024, sizeof(first), 0, first, &done) ||
	    done != sizeof(first) ||
	    b2l_ufs_read_view(&b2l_reader, *base, *size, B2L_ROOT_SLOT_SECOND + 1024,
	    sizeof(second), 0, second, &done) || done != sizeof(second)) {
		printf("B2L UFS: root slot selector found, volume headers unreadable; one root kept\n");
		return;
	}
	int wanted = b2l_root_slot_selector(selector);
	int slot = b2l_root_slot_view(selector, first, second, *size, &offset, &bytes);
	printf("B2L UFS: two roots in USERDATA: slot %d asked, slot %d used (offset=%llu GiB)%s\n",
	    wanted, slot, offset >> 30, slot < 0 ? ": the first volume reaches the selector" :
	    slot != wanted ? ": no HFS volume in the second slot" : "");
	if (slot >= 0) {
		b2l_probe_data(*base, *size, slot, first, second, &bytes);
		b2l_probe_system(*base, *size, slot, first, second);
	}
	*base += offset;
	*size = bytes;
}

static void
b2l_probe_selected(void)
{
	const struct b2l_gpt_partition *selected = NULL;
	unsigned matches = 0;
	int container = 0;
	b2l_root_index = 0;
	b2l_reader.writable_base = b2l_reader.writable_size = 0;
	memset(&b2l_data, 0, sizeof(b2l_data));
	memset(&b2l_system, 0, sizeof(b2l_system));
	char root_arg[64] = { 0 };
	(void)PE_parse_boot_argn("rd", root_arg, sizeof(root_arg));
	root_arg[sizeof(root_arg) - 1] = '\0';
	const int userdata = !strcmp(root_arg, "b2l-userdata");
	const char *root_label = userdata ? "USERDATA" : "SYSTEM";
	/* USERDATA is explicit and never falls back to SYSTEM or super. */
	for (unsigned pass = 0; pass < (userdata ? 1U : 2U) && !matches; pass++) {
		for (unsigned i = 0; i < b2l_partitions.partition_count; i++) {
			const struct b2l_gpt_partition *p = &b2l_partitions.partitions[i];
			if (b2l_gpt_label_equal(p->name, userdata ? "userdata" : (pass ? "super" : "SYSTEM"))) {
				selected = p; matches++;
			}
		}
	}
	if (matches != 1) {
		printf("B2L UFS: %s%s probe unavailable (matches=%u)\n",
		    root_label, userdata ? "" : "/super", matches);
		return;
	}
	unsigned char signature[4096];
	size_t done = 0;
	uint64_t base = selected->first_lba * b2l_reader.block_size;
	uint64_t size = selected->block_count * b2l_reader.block_size;
	if (userdata) b2l_select_root_slot(&base, &size);
	int error = b2l_ufs_read_view(&b2l_reader, base, size, 0,
	    sizeof(signature), 0, signature, &done);
	if (error || done != sizeof(signature)) {
		printf("B2L UFS: partition probe read failed error=%d\n", error ? error : EIO);
		return;
	}
	const char *kind = "unrecognized";
	if (signature[1024] == 'H' && (signature[1025] == '+' || signature[1025] == 'X')) {
		kind = "HFS+/HFSX";
		const unsigned char *vh = signature + 1024;
		unsigned version = (unsigned)vh[2] << 8 | vh[3];
		uint32_t block_size = (uint32_t)vh[40] << 24 | (uint32_t)vh[41] << 16 |
		    (uint32_t)vh[42] << 8 | vh[43];
		uint32_t blocks = (uint32_t)vh[44] << 24 | (uint32_t)vh[45] << 16 |
		    (uint32_t)vh[46] << 8 | vh[47];
		uint32_t free_blocks = (uint32_t)vh[48] << 24 | (uint32_t)vh[49] << 16 |
		    (uint32_t)vh[50] << 8 | vh[51];
		if (((vh[1] == '+' && version == 4) || (vh[1] == 'X' && version == 5)) &&
		    block_size >= 512 && !(block_size & (block_size - 1)) && blocks >= 2 &&
		    blocks <= size / block_size && free_blocks <= blocks && b2l_reader.write) {
			b2l_root_index = selected->index;
			b2l_reader.writable_base = base;
			b2l_reader.writable_size = size;
		} else {
			printf("B2L UFS: HFS %s write authorization denied: invalid volume geometry\n", root_label);
		}
	} else if (signature[1080] == 0x53 && signature[1081] == 0xef) kind = "ext4-family";
	else {
		unsigned char magic[4];
		error = b2l_ufs_read_view(&b2l_reader, base, size, 4096, 4, 0, magic, &done);
		if (!error && done == 4 && magic[0] == 0x67 && magic[1] == 0x44 &&
		    magic[2] == 0x6c && magic[3] == 0x61) {
			kind = "Android LP geometry";
			container = 1;
		}
	}
	printf("B2L UFS: GPT %s p%u first=%llu blocks=%llu %s signature=%s %s\n",
	    selected->name, selected->index, selected->first_lba, selected->block_count,
	    container ? "container" : "partition", kind,
	    b2l_root_index ? (userdata ? "USERDATA read-write authorized" : "SYSTEM read-write authorized") : "read-only");
}

int
b2l_ufs_root_device(dev_t *dev)
{
	if (!dev) return EINVAL;
	int error = ENXIO;
	lck_rw_lock_shared(&b2l_ufs_disk_lock);
	if (b2l_block_major >= 0 && b2l_views[B2L_SYSTEM_VIEW].ready && !b2l_system_no) {
		*dev = makedev(b2l_block_major, B2L_SYSTEM_VIEW);
		error = 0;
	} else if (b2l_block_major >= 0 && b2l_root_index &&
	    b2l_views[b2l_root_index].ready && b2l_views[b2l_root_index].writable) {
		*dev = makedev(b2l_block_major, b2l_root_index);
		error = 0;
	}
	lck_rw_unlock_shared(&b2l_ufs_disk_lock);
	return error;
}

int
b2l_ufs_is_system(dev_t dev)
{
	return b2l_views[B2L_SYSTEM_VIEW].ready && !b2l_system_no && major(dev) == b2l_block_major &&
	       (unsigned)minor(dev) == B2L_SYSTEM_VIEW;
}

/* From apfs_mountroot: XNU asks for the root's disk again after a mount that failed, and finds the HFS one. */
void
b2l_ufs_system_refused(int error)
{
	lck_rw_lock_exclusive(&b2l_ufs_disk_lock);
	b2l_system_no = 1;
	b2l_views[B2L_SYSTEM_VIEW].writable = 0;
	if (b2l_root_index && b2l_views[b2l_root_index].ready) b2l_views[b2l_root_index].writable = 1;
	lck_rw_unlock_exclusive(&b2l_ufs_disk_lock);
	printf("B2L UFS: the system volume does not mount (error=%d): the HFS root starts instead\n", error);
}

void
b2l_ufs_root_name(dev_t dev, char *name, unsigned long size)
{
	if ((unsigned)minor(dev) == B2L_SYSTEM_VIEW) snprintf(name, size, "disk1s1");
	else snprintf(name, size, "b2lufs0p%u", (unsigned)minor(dev));
}

int
b2l_ufs_system_in_data(unsigned n, uint64_t *at, uint64_t *bytes)
{
	uint64_t before = 0;

	if (!b2l_views[B2L_SYSTEM_VIEW].ready || b2l_system_no || n >= b2l_system.pieces) return 0;
	const struct b2l_data_piece *p = &b2l_system.piece[n];
	for (unsigned i = 0; i < b2l_data.pieces; i++) {
		const struct b2l_data_piece *q = &b2l_data.piece[i];
		if (p->offset >= q->offset && p->offset - q->offset < q->bytes) {
			*at = before + (p->offset - q->offset);
			*bytes = p->bytes;
			return 1;
		}
		before += q->bytes;
	}
	return 0;
}

/* The whole flash (/dev/b2lufs0): its size, its block, its device. */
int
b2l_ufs_flash(uint64_t *bytes, uint32_t *block, dev_t *dev)
{
	const struct b2l_ufs_view *v = &b2l_views[0];

	if (!v->ready) return 0;
	*bytes = v->size;
	*block = b2l_reader.block_size;
	*dev = makedev(b2l_block_major, 0);
	return 1;
}

/* Whether there is a disk for iOS's data (/dev/disk1s2), and how large. */
int
b2l_ufs_data_disk(uint64_t *bytes)
{
	const struct b2l_ufs_view *v = &b2l_views[B2L_DATA_VIEW];

	if (bytes) *bytes = v->ready ? v->size : 0;
	return v->ready;
}

/* The auxiliary logger has its own exact tail view. It never changes the BSD
 * root/whole-disk write authorization or exposes a writable raw-tail node. */
static struct b2l_ufs_reader b2l_aux_log_reader;
static int b2l_aux_log_read(void *context,uint64_t off,void*out,size_t count)
{
 struct b2l_ufs_reader*r=context;size_t done=0;
 if(off>r->writable_size||count>r->writable_size-off)return EINVAL;
 int error=b2l_io(r,r->writable_base,r->writable_size,off,count,0,out,&done);
 return error?error:(done==count?0:EIO);
}
static int b2l_aux_log_write(void *context,uint64_t off,const void*in,size_t count)
{
 struct b2l_ufs_reader*r=context;size_t done=0;
 /* (in is only read) */
 int error=b2l_io(r,r->writable_base,r->writable_size,off,count,1,__DECONST(void *,in),&done);
 return error?error:(done==count?0:EIO);
}
static int b2l_aux_log_sync(void *context __unused){return b2l_ufs_transport_sync();}
/* Round 114: the same region from a panic, without locks: whole device blocks inside it and nothing else. */
static int b2l_aux_log_panic_write(void *context,uint64_t off,const void*in,size_t count)
{
 const struct b2l_ufs_reader*r=context;
 if(!r->block_size||!r->write||!count||off>r->writable_size||count>r->writable_size-off||
    (r->writable_base+off)%r->block_size||count%r->block_size)return EINVAL;
 return b2l_ufs_transport_panic_write((r->writable_base+off)/r->block_size,(uint32_t)(count/r->block_size),in);
}
static int b2l_aux_log_panic_sync(void *context __unused){return b2l_ufs_transport_panic_sync();}
static void b2l_start_system_log(void)
{
 int enabled=0;
 if(!PE_parse_boot_argn("b2l_system_log",&enabled,sizeof(enabled))||enabled!=1)return;
 struct b2l_ufs_aux_layout layout;uint64_t capacity;unsigned char first[512],last[512];size_t done=0;
 int error=b2l_ufs_capacity(&b2l_reader,&capacity);
 if(!error)error=b2l_ufs_aux_layout(&b2l_partitions,b2l_root_index,b2l_reader.block_size,capacity,&layout);
 if(!error){
  lck_rw_lock_exclusive(&b2l_ufs_disk_lock);
  error=b2l_ufs_read_view(&b2l_reader,layout.partition_base,layout.hfs_size,1024,sizeof(first),0,first,&done);
  if(!error&&done!=sizeof(first))error=EIO;
  if(!error)error=b2l_ufs_read_view(&b2l_reader,layout.partition_base,layout.hfs_size,layout.hfs_size-1024,sizeof(last),0,last,&done);
  if(!error&&done!=sizeof(last))error=EIO;
  lck_rw_unlock_exclusive(&b2l_ufs_disk_lock);
 }
 if(!error)error=b2l_ufs_aux_hfs(first,last,layout.hfs_size);
 if(error){printf("B2L LOG: SYSTEM auxiliary layout rejected error=%d\n",error);return;}
 b2l_aux_log_reader=b2l_reader;
 b2l_aux_log_reader.writable_base=layout.log_base;
 b2l_aux_log_reader.writable_size=layout.log_size;
 const struct b2l_log_sink sink={b2l_aux_log_read,b2l_aux_log_write,b2l_aux_log_sync,&b2l_aux_log_reader,layout.log_size};
 error=b2l_log_start(&sink);
 if(error)printf("B2L LOG: provisioned region rejected error=%d\n",error);
 else {
  const struct b2l_log_sink panic_sink={b2l_aux_log_read,b2l_aux_log_panic_write,b2l_aux_log_panic_sync,&b2l_aux_log_reader,layout.log_size};
  b2l_log_set_panic_sink(&panic_sink);
  b2l_aux_cache_index=layout.index;b2l_aux_cache_size=layout.hfs_size;
  printf("B2L LOG: SYSTEM p%u persistent console enabled; HFS cache bytes=%llu; log bytes=%llu\n",layout.index,layout.hfs_size,layout.log_size);
 }
}

/* Private cache writer: only the validated, fully allocated data fork of the
 * provisioned cache file. SYSTEM BSD devices stay read-only. */
static struct b2l_ufs_reader b2l_cache_reader;
static struct b2l_hfs b2l_cache_hfs;
static struct b2l_cache_fork b2l_cache_fork;
static void b2l_start_native_cache(void)
{
 int enabled=0;if(!PE_parse_boot_argn("b2l_native_cache",&enabled,sizeof(enabled))||enabled!=1)return;
 struct b2l_ufs_aux_layout layout;uint64_t capacity;int error=b2l_ufs_capacity(&b2l_reader,&capacity);
 if(!error)error=b2l_ufs_aux_layout(&b2l_partitions,b2l_root_index,b2l_reader.block_size,capacity,&layout);
 if(error)return;
 b2l_cache_reader=b2l_reader;b2l_cache_reader.writable_base=layout.partition_base;b2l_cache_reader.writable_size=layout.hfs_size;
 struct b2l_io disk={b2l_aux_log_read,b2l_aux_log_write,b2l_aux_log_sync,&b2l_cache_reader,layout.hfs_size},sink;
 struct b2l_hfs_file file;
 error=b2l_hfs_open(&b2l_cache_hfs,&disk);
 if(!error&&b2l_cache_hfs.bytes!=layout.hfs_size)error=EINVAL;
 if(!error)error=b2l_hfs_find(&b2l_cache_hfs,"b2l-cache.bin",&file);
 if(!error)error=b2l_hfs_cache_view(&b2l_cache_hfs,&file,&b2l_cache_fork,&sink);
 uint8_t vh[512],id[12];size_t done=0;
 if(!error){lck_rw_lock_exclusive(&b2l_ufs_disk_lock);
  error=b2l_ufs_read_view(&b2l_reader,b2l_reader.writable_base,b2l_reader.writable_size,1024,sizeof(vh),0,vh,&done);
  lck_rw_unlock_exclusive(&b2l_ufs_disk_lock);if(!error&&done!=sizeof(vh))error=EIO;
 }
 if(error){printf("B2L NCACHE: provisioned file unavailable error=%d; emulation retained\n",error);return;}
 memcpy(id,vh+104,8);memcpy(id+8,vh+16,4);
 b2l_native_cache_storage(&sink,id);
 printf("B2L NCACHE: bounded SYSTEM file storage ready (%llu MiB); log tail unchanged\n",file.data.size/(1024*1024));
}

void
b2l_ufs_disk_init(void)
{
	struct b2l_ufs_geometry geometry;
	int error = b2l_ufs_transport_init(&geometry);
	if (error) {
		printf("B2L UFS: transport unavailable error=%d; root search unchanged\n", error);
		return;
	}
	b2l_reader.block_count = geometry.block_count;
	b2l_reader.block_size = geometry.block_size;
	b2l_reader.read = b2l_ufs_transport_read;
	b2l_reader.scratch = b2l_read_scratch;
#if B2L_DIAGNOSTIC_READ_ONLY
	b2l_reader.write = NULL;
#else
	b2l_reader.write = b2l_ufs_transport_write;
#endif
	uint64_t capacity;
	if ((error = b2l_ufs_capacity(&b2l_reader, &capacity))) {
		printf("B2L UFS: invalid geometry error=%d\n", error); return;
	}
	printf("B2L UFS: geometry blocks=%llu block-size=%u; read-only\n",
	    geometry.block_count, geometry.block_size);
	b2l_block_major = bdevsw_add(-1, &b2l_bdevsw);
	if (b2l_block_major < 0) {
		printf("B2L UFS: no block device slot\n"); return;
	}
	b2l_char_major = cdevsw_add_with_bdev(-1, &b2l_cdevsw, b2l_block_major);
	if (b2l_char_major < 0) {
		bdevsw_remove(b2l_block_major, &b2l_bdevsw);
		printf("B2L UFS: no character device slot\n"); return;
	}
	if ((error = b2l_publish(0, 0, capacity))) {
		cdevsw_remove(b2l_char_major, &b2l_cdevsw);
		bdevsw_remove(b2l_block_major, &b2l_bdevsw);
		printf("B2L UFS: device node failed error=%d\n", error); return;
	}
	printf("B2L UFS: /dev/b2lufs0 and /dev/rb2lufs0 ready (read-only)\n");
	lck_rw_lock_exclusive(&b2l_ufs_disk_lock);
	error = b2l_gpt_read(&b2l_reader, &b2l_partitions);
	lck_rw_unlock_exclusive(&b2l_ufs_disk_lock);
	if (error) {
		printf("B2L UFS: GPT validation failed error=%d; no partition nodes\n", error);
		return;
	}
	printf("B2L UFS: primary+backup GPT CRC verified entries=%u partitions=%u\n",
	    b2l_partitions.entry_count, b2l_partitions.partition_count);
	lck_rw_lock_exclusive(&b2l_ufs_disk_lock);
	b2l_probe_selected();
	lck_rw_unlock_exclusive(&b2l_ufs_disk_lock);
	b2l_io_start();
	b2l_start_system_log();
	b2l_start_native_cache();
	for (unsigned i = 0; i < b2l_partitions.partition_count; i++) {
		const struct b2l_gpt_partition *p = &b2l_partitions.partitions[i];
		error = b2l_publish(p->index, p->first_lba * geometry.block_size,
		    p->block_count * geometry.block_size);
		if (error) printf("B2L UFS: partition node p%u failed error=%d\n", p->index, error);
	}
	if (b2l_root_index && b2l_data.pieces && (error = b2l_publish(B2L_DATA_VIEW, 0, b2l_data.bytes))) {
		printf("B2L UFS: data volume node failed error=%d\n", error);
	}
	if (b2l_root_index && b2l_system.pieces && (error = b2l_publish(B2L_SYSTEM_VIEW, 0, b2l_system.bytes))) {
		printf("B2L UFS: system volume node failed error=%d\n", error);
		b2l_ufs_system_refused(error);
	}
	printf("B2L UFS: native BSD devices ready; only the selected validated root can be written\n");
}

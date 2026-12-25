/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef B2L_UFS_TRANSPORT_H
#define B2L_UFS_TRANSPORT_H
#ifdef KERNEL
#include <sys/types.h>
#else
#include <stdint.h>
#endif
/* One request of the adapter's; the transport cuts it into commands. */
#define B2L_UFS_MAX_TRANSFER_BYTES 524288U
struct b2l_ufs_geometry {
    uint64_t block_count;
    uint32_t block_size;
    uint32_t lun;
};
/* Native device LBAs, not BSD 512-byte sectors. These kernel-internal APIs
 * are not raw device nodes. The BSD adapter must enforce the validated SYSTEM
 * extent before every write; no whole-LU or other-partition writes are allowed. */
int b2l_ufs_transport_init(struct b2l_ufs_geometry *out);
int b2l_ufs_transport_read(uint64_t lba, uint32_t blocks, void *out);
/* Round 140: a write that has succeeded is in the device, perhaps only in its cache. It is on the flash after the next
 * b2l_ufs_transport_sync, or by itself about half a second later (b2l_ufs_queue.h). */
int b2l_ufs_transport_write(uint64_t lba, uint32_t blocks, const void *in);
int b2l_ufs_transport_sync(void);
/* More than one command at a time: requests may come from several threads at once and be told apart. */
int b2l_ufs_transport_queued(void);
enum {
    B2L_UFS_PERF_READS, B2L_UFS_PERF_READ_BYTES, B2L_UFS_PERF_READ_TICKS,
    B2L_UFS_PERF_WRITES, B2L_UFS_PERF_WRITE_BYTES, B2L_UFS_PERF_WRITE_TICKS,
    B2L_UFS_PERF_FLUSHES, B2L_UFS_PERF_FLUSH_TICKS, B2L_UFS_PERF_FLUSHES_SPARED,
    B2L_UFS_PERF_SLOT_WAITS, B2L_UFS_PERF_SLOT_WAIT_TICKS,
    B2L_UFS_PERF_IRQS, B2L_UFS_PERF_MISSED, B2L_UFS_PERF_ERRORS,
    B2L_UFS_PERF_READ_MAX, B2L_UFS_PERF_WRITE_MAX, B2L_UFS_PERF_FLUSH_MAX, B2L_UFS_PERF_DEPTH_MAX,
    B2L_UFS_PERF_COUNT
};
void b2l_ufs_transport_perf(uint64_t out[B2L_UFS_PERF_COUNT]);
/* Round 151: the disk's link asleep when nothing was asked of it for a while (b2l_ufs_link.h). b2l_ufs_transport_rest tries
 * it, and puts it in force for the rest of the boot when the disk reads the same after every try; else an errno. */
enum { B2L_UFS_REST_TIMES, B2L_UFS_REST_TICKS, B2L_UFS_REST_WAKE_TICKS, B2L_UFS_REST_WAKE_MOST, B2L_UFS_REST_COUNT };
int b2l_ufs_transport_rest(void);
void b2l_ufs_transport_rested(uint64_t out[B2L_UFS_REST_COUNT]);
/* From a panic only: no lock, no print, polled. The first call closes the transport to every other thread for good.
 * The caller enforces the log region's bounds. A write is durable only after b2l_ufs_transport_panic_sync. */
int b2l_ufs_transport_panic_write(uint64_t lba, uint32_t blocks, const void *in);
int b2l_ufs_transport_panic_sync(void);
#endif

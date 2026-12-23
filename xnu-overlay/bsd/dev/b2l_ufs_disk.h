/* SPDX-License-Identifier: MIT */
#ifndef B2L_UFS_DISK_H
#define B2L_UFS_DISK_H
#include <sys/types.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Called once after BSD pseudo devices and before root discovery. */
void b2l_ufs_disk_init(void);
/* Only the selected unique HFS SYSTEM/USERDATA node can become a native root. */
int b2l_ufs_root_device(dev_t *dev);
/* Round 142: the disk of iOS's data volume (b2l_data_volume.h) is there; *bytes, if asked, its size. */
int b2l_ufs_data_disk(uint64_t *bytes);
/* B2L UFS PERF, from the log's own thread: b2l_ufs_transport.h's counts, then the requests handed to a thread, those
 * that found the list full, and those that began or ended inside a block. */
#define B2L_UFS_DISK_PERF_COUNT 21
void b2l_ufs_disk_perf(uint64_t out[B2L_UFS_DISK_PERF_COUNT]);
#ifdef __cplusplus
}
#endif
#endif

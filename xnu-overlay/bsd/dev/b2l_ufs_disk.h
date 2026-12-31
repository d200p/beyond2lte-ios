/* SPDX-License-Identifier: MIT */
#ifndef B2L_UFS_DISK_H
#define B2L_UFS_DISK_H
#include <sys/types.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Called once after BSD pseudo devices and before root discovery. */
void b2l_ufs_disk_init(void);
/* Only the selected unique HFS SYSTEM/USERDATA node, or the system volume described beside it, can become a native root. */
int b2l_ufs_root_device(dev_t *dev);
/* Round 177: the whole flash, as the registry's disk0 says it (iokit/Kernel/arm/B2LStorage.cpp). 0: there is none. */
int b2l_ufs_flash(uint64_t *bytes, uint32_t *block, dev_t *dev);
/* Round 142: the disk of iOS's data volume (b2l_data_volume.h) is there; *bytes, if asked, its size. */
int b2l_ufs_data_disk(uint64_t *bytes);
/* Round 152: is this the disk of a system volume on APFS (/dev/disk1s1)? And: its volume does not mount, the HFS+ root
 * is the one to start (the next b2l_ufs_root_device says it). */
int b2l_ufs_is_system(dev_t dev);
void b2l_ufs_system_refused(int error);
/* The name under /dev of a disk b2l_ufs_root_device gave. */
void b2l_ufs_root_name(dev_t dev, char *name, unsigned long size);
/* The n-th piece of the system volume's place, in bytes of the data volume's disk; 0 after the last. */
int b2l_ufs_system_in_data(unsigned n, uint64_t *at, uint64_t *bytes);
/* B2L UFS PERF, from the log's own thread: b2l_ufs_transport.h's counts, then the requests handed to a thread, those
 * that found the list full, and those that began or ended inside a block. */
#define B2L_UFS_DISK_PERF_COUNT 21
void b2l_ufs_disk_perf(uint64_t out[B2L_UFS_DISK_PERF_COUNT]);
#ifdef __cplusplus
}
#endif
#endif

/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef B2L_ROOT_FS_H
#define B2L_ROOT_FS_H
/*
 * The file systems this port's root may be on: HFS+, as it always was, and since round 152 APFS (bsd/dev/
 * b2l_data_volume.h). The kernel puts its own files (libraries, launchd's jobs, caches) on these and on no other.
 */
#define b2l_root_fs(mount) \
	(!strcmp(vfs_statfs(mount)->f_fstypename, "hfs") || !strcmp(vfs_statfs(mount)->f_fstypename, "apfs"))
#endif

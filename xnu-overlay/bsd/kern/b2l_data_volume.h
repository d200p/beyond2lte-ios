/* SPDX-License-Identifier: MIT */
#ifndef B2L_KERN_DATA_VOLUME_H
#define B2L_KERN_DATA_VOLUME_H
#include <sys/types.h>
#include <sys/mount.h>
#include <sys/vnode.h>
/* Round 142: the APFS volume of /private/var, mounted before launchd is loaded. */
void b2l_data_volume_mount(void);
/* On the root, or on the volume mounted over its /private/var. */
bool b2l_on_system_volumes(vnode_t vp);
#endif

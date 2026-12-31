/* SPDX-License-Identifier: BSD-2-Clause
 * tests/mfc/driver_test.c: the kernel's names as bsd/dev/b2l_mfc.c and b2l_mfc_dec.c use them, made up. Included before
 * each of the two by tests/test_mfc_driver.py, which leaves the kernel's own headers out of the copies it compiles. */
#ifndef FAKEKERNEL_H
#define FAKEKERNEL_H
/* the host's own headers first: after this its names are replaced */
#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define dev_t k_dev_t
#define caddr_t k_caddr_t
#define u_long k_u_long
#define proc k_proc
#define crc32 k_crc32
#define vnode_t k_vnode_t
#define user_addr_t k_user_addr_t
#define vm_offset_t k_vm_offset_t
#define vm_size_t k_vm_size_t
#define vfs_context_t k_vfs_context_t
#define kauth_cred_t k_kauth_cred_t
#define mach_absolute_time k_now
#undef bzero
#define bzero(p, n) host_zero((p), (n))
#undef makedev
#define makedev(a, b) (((a) << 8) | (b))
#undef minor
#define minor(d) ((d) & 255)
#undef __unused
#define __unused __attribute__((unused))
#undef round_page
#define round_page(x) (((x) + 16383ull) & ~16383ull)
#define __builtin_arm_dsb(x) ((void)0)
#define __builtin_arm_rsr64(name) (0x40000ull)          /* CTR_EL0: lines of 64 bytes */

typedef int k_dev_t; typedef char *k_caddr_t; typedef unsigned long k_u_long;
typedef uint64_t user_addr_t;
typedef uintptr_t vm_offset_t, vm_size_t;
typedef void *vfs_context_t; typedef struct k_vnode *vnode_t; typedef void *kauth_cred_t;
struct k_proc;

void b2l_diag_record(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
int PE_parse_boot_argn(const char *name, void *value, int size);

/* clocks */
#define NSEC_PER_MSEC 1000000ull
uint64_t mach_absolute_time(void);
void clock_interval_to_deadline(uint32_t interval, uint32_t scale, uint64_t *deadline);
void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns);

/* memory and locks */
#define Z_WAITOK 0
#define Z_ZERO 1
void *kalloc_data(size_t bytes, int flags);
void kfree_data(void *p, size_t bytes);
#define LCK_GRP_DECLARE(v, name) int v __attribute__((unused))
#define LCK_MTX_DECLARE(v, group) int v
void lck_mtx_lock(int *lock);
void lck_mtx_unlock(int *lock);
bool lck_mtx_try_lock(int *lock);
int copyin(user_addr_t from, void *to, size_t bytes);
int copyout(const void *from, user_addr_t to, size_t bytes);
uint32_t k_crc32(uint32_t crc, const void *p, size_t bytes);

/* devices */
typedef int open_close_fcn_t(dev_t, int, int, struct proc *);
typedef int ioctl_fcn_t(dev_t, u_long, caddr_t, int, struct proc *);
struct cdevsw {
	open_close_fcn_t *d_open, *d_close; void *d_read, *d_write; ioctl_fcn_t *d_ioctl;
	void *d_stop, *d_reset, *d_ttys, *d_select, *d_mmap, *d_strategy, *d_reserved_1, *d_reserved_2; int d_type;
};
#define eno_rdwrt NULL
#define eno_stop NULL
#define eno_reset NULL
#define eno_select NULL
#define eno_mmap NULL
#define eno_strat NULL
#define eno_getc NULL
#define eno_putc NULL
int cdevsw_add(int major, const struct cdevsw *table);
#define DEVFS_CHAR 1
#define UID_ROOT 0
#define GID_WHEEL 0
void *devfs_make_node(dev_t dev, int type, int uid, int gid, int mode, const char *fmt, ...);
void proc_selfname(char *name, int bytes);

/* the one file */
#define NULLVP ((vnode_t)0)
#undef FREAD
#undef FWRITE
#undef O_CREAT
#define FREAD 1
#define FWRITE 2
#define O_CREAT 0x200
#define VNODE_LOOKUP_NOFOLLOW 1
#define IO_SYNC 4
enum uio_rw { UIO_READ, UIO_WRITE };
#define UIO_SYSSPACE 2
vfs_context_t vfs_context_kernel(void);
#define vfs_context_ucred(c) ((kauth_cred_t)(c))
#define vfs_context_proc(c) ((struct proc *)(c))
int vnode_open(const char *path, int fmode, int cmode, int flags, vnode_t *vpp, vfs_context_t ctx);
int vnode_close(vnode_t vp, int flags, vfs_context_t ctx);
int vnode_isreg(vnode_t vp);
int vn_rdwr(enum uio_rw rw, vnode_t vp, caddr_t base, int len, long long offset, int seg, int ioflg, kauth_cred_t cred, int *resid, struct proc *p);
#undef F_FULLFSYNC
#define F_FULLFSYNC 51
int VNOP_IOCTL(vnode_t vp, u_long command, caddr_t data, int fflag, vfs_context_t ctx);
extern char version[];
extern uint64_t max_mem;

/* the hardware, put in the place of the drivers' own accesses by tests/test_mfc_driver.py */
uint32_t host_rd(volatile uint8_t *block, uint32_t reg);
void host_wr(volatile uint8_t *block, uint32_t reg, uint32_t value);
void host_line_out(uintptr_t at);
void host_zero(void *at, size_t bytes);
uint64_t host_monitor(uint64_t function, uint64_t first, uint64_t second, uint64_t third);
#endif

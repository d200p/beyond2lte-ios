#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""scripts/mesa/b2l-drm/b2l_drm.c, round 124: buffer objects stay mapped until they are closed, an unmap finds its own
by address, and one closed while the GPU works is closed when it is done. The real functions, against a kernel that
keeps count."""
import os, pathlib, re, shutil, subprocess, tempfile

root = pathlib.Path(__file__).resolve().parents[1]
source = (root / 'scripts/mesa/b2l-drm/b2l_drm.c').read_text(encoding='utf-8')


def function(name):
    """The definition of `name`, from its return type to its closing brace."""
    at = re.search(r'^(?:static )?[\w \*]+\n' + name + r'\([^;{]*\)\n\{', source, re.M)
    return source[at.start():source.index('\n}\n', at.start()) + 3]


bo = source[source.index('struct bo {'):source.index('/* Fds standing for')]
body = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>
/* the system's own names, whatever the headers above declared */
#define pthread_mutex_t fake_mutex_t
#define pthread_mutex_lock fake_lock
#define pthread_mutex_unlock fake_unlock
#define mmap fake_mmap
#define munmap fake_munmap
#define kern_return_t fake_return_t
#define mach_vm_address_t fake_address_t
#define mach_vm_size_t fake_size_t
#undef errno
#define B2L_MALI_MAX_BOS 4096
#define KERN_SUCCESS 0
#define MACH_PORT_NULL 0
#define MAP_FAILED ((void *)-1)
#define PANFROST_BO_HEAP 2
#define MAP_OPTIONS 0x401u
#define B2L_MALI_BO_MEMORY(h) (0x10000u + (h))
#define EINVAL 22
#define ENOMEM 12
enum { kB2LMaliBoFree = 1, kB2LMaliBoCreate };
typedef int kern_return_t;
typedef uint64_t mach_vm_address_t, mach_vm_size_t;
typedef int pthread_mutex_t;
static int errno_;
#define errno errno_
static int fail(int e) { errno = e; return -1; }
static int locked;
static void pthread_mutex_lock(int *l) { assert(!locked); (void)l; locked = 1; }
static void pthread_mutex_unlock(int *l) { assert(locked); (void)l; locked = 0; }
static int mach_task_self(void) { return 1; }
static int ours(int fd) { return fd == 7; }
static void b2l_drm_note(const char *f, ...) { (void)f; }
static void *mmap(void *a, size_t n, int p, int f, int fd, int64_t o)
{ (void)a; (void)n; (void)p; (void)f; (void)fd; (void)o; return MAP_FAILED; }
static int system_unmaps;
static int munmap(void *a, size_t n) { (void)a; (void)n; system_unmaps++; return 0; }
typedef int64_t off_t_;
#define off_t off_t_
/* the kernel: addresses far apart, some in the same list of the hash */
static int kernel_maps, kernel_unmaps, kernel_frees; static uint32_t freed[8192];
static uint64_t kernel_done(void);
static void (*unlocked)(void);          /* another thread, while the kernel is asked without the lock */
static int IOConnectMapMemory64(int c, uint32_t type, int task, mach_vm_address_t *a, mach_vm_size_t *n, uint32_t o)
{ (void)c; (void)task; (void)o; kernel_maps++;
  *a = 0x100000000ull + (uint64_t)(type - 0x10000u) * 0x1000000ull * 4 + ((type & 3) << 14); *n = 1u << 20; return 0; }
static int IOConnectUnmapMemory64(int c, uint32_t type, int task, mach_vm_address_t a)
{ (void)c; (void)type; (void)task; (void)a; kernel_unmaps++; return 0; }
static int IOConnectCallMethod(int c, int sel, const uint64_t *in, uint32_t ni, const void *s, size_t sn, uint64_t *out,
    uint32_t *no, void *o, size_t *on)
{ (void)c; (void)s; (void)sn; (void)out; (void)no; (void)o; (void)on;
  assert(sel == kB2LMaliBoFree && ni == 2 && in[1] <= kernel_done()); freed[kernel_frees++] = (uint32_t)in[0];
  if (!locked && unlocked != 0) unlocked(); return 0; }
@BO@
static struct { pthread_mutex_t lock; int connection; struct bo bos[B2L_MALI_MAX_BOS + 1]; uint32_t mapped[MAPPED_LISTS];
    uint32_t later[CLOSE_LATER], later_count, top; bool async; uint64_t last_seq, done_seq; } drm;
static uint64_t may_wait;               /* the kernel waits for this one, as at the end of a command buffer */
static uint64_t kernel_done(void) { return may_wait > drm.done_seq ? may_wait : drm.done_seq; }
@FUNCTIONS@
static void *map(uint32_t h) { return b2l_drm_mmap(NULL, 4096, 3, 1, 7, (int64_t)((uint64_t)h << 32)); }
static void make(uint32_t h) { memset(&drm.bos[h], 0, sizeof(drm.bos[h])); drm.bos[h].live = 1; drm.bos[h].size = 1u << 20;
    if (h > drm.top) drm.top = h; }
/* another thread: a new object under the number just freed, and one of its own closed behind a later chain */
static uint32_t meanwhiles;
static void meanwhile(void)
{
    const uint32_t again = freed[kernel_frees - 1], mine = 4050 + meanwhiles++;
    assert(drm.bos[again].size == 0 && !drm.bos[again].live);
    make(again);
    make(mine);
    pthread_mutex_lock(&drm.lock); assert(bo_close(mine) == 0); pthread_mutex_unlock(&drm.lock);
}
int main(void)
{
    drm.connection = 5;
    uint8_t *at[3001];
    for (uint32_t h = 1; h <= 3000; h++) { make(h); at[h] = map(h); assert(at[h] != MAP_FAILED); }
    assert(kernel_maps == 3000);
    /* Panfrost's cache: unmapped and mapped again for each batch, at the same address, the kernel not asked */
    for (int batch = 0; batch < 50; batch++)
        for (uint32_t h = 1; h <= 3000; h += 7) {
            assert(b2l_drm_munmap(at[h], 1u << 20) == 0 && drm.bos[h].maps == 0);
            assert(map(h) == at[h] && drm.bos[h].maps == 1);
        }
    assert(kernel_maps == 3000 && kernel_unmaps == 0 && system_unmaps == 0);
    /* an address inside one; one of nobody's is the system's */
    assert(b2l_drm_munmap(at[9] + 4096, 4096) == 0 && drm.bos[9].maps == 0 && system_unmaps == 0);
    assert(b2l_drm_munmap((void *)0x5000, 4096) == 0 && system_unmaps == 1);
    /* idle GPU: closed at once, and its address is nobody's any more */
    assert(bo_close(9) == 0 && kernel_frees == 1 && kernel_unmaps == 1 && drm.bos[9].cpu == NULL);
    b2l_drm_munmap(at[9], 4096); assert(system_unmaps == 2);
    assert(bo_close(9) == -1 && errno == EINVAL);
    /* GPU at work: kept for later, no longer anybody's handle, its number still taken in the kernel */
    drm.async = true; drm.last_seq = 10; drm.done_seq = 9;
    for (uint32_t h = 100; h < 110; h++) assert(bo_close(h) == 0);
    assert(kernel_frees == 1 && drm.later_count == 10 && bo_get(100) == NULL && bo_close(100) == -1);
    assert(map(100) == MAP_FAILED);
    drm.done_seq = 10; close_the_later_ones();
    assert(kernel_frees == 11 && kernel_unmaps == 11 && drm.later_count == 0);
    for (uint32_t h = 100; h < 110; h++) assert(drm.bos[h].cpu == NULL && drm.bos[h].size == 0);
    /* the next one after a wait takes the ones of before with it; a full list closes everything */
    drm.last_seq = 11;
    for (uint32_t h = 200; h < 200 + CLOSE_LATER; h++) assert(bo_close(h) == 0);
    assert(kernel_frees == 11 && drm.later_count == CLOSE_LATER);
    may_wait = 11;
    assert(bo_close(1000) == 0 && drm.later_count == 0 && kernel_frees == 12 + (int)CLOSE_LATER);
    may_wait = 0;
    /* the number used again by the kernel is a new object with a new mapping */
    make(200); assert(map(200) == at[200] && kernel_maps == 3001 && mapped_at(at[200]) == &drm.bos[200]);
    /* round 148: a queue that is never empty. Each is freed once the chain that was the last when it was closed is done,
     * without the lock, while another thread closes one more; the number is the kernel's again with the call. */
    kernel_frees = kernel_unmaps = 0;
    for (uint32_t h = 4001; h <= 4030; h++) { make(h); if (h % 3) { map(h); } }
    drm.done_seq = 20;
    for (uint32_t h = 4001; h <= 4030; h++) { drm.last_seq = 20 + (h - 4000); assert(bo_close(h) == 0); }
    assert(drm.later_count == 30 && kernel_frees == 0);
    pthread_mutex_lock(&drm.lock); close_those_done(); pthread_mutex_unlock(&drm.lock);
    assert(kernel_frees == 0);
    drm.done_seq = 30;
    unlocked = meanwhile;
    pthread_mutex_lock(&drm.lock); close_those_done(); pthread_mutex_unlock(&drm.lock);
    unlocked = 0;
    assert(meanwhiles == 10 && drm.later_count == 30 && kernel_frees == 10);
    for (int i = 0; i < 10; i++) assert(freed[i] >= 4001 && freed[i] <= 4010 && drm.bos[freed[i]].live && drm.bos[freed[i]].cpu == NULL);
    drm.done_seq = drm.last_seq;
    pthread_mutex_lock(&drm.lock); close_those_done(); pthread_mutex_unlock(&drm.lock);
    assert(kernel_frees == 40 && drm.later_count == 0 && !locked);
    drm.last_seq = drm.done_seq = 50;
    for (uint32_t h = 4001; h <= 4010; h++) assert(bo_close(h) == 0);
    kernel_frees = 13 + (int)CLOSE_LATER - 1; kernel_unmaps = 12 + (int)CLOSE_LATER;
    /* everything closed: every list empty, each freed once */
    for (uint32_t h = 1; h <= 3000; h++) if (drm.bos[h].live) assert(bo_close(h) == 0);
    for (unsigned i = 0; i < MAPPED_LISTS; i++) assert(drm.mapped[i] == 0);
    assert(kernel_frees == 3001 && kernel_unmaps == 3001 && !locked);
    return 0;
}
'''
functions = '\n'.join(function(n) for n in ('bo_get', 'mapped_at', 'mapped_forget', 'bo_free', 'bo_close_now', 'close_the_later_ones', 'close_those_done',
                                            'bo_close', 'b2l_drm_mmap', 'b2l_drm_munmap'))
with tempfile.TemporaryDirectory(prefix='b2l-drm-') as td:
    p = pathlib.Path(td)
    (p / 't.c').write_text(body.replace('@BO@', bo).replace('@FUNCTIONS@', functions))
    cc = os.environ.get('CC') or shutil.which('clang') or 'clang'
    subprocess.run([*cc.split(), '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-fno-builtin', str(p / 't.c'),
                    '-o', str(p / 't')], check=True)
    subprocess.run([str(p / 't')], check=True)
print('buffer objects: mapped once, found by address, closed when the GPU is done PASS')

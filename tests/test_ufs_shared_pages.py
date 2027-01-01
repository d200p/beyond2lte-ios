#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Several requests of the disk's that share one list of pages (a UPL), done by several threads at once.

The BSD adapter's own code (b2l_ufs_disk.c) runs with real threads against a small model of what XNU does with such a
list: it can be mapped once at a time, a second mapping is refused, a range is mapped by one thread after the other,
and the pages of a transaction are given back as soon as its last request is over. Pages given back while they are
mapped stop the kernel (boot 144, pmap_assert_free).

And a page's "modified" mark: taken off before the page is written, set by any mapping that may write.  One that is
there when the write is over makes the page one to be written again, at every turn of the file system's (boot 157:
400 GB).

Who waits here sleeps.  Until round 143 it asked again and again for the processor (sched_yield), and beside a
compilation on a machine with few of them each of those turns was somebody else's: 4 seconds became 28, then more than
the minute it was given.
"""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parent.parent
SOURCE = (ROOT / "xnu-overlay/bsd/dev/b2l_ufs_disk.c").read_text()


def function(name):
    start = SOURCE.index("\n" + name + "(") + 1
    start = SOURCE.rfind("\n", 0, start - 1) + 1
    end = SOURCE.index("\n}\n", start) + 3
    return SOURCE[start:end] + "\n"


PRE = r'''
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#ifndef __unused
#define __unused __attribute__((unused))
#endif
typedef char *memory_t;
#define caddr_t memory_t
#define B_READ 1
#define B_ASYNC 2
#undef VM_PROT_READ
#undef VM_PROT_WRITE
#define VM_PROT_READ 1
#define VM_PROT_WRITE 2
#define PAGE 16384u
#define PAGES 64u
#define BLOCK 4096u
#define PIECES 16u

struct buf;
struct pages {                          /* the list of pages many requests share */
	pthread_mutex_t lock;
	int mapped;
	struct buf *owner;              /* the request whose thread has the mapping to itself */
	uint32_t from, bytes;           /* what is mapped */
	uint8_t *data;
	uint8_t gone[PAGES], modified[PAGES];
};
struct transaction { struct pages *pages; uint32_t from, bytes; int left; };
struct buf {
	int flags, error, done; int64_t blkno; uint32_t count, resid, offset;
	struct pages *pages; struct transaction *of;
};
struct b2l_ufs_view { uint64_t base, size; uint32_t sector_size; int ready, writable; };
struct b2l_ufs_reader { int unused; };

static struct b2l_ufs_reader b2l_reader;
static struct b2l_ufs_view view = { 0, 1ull << 30, 512, 1, 1 };
static unsigned refused, freed_mapped, side, side_most, over;

static struct b2l_ufs_view *b2l_view(int dev) { (void)dev; return &view; }
static int buf_device(struct buf *b) { (void)b; return 1; }
static uint32_t buf_count(struct buf *b) { return b->count; }
static void buf_setresid(struct buf *b, uint32_t n) { b->resid = n; }
static int buf_flags(struct buf *b) { return b->flags; }
static int64_t buf_blkno(struct buf *b) { return b->blkno; }
/* (round 179: none of these is one to be sealed) */
#define buf_attr(b) (b)
static uint64_t bufattr_cpoff(struct buf *b) { (void)b; return 0; }
#define B2L_SEAL_MARK 0x42324c5365616c00ull
#define b2l_seal_request(io, v, mark, offset, count, write, data, done) EINVAL
static void buf_seterror(struct buf *b, int e) { b->error = e; }

/* Mapping: with the lock held. */
static int
enter(struct pages *p, uint32_t from, uint32_t bytes)
{
	if (p->mapped) {
		__atomic_fetch_add(&refused, 1, __ATOMIC_SEQ_CST);
		return ENOMEM;
	}
	p->mapped = 1;
	p->from = from / PAGE * PAGE;
	p->bytes = (from + bytes + PAGE - 1) / PAGE * PAGE - p->from;
	return 0;
}

__unused static int
buf_map(struct buf *b, caddr_t *out)
{
	struct pages *p = b->pages;
	pthread_mutex_lock(&p->lock);
	const int error = enter(p, 0, PAGES * PAGE);
	pthread_mutex_unlock(&p->lock);
	*out = error ? NULL : (caddr_t)(p->data + b->offset);
	return error;
}

__unused static int
buf_unmap(struct buf *b)
{
	struct pages *p = b->pages;
	pthread_mutex_lock(&p->lock);
	p->mapped = 0;
	pthread_mutex_unlock(&p->lock);
	return 0;
}

__unused static int
buf_map_range_with_prot(struct buf *b, caddr_t *out, int prot)
{
	struct pages *p = b->pages;
	assert((prot & VM_PROT_READ) && ((prot & VM_PROT_WRITE) || !(b->flags & B_READ)));
	pthread_mutex_lock(&p->lock);
	while (p->owner) {
		assert(p->owner != b);
		pthread_mutex_unlock(&p->lock);
		usleep(50);
		pthread_mutex_lock(&p->lock);
	}
	p->owner = b;
	const int error = enter(p, b->offset, b->count);
	if (error) {
		p->owner = NULL;
	}
	for (uint32_t i = p->from / PAGE; !error && (prot & VM_PROT_WRITE) && i < (p->from + p->bytes) / PAGE; i++) {
		p->modified[i] = 1;
	}
	pthread_mutex_unlock(&p->lock);
	*out = error ? NULL : (caddr_t)(p->data + b->offset);
	return error;
}

__unused static int
buf_unmap_range(struct buf *b)
{
	struct pages *p = b->pages;
	pthread_mutex_lock(&p->lock);
	assert(p->owner == b && p->mapped && !b->done);
	p->mapped = 0;
	p->owner = NULL;
	pthread_mutex_unlock(&p->lock);
	return 0;
}

/* The last request of a transaction gives its pages back, whatever the others of the list are doing. */
static void
buf_biodone(struct buf *b)
{
	struct transaction *t = b->of;
	assert(!b->done);
	b->done = 1;
	if (__atomic_sub_fetch(&t->left, 1, __ATOMIC_SEQ_CST) == 0) {
		struct pages *p = t->pages;
		pthread_mutex_lock(&p->lock);
		if (p->mapped && p->from < t->from + t->bytes && t->from < p->from + p->bytes) {
			__atomic_fetch_add(&freed_mapped, 1, __ATOMIC_SEQ_CST);
		}
		for (uint32_t i = t->from / PAGE; i < (t->from + t->bytes) / PAGE; i++) {
			assert(!p->gone[i]);
			p->gone[i] = 1;
		}
		pthread_mutex_unlock(&p->lock);
	}
	__atomic_fetch_add(&over, 1, __ATOMIC_SEQ_CST);
}

static uint8_t
stored(uint64_t at)
{
	return (uint8_t)(at * 31 + at / 4096 * 7 + 3);
}

static int
b2l_io(struct b2l_ufs_reader *r, uint64_t base, uint64_t size, uint64_t offset, size_t count, int write, void *data,
    size_t *done)
{
	(void)r; (void)size;
	const unsigned now = __atomic_add_fetch(&side, 1, __ATOMIC_SEQ_CST);
	unsigned most = __atomic_load_n(&side_most, __ATOMIC_SEQ_CST);
	while (now > most && !__atomic_compare_exchange_n(&side_most, &most, now, 1, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {
	}
	usleep(200);                    /* the disk's time: the other threads go on */
	for (size_t i = 0; i < count; i++) {
		if (write) {
			assert(((uint8_t *)data)[i] == stored(base + offset + i));
		} else {
			((uint8_t *)data)[i] = stored(base + offset + i);
		}
	}
	*done = count;
	__atomic_fetch_sub(&side, 1, __ATOMIC_SEQ_CST);
	return 0;
}

/* (Which part of the disk a view is made of: tests/test_ufs_disk.py.) */
static int
b2l_view_io(const struct b2l_ufs_view *v, uint64_t offset, size_t count, int write, void *data, size_t *done)
{
	return b2l_io(&b2l_reader, v->base, v->size, offset, count, write, data, done);
}

/* By name only: the Mac's own headers have some of these. */
#define event_t void *
#define wait_result_t int
#define thread_t pthread_t
#define kern_return_t int
#undef KERN_SUCCESS
#undef TRUE
#define KERN_SUCCESS 0
#define TRUE 1
#define LCK_SLEEP_DEFAULT 0
#define THREAD_UNINT 0
static pthread_mutex_t b2l_io_lock = PTHREAD_MUTEX_INITIALIZER;
#define lck_mtx_lock pthread_mutex_lock
#define lck_mtx_unlock pthread_mutex_unlock
#define lck_mtx_sleep(l, how, event, interruptible) \
	((void)(event), pthread_mutex_unlock(l), usleep(50), pthread_mutex_lock(l))
static void thread_wakeup_one(event_t e) { (void)e; }
static int set_vm_privilege(int on) { return on; }
static int b2l_ufs_transport_queued(void) { return 1; }
static void b2l_io_thread(void *argument, wait_result_t result);
static void *run_thread(void *a) { b2l_io_thread(a, 0); return NULL; }
static kern_return_t
kernel_thread_start(void (*body)(void *, wait_result_t), void *argument, thread_t *thread)
{
	assert(body == b2l_io_thread);
	return pthread_create(thread, NULL, run_thread, argument);
}
static void thread_deallocate(thread_t t) { (void)t; }
void thread_set_thread_name(thread_t thread, const char *name);
void thread_set_thread_name(thread_t thread, const char *name) { (void)thread; assert(!strncmp(name, "b2l ", 4)); }
'''

POST = r'''
/* One long request cut in PIECES that begin and end inside pages, two pieces to a transaction, all of one list. */
static void
one_list(int write, uint64_t disk)
{
	struct pages p = { .lock = PTHREAD_MUTEX_INITIALIZER };
	struct transaction t[PIECES / 2];
	struct buf b[PIECES];
	const uint32_t whole = PAGES * PAGE / (PIECES / 2), first = whole / 2 - BLOCK;

	p.data = malloc(PAGES * PAGE);
	assert(p.data);
	for (uint32_t i = 0; i < PAGES * PAGE; i++) {
		p.data[i] = write ? stored(disk + i) : 0xee;
	}
	over = 0;
	memset(b, 0, sizeof(b));
	for (unsigned i = 0; i < PIECES; i++) {
		const uint32_t from = i / 2 * whole + (i % 2 ? first : 0);
		t[i / 2] = (struct transaction){ .pages = &p, .from = i / 2 * whole, .bytes = whole, .left = 2 };
		b[i] = (struct buf){ .flags = B_ASYNC | (write ? 0 : B_READ), .blkno = (int64_t)((disk + from) / 512),
		    .count = i % 2 ? whole - first : first, .offset = from, .pages = &p, .of = &t[i / 2] };
	}
	for (unsigned i = 0; i < PIECES; i++) {
		b2l_strategy(&b[i]);
	}
	while (__atomic_load_n(&over, __ATOMIC_SEQ_CST) < PIECES) {
		usleep(50);
	}
	for (unsigned i = 0; i < PIECES; i++) {
		assert(b[i].done && !b[i].error && !b[i].resid);
	}
	for (uint32_t i = 0; i < PAGES * PAGE; i++) {
		assert(p.data[i] == stored(disk + i));
	}
	for (unsigned i = 0; i < PAGES; i++) {
		assert(p.gone[i]);
		assert(!write || !p.modified[i]);       /* (what went out is not one to be written again) */
	}
	assert(!p.mapped && !p.owner);
	free(p.data);
}

static void *
reader(void *argument)
{
	/* A list of its own: these do go side by side. */
	for (unsigned i = 0; i < 12; i++) {
		struct pages p = { .lock = PTHREAD_MUTEX_INITIALIZER };
		struct transaction t = { .pages = &p, .from = 0, .bytes = 2 * PAGE, .left = 1 };
		const uint64_t disk = ((uintptr_t)argument * 64 + i) * PAGE;
		struct buf b = { .flags = B_READ, .blkno = (int64_t)(disk / 512), .count = 2 * PAGE, .pages = &p, .of = &t };
		p.data = malloc(2 * PAGE);
		assert(p.data);
		b2l_strategy(&b);
		assert(b.done && !b.error && p.data[0] == stored(disk) && p.data[2 * PAGE - 1] == stored(disk + 2 * PAGE - 1));
		free(p.data);
	}
	return NULL;
}

int
main(void)
{
	pthread_t others[4];

	b2l_io_start();
	assert(b2l_io_threads == B2L_IO_THREADS);
	for (unsigned i = 0; i < 12; i++) {
		one_list(i % 3 == 2, (uint64_t)i * PAGES * PAGE);
	}
	for (uintptr_t i = 0; i < 4; i++) {
		assert(!pthread_create(&others[i], NULL, reader, (void *)i));
	}
	for (unsigned i = 0; i < 4; i++) {
		pthread_join(others[i], NULL);
	}
	assert(!refused);
	assert(!freed_mapped);
	assert(side_most >= 2);
	assert(b2l_io_later == 12 * PIECES && !b2l_io_full);
	puts("UFS shared pages: one list, many threads; nothing refused, nothing freed while mapped: passed");
	return 0;
}
'''


def program():
    listed = SOURCE[SOURCE.index("#define B2L_IO_THREADS"):SOURCE.index("static struct buf *\nb2l_io_next(int *write)")]
    listed = "\n".join(line for line in listed.splitlines() if "LCK_MTX_DECLARE" not in line) + "\n"
    names = ("b2l_strategy_now", "b2l_io_next", "b2l_io_thread", "b2l_io_start", "b2l_strategy")
    return (PRE + "static uint64_t b2l_io_later, b2l_io_full;\n" + listed + "\n".join(function(n) for n in names) + POST)


def build_and_run(text, folder, name):
    source, binary = Path(folder, name + ".c"), Path(folder, name)
    source.write_text(text)
    sanitize = ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
    subprocess.run(shlex.split(os.environ.get("CC", "cc")) + ["-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
                   *sanitize, str(source), "-o", str(binary), "-lpthread"], check=True)
    return subprocess.run([str(binary)], capture_output=True, text=True, timeout=600)


def main():
    with tempfile.TemporaryDirectory() as folder:
        good = build_and_run(program(), folder, "shared")
        sys.stdout.write(good.stdout)
        sys.stderr.write(good.stderr)
        assert good.returncode == 0, good.returncode
        # The code of boot 144, which maps the whole list: this model must see what the phone saw.
        old = program()
        for new, was in (("buf_map_range_with_prot(bp, &data,\n\t\t    write ? VM_PROT_READ : VM_PROT_READ | VM_PROT_WRITE)",
                          "buf_map(bp, &data)"),
                          ("buf_unmap_range(bp)", "buf_unmap(bp)")):
            assert old.count(new) == 1, new
            old = old.replace(new, was)
        assert build_and_run(old, folder, "whole").returncode != 0, "the mapping of the whole list was not noticed"
        # The code until round 149, which maps every page writable.
        old = program()
        assert old.count("write ? VM_PROT_READ : VM_PROT_READ | VM_PROT_WRITE") == 1
        old = old.replace("write ? VM_PROT_READ : VM_PROT_READ | VM_PROT_WRITE", "VM_PROT_READ | VM_PROT_WRITE")
        bad = build_and_run(old, folder, "marked")
        assert bad.returncode != 0 and "modified" in bad.stdout + bad.stderr, "pages marked while they are written were not noticed"


if __name__ == "__main__":
    main()

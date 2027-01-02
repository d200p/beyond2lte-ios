/* SPDX-License-Identifier: BSD-2-Clause
 * Where a stuck daemon is. Unslide nothing: the log carries the boot's shared
 * cache address through the GPU hook line, and x16 names the trap on its own.
 * Stacks are copied after the task lock is dropped, because copyinmap can fault.
 */
#ifndef B2L_TASK_DUMP_H
#define B2L_TASK_DUMP_H
#include <kern/task.h>
#include <kern/thread.h>
#include <kern/locks.h>
#include <vm/vm_map.h>
#include <arm/thread.h>

#define B2L_DUMP_THREADS 24
#define B2L_DUMP_FRAMES  24
#define B2L_DUMP_USER_VA 0x0000007fffffffffull

extern queue_head_t tasks;
extern lck_mtx_t tasks_threads_lock;
extern kern_return_t copyinmap(vm_map_t map, vm_map_offset_t from, void *to, vm_size_t length);

struct b2l_dump_thread {
    uint64_t id, pc, lr, fp, x16, wait;
    int state;
};

/* The task called NAME, or of that number (round 182: "ps" gives sixteen letters of a name, and this wants it whole), with a reference;
 * TASK_NULL, and said so, when there is none */
static task_t
b2l_task_named(const char *name)
{
    task_t target = TASK_NULL, task;
    int number = 0;
    const char *digit = name;

    for (; *digit >= '0' && *digit <= '9' && number < 10000000; digit++) {
        number = number * 10 + (*digit - '0');
    }
    if (*digit != 0) {
        number = 0;
    }

    lck_mtx_lock(&tasks_threads_lock);
    queue_iterate(&tasks, task, task_t, tasks) {
        void *proc = get_bsdtask_info(task);
        if (proc != NULL && (number != 0 ? task_pid(task) == number : strcmp(proc_best_name(proc), name) == 0)) {
            target = task;
            task_reference(target);
            break;
        }
    }
    lck_mtx_unlock(&tasks_threads_lock);
    if (target == TASK_NULL) {
        b2l_early_trace("B2L TASK %s: not running\n", name);
    }
    return target;
}

/* Round 176: what it has its memory for (b2l_task_memory.h) */
void b2l_task_memory_named(const char *name);
void
b2l_task_memory_named(const char *name)
{
    task_t target = b2l_task_named(name);
    if (target != TASK_NULL) {
        b2l_task_memory(target, name, task_pid(target));
        task_deallocate(target);
    }
}

void
b2l_task_dump(const char *name)
{
    struct b2l_dump_thread found[B2L_DUMP_THREADS];
    unsigned count = 0;
    task_t target = b2l_task_named(name);
    if (target == TASK_NULL) {
        return;
    }

    thread_t thread;
    task_lock(target);
    queue_iterate(&target->threads, thread, thread_t, task_threads) {
        if (count == B2L_DUMP_THREADS) {
            break;
        }
        const arm_saved_state_t *state = thread->machine.upcb;
        found[count] = (struct b2l_dump_thread){
            .id = thread->thread_id, .state = thread->state,
            .wait = VM_KERNEL_ADDRHIDE(thread->wait_event),
            .pc = state ? get_saved_state_pc(state) & B2L_DUMP_USER_VA : 0,
            .lr = state ? get_saved_state_lr(state) & B2L_DUMP_USER_VA : 0,
            .fp = state ? get_saved_state_fp(state) : 0,
            .x16 = state ? get_saved_state_reg(state, 16) : 0,
        };
        count++;
    }
    task_unlock(target);

    for (unsigned i = 0; i < count; i++) {
        uint64_t fp = found[i].fp, frames[B2L_DUMP_FRAMES];
        unsigned depth = 0;
        while (depth < B2L_DUMP_FRAMES && fp != 0 && !(fp & 7) && fp < B2L_DUMP_USER_VA) {
            uint64_t pair[2];
            if (copyinmap(target->map, fp, pair, sizeof(pair)) != KERN_SUCCESS) {
                break;
            }
            frames[depth++] = pair[1] & B2L_DUMP_USER_VA;
            fp = pair[0];
        }
        b2l_early_trace("B2L TASK %s: tid=%llu state=0x%x wait=0x%llx x16=%lld pc=0x%llx lr=0x%llx\n", name, found[i].id,
            found[i].state, found[i].wait, (long long)found[i].x16, found[i].pc, found[i].lr);
        for (unsigned f = 0; f < depth; f += 4) {
            b2l_early_trace("B2L TASK %s:  #%u 0x%llx 0x%llx 0x%llx 0x%llx\n", name, f, frames[f],
                f + 1 < depth ? frames[f + 1] : 0, f + 2 < depth ? frames[f + 2] : 0, f + 3 < depth ? frames[f + 3] : 0);
        }
    }
    task_deallocate(target);
}

/*
 * Round 176: a shutdown that stops half way (B2LPower.cpp, b2l_shutdown_watch): where in the kernel WHO waits, and the programs that are still
 * there, whose end it may be waiting for. Addresses as in the kernel's file. A stack may go while it is read: nothing here faults.
 */
#define B2L_KSTACK_FRAMES 14
struct b2l_kstack {
    uint64_t id, wait, cont, at[B2L_KSTACK_FRAMES];
    int state;
    unsigned depth;
};

static void
b2l_kstack_of(thread_t thread, struct b2l_kstack *out)
{
    const vm_offset_t low = thread->kernel_stack, regs = (vm_offset_t)thread->machine.kstackptr;
    arm_kernel_saved_state_t saved;

    bzero(out, sizeof(*out));
    out->id = thread->thread_id;
    out->state = thread->state;
    out->wait = VM_KERNEL_ADDRHIDE(thread->wait_event);
    out->cont = VM_KERNEL_UNSLIDE(VM_KERNEL_STRIP_PTR(thread->continuation));
    if (low == 0 || regs == 0 || ml_nofault_copy(regs, (vm_offset_t)&saved, sizeof(saved)) != sizeof(saved)) {
        return;                         /* it has given its stack back: the continuation says where it goes on */
    }
    out->at[out->depth++] = VM_KERNEL_UNSLIDE(VM_KERNEL_STRIP_PTR(saved.lr));
    uint64_t fp = saved.fp;
    while (out->depth < B2L_KSTACK_FRAMES && fp >= low && fp + 16 <= low + kernel_stack_size && !(fp & 7)) {
        uint64_t pair[2];
        if (ml_nofault_copy((vm_offset_t)fp, (vm_offset_t)pair, sizeof(pair)) != sizeof(pair)) {
            break;
        }
        out->at[out->depth++] = VM_KERNEL_UNSLIDE(VM_KERNEL_STRIP_PTR(pair[1]));
        if (pair[0] <= fp) {
            break;
        }
        fp = pair[0];
    }
}

static void
b2l_kstack_say(const char *whose, int pid, const struct b2l_kstack *k)
{
    b2l_early_trace("B2L POWER: %s [%d] tid=%llu state=0x%x wait=0x%llx goes on at 0x%llx, %u frames\n", whose, pid, k->id, k->state, k->wait, k->cont, k->depth);
    for (unsigned f = 0; f < k->depth; f += 4) {
        b2l_early_trace("B2L POWER:  #%u 0x%llx 0x%llx 0x%llx 0x%llx\n", f, k->at[f], f + 1 < k->depth ? k->at[f + 1] : 0,
            f + 2 < k->depth ? k->at[f + 2] : 0, f + 3 < k->depth ? k->at[f + 3] : 0);
    }
}

void b2l_shutdown_look(thread_t who);
void
b2l_shutdown_look(thread_t who)
{
    enum { most = 12 };
    static struct { struct b2l_kstack k; char name[33]; int pid; } left[most];         /* one shutdown, one look */
    unsigned n = 0, all = 0;
    struct b2l_kstack k;
    task_t task;

    b2l_kstack_of(who, &k);
    b2l_kstack_say("the shutdown", 0, &k);
    /* whoever holds a lock may be what the shutdown waits for: this must not wait for it too */
    if (!lck_mtx_try_lock(&tasks_threads_lock)) {
        b2l_early_trace("B2L POWER: the list of the programs is locked\n");
        return;
    }
    queue_iterate(&tasks, task, task_t, tasks) {
        void *proc = get_bsdtask_info(task);
        if (task == kernel_task || proc == NULL) {
            continue;
        }
        all++;
        thread_t thread;
        if (!task_lock_try(task)) {
            continue;
        }
        queue_iterate(&task->threads, thread, thread_t, task_threads) {
            if (n == most || (n > 1 && left[n - 1].pid == task_pid(task) && left[n - 2].pid == task_pid(task))) {
                break;                  /* two threads of each are enough */
            }
            b2l_kstack_of(thread, &left[n].k);
            strlcpy(left[n].name, proc_best_name(proc), sizeof(left[n].name));
            left[n++].pid = task_pid(task);
        }
        task_unlock(task);
    }
    lck_mtx_unlock(&tasks_threads_lock);
    b2l_early_trace("B2L POWER: %u programs still there\n", all);
    for (unsigned i = 0; i < n; i++) {
        b2l_kstack_say(left[i].name, left[i].pid, &left[i].k);
    }
}
#endif

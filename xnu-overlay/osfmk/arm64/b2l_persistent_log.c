/* SPDX-License-Identifier: BSD-2-Clause */
#include "b2l_persistent_log.h"
#include <arm64/b2l_arm64e_compat.h>
#include <arm64/b2l_early.h>
#include <arm64/b2l_diag.h>
#include <kern/thread.h>
#include <kern/sched_prim.h>
#include <kern/clock.h>
#include <kern/cpu_number.h>
#include <kern/cpu_data.h>
#include <mach/mach_time.h>
#include <kern/task.h>
#include <kern/processor.h>
#include <kern/recount.h>
#include <kern/counter.h>
#include <kern/locks.h>
#include <arm64/proc_reg.h>
#include <kern/misc_protos.h>
#include <vm/vm_map_xnu.h>
#include <vm/vm_shared_region_xnu.h>
#include <pexpert/pexpert.h>
#include <string.h>
#include "b2l_cpu_clock.h"
#include "b2l_task_dump.h"
#include "../../iokit/Kernel/arm/b2l_answer.h"
void b2l_cpu_clock_measure(void){b2l_cpu_clock_report();}
/* Scheduler ticks of all CPUs so far, for a load figure over an interval. */
void b2l_cpu_load_sample(uint64_t*busy,uint64_t*idle)
{
    *busy=*idle=0;
    for(unsigned cpu=0;cpu<real_ncpus&&cpu<16;cpu++){
        processor_t processor=cpu_to_processor((int)cpu);
        natural_t ticks[CPU_STATE_MAX]={0};
        if(processor==PROCESSOR_NULL)continue;
        processor_cpu_load_info(processor,ticks);
        *busy+=(uint64_t)ticks[CPU_STATE_USER]+ticks[CPU_STATE_SYSTEM];
        *idle+=ticks[CPU_STATE_IDLE];
    }
}
/* The same for each CPU (round 124: the clock of a cluster follows its busiest one). */
unsigned b2l_cpu_load_each(uint64_t*busy,uint64_t*idle,unsigned slots)
{
    unsigned cpus=real_ncpus<slots?real_ncpus:slots;
    for(unsigned cpu=0;cpu<cpus;cpu++){
        processor_t processor=cpu_to_processor((int)cpu);
        natural_t ticks[CPU_STATE_MAX]={0};
        if(processor!=PROCESSOR_NULL)processor_cpu_load_info(processor,ticks);
        busy[cpu]=(uint64_t)ticks[CPU_STATE_USER]+ticks[CPU_STATE_SYSTEM];
        idle[cpu]=ticks[CPU_STATE_IDLE];
    }
    return cpus;
}
static struct b2l_log_ring console_ring;
extern void b2l_fb_swap_snapshot(uint64_t out[7]);
extern void b2l_fb_pace_snapshot(uint64_t out[6]); /* B2LFramebuffer.cpp, b2l_pace.h */
extern void b2l_fb_pace_causes(const uint64_t pace[6], uint64_t out[11]);
extern bool b2l_fb_flip_snapshot(uint64_t out[4]); /* the same, b2l_flip.h */
extern void b2l_ufs_disk_perf(uint64_t out[21]); /* bsd/dev/b2l_ufs_disk.h */
extern void b2l_acpm_dvfs_snapshot(int32_t temps[4], uint32_t sent_khz[3]);
extern void b2l_iokit_busy_report(void);
struct proc;
extern char *proc_name_address(struct proc *p);

/*
 * S10 port diagnostic: every report window, the eight tasks that used the most
 * CPU time since the previous window (recount lifetime user+system time, read
 * without task locks), so a slow UI can be attributed to a process.
 *   B2L CPUTOP: window_ms=N busy_ms=N name(pid)=ms ...
 */
#define B2L_CPUTOP_SLOTS 768u
#define B2L_CPUTOP_SHOW  8u
struct b2l_cputop_entry { int pid; uint64_t total; };
/*
 * Round 148: who works in the dark, and at what. Boot 156 lay there with its display off and launchd took 2 s of
 * each 30, the kernel 3: more than all the others together, and nothing said why.
 *   B2L KTHREADS: name=ms ...   the kernel's own threads since the last such line, when they took half a second or
 *                               more; one without a name by its continuation (address, slid: anchor)
 *   B2L DARK: name(pid): N samples in T ms, R at work, then its stacks as B2L STACK: only threads at work are looked at
 * A program is followed once in a start, for twelve seconds, eight of them in all.
 */
#define B2L_DARK_BUSY_NS        500000000ull
#define B2L_DARK_PROGRAMS       8u
#define B2L_DARK_MS             12000u
#define B2L_KTHREADS            512u
#define B2L_KTHREADS_LINES      40u
static bool b2l_dark_look(const char *name, int pid, uint64_t ns);
static void b2l_kernel_threads_report(void);
static struct b2l_cputop_entry b2l_cputop_prev[B2L_CPUTOP_SLOTS], b2l_cputop_next[B2L_CPUTOP_SLOTS];
static unsigned b2l_cputop_prev_count;
static uint64_t b2l_cputop_last_abs;
static void b2l_cputop_report(void)
{
    struct { int pid; uint64_t delta; char name[20]; } top[B2L_CPUTOP_SHOW];
    unsigned shown = 0, count = 0;
    uint64_t now = mach_absolute_time(), busy = 0;
    bool first = b2l_cputop_last_abs == 0;
    task_t task;
    memset(top, 0, sizeof(top));
    lck_mtx_lock(&tasks_threads_lock);
    queue_iterate(&tasks, task, task_t, tasks) {
        if (count >= B2L_CPUTOP_SLOTS) break;
        struct recount_times_mach t = recount_task_times(task);
        uint64_t total = t.rtm_user + t.rtm_system, prev = 0;
        int pid = task == kernel_task ? 0 : task_pid(task);
        bool known = false;
        for (unsigned i = 0; i < b2l_cputop_prev_count; i++) {
            if (b2l_cputop_prev[i].pid == pid) { prev = b2l_cputop_prev[i].total; known = true; break; }
        }
        b2l_cputop_next[count].pid = pid;
        b2l_cputop_next[count].total = total;
        count++;
        uint64_t delta = known ? (total >= prev ? total - prev : 0) : total;
        busy += delta;
        if (first || delta == 0) continue;
        unsigned at = shown < B2L_CPUTOP_SHOW ? shown : B2L_CPUTOP_SHOW - 1;
        if (shown == B2L_CPUTOP_SHOW && delta <= top[at].delta) continue;
        while (at > 0 && top[at - 1].delta < delta) { top[at] = top[at - 1]; at--; }
        top[at].pid = pid;
        top[at].delta = delta;
        const char *name = "kernel_task";
        if (task != kernel_task) {
            void *p = get_bsdtask_info(task);
            name = p ? proc_name_address((struct proc *)p) : "?";
        }
        strlcpy(top[at].name, name ? name : "?", sizeof(top[at].name));
        if (shown < B2L_CPUTOP_SHOW) shown++;
    }
    lck_mtx_unlock(&tasks_threads_lock);
    memcpy(b2l_cputop_prev, b2l_cputop_next, count * sizeof(b2l_cputop_next[0]));
    b2l_cputop_prev_count = count;
    uint64_t window_ns = 0, busy_ns = 0;
    if (!first) absolutetime_to_nanoseconds(now - b2l_cputop_last_abs, &window_ns);
    absolutetime_to_nanoseconds(busy, &busy_ns);
    b2l_cputop_last_abs = now;
    if (first) return;
    char line[512];
    int used = snprintf(line, sizeof(line), "B2L CPUTOP: window_ms=%llu busy_ms=%llu tasks=%u",
        window_ns / 1000000, busy_ns / 1000000, count);
    for (unsigned i = 0; i < shown && used > 0 && (size_t)used < sizeof(line); i++) {
        uint64_t ns = 0;
        absolutetime_to_nanoseconds(top[i].delta, &ns);
        used += snprintf(line + used, sizeof(line) - (size_t)used, " %s(%d)=%llu", top[i].name, top[i].pid, ns / 1000000);
    }
    b2l_early_trace("%s\n", line);
    bool dark = false;
    for (unsigned i = 0; i < shown; i++) {
        uint64_t ns = 0;
        absolutetime_to_nanoseconds(top[i].delta, &ns);
        if (top[i].pid == 0 && ns >= B2L_DARK_BUSY_NS) b2l_kernel_threads_report();
        if (!dark && b2l_dark_look(top[i].name, top[i].pid, ns)) dark = true;
    }
}
/*
 * Round 141, for B2LFramebuffer.cpp (b2l_answer.h): what the processors did so
 * far, for the program that draws iOS's own screens and the one that shows them.
 * The times are up to date within the last entry of the kernel of each thread.
 * It runs at every picture of the second after a finger left: the two tasks are
 * kept, and looked for again only once they have ended.
 */
extern bool b2l_fb_answer_tell(struct b2l_answer *told);
static task_t b2l_stack_find(const char *app, size_t size);
static LCK_GRP_DECLARE(b2l_use_group, "b2l-use");
static LCK_MTX_DECLARE(b2l_use_lock, &b2l_use_group);

static task_t b2l_use_task(task_t *kept, const char *name, size_t size)
{
    if (*kept != TASK_NULL && !(*kept)->active) {
        task_deallocate(*kept);
        *kept = TASK_NULL;
    }
    if (*kept == TASK_NULL) *kept = b2l_stack_find(name, size);
    return *kept;
}

void b2l_use_snapshot(struct b2l_use *out);
void b2l_use_snapshot(struct b2l_use *out)
{
    static task_t ui_task, server_task;
    uint64_t busy = 0, idle = 0;
    memset(out, 0, sizeof(*out));
    lck_mtx_lock(&b2l_use_lock);
    task_t task = b2l_use_task(&server_task, "backboardd", sizeof("backboardd"));
    if (task != TASK_NULL) {
        struct recount_times_mach t = recount_task_times(task);
        absolutetime_to_nanoseconds(t.rtm_user + t.rtm_system, &out->server);
    }
    task = b2l_use_task(&ui_task, "SpringBoard", sizeof("SpringBoard"));
    if (task != TASK_NULL) {
        struct recount_times_mach t = recount_task_times(task);
        struct recount_usage usage[RECOUNT_CPU_KIND_COUNT];
        uint64_t user = 0, system = 0;
        thread_t thread;
        memset(usage, 0, sizeof(usage));
        absolutetime_to_nanoseconds(t.rtm_user + t.rtm_system, &out->ui);
        out->faults = counter_load(&task->faults);
        task_lock(task);
        out->mach = task->syscalls_mach;        /* of the threads that ended */
        out->bsd = task->syscalls_unix;
        queue_iterate(&task->threads, thread, thread_t, task_threads) {
            out->mach += thread->syscalls_mach;
            out->bsd += thread->syscalls_unix;
        }
        if (!queue_empty(&task->threads)) recount_thread_perf_level_usage((thread_t)queue_first(&task->threads), usage);
        task_unlock(task);
        for (unsigned i = 0; i < RECOUNT_CPU_KIND_COUNT; i++) {
            struct recount_times_mach part = recount_usage_times_mach(&usage[i]);
            user += part.rtm_user;
            system += part.rtm_system;
            if (i < sizeof(out->main_kind) / sizeof(out->main_kind[0]))
                absolutetime_to_nanoseconds(part.rtm_user + part.rtm_system, &out->main_kind[i]);
        }
        absolutetime_to_nanoseconds(user, &out->main_user);
        absolutetime_to_nanoseconds(system, &out->main_system);
    }
    lck_mtx_unlock(&b2l_use_lock);
    b2l_cpu_load_sample(&busy, &idle);
    out->all = busy * (NSEC_PER_SEC / 100);     /* ticks of 10 ms */
}
/*
 * S10 port diagnostic: where backboardd's CPU time goes, and one app's
 * (b2l_pcs_app=NAME, default MobileNotes). The timer interrupt (sleh_irq,
 * patch 0068) passes the interrupted state; when it interrupted one of those,
 * its PC is counted in a 64-byte bucket. Boot 29 put 93% of backboardd's
 * samples in the kernel, 84% of them where interrupts are enabled again, so a
 * kernel sample also counts the next four return addresses on the thread's
 * kernel stack and the user PC and LR the thread entered the kernel from.
 * Kernel PCs are slid: anchor, on the header line, is where b2l_pcs_report was
 * loaded. A bucket's low six bits say what it counts:
 *   bits 0-2  0 interrupted PC, 1-4 kernel caller at that depth,
 *             5 user PC of a thread in the kernel, 6 its user LR
 *   bit 3     0 backboardd, 1 the app
 * Each report window prints the busiest buckets and starts a new table:
 *   B2L PCS: samples=N user=N kernel=N app=NAME app_samples=N app_user=N lost=N buckets=N shown=N kept=N anchor=0x...
 *   B2L PCS: bucket=count ... (eight per line, busiest first)
 * Round 136: off unless b2l_pcs=1. Rounds 124 to 130 read it for the last time; since then it cost a look at the
 * process's name in every timer interrupt and some four thousand lines a boot that nobody read.
 */
static uint32_t b2l_pcs_on;
#define B2L_PCS_SLOTS 8192u     /* power of two */
#define B2L_PCS_PROBE 32u
#define B2L_PCS_SHOW  384u
#define B2L_PCS_DEPTH 4u
struct b2l_pcs_slot { uint64_t pc; uint32_t count; uint32_t unused; };
static struct b2l_pcs_slot b2l_pcs[2][B2L_PCS_SLOTS];
static struct b2l_pcs_slot b2l_pcs_top[B2L_PCS_SHOW];
static uint64_t b2l_pcs_samples[2][2], b2l_pcs_user[2][2], b2l_pcs_lost[2];
static uint32_t b2l_pcs_set;
static char b2l_pcs_app[20] = "MobileNotes";
static uint32_t b2l_pcs_app_ready;
extern vm_offset_t kernel_stack_size;
extern arm_saved_state_t *get_user_regs(thread_t);
static void b2l_pcs_add(unsigned set, uint64_t key)
{
    unsigned h = (unsigned)(((key >> 6) * 0x9E3779B97F4A7C15ull) >> 51);
    for (unsigned i = 0; i < B2L_PCS_PROBE; i++) {
        struct b2l_pcs_slot *slot = &b2l_pcs[set][(h + i) & (B2L_PCS_SLOTS - 1)];
        uint64_t seen = __atomic_load_n(&slot->pc, __ATOMIC_RELAXED);
        if (seen == 0) {
            uint64_t expected = 0;
            seen = __atomic_compare_exchange_n(&slot->pc, &expected, key, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED) ? key : expected;
        }
        if (seen == key) { __atomic_fetch_add(&slot->count, 1, __ATOMIC_RELAXED); return; }
    }
    __atomic_fetch_add(&b2l_pcs_lost[set], 1, __ATOMIC_RELAXED);
}
void b2l_pc_sample(arm_saved_state_t *state);
void b2l_pc_sample(arm_saved_state_t *state)
{
    if (!__atomic_load_n(&b2l_pcs_on, __ATOMIC_RELAXED)) return;
    task_t task = current_task();
    if (state == NULL || task == TASK_NULL || task == kernel_task) return;
    void *p = get_bsdtask_info(task);
    const char *name = p ? proc_name_address((struct proc *)p) : NULL;
    if (name == NULL) return;
    unsigned who;
    if (strncmp(name, "backboardd", 11) == 0) who = 0;
    else if (__atomic_load_n(&b2l_pcs_app_ready, __ATOMIC_ACQUIRE) && strncmp(name, b2l_pcs_app, sizeof(b2l_pcs_app)) == 0) who = 1;
    else return;
    unsigned set = __atomic_load_n(&b2l_pcs_set, __ATOMIC_ACQUIRE) & 1u;
    uint64_t tag = (uint64_t)who << 3;
    uint64_t pc = (uint64_t)get_saved_state_pc(state);
    bool user = PSR64_IS_USER64(get_saved_state_cpsr(state));
    __atomic_fetch_add(&b2l_pcs_samples[set][who], 1, __ATOMIC_RELAXED);
    if (user) __atomic_fetch_add(&b2l_pcs_user[set][who], 1, __ATOMIC_RELAXED);
    if (pc != 0) b2l_pcs_add(set, (pc & ~63ull) | tag);
    if (user) return;
    /* Frame records on this thread's kernel stack only, each strictly above
     * the last: a bad frame pointer ends the walk instead of being followed. */
    thread_t thread = current_thread();
    uint64_t low = (uint64_t)thread->kernel_stack, high = low + (uint64_t)kernel_stack_size;
    uint64_t fp = (uint64_t)get_saved_state_fp(state);
    for (unsigned depth = 1; low != 0 && depth <= B2L_PCS_DEPTH; depth++) {
        if (fp < low || fp > high - 16 || (fp & 7)) break;
        uint64_t next = ((const uint64_t *)fp)[0], lr = ((const uint64_t *)fp)[1];
        if (lr == 0) break;
        b2l_pcs_add(set, (lr & ~63ull) | tag | depth);
        if (next <= fp) break;
        fp = next;
    }
    arm_saved_state_t *regs = get_user_regs(thread);
    if (regs != NULL) {
        uint64_t upc = (uint64_t)get_saved_state_pc(regs), ulr = (uint64_t)get_saved_state_lr(regs);
        if (upc != 0) b2l_pcs_add(set, (upc & ~63ull) | tag | 5);
        if (ulr != 0) b2l_pcs_add(set, (ulr & ~63ull) | tag | 6);
    }
}
static void b2l_pcs_report(void)
{
    if (!__atomic_load_n(&b2l_pcs_on, __ATOMIC_RELAXED)) return;
    if (!__atomic_load_n(&b2l_pcs_app_ready, __ATOMIC_ACQUIRE)) {
        char app[sizeof(b2l_pcs_app)] = { 0 };
        if (PE_parse_boot_argn("b2l_pcs_app", app, sizeof(app)) && app[0]) strlcpy(b2l_pcs_app, app, sizeof(b2l_pcs_app));
        __atomic_store_n(&b2l_pcs_app_ready, 1, __ATOMIC_RELEASE);
    }
    unsigned set = __atomic_load_n(&b2l_pcs_set, __ATOMIC_ACQUIRE) & 1u;
    __atomic_store_n(&b2l_pcs_set, set ^ 1u, __ATOMIC_RELEASE);
    delay(200);     /* an interrupt that still holds the old set is long done */
    struct b2l_pcs_slot *table = b2l_pcs[set];
    unsigned shown = 0, buckets = 0;
    uint64_t kept = 0;
    for (unsigned i = 0; i < B2L_PCS_SLOTS; i++) {
        uint32_t count = table[i].count;
        if (table[i].pc == 0 || count == 0) continue;
        buckets++;
        if (shown == B2L_PCS_SHOW && count <= b2l_pcs_top[B2L_PCS_SHOW - 1].count) continue;
        unsigned at = shown < B2L_PCS_SHOW ? shown : B2L_PCS_SHOW - 1;
        while (at > 0 && b2l_pcs_top[at - 1].count < count) { b2l_pcs_top[at] = b2l_pcs_top[at - 1]; at--; }
        b2l_pcs_top[at].pc = table[i].pc;
        b2l_pcs_top[at].count = count;
        if (shown < B2L_PCS_SHOW) shown++;
    }
    uint64_t samples = b2l_pcs_samples[set][0], user = b2l_pcs_user[set][0], lost = b2l_pcs_lost[set];
    uint64_t app_samples = b2l_pcs_samples[set][1], app_user = b2l_pcs_user[set][1];
    for (unsigned i = 0; i < shown; i++) kept += b2l_pcs_top[i].count;
    /* Boot 92: a 9-hour session at rest left 48 lines of PCs every 30 s and
     * no room for the session itself. At rest (under 5 % of samples in user
     * code and under 30 of the app's) only the first line is written. */
    if (user * 20 < samples && app_samples < 30) shown = 0;
    if (samples || app_samples) {
        b2l_early_trace("B2L PCS: samples=%llu user=%llu kernel=%llu app=%s app_samples=%llu app_user=%llu lost=%llu buckets=%u shown=%u kept=%llu anchor=0x%llx\n",
            samples, user, samples - user, b2l_pcs_app, app_samples, app_user, lost, buckets, shown, kept,
            (unsigned long long)(uintptr_t)&b2l_pcs_report);
        char line[256];
        int used = 0;
        for (unsigned i = 0; i < shown; i++) {
            int n = snprintf(line + used, sizeof(line) - (size_t)used, " %llx=%u",
                (unsigned long long)b2l_pcs_top[i].pc, b2l_pcs_top[i].count);
            if (n > 0) used += n;
            if ((i & 7u) == 7u || i + 1 == shown || (size_t)used > sizeof(line) - 40) {
                b2l_early_trace("B2L PCS:%s\n", line);
                used = 0;
            }
        }
    }
    memset(table, 0, sizeof(b2l_pcs[0]));
    memset(b2l_pcs_samples[set], 0, sizeof(b2l_pcs_samples[set]));
    memset(b2l_pcs_user[set], 0, sizeof(b2l_pcs_user[set]));
    b2l_pcs_lost[set] = 0;
}
/*
 * S10 port diagnostic: user call stacks of one app's main thread
 * (b2l_pcs_app, default MobileNotes; round 136: only with b2l_stack=1, because
 * with b2l_stack_thread=coreanimation.display, as the loader had it since boot
 * 91, it stopped the window server's drawing thread fifty times a second). Boot 33:
 * MobileNotes held a core at 100% with the keyboard idle and wrote nothing
 * about it to the unified log, and the PC sampler only sees single frames.
 * Every 20 ms a kernel thread stops that thread for an instant (thread_hold
 * + thread_stop, as thread_get_state does), reads its user PC, LR and FP,
 * lets it go, then follows its frame records through the app's own map
 * (vm_map_switch_to + copyin). A thread inside a system call shows the user
 * stack it called from. Each 30 s window prints the busiest stacks:
 *   B2L STACK: app=NAME samples=N stacks=N lost=N misses=N slide=0x...
 *   B2L STACK: #i n=count f=pc lr ret ret ... (user addresses, slid)
 * Boot 91: backboardd spent 43-82% of its rendering in libsystem_malloc and
 * single PCs cannot say who called it. b2l_stack_thread=TEXT follows the
 * first thread whose name contains TEXT (Core Animation's render thread is
 * com.apple.coreanimation.display.primary) instead of the main one; the
 * report line then says thread=TEXT, or thread=main when none matched.
 */
#define B2L_STK_DEPTH   32
#define B2L_STK_SLOTS   768u
#define B2L_STK_SHOW    30u
#define B2L_STK_MS      20u
#define B2L_STK_VA_MASK 0x0000ffffffffffffull   /* drops pointer-authentication bits */
struct b2l_stack { uint64_t f[B2L_STK_DEPTH]; uint32_t depth, count, first, waits; /* first: ms, a launch's; waits: of the count, waiting */ };
static struct b2l_stack b2l_stacks[B2L_STK_SLOTS];
static uint32_t b2l_stack_used;

static task_t b2l_stack_find(const char *app, size_t size)
{
    task_t task, found = TASK_NULL;
    lck_mtx_lock(&tasks_threads_lock);
    queue_iterate(&tasks, task, task_t, tasks) {
        if (task == kernel_task) continue;
        void *p = get_bsdtask_info(task);
        const char *name = p ? proc_name_address((struct proc *)p) : NULL;
        if (name != NULL && strncmp(name, app, size) == 0) {
            task_reference(task);
            found = task;
            break;
        }
    }
    lck_mtx_unlock(&tasks_threads_lock);
    return found;
}

#define B2L_STK_NAME 64                         /* MAXTHREADNAMESIZE */
static char b2l_stack_want[B2L_STK_NAME];       /* b2l_stack_thread: a part of the name */
static bool b2l_stack_matched;                  /* the last sample's thread had it */
static bool b2l_stack_waited;                   /* the last sample's thread was waiting for something */
static bool b2l_stack_times;                    /* the report says when each stack was first seen */

static bool b2l_stack_name_has(const char *name, const char *part)
{
    size_t n = strlen(part);
    if (n == 0) return false;
    for (const char *c = name; *c; c++)
        if (strncmp(c, part, n) == 0) return true;
    return false;
}

static bool b2l_stack_busy_only;                 /* round 148: a thread that runs, or none */

static unsigned b2l_stack_sample(task_t task, uint64_t *f)
{
    thread_t thread = THREAD_NULL;
    bool matched = false;
    task_lock(task);
    if (b2l_stack_busy_only) {
        thread_t th;
        queue_iterate(&task->threads, th, thread_t, task_threads) {
            if ((th->state & (TH_RUN | TH_WAIT | TH_TERMINATE)) == TH_RUN) {
                thread = th;
                thread_reference(thread);
                break;
            }
        }
    } else if (!queue_empty(&task->threads)) {
        thread = (thread_t)queue_first(&task->threads);
        if (b2l_stack_want[0]) {
            thread_t th;
            queue_iterate(&task->threads, th, thread_t, task_threads) {
                char name[B2L_STK_NAME] = { 0 };
                thread_get_thread_name(th, name);
                name[sizeof(name) - 1] = 0;
                if (b2l_stack_name_has(name, b2l_stack_want)) {
                    thread = th;
                    matched = true;
                    break;
                }
            }
        }
        thread_reference(thread);
    }
    task_unlock(task);
    b2l_stack_matched = matched;
    if (thread == THREAD_NULL) return 0;
    uint64_t pc = 0, lr = 0, fp = 0;
    b2l_stack_waited = (thread->state & TH_WAIT) != 0;
    thread_mtx_lock(thread);
    if (thread->active) {
        thread_hold(thread);
        thread_mtx_unlock(thread);
        boolean_t stopped = thread_stop(thread, FALSE);
        thread_mtx_lock(thread);
        if (stopped) {
            arm_saved_state_t *regs = get_user_regs(thread);
            if (regs != NULL) {
                pc = (uint64_t)get_saved_state_pc(regs);
                lr = (uint64_t)get_saved_state_lr(regs);
                fp = (uint64_t)get_saved_state_fp(regs);
            }
            thread_unstop(thread);
        }
        thread_release(thread);
    }
    thread_mtx_unlock(thread);
    thread_deallocate(thread);
    if (pc == 0) return 0;
    unsigned depth = 0;
    f[depth++] = pc & B2L_STK_VA_MASK;
    if (lr != 0) f[depth++] = lr & B2L_STK_VA_MASK;
    vm_map_switch_context_t ctx = vm_map_switch_to(get_task_map(task));
    for (unsigned hop = 0; depth < B2L_STK_DEPTH && hop < 64; hop++) {
        uint64_t record[2];
        if (fp == 0 || (fp & 7) || copyin((user_addr_t)fp, record, sizeof(record))) break;
        uint64_t ret = record[1] & B2L_STK_VA_MASK;
        if (ret == 0) break;
        f[depth++] = ret;
        if (record[0] <= fp) break;
        fp = record[0];
    }
    vm_map_switch_back(ctx);
    return depth;
}

static void b2l_stack_report(task_t task, const char *app, uint32_t samples, uint32_t lost, uint32_t misses, unsigned show)
{
    uint32_t slide = 0;
    if (task != TASK_NULL) {
        vm_shared_region_t region = vm_shared_region_get(task);
        if (region != NULL) {
            slide = region->sr_slide;
            vm_shared_region_deallocate(region);
        }
    }
    if (samples == 0) return;
    b2l_early_trace("B2L STACK: app=%s thread=%s samples=%u stacks=%u lost=%u misses=%u slide=0x%x\n",
        app, b2l_stack_matched ? b2l_stack_want : "main", samples, b2l_stack_used, lost, misses, slide);
    static bool shown[B2L_STK_SLOTS];
    memset(shown, 0, sizeof(shown));
    for (unsigned rank = 0; rank < show; rank++) {
        unsigned best = B2L_STK_SLOTS;
        for (unsigned i = 0; i < b2l_stack_used; i++)
            if (!shown[i] && (best == B2L_STK_SLOTS || b2l_stacks[i].count > b2l_stacks[best].count)) best = i;
        if (best == B2L_STK_SLOTS) break;
        shown[best] = true;
        /* Up to 12 frames per line; later lines are "#i+ f=" continuations. */
        for (unsigned d0 = 0; d0 < b2l_stacks[best].depth; d0 += 12) {
            char line[256];
            int used = d0 == 0 ?
                b2l_stack_times ?
                snprintf(line, sizeof(line), "B2L STACK: #%u n=%u w=%u t=%u f=", rank, b2l_stacks[best].count, b2l_stacks[best].waits, b2l_stacks[best].first) :
                snprintf(line, sizeof(line), "B2L STACK: #%u n=%u f=", rank, b2l_stacks[best].count) :
                snprintf(line, sizeof(line), "B2L STACK: #%u+ f=", rank);
            for (unsigned d = d0; d < d0 + 12 && d < b2l_stacks[best].depth && used > 0 &&
                (size_t)used < sizeof(line) - 18; d++)
                used += snprintf(line + used, sizeof(line) - (size_t)used, " %llx", (unsigned long long)b2l_stacks[best].f[d]);
            b2l_early_trace("%s\n", line);
        }
    }
}

/* One more of this stack; false when the table is full. */
static bool b2l_stack_count(const uint64_t *f, unsigned depth, uint32_t ms)
{
    unsigned slot = B2L_STK_SLOTS;
    for (unsigned i = 0; i < b2l_stack_used; i++) {
        if (b2l_stacks[i].depth == depth && !memcmp(b2l_stacks[i].f, f, depth * sizeof(f[0]))) { slot = i; break; }
    }
    if (slot == B2L_STK_SLOTS) {
        if (b2l_stack_used == B2L_STK_SLOTS) return false;
        slot = b2l_stack_used++;
        memcpy(b2l_stacks[slot].f, f, depth * sizeof(f[0]));
        b2l_stacks[slot].depth = depth;
        b2l_stacks[slot].count = 0;
        b2l_stacks[slot].first = ms;
        b2l_stacks[slot].waits = 0;
    }
    b2l_stacks[slot].count++;
    b2l_stacks[slot].waits += b2l_stack_waited;
    return true;
}

/*
 * Round 140: launch [on | off] on the USB console. What the main thread of an
 * app does in the first three seconds after it starts, with the sampler above
 * every 10 ms, and what the disk read in that time: opening an app that is not
 * in memory takes 1.2 to 2.3 s on this phone (boot 143), most of it inside the
 * app, and nothing else says where. Off, and with no thread, until it is asked
 * for; one app at a time, one that starts meanwhile is not followed.
 * Round 141: launch NAME, the same of a program that runs already, for the next
 * three seconds and every 4 ms: `stack` shows where a thread last entered the
 * kernel, this where it is.
 *   B2L LAUNCH: NAME: N samples in T ms, W waiting; disk: R reads, K KB, D ms
 *   B2L STACK: ... as above, with t= the time each was first seen
 */
#define B2L_LAUNCH_MS   3000u
#define B2L_LAUNCH_STEP 10u
#define B2L_LAUNCH_NOW_STEP 4u                  /* three seconds of these fit the table of stacks */
/*
 * Round 142: the same sampler by itself, for the half second to the page of the
 * widgets. When the last finger has left and the picture has stood still for 50 ms,
 * where SpringBoard's main thread is, every 4 ms until the next picture; a smooth
 * answer costs nothing. Told after the second is over if the stop was 130 ms or more,
 * sixteen times in a boot. w= of a stack: how many of its samples were waiting there.
 *   B2L ANSWER STACKS: N samples while the picture stood still, W waiting
 */
#define B2L_ANSWER_STILL_NS     50000000ull
#define B2L_ANSWER_STACKS_MIN   20u
#define B2L_ANSWER_STACKS_TOLD  16u
#define B2L_ANSWER_STACKS_SHOW  12u
extern uint64_t b2l_fb_answer_still(void);      /* B2LFramebuffer.cpp: ns since the last picture, 0 when nobody waits for one */
static uint32_t b2l_answer_asked, b2l_answer_told;
static bool b2l_launch_on;
static uint32_t b2l_launch_made;
static uint32_t b2l_launch_busy;                /* 1: a name is there to follow */
static bool b2l_launch_now;                     /* it runs already */
static bool b2l_launch_dark;                    /* round 148: and only its threads at work, for longer (b2l_dark_look) */
static char b2l_launch_wanted[32];              /* the program's file name, cut as proc_name_address has it */
static char b2l_launch_name[32];                /* the one being followed: the thread's own */

static task_t b2l_launch_find(void)
{
    task_t task, found = TASK_NULL;
    lck_mtx_lock(&tasks_threads_lock);
    queue_iterate(&tasks, task, task_t, tasks) {
        if (task == kernel_task) continue;
        void *p = get_bsdtask_info(task);
        const char *name = p ? proc_name_address((struct proc *)p) : NULL;
        /* The last one: an older copy of the same app may still be on its way out. */
        if (name != NULL && strncmp(name, b2l_launch_name, sizeof(b2l_launch_name) - 1) == 0) found = task;
    }
    if (found != TASK_NULL) task_reference(found);
    lck_mtx_unlock(&tasks_threads_lock);
    return found;
}

static uint64_t b2l_launch_since(uint64_t from)
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time() - from, &ns);
    return ns / NSEC_PER_MSEC;
}

static void b2l_answer_profile(void)
{
    const uint64_t began = mach_absolute_time();
    uint64_t still, ms;
    uint32_t samples = 0, waits = 0, lost = 0, misses = 0;
    task_t task = TASK_NULL;
    b2l_stack_used = 0;
    strlcpy(b2l_launch_name, "SpringBoard", sizeof(b2l_launch_name));
    while ((ms = b2l_launch_since(began)) < 1000 && (still = b2l_fb_answer_still()) != 0 &&
        __atomic_load_n(&b2l_launch_busy, __ATOMIC_ACQUIRE) == 0) {
        if (still >= B2L_ANSWER_STILL_NS) {
            if (task == TASK_NULL && (task = b2l_launch_find()) == TASK_NULL) return;
            uint64_t f[B2L_STK_DEPTH];
            const unsigned depth = b2l_stack_sample(task, f);
            if (depth == 0) {
                misses++;
            } else {
                samples++;
                waits += b2l_stack_waited;
                if (!b2l_stack_count(f, depth, (uint32_t)ms)) lost++;
            }
        }
        delay_for_interval(B2L_LAUNCH_NOW_STEP, NSEC_PER_MSEC);
    }
    if (samples >= B2L_ANSWER_STACKS_MIN) {
        b2l_answer_told++;
        b2l_early_trace("B2L ANSWER STACKS: %u samples while the picture stood still, %u waiting\n", samples, waits);
        b2l_stack_times = true;
        b2l_stack_report(task, "SpringBoard", samples, lost, misses, B2L_ANSWER_STACKS_SHOW);
    }
    if (task != TASK_NULL) task_deallocate(task);
}

static bool b2l_launch_work(void)
{
    return __atomic_load_n(&b2l_launch_busy, __ATOMIC_ACQUIRE) != 0 || __atomic_load_n(&b2l_answer_asked, __ATOMIC_ACQUIRE) != 0;
}

static void b2l_launch_thread(void *arg __unused, wait_result_t result __unused)
{
    for (;;) {
        if (!b2l_launch_work()) {
            assert_wait((event_t)&b2l_launch_busy, THREAD_UNINT);
            if (b2l_launch_work()) clear_wait(current_thread(), THREAD_AWAKENED);
            else (void)thread_block(THREAD_CONTINUE_NULL);
            continue;
        }
        if (__atomic_exchange_n(&b2l_answer_asked, 0, __ATOMIC_ACQ_REL) != 0 && __atomic_load_n(&b2l_launch_busy, __ATOMIC_ACQUIRE) == 0)
            b2l_answer_profile();
        if (__atomic_load_n(&b2l_launch_busy, __ATOMIC_ACQUIRE) == 0) continue;
        strlcpy(b2l_launch_name, b2l_launch_wanted, sizeof(b2l_launch_name));
        const uint64_t began = mach_absolute_time();
        uint64_t before[21], after[21], ms = 0;
        uint32_t samples = 0, waits = 0, lost = 0, misses = 0;
        task_t task = TASK_NULL;
        const bool dark = b2l_launch_dark;
        b2l_ufs_disk_perf(before);
        b2l_stack_used = 0;
        b2l_stack_busy_only = dark;
        while ((ms = b2l_launch_since(began)) < (dark ? B2L_DARK_MS : B2L_LAUNCH_MS)) {
            if (task == TASK_NULL) task = b2l_launch_find();
            if (task != TASK_NULL) {
                uint64_t f[B2L_STK_DEPTH];
                unsigned depth = b2l_stack_sample(task, f);
                if (depth == 0) {
                    misses++;
                } else {
                    samples++;
                    waits += b2l_stack_waited;
                    if (!b2l_stack_count(f, depth, (uint32_t)ms)) lost++;
                }
            }
            delay_for_interval(b2l_launch_now && !dark ? B2L_LAUNCH_NOW_STEP : B2L_LAUNCH_STEP, NSEC_PER_MSEC);
        }
        b2l_stack_busy_only = false;
        b2l_ufs_disk_perf(after);
        uint64_t ns = 0;
        absolutetime_to_nanoseconds(after[2] - before[2], &ns);
        if (dark)
            b2l_early_trace("B2L DARK: %s: %u samples in %llu ms, %u at work\n", b2l_launch_name, samples + misses, ms, samples);
        else
            b2l_early_trace("B2L LAUNCH: %s: %u samples in %llu ms, %u waiting; disk: %llu reads, %llu KB, %llu ms\n",
                b2l_launch_name, samples, ms, waits, after[0] - before[0], (after[1] - before[1]) >> 10, ns / NSEC_PER_MSEC);
        b2l_stack_times = true;
        b2l_stack_report(task, b2l_launch_name, samples, lost, misses, dark ? B2L_ANSWER_STACKS_SHOW : B2L_STK_SHOW);
        if (task != TASK_NULL) task_deallocate(task);
        __atomic_store_n(&b2l_launch_busy, 0, __ATOMIC_RELEASE);
    }
}

/* bsd/kern/b2l_exec_gpu_ui.h: an app is about to start. */
void b2l_launch_starts(const char *path);
void b2l_launch_starts(const char *path)
{
    if (!b2l_launch_on || __atomic_load_n(&b2l_launch_busy, __ATOMIC_ACQUIRE) != 0) return;
    const char *name = path;
    for (const char *c = path; *c; c++)
        if (*c == '/') name = c + 1;
    strlcpy(b2l_launch_wanted, name, sizeof(b2l_launch_wanted));
    b2l_launch_now = b2l_launch_dark = false;
    __atomic_store_n(&b2l_launch_busy, 1, __ATOMIC_RELEASE);
    thread_wakeup((event_t)&b2l_launch_busy);
}

/* The console's: 1 on, 0 off, -1 only to know. It says what it is now; the table is one, so not with b2l_stack=1. */
static bool b2l_launch_make(void)
{
    int stacks = 0;
    uint32_t made = __atomic_load_n(&b2l_launch_made, __ATOMIC_ACQUIRE);
    if (made != 0) return made == 1;
    (void)PE_parse_boot_argn("b2l_stack", &stacks, sizeof(stacks));
    if (!__atomic_compare_exchange_n(&b2l_launch_made, &made, stacks ? 2 : 1, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return made == 1;
    if (stacks) return false;
    thread_t thread;
    if (kernel_thread_start(b2l_launch_thread, NULL, &thread) != KERN_SUCCESS) {
        __atomic_store_n(&b2l_launch_made, 2, __ATOMIC_RELEASE);
        return false;
    }
    thread_deallocate(thread);
    return true;
}
/* B2LFramebuffer.cpp: the last finger has left. */
void b2l_answer_watch(void);
void b2l_answer_watch(void)
{
    if (__atomic_load_n(&b2l_answer_told, __ATOMIC_RELAXED) >= B2L_ANSWER_STACKS_TOLD || !b2l_launch_make()) return;
    __atomic_store_n(&b2l_answer_asked, 1, __ATOMIC_RELEASE);
    thread_wakeup((event_t)&b2l_launch_busy);
}
int b2l_launch_set(int on);
int b2l_launch_set(int on)
{
    if (on >= 0) b2l_launch_on = on == 1 && b2l_launch_make();
    return b2l_launch_on;
}
/* The program of this name, from now on; false while another one is followed. */
static int b2l_launch_follow_as(const char *name, bool dark)
{
    if (!b2l_launch_make() || __atomic_load_n(&b2l_launch_busy, __ATOMIC_ACQUIRE) != 0) return 0;
    strlcpy(b2l_launch_wanted, name, sizeof(b2l_launch_wanted));
    b2l_launch_now = true;
    b2l_launch_dark = dark;
    __atomic_store_n(&b2l_launch_busy, 1, __ATOMIC_RELEASE);
    thread_wakeup((event_t)&b2l_launch_busy);
    return 1;
}
int b2l_launch_follow(const char *name);
int b2l_launch_follow(const char *name) { return b2l_launch_follow_as(name, false); }

/* Of the busiest of a window, busiest first: true when this one is followed now. The display has to have been off for
 * the whole window, or what is seen is the work of a phone that was in use. */
extern int b2l_fb_display_is_off(void);
static bool b2l_dark_look(const char *name, int pid, uint64_t ns)
{
    static char seen[B2L_DARK_PROGRAMS][20];
    static unsigned count, windows;
    static uint64_t window;
    if (window != b2l_cputop_last_abs) {        /* once a window */
        window = b2l_cputop_last_abs;
        windows = b2l_fb_display_is_off() ? windows + 1 : 0;
    }
    if (windows < 3 || pid <= 0 || ns < B2L_DARK_BUSY_NS || count == B2L_DARK_PROGRAMS) return false;
    for (unsigned i = 0; i < count; i++)
        if (strncmp(seen[i], name, sizeof(seen[i])) == 0) return false;
    if (!b2l_launch_follow_as(name, true)) return false;
    strlcpy(seen[count++], name, sizeof(seen[0]));
    return true;
}

static void b2l_kernel_threads_report(void)
{
    static struct { uint64_t id, total; } prev[B2L_KTHREADS], next[B2L_KTHREADS];
    static unsigned prev_count, lines;
    struct { uint64_t id, delta; uintptr_t at; char name[24]; } top[B2L_CPUTOP_SHOW];
    unsigned shown = 0, count = 0;
    thread_t th;
    if (lines >= B2L_KTHREADS_LINES || (lines >= 8 && !b2l_fb_display_is_off())) return;  /* most of them for the dark */
    memset(top, 0, sizeof(top));
    task_lock(kernel_task);
    queue_iterate(&kernel_task->threads, th, thread_t, task_threads) {
        if (count == B2L_KTHREADS) break;
        if (th->state & TH_IDLE) continue;
        struct recount_times_mach t = recount_thread_times(th);
        const uint64_t id = thread_tid(th), total = t.rtm_user + t.rtm_system;
        uint64_t before = 0;
        for (unsigned i = 0; i < prev_count; i++)
            if (prev[i].id == id) { before = prev[i].total; break; }
        next[count].id = id;
        next[count++].total = total;
        const uint64_t delta = total > before ? total - before : 0;
        if (delta == 0 || (shown == B2L_CPUTOP_SHOW && delta <= top[shown - 1].delta)) continue;
        unsigned at = shown < B2L_CPUTOP_SHOW ? shown++ : shown - 1;
        for (; at > 0 && top[at - 1].delta < delta; at--) top[at] = top[at - 1];
        char name[B2L_STK_NAME] = { 0 };
        thread_get_thread_name(th, name);
        name[sizeof(name) - 1] = 0;
        top[at].id = id;
        top[at].delta = delta;
        top[at].at = (uintptr_t)th->continuation & 0x0000007fffffffffull;       /* without its signature */
        strlcpy(top[at].name, name, sizeof(top[at].name));
    }
    task_unlock(kernel_task);
    const bool first = prev_count == 0;
    memcpy(prev, next, count * sizeof(next[0]));
    prev_count = count;
    if (first) return;
    lines++;
    char line[512];
    int used = snprintf(line, sizeof(line), "B2L KTHREADS: %u, anchor=0x%llx:", count,
        (unsigned long long)((uintptr_t)&b2l_pcs_report & 0x0000007fffffffffull));
    for (unsigned i = 0; i < shown && used > 0 && (size_t)used < sizeof(line) - 60; i++) {
        uint64_t ns = 0;
        absolutetime_to_nanoseconds(top[i].delta, &ns);
        used += top[i].name[0] ?
            snprintf(line + used, sizeof(line) - (size_t)used, " %s=%llu", top[i].name, ns / 1000000) :
            snprintf(line + used, sizeof(line) - (size_t)used, " %llu@%llx=%llu", top[i].id, (unsigned long long)top[i].at, ns / 1000000);
    }
    b2l_early_trace("%s\n", line);
}

static void b2l_stack_thread(void *arg __unused, wait_result_t result __unused)
{
    int enabled = 0;
    (void)PE_parse_boot_argn("b2l_stack", &enabled, sizeof(enabled));
    if (!enabled) return;
    char app[20] = "MobileNotes";
    char given[20] = { 0 };
    if (PE_parse_boot_argn("b2l_pcs_app", given, sizeof(given)) && given[0]) strlcpy(app, given, sizeof(app));
    (void)PE_parse_boot_argn("b2l_stack_thread", b2l_stack_want, sizeof(b2l_stack_want));
    b2l_stack_want[sizeof(b2l_stack_want) - 1] = 0;
    task_t task = TASK_NULL;
    uint32_t samples = 0, lost = 0, misses = 0, tick = 0;
    uint64_t window = mach_absolute_time();
    for (;;) {
        delay_for_interval(B2L_STK_MS, NSEC_PER_MSEC);
        if (task == TASK_NULL && (tick++ % 50) == 0) task = b2l_stack_find(app, sizeof(app));
        if (task != TASK_NULL) {
            uint64_t f[B2L_STK_DEPTH];
            unsigned depth = b2l_stack_sample(task, f);
            if (depth == 0) {
                misses++;
            } else {
                samples++;
                if (!b2l_stack_count(f, depth, 0)) lost++;
            }
        }
        uint64_t ns = 0;
        absolutetime_to_nanoseconds(mach_absolute_time() - window, &ns);
        if (ns >= 30ull * NSEC_PER_SEC) {
            b2l_stack_report(task, app, samples, lost, misses, B2L_STK_SHOW);
            b2l_stack_used = 0;
            samples = lost = misses = 0;
            window = mach_absolute_time();
            /* Look the app up again each window: it may have quit or restarted. */
            if (task != TASK_NULL) { task_deallocate(task); task = TASK_NULL; }
            tick = 0;
        }
    }
}
/* Estimate the current CPU's core clock from a dependent add chain of
 * 1,048,576 single-cycle instructions timed by the generic timer. No PMU or
 * clock-management register is touched. The value is the clock of whichever
 * CPU runs the reporter at that moment; successive lines sample others. */
static uint64_t b2l_cpu_mhz_sample(unsigned*cpu)
{
    uint64_t x=0,ns=0;
    disable_preemption();
    *cpu=(unsigned)cpu_number();
    uint64_t began=mach_absolute_time();
#if defined(__arm64__)
    for(unsigned i=0;i<65536;i++){
        __asm__ volatile(
            "add %0,%0,#1\n\tadd %0,%0,#1\n\tadd %0,%0,#1\n\tadd %0,%0,#1\n\t"
            "add %0,%0,#1\n\tadd %0,%0,#1\n\tadd %0,%0,#1\n\tadd %0,%0,#1\n\t"
            "add %0,%0,#1\n\tadd %0,%0,#1\n\tadd %0,%0,#1\n\tadd %0,%0,#1\n\t"
            "add %0,%0,#1\n\tadd %0,%0,#1\n\tadd %0,%0,#1\n\tadd %0,%0,#1"
            :"+r"(x));
    }
#endif
    uint64_t elapsed=mach_absolute_time()-began;
    enable_preemption();
    absolutetime_to_nanoseconds(elapsed,&ns);
    return ns&&x==65536ull*16?(65536ull*16*1000)/ns:0;
}
static struct b2l_log_writer disk_writer;
static uint32_t start_state;
static uint64_t flush_failures;
static int last_error;
void b2l_log_append(char c){b2l_log_ring_append(&console_ring,(uint8_t)c);}
void b2l_log_append_bytes(const void*p,size_t n){b2l_log_ring_append_bytes(&console_ring,p,n);}
uint64_t b2l_log_console_end(void){return b2l_log_ring_end(&console_ring);}
int b2l_log_console_read(uint64_t position,uint8_t*byte){return b2l_log_ring_read(&console_ring,position,byte);}
/* Round 140: how the disk serves (b2l_ufs_queue.h). Counts since the start; the longest ones since the last line. */
static uint64_t b2l_ufs_us(uint64_t ticks){uint64_t ns=0;absolutetime_to_nanoseconds(ticks,&ns);return ns/1000;}
static void b2l_ufs_report(void)
{
    uint64_t p[21];b2l_ufs_disk_perf(p);
    if(!p[0])return;        /* the queue is off */
    b2l_early_trace("B2L UFS PERF: %llu reads, %llu MB, %llu us each, longest %llu; %llu writes, %llu MB, %llu us, longest %llu; %llu flushes, %llu us, longest %llu, %llu not needed\n",
        p[0],p[1]>>20,b2l_ufs_us(p[2])/p[0],b2l_ufs_us(p[14]),p[3],p[4]>>20,p[3]?b2l_ufs_us(p[5])/p[3]:0,b2l_ufs_us(p[15]),
        p[6],p[6]?b2l_ufs_us(p[7])/p[6]:0,b2l_ufs_us(p[16]),p[8]);
    b2l_early_trace("B2L UFS PERF: %llu commands at once at most; %llu waits for a slot (%llu ms); %llu requests handed to a thread (%llu found the list full), %llu began or ended inside a block; %llu interrupts, %llu ends without one, %llu errors\n",
        p[17],p[9],b2l_ufs_us(p[10])/1000,p[18],p[19],p[20],p[11],p[12],p[13]);
}
static void b2l_log_worker(void*argument __unused,wait_result_t result __unused)
{
    unsigned reports=0,ticks=0;
    bool clocks_reported=false;
    static uint8_t pages[128*1024] __attribute__((aligned(4096)));
    int resumed=b2l_log_writer_resume(&disk_writer,pages,sizeof(pages));
    b2l_early_trace("B2L LOG: this start is epoch %llu, from record %llu of the region (%d): the starts before it stay until it comes round\n",
        disk_writer.epoch,disk_writer.record_index,resumed);
    for(;;){
        /* For the first 300 s, drain every second and leave a TICK line, so
         * the last line on disk dates a stall to within about one second. */
        uint64_t up=0;absolutetime_to_nanoseconds(mach_absolute_time(),&up);up/=NSEC_PER_SEC;
        bool early=up<300;
        if(early)b2l_early_trace("B2L TICK sec=%llu\n",up);
        /* Once, after SMP bring-up and before the UI loads the CPUs. */
        if(!clocks_reported&&up>=20){clocks_reported=true;b2l_cpu_clock_report();}
        int err=b2l_log_writer_drain(&disk_writer,&console_ring,128);
        if(err){__atomic_fetch_add(&flush_failures,1,__ATOMIC_RELAXED);__atomic_store_n(&last_error,err,__ATOMIC_RELAXED);}
        /* Outside every storage lock/callback. One bounded progress line per
         * ~30s distinguishes an awake scheduler from silent EL0 execution. */
        if(early){if(++ticks<5)goto sleep;ticks=0;}
        if(++reports==6){
            uint64_t v[4];b2l_arm64e_compat_snapshot(v);reports=0;
            /* Round 136: all eight numbers were zero in every line of boot 139 (nothing is emulated any more);
             * the line is written only when one of them is not. */
            uint64_t perf[6];b2l_arm64e_perf_snapshot(perf);
            uint64_t elided[2];b2l_arm64e_precompiled_snapshot(elided);
            if(perf[0]|perf[1]|perf[2]|perf[3]|perf[4]|perf[5]|elided[0]|elided[1]){
                b2l_early_trace("B2L EMU PERF: samples=%llu wrapper_ns=%llu vm_ns=%llu hash_ns=%llu paired=%llu pair_fallback=%llu elided=%llu lookups=%llu\n",
                    perf[0],perf[1],perf[2],perf[3],perf[4],perf[5],elided[0],elided[1]);
            }
            b2l_diag_progress();
            uint64_t ns=0;absolutetime_to_nanoseconds(mach_absolute_time(),&ns);
            unsigned cpu=0;uint64_t mhz=b2l_cpu_mhz_sample(&cpu);
            b2l_early_trace("B2L LIVE: traps=%llu done=%llu pid=%llu pc=0x%llx flush_errors=%llu last_error=%d sec=%llu pacga=%s cpu=%u mhz=%llu\n",
                v[0],v[1],v[2],v[3],__atomic_load_n(&flush_failures,__ATOMIC_RELAXED),__atomic_load_n(&last_error,__ATOMIC_RELAXED),ns/1000000000,b2l_arm64e_pacga_name(),cpu,mhz);
            uint64_t swaps[7];b2l_fb_swap_snapshot(swaps);uint64_t gap_ns=0,copy_total_ns=0,copy_max_ns=0;
            absolutetime_to_nanoseconds(swaps[1],&gap_ns);
            absolutetime_to_nanoseconds(swaps[5],&copy_total_ns);
            absolutetime_to_nanoseconds(swaps[6],&copy_max_ns);
            /* (round 136: without temps= and sent_mhz=, -1 and 0 since the clocks moved to B2L ACPM's own line) */
            b2l_early_trace("B2L FRAMES: swaps=%llu max_gap_ms=%llu gaps_over_2s=%llu copies=%llu copy_total_ms=%llu copy_max_ms=%llu\n",
                swaps[0],gap_ns/1000000,swaps[2],swaps[4],copy_total_ns/1000000,copy_max_ns/1000000);
            uint64_t pace[6];b2l_fb_pace_snapshot(pace);
            if(pace[4]>=500)b2l_early_trace("B2L FRAMES: while something moved (%llu ms): %llu.%llu pictures a second; %llu on time, %llu a refresh late, %llu two or three, %llu more\n",
                pace[4],pace[5]/10,pace[5]%10,pace[0],pace[1],pace[2],pace[3]);
            uint64_t late[11];b2l_fb_pace_causes(pace,late);
            if(pace[4]>=500)b2l_early_trace("B2L FRAMES: of the late ones %llu were begun late (%llu ms), %llu waited for the GPU (%llu ms) and %llu for the processor (%llu ms); without those begun late %llu.%llu pictures a second\n",
                late[0],late[3],late[1],late[4],late[2],late[5],late[6]/10,late[6]%10);
            if(pace[4]>=500)b2l_early_trace("B2L FRAMES: a picture took %llu us from asking for its page to SwapEnd, the GPU at work for %llu of them, %llu.%llu chains; the worst of the late: %llu ms after the last, %llu ms of drawing, the GPU %llu, %llu chains\n",
                late[7],late[8],late[9]/10,late[9]%10,late[10]>>48,late[10]>>32&0xffff,late[10]>>16&0xffff,late[10]&0xffff);
            struct b2l_answer answer;
            if(b2l_fb_answer_tell(&answer))b2l_early_trace("B2L ANSWER: the second after a finger left, %u times: the first picture after %llu ms, at worst %llu; the longest time without one under 42 ms %u times, under 100 %u, under 250 %u, more %u (at worst %llu ms)\n",
                answer.looked,answer.first_sum/answer.looked/NSEC_PER_MSEC,answer.first_worst/NSEC_PER_MSEC,answer.classes[0],answer.classes[1],answer.classes[2],answer.classes[3],answer.hole_worst/NSEC_PER_MSEC);
            uint64_t flips[4];
            if(b2l_fb_flip_snapshot(flips)&&flips[0])b2l_early_trace("B2L FRAMES: %llu pictures shown whole, %llu never seen (the next one was ready first), %llu queued for a refresh; %llu refreshes of the panel\n",
                flips[0]-(flips[1]<flips[0]?flips[1]:flips[0]),flips[1],flips[2],flips[3]);
            b2l_ufs_report();
            b2l_iokit_busy_report();
            b2l_cputop_report();
            b2l_pcs_report();
        }
sleep:
        assert_wait_timeout((event_t)&disk_writer,THREAD_UNINT,early?1:5,NSEC_PER_SEC);
        thread_block(THREAD_CONTINUE_NULL);
    }
}
int b2l_log_start(const struct b2l_log_sink*sink)
{
    uint32_t expected=0;
    if(!__atomic_compare_exchange_n(&start_state,&expected,1,0,__ATOMIC_ACQUIRE,__ATOMIC_RELAXED))return B2L_LOG_BAD_ARGUMENT;
    int err=b2l_log_writer_open(&disk_writer,sink);
    if(err){__atomic_store_n(&start_state,0,__ATOMIC_RELEASE);return err;}
    thread_t worker; kern_return_t kr=kernel_thread_start(b2l_log_worker,0,&worker);
    if(kr!=KERN_SUCCESS){disk_writer.active=0;__atomic_store_n(&start_state,0,__ATOMIC_RELEASE);return (int)kr;}
    thread_deallocate(worker);__atomic_store_n(&start_state,2,__ATOMIC_RELEASE);
    int pcs=0;(void)PE_parse_boot_argn("b2l_pcs",&pcs,sizeof(pcs));__atomic_store_n(&b2l_pcs_on,pcs!=0,__ATOMIC_RELAXED);
    thread_t sampler;if(kernel_thread_start(b2l_stack_thread,0,&sampler)==KERN_SUCCESS)thread_deallocate(sampler);
    return 0;
}
/*
 * Round 114. The worker above is a thread: once the kernel panics it never runs again, and boots 112 and 113 left
 * nothing about what stopped them. The panicking CPU writes the rest of the console itself, with a writer of its own
 * that goes on from what the worker last committed; a batch the worker had begun is written again, the same records.
 */
static struct b2l_log_sink panic_sink;
static struct b2l_log_writer panic_writer;
static uint32_t panic_sink_set;
void b2l_log_set_panic_sink(const struct b2l_log_sink*sink)
{panic_sink=*sink;__atomic_store_n(&panic_sink_set,1,__ATOMIC_RELEASE);}
int b2l_log_panic_flush(void)
{
    if(!__atomic_load_n(&panic_sink_set,__ATOMIC_ACQUIRE)||__atomic_load_n(&start_state,__ATOMIC_ACQUIRE)!=2)return B2L_LOG_BAD_ARGUMENT;
    if(!panic_writer.active){panic_writer=disk_writer;panic_writer.sink=panic_sink;}
    return b2l_log_writer_drain(&panic_writer,&console_ring,128);
}

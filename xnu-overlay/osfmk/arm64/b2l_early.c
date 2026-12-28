/* SPDX-License-Identifier: BSD-2-Clause
 * Allocation-free XNU-owned GOP text console, following the A5 port's early
 * console lifecycle, with geometry from boot_args instead of board constants.
 * The physical GOP alias is established in start.s. arm_vm_init supplies a
 * reserved TTBR1 alias before removing TTBR0; the serial sink uses it thereafter.
 */
#include <arm64/b2l_early.h>
#include <arm64/b2l_persistent_log.h>
#if defined(B2L)
#include <kern/misc_protos.h>
#include <kern/clock.h>
#include <kern/startup.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>
extern unsigned char iso_font[256 * 16];
static volatile uint32_t *b2l_fb;
static uint64_t b2l_fb_physical, b2l_fb_length;
static unsigned b2l_width, b2l_height, b2l_stride, b2l_scale;
static unsigned b2l_cols, b2l_rows, b2l_row, b2l_col;
static unsigned b2l_gui, b2l_console_quiet;
void b2l_early_console_policy(void){
    int quiet=0;
    (void)PE_parse_boot_argn("b2l_console_quiet",&quiet,sizeof(quiet));
    __atomic_store_n(&b2l_console_quiet,quiet==1,__ATOMIC_RELEASE);
}
void b2l_early_gui_present(void){
    __atomic_store_n(&b2l_gui,1,__ATOMIC_RELEASE);
    b2l_boot_stage("first-iosurface-presented");
}
static unsigned b2l_active, b2l_panic_owner, b2l_panic_floor;
static unsigned b2l_console_cpu(void)
{
    return (unsigned)(__builtin_arm_rsr64("MPIDR_EL1") & 0xffff) + 1;
}
extern void b2l_smp_dump(void);
extern void b2l_power_panic_recovery(void);     /* iokit/Kernel/arm/B2LPower.cpp */
extern void b2l_power_panic_unsaved(void);      /* the same */
extern void b2l_power_init(void);
extern void b2l_guard_panic(void);              /* iokit/Kernel/arm/B2LGuard.cpp */
extern void b2l_fb_panic_show(void);            /* iokit/Kernel/arm/B2LFramebuffer.cpp */

static void
b2l_clear_row(unsigned row)
{
	for (unsigned y = row * 16 * b2l_scale; y < (row + 1) * 16 * b2l_scale; ++y) {
		volatile uint32_t *line = b2l_fb + (uint64_t)y * b2l_stride / 4;
		for (unsigned x = 0; x < b2l_width; ++x) {
			line[x] = 0xff000000;
		}
	}
}

static void
b2l_newline(void)
{
	b2l_col = 0;
	b2l_row = b2l_row + 1 < b2l_rows ? b2l_row + 1 : b2l_panic_floor;
	b2l_clear_row(b2l_row);
	b2l_clear_row(b2l_row + 1 < b2l_rows ? b2l_row + 1 : b2l_panic_floor);
}

void
b2l_early_putc(char c)
{
	unsigned owner = __atomic_load_n(&b2l_panic_owner, __ATOMIC_ACQUIRE);
	if (owner && owner != b2l_console_cpu()) return;
	b2l_log_append(c);
	/* Logging always continues. Quiet startup avoids CPU rendering and
	 * scrolling for every byte; the first panic still owns the display. */
	if (!b2l_active || ((!owner) && (__atomic_load_n(&b2l_gui,__ATOMIC_ACQUIRE) ||
	    __atomic_load_n(&b2l_console_quiet,__ATOMIC_ACQUIRE)))) return;
	if (c == '\r') { b2l_col = 0; return; }
	if (c == '\n') { b2l_newline(); return; }
	if (b2l_col >= b2l_cols) b2l_newline();
	const unsigned char *glyph = iso_font + (unsigned char)c * 16;
	for (unsigned gy = 0; gy < 16; ++gy) {
		for (unsigned sy = 0; sy < b2l_scale; ++sy) {
			volatile uint32_t *line = b2l_fb +
			    (uint64_t)(b2l_row * 16 * b2l_scale + gy * b2l_scale + sy) * b2l_stride / 4 +
			    b2l_col * 8 * b2l_scale;
			for (unsigned gx = 0; gx < 8; ++gx) {
				uint32_t pixel = (glyph[gy] & (1U << gx)) ? 0xffffffff : 0xff000000;
				for (unsigned sx = 0; sx < b2l_scale; ++sx) line[gx * b2l_scale + sx] = pixel;
			}
		}
	}
	++b2l_col;
}

static void b2l_string(const char *s) { while (*s) b2l_early_putc(*s++); }

void b2l_boot_stage(const char *stage)
{
    int enabled=0;
    if(!PE_parse_boot_argn("b2l_boot_timing",&enabled,sizeof(enabled))||enabled!=1)return;
    uint64_t ns=0;absolutetime_to_nanoseconds(mach_absolute_time(),&ns);
    b2l_early_trace("B2L BOOT: ms=%llu stage=%s\n",ns/1000000,stage);
}

/* Bounded callers only: no allocation or regular printf/log locks. */
void
b2l_early_trace(const char *fmt, ...)
{
	if (!b2l_active) return;
	va_list args;
	va_start(args, fmt);
	_doprnt(fmt, &args, b2l_early_putc, 16);
	va_end(args);
	__asm__ volatile("dsb sy" ::: "memory");
}


void
b2l_early_init(const boot_args *args)
{
	uint64_t physical = args->Video.v_baseAddr & ~3ULL;
	uint64_t width = args->Video.v_width, height = args->Video.v_height;
	uint64_t stride = args->Video.v_rowBytes;
	if (!physical || width < 144 || height < 144 || width > 8192 || height > 8192 ||
	    stride < width * 4 || (stride & 3) || stride > 65536 ||
	    (args->Video.v_depth & 0xff) != 32 || stride * height > 32 * 1024 * 1024 ||
	    physical > UINT64_MAX - stride * height ||
	    (physical & 0x1fffff) + stride * height > 32 * 1024 * 1024 ||
	    physical < B2L_FB_RESERVED_BASE ||
	    physical + stride * height > B2L_FB_RESERVED_BASE + B2L_FB_RESERVED_SIZE ||
	    ((physical + stride * height + 0x1fffff) & ~0x1fffffULL) >
	    B2L_FB_RESERVED_BASE + B2L_FB_RESERVED_SIZE) return;
	b2l_fb = (volatile uint32_t *)(uintptr_t)physical;
	b2l_fb_physical = physical; b2l_fb_length = stride * height;
	b2l_width = (unsigned)width; b2l_height = (unsigned)height; b2l_stride = (unsigned)stride;
	b2l_scale = width >= 1200 ? 3 : (width >= 800 ? 2 : 1);
	b2l_cols = b2l_width / (8 * b2l_scale); b2l_rows = b2l_height / (16 * b2l_scale);
	/* Keep the first C line prominent in the upper half of the physical screen. */
	b2l_row = b2l_rows > 12 ? 10 : 0; b2l_col = 0; b2l_active = 1;
	b2l_clear_row(b2l_row);
	b2l_string("B2L XNU C ENTRY\n");
	b2l_early_trace("B2L RAM: arena=%llu MiB; bootstrap table pages=%u\n",
	    (uint64_t)args->memSize / (1024 * 1024), B2L_BOOTSTRAP_TABLE_PAGES);
}

void
b2l_early_mark(unsigned stage, const char *label)
{
	if (!b2l_active) return;
	b2l_string("B2L XNU ");
	if (stage >= 10) b2l_early_putc((char)('0' + stage / 10));
	b2l_early_putc((char)('0' + stage % 10)); b2l_string(": ");
	b2l_string(label); b2l_early_putc('\n');
	__asm__ volatile("dsb sy" ::: "memory");
}

static struct {
    unsigned claimed, ready, cpu;
    const char *message;
    uint64_t pc, lr, esr, far;
} b2l_first_fault;
void b2l_early_fault(const char *message, uint64_t pc, uint64_t lr, uint64_t esr, uint64_t far)
{
    unsigned expected = 0;
    if (!__atomic_compare_exchange_n(&b2l_first_fault.claimed, &expected, 1, 0,
            __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return;
    b2l_first_fault.cpu = b2l_console_cpu() - 1;
    b2l_first_fault.message = message;
    b2l_first_fault.pc = pc; b2l_first_fault.lr = lr;
    b2l_first_fault.esr = esr; b2l_first_fault.far = far;
    __atomic_store_n(&b2l_first_fault.ready, 1, __ATOMIC_RELEASE);
}

/* Capture typed values before panic handling starts; no foreign varargs. */
static struct {
    unsigned claimed, ready, name_space;
    int pid, signal, status;
    uint64_t code;
    char description[256];
} b2l_critical_exit;
void b2l_early_critical_exit(int pid,unsigned name_space,uint64_t code,int signal,int status,const char *description)
{
    unsigned expected=0;
    if(!__atomic_compare_exchange_n(&b2l_critical_exit.claimed,&expected,1,0,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))return;
    b2l_critical_exit.pid=pid;b2l_critical_exit.name_space=name_space;b2l_critical_exit.code=code;
    b2l_critical_exit.signal=signal;b2l_critical_exit.status=status;
    const char *source=description?description:"none";
    unsigned n=0;while(n+1<sizeof(b2l_critical_exit.description)&&source[n]){b2l_critical_exit.description[n]=source[n];n++;}
    b2l_critical_exit.description[n]=0;
    __atomic_store_n(&b2l_critical_exit.ready,1,__ATOMIC_RELEASE);
}

/* The registers that restart the phone, from here on also for a panic before IOKit has its platform expert. */
__startup_func
static void b2l_early_power(void)
{
    if (b2l_active) b2l_power_init();
}
STARTUP(EARLY_BOOT, STARTUP_RANK_FIRST, b2l_early_power);

/* The return addresses of this CPU's kernel stack, from here through the exception it came in by. Slid: the anchor is
 * where b2l_early_panic was loaded. */
static void b2l_panic_stack(void)
{
    uint64_t frame = (uint64_t)(uintptr_t)__builtin_frame_address(0);
    b2l_early_trace("B2L PANIC STACK: anchor=0x%llx", (uint64_t)(uintptr_t)&b2l_early_panic);
    for (unsigned i = 0; i < 32; ++i) {
        if (!frame || (frame & 7) || !ml_validate_nofault((vm_offset_t)frame, 16)) break;
        uint64_t next = ((const uint64_t *)(uintptr_t)frame)[0], lr = ((const uint64_t *)(uintptr_t)frame)[1];
        b2l_early_trace(i % 8 ? " %llx" : "\nB2L PANIC STACK: %llx", lr);
        if (next == frame) break;
        frame = next;
    }
    b2l_early_putc('\n');
}

/*
 * Round 114: a panic used to leave nothing: its text went to the boot framebuffer, which is not the one on the panel
 * once iOS runs, and to a log whose thread had stopped; only a forced reset was left (boots 112 and 113). Now the
 * panicking CPU saves the log itself, first with the typed fault above, then again with the panic's own message and
 * the stack, and the phone restarts into recovery by itself (b2l_panic_recovery=0: it stays halted). If the log
 * cannot be saved the text stays on the screen: for good, or (round 139) for half a minute when the log had no disk yet,
 * as in a panic early in the start, and then the phone restarts into recovery too.
 */
static void b2l_panic_record(const char *fmt, va_list *args)
{
    int saved = b2l_log_panic_flush();
    b2l_guard_panic();
    if (args) {
        va_list copy;
        va_copy(copy, *args);
        b2l_string("B2L PANIC MESSAGE: ");
        _doprnt(fmt, &copy, b2l_early_putc, 16);
        b2l_early_putc('\n');
        va_end(copy);
    }
    b2l_panic_stack();
    b2l_early_trace("B2L PANIC: end of the record (first save %d)\n", saved);
    if (b2l_log_panic_flush() && saved) {
        b2l_fb_panic_show();
        if (saved == B2L_LOG_BAD_ARGUMENT) {
            b2l_early_trace("B2L PANIC: the log has no disk yet: into recovery in half a minute\n");
            b2l_power_panic_unsaved();
        }
        return;
    }
    b2l_power_panic_recovery();
}

void
b2l_early_panic(const char *fmt, va_list *args)
{
    if (!b2l_active) return;
    /* This CPU owns the console from here on, so this thread must not be moved to another. */
    (void)ml_set_interrupts_enabled(FALSE);
    unsigned expected = 0, owner = b2l_console_cpu();
    if (!__atomic_compare_exchange_n(&b2l_panic_owner, &expected, owner, 0,
            __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return;
    b2l_row = b2l_col = 0;
    for (unsigned row = 0; row < b2l_rows; ++row) b2l_clear_row(row);
    b2l_early_trace("B2L FIRST PANIC: MPIDR=0x%x\n", owner - 1);
    /* Record and render typed fault fields, without replaying foreign varargs.
     * Native panic handling still prints its complete message below the band. */
    if (__atomic_load_n(&b2l_first_fault.ready, __ATOMIC_ACQUIRE)) {
        b2l_string(b2l_first_fault.message); b2l_early_putc('\n');
        b2l_early_trace("B2L FAULT: MPIDR=0x%x pc=0x%llx lr=0x%llx\n esr=0x%llx far=0x%llx\n",
            b2l_first_fault.cpu, b2l_first_fault.pc, b2l_first_fault.lr,
            b2l_first_fault.esr, b2l_first_fault.far);
    } else if(__atomic_load_n(&b2l_critical_exit.ready,__ATOMIC_ACQUIRE)) {
        b2l_early_trace("B2L INIT EXIT: pid=%d ns=%u code=0x%llx signal=%d status=%d\n",
            b2l_critical_exit.pid,b2l_critical_exit.name_space,b2l_critical_exit.code,
            b2l_critical_exit.signal,b2l_critical_exit.status);
        b2l_string("B2L INIT REASON: ");b2l_string(b2l_critical_exit.description);b2l_early_putc('\n');
    } else {
        b2l_string("B2L PANIC FORMAT: ");
        for (unsigned i = 0; i < 160 && fmt[i] && fmt[i] != '\n'; ++i)
            b2l_early_putc(fmt[i]);
        b2l_early_putc('\n');
    }
    if(!__atomic_load_n(&b2l_critical_exit.ready,__ATOMIC_ACQUIRE))b2l_smp_dump();
    b2l_panic_floor = b2l_row + 2 < b2l_rows / 2 ? b2l_row + 2 : b2l_rows / 2;
    b2l_row = b2l_panic_floor; b2l_col = 0;
    __asm__ volatile("dsb sy" ::: "memory");
    b2l_panic_record(fmt, args);
}

void b2l_early_relocate(uint64_t base)
{
	if (!b2l_active) return;
	b2l_fb = (volatile uint32_t *)(uintptr_t)base;
	b2l_early_mark(11, "kernel framebuffer alias live");
}
int b2l_early_range(uint64_t *physical, uint64_t *length)
{
	if (!b2l_active) return 0;
	*physical = b2l_fb_physical; *length = b2l_fb_length; return 1;
}
/* Used after VM bootstrap to attach controls to the existing mapping. */
uint64_t b2l_early_virtual(void)
{
	return b2l_active ? (uint64_t)(uintptr_t)b2l_fb : 0;
}

int b2l_early_available(void) { return b2l_active != 0; }
#endif

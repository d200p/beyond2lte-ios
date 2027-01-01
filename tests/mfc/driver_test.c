/* SPDX-License-Identifier: BSD-2-Clause
 * S10 port, round 136: bsd/dev/b2l_mfc.c and b2l_mfc_dec.c, whole, against a made-up phone (tests/test_mfc_driver.py);
 * round 151: and b2l_mfc_enc.c (tests/mfc/encoder_test.h); round 177: ten bits a sample and 4K (tests/mfc/large_scenes.h).
 *
 * The phone: the power domain, the secure monitor, the clocks, the two SysMMUs and the block's processor, each strict about
 * the order of things: a register of the domain touched before the monitor's call, or an address no table has, fails the test.
 * Memory is what makes this phone unlike the one the driver comes from: its pages lie anywhere, and the block sees RAM while
 * the CPU sees its cache, so memory here has both, and a line goes from one to the other only when the driver says so.
 * The "firmware" knows the two self-test streams by their bytes and writes a pattern for a picture; CRC-32 is made up to
 * match. What the real firmware does only the phone can tell.
 */
#include "fakekernel.h"
#include "b2l_mfc.h"
#include "b2l_mfc_slot.h"
#include "b2l_mfc_mark.h"
#include "b2l_sysmmu.h"
#include "hakios.mfc_stream.h"
#include "hakios.mfc_session.h"
#include "hakios.mfc_dev.h"
#include "hakios.mfc_selftest.h"
#include "hakios.mfc_fw.h"
#include "b2l_mfc_enc.h"
#include "b2l_mfc_enc_dev.h"

static const char *scene = "";
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d [%s]: %s\n%s", __FILE__, __LINE__, scene, #c, talk); exit(1); } } while (0)

extern volatile struct b2l_mfc_slot b2l_mfc_slot_image;
extern void test_reset_block(void), test_reset_decoder(void), test_reset_encoder(void);
char version[] = "Darwin Kernel Version of the test";

/* ---- what was said, and the order of what was done ---- */
static char talk[64 << 10];
static size_t talked;
static char order[64];
static void did(char c) { const size_t n = strlen(order); if (n + 1 < sizeof(order) && (n == 0 || order[n - 1] != c)) { order[n] = c; order[n + 1] = 0; } }
void
b2l_diag_record(const char *fmt, ...)
{
	va_list ap;
	char line[700];
	va_start(ap, fmt);
	const int n = vsnprintf(line, sizeof(line), fmt, ap);
	va_end(ap);
	CHECK(n > 0 && n < 640 && line[n - 1] == '\n' && !strncmp(line, "B2L MFC: ", 9));
	if (talked + (size_t)n + 1 < sizeof(talk)) { memcpy(talk + talked, line, (size_t)n + 1); talked += (size_t)n; }
}
#define SAID(text) (strstr(talk, text) != NULL)

static int arg_mfc, arg_enc, arg_ten, arg_4k, arg_recent, arg_hevc, arg_enc_ten;        /* -1: not given */
uint64_t max_mem = 7ull << 30;
int
PE_parse_boot_argn(const char *name, void *value, int size)
{
	CHECK(size == (int)sizeof(int));
	if (!strcmp(name, "b2l_mfc_enc")) {
		if (arg_enc < 0) return 0;
		*(int *)value = arg_enc;
		return 1;
	}
	const struct { const char *name; int set; } more[] = { { "b2l_mfc_10bit", arg_ten }, { "b2l_mfc_4k", arg_4k }, { "b2l_mfc_recent", arg_recent },
		{ "b2l_mfc_enc_hevc", arg_hevc }, { "b2l_mfc_enc_ten", arg_enc_ten } };
	for (int i = 0; i < 5; i++) if (!strcmp(name, more[i].name)) {
		if (more[i].set >= 0) *(int *)value = more[i].set;
		return more[i].set >= 0;
	}
	CHECK(!strcmp(name, "b2l_mfc"));
	if (arg_mfc < 0) return 0;
	*(int *)value = arg_mfc;
	return 1;
}
static uint64_t now_us;
uint64_t mach_absolute_time(void) { return ++now_us; }
void clock_interval_to_deadline(uint32_t n, uint32_t scale, uint64_t *deadline) { *deadline = now_us + (uint64_t)n * (scale / 1000); }
void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t * 1000; }
void delay(int us); void delay(int us) { now_us += (uint64_t)us; }
void IOSleep(unsigned ms); void IOSleep(unsigned ms) { now_us += ms * 1000ull; }
static int allocations, locked;
void *kalloc_data(size_t bytes, int flags) { (void)flags; allocations++; return calloc(1, bytes); }
void kfree_data(void *p, size_t bytes) { (void)bytes; allocations--; free(p); }
void lck_mtx_lock(int *l) { (void)l; CHECK(!locked); locked = 1; }
void lck_mtx_unlock(int *l) { (void)l; CHECK(locked); locked = 0; }
bool lck_mtx_try_lock(int *l) { (void)l; if (locked) return false; locked = 1; return true; }
int copyin(user_addr_t from, void *to, size_t bytes) { if (from == 0) return EFAULT; memcpy(to, (const void *)(uintptr_t)from, bytes); return 0; }
int copyout(const void *from, user_addr_t to, size_t bytes) { if (to == 0) return EFAULT; memcpy((void *)(uintptr_t)to, from, bytes); return 0; }
void b2l_sha256(const void *p, size_t bytes, uint8_t out[32]);
void
b2l_sha256(const void *p, size_t bytes, uint8_t out[32])
{
	uint64_t h = 0xcbf29ce484222325ull;
	for (size_t i = 0; i < bytes; i++) h = (h ^ ((const uint8_t *)p)[i]) * 0x100000001b3ull;
	for (int i = 0; i < 32; i++) { out[i] = (uint8_t)(h >> 56); h = h * 0x5851f42d4c957f2dull + 1; }
}

/* ---- memory: the CPU's view, RAM, and what both held when they last agreed ---- */
#define PAGE 16384u
#define PAGES 16384u
#define RAM_AT 0x880000000ull
struct memory { uint8_t *all, *cpu, *ram, *base, *zeroed; uint32_t bytes, first; bool live; };
static struct memory memories[160];
static uint32_t memory_count, page_next, memory_refuse;  /* refuse the n-th from now */
static uint16_t page_owner[PAGES], page_number[PAGES];
static uint64_t page_pa(uint32_t n) { return RAM_AT + (uint64_t)(n * 7919u % PAGES) * PAGE; }  /* no two neighbours together */
void *
b2l_mfc_memory(uint32_t bytes, uint8_t **memory)
{
	if (memory_refuse != 0 && --memory_refuse == 0) return NULL;
	CHECK(memory_count < 160);
	struct memory *m = &memories[memory_count++];
	m->bytes = (uint32_t)round_page(bytes);
	m->all = calloc(1, m->bytes + 4096); m->cpu = m->all + (-(uintptr_t)m->all & 4095);
	 m->ram = malloc(m->bytes); m->zeroed = calloc(1, m->bytes / 64); m->base = malloc(m->bytes);
	memset(m->ram, 0xEE, m->bytes); memcpy(m->base, m->ram, m->bytes);      /* zeroed by the CPU: RAM has the old bytes yet */
	m->first = page_next; m->live = true;
	page_next += m->bytes / PAGE;
	CHECK(page_next <= PAGES);
	for (uint32_t i = 0; i < m->bytes / PAGE; i++) {
		const uint32_t p = (uint32_t)((page_pa(m->first + i) - RAM_AT) / PAGE);
		page_owner[p] = (uint16_t)(m - memories + 1); page_number[p] = (uint16_t)i;
	}
	*memory = m->cpu;
	return m;
}
void b2l_mfc_memory_free(void *d) { struct memory *m = d; CHECK(m->live); m->live = false; }
uint64_t
b2l_mfc_memory_pa(void *d, uint32_t at)
{
	struct memory *m = d;
	CHECK(m->live);
	return at < m->bytes ? page_pa(m->first + at / PAGE) + at % PAGE : 0;
}
static uint8_t *
ram_of(uint64_t pa)
{
	if (pa < RAM_AT || pa >= RAM_AT + (uint64_t)PAGES * PAGE) return NULL;
	const uint32_t p = (uint32_t)((pa - RAM_AT) / PAGE);
	if (page_owner[p] == 0) return NULL;
	struct memory *m = &memories[page_owner[p] - 1];
	CHECK(m->live);                 /* the block reached memory the driver gave back */
	return m->ram + (uint64_t)page_number[p] * PAGE + pa % PAGE;
}
/* zeros over a line whose zeros the CPU never saw change are a write all the same */
void
host_zero(void *at, size_t bytes)
{
	memset(at, 0, bytes);
	for (uint32_t i = 0; i < memory_count; i++) {
		struct memory *m = &memories[i];
		if ((uint8_t *)at >= m->cpu && (uint8_t *)at < m->cpu + m->bytes) {
			const size_t o = (size_t)((uint8_t *)at - m->cpu);
			for (size_t l = (o + 63) / 64; (l + 1) * 64 <= o + bytes; l++) m->zeroed[l] = 1;
		}
	}
}
/* dc civac: a line the CPU changed goes to RAM; one it did not is read again from there */
void
host_line_out(uintptr_t at)
{
	for (uint32_t i = 0; i < memory_count; i++) {
		struct memory *m = &memories[i];
		if (at >= (uintptr_t)m->cpu && at < (uintptr_t)m->cpu + m->bytes) {
			const size_t o = (at - (uintptr_t)m->cpu) & ~(size_t)63;
			if (m->zeroed[o / 64]) {
				memcpy(m->ram + o, m->cpu + o, 64);
				m->zeroed[o / 64] = 0;
			} else if (memcmp(m->cpu + o, m->base + o, 64) != 0) {
				CHECK(memcmp(m->ram + o, m->base + o, 64) == 0);  /* the block wrote here under a dirty line: a picture lost */
				memcpy(m->ram + o, m->cpu + o, 64);
			} else {
				memcpy(m->cpu + o, m->ram + o, 64);
			}
			memcpy(m->base + o, m->ram + o, 64);
			return;
		}
	}
	CHECK(!"a line of no memory of ours");
}

/* ---- the file ---- */
static char file[64]; static int file_bytes, file_open, file_refuses;   /* -1: no file */
struct k_vnode { int x; };
static struct k_vnode the_file;
vfs_context_t vfs_context_kernel(void) { return &the_file; }
int
vnode_open(const char *path, int fmode, int cmode, int flags, vnode_t *vpp, vfs_context_t ctx)
{
	(void)cmode; (void)ctx;
	CHECK(!strcmp(path, B2L_MFC_MARK_PATH) && flags == VNODE_LOOKUP_NOFOLLOW && !file_open);
	if (file_refuses && (fmode & FWRITE)) return EROFS;
	if (file_bytes < 0 && !(fmode & O_CREAT)) return ENOENT;
	if (file_bytes < 0) file_bytes = 0;
	file_open = 1; *vpp = &the_file;
	return 0;
}
int vnode_close(vnode_t vp, int flags, vfs_context_t ctx) { (void)flags; (void)ctx; CHECK(vp == &the_file && file_open); file_open = 0; return 0; }
int vnode_isreg(vnode_t vp) { return vp == &the_file; }
int
vn_rdwr(enum uio_rw rw, vnode_t vp, caddr_t base, int len, long long offset, int seg, int ioflg, kauth_cred_t cred, int *resid, struct proc *p)
{
	(void)ioflg; (void)cred; (void)p;
	CHECK(vp == &the_file && offset == 0 && seg == UIO_SYSSPACE && len <= (int)sizeof(file));
	const int n = rw == UIO_WRITE ? len : len < file_bytes ? len : file_bytes;
	if (rw == UIO_WRITE) { memcpy(file, base, (size_t)n); if (n > file_bytes) file_bytes = n; did(file[0]); } else memcpy(base, file, (size_t)n);
	*resid = len - n;
	return 0;
}
int VNOP_IOCTL(vnode_t vp, u_long c, caddr_t data, int fflag, vfs_context_t ctx) { (void)ctx; CHECK(vp == &the_file && c == F_FULLFSYNC && !data && !fflag); return 0; }

/* ---- the device's node ---- */
static const struct cdevsw *device, *encoder; static int node_made, nodes_made;
static char caller[32];
int cdevsw_add(int major, const struct cdevsw *t) { CHECK(major == -1); if (device == NULL) { device = t; return 40; } CHECK(encoder == NULL); encoder = t; return 41; }
void *devfs_make_node(dev_t d, int type, int uid, int gid, int mode, const char *fmt, ...)
{ if (d >> 8 == 41) { CHECK(minor(d) == nodes_made && type == DEVFS_CHAR && mode == 0666 && !strcmp(fmt, "b2l-mfc-enc%u")); return &nodes_made + 0 * nodes_made++; }
  CHECK(d == 40 << 8 && type == DEVFS_CHAR && !uid && !gid && mode == 0666 && !strcmp(fmt, "hakios-mfc")); node_made++; return &node_made; }
void proc_selfname(char *name, int bytes) { snprintf(name, (size_t)bytes, "%s", caller); }

/* ---- the hardware ---- */
enum { PMU, TOP, CMU, MFC, MMU0, MMU1, SYS, BLOCKS };
static const uint64_t block_at[BLOCKS] = { 0x15860000, 0x1A240000, 0x18800000, 0x188D0000, 0x18890000, 0x188B0000, 0x18810000 };
static const uint32_t block_bytes[BLOCKS] = { 0x3000, 0x8000, 0x8000, 0x10000, 0x9000, 0x9000, 0x1000 };
static uint32_t reg[BLOCKS][0x10000 / 4];
static bool mapped[BLOCKS], monitor_called;
static uint64_t monitor_says, monitor_says_off;
static bool power_stays; static unsigned power_offs;
static uint32_t tlb[4096], *tlb2[4096];         /* what the SysMMUs know: the tables as they were at the last flush */
static int mmu_refuses = -1;                    /* this SysMMU does not switch on */
/* the firmware's ways */
static struct {
	bool silent, no_init, rows16, wrong, hang, wild, wrong10, blind10;      /* what goes wrong */
	bool big;                       /* the stream is large_scenes.h's */
	bool runs, instance, header, buffers, delay_none, done;
	uint32_t codec, shown_waiting, ref;     /* slots + 1 */
	struct { bool live; uint32_t y, uv, tag; } slot[32];
	uint32_t commands, pictures, faults;
} F;
#define R(b, r) reg[b][(r) / 4]
static uint8_t firmware_file[200000];

/* round 174: the block's rate and its voltage, up before its gates open and down once it has no power */
static bool fed;
static uint32_t rate_khz, rates_asked;          /* round 177: another one while it is on */
bool b2l_rate_video_at(uint32_t khz);
bool b2l_rate_video_at(uint32_t khz) { CHECK(fed && (R(PMU, 0x2604) & 1) && khz != rate_khz); rate_khz = khz; rates_asked++; return true; }
bool b2l_rate_video(bool on);
bool b2l_rate_video(bool on) { CHECK(on ? (R(TOP, 0x20A8) >> 20 & 3) != 3 || fed : !(R(PMU, 0x2604) & 1)); fed = on; rate_khz = on ? 267000 : 134000; return true; }
vm_offset_t ml_io_map(vm_offset_t pa, vm_size_t bytes);
vm_offset_t
ml_io_map(vm_offset_t pa, vm_size_t bytes)
{
	did('P');
	for (int b = 0; b < BLOCKS; b++) {
		if (block_at[b] == pa) { CHECK(bytes == block_bytes[b]); mapped[b] = true; return (vm_offset_t)reg[b]; }
	}
	CHECK(!"registers of nothing here");
	return 0;
}
static int
block_of(volatile uint8_t *p)
{
	for (int b = 0; b < BLOCKS; b++) if ((void *)(uintptr_t)p == (void *)reg[b]) {
		CHECK(mapped[b]);
		if (b != PMU && b != TOP) {     /* the domain: on, open, and its clocks running */
			CHECK((R(PMU, 0x2604) & 1) && monitor_called && monitor_says == 0);
			CHECK((R(TOP, 0x20A8) >> 20 & 3) == 3 && (R(TOP, 0x20AC) >> 20 & 3) == 3);
			if (b != CMU) for (uint32_t q = 0x300C; q <= 0x305C; q += 4) CHECK(R(CMU, q) & 2);
		}
		return b;
	}
	CHECK(!"a register of nothing");
	return 0;
}
/* the walk the hardware does, over the tables as last read */
static uint8_t *
walk(uint32_t at, bool write)
{
	CHECK(R(MMU0, 0) == 5 && R(MMU1, 0) == 5);
	const uint32_t l1 = tlb[at >> 20], l2 = (l1 & 3) == 1 ? tlb2[at >> 20][(at >> 12) & 255] : 0;
	if ((l2 & 3) != 2) {
		F.faults++;
		R(MMU0, 0x60) = 1; R(MMU0, 0x70) = at; R(MMU0, 0x78) = write ? 1u << 20 : 0;
		return NULL;
	}
	uint8_t *p = ram_of(((uint64_t)(l2 & ~0xffu)) << 4 | (at & 0xfff));
	CHECK(p != NULL);
	return p;
}
static void block_reads(uint32_t at, void *to, uint32_t n) { for (uint32_t i = 0; i < n; i++) { const uint8_t *p = walk(at + i, false); ((uint8_t *)to)[i] = p ? *p : 0; } }
static void
block_fills(uint32_t at, uint8_t v, uint32_t n)
{
	while (n != 0) {
		const uint32_t k = 4096 - (at & 4095) < n ? 4096 - (at & 4095) : n;
		uint8_t *p = walk(at, true);
		if (p != NULL) memset(p, v, k);
		at += k; n -= k;
	}
}
static void
tlb_flush(void)
{
	const uint64_t base = (uint64_t)R(MMU0, 0xC) << 12;
	for (uint32_t i = 0; i < 4096; i++) { free(tlb2[i]); tlb2[i] = NULL; tlb[i] = 0; }
	if (base == 0) return;
	const uint8_t *l1 = ram_of(base);
	CHECK(l1 != NULL && (base & 16383) == 0);
	memcpy(tlb, l1, sizeof(tlb));
	for (uint32_t i = 0; i < 4096; i++) if ((tlb[i] & 3) == 1) {
		const uint8_t *l2 = ram_of((uint64_t)(tlb[i] & ~0x3fu) << 4);
		CHECK(l2 != NULL && (tlb[i] & 0x3c) == 0);
		tlb2[i] = malloc(1024); memcpy(tlb2[i], l2, 1024);
	}
}
static void answer(uint32_t a, uint32_t error) { R(MFC, MFC_R_RISC2HOST_CMD) = a; R(MFC, MFC_R_ERROR_CODE) = error; R(MFC, 0x3C) = 1; }
static void
starts(void)
{
	static uint8_t image[sizeof(firmware_file)];
	uint32_t next[1024];
	did('R');
	CHECK(R(MFC, 0x54) == B2L_MFC_WINDOW_AT && R(MFC, 0x1070) == 0);
	block_reads(R(MFC, 0x54), image, sizeof(image));
	CHECK(memcmp(image, firmware_file, sizeof(image)) == 0);        /* in RAM, not only in the CPU's cache */
	block_reads(R(MFC, 0x54) + (1u << 20) - 4096, next, 4096);
	for (int i = 0; i < 1024; i++) CHECK(next[i] == 0);
	block_fills(R(MFC, 0x54) + (1u << 20) - 4096, 0x77, 4096);      /* its own notes: they must not be there the next time */
	F.runs = true;
	R(MFC, 0xF028) = 0x1300;
	if (!F.silent) answer(12, 0);
}
/* the unit of the test stream that the stream buffer holds, or -1; every byte after it that the firmware reads ahead is 0 */
static int large_unit(const uint8_t *got, uint32_t bytes);      /* tests/mfc/large_scenes.h */
static void large_sizes(void);
static void large_picture(uint32_t y, uint32_t uv, int unit);
static int
unit_at(uint32_t at, uint32_t bytes)
{
	const struct mfc_selftest t = mfc_selftest_of(F.codec);
	const uint32_t header = mfc_selftest_header_bytes(F.codec);
	uint8_t *got = malloc(bytes + MFC_STREAM_PAD);
	int unit = -1;
	block_reads(at, got, bytes + MFC_STREAM_PAD);
	for (uint32_t i = 0; i < MFC_STREAM_PAD; i++) CHECK(got[bytes + i] == 0);
	if (F.big && (unit = large_unit(got, bytes)) >= 0) { free(got); return unit; }
	if (bytes == header && !memcmp(got, t.stream, bytes)) unit = 100;
	for (int i = 0; i < 6; i++) {
		const uint32_t from = i == 0 ? header : t.units[i];
		if (bytes == t.units[i + 1] - from && !memcmp(got, t.stream + from, bytes)) unit = i;
	}
	free(got);
	return unit;
}
static void
shows(uint32_t s, uint32_t status)
{
	R(MFC, MFC_R_D_DISPLAY_STATUS) = status;
	R(MFC, MFC_R_D_DISPLAY_FIRST) = F.slot[s].y; R(MFC, MFC_R_D_DISPLAY_SECOND) = F.slot[s].uv; R(MFC, MFC_R_D_RET_TAG_TOP) = F.slot[s].tag;
}
static void encoder_command(uint32_t c);         /* the instances of the encoder's driver: tests/mfc/encoder_test.h */
static bool encoders_own(uint32_t c);
static uint32_t used(void) { return F.ref ? 1u << (F.ref - 1) : 0; }    /* as the phone's: a picture that only waits to be shown is not in it */
static void
command(uint32_t c)
{
	F.commands++;
	CHECK(F.runs && R(MFC, 0) == 1);
	if (c != 1 && encoders_own(c)) { encoder_command(c); return; }
	switch (c) {
	case 1:                         /* SYS_INIT */
		CHECK(R(MFC, 0xF014) == B2L_MFC_WINDOW_AT + (1u << 20) && R(MFC, 0xF018) == 0x8000);
		block_fills(R(MFC, 0xF014), 0x5a, 0x8000);
		R(MFC, 0xF000) = 0x4e181127;    /* 18-11-27 */
		answer(F.no_init ? 32 : 1, F.no_init ? 3 : 0);
		return;
	case MFC_H2R_OPEN_INSTANCE: {
		uint32_t context[1024];
		CHECK(!F.instance);
		block_reads(R(MFC, MFC_R_CONTEXT_MEM_ADDR), context, 4096);
		for (int i = 0; i < 1024; i++) CHECK(context[i] == 0);          /* cleared, and in RAM */
		block_fills(R(MFC, MFC_R_CONTEXT_MEM_ADDR), 0xc7, R(MFC, MFC_R_CONTEXT_MEM_SIZE));
		F.instance = true; F.header = F.buffers = F.done = false; F.shown_waiting = F.ref = 0;
		F.codec = R(MFC, MFC_R_CODEC_TYPE) == 17 ? 1 : 0;
		memset(F.slot, 0, sizeof(F.slot));
		R(MFC, MFC_R_RET_INSTANCE_ID) = 3;
		answer(MFC_R2H_OPEN_INSTANCE, 0);
		return;
	}
	case MFC_H2R_SEQ_HEADER:
		if (R(MFC, MFC_R_PIXEL_FORMAT) == 16) { CHECK(F.codec == 1); F.codec = 2; }      /* P010, asked for before the header */
		else CHECK(R(MFC, MFC_R_PIXEL_FORMAT) == 0);
		CHECK(F.instance && unit_at(R(MFC, MFC_R_D_CPB_ADDR), R(MFC, MFC_R_D_STREAM_SIZE)) == 100);
		F.delay_none = (R(MFC, MFC_R_D_DEC_OPTIONS) & (1u << 3)) != 0;
		R(MFC, MFC_R_D_DISPLAY_WIDTH) = 176; R(MFC, MFC_R_D_DISPLAY_HEIGHT) = 144;
		R(MFC, MFC_R_D_DISPLAY_CROP1) = R(MFC, MFC_R_D_DISPLAY_CROP2) = 0;
		R(MFC, MFC_R_D_MIN_NUM_DPB) = 2; R(MFC, MFC_R_D_MIN_NUM_MV) = 3; R(MFC, MFC_R_D_MIN_SCRATCH) = 100000;
		R(MFC, MFC_R_D_MIN_FIRST_PLANE) = 176 * 144; R(MFC, MFC_R_D_MIN_SECOND_PLANE) = 176 * 72;
		R(MFC, MFC_R_D_DECODED_NAL_SIZE) = R(MFC, MFC_R_D_STREAM_SIZE);
		R(MFC, 0xF660) = F.codec == 2 && !F.blind10 ? 2 | 2 << 16 | 2 << 19 : 1;
		if (F.codec == 2) {     /* that stream's coded picture is 192 x 160, and shown without its last 16 columns and rows */
			R(MFC, MFC_R_D_DISPLAY_WIDTH) = 192; R(MFC, MFC_R_D_DISPLAY_HEIGHT) = 160; R(MFC, MFC_R_D_DISPLAY_CROP1) = R(MFC, MFC_R_D_DISPLAY_CROP2) = 16u << 16;
			R(MFC, MFC_R_D_MIN_FIRST_PLANE) = 2 * 192 * 160; R(MFC, MFC_R_D_MIN_SECOND_PLANE) = 2 * 192 * 80;
		}
		if (F.big) large_sizes();
		F.header = true;
		answer(MFC_R2H_SEQ_DONE, 0);
		return;
	case MFC_H2R_INIT_BUFFERS:
		CHECK(F.header && !F.buffers && R(MFC, MFC_R_D_FIRST_STRIDE) == R(MFC, MFC_R_D_SECOND_STRIDE));
		CHECK(R(MFC, MFC_R_PIXEL_FORMAT) == (F.codec == 2 ? 16 : 0) && (F.codec != 2 || (R(MFC, 0xF578) | R(MFC, 0xF57C) | R(MFC, 0xF580) | R(MFC, 0xF584)) == 0));
		CHECK(R(MFC, MFC_R_D_FIRST_STRIDE) >= (uint32_t)(F.codec == 2 ? 2 : 1) * R(MFC, MFC_R_D_DISPLAY_WIDTH));
		block_fills(R(MFC, MFC_R_D_SCRATCH_ADDR), 0xa5, R(MFC, MFC_R_D_SCRATCH_SIZE));
		for (uint32_t i = 0; i < R(MFC, MFC_R_D_NUM_MV); i++) block_fills(R(MFC, MFC_R_D_MV0 + 4 * i), 0xb6, R(MFC, MFC_R_D_MV_SIZE));
		F.buffers = true;
		answer(MFC_R2H_INIT_BUFFERS, 0);
		return;
	case MFC_H2R_NAL_START:
	case MFC_H2R_LAST_FRAME: {
		const uint32_t row = F.codec == 2 ? 352 : 176, dyn = R(MFC, MFC_R_D_DYNAMIC_LOWER), stride = F.rows16 ? row : R(MFC, MFC_R_D_FIRST_STRIDE);
		uint32_t s = 0, error = 0;
		CHECK(F.buffers && !F.done && dyn != 0 && (dyn & (dyn - 1)) == 0);
		while (!(dyn & (1u << s))) s++;
		if (c == MFC_H2R_LAST_FRAME) {
			if (F.shown_waiting == 0) { F.done = true; R(MFC, MFC_R_D_DISPLAY_STATUS) = 3; answer(MFC_R2H_COMPLETE_SEQ, 0); return; }
			shows(F.shown_waiting - 1, 2); F.shown_waiting = 0;
			R(MFC, MFC_R_D_DECODED_STATUS) = 3; R(MFC, MFC_R_D_DECODED_FIRST) = 0; R(MFC, MFC_R_D_USED_LOWER) = used();
			answer(MFC_R2H_FRAME_DONE, 0);
			return;
		}
		const int unit = unit_at(R(MFC, MFC_R_D_CPB_ADDR), R(MFC, MFC_R_D_STREAM_SIZE));
		if (F.hang) return;
		if (unit < 0 || unit > (F.big ? 99 : 5)) { answer(MFC_R2H_ERR, 103); return; }
		CHECK(s + 1 != F.ref && s + 1 != F.shown_waiting);
		F.slot[s].y = R(MFC, MFC_R_D_FIRST_DPB0 + 4 * s); F.slot[s].uv = R(MFC, MFC_R_D_SECOND_DPB0 + 4 * s); F.slot[s].tag = R(MFC, MFC_R_D_PICTURE_TAG);
		if (F.ref) for (uint32_t i = 0; i < 144; i += 16) CHECK(walk(F.slot[F.ref - 1].y + i * stride, false) != NULL);     /* the reference is still there */
		if (F.big) large_picture(F.slot[s].y, F.slot[s].uv, unit);
		for (uint32_t i = 0; !F.big && i < 144; i++) block_fills(F.slot[s].y + i * stride, (uint8_t)(0x40 | unit << 1 | (i & 1)), row);
		for (uint32_t i = 0; !F.big && i < 72; i++) block_fills(F.slot[s].uv + i * stride, (uint8_t)((F.wrong || (F.wrong10 && F.codec == 2) ? 0x41 : 0x40) | unit << 1 | (i & 1)), row);
		if (F.wild) block_fills(0x90000000u, 1, 16);
		F.pictures++;
		R(MFC, MFC_R_D_DECODED_FIRST) = F.slot[s].y; R(MFC, MFC_R_D_DECODED_STATUS) = 1;
		F.ref = s + 1;
		if (F.delay_none) shows(s, 1);
		else if (F.shown_waiting) { shows(F.shown_waiting - 1, 1); F.shown_waiting = s + 1; }
		else { F.shown_waiting = s + 1; R(MFC, MFC_R_D_DISPLAY_STATUS) = 0; R(MFC, MFC_R_D_DECODED_STATUS) = 0; }
		R(MFC, MFC_R_D_USED_LOWER) = used();
		answer(MFC_R2H_FRAME_DONE, error);
		return;
	}
	case MFC_H2R_CLOSE_INSTANCE:
		CHECK(F.instance);
		F.instance = false;
		if (!F.hang) answer(MFC_R2H_CLOSE_INSTANCE, 0);
		return;
	}
	CHECK(!"a command nobody knows");
}
/* as the domain comes on, without a thing the boot chain had set; or with it */
static void
domain_fresh(bool by_the_boot_chain)
{
	for (int b = CMU; b <= SYS; b++) memset(reg[b], 0, sizeof(reg[b]));
	for (uint32_t q = 0x300C; q <= 0x305C; q += 4) R(CMU, q) = by_the_boot_chain ? 0x5004 : 0x4004;
	if (by_the_boot_chain) { R(CMU, 0x1804) = 3; R(CMU, 0x800) = 0x70000000; R(SYS, 0x104) = 0x1f; R(SYS, 0x108) = 0x11; } else R(SYS, 0x108) = 0x10;
}
uint32_t host_rd(volatile uint8_t *p, uint32_t r) { const int b = block_of(p); CHECK((r & 3) == 0 && r < block_bytes[b]); return R(b, r); }
void
host_wr(volatile uint8_t *p, uint32_t r, uint32_t v)
{
	const int b = block_of(p);
	CHECK((r & 3) == 0 && r < block_bytes[b]);
	if ((b == MMU0 || b == MMU1) && r == 0 && b - MMU0 == mmu_refuses && v == 5) v = 0;
	R(b, r) = v;
	if (b == PMU && r == 0x2600) {
		if ((v & 1) == 0 && (R(PMU, 0x2604) & 1)) {     /* everything in there is forgotten; it has to be quiet and closed */
			CHECK(!monitor_called && !F.runs && R(MMU0, 0) != 5 && R(MMU1, 0) != 5);
			if (power_stays) return;
			power_offs++;
			domain_fresh(false);
		} else if ((v & 1) && !(R(PMU, 0x2604) & 1)) monitor_called = false;
		R(PMU, 0x2604) = v & 1;
	}
	if ((b == MMU0 || b == MMU1) && r == 0x10) { CHECK(R(MMU1, 0xC) == 0 || R(MMU0, 0xC) == R(MMU1, 0xC)); if (b == MMU1 || R(MMU1, 0) == 5) tlb_flush(); }
	if ((b == MMU0 || b == MMU1) && r == 0x64) R(b, 0x60) &= ~v;
	if (b == MFC && r == 0) { if (v == 1 && !F.runs) starts(); if (v == 0) F.runs = false; }
	if (b == MFC && r == MFC_R_HOST2RISC_INT && v == 1) { R(MFC, r) = 0; command(R(MFC, MFC_R_HOST2RISC_CMD)); }
}
uint64_t
host_monitor(uint64_t f, uint64_t a, uint64_t b, uint64_t c)
{
	did('S');
	CHECK(f == 0x82000410 && a <= 1 && b == 0x18820204 && c == 2 && (R(PMU, 0x2604) & 1));
	if (a == 0) { CHECK(monitor_called); monitor_called = false; return monitor_says_off; }
	monitor_called = true;
	return monitor_says;
}
/* the test streams' CRCs for the pattern: every row of one picture, luma then chroma, each row of its own parity */
uint32_t
k_crc32(uint32_t crc, const void *p, size_t bytes)
{
	static uint32_t parity;
	const uint8_t *b = p;
	const struct mfc_selftest t = mfc_selftest_of(F.codec);
	const uint32_t n = b[0] >> 1 & 7;
	if (crc == 0) parity = 0;
	for (size_t i = 1; i < bytes; i++) if (b[i] != b[0]) return 0xbad;
	if (crc == 0xbad || (b[0] & 0xf1) != (0x40 | parity) || n > 5 || (crc != 0 && crc != t.crc[n]) || bytes != (F.codec == 2 ? 352 : 176)) return 0xbad;
	parity ^= 1;
	return t.crc[n];
}

/* ---- surfaces ---- */
struct surface { struct memory *m; uint8_t *cpu; uint32_t holds, seed, stride, yo, uvo, w, h, format, bytes; bool planes; };
static struct surface surfaces[24];
static uint32_t
surface_make(uint32_t stride, uint32_t w, uint32_t h, uint32_t rows, uint32_t format)
{
	for (uint32_t i = 1; i < 24; i++) if (surfaces[i].m == NULL) {
		struct surface *s = &surfaces[i];
		*s = (struct surface){ .stride = stride, .w = w, .h = h, .format = format, .planes = true };
		s->uvo = (uint32_t)round_page(stride * rows); s->bytes = s->uvo + (uint32_t)round_page(stride * rows / 2);
		s->m = b2l_mfc_memory(s->bytes, &s->cpu);
		return i;
	}
	CHECK(!"surfaces");
	return 0;
}
int
b2l_mfc_frame(uint32_t id, struct b2l_mfc_frame *f)
{
	CHECK(locked);
	if (id == 0 || id >= 24 || surfaces[id].m == NULL) return ENOENT;
	struct surface *s = &surfaces[id];
	if (!s->planes) return EINVAL;
	s->holds++;
	*f = (struct b2l_mfc_frame){ .hold = s, .descriptor = s->m, .memory = s->cpu, .bytes = s->bytes, .y_offset = s->yo, .uv_offset = s->uvo,
		.y_room = s->uvo - s->yo, .uv_room = s->bytes - s->uvo, .y_stride = s->stride, .uv_stride = s->stride, .width = s->w, .height = s->h,
		.format = s->format };
	return 0;
}
void b2l_mfc_frame_written(void *h) { CHECK(((struct surface *)h)->holds); ((struct surface *)h)->seed++; }
void b2l_mfc_frame_done(void *h) { CHECK(((struct surface *)h)->holds); ((struct surface *)h)->holds--; }

#include "encoder_test.h"

/* ---- the scenes ---- */
static void
fill_slot(void)
{
	uint8_t digest[32];
	for (uint32_t i = 0; i < sizeof(firmware_file); i++) firmware_file[i] = (uint8_t)(i * 31 + (i >> 8));
	b2l_mfc_slot_image.length = sizeof(firmware_file);
	b2l_sha256(firmware_file, sizeof(firmware_file), digest);
	for (uint32_t i = 0; i < sizeof(firmware_file); i++) b2l_mfc_slot_image.data[i] = firmware_file[i];
	for (int i = 0; i < 32; i++) b2l_mfc_slot_image.sha256[i] = digest[i];
}
static void
phone(const char *name)                 /* a new boot of a new phone; the file of the last one stays */
{
	scene = name;
	test_reset_block(); test_reset_decoder(); test_reset_encoder(); encoder_fresh();
	for (uint32_t i = 0; i < memory_count; i++) { free(memories[i].all); free(memories[i].ram); free(memories[i].base); free(memories[i].zeroed); }
	memset(memories, 0, sizeof(memories)); memset(page_owner, 0, sizeof(page_owner)); memset(surfaces, 0, sizeof(surfaces));
	memory_count = page_next = memory_refuse = 0;
	memset(reg, 0, sizeof(reg)); memset(mapped, 0, sizeof(mapped)); memset(&F, 0, sizeof(F));
	for (uint32_t i = 0; i < 4096; i++) { free(tlb2[i]); tlb2[i] = NULL; tlb[i] = 0; }
	monitor_called = power_stays = false; monitor_says = monitor_says_off = 0; mmu_refuses = -1; power_offs = 0; fed = false;
	domain_fresh(true);     /* the clocks not asked for */
	R(TOP, 0x20A8) = R(TOP, 0x20AC) = 0x200000;
	device = encoder = NULL; node_made = nodes_made = 0; talked = 0; talk[0] = 0; order[0] = 0; arg_mfc = arg_enc = -1; file_refuses = 0; allocations = 0;
	arg_ten = arg_4k = arg_recent = arg_hevc = arg_enc_ten = -1; rate_khz = rates_asked = 0;
	snprintf(caller, sizeof(caller), "videocodecd");
	fill_slot();
}
static bool untouched(void) { for (int b = 0; b < BLOCKS; b++) if (mapped[b]) return false; return !monitor_called; }
static int dopen(void) { return device->d_open(0, 0, 0, NULL); }
static void dclose(void) { CHECK(device->d_close(0, 0, 0, NULL) == 0); CHECK(!locked); }
static int ctl(u_long cmd, void *arg) { const int e = device->d_ioctl(0, cmd, (caddr_t)arg, 0, NULL); CHECK(!locked); return e; }
static uint32_t live(void) { uint32_t n = 0; for (uint32_t i = 0; i < memory_count; i++) n += memories[i].live; return n; }
/* the words of the frames' places: how many pages the block could reach there */
static uint32_t
reachable(void)
{
	uint32_t n = 0;
	for (uint32_t mb = B2L_MFC_FRAME_AT >> 20; mb < 4096; mb++) if (tlb2[mb]) for (int i = 0; i < 256; i++) n += tlb2[mb][i] != 0;
	return n;
}
static int
session(uint32_t codec, struct hakios_mfc27_open *o)
{
	*o = (struct hakios_mfc27_open){ .abi = HAKIOS_MFC_ABI, .codec = codec, .header = (uint64_t)(uintptr_t)mfc_selftest_of(codec).stream,
		.header_bytes = mfc_selftest_header_bytes(codec) };
	return ctl(HAKIOS_MFC27_OPEN, o);
}
static int
decode(uint32_t codec, uint32_t unit, uint32_t surface, struct hakios_mfc27_decode *d)
{
	const struct mfc_selftest t = mfc_selftest_of(codec);
	const uint32_t from = unit == 0 ? mfc_selftest_header_bytes(codec) : t.units[unit];
	*d = (struct hakios_mfc27_decode){ .stream = (uint64_t)(uintptr_t)(t.stream + from), .bytes = t.units[unit + 1] - from, .tag = 1000 + unit,
		.surface = surface, .flags = unit == 0 ? HAKIOS_MFC_SYNC : 0 };
	return ctl(HAKIOS_MFC27_DECODE, d);
}
/* the picture as the CPU sees it */
static bool
picture(uint32_t surface, uint32_t unit)
{
	const struct surface *s = &surfaces[surface];
	for (uint32_t i = 0; i < 144; i++) for (uint32_t x = 0; x < 176; x++) if (s->cpu[s->yo + i * s->stride + x] != (0x40 | unit << 1 | (i & 1))) return false;
	for (uint32_t i = 0; i < 72; i++) for (uint32_t x = 0; x < 176; x++) if (s->cpu[s->uvo + i * s->stride + x] != (0x40 | unit << 1 | (i & 1))) return false;
	return true;
}

static void
test_off(void)
{
	phone("b2l_mfc=0"); file_bytes = -1; arg_mfc = 0;
	b2l_mfc_init();
	CHECK(device == NULL && untouched() && memory_count == 0 && SAID("b2l_mfc=0") && file_bytes == -1);
	phone("an empty slot"); b2l_mfc_slot_image.length = 0;
	b2l_mfc_init();
	CHECK(device == NULL && untouched() && SAID("empty"));
	phone("a broken slot"); b2l_mfc_slot_image.data[5] ^= 1;
	b2l_mfc_init();
	CHECK(device != NULL && untouched());
	CHECK(dopen() == ENXIO && untouched() && live() == 0 && SAID("not the ones that were put there") && dopen() == ENXIO);
	phone("no memory for the window"); memory_refuse = 2;
	b2l_mfc_init();
	CHECK(dopen() == ENXIO && untouched() && live() == 0);
	CHECK(dopen() == 0 && live() == 2);             /* the next one has it */
	dclose();
}

static void
test_whole(void)
{
	struct hakios_mfc27_open o, second;
	struct hakios_mfc27_decode d;
	uint32_t held[8], n = 0, seeds = 0;

	phone("a client from beginning to end"); file_bytes = -1;
	b2l_mfc_init();
	CHECK(device != NULL && node_made == 1 && untouched() && memory_count == 0 && file_bytes == -1);
	snprintf(caller, sizeof(caller), "mediaserverd");
	CHECK(dopen() == EPERM && untouched());
	snprintf(caller, sizeof(caller), "videocodecd");
	CHECK(dopen() == 0);
	CHECK(!strcmp(order, "TPSPRD"));                /* the mark, the registers of the power, the monitor, the domain's, the processor, the mark */
	CHECK(SAID("H.264 is right, in rows of multiples of 64 bytes") && SAID("its date 18-11-27") && SAID("6 right, of 6") && !SAID("no table has"));
	CHECK(F.pictures == 6 && live() == 2 && reachable() == 0 && F.faults == 0 && allocations == 0);
	CHECK(R(MMU1, 0x2024) == 0x20 && R(MMU1, 0x2028) == 0x00010300 && R(MMU1, 0x2034) == 0x00010001 && R(MMU0, 0x2004) == 0x60 && (R(MMU0, 4) >> 7 & 31) == 31);
	CHECK(dopen() == EBUSY);
	CHECK(ctl(HAKIOS_MFC27_CHECK, &(struct hakios_mfc27_check){ .surface = 1 }) == ENXIO && decode(0, 0, 1, &d) == ENXIO);
	CHECK(ctl(0x1234, &d) == ENOTTY);
	o = (struct hakios_mfc27_open){ .abi = 1 };
	CHECK(ctl(HAKIOS_MFC27_OPEN, &o) == EINVAL);
	CHECK(session(0, &o) == 0 && o.verdict == 0 && o.width == 176 && o.height == 144 && o.stride == 192 && o.plane0 == 192 * 160 && o.slots >= 2);
	CHECK(session(0, &second) == EBUSY);
	/* surfaces that will not do, each for its own reason, and none stays held */
	struct hakios_mfc27_check c = { .surface = 23 };
	CHECK(ctl(HAKIOS_MFC27_CHECK, &c) == 0 && c.why == HAKIOS_MFC_WHY_ABSENT);
	const uint32_t narrow = surface_make(176, 176, 144, 176, 0x34323076), low = surface_make(192, 176, 144, 144, 0x34323076),
	    bgra = surface_make(192, 176, 144, 176, 0x42475241);
	c.surface = narrow; CHECK(ctl(HAKIOS_MFC27_CHECK, &c) == 0 && c.why == HAKIOS_MFC_WHY_SHAPE && decode(0, 0, narrow, &d) == ENXIO);
	c.surface = low; CHECK(ctl(HAKIOS_MFC27_CHECK, &c) == 0 && c.why == HAKIOS_MFC_WHY_SHAPE);
	c.surface = bgra; CHECK(ctl(HAKIOS_MFC27_CHECK, &c) == 0 && c.why == HAKIOS_MFC_WHY_KIND);
	surfaces[bgra].planes = false; CHECK(ctl(HAKIOS_MFC27_CHECK, &c) == 0 && c.why == HAKIOS_MFC_WHY_KIND);
	CHECK(surfaces[narrow].holds == 0 && surfaces[low].holds == 0 && surfaces[bgra].holds == 0);
	/* six pictures, each shown at its own call, in order, right in the CPU's eyes and with a new seed */
	for (uint32_t i = 0; i < 8; i++) held[i] = surface_make(192, 176, 144, o.rows, i & 1 ? 0x34323066 : 0x34323076);
	for (uint32_t unit = 0; unit < 6; unit++) {
		const uint32_t s = held[n++ % 3];
		memset(surfaces[s].cpu, 0x11, surfaces[s].bytes);               /* the last owner's pixels, still in the CPU's cache */
		CHECK(decode(0, unit, s, &d) == 0);
		CHECK(d.shown == 1 && d.shown_tag == 1000 + unit && d.slot >= 0 && d.shown_slot == d.slot && !d.shown_damaged && picture(s, unit));
		CHECK(surfaces[s].seed == unit / 3 + 1 && reachable() == surfaces[s].bytes / 4096);
		seeds++;
		if (unit == 2) {        /* the reference is the block's: not to be given again */
			CHECK(d.held != 0 && surfaces[s].holds == 1 && decode(0, 3, s, &d) == EBUSY && surfaces[s].holds == 1);
		}
	}
	/* a unit that is no picture: the client's surface comes back, and the session goes on */
	d = (struct hakios_mfc27_decode){ .stream = (uint64_t)(uintptr_t)mfc_selftest_h264, .bytes = 40, .tag = 5, .surface = held[4] };
	CHECK(ctl(HAKIOS_MFC27_DECODE, &d) == EBADMSG && d.slot < 0 && surfaces[held[4]].holds == 0 && surfaces[held[4]].seed == 0);
	/* a unit larger than the stream buffer never reaches it */
	d = (struct hakios_mfc27_decode){ .stream = (uint64_t)(uintptr_t)mfc_selftest_h264, .bytes = o.stream_room + 1, .tag = 5, .surface = held[4] };
	CHECK(ctl(HAKIOS_MFC27_DECODE, &d) == EFBIG && surfaces[held[4]].holds == 0);
	d = (struct hakios_mfc27_decode){ .bytes = 40, .surface = held[4] };
	CHECK(ctl(HAKIOS_MFC27_DECODE, &d) == EFAULT && surfaces[held[4]].holds == 0);
	d = (struct hakios_mfc27_decode){ .surface = held[4], .flags = HAKIOS_MFC_DRAIN };
	CHECK(ctl(HAKIOS_MFC27_DECODE, &d) == 0 && d.finished && surfaces[held[4]].seed == 0);
	CHECK(ctl(HAKIOS_MFC27_CLOSE, NULL) == 0);
	for (uint32_t i = 0; i < 24; i++) CHECK(surfaces[i].holds == 0);
	/* HEVC: its own test first, with the mark around it; then a session */
	order[0] = 0;
	CHECK(session(1, &o) == 0 && o.stride == 192 && o.plane0 == 192 * 144 && !strcmp(order, "TD") && SAID("HEVC is right"));
	CHECK(decode(1, 0, held[5], &d) == 0 && d.shown && picture(held[5], 0) && surfaces[held[5]].holds == 1);
	dclose();                       /* the client dies: everything comes back, and the clocks go */
	CHECK(surfaces[held[5]].holds == 0 && reachable() == 0 && seeds == 6);
	for (uint32_t q = 0x300C; q <= 0x305C; q += 4) CHECK(R(CMU, q) == 0x5004);
	CHECK(R(MFC, 0) == 1 && live() == 2 + 11);
	order[0] = 0;
	CHECK(dopen() == 0 && order[0] == 0 && session(1, &o) == 0 && session(0, &o) == EBUSY);     /* nothing is done twice */
	dclose();
	/* the same phone started again: the mark says "done" */
	char mark[19]; memcpy(mark, file, 19);
	CHECK(file_bytes == 19 && mark[0] == 'D' && mark[18] == '\n');
	phone("the next boot"); b2l_mfc_init(); CHECK(device != NULL);
	phone("H.264 only"); arg_mfc = 2; b2l_mfc_init();
	CHECK(dopen() == 0 && session(1, &o) == EINVAL && session(0, &o) == 0 && F.codec == 0);
	dclose();
}

static void
test_wrong(void)
{
	struct hakios_mfc27_open o;
	struct hakios_mfc27_decode d;

	phone("the monitor refuses"); monitor_says = 0xffffffffffffffffull;
	b2l_mfc_init();
	CHECK(dopen() == ENXIO && !mapped[MFC] && !mapped[MMU0] && !mapped[CMU] && file[0] == 'D' && SAID("nothing of the block is touched"));
	order[0] = 0;
	CHECK(dopen() == ENXIO && order[0] == 0);       /* and is not asked again */
	for (int i = 0; i < 2; i++) {
		phone("a SysMMU that does not switch on"); mmu_refuses = i;
		b2l_mfc_init();
		CHECK(dopen() == ENXIO && !F.runs && F.commands == 0 && SAID("did not take its table") && R(MFC, 0) == 0);
	}
	phone("a silent firmware"); F.silent = true;
	b2l_mfc_init();
	CHECK(dopen() == ENXIO && R(MFC, 0) == 0 && R(MMU0, 0) == 3 && R(MMU1, 0) == 3 && SAID("no first answer"));
	phone("SYS_INIT refused"); F.no_init = true;
	b2l_mfc_init();
	CHECK(dopen() == ENXIO && R(MFC, 0) == 0 && R(MMU0, 0) == 3 && SAID("SYS_INIT"));
	phone("rows of 16 whatever it is told"); F.rows16 = true;
	b2l_mfc_init();
	CHECK(dopen() == 0 && F.pictures == 12 && SAID("H.264 is right, in rows of multiples of 16 bytes") && session(0, &o) == 0 && o.stride == 176);
	dclose();
	phone("wrong pictures"); F.wrong = true;
	b2l_mfc_init();
	CHECK(dopen() == ENXIO && SAID("NOT what ffmpeg decodes") && F.pictures == 12 && live() == 2 && reachable() == 0);
	phone("a block that reaches for what it was not given"); F.wild = true;
	b2l_mfc_init();
	CHECK(dopen() == 0 && SAID("a write at 0x90000000") && R(MMU0, 0x60) == 0);
	dclose();
	phone("no memory for the test's frames"); memory_refuse = 5;
	b2l_mfc_init();
	CHECK(dopen() == ENXIO && live() == 2 && reachable() == 0 && !SAID("NOT what"));
	CHECK(dopen() == 0 && live() == 2 && session(0, &o) == 0);      /* tried again, without starting the firmware twice */
	/* and in the middle of a client's film the firmware falls silent */
	const uint32_t s = surface_make(192, 176, 144, o.rows, 0x34323076), t = surface_make(192, 176, 144, o.rows, 0x34323076);
	CHECK(decode(0, 0, s, &d) == 0);
	F.hang = true;
	CHECK(decode(0, 1, t, &d) == EIO && R(MFC, 0) == 0 && R(MMU0, 0) == 3 && R(MMU1, 0) == 3 && SAID("NOT UNDERSTOOD"));
	CHECK(session(0, &o) == EIO && ctl(HAKIOS_MFC27_CLOSE, NULL) == EIO);
	dclose();
	CHECK(surfaces[s].holds == 1 && surfaces[t].holds == 1 && dopen() == ENXIO);    /* what the block had is kept from everyone */
}

/* round 171: the block without power when nobody has it */
static void
test_rest(void)
{
	struct hakios_mfc27_open o;
	struct hakios_mfc27_decode d;

	phone("video left out"); arg_mfc = 0; b2l_mfc_init();
	CHECK(b2l_mfc_rest() == -1 && b2l_mfc_rest_would() == -1 && untouched());
	for (int found_on = 0; found_on < 2; found_on++) {      /* a phone that never plays a film, as the boot chain leaves the domain */
		phone("nobody ever"); b2l_mfc_init();
		if (found_on) { R(PMU, 0x2600) = R(PMU, 0x2604) = 1; }
		CHECK(b2l_mfc_rest_would() == 1 && untouched() && b2l_mfc_rest() == 0 && untouched() && b2l_mfc_rest() == 1 && b2l_mfc_rest() == 1);
		CHECK(!(R(PMU, 0x2604) & 1) && !(R(PMU, 0x2600) & 1) && power_offs == 1 && !fed && memory_count == 0 && !F.runs && R(TOP, 0x20A8) == 0x200000 && R(TOP, 0x20AC) == 0x200000);
		order[0] = 0;
		CHECK(dopen() == 0 && !strcmp(order, "TSRD") && session(0, &o) == 0);   /* and then the first one comes: as always, and what the boot chain had set is there */
		CHECK(R(CMU, 0x1804) == 3 && R(CMU, 0x800) == 0x70000000 && R(SYS, 0x104) == 0x1f && R(SYS, 0x108) == 0x11 && R(CMU, 0x3010) == (0x5004 | 2));
		dclose();
		CHECK(R(CMU, 0x3010) == 0x5004);
	}
	/* a film, a rest, a film: the same pictures, the tests not made again */
	for (int again = 0; again < 3; again++) {
		order[0] = 0;
		CHECK(b2l_mfc_rest() == (again != 0) && dopen() == 0 && b2l_mfc_rest_would() == 0 && b2l_mfc_rest() == 0 && b2l_mfc_rest() == 0 && b2l_mfc_rest() == 0);
		CHECK(!strcmp(order, again == 0 ? "" : again == 1 ? "TSRD" : "SR"));    /* the mark only around the first return */
		CHECK(session(0, &o) == 0 && (R(PMU, 0x2604) & 1) && fed);
		const uint32_t s = surface_make(192, 176, 144, o.rows, 0x34323076);
		CHECK(decode(0, 0, s, &d) == 0 && d.shown && picture(s, 0));
		CHECK(ctl(HAKIOS_MFC27_CLOSE, NULL) == 0);
		dclose();
		CHECK(b2l_mfc_rest() == 0 && F.runs && b2l_mfc_rest() == 1 && !F.runs && power_offs == 2u + (unsigned)again && !fed && live() == 1u + (unsigned)again);    /* the pictures are the client's; the window and the tables went back */
	}
	CHECK(SAID("it runs again after a rest without power"));
	memory_refuse = 2;                              /* no memory just now: that client goes without, the next one has the block */
	order[0] = 0;
	CHECK(dopen() == ENXIO && order[0] == 0 && live() == 3 && b2l_mfc_rest() == 1 && dopen() == 0 && live() == 3 + 2 && session(0, &o) == 0);
	dclose();
	/* the monitor says no, or the power does not go: it stays on, nobody asks again, and video goes on */
	for (int how = 0; how < 2; how++) {
		phone(how ? "a power that stays" : "a monitor that says no"); b2l_mfc_init();
		CHECK(dopen() == 0); dclose();
		if (how) power_stays = true; else monitor_says_off = 7;
		CHECK(b2l_mfc_rest() == 0 && b2l_mfc_rest() == -1 && b2l_mfc_rest() == -1 && b2l_mfc_rest_would() == -1 && SAID("DID NOT GO OFF") && (R(PMU, 0x2604) & 1));
		CHECK(dopen() == 0 && session(0, &o) == 0 && F.runs);
		const uint32_t s = surface_make(192, 176, 144, o.rows, 0x34323076);
		CHECK(decode(0, 0, s, &d) == 0 && picture(s, 0));
		dclose();
		CHECK(b2l_mfc_rest() == -1 && b2l_mfc_rest() == -1 && F.runs);
	}
	/* it does not come back: software, and nothing of the domain is touched any more */
	phone("a firmware that does not start twice"); b2l_mfc_init();
	CHECK(dopen() == 0); dclose();
	CHECK(b2l_mfc_rest() == 0 && b2l_mfc_rest() == 1);
	F.silent = true;
	CHECK(dopen() == ENXIO && SAID("IT DOES NOT COME BACK") && dopen() == ENXIO && b2l_mfc_rest() == -1 && file[0] == 'D');
	phone("a monitor that opens only once"); b2l_mfc_init();
	CHECK(dopen() == 0); dclose();
	CHECK(b2l_mfc_rest() == 0 && b2l_mfc_rest() == 1);
	monitor_says = 9;
	CHECK(dopen() == ENXIO && dopen() == ENXIO);
}

static void
test_mark(void)
{
	uint8_t digest[32];
	char text[B2L_MFC_MARK_BYTES];

	b2l_sha256(version, strlen(version), digest);
	b2l_mfc_mark_make(text, B2L_MFC_MARK_TRYING, digest);
	CHECK(b2l_mfc_mark_stops(text, sizeof(text), digest) && !b2l_mfc_mark_stops(text, sizeof(text) - 1, digest));
	/* a boot that ended inside the first touch, and the next one of the same kernel */
	phone("the last try never ended"); memcpy(file, text, sizeof(text)); file_bytes = sizeof(text);
	b2l_mfc_init();
	CHECK(device == NULL && untouched() && SAID("NEVER ENDED"));
	phone("another kernel after it"); text[5] ^= 1; memcpy(file, text, sizeof(text));
	b2l_mfc_init();
	CHECK(device != NULL && !b2l_mfc_mark_stops(text, sizeof(text), digest));
	b2l_mfc_mark_make(text, B2L_MFC_MARK_DONE, digest);
	CHECK(!b2l_mfc_mark_stops(text, sizeof(text), digest));
	phone("a disk that cannot be written"); file_refuses = 1;
	b2l_mfc_init();
	CHECK(dopen() == ENXIO && untouched() && SAID("cannot be kept"));
}

static uint64_t scattered(void *ctx, uint32_t at) { (void)ctx; return RAM_AT + (at / 4096 ^ 1) * 4096ull + at % 4096; }
static uint64_t whole(void *ctx, uint32_t at) { (void)ctx; return RAM_AT + at; }
static void
test_tables(void)
{
	uint32_t *t = calloc(1, B2L_MFC_TABLE_BYTES);

	scene = "tables";
	CHECK(!b2l_sysmmu_name_tables(t, scattered, NULL) && b2l_sysmmu_name_tables(t, whole, NULL));
	CHECK(b2l_sysmmu_map(t, B2L_MFC_FRAME_AT, RAM_AT) && !b2l_sysmmu_map(t, B2L_MFC_FRAME_AT, RAM_AT));     /* taken already */
	CHECK(!b2l_sysmmu_map(t, B2L_MFC_FRAME_AT + 4096, RAM_AT + 1) && !b2l_sysmmu_map(t, B2L_MFC_FRAME_AT + 4096, 1ull << 36));
	CHECK(!b2l_sysmmu_map(t, B2L_MFC_WINDOW_AT - 4096, RAM_AT) && !b2l_sysmmu_map(t, B2L_MFC_WINDOW_AT + B2L_MFC_WINDOW_BYTES, RAM_AT));
	CHECK(!b2l_sysmmu_map(t, b2l_mfc_region_at(B2L_MFC_REGIONS), RAM_AT) && b2l_sysmmu_map(t, b2l_mfc_region_at(B2L_MFC_REGIONS) - 4096, RAM_AT));
	CHECK(*b2l_sysmmu_words(t, B2L_MFC_FRAME_AT) == 0x88000002u);
	b2l_sysmmu_unmap(t, B2L_MFC_FRAME_AT);
	CHECK(*b2l_sysmmu_words(t, B2L_MFC_FRAME_AT) == 0);
	free(t);
}

#include "encoder_scenes.h"
#include "large_scenes.h"

int
main(void)
{
	test_tables();
	test_off();
	test_whole();
	test_wrong();
	test_rest();
	test_mark();
	test_encoder();
	test_encoder_wrong();
	test_encoder_hevc();
	test_encoder_ten();
	test_ten_bits();
	test_large();
	printf("the video block's driver against a made-up phone: all right\n");
	return 0;
}

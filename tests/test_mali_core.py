#!/usr/bin/env python3
"""Run the Mali bring-up, page table and job builder against a simulated GPU.

The simulator enforces what the hardware requires: no job before the L2,
tiler and shaders report ready, no translation without a valid AS0 update, and
memory reached only through the 4-level table the code built. It executes the
clear job by decoding the descriptors, so a wrong offset leaves wrong pixels.
Device evidence that the descriptors themselves are right comes from
tools/b2l-mali-probe.c, which runs the same builder on the real GPU.
"""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
CORE = ROOT / "xnu-overlay/iokit/Kernel/arm"
TEST = r'''
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "b2l_mali_core.h"
#define MEM_PAGES 8192u
#define PA_BASE 0x880000000ull
static uint8_t *mem;
static uint8_t *pa_ptr(uint64_t pa) {
 assert(pa >= PA_BASE && pa < PA_BASE + MEM_PAGES * 4096ull);
 return mem + (pa - PA_BASE);
}
struct gpu {
 uint32_t regs[0x5000 / 4], l2, tiler, shader, irq, job_irq, reset_seen, jobs, tiler_jobs;
 uint64_t transtab; int as_valid, hang, fault_va, ignore_reset, ignore_shader;
 uint32_t mmu_irq, delays; int mmu_stall;   /* boot 91: a job waiting on its page fault */
 uint32_t reads_before_ready;
} g;
static int walk(uint64_t va, uint64_t *pa, int write) {
 uint64_t table = g.transtab;
 for (int level = 0; level < 4; level++) {
  uint64_t e = ((uint64_t *)pa_ptr(table))[(va >> (39 - 9 * level)) & 511];
  if ((e & 3) != 3) return 0;
  if (level == 3) {
   assert(e & (1ull << 10)); assert((e & (3ull << 6)) == (1ull << 6));
   assert(e & (1ull << 54)); assert(!(e & (7ull << 2)));
   *pa = (e & B2L_MALI_PT_ADDRESS) | (va & 0xfff); return 1;
  }
  table = e & B2L_MALI_PT_ADDRESS;
 }
 (void)write; return 0;
}
static int gpu_read(uint64_t va, void *p, unsigned n) {
 uint64_t pa; if (!walk(va, &pa, 0)) return 0;
 memcpy(p, pa_ptr(pa), n); return 1;
}
static int gpu_write32(uint64_t va, uint32_t v) {
 uint64_t pa; if (!walk(va, &pa, 1)) return 0;
 memcpy(pa_ptr(pa), &v, 4); return 1;
}
static int chain_read(void *ctx, uint64_t va, void *p, unsigned n) { (void)ctx; return gpu_read(va, p, n); }
/* Round 127: a chain as Panfrost makes it, with the second draw broken as boot 127's were. */
static void chain_job(uint64_t page, unsigned at, unsigned type, uint32_t status, uint64_t next, uint64_t ubos, uint64_t push) {
 uint32_t *j = (uint32_t *)pa_ptr(page) + at / 4, *d = j + (type == 7 ? 32 : 16);
 memset(j, 0, 256);
 j[0] = status; j[2] = 0x8; j[4] = 1 | type << 1 | 1u << 16; j[6] = (uint32_t)next; j[7] = (uint32_t)(next >> 32);
 if (type != 2) { d[6] = (uint32_t)ubos; d[7] = (uint32_t)(ubos >> 32); d[12] = (uint32_t)push; d[14] = 0x7000; }
}
static void chain_test(uint64_t page, uint64_t va) {
 struct b2l_mali_chain c;
 chain_job(page, 0x000, 2, 1, va + 0x100, 0, 0);                       /* write value: no draw */
 chain_job(page, 0x100, 5, 1, va + 0x200, 0x1200345000ull, 0x5000);    /* vertex */
 chain_job(page, 0x200, 7, 1, va + 0x300, 0x1200345000ull, 0x5000);    /* tiler */
 chain_job(page, 0x300, 5, 0x5a, va + 0x400, 0, 0);                    /* no tables: the one that fails */
 chain_job(page, 0x400, 7, 0, 0, 0x6000, 0);                           /* never ran */
 b2l_mali_chain_walk(chain_read, NULL, va, &c);
 assert(c.jobs == 5 && c.draws == 4 && c.no_ubos == 1 && c.no_push == 2 && c.no_state == 0);
 assert(c.found && c.position == 4 && c.type == 5 && c.status == 0x5a && c.va == va + 0x300 && c.fault == 8 && c.has_draw);
 assert(b2l_mali_draw_pointer(c.draw, B2L_MALI_DRAW_UBOS) == 0 && b2l_mali_draw_pointer(c.draw, B2L_MALI_DRAW_STATE) == 0x7000);
 chain_job(page, 0x300, 5, 1, va + 0x400, 0x1200345000ull, 0x5000);
 b2l_mali_chain_walk(chain_read, NULL, va, &c);
 assert(c.position == 5 && c.type == 7 && b2l_mali_draw_pointer(c.draw, B2L_MALI_DRAW_UBOS) == 0x6000);
 chain_job(page, 0x400, 7, 1, 0, 0x6000, 0x5000);
 b2l_mali_chain_walk(chain_read, NULL, va, &c);
 assert(!c.found && c.jobs == 5 && !c.no_ubos && !c.no_push);
 chain_job(page, 0x400, 7, 1, va, 0x6000, 0x5000);                     /* a chain that bites its tail ends */
 b2l_mali_chain_walk(chain_read, NULL, va, &c);
 assert(c.jobs == 2048 && !c.found);
 b2l_mali_chain_walk(chain_read, NULL, 0x30000000, &c);                /* not there at all */
 assert(!c.jobs && !c.found);
}
/* Round 128: the draws of a pass by what their tables hold. One page of descriptors after the jobs:
 * a state with 3 uniform buffers, 2 textures and 1 sampler; a table whose entry 1 has no address;
 * a texture with its surface and one without. */
static void look_test(uint64_t page, uint64_t va, uint64_t tables, uint64_t tva) {
 uint32_t *t = (uint32_t *)pa_ptr(tables);
 struct b2l_mali_draws p; struct b2l_mali_look l;
 memset(t, 0, 4096);
 /* +0: the state */
 t[0] = 0x9000; t[2] = 1 | 2u << 16; t[3] = 4 | 5u << 16; t[4] = 3 | 0xabc00;
 /* +0x100: uniform table, entries 0 and 2 with an address, 1 without (its size alone does not count) */
 t[64] = 3 | 0x5000u << 8; t[65] = 0; t[66] = 7; t[67] = 0; t[68] = 0; t[69] = 0x12;
 /* +0x200: textures; +0x300: the first one's surface list */
 t[128] = 2 | 1u << 4; t[132] = (uint32_t)(tva + 0x300); t[192] = 0x7000;
 t[136] = 2 | 1u << 4; t[140] = (uint32_t)(tva + 0x340);                /* a list that begins with 0 */
 for (unsigned i = 0; i < 4; i++) {
  uint32_t *j = (uint32_t *)pa_ptr(page) + i * 64, *d = j + (i & 1 ? 32 : 16);
  memset(j, 0, 256);
  j[0] = 1; j[4] = 1 | (i & 1 ? 7u : 5u) << 1; j[6] = i < 3 ? (uint32_t)(va + (i + 1) * 256) : 0;
  d[6] = (uint32_t)(tva + 0x100); d[8] = (uint32_t)(tva + 0x200); d[10] = (uint32_t)(tva + 0x400);
  d[14] = (uint32_t)tva; d[28] = (uint32_t)(tva + 0x500);
  d[20] = (uint32_t)(tva + 0x880); d[22] = (uint32_t)(tva + 0x800);    /* round 129: the varyings and their buffers */
 }
 t[320] = 6; t[322] = 0x8000;                                           /* +0x500: local storage */
 /* +0x800: five varying records (buffer in bits 0-8, format from bit 22), all read from buffer 0 but
  * the third, a constant on buffer 1; +0x880: buffer 0 an array at 0x4000, buffer 1 an array nowhere */
 for (unsigned i = 0; i < 5; i++) { t[512 + 2 * i] = 0x20u << 22; }
 t[512 + 4] = 1 | B2L_MALI_FORMAT_CONSTANT << 22;
 t[544] = 1 | 0x4000; t[548] = 1;
 uint32_t draw[32]; memcpy(draw, (uint32_t *)pa_ptr(page) + 32 + 64, sizeof(draw));
 b2l_mali_draw_look(chain_read, NULL, draw, &l);
 assert(l.ubos == 3 && l.textures == 2 && l.samplers == 1 && l.attributes == 4 && l.varyings == 5 && l.program == 0x9000);
 assert(l.ubo_zero == 2 && l.texture_zero == 2 && l.missing == 0 && l.varying_zero == 0);
 /* Round 129 (boot 129, Maps): a varying read from a buffer that has no address; and no table at all,
  * what a vertex shader joined to a first partner that reads nothing leaves the second one */
 t[512 + 6] = 1 | 0x20u << 22;
 b2l_mali_draw_look(chain_read, NULL, draw, &l);
 assert(l.varying_zero == 8 && l.missing == 0);
 t[512 + 6] = 0x20u << 22;
 draw[22] = 0;
 b2l_mali_draw_look(chain_read, NULL, draw, &l);
 assert(l.varying_zero == 0 && l.missing == B2L_MALI_NO_VARYINGS && l.texture_zero == 2);
 draw[22] = (uint32_t)(tva + 0x800); draw[20] = 0;
 b2l_mali_draw_look(chain_read, NULL, draw, &l);
 assert(l.missing == B2L_MALI_NO_VARYINGS);
 draw[20] = 0x30000000;                                                 /* buffers that are not there */
 b2l_mali_draw_look(chain_read, NULL, draw, &l);
 assert(l.missing == B2L_MALI_UNREADABLE && l.texture_zero == 2);
 /* the fragment side alone: the two tiler jobs, one kind; the address the GPU gave is in the textures */
 b2l_mali_draws_look(chain_read, NULL, va, 1u << 7, tva + 0x224, &p);
 assert(p.draws == 2 && p.kinds == 1 && p.more == 0 && p.kind[0].count == 2 && p.kind[0].first == 2);
 assert(p.kind[0].look.ubo_zero == 2 && p.kind[0].look.texture_zero == 2);
 assert(p.near_bytes == 0x24 && p.near_word == 8 && p.near_draw == 2 && p.storage[0] == 6 && p.storage[2] == 0x8000);
 assert(p.fault_job == 0);
 /* round 129: the address of a job itself (boot 129: the tiler job being shaded) names that job */
 b2l_mali_draws_look(chain_read, NULL, va, 1u << 7, va + 3 * 256, &p);
 assert(p.fault_job == 4 && p.fault_type == 7 && p.kinds == 1);
 /* in the program: word 0; far from everything: nothing */
 b2l_mali_draws_look(chain_read, NULL, va, 1u << 7, 0x9010, &p);
 assert(p.near_bytes == 0x10 && p.near_word == 0);
 b2l_mali_draws_look(chain_read, NULL, va, 1u << 7, 0x40000000, &p);
 assert(p.near_bytes == ~0ull);
 /* the vertex side, and a second kind: the last tiler job loses its tables */
 b2l_mali_draws_look(chain_read, NULL, va, 1u << 5, 0, &p);
 assert(p.draws == 2 && p.kinds == 1 && p.near_bytes == ~0ull);
 uint32_t *d = (uint32_t *)pa_ptr(page) + 3 * 64 + 32;
 d[6] = d[8] = d[10] = d[28] = 0;
 b2l_mali_draws_look(chain_read, NULL, va, 1u << 7, 0, &p);
 assert(p.draws == 2 && p.kinds == 2 && p.kind[1].first == 4 && p.kind[1].count == 1);
 assert(p.kind[1].look.missing == (B2L_MALI_NO_UBOS | B2L_MALI_NO_TEXTURES | B2L_MALI_NO_SAMPLERS | B2L_MALI_NO_STORAGE));
 d[14] = 0;
 b2l_mali_draws_look(chain_read, NULL, va, 1u << 7, 0, &p);
 assert(p.kind[1].look.missing == B2L_MALI_NO_STATE);
 d[14] = 0x30000000;                                                    /* a state that is not there */
 b2l_mali_draws_look(chain_read, NULL, va, 1u << 7, 0, &p);
 assert(p.kind[1].look.missing == B2L_MALI_UNREADABLE);
 /* more kinds than are kept: counted */
 for (unsigned i = 0; i < 12; i++) {
  uint32_t *j = (uint32_t *)pa_ptr(page) + i * 64;
  memset(j, 0, 256);
  j[0] = 1; j[4] = 1 | 7u << 1; j[6] = i < 11 ? (uint32_t)(va + (i + 1) * 256) : 0;
  j[32 + 14] = (uint32_t)(tva + 0x600 + i * 32); t[384 + i * 8] = 0x9000; t[384 + i * 8 + 2] = i + 1;
  j[32 + 10] = 0x1000; j[32 + 28] = 0x1000;
 }
 b2l_mali_draws_look(chain_read, NULL, va, 1u << 7, 0, &p);
 assert(p.draws == 12 && p.kinds == B2L_MALI_KINDS && p.more == 4 && p.kind[7].look.samplers == 8);
}
/* Decode and execute the fragment job as the hardware would. */
static int execute(uint64_t job_va) {
 uint32_t job[12], fbd[16], rtd[16];
 if (!gpu_read(job_va, job, sizeof job)) return 0;
 assert((job[4] & 1) && ((job[4] >> 1) & 0x7f) == 9 && job[4] >> 16 == 1);
 uint64_t ptr = job[10] | ((uint64_t)job[11] << 32);
 assert(ptr & 1); assert(!(ptr & 2)); assert(((ptr >> 2) & 15) == 0);
 uint64_t fbd_va = ptr & ~63ull;
 if (!gpu_read(fbd_va, fbd, sizeof fbd) || !gpu_read(fbd_va + 128, rtd, sizeof rtd)) return 0;
 uint32_t w = (fbd[8] & 0xffff) + 1, h = (fbd[8] >> 16) + 1;
 assert(fbd[10] == fbd[8]);
 assert((job[9] & 0xfff) == (w - 1) >> 4 && ((job[9] >> 16) & 0xfff) == (h - 1) >> 4);
 assert(((fbd[11] >> 9) & 15) == 8 && (fbd[11] >> 24) == 1);
 uint64_t sv = fbd[4] | ((uint64_t)fbd[5] << 32); uint16_t s[2];
 if (!gpu_read(sv, s, 4)) return 0;
 assert(s[0] == 128 && s[1] == 128);
 assert(rtd[0] >> 26 == 1 && (rtd[1] & 1) && ((rtd[1] >> 3) & 31) == 19 && ((rtd[1] >> 8) & 15) == 2);
 assert(((rtd[1] >> 16) & 0xfff) == 0x688 && (rtd[1] >> 31));
 uint64_t rt = rtd[8] | ((uint64_t)rtd[9] << 32);
 assert(rtd[11] == rtd[10] * h);
 for (uint32_t y = 0; y < h; y++) for (uint32_t x = 0; x < w; x++)
  if (!gpu_write32(rt + y * rtd[10] + x * 4, rtd[12])) return 0;
 return 1;
}
static uint32_t r(void *c, uint32_t o) {
 (void)c; assert(o < 0x5000 && !(o & 3));
 switch (o) {
 case B2L_MALI_ID: return B2L_MALI_GPU_ID;
 case B2L_MALI_L2_PRESENT: return 1;
 case B2L_MALI_TILER_PRESENT: return 1;
 case B2L_MALI_SHADER_PRESENT: return 0x770077;
 case B2L_MALI_L2_READY: return g.l2;
 case B2L_MALI_TILER_READY: return g.tiler;
 case B2L_MALI_SHADER_READY: return g.shader;
 case B2L_MALI_GPU_IRQ_RAWSTAT: return g.irq;
 case B2L_MALI_JOB_IRQ_RAWSTAT: return g.job_irq;
 case B2L_MALI_MMU_IRQ_RAWSTAT: return g.mmu_irq;
 }
 return g.regs[o / 4];
}
static void w(void *c, uint32_t o, uint32_t v) {
 (void)c; assert(o < 0x5000 && !(o & 3));
 g.regs[o / 4] = v;
 switch (o) {
 case B2L_MALI_GPU_COMMAND:
  if (v == B2L_MALI_CMD_SOFT_RESET) {
   memset(g.regs, 0, sizeof g.regs); g.l2 = g.tiler = g.shader = 0; g.as_valid = 0;
   g.irq = g.ignore_reset ? 0 : B2L_MALI_IRQ_RESET_DONE; g.reset_seen++;
  }
  break;
 case B2L_MALI_GPU_IRQ_CLEAR: g.irq &= ~v; break;
 case B2L_MALI_JOB_IRQ_CLEAR: g.job_irq &= ~v; break;
 case B2L_MALI_MMU_IRQ_CLEAR: g.mmu_irq &= ~v; break;
 case B2L_MALI_L2_PWRON: g.l2 |= v; break;
 case B2L_MALI_TILER_PWRON: assert(g.l2); g.tiler |= v; break;
 case B2L_MALI_SHADER_PWRON: assert(g.l2 && g.tiler); if (!g.ignore_shader) g.shader |= v; break;
 case B2L_MALI_SHADER_PWROFF: g.shader &= ~v; break;
 case B2L_MALI_TILER_PWROFF: assert(!g.shader); g.tiler &= ~v; break;
 case B2L_MALI_L2_PWROFF: assert(!g.shader && !g.tiler); g.l2 &= ~v; break;
 case B2L_MALI_AS0 + B2L_MALI_AS_COMMAND:
  assert(v == B2L_MALI_AS_CMD_UPDATE);
  assert((g.regs[(B2L_MALI_AS0 + B2L_MALI_AS_TRANSCFG_LO) / 4] & 15) == 6);
  g.transtab = g.regs[(B2L_MALI_AS0 + B2L_MALI_AS_TRANSTAB_LO) / 4] |
   ((uint64_t)g.regs[(B2L_MALI_AS0 + B2L_MALI_AS_TRANSTAB_HI) / 4] << 32);
  g.as_valid = 1;
  break;
 case B2L_MALI_JS0 + B2L_MALI_JS_COMMAND_NEXT: {
  assert(v == B2L_MALI_JS_START && g.shader && g.tiler && g.l2 && g.as_valid);
  uint32_t cfg = g.regs[(B2L_MALI_JS0 + B2L_MALI_JS_CONFIG_NEXT) / 4];
  assert(!(cfg & 15) && (cfg & (1u << 10)) && ((cfg >> 8) & 3) == 3 && ((cfg >> 12) & 3) == 3);
  assert(g.regs[(B2L_MALI_JS0 + B2L_MALI_JS_AFFINITY_NEXT_LO) / 4] == g.shader);
  if (g.hang) break;
  if (g.mmu_stall) {   /* the real GPU: no JOB_FAILED, the job waits on the MMU */
   g.mmu_irq |= 1u; g.regs[(B2L_MALI_AS0 + B2L_MALI_AS_FAULTSTATUS) / 4] = 0xa4002c1u;
   break;
  }
  uint64_t va = g.regs[(B2L_MALI_JS0 + B2L_MALI_JS_HEAD_NEXT_LO) / 4] |
   ((uint64_t)g.regs[(B2L_MALI_JS0 + B2L_MALI_JS_HEAD_NEXT_HI) / 4] << 32);
  g.jobs++;
  if (execute(va)) g.job_irq |= B2L_MALI_JOB_DONE(0);
  else { g.job_irq |= B2L_MALI_JOB_FAILED(0); g.regs[(B2L_MALI_JS0 + B2L_MALI_JS_STATUS) / 4] = 0x42; }
  break; }
 case B2L_MALI_JS0 + B2L_MALI_JS_STRIDE + B2L_MALI_JS_COMMAND_NEXT: {
  assert(v == B2L_MALI_JS_START && g.shader && g.tiler && g.l2 && g.as_valid);
  uint32_t cfg = g.regs[(B2L_MALI_JS0 + B2L_MALI_JS_STRIDE + B2L_MALI_JS_CONFIG_NEXT) / 4];
  assert(!(cfg & 15) && (cfg & (1u << 10)));
  uint64_t head = g.regs[(B2L_MALI_JS0 + B2L_MALI_JS_STRIDE + B2L_MALI_JS_HEAD_NEXT_LO) / 4];
  uint32_t word; assert(gpu_read(head, &word, 4));
  g.tiler_jobs++; g.job_irq |= B2L_MALI_JOB_DONE(1);
  break; }
 case B2L_MALI_JS0 + B2L_MALI_JS_COMMAND:
  assert(v == B2L_MALI_JS_HARD_STOP);
  g.job_irq |= B2L_MALI_JOB_FAILED(0);
  break;
 }
}
static void d(void *c, uint32_t us) { (void)c; (void)us; g.delays++; }
static const struct b2l_mali_io io = { NULL, r, w, d, NULL, NULL };
/* Boot 91: a delay that sleeps 88 us whatever it is asked, and a clock. */
static uint64_t clock_us;
static void d88(void *c, uint32_t us) { (void)c; (void)us; clock_us += 88; g.delays++; }
static uint64_t now(void *c) { (void)c; return clock_us; }
static const struct b2l_mali_io io_clock = { NULL, r, w, d88, now, NULL };
static uint64_t alloc_next;
static uint64_t pa_alloc(unsigned pages) { uint64_t p = alloc_next; alloc_next += pages * 4096ull; return p; }
int pass_read(void *ctx, uint64_t va, void *to, unsigned bytes) {
 if (va < 0x1000 || va - 0x1000 > 256 - bytes) return 0;
 memcpy(to, (const char *)ctx + (va - 0x1000), bytes); return 1;
}
int main(void) {
 mem = calloc(MEM_PAGES, 4096); assert(mem); alloc_next = PA_BASE;
 const unsigned W = 1440, H = 2904, S = W * 4, TABLES = 16;
 uint64_t tables = pa_alloc(TABLES), jobpa = pa_alloc(1);
 struct b2l_mali_pt pt;
 assert(!b2l_mali_pt_init(&pt, (uint64_t *)pa_ptr(tables), tables | 8, TABLES));
 assert(b2l_mali_pt_init(&pt, (uint64_t *)pa_ptr(tables), tables, TABLES));
 const uint64_t JOB = 0x10000000, RT = 0x20000000;
 assert(!b2l_mali_pt_map(&pt, JOB + 1, jobpa));
 assert(!b2l_mali_pt_map(&pt, JOB, jobpa + 1));
 assert(!b2l_mali_pt_map(&pt, 1ull << 48, jobpa));
 assert(!b2l_mali_pt_map(&pt, JOB, 1ull << 48));
 assert(b2l_mali_pt_map(&pt, JOB, jobpa));
 unsigned pages = (S * H + 4095) / 4096;
 /* Scattered backing: reverse order, so linear mapping bugs show as bad pixels. */
 uint64_t rtpa = pa_alloc(pages);
 for (unsigned i = 0; i < pages; i++)
  assert(b2l_mali_pt_map(&pt, RT + i * 4096ull, rtpa + (pages - 1 - i) * 4096ull));
 /* 16 tables hold this space (1 root + 1 L1 + 1 L2 + L3s); exhaustion is refused. */
 assert(pt.used <= TABLES);
 struct b2l_mali_pt tiny; uint64_t *tt = calloc(2, 4096);
 assert(b2l_mali_pt_init(&tiny, tt, 0x1000, 2));
 assert(!b2l_mali_pt_map(&tiny, 0, 0x2000));
 /* Unmapping clears only the leaf, so a later map of that VA reuses the tables. */
 /* Only code pages may execute; both kinds stay readable and writable. */
 uint64_t ct[512 * 4] = {0}, *leaf;
 struct b2l_mali_pt code;
 assert(b2l_mali_pt_init(&code, ct, 0x100000, 4));
 assert(b2l_mali_pt_map(&code, 0x1000, 0x5000));
 assert(b2l_mali_pt_map_code(&code, 0x2000, 0x6000));
 leaf = ct + 3 * 512;
 assert(leaf[1] & B2L_MALI_PT_EXECUTE && !(leaf[2] & B2L_MALI_PT_EXECUTE));
 /* Round 126: the tables written since they were last cleaned, and no others.
  * First everything the init zeroed, as one run; then the leaf alone for a
  * page in tables that exist, nothing for an unmap that changes nothing, and
  * the parent with the new leaf when a table is added. */
 unsigned first = 99, count = b2l_mali_pt_dirty_next(&code, &first);
 assert(count == code.used && first == 0 && code.used == 4);
 assert(b2l_mali_pt_dirty_next(&code, &first) == 0);
 assert(b2l_mali_pt_map(&code, 0x3000, 0x7000));
 assert(b2l_mali_pt_dirty_next(&code, &first) == 1 && first == 3);
 assert(b2l_mali_pt_dirty_next(&code, &first) == 0);
 b2l_mali_pt_unmap(&code, 0x9000);
 assert(b2l_mali_pt_dirty_next(&code, &first) == 0);
 b2l_mali_pt_unmap(&code, 0x3000);
 assert(leaf[3] == 0 && b2l_mali_pt_dirty_next(&code, &first) == 1 && first == 3);
 uint64_t dt[512 * 6] = {0};
 struct b2l_mali_pt grow;
 assert(b2l_mali_pt_init(&grow, dt, 0x200000, 6));
 assert(b2l_mali_pt_map(&grow, 0x1000, 0x5000));
 while (b2l_mali_pt_dirty_next(&grow, &first)) { }
 assert(b2l_mali_pt_map(&grow, 0x200000, 0x6000));      /* a second leaf table, the fifth table */
 assert(grow.used == 5);
 assert(b2l_mali_pt_dirty_next(&grow, &first) == 1 && first == 2);      /* its parent */
 assert(b2l_mali_pt_dirty_next(&grow, &first) == 1 && first == 4);      /* and itself */
 assert(b2l_mali_pt_dirty_next(&grow, &first) == 0);
 assert(b2l_mali_pt_map(&grow, 0x2000, 0x7000) && b2l_mali_pt_map(&grow, 0x201000, 0x8000));
 assert(b2l_mali_pt_dirty_next(&grow, &first) == 2 && first == 3);      /* both leaves, one run */
 assert(b2l_mali_pt_dirty_next(&grow, &first) == 0);
 assert((leaf[2] | B2L_MALI_PT_EXECUTE) == (0x6000 | B2L_MALI_PT_PAGE));
 unsigned tables_before = code.used;
 b2l_mali_pt_unmap(&code, 0x2000);
 assert(!leaf[2] && leaf[1]);
 b2l_mali_pt_unmap(&code, 0x40000000);      /* never mapped: nothing happens */
 assert(b2l_mali_pt_map(&code, 0x2000, 0x7000) && code.used == tables_before && leaf[2]);

 assert(b2l_mali_soft_reset(&io));
 assert(g.regs[B2L_MALI_SHADER_CONFIG / 4] & B2L_MALI_SC_TLS_HASH);
 assert((g.regs[B2L_MALI_JM_CONFIG / 4] >> 16) == 0xf);
 assert(b2l_mali_power_on(&io) == NULL);
 assert(b2l_mali_set_as0(&io, tables));
 for (unsigned i = 0; i < pages * 4096 / 4; i++) ((uint32_t *)pa_ptr(rtpa))[i] = 0x5aa55aa5;
 b2l_mali_clear_job(pa_ptr(jobpa), JOB, RT, W, H, S, 0xff2040c0);
 assert(b2l_mali_run_job(&io, B2L_MALI_SLOT_FRAGMENT, JOB, 1000) == 1);
 for (unsigned i = 0; i < S * H / 4; i++) {
  uint32_t v; assert(gpu_read(RT + i * 4ull, &v, 4)); assert(v == 0xff2040c0);
 }
 /* The tail of the last page lies beyond the surface and stays untouched. */
 { uint32_t v; assert(gpu_read(RT + S * H, &v, 4)); assert(v == 0x5aa55aa5); }
 assert(g.jobs == 1);

 { uint64_t chain = pa_alloc(1); assert(b2l_mali_pt_map(&pt, JOB + 0x1000, chain)); chain_test(chain, JOB + 0x1000);
   uint64_t tables = pa_alloc(1); assert(b2l_mali_pt_map(&pt, JOB + 0x2000, tables));
   look_test(chain, JOB + 0x1000, tables, JOB + 0x2000); }

 /* A job that reads an unmapped address reports the JS_STATUS fault. */
 assert(b2l_mali_run_job(&io, B2L_MALI_SLOT_FRAGMENT, 0x30000000, 1000) == 0x42);
 /* The tiler slot reports through its own interrupt bits. */
 assert(b2l_mali_run_job(&io, B2L_MALI_SLOT_TILER, JOB, 1000) == 1);
 assert(g.tiler_jobs == 1);
 /* Round 136: flush reduction is asked for with bit 14 and the count read when the job was queued, in the slot's
  * FLUSH_ID_NEXT before the start; a job not queued asks for neither and leaves the register alone. */
 assert(B2L_MALI_LATEST_FLUSH == 0x38 && B2L_MALI_JS_FLUSH_ID_NEXT == 0x70 && B2L_MALI_JS_CONFIG_REDUCE == 0x4000u);
 assert(!(g.regs[(B2L_MALI_JS0 + B2L_MALI_JS_CONFIG_NEXT) / 4] & B2L_MALI_JS_CONFIG_REDUCE));
 assert(g.regs[(B2L_MALI_JS0 + B2L_MALI_JS_FLUSH_ID_NEXT) / 4] == 0);
 assert(b2l_mali_run_job_from(&io, B2L_MALI_SLOT_FRAGMENT, JOB, 1000, 1, 0x1234) == 1);
 assert(g.regs[(B2L_MALI_JS0 + B2L_MALI_JS_CONFIG_NEXT) / 4] == (B2L_MALI_JS_CONFIG | B2L_MALI_JS_CONFIG_REDUCE));
 assert(g.regs[(B2L_MALI_JS0 + B2L_MALI_JS_FLUSH_ID_NEXT) / 4] == 0x1234);
 assert(b2l_mali_run_job_from(&io, B2L_MALI_SLOT_FRAGMENT, JOB, 1000, 0, 0x9999) == 1);
 assert(g.regs[(B2L_MALI_JS0 + B2L_MALI_JS_CONFIG_NEXT) / 4] == B2L_MALI_JS_CONFIG);
 assert(g.regs[(B2L_MALI_JS0 + B2L_MALI_JS_FLUSH_ID_NEXT) / 4] == 0x1234);
 /* A hung job is hard-stopped and reported as a timeout. */
 g.hang = 1;
 assert(b2l_mali_run_job(&io, B2L_MALI_SLOT_FRAGMENT, JOB, 100) == 0);
 /* Boot 91: counting 10 us a loop made 1 s 8.8 s; with a clock 1000 us is
  * 12 delays of 88 us (and the hard stop's wait none), not 100. */
 g.delays = 0;
 assert(b2l_mali_run_job(&io_clock, B2L_MALI_SLOT_FRAGMENT, JOB, 1000) == 0);
 assert(g.delays >= 11 && g.delays <= 13);
 g.delays = 0;
 assert(!b2l_mali_wait(&io_clock, B2L_MALI_GPU_IRQ_RAWSTAT, 1u << 30, 1u << 30, 1000));
 assert(g.delays >= 11 && g.delays <= 13);
 g.hang = 0;
 /* Boot 91: a job waiting on a page fault is stopped at once and says so,
  * with the fault's exception type, whatever the timeout. */
 g.mmu_stall = 1; g.delays = 0;
 assert(b2l_mali_run_job(&io_clock, B2L_MALI_SLOT_FRAGMENT, JOB, 1000000) == (B2L_MALI_STATUS_MMU_FAULT | 0xc1));
 assert(g.delays == 0);
 g.mmu_stall = 0; g.mmu_irq = 0;
 /* A fault left from an earlier job does not stop the next one. */
 g.mmu_irq = 1;
 assert(b2l_mali_run_job(&io, B2L_MALI_SLOT_TILER, JOB, 1000) == 1);
 assert(g.mmu_irq == 0);
 b2l_mali_power_off(&io);
 assert(!g.l2 && !g.tiler && !g.shader);

 /* Bounded failures: reset that never completes, shaders that never power. */
 g.ignore_reset = 1;
 assert(!b2l_mali_soft_reset(&io));
 g.ignore_reset = 0;
 assert(b2l_mali_soft_reset(&io));
 g.ignore_shader = 1;
 const char *failed = b2l_mali_power_on(&io);
 assert(failed && !strcmp(failed, "shader"));
 /* round 130: what a job's time is counted under */
 {
  static uint32_t mem[64];
  extern int pass_read(void *ctx, uint64_t va, void *to, unsigned bytes);
  memset(mem, 0, sizeof(mem));
  mem[10] = 0x1080 | 1; mem[11] = 0;                    /* the framebuffer at 0x1080, tagged in its low bits */
  mem[32 + 8] = (3040 - 1) << 16 | (1440 - 1);          /* (0x1080 - 0x1000) / 4 = 32: its ninth word */
  assert(b2l_mali_pass_kind(pass_read, mem, 0x1000, 0) == B2L_MALI_PASS_TILER);
  assert(b2l_mali_pass_kind(pass_read, mem, 0x1000, 1) == B2L_MALI_PASS_FULL);
  mem[32 + 8] = (1024 - 1) << 16 | (1024 - 1);
  assert(b2l_mali_pass_kind(pass_read, mem, 0x1000, 1) == B2L_MALI_PASS_MEDIUM);
  mem[32 + 8] = (512 - 1) << 16 | (512 - 1);
  assert(b2l_mali_pass_kind(pass_read, mem, 0x1000, 1) == B2L_MALI_PASS_SMALL);
  mem[32 + 8] = 0;                                      /* one pixel */
  assert(b2l_mali_pass_kind(pass_read, mem, 0x1000, 1) == B2L_MALI_PASS_SMALL);
  mem[10] = 0x9000;                                     /* a framebuffer that is not there */
  assert(b2l_mali_pass_kind(pass_read, mem, 0x1000, 1) == B2L_MALI_PASS_UNKNOWN);
  mem[10] = 0;
  assert(b2l_mali_pass_kind(pass_read, mem, 0x1000, 1) == B2L_MALI_PASS_UNKNOWN);
  assert(b2l_mali_pass_kind(pass_read, mem, 0x8000, 1) == B2L_MALI_PASS_UNKNOWN);     /* nor the job */
 }
 puts("PASS");
 return 0;
}
'''
with tempfile.TemporaryDirectory() as tmp:
    src = Path(tmp) / "mali_test.c"
    src.write_text(TEST)
    exe = Path(tmp) / "mali_test"
    subprocess.run(["clang", "-std=gnu11", "-g", "-Wall", "-Wextra", "-Werror",
                    "-fsanitize=address,undefined", "-I", str(CORE), str(src), "-o", str(exe)], check=True)
    run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
    assert run.returncode == 0 and run.stdout.strip() == "PASS", run.stdout + run.stderr[-1500:]
source = (CORE / "B2LMali.cpp").read_text()
# This stage must stay read-only towards the PMU: only the status page is
# mapped, and only for input. Secure monitor calls and CMU addresses stay out.
assert "kIODirectionIn)" in source and "B2L_GPU_PMU_PAGE, 4096, kIODirectionIn)" in source
for forbidden in ("0x18400000", "0x1A240000", "0x1a240000", "smc #", "__smc"):
    assert forbidden not in source, forbidden
print("mali core tests passed")

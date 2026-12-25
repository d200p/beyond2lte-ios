/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef B2L_JIT_H
#define B2L_JIT_H

#include <stdbool.h>
#include <stdint.h>

struct arm_saved_state;

enum b2l_jit_answer { B2L_JIT_NOT_MINE, B2L_JIT_SERVED, B2L_JIT_FAULT };

#ifdef __cplusplus
extern "C" {
#endif
/* on each processor, whenever it starts */
void b2l_jit_cpu_init(void);
/* a cache instruction of EL0; *fault is where its memory could not be reached */
enum b2l_jit_answer b2l_jit_cache_trap(struct arm_saved_state *state, uint64_t esr, uint64_t *fault);
/* mmap: may WebKit have a JIT, and how much room the kernel wants before its pool */
bool b2l_jit_webkit(void);
uint64_t b2l_jit_room(uint64_t size);
void b2l_jit_room_made(uint64_t start, uint64_t size);

struct b2l_jit_numbers {
	uint64_t pools, calls, lines, plain, conversions, left, faults, data;
};
void b2l_jit_snapshot(struct b2l_jit_numbers *);
#ifdef __cplusplus
}
#endif

#endif /* B2L_JIT_H */

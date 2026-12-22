/* SPDX-License-Identifier: MIT-0 */
/*
 * S10 port, round 136: the state of the wait for a job's interrupt, from
 * Scion-Project/scion-kernel, drivers/gpu/mali/hakios.starlte_gpu_irq.h (MIT-0;
 * docs/third-party.md). The names and the form of the initialiser are
 * changed, nothing else. Plain C over nanoseconds:
 * B2LMali.cpp uses it and tests/test_mali_irq.py runs it.
 *
 * A job that ends just as the sleep's deadline expires makes the sleep end as
 * timed out while the interrupt still comes: that is a delivered interrupt
 * and not a lost one. After B2L_MALI_IRQ_MISS_LIMIT really lost ones in a row
 * the waits go back to sleeping and looking, and the interrupt is tried again
 * after a pause that doubles each time.
 */
#ifndef B2L_MALI_IRQ_H
#define B2L_MALI_IRQ_H

#include <stdint.h>

#define B2L_MALI_IRQ_MISS_LIMIT      16u
#define B2L_MALI_IRQ_STABLE_WAKES    8u
#define B2L_MALI_IRQ_MAX_RECOVERS    8u
#define B2L_MALI_IRQ_RECOVER_BASE_NS 2000000000ULL
#define B2L_MALI_IRQ_RECOVER_MAX_NS  60000000000ULL

enum {
	B2L_MALI_WAIT_IRQ = 0,       /* woken by interrupt or handler ran during timeout race */
	B2L_MALI_WAIT_NAP = 1,       /* timed out with chain still running */
	B2L_MALI_WAIT_MISSED = 2,    /* timed out, chain done, interrupt did not increment */
	B2L_MALI_WAIT_LOST = 3,      /* miss limit hit: transitioned to polling with backoff */
};

struct b2l_mali_irq {
	uint8_t attached;
	uint8_t live;
	uint8_t recovering;
	uint8_t given_up;
	uint32_t missed_run;
	uint32_t stable_wakes;
	uint32_t err_recovers;
	uint32_t recovers;
	uint32_t raced_total;
	uint64_t fallback_ns;
	uint64_t backoff_ns;
};

static inline void
b2l_mali_irq_init(struct b2l_mali_irq *s, int attached)
{
	/* (field by field: this file is compiled as C++ too) */
	s->attached = s->live = (uint8_t)(attached != 0);
	s->recovering = s->given_up = 0;
	s->missed_run = s->stable_wakes = s->err_recovers = s->recovers = s->raced_total = 0;
	s->fallback_ns = 0;
	s->backoff_ns = B2L_MALI_IRQ_RECOVER_BASE_NS;
}

static inline void
b2l_mali_irq_record_armed(struct b2l_mali_irq *s)
{
	s->missed_run = 0;
}

static inline void
b2l_mali_irq_mark_healthy(struct b2l_mali_irq *s)
{
	s->missed_run = 0;
	if (s->stable_wakes < B2L_MALI_IRQ_STABLE_WAKES) {
		s->stable_wakes++;
	}
	if (s->stable_wakes >= B2L_MALI_IRQ_STABLE_WAKES) {
		s->recovering = 0;
		s->err_recovers = 0;
		s->backoff_ns = B2L_MALI_IRQ_RECOVER_BASE_NS;
	}
}

/*
 * Classify a sleep in B2LMali::ioJobWait() once masks are cleared and writes have landed.
 * `woke_awakened`: thread_block returned THREAD_AWAKENED.
 * `irq_advanced`: b2l_mali_irq_n changed while armed or draining timeout.
 * `pending`: JOB/MMU/GPU raw pending bits read BEFORE disabling masks on timeout.
 */
static inline int
b2l_mali_irq_on_wait(struct b2l_mali_irq *s, int woke_awakened, int irq_advanced, int pending, uint64_t now_ns)
{
	if (woke_awakened) {
		b2l_mali_irq_mark_healthy(s);
		return B2L_MALI_WAIT_IRQ;
	}
	if (irq_advanced) {
		s->raced_total++;
		b2l_mali_irq_mark_healthy(s);
		return pending ? B2L_MALI_WAIT_IRQ : B2L_MALI_WAIT_NAP;
	}
	if (!pending) {
		return B2L_MALI_WAIT_NAP;
	}
	s->stable_wakes = 0;
	if (++s->missed_run >= B2L_MALI_IRQ_MISS_LIMIT) {
		s->live = 0;
		s->fallback_ns = now_ns;
		if (s->recovering) {
			if (++s->err_recovers > B2L_MALI_IRQ_MAX_RECOVERS) {
				s->given_up = 1;
			} else {
				uint64_t next = s->backoff_ns << 1;
				s->backoff_ns = next > B2L_MALI_IRQ_RECOVER_MAX_NS ? B2L_MALI_IRQ_RECOVER_MAX_NS : next;
			}
		}
		return B2L_MALI_WAIT_LOST;
	}
	return B2L_MALI_WAIT_MISSED;
}

/* Polling mode check: returns 1 when cooldown elapsed and IRQ mode should be re-armed. */
static inline int
b2l_mali_irq_should_recover(struct b2l_mali_irq *s, uint64_t now_ns)
{
	if (!s->attached || s->live || s->given_up) {
		return 0;
	}
	if (now_ns < s->fallback_ns || now_ns - s->fallback_ns < s->backoff_ns) {
		return 0;
	}
	s->live = 1;
	s->missed_run = 0;
	s->stable_wakes = 0;
	s->recovering = 1;
	s->recovers++;
	return 1;
}

#endif

/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Round 148: the next picture is encoded while the GPU still draws this one.
 *
 * -[MTLCommandBuffer commit] came back with the GPU's work done, so in
 * backboardd the processor (2 to 4 ms a picture) and the GPU (9.5 ms, and 1.6
 * more onto the panel) took turns: 13.4 ms a picture in boot 155, and of the
 * late pictures nine in ten were late for the GPU. On an iPhone SwapEnd is
 * called with the drawing still in progress and the display waits for it. So
 * here: the Metal layer lets go of the thread once its chains are queued
 * (B2L_MALI_AHEAD, in the answers of kB2LMaliJobWait), SwapEnd notes the last
 * of them, and the thread that draws onto the panel (b2l_behind.h) waits for it
 * first. The queue's order is what keeps everything else right: chains run in
 * the order they came, whichever process they are from.
 *
 * One thing goes before its turn: the picture itself. It is drawn onto the
 * panel by a job that is not in the queue, and the chains of the picture after
 * it are there already; they wait until it is done (b2l_ahead_holds), but never
 * longer than B2L_AHEAD_HOLD_NS. No registers and no locks here:
 * tests/test_ahead.py.
 */
#ifndef B2L_AHEAD_H
#define B2L_AHEAD_H

#include <stdbool.h>
#include <stdint.h>

#define B2L_AHEAD_TRIAL         3000u           /* pictures so drawn before the mark of the try goes */
#define B2L_AHEAD_MARK_PATH     "/usr/local/lib/.b2l-gpu-ahead"
#define B2L_AHEAD_HOLD_NS       30000000ull     /* the GPU never stands still longer than this for a picture */
#define B2L_AHEAD_WAIT_MS       1000u           /* and a picture is shown as it is when its chains take longer */

/* Does chain `seq` wait for the picture whose last chain is `due` (0: none) to be on the panel? */
static inline bool
b2l_ahead_holds(uint64_t due, uint64_t seq)
{
	return due != 0 && seq > due;
}

#endif

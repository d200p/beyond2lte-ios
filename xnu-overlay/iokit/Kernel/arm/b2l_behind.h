/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Round 144: a picture put on the panel after SwapEnd has returned.
 *
 * SwapEnd drew the picture into the panel's buffer (the GPU scales it up, 1.6 ms
 * in boot 150) and only then let go of backboardd's render thread, which in a
 * heavy picture has the next one to encode. A thread of the kernel does it now
 * and the two go on together. Still one picture at a time: the next SwapEnd
 * waits for it, as does whoever switches the display off.
 *
 * iOS asks with SwapWait whether a swap has been shown before it draws again
 * into the page of the one before that. It names the swap, and was answered
 * only when nothing at all was being drawn; a swap older than the one in hand
 * is long done and is answered at once. Nothing else is promised earlier than
 * before. No registers and no locks here: tests/test_behind.py.
 */
#ifndef B2L_BEHIND_H
#define B2L_BEHIND_H

#include <stdbool.h>
#include <stdint.h>

#define B2L_BEHIND_AFTER        3000u           /* pictures drawn by the GPU inside SwapEnd first */
#define B2L_BEHIND_TRIAL        3000u           /* and so many behind it before the mark of the try goes */
#define B2L_BEHIND_MARK_PATH    "/usr/local/lib/.b2l-behind"

/* Is swap `id` done while the picture of swap `at_work` is being drawn? They are drawn in order. */
static inline bool
b2l_behind_done(uint32_t at_work, uint32_t id)
{
	return id != 0 && (int32_t)(at_work - id) > 0;
}

/* Only the picture the GPU draws whole, and only while the GPU's way works: `last_gpu` is the last one it drew, and 0
 * once the processor has drawn since. */
static inline bool
b2l_behind_may(bool on, bool blanked, uint32_t layers, uint64_t gpu_pictures, uint64_t last_gpu)
{
	return on && !blanked && layers == 1 && last_gpu != 0 && last_gpu == gpu_pictures;
}

#endif

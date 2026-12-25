/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Round 151: what this very build has got through before starts at once.
 *
 * Three ways of drawing faster begin late in every start, each behind the mark of a try (bsd/dev/b2l_try.c): the interrupt
 * that starts the next chain (b2l_mali_chain.h) after 10000 chains, the picture drawn onto the panel behind SwapEnd
 * (b2l_behind.h) after 3000 pictures, and the next picture encoded while the GPU draws this one (b2l_ahead.h) after 3000
 * more. A kernel that falls by one of them then falls with iOS up, and not at each start. But boots 157 to 161 showed what
 * it costs: the first minutes, when every app is opened for the first time, went at 33 to 42 pictures a second and the rest
 * at 57 to 60.
 *
 * A build whose three marks say that it got to the end of each has nothing left to try: from its second start on the three
 * begin with the first pictures. All together behind a mark of their own, for what only a start could bring out: begun
 * twice and never ended, and they begin late again. b2l_early=0: always late. No locks here: tests/test_behind.py.
 */
#ifndef B2L_EARLY_H
#define B2L_EARLY_H

#define B2L_EARLY_PICTURES      30u             /* the window server draws, and the disk can be written to */
#define B2L_EARLY_CHAINS        200u
#define B2L_EARLY_TRIAL         1500u           /* pictures with all three at work, and the mark goes: half a minute */
#define B2L_EARLY_MARK_PATH     "/usr/local/lib/.b2l-early"
#define B2L_CHAIN_MARK_PATH     "/usr/local/lib/.b2l-gpu-chain"

enum { B2L_EARLY_UNKNOWN, B2L_EARLY_ASKING, B2L_EARLY_NO, B2L_EARLY_YES };

#endif

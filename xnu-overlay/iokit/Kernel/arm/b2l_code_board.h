/* SPDX-License-Identifier: BSD-2-Clause
 * What the unlock code (b2l_code.h) and the contexts (b2l_acm.h) need of the kernel: B2LKeyStore.cpp has it, and the tests
 * have their own.
 */
#ifndef B2L_CODE_BOARD_H
#define B2L_CODE_BOARD_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define B2L_CODE_PLACE          4096u           /* bytes of the file for each of the two records */
#define B2L_CODE_NO_FILE        2               /* ENOENT */
#define B2L_ACM_LONGEST         0xe00u          /* bytes of one kind of data in a context, as in Apple's */
#define B2L_ACM_ROOM            (B2L_ACM_LONGEST + 256u)        /* of a command, and of its answer */
#define B2L_ACM_BAD             (-3)            /* the answers, Apple's numbers: a command that is none, */
#define B2L_ACM_UNKNOWN         (-14)           /* and one that is not here */

struct b2l_code_board {
	void    *ctx;
	/* one of the two places, B2L_CODE_PLACE bytes. 0; B2L_CODE_NO_FILE: there is no file; else an error. A write is on the disk
	 * when it returns 0 */
	int      (*read)(void *ctx, unsigned place, uint8_t *bytes);
	int      (*write)(void *ctx, unsigned place, const uint8_t *bytes);
	uint64_t (*seconds)(void *ctx);         /* since the start, those asleep too */
	void     (*random)(void *ctx, void *bytes, size_t n);
	bool     (*chip)(void *ctx, uint8_t id[16]);
	void    *(*take)(void *ctx, size_t n);
	void     (*give)(void *ctx, void *p, size_t n);
	void     (*lock)(void *ctx);            /* short: held while the state is read or changed, never over the disk or a code */
	void     (*unlock)(void *ctx);
	void     (*turn)(void *ctx);            /* long: one code, or one write, at a time */
	void     (*turn_over)(void *ctx);
	void     (*tell)(void *ctx, bool first);        /* the state is another; or: the first unlock */
	void     (*say)(void *ctx, const char *what, uint32_t a, uint32_t b);
};

struct b2l_acm_board {
	void    *ctx;
	void     (*random)(void *ctx, void *bytes, size_t n);
	uint64_t (*seconds)(void *ctx);
	void    *(*take)(void *ctx, size_t n);          /* zeroed */
	void     (*give)(void *ctx, void *p, size_t n);
	void     (*lock)(void *ctx);
	void     (*unlock)(void *ctx);
};
#endif /* B2L_CODE_BOARD_H */

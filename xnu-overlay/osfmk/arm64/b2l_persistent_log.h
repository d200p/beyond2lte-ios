/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef B2L_PERSISTENT_LOG_H
#define B2L_PERSISTENT_LOG_H
#include "b2l_log_core.h"
/* Append is safe before VM/scheduler initialization. It does not access disk. */
void b2l_log_append(char c);
void b2l_log_append_bytes(const void*,size_t);
/* Call once after native UFS is ready, outside its mutex. No formatting occurs. */
int b2l_log_start(const struct b2l_log_sink *sink);
/* Round 114: how a panic writes the same region (no locks, polled), and the panic's own drain of what the console
 * still holds: 0 when it is on disk, not 0 when the log never started or a write failed. */
void b2l_log_set_panic_sink(const struct b2l_log_sink *sink);
int b2l_log_panic_flush(void);
#endif

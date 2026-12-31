/* SPDX-License-Identifier: BSD-2-Clause */
/* Patches 0057 to 0080 name this in kern_exec.c. It gave SpringBoard, backboardd and Settings CoreGraphics' backtraces with b2l_diag=1; over since
 * round 177. */
#ifndef B2L_EXEC_GRAPHICS_DIAG_H
#define B2L_EXEC_GRAPHICS_DIAG_H
#define b2l_exec_graphics_diag(imgp, pointer_size)      0
#endif

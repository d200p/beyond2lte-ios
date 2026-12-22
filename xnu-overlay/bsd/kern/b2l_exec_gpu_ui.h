/* SPDX-License-Identifier: BSD-2-Clause */
/* Included by kern_exec.c after EXECUTABLE_KEY/exec_add_user_string.
 * Load the GPU translation layer into backboardd and nothing else. The library
 * is published from BOOT, so the previous BOOT image removes it. Boot argument
 * b2l_gpu_ui=0 turns it off. */
#ifndef B2L_EXEC_GPU_UI_H
#define B2L_EXEC_GPU_UI_H
#define B2L_GPU_UI_EXECUTABLE "/usr/libexec/backboardd"
#include "b2l_kbd_paths.h"
extern int b2l_gpu_ui_is_ready(void);
extern const char b2l_gpu_ui_setting[];
/* S10 port: the keyboard relief library goes into every app (b2l_kbd_paths.h,
 * userspace/b2l-kbd.c); AMFI lets those processes ignore a failed insertion.
 * Builds 37-39 had it in MobileNotes only, and every other app kept the slow
 * keyboard. */
extern int b2l_kbd_is_ready(void);
extern int b2l_kbd_may_start(void);
extern const char b2l_kbd_setting[];
extern void b2l_launch_starts(const char *path);        /* osfmk/arm64/b2l_persistent_log.c: launch on */
static int
b2l_gpu_ui_enabled(void)
{
	int enabled = 1;
	PE_parse_boot_argn("b2l_gpu_ui", &enabled, sizeof(enabled));
	return enabled == 1 && b2l_gpu_ui_is_ready();
}
static int
b2l_exec_gpu_ui(struct image_params *imgp, int pointer_size)
{
	static const char key[] = "DYLD_INSERT_LIBRARIES=";
	if (pointer_size != 8) return 0;
	const char *path = imgp->ip_strings + strlen(EXECUTABLE_KEY);
	if (b2l_kbd_app_path(path)) b2l_launch_starts(path);
	if (!b2l_gpu_ui_enabled()) return 0;
	const char *setting = b2l_gpu_ui_setting;
	if (!strcmp(path, B2L_GPU_UI_EXECUTABLE)) {
		setting = b2l_gpu_ui_setting;
	} else if (b2l_kbd_app_path(path) && b2l_kbd_is_ready() && b2l_kbd_setting[0] != '\0' &&
	    b2l_kbd_may_start()) {
		setting = b2l_kbd_setting;
	} else {
		return 0;
	}
	const char *cursor = imgp->ip_endargv;
	while (cursor < imgp->ip_strendp) {
		size_t available = (size_t)(imgp->ip_strendp - cursor);
		size_t length = strnlen(cursor, available);
		if (length == available) return 0;
		if (length >= sizeof(key) - 1 && memcmp(cursor, key, sizeof(key) - 1) == 0) return 0;
		cursor += length + 1;
	}
	size_t bytes = strlen(setting) + 1;
	if (imgp->ip_argspace < (int)(bytes + 3 * pointer_size) || imgp->ip_strspace < (int)bytes) return 0;
	int error = exec_add_user_string(imgp, CAST_USER_ADDR_T(setting), UIO_SYSSPACE, TRUE);
	if (error) return error;
	imgp->ip_argspace -= pointer_size;
	imgp->ip_envc++;
	static int traced;
	if (setting != b2l_kbd_setting || traced++ < 24) {
		b2l_early_trace("B2L GPU UI: library selected for %s\n", setting == b2l_kbd_setting ? path : "backboardd");
	}
	return 0;
}
#endif

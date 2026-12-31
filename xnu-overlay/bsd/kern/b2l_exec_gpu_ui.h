/* SPDX-License-Identifier: BSD-2-Clause */
/* Included by kern_exec.c after EXECUTABLE_KEY/exec_add_user_string.
 * Load the GPU translation layer into backboardd and nothing else. The library
 * is published from BOOT, so the previous BOOT image removes it. Boot argument
 * b2l_gpu_ui=0 turns it off. */
#ifndef B2L_EXEC_GPU_UI_H
#define B2L_EXEC_GPU_UI_H
#define B2L_GPU_UI_EXECUTABLE "/usr/libexec/backboardd"
#include "b2l_kbd_paths.h"
#include "b2l_respawn.h"
extern int b2l_gpu_ui_is_ready(void);
extern const char b2l_gpu_ui_setting[];
/* S10 port: the keyboard relief library goes into every app (b2l_kbd_paths.h,
 * userspace/b2l-kbd.c); AMFI lets those processes ignore a failed insertion.
 * Builds 37-39 had it in MobileNotes only, and every other app kept the slow
 * keyboard. */
extern int b2l_kbd_is_ready(void);
extern int b2l_kbd_may_start(const char *path);
extern const char b2l_kbd_setting[];
extern void b2l_launch_starts(const char *path);        /* osfmk/arm64/b2l_persistent_log.c: launch on */
static int
b2l_gpu_ui_enabled(void)
{
	int enabled = 1;
	PE_parse_boot_argn("b2l_gpu_ui", &enabled, sizeof(enabled));
	return enabled == 1 && b2l_gpu_ui_is_ready();
}
extern int b2l_respawn_kept_pid;       /* round 149, for exit() (patch 0098): the one that stays, 0 none */
int b2l_respawn_kept_pid;
/* Round 148 (b2l_respawn.h). One start at a time: one that finds another here is not counted. */
static void
b2l_exec_respawn(struct image_params *imgp, const char *path)
{
	static struct b2l_respawn starts;
	static uint32_t busy;
	uint32_t free = 0, span = 0;
	if (!__atomic_compare_exchange_n(&busy, &free, 1, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return;
	uint64_t ns = 0;
	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	const uint32_t count = b2l_respawn_started(&starts, path, (uint32_t)(ns / NSEC_PER_SEC), &span);
	const uint32_t row = strcmp(path, B2L_RESPAWN_KEPT) == 0 ? b2l_respawn_in_a_row(&starts, path) : 0;
	__atomic_store_n(&busy, 0, __ATOMIC_RELEASE);
	/* xpcproxy becomes the job's program: the process that calls is the one that will end */
	if (row != 0 && (imgp->ip_flags & IMGPF_EXEC) != 0 &&
	    b2l_respawn_stays(path, b2l_respawn_value(imgp->ip_endargv, imgp->ip_strendp, "XPC_SERVICE_NAME="), row)) {
		__atomic_store_n(&b2l_respawn_kept_pid, proc_selfpid(), __ATOMIC_RELEASE);
	}
	if (count == 0 || strcmp(path, "/usr/libexec/xpcproxy") == 0) return;   /* launchd's own step before each */
	char arguments[80];
	const char *label = b2l_respawn_value(imgp->ip_endargv, imgp->ip_strendp, "XPC_SERVICE_NAME=");
	b2l_respawn_arguments(imgp->ip_startargv, imgp->ip_endargv, arguments, sizeof(arguments));
	b2l_early_trace("B2L RESPAWN: %.60s: started %u times in %u s; label %.60s; arguments%s\n", path, count, span,
	    label != NULL ? label : "(none)", arguments);
}
static int
b2l_exec_gpu_ui(struct image_params *imgp, int pointer_size)
{
	static const char key[] = "DYLD_INSERT_LIBRARIES=";
	if (pointer_size != 8) return 0;
	const char *path = imgp->ip_strings + strlen(EXECUTABLE_KEY);
	if (b2l_kbd_app_path(path)) b2l_launch_starts(path);
	b2l_exec_respawn(imgp, path);
	if (!b2l_gpu_ui_enabled()) return 0;
	const char *setting = b2l_gpu_ui_setting;
	if (!strcmp(path, B2L_GPU_UI_EXECUTABLE)) {
		setting = b2l_gpu_ui_setting;
	} else if (b2l_kbd_app_path(path) && b2l_kbd_is_ready() && b2l_kbd_setting[0] != '\0' &&
	    b2l_kbd_may_start(path)) {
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

#!/usr/bin/env python3
"""Run the real exec hook that loads the GPU library into backboardd and the
keyboard library into every app.

Only the exact executable gets the setting, only once the library is published,
a caller's own value wins, the boot argument turns it off, and running out of
string space leaves the exec untouched rather than failing it.
"""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
TEST = r'''
#include <assert.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#define EXECUTABLE_KEY "executable_path="
#define UIO_SYSSPACE 1
#define TRUE 1
#undef CAST_USER_ADDR_T
#define CAST_USER_ADDR_T(a) ((const char *)(a))
struct image_params {
 char *ip_strings, *ip_startargv, *ip_endargv, *ip_strendp;
 int ip_argspace, ip_strspace, ip_envc, ip_flags;
};
static int boot_arg = -1, ready, add_error, added;
static int PE_parse_boot_argn(const char *name, void *value, int size) {
 (void)size; assert(!strcmp(name, "b2l_gpu_ui"));
 if (boot_arg < 0) return 0;
 *(int *)value = boot_arg; return 1;
}
#define IMGPF_EXEC 0x100
static int pid = 1;
static int proc_selfpid(void) { return pid; }
static char said[256];
static void b2l_early_trace(const char *format, ...) {
 if (strncmp(format, "B2L RESPAWN", 11)) return;
 va_list a; va_start(a, format); vsnprintf(said, sizeof said, format, a); va_end(a);
}
#define NSEC_PER_SEC 1000000000ull
static uint64_t now_ns;         /* round 148: b2l_respawn.h */
static uint64_t mach_absolute_time(void) { return now_ns; }
static void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t; }
static int exec_add_user_string(struct image_params *i, const char *s, int seg, int nul) {
 (void)seg; (void)nul; if (add_error) return add_error;
 size_t n = strlen(s) + 1; memcpy(i->ip_strendp, s, n); i->ip_strendp += n;
 i->ip_argspace -= (int)n; i->ip_strspace -= (int)n; added++; return 0;
}
int b2l_gpu_ui_is_ready(void) { return ready; }
const char b2l_gpu_ui_setting[] = "DYLD_INSERT_LIBRARIES=/usr/local/lib/b2l-gpu-test.dylib";
static int kbd_ready;
int b2l_kbd_is_ready(void) { return kbd_ready; }
static int kbd_burst;
int b2l_kbd_may_start(const char *path) { assert(path[0] == '/'); return !kbd_burst; }
const char b2l_kbd_setting[] = "DYLD_INSERT_LIBRARIES=/usr/lib/b2l-kbd-test.dylib";
static char launched[128];
void b2l_launch_starts(const char *path) { strcpy(launched, path); }
#include "b2l_exec_gpu_ui.h"
#include "b2l_kbd_guard.h"
static char area[4096];
static struct image_params setup(const char *path, const char *env) {
 struct image_params i; i.ip_flags = 0; memset(area, 0, sizeof area); added = 0;
 int n = snprintf(area, sizeof area, "%s%s", EXECUTABLE_KEY, path);
 i.ip_strings = area; i.ip_startargv = i.ip_endargv = area + n + 1; i.ip_strendp = i.ip_endargv;
 if (env) { strcpy(i.ip_endargv, env); i.ip_strendp += strlen(env) + 1; }
 i.ip_argspace = 2048; i.ip_strspace = 2048; i.ip_envc = env ? 1 : 0;
 return i;
}
int main(void) {
 const char *bbd = "/usr/libexec/backboardd";
 struct image_params i;
 /* Round 148: the job behind a program that starts again and again; launchd's step before each is not one. */
 for (unsigned k = 0; k < 5; k++) {
  now_ns += 10 * NSEC_PER_SEC;
  i = setup("/usr/libexec/xpcproxy", "XPC_SERVICE_NAME=com.example.job"); assert(!b2l_exec_gpu_ui(&i, 8) && !said[0]);
  i = setup("/usr/libexec/seputil", "XPC_SERVICE_NAME=com.example.job"); assert(!said[0] && !b2l_exec_gpu_ui(&i, 8));
 }
 assert(!strcmp(said, "B2L RESPAWN: /usr/libexec/seputil: started 5 times in 40 s; label com.example.job; arguments\n"));
 /* Round 149: prngseedd's seputil stays from its fifth start in a row on, by the process that xpcproxy was; another job's
  * seputil never does, nor one that launchd starts without that step. */
 assert(!b2l_respawn_kept_pid);
 for (unsigned k = 1; k <= 7; k++) {
  now_ns += (k == 1 ? 100 : 10) * NSEC_PER_SEC; pid = 500 + (int)k;
  i = setup("/usr/libexec/seputil", "XPC_SERVICE_NAME=com.apple.prngseedd"); i.ip_flags = k == 6 ? 0 : IMGPF_EXEC;
  assert(!b2l_exec_gpu_ui(&i, 8) && b2l_respawn_kept_pid == (k < 5 ? 0 : k == 6 ? 505 : pid));
 }
 i = setup("/usr/libexec/seputil", "XPC_SERVICE_NAME=com.example.job"); i.ip_flags = IMGPF_EXEC; pid = 900;
 assert(!b2l_exec_gpu_ui(&i, 8) && b2l_respawn_kept_pid == 507);
 i = setup("/usr/libexec/seputil", NULL); i.ip_flags = IMGPF_EXEC; assert(!b2l_exec_gpu_ui(&i, 8) && b2l_respawn_kept_pid == 507);
 ready = 1;
 i = setup(bbd, "HOME=/"); assert(!b2l_exec_gpu_ui(&i, 8) && added == 1 && i.ip_envc == 2);
 assert(i.ip_argspace == 2048 - (int)sizeof(b2l_gpu_ui_setting) - 8);
 assert(!strcmp(i.ip_strendp - sizeof(b2l_gpu_ui_setting), b2l_gpu_ui_setting));
 /* Other executables, including near matches. */
 const char *others[] = { "/usr/libexec/backboardd2", "/usr/libexec/backboard", "/System/backboardd",
  "/System/Library/CoreServices/SpringBoard.app/SpringBoard" };
 for (unsigned k = 0; k < 4; k++) { i = setup(others[k], NULL); assert(!b2l_exec_gpu_ui(&i, 8) && !added); }
 assert(!strcmp(launched, others[3])); launched[0] = 0;
 /* Every app gets the keyboard library, only once it is published. */
 const char *notes = "/Applications/MobileNotes.app/MobileNotes";
 i = setup(notes, NULL); assert(!b2l_exec_gpu_ui(&i, 8) && !added);
 kbd_ready = 1; i = setup(notes, NULL); assert(!b2l_exec_gpu_ui(&i, 8) && added == 1);
 assert(!strcmp(i.ip_strendp - sizeof(b2l_kbd_setting), b2l_kbd_setting));
 const char *apps[] = { "/Applications/Preferences.app/Preferences", "/Applications/InputUI.app/InputUI",
  "/private/preboot/Cryptexes/App/Applications/MobileSafari.app/MobileSafari",
  "/private/var/containers/Bundle/Application/0A1B/Game.app/Game",
  "/var/containers/Bundle/Application/0A1B/Game.app/Game",
  "/System/Library/CoreServices/SpringBoard.app/SpringBoard" };
 for (unsigned k = 0; k < 6; k++) {
  i = setup(apps[k], NULL); assert(!b2l_exec_gpu_ui(&i, 8) && added == 1);
  assert(!strcmp(i.ip_strendp - sizeof(b2l_kbd_setting), b2l_kbd_setting));
 }
 /* An app's start is told whatever is published; a daemon's never is. */
 ready = 0; i = setup(notes, NULL); assert(!b2l_exec_gpu_ui(&i, 8) && !added && !strcmp(launched, notes)); launched[0] = 0; ready = 1;
 /* Left out when one app starts again and again; a person's starts are none, nor are iOS's of many apps in a row. */
 kbd_burst = 1; i = setup(notes, NULL); assert(!b2l_exec_gpu_ui(&i, 8) && !added); kbd_burst = 0;
 uint64_t now = 0; unsigned k; char name[40];
 for (k = 0; k < 200; k++) assert(!b2l_kbd_burst(notes, now += 2500));   /* one app, as fast as a hand closes and opens it */
 now += 60000;
 for (k = 0; k < 300; k++) {                                            /* boot 197: all the apps in a row, the display off */
  snprintf(name, sizeof(name), "/Applications/A%u.app/A%u", k % 60, k % 60);
  assert(!b2l_kbd_burst(name, now += 100));
 }
 now += 60000;
 for (k = 1; !b2l_kbd_burst(notes, now += 90); k++) assert(k < 100);     /* boot 122 */
 assert(k == B2L_KBD_BURST);
 assert(!b2l_kbd_burst(apps[0], now));                                   /* (the others are not it) */
 now += 60000; assert(!b2l_kbd_burst(notes, now));
 for (k = 1; k < 12 * B2L_KBD_BURST; k++) {                             /* twelve fall together */
  snprintf(name, sizeof(name), "/Applications/B%u.app/B%u", k % 12, k % 12);
  if (b2l_kbd_burst(name, now += 8)) break;
 }
 assert(k >= 12 * (B2L_KBD_BURST - 1) && k < 12 * B2L_KBD_BURST);
 /* Daemons, extensions and anything outside an app bundle do not. */
 const char *not_apps[] = { "/usr/libexec/securityd", "/Applications/MobileNotes.app",
  "/Applications/Foo.app/PlugIns/Bar.appex/Bar", "/Applications/notes",
  "/System/Library/PrivateFrameworks/IDS.framework/identityservicesd.app/identityservicesd",
  "/System/Library/ExtensionKit/Extensions/ClockPosterExtension.appex/ClockPosterExtension",
  "/System/Library/CoreServices/SpringBoard.app/SpringBoard2", "/Applications/.app/x", "/Applications/" };
 launched[0] = 0;
 for (unsigned k = 0; k < 9; k++) { i = setup(not_apps[k], NULL); assert(!b2l_exec_gpu_ui(&i, 8) && !added); }
 assert(!launched[0]);
 /* backboardd keeps the GPU library while the keyboard one is published. */
 i = setup(bbd, NULL); assert(!b2l_exec_gpu_ui(&i, 8) && added == 1);
 assert(!strcmp(i.ip_strendp - sizeof(b2l_gpu_ui_setting), b2l_gpu_ui_setting)); kbd_ready = 0;
 /* A caller's value stands. */
 i = setup(bbd, "DYLD_INSERT_LIBRARIES=/x"); assert(!b2l_exec_gpu_ui(&i, 8) && !added && i.ip_envc == 1);
 /* Not published, or switched off. */
 ready = 0; i = setup(bbd, NULL); assert(!b2l_exec_gpu_ui(&i, 8) && !added); ready = 1;
 boot_arg = 0; i = setup(bbd, NULL); assert(!b2l_exec_gpu_ui(&i, 8) && !added); boot_arg = 1;
 i = setup(bbd, NULL); assert(!b2l_exec_gpu_ui(&i, 8) && added == 1); boot_arg = -1;
 /* 32-bit exec, no space, and copy failure. */
 i = setup(bbd, NULL); assert(!b2l_exec_gpu_ui(&i, 4) && !added);
 i = setup(bbd, NULL); i.ip_argspace = 10; assert(!b2l_exec_gpu_ui(&i, 8) && !added && i.ip_argspace == 10);
 i = setup(bbd, NULL); i.ip_strspace = 10; assert(!b2l_exec_gpu_ui(&i, 8) && !added);
 add_error = 7; i = setup(bbd, NULL); assert(b2l_exec_gpu_ui(&i, 8) == 7 && i.ip_envc == 0); add_error = 0;
 /* An unterminated environment is left alone. */
 i = setup(bbd, NULL); memset(i.ip_endargv, 'x', 16); i.ip_strendp = i.ip_endargv + 16;
 assert(!b2l_exec_gpu_ui(&i, 8) && !added);
 puts("PASS");
 return 0;
}
'''
with tempfile.TemporaryDirectory() as tmp:
    src = Path(tmp) / 'exec_test.c'
    src.write_text(TEST)
    exe = Path(tmp) / 'exec_test'
    subprocess.run(['clang', '-std=gnu11', '-g', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                    '-I', str(ROOT / 'xnu-overlay/bsd/kern'), str(src), '-o', str(exe)], check=True)
    run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    assert run.returncode == 0 and run.stdout.strip() == 'PASS', run.stdout + run.stderr[-1200:]
print('gpu ui exec tests passed')

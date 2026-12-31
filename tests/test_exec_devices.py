#!/usr/bin/env python3
"""Run the real exec hook that gives bluetoothd, BlueTool, cameracaptured, videocodecd, mediaplaybackd and gpsd
their libraries.

Only the exact programs, only once the library is published; bluetoothd also gets
its transport and speed; a caller's own value of a setting stays; no room leaves
the exec as it was; a failing copy is reported; cameracaptured starting again
and again loses its library until the next boot, and so do videocodecd and
gpsd, each by its own count. locationd (round 144) gets the apps' library, only while the
sensor hub has something to tell it. audiomxd is given nothing: when it starts again and again the
vibration motor's driver is told, once.
"""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
TEST = r'''
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#define B2L_EXEC_DEVICES_HOST 1
static uint64_t now_s = 1000;
static uint64_t b2l_exec_devices_seconds(void) { return now_s; }
#define EXECUTABLE_KEY "executable_path="
#define UIO_SYSSPACE 1
#define TRUE 1
#undef CAST_USER_ADDR_T
#define CAST_USER_ADDR_T(a) ((const char *)(a))
struct image_params {
 char *ip_strings, *ip_endargv, *ip_strendp;
 int ip_argspace, ip_strspace, ip_envc;
};
static int bt, cam, vt, gn, ipa, add_error, added, traced;
static void b2l_early_trace(const char *format, ...) { (void)format; traced++; }
static int exec_add_user_string(struct image_params *i, const char *s, int seg, int nul) {
 (void)seg; (void)nul; if (add_error) return add_error;
 size_t n = strlen(s) + 1; memcpy(i->ip_strendp, s, n); i->ip_strendp += n;
 i->ip_argspace -= (int)n; i->ip_strspace -= (int)n; added++; return 0;
}
static int answer = 1;
static int PE_parse_boot_argn(const char *name, void *to, int bytes) { assert(!strcmp(name, "b2l_video_answer") && bytes == 4); if (answer == 1) return 0; memcpy(to, &answer, 4); return 1; }
int b2l_bt_tool_is_ready(void) { return bt; }
int b2l_cam_is_ready(void) { return cam; }
int b2l_vtenc_is_ready(void) { return vt; }
static int kbd, tells;
int b2l_kbd_is_ready(void) { return kbd; }
int b2l_shub_tells_locationd(void) { return tells; }
static int started_with;
void b2l_shub_locationd_started(void) { started_with++; }
const char b2l_kbd_setting[] = "DYLD_INSERT_LIBRARIES=/usr/lib/b2l-kbd-test.dylib";
int b2l_gnss_is_ready(void) { return gn; }
int b2l_ipa_is_ready(void) { return ipa; }
static int audio_restarts;
void b2l_haptic_audio_restarts(void) { audio_restarts++; }
const char b2l_bt_tool_setting[] = "DYLD_INSERT_LIBRARIES=/usr/local/lib/b2l-bluetool-test.dylib";
const char b2l_cam_setting[] = "DYLD_INSERT_LIBRARIES=/usr/local/lib/b2l-cam-test.dylib";
const char b2l_vtenc_setting[] = "DYLD_INSERT_LIBRARIES=/usr/local/lib/b2l-vtenc-test.dylib";
const char b2l_gnss_setting[] = "DYLD_INSERT_LIBRARIES=/usr/local/lib/b2l-gnss-test.dylib";
const char b2l_ipa_setting[] = "DYLD_INSERT_LIBRARIES=/usr/local/lib/b2l-ipa-test.dylib";
static int nfc; int b2l_nfc_is_ready(void) { return nfc; }
const char b2l_nfc_setting[] = "DYLD_INSERT_LIBRARIES=/usr/local/lib/b2l-nfc-test.dylib";
#include "b2l_exec_devices.h"
static char area[4096];
static struct image_params setup(const char *path, const char *env) {
 struct image_params i; memset(area, 0, sizeof area); added = 0;
 int n = snprintf(area, sizeof area, "%s%s", EXECUTABLE_KEY, path);
 i.ip_strings = area; i.ip_endargv = area + n + 1; i.ip_strendp = i.ip_endargv;
 if (env) { strcpy(i.ip_endargv, env); i.ip_strendp += strlen(env) + 1; }
 i.ip_argspace = 2048; i.ip_strspace = 2048; i.ip_envc = env ? 1 : 0;
 return i;
}
static int has(struct image_params *i, const char *s) {
 for (const char *c = i->ip_endargv; c < i->ip_strendp; c += strlen(c) + 1) if (!strcmp(c, s)) return 1;
 return 0;
}
int main(void) {
 const char *btd = "/usr/sbin/bluetoothd", *tool = "/usr/sbin/BlueTool", *camd = "/usr/libexec/cameracaptured";
 const char *vcd = "/usr/libexec/videocodecd";
 struct image_params i;
 /* nothing published: nothing added, for anyone */
 i = setup(btd, "HOME=/"); assert(!b2l_exec_devices(&i, 8) && !added && i.ip_envc == 1);
 i = setup(camd, NULL); assert(!b2l_exec_devices(&i, 8) && !added);
 i = setup(vcd, NULL); assert(!b2l_exec_devices(&i, 8) && !added);
 bt = 1;
 /* bluetoothd: the transport, the speed and the library, in that order */
 i = setup(btd, "HOME=/"); assert(!b2l_exec_devices(&i, 8) && added == 3 && i.ip_envc == 4);
 assert(has(&i, "BT_HCI_TRANSPORT=H4:POSIX:com.b2l.bluetooth,115200") && has(&i, "BT_BAUDRATE=115200") &&
     has(&i, b2l_bt_tool_setting) && i.ip_argspace == 2048 - 3 * 8 - (int)(sizeof(B2L_BT_TRANSPORT) +
     sizeof(B2L_BT_BAUDRATE) + sizeof(b2l_bt_tool_setting)));
 /* BlueTool: the library alone */
 i = setup(tool, NULL); assert(!b2l_exec_devices(&i, 8) && added == 1 && i.ip_envc == 1 && has(&i, b2l_bt_tool_setting));
 /* the camera's library is not published yet, and other programs are never touched */
 i = setup(camd, NULL); assert(!b2l_exec_devices(&i, 8) && !added);
 i = setup("/usr/sbin/bluetoothd2", NULL); assert(!b2l_exec_devices(&i, 8) && !added);
 i = setup("/usr/libexec/backboardd", NULL); assert(!b2l_exec_devices(&i, 8) && !added);
 i = setup("/usr/sbin/BlueTool/x", NULL); assert(!b2l_exec_devices(&i, 8) && !added);
 cam = 1;
 /* the guard by itself: slow starts never count, four quick ones in a row switch it off for good */
 { struct b2l_device_guard g = { 0, 0, 0 };
   for (uint64_t t = 0; t < 400; t += 30) assert(b2l_device_guard_allows(&g, t) && !g.off);
   assert(b2l_device_guard_allows(&g, 400) && b2l_device_guard_allows(&g, 405) && b2l_device_guard_allows(&g, 410));
   assert(b2l_device_guard_allows(&g, 440) && g.quick == 0);              /* a slow one in between: counted anew */
   assert(b2l_device_guard_allows(&g, 441) && b2l_device_guard_allows(&g, 442) && b2l_device_guard_allows(&g, 443));
   assert(!b2l_device_guard_allows(&g, 444) && g.off && !b2l_device_guard_allows(&g, 99999)); }
 i = setup(camd, "A=1"); assert(!b2l_exec_devices(&i, 8) && added == 1 && has(&i, b2l_cam_setting) && !has(&i, b2l_bt_tool_setting));
 /* a caller's own values stay: each setting by itself */
 i = setup(btd, "BT_BAUDRATE=3000000"); assert(!b2l_exec_devices(&i, 8) && added == 2 && !has(&i, "BT_BAUDRATE=115200"));
 i = setup(tool, "DYLD_INSERT_LIBRARIES=/x.dylib"); assert(!b2l_exec_devices(&i, 8) && !added);
 /* "X_BT_BAUDRATE=" is another setting */
 i = setup(btd, "X_BT_BAUDRATE=1"); assert(!b2l_exec_devices(&i, 8) && added == 3);
 /* 32-bit processes are left alone */
 i = setup(btd, NULL); assert(!b2l_exec_devices(&i, 4) && !added);
 /* no room: untouched, no error; an unterminated string area: untouched */
 i = setup(tool, NULL); i.ip_argspace = 40; assert(!b2l_exec_devices(&i, 8) && !added);
 i = setup(tool, NULL); i.ip_strspace = 10; assert(!b2l_exec_devices(&i, 8) && !added);
 i = setup(tool, "HOME=/"); i.ip_strendp[-1] = 'x'; assert(!b2l_exec_devices(&i, 8) && !added);
 /* a failing copy is the exec's error */
 i = setup(btd, NULL); add_error = 14; assert(b2l_exec_devices(&i, 8) == 14 && !added); add_error = 0;
 /* the log is not filled by a program that starts again and again */
 traced = 0; for (int k = 0; k < 100; k++) { i = setup(btd, NULL); assert(!b2l_exec_devices(&i, 8)); }
 assert(traced <= 12);
 /* cameracaptured: starts far apart keep the library; then it starts again every 5 s: four more get it, no more */
 for (int k = 0; k < 6; k++) { now_s += 60; i = setup(camd, NULL); assert(!b2l_exec_devices(&i, 8) && added == 1); }
 traced = 0;
 for (int k = 0; k < 3; k++) { now_s += 5; i = setup(camd, NULL); assert(!b2l_exec_devices(&i, 8) && added == 1); }
 for (int k = 0; k < 20; k++) { now_s += 5; i = setup(camd, NULL); assert(!b2l_exec_devices(&i, 8) && !added); }
 now_s += 100000; i = setup(camd, NULL); assert(!b2l_exec_devices(&i, 8) && !added && traced == 1);
 /* and Bluetooth is not concerned */
 i = setup(tool, NULL); assert(!b2l_exec_devices(&i, 8) && added == 1);
 /* Round 130, videocodecd: nothing while its library is not published, whatever else is */
 i = setup(vcd, NULL); assert(!b2l_exec_devices(&i, 8) && !added);
 vt = 1;
 /* then its own library and nothing of the others; its neighbours by name are other programs */
 i = setup(vcd, "A=1"); assert(!b2l_exec_devices(&i, 8) && added == 1 && i.ip_envc == 2 && has(&i, b2l_vtenc_setting) &&
     !has(&i, b2l_cam_setting) && !has(&i, b2l_bt_tool_setting) && !has(&i, "BT_BAUDRATE=115200"));
 i = setup("/usr/libexec/videocodecd2", NULL); assert(!b2l_exec_devices(&i, 8) && !added);
 i = setup("/usr/libexec/videocodec", NULL); assert(!b2l_exec_devices(&i, 8) && !added);
 i = setup("/usr/bin/videocodecd", NULL); assert(!b2l_exec_devices(&i, 8) && !added);
 /* a caller's own insertion stays, and a 32-bit process is left alone */
 i = setup(vcd, "DYLD_INSERT_LIBRARIES=/x.dylib"); assert(!b2l_exec_devices(&i, 8) && !added);
 now_s += 60; i = setup(vcd, NULL); assert(!b2l_exec_devices(&i, 8) && added == 1);   /* that start counted too */
 now_s += 60; i = setup(vcd, NULL); assert(!b2l_exec_devices(&i, 4) && !added);
 /* the camera's guard is off since above; videocodecd has its own: far apart it keeps the library */
 for (int k = 0; k < 6; k++) { now_s += 60; i = setup(vcd, NULL); assert(!b2l_exec_devices(&i, 8) && added == 1); }
 i = setup(camd, NULL); assert(!b2l_exec_devices(&i, 8) && !added);
 /* it ends and starts again every 2 s (an encoder that takes it down): three more, then none until the next boot */
 traced = 0;
 for (int k = 0; k < 3; k++) { now_s += 2; i = setup(vcd, NULL); assert(!b2l_exec_devices(&i, 8) && added == 1); }
 for (int k = 0; k < 20; k++) { now_s += 2; i = setup(vcd, NULL); assert(!b2l_exec_devices(&i, 8) && !added); }
 now_s += 100000; i = setup(vcd, NULL); assert(!b2l_exec_devices(&i, 8) && !added && traced == 1);
 i = setup(tool, NULL); assert(!b2l_exec_devices(&i, 8) && added == 1);
 /* airplayd (round 146): videocodecd's library, whose count above is used up, with a count of its own; its first
  * start is said though the others' lines are used up */
 const char *airp = "/usr/libexec/airplayd";
 vt = 0; i = setup(airp, NULL); assert(!b2l_exec_devices(&i, 8) && !added);
 vt = 1; traced = 0; now_s += 60;
 i = setup(airp, "A=1"); assert(!b2l_exec_devices(&i, 8) && added == 1 && i.ip_envc == 2 && has(&i, b2l_vtenc_setting) && !has(&i, b2l_cam_setting));
 assert(traced == 1);
 for (int k = 0; k < 6; k++) { now_s += 60; i = setup(airp, NULL); assert(!b2l_exec_devices(&i, 8) && added == 1); }
 i = setup("/usr/libexec/airplayd2", NULL); assert(!b2l_exec_devices(&i, 8) && !added);
 i = setup("/usr/libexec/airplay", NULL); assert(!b2l_exec_devices(&i, 8) && !added);
 traced = 0;
 for (int k = 0; k < 3; k++) { now_s += 11; i = setup(airp, NULL); assert(!b2l_exec_devices(&i, 8) && added == 1); }
 for (int k = 0; k < 20; k++) { now_s += 11; i = setup(airp, NULL); assert(!b2l_exec_devices(&i, 8) && !added); }
 /* mediaplaybackd (round 177): the same library again, a count and lines of its own, and a switch */
 const char *play = "/usr/libexec/mediaplaybackd";
 vt = 0; i = setup(play, NULL); assert(!b2l_exec_devices(&i, 8) && !added);
 vt = 1; answer = 0; i = setup(play, NULL); assert(!b2l_exec_devices(&i, 8) && !added); answer = 1; traced = 0; now_s += 60;
 i = setup(play, "A=1"); assert(!b2l_exec_devices(&i, 8) && added == 1 && i.ip_envc == 2 && has(&i, b2l_vtenc_setting) && traced == 1);
 i = setup("/usr/libexec/mediaplaybackd2", NULL); assert(!b2l_exec_devices(&i, 8) && !added);
 for (int k = 0; k < 6; k++) { now_s += 60; i = setup(play, NULL); assert(!b2l_exec_devices(&i, 8) && added == 1); }
 traced = 0;
 for (int k = 0; k < 3; k++) { now_s += 11; i = setup(play, NULL); assert(!b2l_exec_devices(&i, 8) && added == 1); }
 for (int k = 0; k < 20; k++) { now_s += 11; i = setup(play, NULL); assert(!b2l_exec_devices(&i, 8) && !added); }
 assert(traced == 1);
 /* gpsd (round 144): the same, with its own library and its own count */
 const char *gps = "/usr/libexec/gpsd";
 i = setup(gps, NULL); assert(!b2l_exec_devices(&i, 8) && !added);
 gn = 1;
 for (int k = 0; k < 6; k++) { now_s += 60; i = setup(gps, "A=1"); assert(!b2l_exec_devices(&i, 8) && added == 1 && has(&i, b2l_gnss_setting) && !has(&i, b2l_vtenc_setting)); }
 i = setup("/usr/libexec/gpsd2", NULL); assert(!b2l_exec_devices(&i, 8) && !added);
 traced = 0;
 for (int k = 0; k < 3; k++) { now_s += 11; i = setup(gps, NULL); assert(!b2l_exec_devices(&i, 8) && added == 1); }
 for (int k = 0; k < 20; k++) { now_s += 11; i = setup(gps, NULL); assert(!b2l_exec_devices(&i, 8) && !added); }
 assert(traced == 1);
 /* installd (round 153): the same */
 const char *inst = "/usr/libexec/installd";
 i = setup(inst, NULL); assert(!b2l_exec_devices(&i, 8) && !added);
 ipa = 1;
 for (int k = 0; k < 6; k++) { now_s += 60; i = setup(inst, "A=1"); assert(!b2l_exec_devices(&i, 8) && added == 1 && has(&i, b2l_ipa_setting) && !has(&i, b2l_gnss_setting)); }
 traced = 0;
 for (int k = 0; k < 3; k++) { now_s += 11; i = setup(inst, NULL); assert(!b2l_exec_devices(&i, 8) && added == 1); }
 for (int k = 0; k < 20; k++) { now_s += 11; i = setup(inst, NULL); assert(!b2l_exec_devices(&i, 8) && !added); }
 assert(traced == 1);
 /* nfcd (round 177): the same */
 const char *nfcd = "/usr/libexec/nfcd";
 i = setup(nfcd, NULL); assert(!b2l_exec_devices(&i, 8) && !added);
 nfc = 1;
 for (int k = 0; k < 6; k++) { now_s += 60; i = setup(nfcd, "A=1"); assert(!b2l_exec_devices(&i, 8) && added == 1 && has(&i, b2l_nfc_setting) && !has(&i, b2l_ipa_setting)); }
 i = setup("/usr/libexec/nfcd2", NULL); assert(!b2l_exec_devices(&i, 8) && !added);
 traced = 0;
 for (int k = 0; k < 3; k++) { now_s += 11; i = setup(nfcd, NULL); assert(!b2l_exec_devices(&i, 8) && added == 1); }
 for (int k = 0; k < 20; k++) { now_s += 11; i = setup(nfcd, NULL); assert(!b2l_exec_devices(&i, 8) && !added); }
 assert(traced == 1);
 /* audiomxd (round 136): nothing added, ever; far apart its starts say nothing, the fourth quick one in a row does, once */
 const char *audio = "/usr/libexec/audiomxd";
 for (int k = 0; k < 6; k++) { now_s += 60; i = setup(audio, "A=1"); assert(!b2l_exec_devices(&i, 8) && !added && !audio_restarts); }
 for (int k = 0; k < 3; k++) { now_s += 11; i = setup(audio, NULL); assert(!b2l_exec_devices(&i, 8) && !added && !audio_restarts); }
 for (int k = 0; k < 9; k++) { now_s += 11; i = setup(audio, NULL); assert(!b2l_exec_devices(&i, 8) && !added && audio_restarts == 1); }
 for (int k = 0; k < 9; k++) { now_s += 1; i = setup("/usr/libexec/audiomxd2", NULL); assert(!b2l_exec_devices(&i, 8) && !added && audio_restarts == 1); }
 /* locationd (round 144): the library is there and the hub has sensors, both; then that library and nothing else */
 const char *locd = "/usr/libexec/locationd";
 i = setup(locd, NULL); assert(!b2l_exec_devices(&i, 8) && !added);
 kbd = 1; i = setup(locd, NULL); assert(!b2l_exec_devices(&i, 8) && !added);
 kbd = 0; tells = 1; i = setup(locd, NULL); assert(!b2l_exec_devices(&i, 8) && !added);
 kbd = 1; now_s += 60; traced = 0;
 i = setup(locd, "A=1"); assert(!b2l_exec_devices(&i, 8) && added == 1 && i.ip_envc == 2 && has(&i, b2l_kbd_setting) && !has(&i, b2l_vtenc_setting));
 assert(started_with == 1);                      /* the driver is told of a start with the library, and of no other */
 assert(traced == 1);    /* said, though bluetoothd's hundred starts above have used up the others' lines */
 i = setup("/usr/libexec/locationd2", NULL); assert(!b2l_exec_devices(&i, 8) && !added);
 i = setup(locd, "DYLD_INSERT_LIBRARIES=/x.dylib"); now_s += 60; assert(!b2l_exec_devices(&i, 8) && !added);
 for (int k = 0; k < 6; k++) { now_s += 60; i = setup(locd, NULL); assert(!b2l_exec_devices(&i, 8) && added == 1); }
 traced = 0;
 for (int k = 0; k < 3; k++) { now_s += 10; i = setup(locd, NULL); assert(!b2l_exec_devices(&i, 8) && added == 1); }
 for (int k = 0; k < 20; k++) { now_s += 10; i = setup(locd, NULL); assert(!b2l_exec_devices(&i, 8) && !added); }
 assert(traced == 1);
 puts("exec devices tests passed");
 return 0;
}
'''
with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    (tmp / "t.c").write_text(TEST)
    exe = tmp / "t"
    subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "xnu-overlay/bsd/kern"),
                    str(tmp / "t.c"), "-o", str(exe)], check=True)
    print(subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout.strip())

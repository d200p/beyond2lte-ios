#!/usr/bin/env python3
"""Run the real /dev/hakios-audio, -torch and -camera code against a made-up kernel.

The devices and the audio plug-in's publication for each boot argument; whole
frames to the audio driver in pieces it can take, the volume, the plug-in's
log lines and the current bundle's name; the flashlight's level; the camera's
test frames as the camera library reads them (its own header describes them),
and the real cameras in their place when their driver has them.
"""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
audio_h = (ROOT / "userspace/hakios-audio/hakios.audio.h").read_text()
plugin = (ROOT / "userspace/hakios-audio/audio_plugin.c").read_text()
device = (ROOT / "xnu-overlay/bsd/kern/b2l_hakios_dev.h").read_text()
# the plug-in's side of the three requests, as written in its sources
assert "#define HAKIOS_AUDIO_SET_VOLUME _IOW('r', 1, struct hakios_audio_volume)" in audio_h
assert "ioctl(sink, _IOW('r', 2, char[200]), line)" in plugin
assert "ioctl(fd, _IOR('r', 3, char[64]), current)" in plugin
for line in ("#define B2L_HAUD_SET_VOLUME _IOW('r', 1, struct b2l_haud_volume)",
             "#define B2L_HAUD_LOG        _IOW('r', 2, char[200])",
             "#define B2L_HAUD_CURRENT    _IOR('r', 3, char[64])"):
    assert line in device, line
TEST = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stddef.h>
#include <errno.h>
#ifndef ENOTTY
#define ENOTTY 25
#endif
#ifndef ENOENT
#define ENOENT 2
#endif
#ifndef EFAULT
#define EFAULT 14
#endif
#ifndef EACCES
#define EACCES 13
#endif
#include "hakios.camera.h"
/* the kernel's names, each replaced: the host's own headers do not matter */
#define dev_t k_dev_t
#define caddr_t k_caddr_t
#define u_long k_u_long
#define user_ssize_t k_user_ssize_t
#define uio k_uio
#define proc k_proc
#define cdevsw k_cdevsw
#undef printf
#define printf k_printf
#undef strnstr
#define strnstr k_strnstr
#undef strlcpy                  /* a macro of its own in macOS's string.h */
#define strlcpy k_strlcpy
#undef bzero
#define bzero(p, n) memset((p), 0, (n))
#undef makedev
#define makedev(a, b) (((a) << 8) | (b))
#undef __unused
#define __unused __attribute__((unused))
#undef _IOW
#undef _IOR
#define _IOW(g, n, t) (0x80000000u | ((uint32_t)sizeof(t) << 16) | ((uint32_t)(g) << 8) | (n))
#define _IOR(g, n, t) (0x40000000u | ((uint32_t)sizeof(t) << 16) | ((uint32_t)(g) << 8) | (n))
#define mach_absolute_time k_now
#define DEVFS_CHAR 1
#define UID_ROOT 0
#define GID_WHEEL 0
#undef MNT_WAIT
#define MNT_WAIT 1
typedef int k_dev_t; typedef char *k_caddr_t; typedef unsigned long k_u_long; typedef long long k_user_ssize_t;
typedef void *vfs_context_t;
struct k_proc;
struct k_uio { char *at; k_user_ssize_t resid; int fail, in; };
static k_user_ssize_t uio_resid(struct k_uio *u) { return u->resid; }
static void uio_setresid(struct k_uio *u, k_user_ssize_t n) { u->resid = n; }
static int uiomove(k_caddr_t p, int n, struct k_uio *u) {
 if (u->fail) return EFAULT;
 assert(n >= 0 && n <= u->resid);
 if (u->in) memcpy(p, u->at, (size_t)n); else memcpy(u->at, p, (size_t)n);
 u->at += n; u->resid -= n; return 0;
}
struct k_cdevsw {
 int (*d_open)(k_dev_t, int, int, struct k_proc *), (*d_close)(k_dev_t, int, int, struct k_proc *);
 int (*d_read)(k_dev_t, struct k_uio *, int), (*d_write)(k_dev_t, struct k_uio *, int);
 int (*d_ioctl)(k_dev_t, k_u_long, k_caddr_t, int, struct k_proc *);
 int (*d_stop)(void), (*d_reset)(void); void *d_ttys;
 int (*d_select)(void), (*d_mmap)(void), (*d_strategy)(void), (*d_reserved_1)(void), (*d_reserved_2)(void); int d_type;
};
static int eno_rdwrt(k_dev_t d, struct k_uio *u, int f) { (void)d; (void)u; (void)f; return 19; }
static int eno_ioctl(k_dev_t d, k_u_long c, k_caddr_t p, int f, struct k_proc *q) { (void)d; (void)c; (void)p; (void)f; (void)q; return 19; }
static int eno_stop(void) { return 19; }
static int eno_reset(void) { return 19; }
static int eno_select(void) { return 19; }
static int eno_mmap(void) { return 19; }
static int eno_strat(void) { return 19; }
static int eno_getc(void) { return 19; }
static int eno_putc(void) { return 19; }
static const struct k_cdevsw *tables[8]; static int majors;
static int cdevsw_add(int index, const struct k_cdevsw *t) { assert(index == -1 && majors < 8); tables[majors] = t; return 20 + majors++; }
static struct { int dev; unsigned mode; char name[24]; } nodes[8]; static int node_count;
static void *devfs_make_node(int dev, int type, int uid, int gid, unsigned mode, const char *name) {
 assert(type == DEVFS_CHAR && uid == 0 && gid == 0 && node_count < 8);
 nodes[node_count].dev = dev; nodes[node_count].mode = mode; snprintf(nodes[node_count].name, 24, "%s", name);
 return &nodes[node_count++];
}
static int lines; static char last_line[256];
/* Stand-ins for the kernel's own: which of them the driver calls depends on the scenario's options. */
__attribute__((unused)) static void k_printf(const char *f, ...) { lines++; snprintf(last_line, sizeof last_line, "%s", f); }
__attribute__((unused)) static char *k_strnstr(const char *h, const char *n, size_t z) {
 size_t l = strlen(n);
 for (; *h && z >= l; h++, z--) if (!strncmp(h, n, l)) return (char *)(uintptr_t)h;
 return NULL;
}
__attribute__((unused)) static size_t k_strlcpy(char *d, const char *s, size_t n) { snprintf(d, n, "%s", s); return strlen(s); }
static int arg_cam = -1, arg_audio = -1;
static int PE_parse_boot_argn(const char *name, void *value, int size) {
 int v = !strcmp(name, "b2l_cam_ios") ? arg_cam : !strcmp(name, "b2l_audio_ios") ? arg_audio : -1;
 if (v < 0) return 0;
 assert(size == (int)sizeof(int)); *(int *)value = v; return 1;
}
static uint64_t now_ns = 5000000000ull; static unsigned sleeps, slept_ms;
static uint64_t k_now(void) { return now_ns; }
static void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t; }
void IOSleep(unsigned ms);
void IOSleep(unsigned ms) { sleeps++; slept_ms += ms; now_ns += (uint64_t)ms * 1000000; }
static uint32_t sink_calls, sink_frames, sink_most; static int16_t sink_first, sink_last;
static uint32_t sink_whole;                              /* what the first piece was told of the write it begins */
uint32_t b2l_audio_sink(const int16_t *frames, uint32_t count, uint32_t whole);
uint32_t b2l_audio_sink(const int16_t *frames, uint32_t count, uint32_t whole) {
 assert(whole >= count); if (!sink_calls) sink_whole = whole;
 if (!sink_calls) sink_first = frames[0];
 sink_calls++; sink_frames += count; if (count > sink_most) sink_most = count; sink_last = frames[2 * count - 1]; return count;
}
static uint32_t vol_below = 99, vol_muted = 99;
void b2l_audio_volume_set(uint32_t below, uint32_t muted);
void b2l_audio_volume_set(uint32_t below, uint32_t muted) { vol_below = below; vol_muted = muted; }
uint32_t b2l_audio_guarded(void);
uint32_t b2l_audio_guarded(void) { return 2; }
static int video_inits; void b2l_mfc_init(void); void b2l_mfc_init(void) { video_inits++; }
static int nfc_inits; void b2l_nfc_init(void); void b2l_nfc_init(void) { nfc_inits++; }
static int sd_inits; void b2l_sd_init(void); void b2l_sd_init(void) { sd_inits++; }
static int sensor_inits; void b2l_shub_init(void); void b2l_shub_init(void) { sensor_inits++; }
static int motor_inits; void b2l_haptic_init(void); void b2l_haptic_init(void) { motor_inits++; }
/* the cameras' driver (bsd/dev/b2l_camera.c): none (ENODEV) at first */
static int camera_inits, camera_closes, camera_answer = ENODEV, camera_reads; static uint32_t camera_asked[4];
void b2l_camera_init(void); void b2l_camera_init(void) { camera_inits++; }
int b2l_camera_read(struct k_uio *u); int b2l_camera_read(struct k_uio *u) { (void)u; camera_reads++; return camera_answer; }
int b2l_camera_command(uint32_t command, uint32_t a, uint32_t b, uint32_t c);
int b2l_camera_command(uint32_t command, uint32_t a, uint32_t b, uint32_t c) {
 camera_asked[0] = command; camera_asked[1] = a; camera_asked[2] = b; camera_asked[3] = c; return camera_answer;
}
int b2l_camera_open(struct k_proc *p); int b2l_camera_open(struct k_proc *p) { (void)p; return camera_answer == ENODEV ? 0 : camera_answer; }
void b2l_camera_close(void); void b2l_camera_close(void) { camera_closes++; }
static int mic_inits; void b2l_mic_dev_init(void); void b2l_mic_dev_init(void) { mic_inits++; }     /* tests/test_mic_dev.py */
static uint32_t torch_level = 99; static int torch_result;
int b2l_torch_set(uint32_t permille);
int b2l_torch_set(uint32_t permille) { torch_level = permille; return torch_result; }
static void *rootvnode;
#define vnode_mount(v) (v)
static int syncs;
static int VFS_SYNC(void *mount, int how, vfs_context_t ctx) { (void)mount; (void)ctx; assert(how == MNT_WAIT); syncs++; return 0; }
static char made[8][96]; static int made_count, fail_directory = -1;
static int b2l_apps_directory(const char *path, vfs_context_t ctx) {
 (void)ctx; if (made_count == fail_directory) return EACCES;
 assert(made_count < 8); snprintf(made[made_count++], 96, "%s", path); return 0;
}
static struct { char final[112], staging[112]; size_t bytes; unsigned mode; } published[4]; static int publish_count;
static int b2l_apps_publish(const char *final, const char *staging, const unsigned char *data, size_t bytes, unsigned mode, vfs_context_t ctx) {
 (void)ctx; (void)data; assert(publish_count < 4);
 snprintf(published[publish_count].final, 112, "%s", final); snprintf(published[publish_count].staging, 112, "%s", staging);
 published[publish_count].bytes = bytes; published[publish_count].mode = mode; publish_count++; return 0;
}
#ifndef NO_PAYLOAD
#define B2L_HAS_HAUD_PAYLOAD 1
#define B2L_HAUD_BUNDLE_NAME "HakiosAudio-0123456789ab.driver"
#define B2L_HAUD_BUNDLE_DIR "/System/Library/Audio/Plug-Ins/HAL/HakiosAudio-0123456789ab.driver"
static const unsigned char b2l_haud_executable[] = { 1, 2, 3 }, b2l_haud_plist[] = { 4, 5 };
#endif
#include "b2l_hakios_dev.h"
_Static_assert(sizeof(struct b2l_cam_frame) == sizeof(struct hakios_camera_frame), "the camera library's frame header");
_Static_assert(offsetof(struct b2l_cam_frame, sequence) == offsetof(struct hakios_camera_frame, sequence), "sequence");
_Static_assert(offsetof(struct b2l_cam_frame, margin) == offsetof(struct hakios_camera_frame, margin), "margin");
_Static_assert(offsetof(struct b2l_cam_frame, sensor) == offsetof(struct hakios_camera_frame, sensor), "sensor");
_Static_assert(offsetof(struct b2l_cam_frame, focus) == offsetof(struct hakios_camera_frame, focus), "focus");
static const struct k_cdevsw *table(const char *name) {
 for (int i = 0; i < node_count; i++) if (!strcmp(nodes[i].name, name)) { assert(nodes[i].mode == 0666); return tables[(nodes[i].dev >> 8) - 20]; }
 return NULL;
}
static unsigned char frame[sizeof(struct hakios_camera_frame) + 1280 * 5 / 4 * 960];
static uint32_t pixel(uint32_t x, uint32_t y) {
 const unsigned char *g = frame + sizeof(struct hakios_camera_frame) + (size_t)y * 1600 + x / 4 * 5;
 return (uint32_t)g[x % 4] << 2 | (g[4] >> (2 * (x % 4)) & 3);
}
int main(void) {
 struct k_uio u; int context;
 (void)&u; (void)&pixel; (void)&table;      /* the short scenarios use none of them */
 (void)&rootvnode; (void)&VFS_SYNC; (void)&b2l_apps_directory; (void)&b2l_apps_publish;   /* nor a kernel without the plug-in */
#if SCENARIO == 1
 arg_cam = 0; arg_audio = 0;
 b2l_hakios_seed(&context);
 assert(!majors && !node_count && !made_count && !publish_count && lines == 1 && !camera_inits && video_inits == 1 && sensor_inits == 1 && !motor_inits && !mic_inits);
#elif SCENARIO == 3
 fail_directory = 2;
 b2l_hakios_seed(&context);
 assert(node_count == 3 && made_count == 2 && !publish_count && !syncs && table("hakios-audio") && video_inits == 1 && sensor_inits == 1 && motor_inits == 1 && mic_inits == 1);
#else
 b2l_hakios_seed(&context);
 b2l_hakios_seed(&context);                                   /* once only */
 assert(video_inits == 1 && camera_inits == 1 && mic_inits == 1 && majors == 3 && node_count == 3 && table("hakios-torch") && table("hakios-camera") && table("hakios-audio"));
 const struct k_cdevsw *audio = table("hakios-audio"), *torch = table("hakios-torch"), *camera = table("hakios-camera");
 assert(audio != torch && torch != camera && !audio->d_open(0, 0, 0, NULL) && !audio->d_close(0, 0, 0, NULL));
 char current[64]; memset(current, 'x', sizeof current);
 assert(!audio->d_ioctl(0, B2L_HAUD_CURRENT, current, 0, NULL));
#ifdef NO_PAYLOAD
 assert(!made_count && !publish_count && current[0] == 0);
#else
 assert(made_count == 4 && !strcmp(made[0], "/System/Library/Audio") && !strcmp(made[1], "/System/Library/Audio/Plug-Ins") &&
     !strcmp(made[2], "/System/Library/Audio/Plug-Ins/HAL") && !strcmp(made[3], B2L_HAUD_BUNDLE_DIR));
 assert(publish_count == 2 && syncs == 1 && !strcmp(published[0].final, B2L_HAUD_BUNDLE_DIR "/Info.plist") &&
     published[0].bytes == 2 && published[0].mode == 0644 && !strcmp(published[1].final, B2L_HAUD_BUNDLE_DIR "/HakiosAudio") &&
     published[1].bytes == 3 && published[1].mode == 0755 && strcmp(published[0].staging, published[0].final) &&
     strcmp(published[1].staging, published[1].final) && strcmp(published[0].staging, published[1].staging));
 assert(!strcmp(current, B2L_HAUD_BUNDLE_NAME) && strstr(B2L_HAUD_BUNDLE_DIR, current));
#endif
 /* audio: 1000 frames reach the driver whole, in pieces of at most 256; a tail that is no frame is dropped */
 static int16_t pcm[2 * 1000 + 1];
 for (int i = 0; i < 2001; i++) pcm[i] = (int16_t)(i - 900);
 u = (struct k_uio){ (char *)pcm, 4000, 0, 1 };
 assert(!audio->d_write(0, &u, 0) && !u.resid && sink_frames == 1000 && sink_calls == 4 && sink_most == 256 && sink_whole == 1000 &&
     sink_first == -900 && sink_last == 1999 - 900);
 sink_calls = sink_frames = 0;
 u = (struct k_uio){ (char *)pcm, 4 * 256 + 3, 0, 1 };
 assert(!audio->d_write(0, &u, 0) && sink_frames == 256 && sink_calls == 1);
 u = (struct k_uio){ (char *)pcm, 400, 1, 1 };
 assert(audio->d_write(0, &u, 0) == EFAULT && sink_frames == 256);
 u = (struct k_uio){ (char *)pcm, 64, 0, 0 };
 assert(audio->d_read(0, &u, 0) == 19);                      /* nothing to read: the microphone is another device */
 /* the volume iOS sets */
 struct b2l_haud_volume volume = { 12, 1 };
 assert(!audio->d_ioctl(0, B2L_HAUD_SET_VOLUME, (char *)&volume, 0, NULL) && vol_below == 12 && vol_muted == 1);
 /* the plug-in's lines: cut at 199, the HAL's questions dropped, 1500 a boot */
 char text[200]; memset(text, 'a', sizeof text);
 lines = 0;
 assert(!audio->d_ioctl(0, B2L_HAUD_LOG, text, 0, NULL) && lines == 1 && text[199] == 0);
 snprintf(text, sizeof text, "hakios: asked for what it does not have: 'xyz'\n");
 assert(!audio->d_ioctl(0, B2L_HAUD_LOG, text, 0, NULL) && lines == 1);
 snprintf(text, sizeof text, "hakios: audio: a line\n");
 for (int i = 0; i < 3000; i++) assert(!audio->d_ioctl(0, B2L_HAUD_LOG, text, 0, NULL));
 assert(lines == 1500);
 assert(audio->d_ioctl(0, 0x1234, text, 0, NULL) == ENOTTY);
 /* the flashlight: one 32-bit level; the driver's refusal is an error for the writer */
 uint32_t level = 437;
 u = (struct k_uio){ (char *)&level, 4, 0, 1 };
 assert(!torch->d_write(0, &u, 0) && torch_level == 437);
 level = 0; u = (struct k_uio){ (char *)&level, 4, 0, 1 };
 assert(!torch->d_write(0, &u, 0) && torch_level == 0);
 torch_result = -536870184; level = 1000; u = (struct k_uio){ (char *)&level, 4, 0, 1 };
 assert(torch->d_write(0, &u, 0) == EIO && torch_level == 1000);
 torch_result = 0; torch_level = 5;
 u = (struct k_uio){ (char *)pcm, 3, 0, 1 }; assert(torch->d_write(0, &u, 0) == EINVAL);
 u = (struct k_uio){ (char *)pcm, 8, 0, 1 }; assert(torch->d_write(0, &u, 0) == EINVAL && torch_level == 5);
 u = (struct k_uio){ (char *)pcm, 4, 0, 0 }; assert(torch->d_read(0, &u, 0) == 19 && torch->d_ioctl(0, 1, text, 0, NULL) == 19);
 /* the camera: a buffer of the header's size learns the frame's size */
 struct hakios_camera_frame *h = (struct hakios_camera_frame *)(void *)frame;
 u = (struct k_uio){ (char *)frame, sizeof *h - 1, 0, 0 }; assert(camera->d_read(0, &u, 0) == EINVAL);
 u = (struct k_uio){ (char *)frame, sizeof *h, 0, 0 };
 assert(!camera->d_read(0, &u, 0) && !u.resid && !memcmp(h->magic, HAKIOS_CAMERA_MAGIC, 8) && h->header_bytes == sizeof *h &&
     h->width == 1280 && h->height == 960 && h->stride == 1600 && h->format == 1 && h->sequence == 1 && h->sensor == 1 &&
     h->focus == HAKIOS_CAMERA_NO_FOCUS && h->exposure_lines + h->margin <= h->frame_lines && h->gain >= h->gain_unity &&
     h->frame_lines >= h->frame_lines_min && h->frame_lines <= h->frame_lines_max && !sleeps);
 /* a whole frame, 30 a second: the reader that comes back at once waits for the rest of the 33 ms */
 now_ns += 3000000;
 u = (struct k_uio){ (char *)frame, sizeof frame + 100, 0, 0 };
 assert(!camera->d_read(0, &u, 0) && u.resid == 100 && h->sequence == 2 && sleeps == 1 && slept_ms >= 30 && slept_ms <= 32);
 /* RAW10, four pixels in five bytes: a ramp from the black level up, and a white band that moves */
 uint32_t white = 0, ramp = 0, previous = 0;
 for (uint32_t x = 0; x < 1280; x += 4) {
  uint32_t v = pixel(x, 480);
  assert(v == pixel(x + 3, 480) && v >= h->black && v < 1024);
  if (v == 1000) white++; else { assert(v >= previous); previous = v; ramp++; }
 }
 assert(white == 5 * 6 && ramp == 320 - white && pixel(1100, 959) > pixel(1100, 0) && pixel(100, 0) < pixel(1100, 0));
 uint32_t band = 0; while (pixel(band, 0) != 1000) band += 4;
 now_ns += 40000000;
 u = (struct k_uio){ (char *)frame, sizeof frame, 0, 0 };
 assert(!camera->d_read(0, &u, 0) && !u.resid && h->sequence == 3 && sleeps == 1 && h->time == now_ns);
 uint32_t next = 0; while (pixel(next, 0) != 1000) next += 4;
 assert(next != band);
 /* a short buffer gets what fits */
 memset(frame, 0, sizeof frame); now_ns += 40000000;
 u = (struct k_uio){ (char *)frame, sizeof *h + 1600 + 10, 0, 0 };
 assert(!camera->d_read(0, &u, 0) && !u.resid && frame[sizeof *h + 1600 + 9] && !frame[sizeof *h + 1600 + 10]);
 /* commands: another sensor is said in the frames; the rest is taken and ignored */
 struct hakios_camera_command command = { HAKIOS_CAMERA_SENSOR, 0, 2, ~0u, 0, 0 };
 u = (struct k_uio){ (char *)&command, sizeof command, 0, 1 }; assert(!camera->d_write(0, &u, 0) && !u.resid);
 now_ns += 40000000; u = (struct k_uio){ (char *)frame, sizeof *h, 0, 0 }; assert(!camera->d_read(0, &u, 0) && h->sensor == 2);
 command = (struct hakios_camera_command){ HAKIOS_CAMERA_SENSOR, 0, 9, 0, 0, 0 };
 u = (struct k_uio){ (char *)&command, sizeof command, 0, 1 }; assert(!camera->d_write(0, &u, 0));
 command = (struct hakios_camera_command){ HAKIOS_CAMERA_EXPOSURE, 0, 100, 300, 0, 0 };
 u = (struct k_uio){ (char *)&command, sizeof command, 0, 1 }; assert(!camera->d_write(0, &u, 0));
 command = (struct hakios_camera_command){ HAKIOS_CAMERA_KEEP, 64, 4, 4, 16, 3 };
 u = (struct k_uio){ (char *)&command, sizeof command + 64, 0, 1 }; assert(!camera->d_write(0, &u, 0) && !u.resid);
 now_ns += 40000000; u = (struct k_uio){ (char *)frame, sizeof *h, 0, 0 }; assert(!camera->d_read(0, &u, 0) && h->sensor == 2);
 u = (struct k_uio){ (char *)&command, sizeof command - 1, 0, 1 }; assert(camera->d_write(0, &u, 0) == EINVAL);
 assert(camera->d_ioctl(0, 1, text, 0, NULL) == 19);
 /* the sensors: their driver's answer is the device's, a frame's as an error's, and nothing of the pattern with it */
 assert(!camera->d_open(0, 0, 0, NULL) && !camera_closes && !camera->d_close(0, 0, 0, NULL) && camera_closes == 1 && camera_reads);
 for (int i = 0; i < 2; i++) {
  camera_answer = i ? EIO : 0; memset(frame, 0x5A, sizeof *h);
  u = (struct k_uio){ (char *)frame, sizeof frame, 0, 0 }; assert(camera->d_read(0, &u, 0) == camera_answer && frame[0] == 0x5A);
  command = (struct hakios_camera_command){ HAKIOS_CAMERA_EXPOSURE, 0, 100, 300, 7, 0 };
  u = (struct k_uio){ (char *)&command, sizeof command, 0, 1 };
  assert(camera->d_write(0, &u, 0) == camera_answer && camera_asked[0] == 1 && camera_asked[1] == 100 && camera_asked[2] == 300 && camera_asked[3] == 7);
 }
 assert(camera->d_open(0, 0, 0, NULL) == EIO);
#endif
 puts("hakios device tests passed");
 return 0;
}
'''
with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    fake = tmp / "fake"
    for name in ("sys/conf.h", "sys/ioccom.h", "sys/uio.h", "miscfs/devfs/devfs.h", "kern/clock.h"):
        (fake / name).parent.mkdir(parents=True, exist_ok=True)
        (fake / name).write_text("")
    (tmp / "t.c").write_text(TEST)
    for scenario, extra in ((0, []), (1, []), (2, ["-DNO_PAYLOAD"]), (3, [])):
        exe = tmp / f"t{scenario}"
        subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", f"-DSCENARIO={scenario}", *extra,
                        "-I", str(fake), "-I", str(ROOT / "xnu-overlay/bsd/kern"), "-I", str(ROOT / "userspace/camera27"),
                        str(tmp / "t.c"), "-o", str(exe)], check=True)
        out = subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout.strip()
        assert out == "hakios device tests passed", out
print("hakios device tests passed")

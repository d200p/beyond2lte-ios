#!/usr/bin/env python3
"""Round 144: /dev/hakios-mic2 (two microphones since round 148), from the kernel's side and from iOS's.

b2l_mic_dev.h as it is against a made-up kernel, read by the audio plug-in's
own functions as they are: who may open the device, whole reads or silence,
the mark's file (missing, another kernel's, cut short, a disk that takes no
write), no device when the
driver says so; and the jack's three nodes beside it (round 151). And two things iOS's programs do with it: a rate or a format
the plug-in has not is refused and named, a few times only; the camera goes on
without sound when its audio source does not find its format.
"""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
KERN = ROOT / "xnu-overlay/bsd/kern"
plugin = (ROOT / "userspace/hakios-audio/audio_plugin.c").read_text(encoding="utf-8")
camera = (ROOT / "userspace/camera27/camera27.c").read_text(encoding="utf-8")
seed = (KERN / "b2l_userspace_seed.h").read_text(encoding="utf-8")
hakios = (KERN / "b2l_hakios_dev.h").read_text(encoding="utf-8")
assert seed.index('#include "b2l_hakios_dev.h"') < seed.index('#include "b2l_mic_dev.h"')
# made before the audio device, so before audiomxd could look for either
assert hakios.index("\tb2l_mic_dev_init();") < hakios.index("cdevsw_add(-1, &b2l_haud_cdevsw)")
assert 'open("/dev/hakios-mic2", O_RDONLY | O_NONBLOCK)' in plugin


def cut(text, first, last):
    a = text.index(first)
    return text[a:text.index(last, a)]


MIC = cut(plugin, "static int mic = -1;", "static struct b2l_mic_eq mic_eq;") + cut(plugin, "static void\ncodec_open(void)", "static void haptic_open(void);")
REFUSED = cut(plugin, "static bool\nrefusal_said(void)", "static OSStatus\nset_property_data(")
ASKED = cut(plugin, "\tif (address->mSelector == kAudioDevicePropertyNominalSampleRate) {\n\t\tif (size == sizeof(Float64)",
            "\n}\n\n/*\n * The microphones (the device")
SOURCE = cut(camera, "#define ERROR_NO_SUCH_THING", "static int\nno_stabilization(")

TEST = r'''
#include <assert.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
#ifndef EPERM
#define EPERM 1
#endif
#ifndef ENXIO
#define ENXIO 6
#endif
#ifndef EBUSY
#define EBUSY 16
#endif
#ifndef EFAULT
#define EFAULT 14
#endif
#ifndef ENOSPC
#define ENOSPC 28
#endif
#ifndef EINVAL
#define EINVAL 22
#endif
/* ---- the kernel ---- */
#define dev_t k_dev_t
#define caddr_t k_caddr_t
#define user_ssize_t k_user_ssize_t
#define uio k_uio
#define proc k_proc
#define cdevsw k_cdevsw
#define printf k_printf
#undef makedev
#undef minor
#define makedev(a, b) (((a) << 8) | (b))
#define minor(d) ((d) & 255)
#undef _IOWR
#define _IOWR(g, n, t) ((k_u_long)((g) << 8 | (n) | sizeof(t) << 16))
#undef __unused
#define __unused __attribute__((unused))
#define DEVFS_CHAR 1
#define UID_ROOT 0
#define GID_WHEEL 0
#define FREAD 1
#undef FWRITE
#define FWRITE 2
#undef O_CREAT
#define O_CREAT 0x200
typedef int k_dev_t; typedef char *k_caddr_t; typedef unsigned long k_u_long;
#define u_long k_u_long
#ifndef ENOTTY
#define ENOTTY 25
#endif
#ifndef ENODEV
#define ENODEV 19
#endif
typedef long long k_user_ssize_t;
struct k_proc;
struct k_uio { char *at; k_user_ssize_t resid; int fail, in; };
static k_user_ssize_t uio_resid(struct k_uio *u) { return u->resid; }
static int uiomove(k_caddr_t p, int n, struct k_uio *u) {
 if (u->fail) return EFAULT;
 assert(n > 0 && n <= u->resid && n <= 1024); if (u->in) memcpy(p, u->at, (size_t)n); else memcpy(u->at, p, (size_t)n); u->at += n; u->resid -= n; return 0;
}
struct k_cdevsw {
 int (*d_open)(k_dev_t, int, int, struct k_proc *), (*d_close)(k_dev_t, int, int, struct k_proc *);
 int (*d_read)(k_dev_t, struct k_uio *, int), (*d_write)(k_dev_t, struct k_uio *, int);
 int (*d_ioctl)(k_dev_t, k_u_long, k_caddr_t, int, struct k_proc *), (*d_stop)(void), (*d_reset)(void); void *d_ttys;
 int (*d_select)(void), (*d_mmap)(void), (*d_strategy)(void), (*d_reserved_1)(void), (*d_reserved_2)(void); int d_type;
};
static int eno_rdwrt(k_dev_t d, struct k_uio *u, int f) { (void)d; (void)u; (void)f; return 19; }
static int eno_no(void) { return 19; }
static int eno_ioctl(k_dev_t d, k_u_long c, k_caddr_t a, int f, struct k_proc *p) { (void)d; (void)c; (void)a; (void)f; (void)p; return 19; }
#define eno_stop eno_no
#define eno_reset eno_no
#define eno_select eno_no
#define eno_mmap eno_no
#define eno_strat eno_no
#define eno_getc eno_no
#define eno_putc eno_no
static const struct k_cdevsw *device, *jack_device; static unsigned node_mode; static char node_name[24], jack_nodes[4][24];
static int cdevsw_add(int index, const struct k_cdevsw *t) { assert(index == -1 && !jack_device); if (device) { jack_device = t; return 25; } device = t; return 24; }
static void *devfs_make_node(int dev, int type, int uid, int gid, unsigned mode, const char *name) {
 assert(type == DEVFS_CHAR && !uid && !gid && mode == 0666);
 if (dev != 24 << 8) { static int n; assert(dev == (25 << 8) + n || (n == 2 && dev == (24 << 8) + 1)); snprintf(jack_nodes[n], 24, "%s", name); return jack_nodes[n++]; }
 node_mode = mode; snprintf(node_name, 24, "%s", name); return node_name;
}
static unsigned lines; static char line_[512];
__attribute__((__format__(__printf__, 1, 2))) static void k_printf(const char *f, ...) {
 va_list a; va_start(a, f); assert(vsnprintf(line_, sizeof line_, f, a) < 255); va_end(a); lines++;
}
static const char *who_runs = "audiomxd"; static bool root_runs;
static void proc_selfname(char *b, int n) { snprintf(b, (size_t)n, "%s", who_runs); }
typedef int kauth_cred_t;
static kauth_cred_t kauth_cred_get(void) { return 1; }
static int kauth_cred_issuser(kauth_cred_t c) { return c && root_runs; }
/* the mark's file */
typedef int *vnode_t; typedef void *vfs_context_t;
#define NULLVP NULL
#define VNODE_LOOKUP_NOFOLLOW 1
#define UIO_READ 0
#define UIO_WRITE 1
#define UIO_SYSSPACE 2
#define IO_SYNC 4
#define F_FULLFSYNC 51
static char file[64]; static int file_bytes = -1, file_open, flushed; static bool file_odd; static int the_vnode;
static int disk_opens = 0, disk_writes = 0, disk_leaves = 0;                    /* errors, and bytes that did not fit */
static vfs_context_t vfs_context_kernel(void) { return &the_vnode; }
static int vfs_context_ucred(vfs_context_t c) { (void)c; return 0; }
static void *vfs_context_proc(vfs_context_t c) { return c; }
static int vnode_open(const char *path, int mode, int cmode, int flags, vnode_t *vp, vfs_context_t c) {
 (void)c; assert(!strcmp(path, "/usr/local/lib/.b2l-mic-start") && flags == VNODE_LOOKUP_NOFOLLOW);
 if (disk_opens && (mode & O_CREAT)) return disk_opens;
 if (file_bytes < 0) { if (!(mode & O_CREAT)) return 2; assert(cmode == 0644); file_bytes = 0; }
 file_open++; *vp = &the_vnode; return 0;
}
static int vnode_close(vnode_t vp, int flags, vfs_context_t c) { (void)c; (void)flags; assert(vp == &the_vnode); file_open--; return 0; }
static bool vnode_isreg(vnode_t vp) { (void)vp; return !file_odd; }
static int vn_rdwr(int rw, vnode_t vp, char *base, int len, long long offset, int seg, int ioflag, int cred, int *resid, void *p) {
 (void)vp; (void)ioflag; (void)cred; (void)p; assert(seg == UIO_SYSSPACE && offset == 0 && len == 19);
 if (rw == UIO_WRITE && (disk_writes || disk_leaves)) { *resid = disk_leaves; return disk_writes; }
 if (rw == UIO_WRITE) { memcpy(file, base, (size_t)len); if (file_bytes < len) file_bytes = len; *resid = 0; return 0; }
 const int n = file_bytes < len ? file_bytes : len; memcpy(base, file, (size_t)n); *resid = len - n; return 0;
}
static int VNOP_IOCTL(vnode_t vp, int what, void *a, int b, vfs_context_t c) { (void)vp; (void)a; (void)b; (void)c; assert(what == F_FULLFSYNC); flushed++; return 0; }
static char version[32] = "Darwin one";
void b2l_sha256(const void *p, size_t n, uint8_t out[32]);
void b2l_sha256(const void *p, size_t n, uint8_t out[32]) { memset(out, 0, 32); for (size_t i = 0; i < n; i++) out[i % 8] = (uint8_t)(out[i % 8] * 31 + ((const char *)p)[i]); }
/* the driver */
static char (*mark_read_)(void); static int (*mark_write_)(char); static int prepared = 1, driver_error, listening; static uint32_t have, asked_for, kind_now; static int16_t next_sample;
int b2l_mic_prepare(char (*r)(void), int (*w)(char));
int b2l_mic_prepare(char (*r)(void), int (*w)(char)) { mark_read_ = r; mark_write_ = w; return prepared; }
int b2l_mic_open(uint32_t kind); void b2l_mic_close(uint32_t kind); uint32_t b2l_mic_ready(uint32_t want, uint32_t kind); uint32_t b2l_mic_take(int16_t *out, uint32_t n, uint32_t kind);
int b2l_mic_open(uint32_t kind) { if (driver_error) return driver_error; if (listening) return EBUSY; listening = 1; kind_now = kind; return 0; }
void b2l_mic_close(uint32_t kind) { assert(!listening || kind == kind_now); listening = 0; }
uint32_t b2l_mic_ready(uint32_t want, uint32_t kind) { asked_for = want; return kind == kind_now && have >= want ? want : 0; }
/* the jack's driver */
static int jack_prepared, jack_opened, phones_opened, wait_error; static uint32_t jack_gen = 3, jack_state = 3, waited_gen, waited_ms, sunk; static int16_t last_sunk;
int b2l_jack_prepare(void); int b2l_jack_open(void); uint32_t b2l_jack_state(uint32_t *gen); int b2l_jack_wait(uint32_t gen, uint32_t ms);
int b2l_phones_open(void); void b2l_phones_close(void); uint32_t b2l_phones_sink(const int16_t *lr, uint32_t n);
int b2l_jack_prepare(void) { return jack_prepared; }
int b2l_jack_open(void) { jack_opened++; return 0; }
uint32_t b2l_jack_state(uint32_t *gen) { *gen = jack_gen; return jack_state; }
int b2l_jack_wait(uint32_t gen, uint32_t ms) { waited_gen = gen; waited_ms = ms; return wait_error; }
int b2l_phones_open(void) { if (phones_opened) return EBUSY; phones_opened = 1; return 0; }
void b2l_phones_close(void) { phones_opened = 0; }
uint32_t b2l_phones_sink(const int16_t *lr, uint32_t n) { assert(n && n <= 256); sunk += n; last_sunk = lr[2 * n - 1]; return n; }
uint32_t b2l_mic_take(int16_t *out, uint32_t n, uint32_t kind) {
 if (!listening || kind != kind_now) return 0;
 assert(n && n <= 128 && n <= have); for (uint32_t i = 0; i < n; i++) { out[2 * i] = next_sample; out[2 * i + 1] = (int16_t)-next_sample++; } have -= n; return n;
}
#include "b2l_mic_dev.h"
#undef printf

/* ---- iOS: the plug-in's functions over that device ---- */
typedef uint32_t UInt32; typedef uint64_t UInt64; typedef double Float64; typedef int32_t OSStatus;
#define HAKIOS_AUDIO_RATE 48000
#undef O_RDONLY
#define O_RDONLY 0
#undef O_NONBLOCK
#define O_NONBLOCK 4
#undef errno
#undef strerror
static int errno_;
#define errno errno_
#define strerror(e) ((e) == EPERM ? "not permitted" : (e) == ENXIO ? "not configured" : "another error")
static char told[4096]; static unsigned tellings;
__attribute__((__format__(__printf__, 1, 2))) static void say(const char *f, ...) {
 char l[512]; va_list a; va_start(a, f); int n = vsnprintf(l, sizeof l, f, a); va_end(a);
 assert(n < 199);                                                              /* the kernel takes no more of a line */
 snprintf(told, sizeof told, "%s", l); tellings++;
}
static int k_open(const char *path, int flags) {
 assert(!strcmp(path, "/dev/hakios-mic2") && flags == (O_RDONLY | O_NONBLOCK));
 int e = device->d_open(0, FREAD, 0, NULL); if (e) { errno = e; return -1; } return 7;
}
static long k_read(int fd, void *p, size_t n) {
 struct k_uio u = { (char *)p, (k_user_ssize_t)n, 0, 0 }; assert(fd == 7);
 int e = device->d_read(0, &u, O_NONBLOCK); return e ? -1 : (long)((k_user_ssize_t)n - u.resid);
}
static void k_close(int fd) { assert(fd == 7); device->d_close(0, 0, 0, NULL); }
#include "b2l_mic_eq.h"
#define CODEC_CHANNELS 4
static unsigned filters_read;
static struct b2l_mic_eq mic_eq;
static void mic_filters_read(void) { if (!filters_read++) b2l_mic_eq_flat(&mic_eq); }
#define open k_open
#define read k_read
#define close k_close
#define ssize_t long
@@MIC@@
#undef open
#undef read
#undef close
enum { kAudioDevicePropertyNominalSampleRate = 1, kAudioDeviceUnsupportedFormatError = -1000, kAudioHardwareBadPropertySizeError = -1001,
       kAudioFormatFlagIsSignedInteger = 4 };
typedef struct { Float64 mSampleRate; UInt32 mFormatID, mFormatFlags, mBytesPerPacket, mFramesPerPacket, mBytesPerFrame, mChannelsPerFrame, mBitsPerChannel; } AudioStreamBasicDescription;
static AudioStreamBasicDescription format_of(UInt32 object) { (void)object; return (AudioStreamBasicDescription){ 48000, 'lpcm', 12, 8, 1, 8, 4, 16 }; }
@@REFUSED@@
static OSStatus set(UInt32 object, UInt32 selector, UInt32 size, const void *data) {
 const struct { UInt32 mSelector; } where = { selector }, *address = &where;
@@ASKED@@
}
/* ---- iOS: the camera's audio source ---- */
typedef struct error { long code; } *id; typedef const char *SEL; typedef bool BOOL; typedef BOOL (*IMP)(id, SEL, id *);
#define nil NULL
#define YES true
static long k_code(id e, SEL s) { assert(!strcmp(s, "code")); return e->code; }
#define objc_msgSend k_code
#define sel_registerName(n) n
@@SOURCE@@
static void film_sound_was(bool started) { (void)started; }                      /* (test_film_sound.py's) */
static struct error source_error; static BOOL source_starts;
static BOOL source(id self, SEL s, id *e) { (void)self; (void)s; if (!source_starts && e) *e = source_error.code ? &source_error : nil; return source_starts; }

int main(void) {
 static int16_t pcm[4 * 5000]; char letter;
 /* no microphone wanted: no device, and the plug-in gives silence */
 prepared = 0; b2l_mic_dev_init(); assert(!device);
 prepared = 1; jack_prepared = 1; b2l_mic_dev_init(); lines--; assert(jack_device && !strcmp(jack_nodes[0], "hakios-jack") && !strcmp(jack_nodes[1], "hakios-phones") && !strcmp(jack_nodes[2], "hakios-headset"));
 assert(device && node_mode == 0666 && !strcmp(node_name, "hakios-mic2") && lines == 1 && !listening);
 assert(device->d_write(0, NULL, 0) == 19);

 /* who may listen */
 who_runs = "SomeApp"; assert(device->d_open(0, FREAD, 0, NULL) == EPERM && !listening && lines == 2 && strstr(line_, "SomeApp may not listen"));
 who_runs = "audiomxd2"; assert(device->d_open(0, FREAD, 0, NULL) == EPERM);
 who_runs = ""; assert(device->d_open(0, FREAD, 0, NULL) == EPERM);
 for (int i = 0; i < 100; i++) assert(device->d_open(0, FREAD, 0, NULL) == EPERM);
 assert(lines == 17);                                                          /* said sixteen times */
 who_runs = "sh"; root_runs = true; assert(device->d_open(0, FREAD, 0, NULL) == 0 && listening); device->d_close(0, 0, 0, NULL); root_runs = false;
 who_runs = "audiomxd"; assert(device->d_open(0, FREAD | FWRITE, 0, NULL) == EPERM && !listening);

 /* the headset's microphone is the second node: its own kind, and nothing of the other's */
 assert(device->d_open(1, FREAD, 0, NULL) == 0 && kind_now == 1); have = 200; next_sample = 5;
 { struct k_uio u = { (char *)pcm, 512, 0, 0 }; assert(!device->d_read(0, &u, 0) && u.resid == 512 && !device->d_read(1, &u, 0) && u.resid == 0 && pcm[0] == 5); } device->d_close(1, 0, 0, NULL); kind_now = 0;
 /* the jack: who may ask, the question and its answer, the samples in pieces */
 who_runs = "SomeApp"; assert(jack_device->d_open(0, FREAD, 0, NULL) == EPERM && jack_device->d_open(1, FWRITE, 0, NULL) == EPERM && !jack_opened && !phones_opened); who_runs = "audiomxd";
 assert(!jack_device->d_open(0, FREAD, 0, NULL) && jack_opened == 1 && !jack_device->d_open(1, FWRITE, 0, NULL) && phones_opened && jack_device->d_open(1, FWRITE, 0, NULL) == EBUSY);
 { struct b2l_jack_answer a = { 2, 0xffffffffu, 9 }; assert(!jack_device->d_ioctl(0, B2L_JACK_WAIT, (k_caddr_t)&a, 0, NULL) && waited_gen == 2 && waited_ms == 600000 && a.gen == 3 && a.state == 3);
   wait_error = 4; a.state = 9; assert(jack_device->d_ioctl(0, B2L_JACK_WAIT, (k_caddr_t)&a, 0, NULL) == 4 && a.state == 9);
   assert(jack_device->d_ioctl(1, B2L_JACK_WAIT, (k_caddr_t)&a, 0, NULL) == ENOTTY && jack_device->d_ioctl(0, 7, (k_caddr_t)&a, 0, NULL) == ENOTTY); }
 { for (int i = 0; i < 1200; i++) pcm[i] = (int16_t)i; struct k_uio u = { (char *)pcm, 2400, 0, 1 }; assert(jack_device->d_write(0, &u, 0) == ENODEV && !jack_device->d_write(1, &u, 0) && !u.resid && sunk == 600 && last_sunk == 1199); }
 { struct k_uio u = { (char *)pcm, 2400, 1, 1 }; assert(jack_device->d_write(1, &u, 0) == EFAULT && sunk == 600); }
 jack_device->d_close(0, 0, 0, NULL); assert(phones_opened); jack_device->d_close(1, 0, 0, NULL); assert(!phones_opened);

 /* the plug-in listens: silence until there is a whole read, then everything in order */
 codec_open(); assert(listening && filters_read == 1 && strstr(told, "(/dev/hakios-mic2: open)") && device->d_open(0, FREAD, 0, NULL) == EBUSY);
#define SILENT(n) (!pcm[0] && !pcm[4 * (n) - 1])
/* the bottom one for iOS's first and last channel, the top one for the two between, without a filter just as they came */
#define FRAME(i, v) (pcm[4 * (i)] == (v) && pcm[4 * (i) + 1] == -(v) && pcm[4 * (i) + 2] == -(v) && pcm[4 * (i) + 3] == (v))
 have = 511; next_sample = 1000; memset(pcm, 9, sizeof pcm);
 codec_read(pcm, 512); assert(asked_for == 512 && SILENT(512) && pcm[2048] && mic_short == 0);
 have = 512 + 4096; codec_read(pcm, 512); assert(FRAME(0, 1000) && FRAME(511, 1511) && have == 4096 && mic_first == 512);
 codec_read(pcm, 4096); assert(FRAME(0, 1512) && FRAME(511, 2023) && FRAME(512, 2024) && FRAME(4095, 5607) && have == 0 && asked_for == 4096);
 codec_read(pcm, 512); assert(SILENT(512) && mic_short == 1);
 have = 5000; codec_read(pcm, 4196); assert(FRAME(4095, 5608 + 4095) && FRAME(4195, 5608 + 4195) && asked_for == 100);      /* more than one read */
 assert(mic_peak[0] == 5608 + 4195 && mic_peak[1] == mic_peak[0]);
 codec_close(); assert(!listening && mic == -1);
 driver_error = ENXIO; codec_open(); assert(mic == -1 && strstr(told, "not configured") && !mic_peak[0]); codec_read(pcm, 512); assert(SILENT(512)); codec_close(); driver_error = 0;
 /* a read larger than the largest, an odd one, none, one that faults */
 listening = 1; have = 1u << 20; next_sample = 0;
 { struct k_uio u = { (char *)pcm, 20000, 0, 0 }; assert(!device->d_read(0, &u, 0) && asked_for == 4096 && u.resid == 20000 - 16384 && pcm[8191] == -4095); }
 { struct k_uio u = { (char *)pcm, 15, 0, 0 }; assert(!device->d_read(0, &u, 0) && asked_for == 3 && u.resid == 3); }
 { struct k_uio u = { (char *)pcm, 3, 0, 0 }; assert(!device->d_read(0, &u, 0) && asked_for == 0 && u.resid == 3); }
 { struct k_uio u = { (char *)pcm, 512, 1, 0 }; assert(device->d_read(0, &u, 0) == EFAULT); }
 listening = 0; { struct k_uio u = { (char *)pcm, 512, 0, 0 }; assert(!device->d_read(0, &u, 0) && u.resid == 512); }     /* switched off between */

 /* the mark: this kernel's letter and nobody else's */
 assert(mark_read_() == 0 && file_bytes == -1);
 assert(mark_write_('S') && file_bytes == 19 && flushed == 1 && mark_read_() == 'S'); assert(mark_write_('D') && mark_read_() == 'D' && !file_open);
 /* a disk that takes nothing: the driver is told so, and the log once for each error */
 { unsigned from = lines;
   disk_opens = 30; for (int i = 0; i < 9; i++) assert(!mark_write_('S')); assert(lines == from + 1 && strstr(line_, "error 30")); disk_opens = 0;
   disk_writes = 28; for (int i = 0; i < 9; i++) assert(!mark_write_('S')); assert(lines == from + 2 && strstr(line_, "error 28")); disk_writes = 0;
   disk_leaves = 5; assert(!mark_write_('S') && lines == from + 2 + (ENOSPC != 28)); disk_leaves = 0;
   file_odd = true; assert(!mark_write_('S')); file_odd = false; assert(strstr(line_, "could not be written"));
   assert(flushed == 2 && !file_open && mark_read_() == 'D' && mark_write_('D')); }
 letter = file[5]; file[5] = letter == '0' ? '1' : '0'; assert(mark_read_() == 0); file[5] = letter; assert(mark_read_() == 'D');
 file_bytes = 18; assert(mark_read_() == 0); file_bytes = 19; file_odd = true; assert(mark_read_() == 0 && !file_open);

 /* a rate and a format the plug-in has not: refused, named, forty times at most */
 Float64 rate = 48000; assert(set(5, 1, 8, &rate) == 0); tellings = 0;
 rate = 44100; assert(set(5, 1, 8, &rate) == kAudioDeviceUnsupportedFormatError && strstr(told, "object 5: a nominal rate of "));
 AudioStreamBasicDescription f = format_of(0); assert(set(6, 2, sizeof f, &f) == 0 && set(6, 2, 4, &f) == kAudioHardwareBadPropertySizeError && tellings == 1);
 f.mChannelsPerFrame = 1; f.mFormatFlags = 9; f.mBitsPerChannel = 32; f.mBytesPerFrame = 4; f.mSampleRate = 16000;
 assert(set(6, 2, sizeof f, &f) == kAudioDeviceUnsupportedFormatError && strstr(told, "stream 6: refused "));
 for (int i = 0; i < 100; i++) assert(set(6, 2, sizeof f, &f) == kAudioDeviceUnsupportedFormatError);
 assert(tellings == 40);

 /* the camera. No sound device: the picture goes on. A format it does not get: iOS is told twice and may begin again,
  * the third in a row is taken; a start that works begins the count again. Anything else stays an error. */
 original_audio_source_start = source; id e = nil;
#define STARTS() (e = nil, audio_source_start(nil, "start:", &e))
 source_starts = true; tellings = 0; assert(STARTS() && !e && !tellings); source_starts = false;
 source_error.code = 1852797029; assert(STARTS() && !e && tellings == 1 && strstr(told, "error 1852797029") && strstr(told, "a video waits"));
 source_error.code = -10868;
 for (int round = 0; round < 2; round++) {
   assert(!STARTS() && e == &source_error && strstr(told, "error -10868") && strstr(told, "iOS is told"));
   assert(!STARTS() && e == &source_error);
   assert(STARTS() && !e && strstr(told, "a video waits") && STARTS() && !e);
   source_starts = true; assert(STARTS() && !e); source_starts = false;
 }
 source_error.code = -10851; for (int i = 0; i < 9; i++) assert(!STARTS() && e == &source_error);
 source_error.code = 0; assert(!STARTS() && !audio_source_start(nil, "start:", NULL));
 assert(tellings == 10);
 puts("PASS");
 return 0;
}
'''.replace("@@MIC@@", MIC).replace("@@REFUSED@@", REFUSED).replace("@@ASKED@@", ASKED).replace("@@SOURCE@@", SOURCE)
with tempfile.TemporaryDirectory() as tmp:
    src, exe = Path(tmp) / "micdev.c", Path(tmp) / "micdev"
    src.write_text(TEST, encoding="utf-8")
    subprocess.run(["clang", "-std=gnu11", "-g", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-four-char-constants", "-Wno-multichar",
                    "-fsanitize=address,undefined", "-I", str(KERN), "-I", str(ROOT / "userspace/hakios-audio"), str(src), "-o", str(exe)], check=True)
    run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    assert run.returncode == 0 and run.stdout.strip() == "PASS", run.stdout + run.stderr[-2000:]
print("test_mic_dev: ok")

#!/usr/bin/env python3
"""Round 151: what iOS's sound server sees of the headphone jack: the whole audio plug-in (userspace/hakios-audio), with a
CoreFoundation, a kernel and a HAL that are the test's own.

- nothing in the jack: the four devices of always; then headphones, then a headset: one more, announced once each, with
  the transport, the terminals, the format and the custom property that VirtualAudio makes wired headphones of; the name
  in the phone's language;
- the samples go to /dev/hakios-phones as they are; the headset's microphone is opened at the first read of the input and
  closed with the device; the speaker's own way is not touched by any of it;
- pulled out while it runs: the device goes, and when it comes back it begins anew;
- the 24 MHz that iOS's audio libraries have written in them (b2l_clock26.h): put right in the constants of the libraries
  named, in whole pages of constants only, once; nothing where the clock is the iPhone's.
"""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
FAKES = {
    "CoreFoundation/CoreFoundation.h": r"""
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
/* its kind, then its text: so a string is a constant, as CFSTR has to be */
typedef const struct thing { char kind, text[27]; int number; } *CFTypeRef, *CFStringRef, *CFDictionaryRef, *CFArrayRef, *CFNumberRef, *CFUUIDRef, *CFDataRef, *CFAllocatorRef, *CFPropertyListRef;
typedef long CFIndex; typedef unsigned long CFTypeID; typedef unsigned char Boolean, UInt8; typedef uint32_t UInt32; typedef uint64_t UInt64; typedef float Float32; typedef double Float64;
typedef int32_t OSStatus, SInt32; typedef int pid_t; typedef long ssize_t;
typedef struct { int unused; } CFDictionaryKeyCallBacks, CFDictionaryValueCallBacks;
static const CFDictionaryKeyCallBacks kCFTypeDictionaryKeyCallBacks; static const CFDictionaryValueCallBacks kCFTypeDictionaryValueCallBacks;
#define CFSTR(t) ((CFStringRef)(const void *)("s" t))
enum { kCFNumberIntType = 9, kCFStringEncodingUTF8 = 0x08000100, kCFPropertyListImmutable = 0 };
Boolean CFEqual(CFTypeRef, CFTypeRef); void CFRelease(CFTypeRef); CFTypeRef CFRetain(CFTypeRef);
CFNumberRef CFNumberCreate(CFAllocatorRef, int, const void *);
CFDictionaryRef CFDictionaryCreate(CFAllocatorRef, const void **, const void **, CFIndex, const CFDictionaryKeyCallBacks *, const CFDictionaryValueCallBacks *);
CFStringRef CFStringCreateWithCString(CFAllocatorRef, const char *, uint32_t); const char *CFStringGetCStringPtr(CFStringRef, uint32_t); Boolean CFStringHasPrefix(CFStringRef, CFStringRef);
CFArrayRef CFLocaleCopyPreferredLanguages(void); CFIndex CFArrayGetCount(CFArrayRef); const void *CFArrayGetValueAtIndex(CFArrayRef, CFIndex);
static inline CFTypeID CFGetTypeID(CFTypeRef t) { return (CFTypeID)t->kind; } static inline CFTypeID CFDictionaryGetTypeID(void) { return 'd'; } static inline CFTypeID CFDataGetTypeID(void) { return 'b'; }
static inline const void *CFDictionaryGetValue(CFTypeRef d, const void *k) { (void)d; (void)k; return NULL; }
static inline CFDataRef CFDataCreate(CFAllocatorRef a, const UInt8 *b, CFIndex n) { (void)a; (void)b; (void)n; return NULL; }
static inline CFIndex CFDataGetLength(CFDataRef d) { (void)d; return 0; } static inline const UInt8 *CFDataGetBytePtr(CFDataRef d) { (void)d; return NULL; }
static inline CFPropertyListRef CFPropertyListCreateWithData(CFAllocatorRef a, CFDataRef d, int o, void *f, void *e) { (void)a; (void)d; (void)o; (void)f; (void)e; return NULL; }
""",
    "CoreFoundation/CFPlugInCOM.h": r"""
#pragma once
#include <CoreFoundation/CoreFoundation.h>
typedef struct { unsigned char b[16]; } CFUUIDBytes, REFIID; typedef SInt32 HRESULT; typedef UInt32 ULONG; typedef void *LPVOID;
#define E_NOINTERFACE ((HRESULT)0x80000004)
#define S_OK 0
#define IUnknownUUID CFSTR("unknown")
#define CFUUIDGetConstantUUIDWithBytes(a, ...) CFSTR("uuid")
CFUUIDRef CFUUIDCreateFromUUIDBytes(CFAllocatorRef, CFUUIDBytes);
""",
    "CoreAudioTypes/CoreAudioTypes.h": r"""
#pragma once
#include <CoreFoundation/CoreFoundation.h>
typedef struct { Float64 mSampleRate; UInt32 mFormatID, mFormatFlags, mBytesPerPacket, mFramesPerPacket, mBytesPerFrame, mChannelsPerFrame, mBitsPerChannel, mReserved; } AudioStreamBasicDescription;
typedef struct { Float64 mMinimum, mMaximum; } AudioValueRange;
typedef struct { Float64 mSampleTime; UInt64 mHostTime; Float64 mRateScalar; UInt64 mWordClockTime; UInt32 mFlags, mReserved; } AudioTimeStamp;
enum { kAudioFormatLinearPCM = 'lpcm', kAudioFormatFlagIsSignedInteger = 4, kAudioFormatFlagIsPacked = 8 };
""",
    "sys/ioctl.h": "#pragma once\n#include <sys/ioccom.h>\nint ioctl(int, unsigned long, ...);\n",
    "sys/ioccom.h": "#pragma once\n#undef _IOW\n#undef _IOR\n#undef _IOWR\n#define _IOW(g, n, t) (1ul << 28 | (unsigned long)(g) << 8 | (n))\n#define _IOR(g, n, t) (2ul << 28 | (unsigned long)(g) << 8 | (n))\n#define _IOWR(g, n, t) (3ul << 28 | (unsigned long)(g) << 8 | (n))\n",
    "mach/mach_time.h": "#pragma once\n#include <stdint.h>\ntypedef struct { uint32_t numer, denom; } mach_timebase_info_data_t;\nint mach_timebase_info(mach_timebase_info_data_t *); uint64_t mach_absolute_time(void);\n",
    "mach/mach.h": "#pragma once\n#include <stdint.h>\ntypedef uintptr_t vm_address_t; typedef int kern_return_t; enum { KERN_SUCCESS = 0, FALSE = 0, VM_PROT_READ = 1, VM_PROT_WRITE = 2, VM_PROT_EXECUTE = 4, VM_PROT_COPY = 16 };\nenum { vm_page_size = 4096 }; int mach_task_self(void); int vm_protect(int, vm_address_t, unsigned long long, int, int);\n",
    "mach-o/dyld.h": "#pragma once\n#include <stdint.h>\nstruct mach_header; uint32_t _dyld_image_count(void); const char *_dyld_get_image_name(uint32_t); const struct mach_header *_dyld_get_image_header(uint32_t);\n",
    "mach-o/getsect.h": "#pragma once\n#include <stdint.h>\nstruct mach_header_64; uint8_t *getsectiondata(const struct mach_header_64 *, const char *, const char *, unsigned long *);\n",
    "dlfcn.h": "#pragma once\ntypedef struct { const char *dli_fname; } Dl_info;\nint dladdr(const void *, Dl_info *);\n",
    "unistd.h": "#pragma once\n#include <stddef.h>\nlong read(int, void *, size_t); long write(int, const void *, size_t); int close(int); unsigned sleep(unsigned);\n",
    "fcntl.h": "#pragma once\nenum { O_RDONLY = 0, O_WRONLY = 1, O_NONBLOCK = 4 };\nint open(const char *, int, ...);\n",
    "pthread.h": "#pragma once\n#include <stddef.h>\ntypedef struct { int held; } pthread_mutex_t; typedef int pthread_t;\n#define PTHREAD_MUTEX_INITIALIZER { 0 }\nint pthread_mutex_lock(pthread_mutex_t *); int pthread_mutex_unlock(pthread_mutex_t *); int pthread_create(pthread_t *, const void *, void *(*)(void *), void *); int pthread_detach(pthread_t);\n",
    "math.h": "#pragma once\nstatic inline long lround(double x) { return (long)(x < 0 ? x - 0.5 : x + 0.5); }\nstatic inline long lrintf(float x) { return lround((double)x); }\n#define fabsf(x) __builtin_fabsf(x)\n#define isfinite(x) __builtin_isfinite(x)\n#define isnan(x) __builtin_isnan(x)\n#define sqrt(x) __builtin_sqrt(x)\ndouble cos(double), sin(double), exp(double), pow(double, double), log10(double), fabs(double);\n#define sqrtf(x) __builtin_sqrtf(x)\n",
    "errno.h": "#pragma once\nextern int the_errno;\n#define errno the_errno\nenum { ENXIO = 6, EINTR = 4, EPERM = 1, ENOENT = 2, EBUSY = 16 };\n",
}

TEST = r'''
#ifndef __unused
#define __unused __attribute__((unused))
#endif
#include <string.h>
char *strerror(int);
#include "audio_plugin.c"
#include <assert.h>
int the_errno;
/* ---- CoreFoundation ---- */
static int releases, retains; static const char *language = "it-IT"; static struct thing made_[64]; static int made_n;
Boolean CFEqual(CFTypeRef a, CFTypeRef b) { return a->kind == b->kind && !strcmp(a->text, b->text); }
void CFRelease(CFTypeRef t) { assert(t); releases++; }
CFTypeRef CFRetain(CFTypeRef t) { retains++; return t; }
CFNumberRef CFNumberCreate(CFAllocatorRef a, int type, const void *v) { (void)a; assert(type == kCFNumberIntType && made_n < 64); made_[made_n] = (struct thing){ 'n', "", *(const int *)v }; return &made_[made_n++]; }
CFDictionaryRef CFDictionaryCreate(CFAllocatorRef a, const void **k, const void **v, CFIndex n, const CFDictionaryKeyCallBacks *c, const CFDictionaryValueCallBacks *d) { (void)a; (void)k; (void)v; (void)n; (void)c; (void)d; made_[made_n] = (struct thing){ 'd', "", 0 }; return &made_[made_n++]; }
CFStringRef CFStringCreateWithCString(CFAllocatorRef a, const char *t, uint32_t e) { (void)a; (void)e; made_[made_n].kind = 's'; snprintf(made_[made_n].text, 27, "%s", t); return &made_[made_n++]; }
const char *CFStringGetCStringPtr(CFStringRef s, uint32_t e) { (void)e; return s->text; }
Boolean CFStringHasPrefix(CFStringRef s, CFStringRef p) { return !strncmp(s->text, p->text, strlen(p->text)); }
CFArrayRef CFLocaleCopyPreferredLanguages(void) { static struct thing l; l.kind = 'a'; l.number = 1; return &l; }
CFIndex CFArrayGetCount(CFArrayRef a) { return a->number; } const void *CFArrayGetValueAtIndex(CFArrayRef a, CFIndex i) { static struct thing s; assert(i == 0 && a->kind == 'a'); s.kind = 's'; snprintf(s.text, 27, "%s", language); return &s; }
CFUUIDRef CFUUIDCreateFromUUIDBytes(CFAllocatorRef a, CFUUIDBytes b) { (void)a; (void)b; return CFSTR("uuid"); }
char *strerror(int e) { static char t[24]; snprintf(t, 24, "error %d", e); return t; }
/* ---- the system ---- */
static uint64_t now_t = 24000000; uint64_t mach_absolute_time(void) { return now_t; }
static bool iphone_clock; int mach_timebase_info(mach_timebase_info_data_t *t) { t->numer = iphone_clock ? 125 : 500; t->denom = iphone_clock ? 3 : 13; return 0; }
/* three libraries: their constants begin in the middle of a page of code */
#define PAGE 4096
static uint8_t memory_[3][5 * PAGE + 4096]; static int writable[3][5]; static unsigned copies; static bool no_copy; static const char *const paths_[4] = { "/x/CoreAudio", "/x/NotCoreAudioToolbox", "/x/AudioToolbox", "/x/caulk" };
static uint8_t *lib(int i) { return (uint8_t *)(((uintptr_t)memory_[i] + PAGE - 1) & ~(uintptr_t)(PAGE - 1)); }
int mach_task_self(void) { return 1; }
uint32_t _dyld_image_count(void) { return 4; } const char *_dyld_get_image_name(uint32_t i) { return paths_[i]; } const struct mach_header *_dyld_get_image_header(uint32_t i) { return (const void *)(uintptr_t)(i + 1); }
uint8_t *getsectiondata(const struct mach_header_64 *h, const char *a, const char *b, unsigned long *size) { const uintptr_t i = (uintptr_t)h - 1; assert(!strcmp(a, "__TEXT") && !strcmp(b, "__const") && i != 1); if (i == 3) return NULL; *size = 3 * PAGE; return lib((int)i) + PAGE / 2; }
int vm_protect(int task, vm_address_t a, unsigned long long n, int max, int prot) {
 assert(task == 1 && n == PAGE && !max && !(a & (PAGE - 1)) && !(prot & VM_PROT_EXECUTE)); if (no_copy) return 2;
 for (int i = 0; i < 3; i++) if (a >= (uintptr_t)lib(i) && a < (uintptr_t)lib(i) + 4 * PAGE) { const int p = (int)((a - (uintptr_t)lib(i)) / PAGE); assert(p > 0); writable[i][p] = prot & VM_PROT_WRITE; copies += (prot & VM_PROT_COPY) != 0; return 0; }
 assert(!"another page"); return 1;
}
static void put(int i, size_t at, double v) { memcpy(lib(i) + at, &v, 8); } static double have(int i, size_t at) { double v; memcpy(&v, lib(i) + at, 8); return v; }
int dladdr(const void *p, Dl_info *i) { (void)p; (void)i; return 0; }
int pthread_mutex_lock(pthread_mutex_t *m) { assert(!m->held); m->held = 1; return 0; } int pthread_mutex_unlock(pthread_mutex_t *m) { assert(m->held); m->held = 0; return 0; }
static void *(*thread_)(void *); int pthread_create(pthread_t *t, const void *a, void *(*f)(void *), void *x) { (void)a; (void)x; assert(!thread_); *t = 1; thread_ = f; return 0; } int pthread_detach(pthread_t t) { return t != 1; }
static unsigned slept; unsigned sleep(unsigned s) { slept += s; return 0; }
/* ---- the kernel ---- */
enum { SPEAKER = 3, JACK, PHONES, HEADSET, MIC, HAPTIC }; static bool open_[9]; static int opens[9]; static bool no_jack;
static char told[1 << 15]; static int16_t phones_got[1 << 14]; static unsigned phones_n, speaker_n; static uint32_t k_gen, k_state, seen_gen; static int waits, wait_error; static int16_t mic_next; static uint32_t mic_have;
int open(const char *path, int flags, ...) {
 static const struct { const char *path; int fd, flags; } nodes[] = { { "/dev/hakios-audio", SPEAKER, O_WRONLY }, { "/dev/hakios-jack", JACK, O_RDONLY }, { "/dev/hakios-phones", PHONES, O_WRONLY }, { "/dev/hakios-headset", HEADSET, O_RDONLY | O_NONBLOCK }, { "/dev/hakios-mic2", MIC, O_RDONLY | O_NONBLOCK }, { "/dev/hakios-haptic", HAPTIC, O_WRONLY | O_NONBLOCK } };
 for (unsigned i = 0; i < 6; i++) if (!strcmp(path, nodes[i].path)) {
  if (no_jack && nodes[i].fd >= JACK && nodes[i].fd <= HEADSET) { errno = ENOENT; return -1; }
  assert(flags == nodes[i].flags && !open_[nodes[i].fd]); open_[nodes[i].fd] = true; opens[nodes[i].fd]++; return nodes[i].fd; }
 errno = ENOENT; return -1;
}
int close(int fd) { assert(fd >= SPEAKER && fd <= HAPTIC && open_[fd]); open_[fd] = false; return 0; }
long write(int fd, const void *p, size_t n) {
 if (fd == 2) return (long)n;
 assert(open_[fd] && n % 4 == 0); if (fd == SPEAKER) speaker_n += n / 4;
 if (fd == PHONES) { assert(phones_n + n / 2 <= 1 << 14); memcpy(phones_got + phones_n, p, n); phones_n += n / 2; }
 return (long)n;
}
long read(int fd, void *p, size_t n) {
 assert(fd == HEADSET && open_[fd] && n % 4 == 0); if (mic_have < n / 4) return 0;
 for (size_t i = 0; i < n / 4; i++) { ((int16_t *)p)[2 * i] = ((int16_t *)p)[2 * i + 1] = mic_next++; } mic_have -= n / 4; return (long)n;
}
int ioctl(int fd, unsigned long what, ...) {
 va_list a; va_start(a, what); void *p = va_arg(a, void *); va_end(a);
 if (fd == SPEAKER && what == _IOW('r', 2, char[200])) { assert(strlen(p) < 200); size_t n = strlen(told); assert(n + 200 < sizeof told); memcpy(told + n, p, strlen(p) + 1); return 0; }
 if (fd == SPEAKER) return 0;
 assert(fd == JACK && open_[JACK] && what == B2L_JACK_WAIT);
 struct b2l_jack_answer *j = p; assert(j->ms == 300000); waits++; seen_gen = j->gen;
 if (wait_error) { errno = wait_error; wait_error = 0; return -1; }
 if (j->gen == k_gen) { errno = ENXIO; return -1; }                                /* it would wait: the thread ends, for the test */
 j->gen = k_gen; j->state = k_state; return 0;
}
static unsigned said(const char *what) { unsigned n = 0; for (const char *p = told; (p = strstr(p, what)); p++) n++; return n; }
/* the plug-in's thread, until it would wait. It begins anew each time, so it asks from answer 0. */
static void thread_runs(void) { assert(thread_(NULL) == NULL && !open_[JACK]); }
/* ---- the HAL ---- */
static unsigned announced; static OSStatus changed(AudioServerPlugInHostRef h, AudioObjectID o, UInt32 n, const AudioObjectPropertyAddress *a) {
 (void)h; assert(!lock.held && !io_lock.held); if (o == OBJECT_PLUGIN) { assert(n == 2 && a[0].mSelector == 'dev#' && a[1].mSelector == 'ownd'); announced++; } return 0; }
static const AudioServerPlugInHostInterface hal = { changed, NULL, NULL, NULL, NULL };
static UInt32 get(AudioObjectID o, UInt32 selector, UInt32 scope, void *to, UInt32 room) {
 const AudioObjectPropertyAddress a = { selector, scope, 0 }; UInt32 size = 0, n = 0;
 if (!interface.HasProperty(&driver, o, 0, &a)) return 0;
 assert(interface.GetPropertyDataSize(&driver, o, 0, &a, 0, NULL, &size) == 0 && size <= room);
 assert(interface.GetPropertyData(&driver, o, 0, &a, 0, NULL, room, &n, to) == 0 && n == size); return n;
}
static UInt32 word(AudioObjectID o, UInt32 selector) { UInt32 v = 0; assert(get(o, selector, 'glob', &v, 4) == 4); return v; }
static CFTypeRef thing(AudioObjectID o, UInt32 selector) { CFTypeRef v = NULL; assert(get(o, selector, 'glob', &v, sizeof v) == sizeof v); return v; }

int main(void) {
 UInt32 list[16]; AudioStreamBasicDescription f; static int16_t pcm[2 * 5000];
 /* ---- the clock ---- */
 for (int i = 0; i < 3; i++) { put(i, PAGE / 2 + 8, 24e6); put(i, PAGE + 80, 24e6); put(i, PAGE + 88, 24000.0); put(i, 2 * PAGE + 16, 1 / 24e6); put(i, 3 * PAGE + 8, 24e6); put(i, 3 * PAGE + PAGE / 2, 24e6); put(i, 2 * PAGE + 100, 24e6); }
 assert(interface.Initialize(&driver, &hal) == 0 && thread_ && !opens[JACK]);
 for (int i = 0; i < 3; i += 2) { assert(have(i, PAGE + 80) == 26e6 && have(i, 2 * PAGE + 16) == 1 / 26e6 && have(i, 3 * PAGE + 8) == 26e6);
  /* not: the page that has code in it, a neighbour's constant, a number that only looks like it, what lies after the constants */
  assert(have(i, PAGE / 2 + 8) == 24e6 && have(i, PAGE + 88) == 24000.0 && have(i, 2 * PAGE + 100) == 24e6 && have(i, 3 * PAGE + PAGE / 2) == 24e6);
  for (int p = 0; p < 5; p++) assert(!writable[i][p]); }
 assert(have(1, PAGE + 80) == 24e6 && copies == 6 && said("CoreAudio: 3 constants of a 24 MHz clock put right in this process (26000000 Hz)") == 1 && said("AudioToolbox: 3 constants") == 1);
 clock_correct(); assert(copies == 6);                                          /* nothing left to do */
 put(0, PAGE + 80, 24e6); no_copy = true; clock_correct(); assert(said("could NOT be written") == 1 && have(0, PAGE + 80) == 24e6); no_copy = false;
 iphone_clock = true; clock_correct(); assert(have(0, PAGE + 80) == 24e6 && copies == 6); iphone_clock = false;
 assert(get(OBJECT_PLUGIN, 'dev#', 'glob', list, sizeof list) == 16 && list[3] == OBJECT_CODEC);
 thread_runs(); assert(slept == 2 && opens[JACK] == 1 && !announced && word(OBJECT_PHONES, 'livn') == 0 && word(OBJECT_SPEAKER, 'livn') == 1);

 /* ---- headphones ---- */
 k_gen = 1; k_state = 1; thread_runs(); assert(announced == 1 && said("the jack: headphones: iOS is told") == 1);
 assert(get(OBJECT_PLUGIN, 'dev#', 'glob', list, sizeof list) == 20 && list[4] == OBJECT_PHONES && get(OBJECT_PLUGIN, 'ownd', 'glob', list, sizeof list) == 20);
 assert(word(OBJECT_PHONES, 'tran') == 'usb ' && word(OBJECT_SPEAKER, 'tran') == 'bltn' && word(OBJECT_PHONES, 'livn') == 1 && word(OBJECT_PHONES, 'dflt') == 1 && word(OBJECT_PHONES, 'clas') == 'adev');
 assert(!strcmp(thing(OBJECT_PHONES, 'lnam')->text, "Cuffie") && !strcmp(thing(OBJECT_PHONES, 'uid ')->text, "HakiosPhones") && !strcmp(thing(OBJECT_SPEAKER, 'lnam')->text, "Speaker"));
 assert(get(OBJECT_PHONES, 'stm#', 'glob', list, sizeof list) == 4 && list[0] == OBJECT_PHONES_OUTPUT && get(OBJECT_PHONES, 'stm#', 'inpt', list, sizeof list) == 0);
 assert(word(OBJECT_PHONES_OUTPUT, 'term') == 'hdph' && word(OBJECT_PHONES_OUTPUT, 'sdir') == 0 && word(OBJECT_SPEAKER_OUTPUT, 'term') == 'spkr' && word(OBJECT_CODEC_INPUT, 'term') == 'micr');
 assert(get(OBJECT_PHONES_OUTPUT, 'sfmt', 'glob', &f, sizeof f) == sizeof f && f.mChannelsPerFrame == 2 && f.mBytesPerFrame == 4 && f.mSampleRate == 48000);
 assert(get(OBJECT_PHONES, 'cust', 'glob', list, sizeof list) == 12 && list[0] == 'uAFC' && list[1] == 'plst' && !list[2]);
 assert(thing(OBJECT_PHONES, 'uAFC')->kind == 'n' && thing(OBJECT_PHONES, 'uAFC')->number == 4 && retains >= 5);
 { const AudioObjectPropertyAddress a = { 'uAFC', 'glob', 0 }, v = { 'vlme', 'glob', 0 }; assert(!interface.HasProperty(&driver, OBJECT_SPEAKER, 0, &a) && !interface.HasProperty(&driver, OBJECT_PHONES, 0, &v)); }
 assert(get(OBJECT_SPEAKER, 'cust', 'glob', list, sizeof list) == 0 && get(OBJECT_CODEC, 'cust', 'glob', list, sizeof list) == 12 && list[0] == 'MCCs' && get(OBJECT_PHONES, 'ctrl', 'glob', list, sizeof list) == 0);

 /* it plays: as it is given, however it is cut; the speaker hears nothing of it */
 for (int i = 0; i < 2 * 5000; i++) pcm[i] = (int16_t)(i * 3);
 assert(interface.StartIO(&driver, OBJECT_PHONES, 1) == 0 && open_[PHONES] && !opens[HEADSET] && word(OBJECT_PHONES, 'goin') == 1);
 assert(interface.StartIO(&driver, OBJECT_PHONES, 2) == 0 && opens[PHONES] == 1);
 assert(interface.DoIOOperation(&driver, OBJECT_PHONES, OBJECT_PHONES_OUTPUT, 1, 'rite', 512, NULL, pcm, NULL) == 0 && interface.DoIOOperation(&driver, OBJECT_PHONES, OBJECT_PHONES_OUTPUT, 1, 'rite', 4488, NULL, pcm + 1024, NULL) == 0);
 assert(phones_n == 10000 && !memcmp(phones_got, pcm, 20000) && !speaker_n);
 interface.StopIO(&driver, OBJECT_PHONES, 1); assert(open_[PHONES]); interface.StopIO(&driver, OBJECT_PHONES, 2); assert(!open_[PHONES] && said("the headphones stop: 0.10 s (0 frames not taken)") == 1);

 /* ---- out, and a headset in; EINTR is nothing ---- */
 k_gen = 2; k_state = 0; thread_runs(); assert(announced == 2 && get(OBJECT_PLUGIN, 'dev#', 'glob', list, sizeof list) == 16 && word(OBJECT_PHONES, 'livn') == 0);
 k_gen = 3; k_state = 3; wait_error = EINTR; thread_runs(); assert(announced == 3 && get(OBJECT_PLUGIN, 'dev#', 'glob', list, sizeof list) == 20 && list[4] == OBJECT_HEADSET);
 assert(get(OBJECT_HEADSET, 'stm#', 'glob', list, sizeof list) == 8 && list[0] == OBJECT_HEADSET_OUTPUT && list[1] == OBJECT_HEADSET_INPUT && word(OBJECT_HEADSET_INPUT, 'term') == 'hmic' && word(OBJECT_HEADSET_INPUT, 'sdir') == 1 && word(OBJECT_HEADSET_OUTPUT, 'term') == 'hdph');
 assert(get(OBJECT_HEADSET_INPUT, 'sfmt', 'glob', &f, sizeof f) == sizeof f && f.mChannelsPerFrame == 1 && f.mBytesPerFrame == 2 && thing(OBJECT_HEADSET, 'uAFC')->number == 4 && word(OBJECT_HEADSET, 'tran') == 'usb ');
 assert(interface.StartIO(&driver, OBJECT_HEADSET, 1) == 0 && open_[PHONES] && !opens[HEADSET]);
 memset(pcm, 7, sizeof pcm); assert(interface.DoIOOperation(&driver, OBJECT_HEADSET, OBJECT_HEADSET_INPUT, 1, 'read', 512, NULL, pcm, NULL) == 0 && opens[HEADSET] == 1 && !pcm[0] && !pcm[511] && pcm[512]);
 mic_have = 5000; mic_next = 100; interface.DoIOOperation(&driver, OBJECT_HEADSET, OBJECT_HEADSET_INPUT, 1, 'read', 4600, NULL, pcm, NULL); assert(pcm[0] == 100 && pcm[4599] == 4699 && mic_have == 400);
 interface.DoIOOperation(&driver, OBJECT_HEADSET, OBJECT_HEADSET_INPUT, 1, 'read', 512, NULL, pcm, NULL); assert(!pcm[0]);
 /* ---- pulled out while it runs: the HAL lets it lie; back again, everything begins anew ---- */
 k_gen = 4; k_state = 0; thread_runs(); assert(open_[PHONES]);
 k_gen = 5; k_state = 1; thread_runs(); assert(!open_[PHONES] && !open_[HEADSET] && said("were left running") == 1 && word(OBJECT_HEADSET, 'goin') == 0 && said("of their microphone 0.09 s, peak 4699, 1 reads short") == 1);
 assert(interface.StartIO(&driver, OBJECT_PHONES, 1) == 0 && open_[PHONES]); interface.StopIO(&driver, OBJECT_PHONES, 1); assert(!open_[PHONES]);
 interface.StopIO(&driver, OBJECT_HEADSET, 1); assert(!open_[PHONES]);            /* the HAL remembers the old one after all: nothing */
 { const unsigned n = announced; thread_runs(); assert(announced == n); }         /* the same answer: nothing is announced twice */

 /* the speaker, as ever */
 assert(interface.StartIO(&driver, OBJECT_SPEAKER, 1) == 0); memset(pcm, 0, sizeof pcm); interface.DoIOOperation(&driver, OBJECT_SPEAKER, OBJECT_SPEAKER_OUTPUT, 1, 'rite', 512, NULL, pcm, NULL); assert(speaker_n == 512); interface.StopIO(&driver, OBJECT_SPEAKER, 1);

 /* ---- a kernel without the jack: said, and the thread ends; a watch that fails ends too ---- */
 no_jack = true; assert(thread_(NULL) == NULL && said("no headphone jack") == 1); no_jack = false;
 assert(said("not watched any more") >= 6);
 assert(!lock.held && !io_lock.held && !unknown_lock.held);
 puts("PASS");
 return 0;
}
'''
with tempfile.TemporaryDirectory() as tmp:
    for name, text in FAKES.items():
        (Path(tmp) / "sdk" / name).parent.mkdir(parents=True, exist_ok=True)
        (Path(tmp) / "sdk" / name).write_text(text, encoding="utf-8")
    for language, name in (("it-IT", "Cuffie"), ("en-GB", "Headphones")):
        src, exe = Path(tmp) / "plugin.c", Path(tmp) / "plugin"
        src.write_text(TEST.replace('language = "it-IT"', f'language = "{language}"').replace('"Cuffie"', f'"{name}"'), encoding="utf-8")
        subprocess.run(["clang", "-std=gnu11", "-g", "-fno-math-errno", "-DHAKIOS_IOS27", "-Wall", "-Wno-unused-function", "-Wno-four-char-constants", "-Wno-multichar",
                        "-I", str(Path(tmp) / "sdk"), "-I", str(ROOT / "userspace/hakios-audio"), str(src), "-o", str(exe)], check=True)
        run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
        assert run.returncode == 0 and run.stdout.strip().endswith("PASS"), run.stdout[-3000:] + run.stderr[-3000:]
print("test_jack_plugin: ok")

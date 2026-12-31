// SPDX-License-Identifier: BSD-2-Clause
/*
 * The window server's side of the GPU, loaded into backboardd only: the client B2LMali's screen copy needs, Core Animation's
 * renderer on Mesa's GLES when Metal does not draw, and the tests of both.
 *
 * The GLES path's places are in gles_builds[], for iOS 26.6.2 (23G90) and 27.2.1 (24B156), and are checked by cache UUID and by the
 * bytes being replaced; on any mismatch nothing is patched. The first layer, which took the software renderer's draws one by one (iOS 26
 * only, off since boot 33), was taken out in round 177.
 */
#include <CoreFoundation/CoreFoundation.h>
#include <mach-o/dyld.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <libkern/OSCacheControl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <pthread/qos.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include "b2l_mali_draw.h"
#include "b2l_mali_uapi.h"

typedef mach_port_t io_object_t, io_service_t, io_connect_t;
extern const mach_port_t kIOMainPortDefault;
extern CFMutableDictionaryRef IOServiceMatching(const char *name);
extern io_service_t IOServiceGetMatchingService(mach_port_t port, CFDictionaryRef matching);
extern kern_return_t IOServiceOpen(io_service_t service, task_port_t task, uint32_t type, io_connect_t *connect);
extern kern_return_t IOObjectRelease(io_object_t object);
extern kern_return_t IOConnectCallMethod(io_connect_t c, uint32_t selector, const uint64_t *in, uint32_t in_count,
    const void *struct_in, size_t struct_in_size, uint64_t *out, uint32_t *out_count, void *struct_out, size_t *struct_out_size);
extern kern_return_t IOConnectMapMemory64(io_connect_t c, uint32_t type, task_port_t task, mach_vm_address_t *address,
    mach_vm_size_t *size, uint32_t options);
extern bool _dyld_get_shared_cache_uuid(uuid_t uuid);
extern kern_return_t IOServiceClose(io_connect_t connect);
extern kern_return_t IOConnectUnmapMemory64(io_connect_t c, uint32_t type, task_port_t task, mach_vm_address_t address);
#define B2L_MAP_ANYWHERE        0x001u  /* kIOMapAnywhere */
#define B2L_MAP_WRITE_COMBINE   0x400u  /* kIOMapWriteCombineCache */

static io_connect_t connection;

static void
log_line(const char *format, ...)
{
	char text[B2L_MALI_MAX_LOG - 1];
	va_list ap;
	va_start(ap, format);
	int n = vsnprintf(text, sizeof(text), format, ap);
	va_end(ap);
	if (connection != MACH_PORT_NULL && n > 0) {
		IOConnectCallMethod(connection, kB2LMaliLog, NULL, 0, text,
		    (size_t)n < sizeof(text) ? (size_t)n : sizeof(text) - 1, NULL, NULL, NULL, NULL);
	}
}

/* For the orientation's part of this library (b2l-orientation.c); false while there is no connection yet. */
bool b2l_gpu_log(const char *line) __attribute__((visibility("hidden")));
bool
b2l_gpu_log(const char *line)
{
	if (connection == MACH_PORT_NULL) {
		return false;
	}
	log_line("%s", line);
	return true;
}

/* The cache's slide, from QuartzCore's header and its unslid address in this build. */
static uint64_t
quartzcore_slide_for(uint64_t base)
{
	for (uint32_t i = 0; i < _dyld_image_count(); i++) {
		if (strstr(_dyld_get_image_name(i), "/QuartzCore.framework/QuartzCore")) {
			return (uint64_t)_dyld_get_image_header(i) - base;
		}
	}
	return 0;
}

/*
 * S10: groundwork for Mesa's Panfrost. A second connection, of the
 * buffer-object type the B2LMali libdrm will open: the GPU properties, a
 * write-combined buffer object mapped here, a fragment clear and a write-value
 * job into it read back on the CPU, a tiler heap and a shader object, all
 * freed with the connection. Logged only; nothing else depends on it. A
 * marker in /var/tmp skips it after a run that never finished.
 */
#define BO_TEST_MARKER "/private/var/tmp/b2l-bo-test.running"
#define BO_TEST_BYTES  0x10000u
#define BO_TEST_COLOUR 0xff2040c0u

/*
 * 1 when a guarded step may run: its marker is absent, or older than this boot
 * (that run ended with the boot). A marker from this boot means the step
 * started and never finished, most likely taking backboardd with it: skip, so
 * a crash costs one restart per boot at most.
 */
static int
once_per_boot(const char *marker)
{
	struct stat st;
	struct timeval boot = { 0, 0 };
	size_t size = sizeof(boot);
	int mib[2] = { CTL_KERN, KERN_BOOTTIME };
	if (stat(marker, &st) == 0 && sysctl(mib, 2, &boot, &size, NULL, 0) == 0 && st.st_mtime >= boot.tv_sec) {
		return 0;
	}
	unlink(marker);
	int fd = open(marker, O_CREAT | O_EXCL | O_WRONLY, 0644);
	if (fd >= 0) {
		close(fd);
	}
	return 1;
}

static int
bo_call(io_connect_t c, uint32_t selector, uint64_t a, uint64_t b, uint64_t *out, uint32_t outs)
{
	uint64_t in[2] = { a, b };
	uint32_t count = outs;
	return (int)IOConnectCallMethod(c, selector, in, 2, NULL, 0, out, &count, NULL, NULL);
}

static void
bo_selftest(void)
{
	if (!once_per_boot(BO_TEST_MARKER)) {
		log_line("BO test: skipped, a run in this boot did not finish (%s)", BO_TEST_MARKER);
		return;
	}
	io_connect_t c = MACH_PORT_NULL;
	io_service_t service = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("B2LMali"));
	kern_return_t kr = service != MACH_PORT_NULL ?
	    IOServiceOpen(service, mach_task_self(), B2L_MALI_CLIENT_BO, &c) : KERN_FAILURE;
	if (service != MACH_PORT_NULL) {
		IOObjectRelease(service);
	}
	if (kr != KERN_SUCCESS) {
		log_line("BO test: open failed kr=0x%x", kr);
		unlink(BO_TEST_MARKER);
		return;
	}

	struct b2l_mali_props props;
	size_t props_size = sizeof(props);
	memset(&props, 0, sizeof(props));
	kr = IOConnectCallMethod(c, kB2LMaliProps, NULL, 0, NULL, 0, NULL, NULL, &props, &props_size);
	log_line("BO test: props kr=0x%x size=%zu gpu=0x%x shader=0x%llx tiler=0x%llx l2=0x%llx threads=%u tex0=0x%x mmu=0x%x",
	    kr, props_size, props.gpu_id, (unsigned long long)props.shader_present,
	    (unsigned long long)props.tiler_present, (unsigned long long)props.l2_present,
	    props.thread_max_threads, props.texture_features[0], props.mmu_features);

	uint64_t out[2] = { 0, 0 };
	kr = bo_call(c, kB2LMaliBoCreate, BO_TEST_BYTES, B2L_MALI_BO_NOEXEC, out, 2);
	uint32_t handle = (uint32_t)out[0];
	uint64_t va = out[1];
	mach_vm_address_t address = 0;
	mach_vm_size_t size = 0;
	kern_return_t mapped = kr ? kr : IOConnectMapMemory64(c, B2L_MALI_BO_MEMORY(handle), mach_task_self(),
	    &address, &size, B2L_MAP_ANYWHERE | B2L_MAP_WRITE_COMBINE);
	log_line("BO test: object kr=0x%x handle=%u va=0x%llx map kr=0x%x at 0x%llx size 0x%llx",
	    kr, handle, (unsigned long long)va, mapped, (unsigned long long)address, (unsigned long long)size);
	if (!kr && !mapped && size >= BO_TEST_BYTES) {
		uint8_t *cpu = (uint8_t *)address;
		volatile uint32_t *pixels = (volatile uint32_t *)(cpu + 0x1000);
		volatile uint32_t *value = (volatile uint32_t *)(cpu + 0x2000);
		for (unsigned i = 0; i < 256; i++) {
			pixels[i] = 0x5aa55aa5u;
		}
		/* A fragment job clearing a 16 x 16 target, as the kernel's self-test. */
		b2l_mali_clear_job(cpu, va, va + 0x1000, 16, 16, 64, BO_TEST_COLOUR);
		uint64_t start = mach_absolute_time();
		kr = bo_call(c, kB2LMaliJobSubmit, va, B2L_MALI_REQ_FS, out, 2);
		uint64_t ticks = mach_absolute_time() - start;
		unsigned bad = 0;
		for (unsigned i = 0; i < 256; i++) {
			bad += pixels[i] != BO_TEST_COLOUR;
		}
		log_line("BO test: clear kr=0x%x status=%llu gpu_ns=%llu call_ticks=%llu bad=%u first=0x%x",
		    kr, (unsigned long long)out[0], (unsigned long long)out[1], (unsigned long long)ticks, bad, pixels[0]);

		/* A write-value job (type 2): a 32-bit immediate (type 6) to +0x2000. */
		volatile uint32_t *job = (volatile uint32_t *)(cpu + 0x800);
		uint64_t target = va + 0x2000;
		for (unsigned i = 0; i < 16; i++) {
			job[i] = 0;
		}
		*value = 0;
		job[4] = 1u | (2u << 1) | (1u << 16);   /* 64-bit descriptor, write value, index 1 */
		job[8] = (uint32_t)target;
		job[9] = (uint32_t)(target >> 32);
		job[10] = 6;
		job[12] = 0xc0ffee42u;
		kr = bo_call(c, kB2LMaliJobSubmit, va + 0x800, 0, out, 2);
		log_line("BO test: write value kr=0x%x status=%llu gpu_ns=%llu value=0x%x",
		    kr, (unsigned long long)out[0], (unsigned long long)out[1], *value);
	}

	/* The tiler heap as Mesa asks for it, and a small shader object. */
	uint64_t heap[2] = { 0, 0 }, code[2] = { 0, 0 };
	kern_return_t heap_kr = bo_call(c, kB2LMaliBoCreate, 128u << 20, B2L_MALI_BO_HEAP | B2L_MALI_BO_NOEXEC, heap, 2);
	mach_vm_address_t heap_address = 0;
	mach_vm_size_t heap_size = 0;
	kern_return_t heap_map = heap_kr ? heap_kr : IOConnectMapMemory64(c, B2L_MALI_BO_MEMORY((uint32_t)heap[0]),
	    mach_task_self(), &heap_address, &heap_size, B2L_MAP_ANYWHERE);
	kern_return_t code_kr = bo_call(c, kB2LMaliBoCreate, 4096, 0, code, 2);
	log_line("BO test: heap kr=0x%x va=0x%llx (map refused: 0x%x) code kr=0x%x va=0x%llx",
	    heap_kr, (unsigned long long)heap[1], heap_map, code_kr, (unsigned long long)code[1]);

	if (address != 0) {
		IOConnectUnmapMemory64(c, B2L_MALI_BO_MEMORY(handle), mach_task_self(), address);
	}
	uint64_t in[1] = { handle };
	uint32_t none = 0;
	kr = IOConnectCallMethod(c, kB2LMaliBoFree, in, 1, NULL, 0, NULL, &none, NULL, NULL);
	kern_return_t again = IOConnectCallMethod(c, kB2LMaliBoFree, in, 1, NULL, 0, NULL, &none, NULL, NULL);
	IOServiceClose(c);
	unlink(BO_TEST_MARKER);
	log_line("BO test: done, free kr=0x%x, second free kr=0x%x (expected not found)", kr, again);
}

/*
 * S10: the keyboard in Notes spun in a loop (boot 35 stacks, 100% CPU): the
 * keyboard dock asks whether dictation works, finds the keyboard's language
 * missing from DictationLanguagesEnabled, rewrites that list (still empty:
 * assistantd knows no supported dictation language here), the write reports
 * a dictation availability change, and the dock asks again, reloading its
 * glyph images from disk each time. A normally set-up phone has the keyboard
 * language in that list, so the first question already succeeds. Put it there
 * once, through cfprefsd, when the list is missing or empty; logged.
 */
static CFIndex
dictation_language_count(CFStringRef key, CFStringRef domain, CFStringRef user)
{
	CFPropertyListRef value = CFPreferencesCopyValue(key, domain, user, kCFPreferencesAnyHost);
	CFIndex count = -1;
	if (value != NULL) {
		if (CFGetTypeID(value) == CFDictionaryGetTypeID()) {
			count = CFDictionaryGetCount((CFDictionaryRef)value);
		}
		CFRelease(value);
	}
	return count;
}

static void
keyboard_dictation_languages(void)
{
	CFStringRef domain = CFSTR("com.apple.keyboard.preferences");
	CFStringRef key = CFSTR("DictationLanguagesEnabled");
	CFStringRef user = CFSTR("mobile");
	CFIndex before = dictation_language_count(key, domain, user);
	if (before > 0) {
		log_line("keyboard: %ld dictation languages enabled, left alone", (long)before);
		return;
	}
	const void *keys[2] = { CFSTR("en_US"), CFSTR("en-US") };
	const void *values[2] = { kCFBooleanTrue, kCFBooleanTrue };
	CFDictionaryRef languages = CFDictionaryCreate(NULL, keys, values, 2, &kCFTypeDictionaryKeyCallBacks,
	    &kCFTypeDictionaryValueCallBacks);
	if (languages == NULL) {
		return;
	}
	CFPreferencesSetValue(key, languages, domain, user, kCFPreferencesAnyHost);
	Boolean synced = CFPreferencesSynchronize(domain, user, kCFPreferencesAnyHost);
	CFRelease(languages);
	log_line("keyboard: dictation languages were %ld (-1 = missing), en_US set: synchronize=%d, now %ld",
	    (long)before, (int)synced, (long)dictation_language_count(key, domain, user));
}

/*
 * S10: with the language in place (build 35) Notes' main thread still spent
 * its time in the same chain, now without the rewrite: AssistantServices keeps
 * reporting a dictation availability change, and each one makes the keyboard
 * dock rebuild its glyphs, which UIKit looks up by scanning the bundle on
 * disk. With dictation off ("Enable Dictation" in Settings, the "Dictation
 * Enabled" key of com.apple.assistant.support) the dock has no microphone and
 * nothing to follow. Written once, where nobody has said anything yet: since
 * round 177 the phone can do dictation by itself (docs/dictation.md), and who
 * turns it on in Settings keeps it. The notices are limited in b2l-kbd.c.
 */
static void
keyboard_dictation_off(void)
{
	CFStringRef domain = CFSTR("com.apple.assistant.support");
	CFStringRef key = CFSTR("Dictation Enabled");
	CFStringRef user = CFSTR("mobile");
	CFPropertyListRef value = CFPreferencesCopyValue(key, domain, user, kCFPreferencesAnyHost);
	int before = value == NULL ? -1 : CFGetTypeID(value) == CFBooleanGetTypeID() ? CFBooleanGetValue(value) : -2;
	if (value != NULL) {
		CFRelease(value);
	}
	if (before == 0 || before == 1) {
		log_line("keyboard: dictation is %s, as it was left", before ? "on" : "off");
		return;
	}
	CFPreferencesSetValue(key, kCFBooleanFalse, domain, user, kCFPreferencesAnyHost);
	Boolean synced = CFPreferencesSynchronize(domain, user, kCFPreferencesAnyHost);
	log_line("keyboard: dictation was %d (-1 unset), now off: synchronize=%d", before, (int)synced);
}

/*
 * S10: Mesa on the phone (libb2l-mesa.dylib, published by the kernel from the
 * Mesa workflow's build): its probe, once per boot, beside the drawing client
 * (an OpenGL ES 3 context, a clear and a triangle read back; its own lines
 * start with "mesa:").
 */
#ifdef B2L_MESA_LIBRARY
#define MESA_MARKER "/private/var/tmp/b2l-mesa-probe.running"
static void
mesa_probe(void)
{
	if (!once_per_boot(MESA_MARKER)) {
		log_line("mesa: probe skipped, a run in this boot did not finish (%s)", MESA_MARKER);
		return;
	}
	uint64_t start = mach_absolute_time();
	void *mesa = dlopen(B2L_MESA_LIBRARY, RTLD_NOW | RTLD_LOCAL);
	int (*probe)(void) = mesa != NULL ? (int (*)(void))dlsym(mesa, "b2l_mesa_probe") : NULL;
	const char *error = mesa == NULL ? dlerror() : NULL;
	mach_timebase_info_data_t tb;
	mach_timebase_info(&tb);
	log_line("mesa: %s %s in %llu ms", B2L_MESA_LIBRARY,
	    mesa == NULL ? (error != NULL ? error : "not loaded") : probe != NULL ? "loaded" : "has no probe",
	    (unsigned long long)((mach_absolute_time() - start) * tb.numer / tb.denom / 1000000));
	int result = probe != NULL ? probe() : -1;
	unlink(MESA_MARKER);
	log_line("mesa: probe returned %d", result);
}

/*
 * Metal milestone M0 (docs/metal-on-panfrost.md), with boot argument
 * b2l_mtl_sweep=1: every function of QuartzCore's default.metallib through
 * the AIR frontend and Panfrost's compiler (b2l_mtl_sweep in the Mesa
 * library), on the CPU, in a child process: another backboardd started with
 * B2L_MTL_SWEEP=<first job> in its environment, which this library's
 * constructor sends here before anything of backboardd's own runs, and which
 * exits there. A child that dies (a compiler crash) or stops progressing is
 * started again after the job it was on; the jobs and their results are in
 * the kernel log ("mtl M0:").
 */
#define MTL_SWEEP_MARKER   "/private/var/tmp/b2l-mtl-sweep.running"
#define MTL_SWEEP_PROGRESS "/private/var/tmp/b2l-mtl-sweep.next"
#define MTL_SWEEP_DELAY_S  120u   /* after backboardd starts: the UI and the first apps first */
#define MTL_SWEEP_STALL_S  600u   /* one phase this long is taken as hung (boot 64: 120 s cut the uber shader) */
#define MTL_SWEEP_RESTARTS 40u
#define MTL_SWEEP_FINISHED 4294967295L /* the progress file once b2l_mtl_sweep returns */

extern char **environ;

static void
mtl_sweep_child(const char *start)
{
	/* Background: in boot 65 (utility QoS) backboardd crashed in a texture
	 * upload while this compiled the uber shader beside it, and M0.2 times
	 * only the uber shaders; the times are the little cores' then, an upper
	 * bound. The CPU-usage monitor is turned off for this process: in boot 64
	 * the busy "backboardd" kept spindump on one or two cores for minutes. */
	setpriority(PRIO_PROCESS, 0, 20);
	pthread_set_qos_class_self_np(QOS_CLASS_BACKGROUND, 0);
	int (*disable_cpumon)(pid_t) = (int (*)(pid_t))dlsym(RTLD_DEFAULT, "proc_disable_cpumon");
	if (disable_cpumon != NULL) {
		disable_cpumon(getpid());
	}
	void *mesa = dlopen(B2L_MESA_LIBRARY, RTLD_NOW | RTLD_LOCAL);
	int (*sweep)(unsigned, const char *) =
	    mesa != NULL ? (int (*)(unsigned, const char *))dlsym(mesa, "b2l_mtl_sweep") : NULL;
	_exit(sweep != NULL ? sweep((unsigned)strtoul(start, NULL, 10), MTL_SWEEP_PROGRESS) : 4);
}

static int
boot_arg_present(const char *token)
{
	char args[2048];
	size_t size = sizeof(args) - 1;
	if (sysctlbyname("kern.bootargs", args, &size, NULL, 0) != 0) {
		return 0;
	}
	args[size < sizeof(args) ? size : sizeof(args) - 1] = 0;
	size_t n = strlen(token);
	for (const char *p = args; *p != 0;) {
		while (*p == ' ') {
			p++;
		}
		const char *end = strchr(p, ' ');
		if (end == NULL) {
			end = p + strlen(p);
		}
		if ((size_t)(end - p) == n && memcmp(p, token, n) == 0) {
			return 1;
		}
		p = end;
	}
	return 0;
}

/*
 * S10, round 144: locationd has two clients for the satellite service
 * com.apple.gpsd, and picks one when it starts by its own setting
 * UseLegacyLibXpc. The older one speaks what our service in the place of gpsd
 * answers (userspace/gnss27/b2l-gnss.c). Written once, for the next start of
 * locationd; taken away again with the service (b2l_gnss_ios=0). The switch of
 * Location Services itself is the owner's, in Settings, and is not touched.
 */
static void
location_client(void)
{
	CFStringRef domain = CFSTR("com.apple.locationd");
	CFStringRef key = CFSTR("UseLegacyLibXpc");
	CFStringRef user = CFSTR("mobile");
	int wanted = boot_arg_present("b2l_gnss_ios=0") ? -1 : 1;
	CFPropertyListRef value = CFPreferencesCopyValue(key, domain, user, kCFPreferencesAnyHost);
	int before = value == NULL ? -1 : CFGetTypeID(value) == CFBooleanGetTypeID() ? CFBooleanGetValue(value) : -2;

	if (value != NULL) {
		CFRelease(value);
	}
	if (before == wanted) {
		log_line("location: UseLegacyLibXpc is %d (-1 unset), as wanted", before);
		return;
	}
	CFPreferencesSetValue(key, wanted == 1 ? kCFBooleanTrue : NULL, domain, user, kCFPreferencesAnyHost);
	Boolean synced = CFPreferencesSynchronize(domain, user, kCFPreferencesAnyHost);
	log_line("location: UseLegacyLibXpc was %d (-1 unset), now %d for locationd's next start: synchronize=%d", before, wanted, (int)synced);
}

/* "<job> <phase>" (b2l_mtl_sweep.c): the job, and the phase in *phase when
 * asked for (a AIR, p preprocess, b Bifrost, - between jobs). */
static long
mtl_sweep_progress(char *phase)
{
	char text[24] = { 0 };
	int fd = open(MTL_SWEEP_PROGRESS, O_RDONLY);
	if (phase != NULL) {
		*phase = '?';
	}
	if (fd < 0) {
		return -1;
	}
	ssize_t n = read(fd, text, sizeof(text) - 1);
	close(fd);
	if (n <= 0) {
		return -1;
	}
	char *end = NULL;
	long job = strtol(text, &end, 10);
	if (phase != NULL && end != NULL && end[0] == ' ' && end[1] != 0) {
		*phase = end[1];
	}
	return job;
}

static void *
mtl_sweep_thread(__unused void *argument)
{
	pthread_set_qos_class_self_np(QOS_CLASS_BACKGROUND, 0);
	sleep(MTL_SWEEP_DELAY_S);
	char path[1024];
	uint32_t path_size = sizeof(path);
	if (_NSGetExecutablePath(path, &path_size) != 0) {
		log_line("mtl M0: no executable path");
		return NULL;
	}
	unsigned envc = 0;
	while (environ[envc] != NULL) {
		envc++;
	}
	char **envp = calloc(envc + 2, sizeof(char *));
	if (envp == NULL) {
		return NULL;
	}
	unlink(MTL_SWEEP_PROGRESS);
	unsigned start = 0, restarts = 0;
	for (;;) {
		char variable[48];
		snprintf(variable, sizeof(variable), "B2L_MTL_SWEEP=%u", start);
		for (unsigned i = 0; i < envc; i++) {
			envp[i] = environ[i];
		}
		envp[envc] = variable;
		envp[envc + 1] = NULL;
		char *argv[] = { path, NULL };
		pid_t pid = 0;
		int error = posix_spawn(&pid, path, NULL, NULL, argv, envp);
		if (error != 0) {
			log_line("mtl M0: posix_spawn %s failed: %d", path, error);
			break;
		}
		log_line("mtl M0: child %d from job %u", pid, start);
		long last = -2;
		unsigned still = 0;
		/* known: 1 when waitpid gave the status. When backboardd ignores
		 * SIGCHLD the child is reaped without one (ECHILD), and only its
		 * progress file says whether it finished (MTL_SWEEP_FINISHED). */
		int status = 0, known = 0, killed = 0;
		for (;;) {
			pid_t done = waitpid(pid, &status, WNOHANG);
			if (done == pid) {
				known = 1;
				break;
			}
			if (done < 0 && errno != EINTR && kill(pid, 0) != 0) {
				break;
			}
			sleep(1);
			char phase = '?';
			long now = mtl_sweep_progress(&phase);
			long key = now * 256 + (unsigned char)phase;   /* a new phase is progress too */
			still = key == last ? still + 1 : 0;
			last = key;
			if (still >= MTL_SWEEP_STALL_S) {
				log_line("mtl M0: job %ld phase %c still running after %u s, child %d killed", now, phase,
				    still, pid);
				kill(pid, SIGKILL);
				known = waitpid(pid, &status, 0) == pid;
				killed = 1;
				break;
			}
		}
		char phase = '?';
		long at = mtl_sweep_progress(&phase);
		if (at == MTL_SWEEP_FINISHED) {
			log_line("mtl M0: child %d finished the sweep", pid);
			break;
		}
		if (!killed && known && WIFEXITED(status)) {
			log_line("mtl M0: child %d exited %d (last job %ld)", pid, WEXITSTATUS(status), at);
			break;
		}
		log_line("mtl M0: child %d %s (signal %d) at job %ld phase %c", pid, killed ? "killed" : "died",
		    killed ? SIGKILL : ((known && WIFSIGNALED(status)) ? WTERMSIG(status) : -1), at, phase);
		if (at < 0 || ++restarts > MTL_SWEEP_RESTARTS) {
			break;
		}
		start = (unsigned)at + 1;
	}
	free(envp);
	return NULL;
}

static void
mtl_sweep_start(void)
{
	if (!boot_arg_present("b2l_mtl_sweep=1")) {
		return;
	}
	/* Once per boot: a second backboardd (after a crash) does not start it
	 * again. The marker stays; the next boot finds it older than itself. */
	if (!once_per_boot(MTL_SWEEP_MARKER)) {
		log_line("mtl M0: sweep already started in this boot");
		return;
	}
	pthread_t thread;
	pthread_attr_t attributes;
	pthread_attr_init(&attributes);
	pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
	pthread_create(&thread, &attributes, mtl_sweep_thread, NULL);
	pthread_attr_destroy(&attributes);
}
#else
static void
mesa_probe(void)
{
	log_line("mesa: no library in this build");
}

static void
mtl_sweep_child(__unused const char *start)
{
	_exit(4);
}

static void
mtl_sweep_start(void)
{
}
#endif

/*
 * Metal milestones M1 and M2a (docs/metal-on-panfrost.md), with boot argument
 * b2l_metal=N (N >= 1): B2LMali publishes an IOAcceleratorES that names the
 * B2LMetal plug-in, and 60 s after backboardd starts, once per boot, another
 * backboardd is started with B2L_MTL_TEST=1: the only process b2l_metal=1
 * shows the device to. This library's constructor sends that process here
 * before anything of backboardd's own runs; it runs the Metal test of
 * userspace/b2l-mtltest.c (buffers, blits, textures, IOSurface clears read
 * back, QuartzCore's library, two pipelines compiled by Panfrost; "mtl M2:
 * test:") and exits. Nothing is drawn yet (M2b).
 */
#define MTL_TEST_MARKER  "/private/var/tmp/b2l-mtl-test.running"
/* M4 (boot 85): 60 s after backboardd's start the test ran from 83 to 106 s,
 * while backboardd made its first frames (109 s); it now waits for them. */
#define MTL_TEST_DELAY_S 200u
#define MTL_TEST_LIMIT_S 180u   /* shader translations, then Core Animation's own renderer */

extern char **environ;

void b2l_mtl_test_run(void) __attribute__((visibility("hidden")));

static int
boot_arg_int(const char *prefix)
{
	char args[2048];
	size_t size = sizeof(args) - 1;
	if (sysctlbyname("kern.bootargs", args, &size, NULL, 0) != 0) {
		return 0;
	}
	args[size < sizeof(args) ? size : sizeof(args) - 1] = 0;
	size_t n = strlen(prefix);
	for (const char *p = args; *p != 0;) {
		while (*p == ' ') {
			p++;
		}
		if (strncmp(p, prefix, n) == 0) {
			return atoi(p + n);
		}
		const char *end = strchr(p, ' ');
		if (end == NULL) {
			break;
		}
		p = end;
	}
	return 0;
}

static void
mtl_test_child(void)
{
	pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0);
	b2l_mtl_test_run();
	_exit(0);
}

static void *
mtl_test_thread(__unused void *argument)
{
	pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0);
	sleep(MTL_TEST_DELAY_S);
	char path[1024];
	uint32_t path_size = sizeof(path);
	if (_NSGetExecutablePath(path, &path_size) != 0) {
		return NULL;
	}
	unsigned envc = 0;
	while (environ[envc] != NULL) {
		envc++;
	}
	char **envp = calloc(envc + 2, sizeof(char *));
	if (envp == NULL) {
		return NULL;
	}
	for (unsigned i = 0; i < envc; i++) {
		envp[i] = environ[i];
	}
	/* round 136: with b2l_gpu_bench=1 and no b2l_mtl_test=1, the fill bench alone */
	envp[envc] = boot_arg_int("b2l_mtl_test=") < 1 ? "B2L_MTL_TEST=bench" : "B2L_MTL_TEST=1";
	char *argv[] = { path, NULL };
	pid_t pid = 0;
	int error = posix_spawn(&pid, path, NULL, NULL, argv, envp);
	free(envp);
	if (error != 0) {
		log_line("mtl M2: posix_spawn %s failed: %d", path, error);
		return NULL;
	}
	log_line("mtl M2: test child %d started", pid);
	int status = 0;
	for (unsigned waited = 0;; waited++) {
		pid_t done = waitpid(pid, &status, WNOHANG);
		if (done == pid) {
			if (WIFEXITED(status)) {
				log_line("mtl M2: test child %d exited %d", pid, WEXITSTATUS(status));
			} else if (WIFSIGNALED(status)) {
				log_line("mtl M2: test child %d died, signal %d", pid, WTERMSIG(status));
			}
			break;
		}
		if (done < 0 && errno != EINTR && kill(pid, 0) != 0) {
			log_line("mtl M2: test child %d gone, status unknown", pid);
			break;
		}
		if (waited >= MTL_TEST_LIMIT_S) {
			log_line("mtl M2: test child %d still running after %u s, killed", pid, waited);
			kill(pid, SIGKILL);
			waitpid(pid, &status, 0);
			break;
		}
		sleep(1);
	}
	return NULL;
}

static void
mtl_test_start(void)
{
	/* M4 (boot 89): the test child (about 20 s of CPU and GPU in each boot)
	 * runs only with b2l_mtl_test=1. */
	if (boot_arg_int("b2l_metal=") < 1 || (boot_arg_int("b2l_mtl_test=") < 1 && boot_arg_int("b2l_gpu_bench=") < 1)) {
		return;
	}
	if (!once_per_boot(MTL_TEST_MARKER)) {
		return;
	}
	pthread_t thread;
	pthread_attr_t attributes;
	pthread_attr_init(&attributes);
	pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
	pthread_create(&thread, &attributes, mtl_test_thread, NULL);
	pthread_attr_destroy(&attributes);
}

/*
 * The drawing client, opened by whichever thread needs it first: the start
 * thread, or Core Animation's render thread making its GLES context.
 */
static pthread_mutex_t connection_lock = PTHREAD_MUTEX_INITIALIZER;

static int
try_open_connection(void)
{
	pthread_mutex_lock(&connection_lock);
	if (connection == MACH_PORT_NULL) {
		io_service_t service = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("B2LMali"));
		if (service != MACH_PORT_NULL) {
			io_connect_t c = MACH_PORT_NULL;
			if (IOServiceOpen(service, mach_task_self(), 0, &c) == KERN_SUCCESS) {
				connection = c;
			}
			IOObjectRelease(service);
		}
	}
	int open = connection != MACH_PORT_NULL;
	pthread_mutex_unlock(&connection_lock);
	return open;
}

/*
 * S10: Core Animation composed by the Mali through Mesa (scripts/mesa,
 * b2l-target/b2l_eagl.c). iOS 26's window server has no OpenGL ES branch of
 * its own: IOMFBDisplay::get_ctx tries Metal, and on failure
 * CA::WindowServer::Server::sw_renderer() makes a CA::OGL::SWContext (stored
 * at server+0xc0) and wraps it in a CA::OGL::Renderer (server+0xc8) that
 * render_update and render_surface draw with. The four instructions that
 * start the SWContext allocation are replaced by a jump to
 * b2l_sw_renderer_stub, which gets the context from b2l_ca_context() and goes
 * back to the store at SWR_RESUME, with x21/x22 as the skipped adrp left them:
 *  - an OpenGL ES context: QuartzCore's gles_new_context() with config type 3
 *    and our EAGL object, i.e. a CA::OGL::GLESContext, which still ships;
 *  - otherwise, the software context exactly as before (sw_new_context(), the
 *    same allocation and constructor sw_renderer inlines).
 * Once per boot: a backboardd that dies while composing on the GPU leaves
 * GLES_MARKER, and the next backboardd of the same boot stays on the CPU.
 * B2L_GLES=0 builds without the patch.
 */
#ifndef B2L_GLES
#define B2L_GLES 1
#endif
#define GLES_MARKER "/private/var/tmp/b2l-gles.running"
#ifndef B2L_GLES_PAN_DEBUG
#define B2L_GLES_PAN_DEBUG ""                 /* Panfrost debug flags for the GLES context, see gles_context */
#endif

/*
 * Boot 46: the GLESContext was made, the display's IOSurface attached and its
 * framebuffer built, then backboardd aborted in CA::OGL::Context::push_surface
 * (ogl-context.cpp:1186, `found != slist->end ()`), called by
 * GLESContext::make_buffer_current. Every surface pushed must be on the
 * context's list (context+0x58, or +0x60 for surfaces flagged 0x400, linked
 * through surface+0x10). In 23G90 the GLES context's create_null_surface and
 * create_surface_with_properties put theirs there with
 * Context::track_surface, but make_buffer_current (the display's buffers) and
 * create_surface_from_iosurface do not; MetalContext::get_surface does. The
 * same gap in the software context is closed in the root
 * (scripts/patch-ca-software-surface.py). Here push_surface's entry first
 * calls b2l_gles_track, which lists the surface with track_surface when the
 * context is ours and the surface is not on its list yet.
 *
 * Boot 53: the display surfaces stayed listed for good, and Core Animation
 * frees them without unlisting (the GLES context never lists them itself):
 * after the screen went off and on, two new display surfaces came and the
 * two freed ones stayed on the list, until CA::OGL::Context::end_rendering,
 * which logs every surface still on the 0x58 list at the end of a frame
 * (every frame, here), read a freed one's link (0x14) and faulted. Only
 * push_surface's own check needs the surface listed (the list is not used
 * after it), so the hook now runs the rest of push_surface as a call and
 * b2l_gles_untrack takes the surface it listed off the list right after.
 */
int b2l_gles_track(void *ctx, void *surface);
void b2l_gles_untrack(void *ctx, void *surface, int listed);
void b2l_push_surface_hook(void);
void b2l_push_surface_body(void);
void b2l_push_surface_body_27(void);
uint64_t b2l_push_surface_resume;
uint64_t b2l_push_surface_body_at;      /* the body for this build's push_surface frame */
__asm__(".text\n.p2align 2\n.globl _b2l_push_surface_hook\n_b2l_push_surface_hook:\n"
    " stp x29, x30, [sp, #-0x50]!\n mov x29, sp\n"
    " stp x0, x1, [sp, #0x10]\n stp x2, x3, [sp, #0x20]\n str x4, [sp, #0x30]\n"
    " bl _b2l_gles_track\n str x0, [sp, #0x38]\n"
    " ldp x0, x1, [sp, #0x10]\n ldp x2, x3, [sp, #0x20]\n ldr x4, [sp, #0x30]\n"
    " adrp x16, _b2l_push_surface_body_at@PAGE\n ldr x16, [x16, _b2l_push_surface_body_at@PAGEOFF]\n"
    " blr x16\n str x0, [sp, #0x40]\n"
    " ldp x0, x1, [sp, #0x10]\n ldr x2, [sp, #0x38]\n bl _b2l_gles_untrack\n"
    " ldr x0, [sp, #0x40]\n ldp x29, x30, [sp], #0x50\n ret\n"
    /* push_surface's displaced entry words, then the rest of it, which returns to the hook */
    ".globl _b2l_push_surface_body\n_b2l_push_surface_body:\n"
    " nop\n sub sp, sp, #0x80\n stp x26, x25, [sp, #0x30]\n stp x24, x23, [sp, #0x40]\n"
    " adrp x16, _b2l_push_surface_resume@PAGE\n ldr x16, [x16, _b2l_push_surface_resume@PAGEOFF]\n br x16\n"
    /* iOS 27.2.1 (24B156): the same function with a 0x70-byte frame */
    ".globl _b2l_push_surface_body_27\n_b2l_push_surface_body_27:\n"
    " nop\n sub sp, sp, #0x70\n stp x26, x25, [sp, #0x20]\n stp x24, x23, [sp, #0x30]\n"
    " adrp x16, _b2l_push_surface_resume@PAGE\n ldr x16, [x16, _b2l_push_surface_resume@PAGEOFF]\n br x16\n");

/*
 * Boot 47: the GLESContext drew for 80 s (shaders, draws, both display
 * buffers attached, no GL error) while the panel stayed black: GLESContext
 * never calls flush, finish or a fence itself, so Panfrost kept each frame's
 * batch pending when the buffer went to the display. The buffer reaches the
 * framebuffer through IOMFBDisplay::fb_swap_set_layer (only caller:
 * swap_set_layer); its entry first calls b2l_gles_before_swap, which has
 * Mesa finish the context's work (b2l_eagl_flush).
 */
void b2l_gles_before_swap(void *surface);
void b2l_swap_layer_hook(void);
uint64_t b2l_swap_layer_resume;
__asm__(".text\n.p2align 2\n.globl _b2l_swap_layer_hook\n_b2l_swap_layer_hook:\n"
    " stp x29, x30, [sp, #-0x60]!\n mov x29, sp\n"
    " stp x0, x1, [sp, #0x10]\n stp x2, x3, [sp, #0x20]\n stp x4, x5, [sp, #0x30]\n stp x6, x7, [sp, #0x40]\n"
    " str x8, [sp, #0x50]\n"
    " mov x0, x3\n bl _b2l_gles_before_swap\n"
    " ldp x0, x1, [sp, #0x10]\n ldp x2, x3, [sp, #0x20]\n ldp x4, x5, [sp, #0x30]\n ldp x6, x7, [sp, #0x40]\n"
    " ldr x8, [sp, #0x50]\n ldp x29, x30, [sp], #0x60\n"
    /* fb_swap_set_layer's displaced entry words, then the rest of it */
    " nop\n stp x28, x27, [sp, #-0x60]!\n stp x26, x25, [sp, #0x10]\n stp x24, x23, [sp, #0x20]\n"
    " adrp x16, _b2l_swap_layer_resume@PAGE\n ldr x16, [x16, _b2l_swap_layer_resume@PAGEOFF]\n br x16\n");

/*
 * Boot 59: the lock screen time, Control Center's glyphs and Settings' icons
 * stayed blank on the GPU (they show in software). GLESContext::get passes
 * ContextProperty 10 to GLContext::get, which answers 1 for 10-12, so Core
 * Animation draws paths on the GPU (Shape::render_path for shape layers,
 * CG::fill_path and CG::DrawLines for vector content: glyph outlines,
 * symbols): it sets up the path texture functions and calls
 * draw_path_cubics / draw_path_rects, which only the Metal context
 * implements (CA::OGL::Context's are a bare ret; the GL shader generator has
 * no sampling for those functions either: the "s0 undeclared" shaders).
 * Nothing was drawn. GLESContext::get's jump table entry for property 10 now
 * points at the case that returns 0 (mov w0, #0; ret), and Core Animation
 * scan-converts paths on the CPU and draws them as images, as it does for a
 * context without GPU paths.
 */
#define GLES_GET_PATHS   10             /* GPU path rendering */
#define GLES_GET_PATHS_WAS 0x78         /* the case that tail-calls GLContext::get */
static const uint32_t GLES_GET_ZERO_WORDS[2] = { 0x52800000, 0xd65f03c0 };
static char gles_paths_note[96] = "not patched";

/*
 * The GLES path's places in QuartzCore, per build of the shared cache, chosen
 * by the cache's UUID. 24B156 (iOS 27.2.1) was found from 23G90's by symbol,
 * with both caches' local symbols, and checked word for word:
 *  - the same code at every place but two: push_surface's frame is 0x70
 *    bytes (was 0x80), hence its own displaced words; sw_renderer lost its
 *    stack check, so the allocation it skips starts at +0x24 (was +0x34), and
 *    it keeps the renderer at server+0xc8 (was +0xc0), which the resumed
 *    store does by itself;
 *  - CA::OGL::Context grew: its two surface lists are at +0x60/+0x68 (were
 *    +0x58/+0x60) and a surface's flags at +0x64 (were +0x5c). The link
 *    (+0x10), the state pointer (+0x10) and its function byte (+0x10, read by
 *    b2l_eagl.c), gles_new_context's config and GLESContext::get's jump
 *    table are unchanged, as are the GLI dispatch slots GLESContext uses.
 */
struct gles_build {
	const char *name;
	const char uuid[17];
	uint64_t qc_base;               /* QuartzCore's unslid header */
	uint64_t swr_patch, swr_resume, swr_x21_page, swr_x22_page;
	uint32_t swr_patch_words[4], swr_resume_words[2];
	uint64_t sw_new, gles_new;      /* sw_new_context, gles_new_context */
	uint32_t sw_new_words[2], gles_new_words[2];
	uint64_t push_surface, track_surface, fb_swap_set_layer;
	uint32_t push_words[4], track_words[4], swap_words[4];
	void (*push_body)(void);
	uint64_t get_table, get_base, get_zero;     /* GLESContext::get */
	uint32_t get_words[4];          /* adrp; add; ldrsw; adr at get_base - 0xc */
	uint32_t surface_flags, list0, list1;
};

static const struct gles_build gles_builds[] = {
	{
		"23G90", "\xcc\x67\x0b\x30\x8f\xdb\x34\xda\xaf\xab\x7a\xee\x12\x51\x38\x4b", 0x183ed7000ull,
		/* sw_renderer: adrp x21; ldr x8, [x21, #0xeb8]; cmn; b.ne ... str x20, [x19, #0xc0];
		 * x22's adrp is at 0x1841bfac8 */
		0x1841bfab8ull, 0x1841bfb1cull, 0x1ecd9c000ull, 0x1ecd9e000ull,
		{ 0xb0345ef5, 0xf9475ea8, 0xb100051f, 0x54000b61 }, { 0xf9006274, 0xf9475ea8 },
		0x184109ac4ull, 0x184109d38ull,
		{ 0xd503201f, 0xa9be4ff4 }, { 0xb9400008, 0x71000d1f },    /* ldr w8, [x0]; cmp w8, #3 */
		0x183f13150ull, 0x1840d8c58ull, 0x183f5874cull,
		{ 0xd503201f, 0xd10203ff, 0xa90367fa, 0xa9045ff8 }, { 0xd503201f, 0xd10183ff, 0xa90357f6, 0xa9044ff4 },
		{ 0xd503201f, 0xa9ba6ffc, 0xa90167fa, 0xa9025ff8 },
		b2l_push_surface_body,
		0x184072efcull, 0x1840d59acull, 0x1840d59e8ull,
		{ 0xb0fffcf1, 0x913bf231, 0xb8b07a30, 0x10000011 },
		0x5c, 0x58, 0x60,
	},
	{
		"24B156", "\x8f\xeb\xf8\xf6\xd1\x8d\x34\x0d\x8a\x42\x09\x5a\x25\x4c\x8e\x62", 0x1842d4000ull,
		/* sw_renderer+0x24: adrp x21; ldr x8, [x21, #0x398]; cmn; b.ne ... +0x88: str x20,
		 * [x19, #0xc8]; x22's adrp is at 0x18467140c */
		0x1846713fcull, 0x184671460ull, 0x1edf3e000ull, 0x1edf3f000ull,
		{ 0xb034c675, 0xf941cea8, 0xb100051f, 0x54000aa1 }, { 0xf9006674, 0xf941cea8 },
		0x1845972e4ull, 0x18459745cull,
		{ 0xd503201f, 0xa9be4ff4 }, { 0xb9400008, 0x71000d1f },
		0x18434f83cull, 0x1843f5ec8ull, 0x184364084ull,
		{ 0xd503201f, 0xd101c3ff, 0xa90267fa, 0xa9035ff8 }, { 0xd503201f, 0xd10183ff, 0xa90357f6, 0xa9044ff4 },
		{ 0xd503201f, 0xa9ba6ffc, 0xa90167fa, 0xa9025ff8 },
		b2l_push_surface_body_27,
		0x1844e49c8ull, 0x18455cde8ull, 0x18455ce24ull,
		{ 0x90fffc51, 0x91272231, 0xb8b07a30, 0x10000011 },
		0x64, 0x60, 0x68,
	},
};
static const struct gles_build *gles_layout;   /* this cache's, once install_gles_hook found it */

/*
 * Word for word, with pacibsp and nop as one: the arm64e conversion turns
 * pacibsp into a nop, and on the S10's cores (no pointer authentication) it
 * is a hint that does nothing either way.
 */
static int
words_match(const uint32_t *at, const uint32_t *want, unsigned count)
{
	for (unsigned i = 0; i < count; i++) {
		uint32_t a = at[i] == 0xd503237f ? 0xd503201f : at[i];
		uint32_t w = want[i] == 0xd503237f ? 0xd503201f : want[i];
		if (a != w) {
			return 0;
		}
	}
	return 1;
}

static const struct gles_build *
gles_build_of_cache(void)
{
	uuid_t uuid;
	if (!_dyld_get_shared_cache_uuid(uuid)) {
		return NULL;
	}
	for (unsigned i = 0; i < sizeof(gles_builds) / sizeof(gles_builds[0]); i++) {
		if (!memcmp(uuid, gles_builds[i].uuid, 16)) {
			return &gles_builds[i];
		}
	}
	return NULL;
}

static void
install_gles_no_paths(uint64_t slide)
{
	const struct gles_build *b = gles_layout;
	const uint32_t *code = (const uint32_t *)(b->get_base - 0xc + slide);
	const uint32_t *zero = (const uint32_t *)(b->get_zero + slide);
	int32_t *entry = (int32_t *)(b->get_table + slide) + (GLES_GET_PATHS - 1);
	if (!words_match(code, b->get_words, 4) || !words_match(zero, GLES_GET_ZERO_WORDS, 2) ||
	    *entry != GLES_GET_PATHS_WAS) {
		snprintf(gles_paths_note, sizeof(gles_paths_note), "words differ: %08x %08x entry 0x%x", code[0], zero[0],
		    (unsigned)*entry);
		return;
	}
	vm_address_t page = (vm_address_t)entry & ~(vm_address_t)(vm_page_size - 1);
	kern_return_t kr = vm_protect(mach_task_self(), page, vm_page_size, FALSE,
	    VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY);
	if (kr) {
		snprintf(gles_paths_note, sizeof(gles_paths_note), "table not writable (%d)", kr);
		return;
	}
	*entry = (int32_t)(b->get_zero - b->get_base);
	vm_protect(mach_task_self(), page, vm_page_size, FALSE, VM_PROT_READ | VM_PROT_EXECUTE);
	snprintf(gles_paths_note, sizeof(gles_paths_note), "property %d answers 0 (entry at %p)", GLES_GET_PATHS,
	    (void *)entry);
}

static void *gles_ctx;                  /* the window server's GLESContext */
static void (*track_surface_function)(void *, void *);
static unsigned gles_tracked, gles_untracked;
static int (*eagl_flush_function)(void);
static unsigned gles_swaps;

void
b2l_gles_before_swap(void *surface)
{
	if (gles_ctx == NULL) {
		return;
	}
	int r = eagl_flush_function != NULL ? eagl_flush_function() : -9;
	if (gles_swaps++ < 4) {
		log_line("gles: display buffer %p to the framebuffer: Mesa finish -> %d (swap %u)", surface, r, gles_swaps);
	}
}

/* 1 when the surface was listed by the hook (and is to be unlisted after push_surface). */
int
b2l_gles_track(void *ctx, void *surface)
{
	if (ctx == NULL || ctx != gles_ctx || surface == NULL || gles_layout == NULL) {
		return 0;
	}
	uint32_t flags = *(const uint32_t *)((const char *)surface + gles_layout->surface_flags);
	/* Either list counts as listed (the flag can change after tracking). */
	const unsigned lists[2] = { gles_layout->list0, gles_layout->list1 };
	for (unsigned l = 0; l < 2; l++) {
		void *const *head = (void *const *)((const char *)ctx + lists[l]);
		for (void *s = *head; s != NULL; s = *(void *const *)((const char *)s + 0x10)) {
			if (s == surface) {
				return 0;
			}
		}
	}
	/*
	 * Boot 50: a display surface Core Animation had taken off the list came
	 * back to push_surface with its link (surface+0x10) still set, and
	 * track_surface asserts on a set link. Off both lists, the link is stale:
	 * clear it, then list the surface.
	 */
	void **link = (void **)((char *)surface + 0x10);
	if (*link != NULL) {
		if (gles_tracked < 16) {
			log_line("gles: surface %p (flags 0x%x) off the list with a stale link %p: cleared", surface, flags,
			    *link);
		}
		*link = NULL;
	}
	track_surface_function(ctx, surface);
	if (gles_tracked++ < 16) {
		log_line("gles: surface %p (flags 0x%x) put on the context's list before push_surface (%u)", surface,
		    flags, gles_tracked);
	}
	return 1;
}

/* After push_surface: the surface the hook listed comes off the list again, link cleared. */
void
b2l_gles_untrack(void *ctx, void *surface, int listed)
{
	if (!listed) {
		return;
	}
	const unsigned lists[2] = { gles_layout->list0, gles_layout->list1 };
	for (unsigned l = 0; l < 2; l++) {
		void **link = (void **)((char *)ctx + lists[l]);
		for (void *s = *link; s != NULL; link = (void **)((char *)s + 0x10), s = *link) {
			if (s == surface) {
				void **next = (void **)((char *)surface + 0x10);
				*link = *next;
				*next = NULL;
				if (gles_untracked++ < 8) {
					log_line("gles: surface %p off the context's list after push_surface (%u)", surface,
					    gles_untracked);
				}
				return;
			}
		}
	}
	if (gles_untracked++ < 8) {
		log_line("gles: surface %p was no longer on the list after push_surface", surface);
	}
}

/* ldr x16, #8; br x16; .quad target over 16 bytes of code. */
static kern_return_t
patch_jump(uint32_t *at, void (*target)(void))
{
	vm_address_t page = (vm_address_t)at & ~(vm_address_t)(vm_page_size - 1);
	kern_return_t kr = vm_protect(mach_task_self(), page, vm_page_size, FALSE,
	    VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY);
	if (kr) {
		return kr;
	}
	struct { uint32_t ldr, br; uint64_t address; } patch = { 0x58000050, 0xd61f0200, (uint64_t)(uintptr_t)target };
	memcpy(at, &patch, sizeof(patch));
	sys_icache_invalidate(at, sizeof(patch));
	vm_protect(mach_task_self(), page, vm_page_size, FALSE, VM_PROT_READ | VM_PROT_EXECUTE);
	return KERN_SUCCESS;
}

void *b2l_ca_context(void *server);
void b2l_sw_renderer_stub(void);
uint64_t b2l_swr_resume, b2l_swr_x21, b2l_swr_x22;
__asm__(".text\n.p2align 2\n.globl _b2l_sw_renderer_stub\n_b2l_sw_renderer_stub:\n"
    " mov x0, x19\n bl _b2l_ca_context\n mov x20, x0\n"
    " adrp x16, _b2l_swr_x21@PAGE\n ldr x21, [x16, _b2l_swr_x21@PAGEOFF]\n"
    " adrp x16, _b2l_swr_x22@PAGE\n ldr x22, [x16, _b2l_swr_x22@PAGEOFF]\n"
    " adrp x16, _b2l_swr_resume@PAGE\n ldr x16, [x16, _b2l_swr_resume@PAGEOFF]\n br x16\n");

static void *(*sw_new_context_function)(void *, void *, unsigned);
static void *(*gles_new_context_function)(void *, void *, unsigned);
static int gles_hooked;                 /* the patch is in */
static char gles_install_note[160] = "not installed";
static int gles_asked;
static int gles_active;

/* From the constructor, before Core Animation makes any renderer; logged later. */
static void
install_gles_hook(void)
{
	if (!B2L_GLES) {
		snprintf(gles_install_note, sizeof(gles_install_note), "off in this build");
		return;
	}
	const struct gles_build *b = gles_build_of_cache();
	if (b == NULL) {
		snprintf(gles_install_note, sizeof(gles_install_note), "cache is neither 23G90 nor 24B156");
		return;
	}
	uint64_t slide = quartzcore_slide_for(b->qc_base);
	if (!slide) {
		snprintf(gles_install_note, sizeof(gles_install_note), "cache %s: QuartzCore not loaded", b->name);
		return;
	}
	uint32_t *at = (uint32_t *)(b->swr_patch + slide);
	const uint32_t *resume = (const uint32_t *)(b->swr_resume + slide);
	const uint32_t *sw = (const uint32_t *)(b->sw_new + slide);
	const uint32_t *gles = (const uint32_t *)(b->gles_new + slide);
	uint32_t *push = (uint32_t *)(b->push_surface + slide);
	const uint32_t *track = (const uint32_t *)(b->track_surface + slide);
	uint32_t *swap = (uint32_t *)(b->fb_swap_set_layer + slide);
	if (!words_match(at, b->swr_patch_words, 4) || !words_match(resume, b->swr_resume_words, 2) ||
	    !words_match(sw, b->sw_new_words, 2) || !words_match(gles, b->gles_new_words, 2) ||
	    !words_match(push, b->push_words, 4) || !words_match(track, b->track_words, 4) ||
	    !words_match(swap, b->swap_words, 4)) {
		snprintf(gles_install_note, sizeof(gles_install_note),
		    "cache %s, words differ: patch %08x resume %08x sw %08x gles %08x push %08x track %08x swap %08x", b->name,
		    at[0], resume[0], sw[1], gles[0], push[1], track[1], swap[1]);
		return;
	}
	gles_layout = b;
	sw_new_context_function = (void *(*)(void *, void *, unsigned))(uintptr_t)sw;
	gles_new_context_function = (void *(*)(void *, void *, unsigned))(uintptr_t)gles;
	track_surface_function = (void (*)(void *, void *))(uintptr_t)track;
	b2l_swr_resume = (uint64_t)(uintptr_t)resume;
	b2l_swr_x21 = b->swr_x21_page + slide;
	b2l_swr_x22 = b->swr_x22_page + slide;
	b2l_push_surface_resume = (uint64_t)(uintptr_t)(push + 4);
	b2l_push_surface_body_at = (uint64_t)(uintptr_t)b->push_body;
	b2l_swap_layer_resume = (uint64_t)(uintptr_t)(swap + 4);
	/* push_surface and fb_swap_set_layer first: their hooks do nothing until
	 * a GLES context exists. */
	kern_return_t kr = patch_jump(push, b2l_push_surface_hook);
	if (kr) {
		snprintf(gles_install_note, sizeof(gles_install_note), "push_surface not writable (%d)", kr);
		return;
	}
	kr = patch_jump(swap, b2l_swap_layer_hook);
	if (kr) {
		snprintf(gles_install_note, sizeof(gles_install_note), "fb_swap_set_layer not writable (%d)", kr);
		return;
	}
	kr = patch_jump(at, b2l_sw_renderer_stub);
	if (kr) {
		snprintf(gles_install_note, sizeof(gles_install_note), "sw_renderer not writable (%d)", kr);
		return;
	}
	install_gles_no_paths(slide);   /* only GLES contexts ask GLESContext::get */
	gles_hooked = 1;
	snprintf(gles_install_note, sizeof(gles_install_note),
	    "cache %s: sw_renderer patched at %p, push_surface at %p, fb_swap_set_layer at %p", b->name, (void *)at,
	    (void *)push, (void *)swap);
}

static void *
gles_context(void *server)
{
	if (gles_asked++) {
		log_line("gles: window server %p asks for a renderer too; software for it", server);
		return NULL;
	}
	unsigned waited = 0;
	while (!try_open_connection() && waited < 150) {
		usleep(100000);
		waited++;
	}
	if (connection == MACH_PORT_NULL) {
		return NULL;            /* no B2LMali in 15 s: nothing to log with */
	}
	log_line("gles: window server %p makes its renderer (B2LMali after %u ms)", server, waited * 100);
#ifdef B2L_MESA_LIBRARY
	if (!once_per_boot(GLES_MARKER)) {
		log_line("gles: a backboardd of this boot composed on the GPU and is gone (%s): software", GLES_MARKER);
		return NULL;
	}
	mach_timebase_info_data_t tb;
	mach_timebase_info(&tb);
	uint64_t start = mach_absolute_time();
	void *mesa = dlopen(B2L_MESA_LIBRARY, RTLD_NOW | RTLD_LOCAL);
	void *(*create)(void) = mesa != NULL ? (void *(*)(void))dlsym(mesa, "b2l_eagl_context_create") : NULL;
	if (create == NULL) {
		const char *error = dlerror();
		log_line("gles: %s: %s; software", B2L_MESA_LIBRARY, mesa == NULL ? (error ? error : "not loaded") :
		    "no b2l_eagl_context_create");
		unlink(GLES_MARKER);
		return NULL;
	}
	eagl_flush_function = (int (*)(void))dlsym(mesa, "b2l_eagl_flush");
	/*
	 * Boots 49-50: Core Animation's frames on the Mali had quads losing or
	 * stretching a triangle, different in every frame although nothing moved,
	 * with every job done and no fault; neither the tiler job barrier nor the
	 * copy routines changed it. Intermediate surfaces left with pieces of
	 * other draws would look like that. Boot 51 turned AFBC and transaction
	 * elimination off (noafbc,nocrc): no change; boot 52 without fp16
	 * (nofp16): no change either. Kept as a hook for further tests (Panfrost
	 * reads PAN_MESA_DEBUG when the screen is made, inside create); the
	 * suspect is now the last vertex of indexed draws (b2l_eagl.c).
	 */
	if (B2L_GLES_PAN_DEBUG[0] != '\0') {
		setenv("PAN_MESA_DEBUG", B2L_GLES_PAN_DEBUG, 0);
	}
	log_line("gles: PAN_MESA_DEBUG=%s", getenv("PAN_MESA_DEBUG") ? getenv("PAN_MESA_DEBUG") : "(none)");
	void *eagl = create();
	if (eagl == NULL) {
		log_line("gles: no EAGL context; software");
		unlink(GLES_MARKER);
		return NULL;
	}
	struct { uint32_t type, pad; void *eagl; } config = { 3, 0, eagl };
	void *ctx = gles_new_context_function(&config, NULL, 0);
	log_line("gles: CA::OGL::GLESContext %p on EAGL object %p in %llu ms%s", ctx, eagl,
	    (unsigned long long)((mach_absolute_time() - start) * tb.numer / tb.denom / 1000000),
	    ctx != NULL ? ": Core Animation composes on the Mali" : "; software");
	if (ctx == NULL) {
		unlink(GLES_MARKER);
	}
	/* b2l_eagl.c reads Core Animation's current function from it for the draws made with no
	 * program (see "Draws with no program" there). */
	void (*set_ca_context)(void *) = (void (*)(void *))dlsym(mesa, "b2l_eagl_set_ca_context");
	if (set_ca_context != NULL && ctx != NULL) {
		set_ca_context(ctx);
	}
	gles_ctx = ctx;
	gles_active = ctx != NULL;
	return ctx;
#else
	log_line("gles: no Mesa library in this build; software");
	return NULL;
#endif
}

/* From b2l_sw_renderer_stub, on the thread making the window server's renderer. */
void *
b2l_ca_context(void *server)
{
	void *ctx = gles_context(server);
	return ctx != NULL ? ctx : sw_new_context_function(NULL, NULL, 0);
}

/*
 * 2026-11-16: where Core Animation's render threads spend their time, to aim
 * the speed work. A thread samples "com.apple.coreanimation.display.primary"
 * and "...render-server" PROF_HZ times a second (thread_info for the run
 * state, thread_get_state for the PC; the kernel stops the thread for the
 * read) and every PROF_PERIOD_S logs: running samples per image (Mesa,
 * QuartzCore, libsystem...), what the waiting ones wait in (mach_msg2_trap is
 * idle, __ioctl the GPU, __psynch_* a lock), and the busiest 64-byte code
 * ranges as image+offset, to symbolise offline (Mesa's nm list, the shared
 * cache's symbols). Diagnostics only: B2L_PROFILE=1 builds with it. Off since
 * round 124: 200 looks a second from inside backboardd, and the kernel's own
 * samples (b2l_persistent_log.c) say the same without them.
 */
#ifndef B2L_PROFILE
#define B2L_PROFILE 0
#endif
#define PROF_HZ          200
#define PROF_PERIOD_S    15
#define PROF_SLOTS       4096           /* power of two */
#define PROF_THREADS     4
#define PROF_TOP         24
#define PROF_WAITS       12
#define PROF_IMAGES      16

struct prof_slot { uint64_t key; uint32_t count; };
static struct prof_slot prof_slots[PROF_SLOTS];
static struct { const char *name; uint32_t count; } prof_waits[PROF_WAITS];
static uint32_t prof_dropped;

static void
prof_add(uint64_t pc)
{
	uint64_t key = pc >> 6;
	uint32_t h = (uint32_t)((key * 0x9E3779B97F4A7C15ull) >> 40) & (PROF_SLOTS - 1);
	for (unsigned i = 0; i < PROF_SLOTS; i++, h = (h + 1) & (PROF_SLOTS - 1)) {
		if (prof_slots[h].key == key) {
			prof_slots[h].count++;
			return;
		}
		if (prof_slots[h].key == 0) {
			prof_slots[h].key = key;
			prof_slots[h].count = 1;
			return;
		}
	}
	prof_dropped++;
}

static void
prof_wait(uint64_t pc)
{
	Dl_info info;
	const char *name = dladdr((void *)(uintptr_t)pc, &info) && info.dli_sname ? info.dli_sname : "?";
	for (unsigned i = 0; i < PROF_WAITS; i++) {
		if (prof_waits[i].name == name || prof_waits[i].name == NULL) {
			prof_waits[i].name = name;
			prof_waits[i].count++;
			return;
		}
	}
	prof_dropped++;
}

static const char *
prof_base_name(const char *path)
{
	const char *slash = path ? strrchr(path, '/') : NULL;
	return slash ? slash + 1 : path ? path : "?";
}

/*
 * Boot 93: in the stalls after a lock-screen swipe backboardd ran 68 % of a
 * CPU and its render thread spent 35-65 % of its running samples in
 * libsystem_malloc (and libsystem_platform's memmove/memset); a PC alone
 * cannot say who asks. For such a sample the thread is suspended for the
 * walk of its frame records (read with vm_read_overwrite: no malloc and no
 * lock while it is stopped), resumed, and then the first return address
 * outside the allocator's libraries is counted, and the first outside every
 * system library too: who allocates, and the Core Animation, Mesa or
 * B2LMetal code above it.
 */
static void prof_put(char *line, size_t size, size_t *used, const char *head, const char *format, ...);
#define PROF_CALLERS     1024           /* power of two */
#define PROF_CALLER_TOP  12
#define PROF_WALK        12
static struct prof_slot prof_callers[2][PROF_CALLERS];  /* [0] the direct caller, [1] the first non-system */
static uint32_t prof_alloc_samples;
static const void *prof_malloc_base, *prof_platform_base, *prof_c_base;
/* Boot 94: the first code outside the system was Mesa's own ralloc (the
 * library is stripped, so the names are the nearest exported ones and the
 * offsets are read against its symbol map). The callers above that matter,
 * so each sample also counts its first four non-system return addresses as
 * one chain. */
#define PROF_CHAIN       4
#define PROF_CHAINS      256            /* power of two */
#define PROF_CHAIN_TOP   8
static struct { uint64_t pc[PROF_CHAIN]; uint32_t count; } prof_chains[PROF_CHAINS];

static void
prof_chain_count(const uint64_t *pc, unsigned n)
{
	uint64_t h = 0;
	for (unsigned i = 0; i < PROF_CHAIN; i++) {
		h = (h ^ (i < n ? pc[i] : 0)) * 0x100000001B3ull;
	}
	uint32_t at = (uint32_t)(h >> 40) & (PROF_CHAINS - 1);
	for (unsigned k = 0; k < PROF_CHAINS; k++, at = (at + 1) & (PROF_CHAINS - 1)) {
		int same = prof_chains[at].count != 0;
		for (unsigned i = 0; same && i < PROF_CHAIN; i++) {
			same = prof_chains[at].pc[i] == (i < n ? pc[i] : 0);
		}
		if (same) {
			prof_chains[at].count++;
			return;
		}
		if (prof_chains[at].count == 0) {
			for (unsigned i = 0; i < PROF_CHAIN; i++) {
				prof_chains[at].pc[i] = i < n ? pc[i] : 0;
			}
			prof_chains[at].count = 1;
			return;
		}
	}
}

static void
prof_count(struct prof_slot *table, uint64_t pc)
{
	uint64_t key = pc >> 2;
	uint32_t h = (uint32_t)((key * 0x9E3779B97F4A7C15ull) >> 40) & (PROF_CALLERS - 1);
	for (unsigned i = 0; i < PROF_CALLERS; i++, h = (h + 1) & (PROF_CALLERS - 1)) {
		if (table[h].key == key) {
			table[h].count++;
			return;
		}
		if (table[h].key == 0) {
			table[h].key = key;
			table[h].count = 1;
			return;
		}
	}
}

static void
prof_walk(thread_act_t thread)
{
	uint64_t ret[PROF_WALK];
	unsigned n = 0;
	if (thread_suspend(thread) != KERN_SUCCESS) {
		return;
	}
	arm_thread_state64_t state;
	mach_msg_type_number_t state_count = ARM_THREAD_STATE64_COUNT;
	if (thread_get_state(thread, ARM_THREAD_STATE64, (thread_state_t)&state, &state_count) == KERN_SUCCESS) {
#if __DARWIN_OPAQUE_ARM_THREAD_STATE64
		uint64_t lr = (uint64_t)(uintptr_t)state.__opaque_lr, fp = (uint64_t)(uintptr_t)state.__opaque_fp;
#else
		uint64_t lr = state.__lr, fp = state.__fp;
#endif
		ret[n++] = lr & 0x00007fffffffffffull;
		for (unsigned hop = 0; n < PROF_WALK && hop < PROF_WALK && fp != 0 && !(fp & 7); hop++) {
			uint64_t record[2];
			vm_size_t got = 0;
			if (vm_read_overwrite(mach_task_self(), (vm_address_t)fp, sizeof(record), (vm_address_t)record,
			    &got) != KERN_SUCCESS || got != sizeof(record)) {
				break;
			}
			uint64_t r = record[1] & 0x00007fffffffffffull;
			if (r == 0) {
				break;
			}
			ret[n++] = r;
			if (record[0] <= fp) {
				break;
			}
			fp = record[0];
		}
	}
	thread_resume(thread);
	prof_alloc_samples++;
	int direct = 0, first = 0;
	uint64_t chain[PROF_CHAIN];
	unsigned chained = 0;
	for (unsigned i = 0; i < n; i++) {
		Dl_info info;
		if (!dladdr((void *)(uintptr_t)ret[i], &info) || info.dli_fbase == NULL) {
			continue;
		}
		const char *name = prof_base_name(info.dli_fname);
		const int allocator = info.dli_fbase == prof_malloc_base || info.dli_fbase == prof_platform_base ||
		    info.dli_fbase == prof_c_base;
		const int system = allocator || !strncmp(name, "libsystem_", 10) || !strncmp(name, "libobjc", 7) ||
		    !strncmp(name, "libc++", 6) || !strncmp(name, "libdyld", 7) || !strcmp(name, "CoreFoundation");
		if (!direct && !allocator) {
			prof_count(prof_callers[0], ret[i]);
			direct = 1;
		}
		if (!system) {
			if (!first) {
				prof_count(prof_callers[1], ret[i]);
				first = 1;
			}
			chain[chained++] = ret[i];
			if (chained == PROF_CHAIN) {
				break;
			}
		}
	}
	if (chained != 0) {
		prof_chain_count(chain, chained);
	}
}

/* The busiest chains, one line each: image+offset of the first, then the
 * offsets of the callers above it in the same image, or image+offset. */
static void
prof_chains_report(void)
{
	for (unsigned k = 0; k < PROF_CHAIN_TOP; k++) {
		unsigned best = PROF_CHAINS;
		for (unsigned s = 0; s < PROF_CHAINS; s++) {
			if (prof_chains[s].count != 0 && (best == PROF_CHAINS || prof_chains[s].count > prof_chains[best].count)) {
				best = s;
			}
		}
		if (best == PROF_CHAINS) {
			break;
		}
		char line[240];
		size_t used = (size_t)snprintf(line, sizeof(line), "prof: chain %u:", prof_chains[best].count);
		const void *base = NULL;
		for (unsigned i = 0; i < PROF_CHAIN && prof_chains[best].pc[i] != 0 && used < sizeof(line); i++) {
			const uint64_t pc = prof_chains[best].pc[i];
			Dl_info info;
			if (dladdr((void *)(uintptr_t)pc, &info) && info.dli_fbase != NULL) {
				const unsigned long long off = (unsigned long long)(pc - (uint64_t)(uintptr_t)info.dli_fbase);
				if (info.dli_fbase == base) {
					used += (size_t)snprintf(line + used, sizeof(line) - used, " < +0x%llx", off);
				} else {
					used += (size_t)snprintf(line + used, sizeof(line) - used, "%s %s+0x%llx", i ? " <" : "",
					    prof_base_name(info.dli_fname), off);
				}
				base = info.dli_fbase;
			} else {
				used += (size_t)snprintf(line + used, sizeof(line) - used, " < 0x%llx", (unsigned long long)pc);
				base = NULL;
			}
		}
		log_line("%s", line);
		prof_chains[best].count = 0;
	}
	memset(prof_chains, 0, sizeof(prof_chains));
}

/* The busiest callers of one table, as image+offset(nearest exported name). */
static void
prof_callers_report(struct prof_slot *table, const char *head)
{
	char line[240];
	size_t used = (size_t)snprintf(line, sizeof(line), "%s", head);
	for (unsigned k = 0; k < PROF_CALLER_TOP; k++) {
		unsigned best = PROF_CALLERS;
		for (unsigned s = 0; s < PROF_CALLERS; s++) {
			if (table[s].count != 0 && (best == PROF_CALLERS || table[s].count > table[best].count)) {
				best = s;
			}
		}
		if (best == PROF_CALLERS) {
			break;
		}
		uint64_t pc = table[best].key << 2;
		Dl_info info;
		if (dladdr((void *)(uintptr_t)pc, &info) && info.dli_fbase != NULL) {
			prof_put(line, sizeof(line), &used, head, " %s+0x%llx(%.32s) %u", prof_base_name(info.dli_fname),
			    (unsigned long long)(pc - (uint64_t)(uintptr_t)info.dli_fbase), info.dli_sname ? info.dli_sname : "?",
			    table[best].count);
		} else {
			prof_put(line, sizeof(line), &used, head, " 0x%llx %u", (unsigned long long)pc, table[best].count);
		}
		table[best].count = 0;
	}
	log_line("%s", line);
}

static unsigned
prof_find_threads(thread_act_t *out, int *kinds)
{
	thread_act_array_t list = NULL;
	mach_msg_type_number_t n = 0;
	unsigned found = 0;
	if (task_threads(mach_task_self(), &list, &n) != KERN_SUCCESS) {
		return 0;
	}
	for (mach_msg_type_number_t i = 0; i < n; i++) {
		char name[96] = "";
		pthread_t p = pthread_from_mach_thread_np(list[i]);
		if (p != NULL) {
			pthread_getname_np(p, name, sizeof(name));
		}
		int kind = strstr(name, "coreanimation.display.primary") ? 0 :
		    strstr(name, "coreanimation.render-server") ? 1 : -1;
		if (kind >= 0 && found < PROF_THREADS) {
			kinds[found] = kind;
			out[found++] = list[i];
		} else {
			mach_port_deallocate(mach_task_self(), list[i]);
		}
	}
	vm_deallocate(mach_task_self(), (vm_address_t)list, n * sizeof(*list));
	return found;
}

/* 1 with the user PC and whether the thread was running. */
static int
prof_sample(thread_act_t thread, uint64_t *pc, int *running)
{
	thread_basic_info_data_t info;
	mach_msg_type_number_t count = THREAD_BASIC_INFO_COUNT;
	if (thread_info(thread, THREAD_BASIC_INFO, (thread_info_t)&info, &count) != KERN_SUCCESS) {
		return 0;
	}
	arm_thread_state64_t state;
	mach_msg_type_number_t state_count = ARM_THREAD_STATE64_COUNT;
	if (thread_get_state(thread, ARM_THREAD_STATE64, (thread_state_t)&state, &state_count) != KERN_SUCCESS) {
		return 0;
	}
#if __DARWIN_OPAQUE_ARM_THREAD_STATE64
	*pc = (uint64_t)(uintptr_t)state.__opaque_pc;
#else
	*pc = state.__pc;
#endif
	*pc &= 0x00007fffffffffffull;   /* drop any pointer signature */
	*running = info.run_state == TH_STATE_RUNNING;
	return *pc != 0;
}

/* Appends to a log line; flushes it first when full. */
static void
prof_put(char *line, size_t size, size_t *used, const char *head, const char *format, ...)
{
	char item[96];
	va_list ap;
	va_start(ap, format);
	int n = vsnprintf(item, sizeof(item), format, ap);
	va_end(ap);
	if (n <= 0) {
		return;
	}
	if (*used + (size_t)n >= size) {
		log_line("%s", line);
		*used = (size_t)snprintf(line, size, "%s", head);
	}
	*used += (size_t)snprintf(line + *used, size - *used, "%s", item);
}

static void
prof_report(unsigned samples, unsigned running, const unsigned *per_kind, unsigned threads)
{
	char line[240];
	size_t used;
	/* Running samples per image. */
	struct { const char *name; uint32_t count; } images[PROF_IMAGES];
	unsigned image_count = 0, other = 0;
	for (unsigned s = 0; s < PROF_SLOTS; s++) {
		if (prof_slots[s].count == 0) {
			continue;
		}
		Dl_info info;
		const char *name = dladdr((void *)(uintptr_t)(prof_slots[s].key << 6), &info) ?
		    prof_base_name(info.dli_fname) : "?";
		unsigned i;
		for (i = 0; i < image_count && images[i].name != name; i++) {
		}
		if (i == image_count && image_count < PROF_IMAGES) {
			images[image_count].name = name;
			images[image_count++].count = 0;
		}
		if (i < image_count) {
			images[i].count += prof_slots[s].count;
		} else {
			other += prof_slots[s].count;
		}
	}
	used = (size_t)snprintf(line, sizeof(line), "prof: %u s, %u threads, %u samples, running %u (display %u, "
	    "render-server %u), dropped %u:", PROF_PERIOD_S, threads, samples, running, per_kind[0], per_kind[1],
	    prof_dropped);
	for (unsigned k = 0; k < image_count; k++) {
		unsigned best = k;
		for (unsigned j = k + 1; j < image_count; j++) {
			best = images[j].count > images[best].count ? j : best;
		}
		__typeof__(images[0]) t = images[k];
		images[k] = images[best];
		images[best] = t;
		prof_put(line, sizeof(line), &used, "prof: images:", " %s %u.%u%%", images[k].name,
		    running ? images[k].count * 100 / running : 0, running ? images[k].count * 1000 / running % 10 : 0);
	}
	if (other) {
		prof_put(line, sizeof(line), &used, "prof: images:", " other %u", other);
	}
	log_line("%s", line);
	/* What the waiting samples wait in. */
	used = (size_t)snprintf(line, sizeof(line), "prof: waiting %u:", samples - running);
	for (unsigned i = 0; i < PROF_WAITS && prof_waits[i].name != NULL; i++) {
		prof_put(line, sizeof(line), &used, "prof: waiting:", " %s %u", prof_waits[i].name, prof_waits[i].count);
	}
	log_line("%s", line);
	/* The busiest 64-byte ranges. */
	used = (size_t)snprintf(line, sizeof(line), "prof: top:");
	for (unsigned k = 0; k < PROF_TOP; k++) {
		unsigned best = PROF_SLOTS;
		for (unsigned s = 0; s < PROF_SLOTS; s++) {
			if (prof_slots[s].count != 0 && (best == PROF_SLOTS || prof_slots[s].count > prof_slots[best].count)) {
				best = s;
			}
		}
		if (best == PROF_SLOTS) {
			break;
		}
		uint64_t pc = prof_slots[best].key << 6;
		Dl_info info;
		if (dladdr((void *)(uintptr_t)pc, &info) && info.dli_fbase != NULL) {
			/* the exported name dladdr finds: right for libsystem's call stubs,
			 * only a neighbour inside Mesa (its own symbols are hidden) */
			prof_put(line, sizeof(line), &used, "prof: top:", " %s+0x%llx(%.40s) %u",
			    prof_base_name(info.dli_fname), (unsigned long long)(pc - (uint64_t)(uintptr_t)info.dli_fbase),
			    info.dli_sname ? info.dli_sname : "?", prof_slots[best].count);
		} else {
			prof_put(line, sizeof(line), &used, "prof: top:", " 0x%llx %u", (unsigned long long)pc,
			    prof_slots[best].count);
		}
		prof_slots[best].count = 0;     /* taken; the table is cleared below */
	}
	log_line("%s", line);
	if (prof_alloc_samples != 0) {
		char head[64];
		snprintf(head, sizeof(head), "prof: %u in the allocator, called from:", prof_alloc_samples);
		prof_callers_report(prof_callers[0], head);
		prof_callers_report(prof_callers[1], "prof: allocating, first code outside the system:");
		prof_chains_report();
	}
	memset(prof_callers, 0, sizeof(prof_callers));
	memset(prof_chains, 0, sizeof(prof_chains));
	prof_alloc_samples = 0;
	memset(prof_slots, 0, sizeof(prof_slots));
	memset(prof_waits, 0, sizeof(prof_waits));
	prof_dropped = 0;
}

static void *
profile_thread(void *unused)
{
	(void)unused;
	pthread_setname_np("b2l.profile");
	sleep(20);                      /* past Core Animation's start */
	Dl_info lib;
	if (dladdr((void *)&malloc, &lib)) prof_malloc_base = lib.dli_fbase;
	if (dladdr((void *)&memset, &lib)) prof_platform_base = lib.dli_fbase;
	if (dladdr((void *)&snprintf, &lib)) prof_c_base = lib.dli_fbase;
	for (;;) {
		thread_act_t threads[PROF_THREADS];
		int kinds[PROF_THREADS];
		unsigned count = prof_find_threads(threads, kinds);
		unsigned samples = 0, running = 0, per_kind[2] = { 0, 0 }, quiet = 0;
		uint64_t until = time(NULL) + PROF_PERIOD_S;
		while ((uint64_t)time(NULL) < until) {
			unsigned ran = 0;
			for (unsigned i = 0; i < count; i++) {
				uint64_t pc;
				int is_running;
				if (!prof_sample(threads[i], &pc, &is_running)) {
					continue;
				}
				samples++;
				if (is_running) {
					running++;
					ran++;
					per_kind[kinds[i]]++;
					prof_add(pc);
					Dl_info where;
					if (prof_malloc_base != NULL && dladdr((void *)(uintptr_t)pc, &where) &&
					    (where.dli_fbase == prof_malloc_base || where.dli_fbase == prof_platform_base)) {
						prof_walk(threads[i]);
					}
				} else {
					prof_wait(pc);
				}
			}
			/*
			 * Boot 62: sampling 200 times a second kept the CPUs awake in
			 * standby too (52 % of the battery overnight). After a second
			 * without a running render thread (display off, nothing drawn)
			 * it looks once a second until they run again.
			 */
			quiet = ran ? 0 : quiet + 1;
			usleep(quiet >= PROF_HZ ? 1000000 : 1000000 / PROF_HZ);
		}
		for (unsigned i = 0; i < count; i++) {
			mach_port_deallocate(mach_task_self(), threads[i]);
		}
		if (count != 0 && running != 0) {
			prof_report(samples, running, per_kind, count);
		} else {
			memset(prof_slots, 0, sizeof(prof_slots));      /* idle: nothing worth a log line */
			memset(prof_callers, 0, sizeof(prof_callers));
			memset(prof_chains, 0, sizeof(prof_chains));
			prof_alloc_samples = 0;
			memset(prof_waits, 0, sizeof(prof_waits));
			prof_dropped = 0;
		}
	}
	return NULL;
}

static void *
start_thread(void *unused)
{
	(void)unused;
	for (int attempt = 0; attempt < 120 && !try_open_connection(); attempt++) {
		sleep(1);
	}
	if (connection == MACH_PORT_NULL) {
		return NULL;
	}
	log_line("library running in pid %d uid %d", getpid(), (int)getuid());
	log_line("gles: %s", gles_install_note);
	log_line("gles: GPU paths: %s", gles_paths_note);
	if (B2L_PROFILE) {
		pthread_t profiler;
		pthread_attr_t attributes;
		pthread_attr_init(&attributes);
		pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
		pthread_create(&profiler, &attributes, profile_thread, NULL);
		pthread_attr_destroy(&attributes);
	}
	keyboard_dictation_languages();
	keyboard_dictation_off();
	location_client();
	/* S10: only the GPU client the kernel's screen copy needs (B2LMali runs
	 * its runtime while a client is open); Core Animation stays untouched. */
	uint64_t info[3] = { 0, 0, 0 };
	uint32_t count = 3;
	kern_return_t kr = IOConnectCallMethod(connection, kB2LMaliInfo, NULL, 0, NULL, 0, info, &count, NULL, NULL);
	log_line("GPU client open for the kernel's screen copy (kr=0x%x); Core Animation %s", kr,
	    gles_hooked ? "renderer patched for GLES" : "not hooked");
	if (gles_hooked) {
		/* Mesa runs in this process for Core Animation: no second screen
		 * for the probe, no BO test beside it. */
		log_line("gles: BO test and Mesa probe skipped (GLES asked %d, active %d)", gles_asked, gles_active);
		return NULL;
	}
	bo_selftest();          /* beside the open drawing client, as Mesa will be */
	mesa_probe();
	return NULL;
}

__attribute__((constructor)) static void
b2l_gpu_start(void)
{
	pthread_t thread;
	pthread_attr_t attributes;

	/* The Metal M1 test's child: ask Metal for its device, log, exit
	 * (mtl_test_thread). */
	if (getenv("B2L_MTL_TEST") != NULL) {
		mtl_test_child();
	}
	/* The Metal M0 sweep's child: compile, log, exit (mtl_sweep_thread). */
	const char *sweep = getenv("B2L_MTL_SWEEP");
	if (sweep != NULL) {
		mtl_sweep_child(sweep);
	}
	install_gles_hook();
	pthread_attr_init(&attributes);
	pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
	pthread_create(&thread, &attributes, start_thread, NULL);
	pthread_attr_destroy(&attributes);
	mtl_sweep_start();
	mtl_test_start();
}

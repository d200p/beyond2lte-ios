/*
 * SPDX-License-Identifier: MIT-0
 *
 * S10 port, round 148: whether iOS is given the ultra-wide and the telephoto, and what takes them away again.
 *
 * The kernel says which sensors it offers (the sysctl kern.b2l_camera_lenses, a bit a sensor: 1 the wide, 2 the front, 3 the
 * ultra-wide, 4 the telephoto; b2l_camera_lenses= on the boot line chooses them, 6 for the two of the rounds before). iOS
 * never had more than two cameras on this phone, and a third may bring cameracaptured down where nobody has looked. So each
 * try is written down first, in cameracaptured's own temporary folder, and taken back once it went well: the start of a
 * cameracaptured that offers more than two (after START_LASTS seconds), and each lens's stream (with its first pictures or
 * a stop in good order). MOST tries that never came to that, with the same kernel, and what was tried is not offered any
 * more; the wide camera and the front one are not touched by any of this.
 */
#include <dispatch/dispatch.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/sysctl.h>
#include <unistd.h>
#include "camera_lenses.h"

void hakios_camera_say(const char *format, ...) __attribute__((format(printf, 1, 2)));    /* camera_say.c */
#define say hakios_camera_say

#define SENSORS         5
#define EXTRA           (1u << 3 | 1u << 4)     /* the ultra-wide and the telephoto */
#define MOST            HAKIOS_CAMERA_TRIES
#define START_LASTS     20

static pthread_mutex_t lenses_lock = PTHREAD_MUTEX_INITIALIZER;
static bool decided;
static uint32_t given, trying;          /* a bit a sensor */
static uint32_t refused;                /* and of what is not to be offered again, though it goes */

/* which kernel this is: another one has its own tries */
static uint32_t
kernel_is(void)
{
	char version[512] = "";
	size_t n = sizeof(version) - 1;
	uint32_t h = 2166136261u;

	(void)sysctlbyname("kern.version", version, &n, NULL, 0);
	for (const char *p = version; *p != '\0'; p++) {
		h = (h ^ (uint8_t)*p) * 16777619u;
	}
	return h;
}

static bool
mark_path(uint32_t which, char *path, size_t size)
{
	size_t n = confstr(_CS_DARWIN_USER_TEMP_DIR, path, size), used;

	if (n == 0 || n > size - 24) {
		return false;
	}
	used = strlen(path);
	snprintf(path + used, size - used, "/b2l-lens-%u", which);
	return true;
}

/* a mark: the kernel, a space, how many tries (a digit) */
static unsigned
mark_read(uint32_t which)
{
	char path[PATH_MAX], text[32] = "", own[16];
	const int n = snprintf(own, sizeof(own), "%08x ", kernel_is());
	unsigned count = 0;
	int fd = mark_path(which, path, sizeof(path)) ? open(path, O_RDONLY) : -1;

	if (fd < 0) {
		return 0;
	}
	if (read(fd, text, sizeof(text) - 1) > n && strncmp(text, own, (size_t)n) == 0 && text[n] >= '0' && text[n] <= '9') {
		count = (unsigned)(text[n] - '0');
	}
	close(fd);
	return count;
}

static void
mark_write(uint32_t which, unsigned count)
{
	char path[PATH_MAX], text[32];
	int fd, n = snprintf(text, sizeof(text), "%08x %u\n", kernel_is(), count > 9 ? 9 : count);

	if (!mark_path(which, path, sizeof(path))) {
		return;
	}
	if (count == 0) {
		(void)unlink(path);
		return;
	}
	fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd >= 0) {
		(void)!write(fd, text, (size_t)n);
		(void)fsync(fd);                /* (what comes next may take the phone down too) */
		close(fd);
	}
}

static void
start_lasted(void *context)
{
	(void)context;
	pthread_mutex_lock(&lenses_lock);
	mark_write(0, 0);
	pthread_mutex_unlock(&lenses_lock);
}

bool
hakios_camera_lens(uint32_t sensor)
{
	bool is;

	pthread_mutex_lock(&lenses_lock);
	if (!decided) {
		uint32_t offered = 0;
		size_t n = sizeof(offered);
		unsigned before = mark_read(0);

		decided = true;
		if (sysctlbyname("kern.b2l_camera_lenses", &offered, &n, NULL, 0) != 0 || n != sizeof(offered)) {
			offered = 0;
		}
		offered &= EXTRA;
		if (offered != 0 && before >= MOST) {
			say("B2L lenses: %u starts of cameracaptured with more than two cameras did not last: two again", before);
			offered = 0;
		}
		for (uint32_t i = 3; i < SENSORS; i++) {
			const unsigned tries = (offered >> i & 1) != 0 ? mark_read(i) : 0;

			if (tries >= MOST) {
				say("B2L lenses: camera %u was started %u times and never got to a picture: not offered", i, tries);
				offered &= ~(1u << i);
			}
		}
		given = offered;
		if (offered != 0) {
			mark_write(0, before + 1);
			dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW, (int64_t)START_LASTS * NSEC_PER_SEC),
			    dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0), NULL, start_lasted);
		}
		say("B2L lenses: iOS has the wide camera, the front one%s%s", (offered >> 3 & 1) != 0 ? ", the ultra-wide" : "",
		    (offered >> 4 & 1) != 0 ? ", the telephoto" : "");
	}
	is = sensor < SENSORS && (given >> sensor & 1) != 0;
	pthread_mutex_unlock(&lenses_lock);
	return is;
}

unsigned
hakios_camera_tries(uint32_t which)
{
	pthread_mutex_lock(&lenses_lock);
	const unsigned tries = mark_read(which);
	pthread_mutex_unlock(&lenses_lock);
	return tries;
}

void
hakios_camera_try(uint32_t which, bool begins)
{
	pthread_mutex_lock(&lenses_lock);
	if (which < 32 && (refused >> which & 1) == 0 && begins != ((trying >> which & 1) != 0)) {
		trying ^= 1u << which;
		mark_write(which, begins ? mark_read(which) + 1 : 0);
	}
	pthread_mutex_unlock(&lenses_lock);
}

void
hakios_camera_refused(uint32_t which)
{
	pthread_mutex_lock(&lenses_lock);
	if (which < 32) {
		refused |= 1u << which;
		mark_write(which, MOST);
	}
	pthread_mutex_unlock(&lenses_lock);
}

void
hakios_camera_lens_try(uint32_t sensor, bool begins)
{
	if (sensor < SENSORS && (EXTRA >> sensor & 1) != 0) {
		hakios_camera_try(sensor, begins);
	}
}

/*
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * S10 port, round 154: "no performance management", for Settings' battery health.
 *
 * Settings (BatteryUsageUI, 24B156) shows the health of the battery only when it knows whether the phone is slowed down
 * because of an old battery. It asks three places, in this order: the peak power manager (CPMS: the service ApplePPM of
 * the iPhone 16 Pro Max this phone says it is, a chip the S10 does not have), the state of the notification below, and the
 * last state PerfPowerServices saw there. On boot 164 all three said 0, "unknown", which Settings writes as "Unknown
 * current state": the capacity, the cycles and the state of the battery were there, and a wheel turned in their place.
 *
 * On the iPhones without that manager thermalmonitord publishes the state: 1 slowed down, 2 not slowed down, 3 the user
 * said no. It does so only where its table for the model says usesAgingController, and this model's does not. Here it is
 * always 2, and that is so: nothing in this kernel or in what runs on it slows the processor because of the battery's age
 * (the frequencies are the same for a new and for an old one).
 *
 * notifyd keeps a name's state for as long as somebody is registered for it: backboardd is, until it ends, and says it again
 * when it starts again. Part of the library that goes into backboardd (b2l-gpu.c, scripts/build-gpu-library.py).
 */
#include <notify.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "b2l-peak.h"

#define NAME            "com.apple.thermalmonitor.ageAwareMitigationState"
#define NOT_SLOWED_DOWN 2
#define PATH_ROOM       4096                    /* proc_pidpath() refuses a shorter one (b2l-orientation.c) */

extern int proc_pidpath(int pid, void *buffer, uint32_t size);
/* b2l-gpu.c: a line to the kernel's log, false while the library's connection to the kernel is not open yet */
bool b2l_gpu_log(const char *line) __attribute__((visibility("hidden")));

static void *
aging_thread(void *arg)
{
	char line[160];
	uint32_t status;
	uint64_t now = 0;
	int token;                                  /* never cancelled: the state goes with it */

	(void)arg;
	pthread_setname_np("b2l battery's age");
	status = notify_register_check(NAME, &token);
	if (status == NOTIFY_STATUS_OK) {
		status = notify_set_state(token, NOT_SLOWED_DOWN);
	}
	if (status == NOTIFY_STATUS_OK) {
		status = notify_post(NAME);
	}
	if (status == NOTIFY_STATUS_OK) {
		status = notify_get_state(token, &now);
	}
	snprintf(line, sizeof(line), "battery's age: the phone is not slowed down because of it: %s (status %u, state %llu)",
	    status == NOTIFY_STATUS_OK && now == NOT_SLOWED_DOWN ? "said to iOS" : "NOT SAID", (unsigned)status, (unsigned long long)now);
	for (int i = 0; i < 60 && !b2l_gpu_log(line); i++) {
		sleep(1);
	}
	status = b2l_peak_say();
	snprintf(line, sizeof(line), "battery's peak: its limit of %d mOhm %s (status %u, user %u)", B2L_PEAK_MILLIOHMS,
	    status == NOTIFY_STATUS_OK ? "said to powerd" : "is not for this program to say", (unsigned)status, (unsigned)getuid());
	b2l_gpu_log(line);
	return NULL;
}

__attribute__((constructor))
static void
aging_start(void)
{
	static char path[PATH_ROOM];
	pthread_t thread;

	/* only the real backboardd, as in b2l-orientation.c: the others of this library end by themselves, and the state with them */
	if (getenv("B2L_MTL_TEST") != NULL || getenv("B2L_MTL_SWEEP") != NULL ||
	    proc_pidpath(getpid(), path, sizeof(path)) <= 0 || strcmp(path, "/usr/libexec/backboardd") != 0) {
		return;
	}
	if (pthread_create(&thread, NULL, aging_thread, NULL) == 0) {
		pthread_detach(thread);
	}
}

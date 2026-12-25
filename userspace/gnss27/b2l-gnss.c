/*
 * SPDX-License-Identifier: MIT-0
 * The service after Scion-Project/scion-kernel's tools/ios27/gnss/scion-gnssd.c at 87eb1fbed (MIT-0); S10 port, 23
 * December 2026.
 *
 * b2l-gnss-<hash>.dylib: the stand-in for Apple's gpsd, the program locationd asks for satellite positions. The kernel
 * gives it to /usr/libexec/gpsd (bsd/kern/b2l_exec_devices.h). Apple's own looks for a receiver of Apple's, does not
 * find it, ends, and is started again every minute or so for as long as the phone is on. This one takes the program's
 * place before its main() and serves com.apple.gpsd the way locationd's older client speaks (gpsd_wire.h; that client is
 * chosen by the setting UseLegacyLibXpc of com.apple.locationd, which userspace/b2l-gpu.c sets):
 *   - without the receiver (b2l_gnss=0, or no software for it in the image) it says so, "not initialized", and does
 *     nothing at all: locationd works with Wi-Fi;
 *   - with it, the receiver runs from locationd's START to its STOP, and a position is sent when the receiver has one.
 * There is no other source of a position here: nothing made up, nothing from a file, no test mode.
 *
 * What it logs is steps and counts, never a position or a time of day: os_log (subsystem b2l-gnss), and the kernel's log
 * through the device while that is open. Idle it holds no timer and wakes for nothing.
 */
#include "gnss_receiver.h"
#include "gnss_service.h"

#include <dispatch/dispatch.h>
#include <mach/mach_time.h>
#include <os/log.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <xpc/xpc.h>

#define REST_S          60              /* no client for so long: the receiver put to rest, the device closed */
#define NOT_YET_S       10              /* the hub has not run for long enough: asked again */
#define STATE_ASKS      20              /* half a minute apart */
#define COUNTS_S        60
#define FAILURES_MOST   3               /* starts of the receiver that failed, one after the other: none is tried any more */

/* Not marked available on iOS in the SDK headers; present in libxpc (as in userspace/b2l-bluetool.c). */
extern xpc_connection_t b2l_xpc_mach_service(const char *, dispatch_queue_t, uint64_t)
    __asm__("_xpc_connection_create_mach_service");

static dispatch_queue_t q;              /* XPC and everything sent to locationd */
static xpc_connection_t client;
static dispatch_source_t alive;         /* a status every 5 s while somebody is connected: without it locationd takes us for dead */
static uint64_t started_ns;
static atomic_bool have;                /* a receiver that can be started */
static bool bare;                       /* the device without the receiver's software */
static dispatch_semaphore_t change;     /* wakes the receiver's thread */
static atomic_bool wanted;
static atomic_bool asked_for;           /* locationd wants to know of a receiver */
static atomic_uint starts;              /* START requests: a failure holds until the next one */
static atomic_int receiver;             /* enum gs_receiver, written by the receiver's thread */
static unsigned requests, not_read, positions;

static uint64_t
now_ns(void)
{
	static mach_timebase_info_data_t tb;

	if (tb.denom == 0) mach_timebase_info(&tb);
	return mach_continuous_time() * tb.numer / tb.denom;
}

static void
say(const char *line)
{
	static os_log_t log;

	if (log == NULL) log = os_log_create("b2l-gnss", "receiver");
	os_log(log, "%{public}s", line);
}

/* ---- to locationd (on q) ------------------------------------------------------------------------------------- */

static void
send(const char *key, struct gw_buf *w)
{
	if (client != NULL && !w->oom && w->n > 0) {
		xpc_object_t d = xpc_dictionary_create(NULL, NULL, 0);

		xpc_dictionary_set_data(d, key, w->b, w->n);
		xpc_connection_send_message(client, d);
		xpc_release(d);
	}
	gw_free(w);
}

static void
send_status(void)
{
	struct gw_buf w = { 0 };
	const uint64_t now = now_ns(), up = (now - started_ns) / 1000000;
	bool initialized, busy, active;

	gs_status((enum gs_receiver)atomic_load(&receiver), have, &initialized, &busy, &active);
	gw_status(&w, now, up, have ? up : 0, initialized, busy, active);
	send("gpsdIndication", &w);
}

static void
send_completed(uint32_t indication, uint32_t result)
{
	struct gw_buf w = { 0 };

	gw_completed(&w, indication, indication == GW_IND_START_COMPLETED ? GW_REQ_START : GW_REQ_STOP, now_ns(), result);
	send("gpsdIndication", &w);
}

static void
requested(const uint8_t *b, size_t n)
{
	struct gw_request r;
	struct gw_buf w = { 0 };
	struct gs_answer a;

	if (!gw_read_request(b, n, &r)) {
		if (not_read++ == 0) say("a request that is not one of locationd's older client: not answered");
		return;
	}
	a = gs_request(r.type, have, (enum gs_receiver)atomic_load(&receiver));
	if (requests++ < 40 || r.type == GW_REQ_START || r.type == GW_REQ_STOP) {
		char line[96];

		snprintf(line, sizeof(line), "locationd: %s (%u): %s", gw_request_name(r.type) != NULL ? gw_request_name(r.type) : "request", r.type,
		    a.result == GW_RESULT_SUCCESS ? "done" : "not done");
		say(line);
	}
	gw_response(&w, r.type, now_ns(), a.result);
	send("gpsdResponse", &w);
	if (a.status) send_status();
	if (a.completed != 0) send_completed(a.completed, GW_RESULT_SUCCESS);
	if (r.type == GW_REQ_BUILD_DEVICE || r.type == GW_REQ_START) atomic_store(&asked_for, true);
	if (a.want >= 0 || r.type == GW_REQ_BUILD_DEVICE) {
		if (a.want == 1) atomic_fetch_add(&starts, 1);
		if (a.want >= 0) atomic_store(&wanted, a.want == 1);
		dispatch_semaphore_signal(change);
	}
}

static void
client_gone(void)
{
	if (alive != NULL) {
		dispatch_source_cancel(alive);
		dispatch_release(alive);
		alive = NULL;
	}
	if (client != NULL) {
		xpc_release(client);
		client = NULL;
	}
	atomic_store(&wanted, false);
	dispatch_semaphore_signal(change);
}

static void
serve(void)
{
	xpc_connection_t l = b2l_xpc_mach_service("com.apple.gpsd", q, XPC_CONNECTION_MACH_SERVICE_LISTENER);

	xpc_connection_set_event_handler(l, ^(xpc_object_t peer) {
		if (xpc_get_type(peer) != XPC_TYPE_CONNECTION) return;
		if (client != NULL) {
			xpc_connection_cancel(client);
			client_gone();
		}
		client = (xpc_connection_t)xpc_retain(peer);
		say("locationd is connected");
		xpc_connection_set_target_queue((xpc_connection_t)peer, q);
		xpc_connection_set_event_handler((xpc_connection_t)peer, ^(xpc_object_t m) {
			if (xpc_get_type(m) == XPC_TYPE_DICTIONARY) {
				size_t n = 0;
				const void *b = xpc_dictionary_get_data(m, "gpsdRequest", &n);

				if (b != NULL && peer == client) requested(b, n);
			} else if (xpc_get_type(m) == XPC_TYPE_ERROR && peer == client) {
				say("locationd went away");
				client_gone();
			}
		});
		xpc_connection_resume((xpc_connection_t)peer);
		send_status();
		alive = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, q);
		dispatch_source_set_timer(alive, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC), 5 * NSEC_PER_SEC, NSEC_PER_SEC);
		dispatch_source_set_event_handler(alive, ^{ send_status(); });
		dispatch_resume(alive);
	});
	xpc_connection_resume(l);
}

/* ---- the receiver, on its own thread --------------------------------------------------------------------------- */

static void
note(enum gs_receiver rx)
{
	const enum gs_receiver was = (enum gs_receiver)atomic_exchange(&receiver, (int)rx);

	if (was == rx) return;
	dispatch_async(q, ^{
		if (rx == GS_SEARCHING && atomic_load(&wanted)) send_completed(GW_IND_START_COMPLETED, GW_RESULT_SUCCESS);
		if (rx == GS_FAILED) send_completed(GW_IND_START_COMPLETED, GW_RESULT_NONE);
		if (rx == GS_OFF && was != GS_FAILED) send_completed(GW_IND_STOP_COMPLETED, GW_RESULT_SUCCESS);
		send_status();
	});
}

static void
on_fix(const struct gw_fix *f)
{
	const struct gw_fix fix = *f;

	dispatch_async(q, ^{
		struct gw_buf w = { 0 };

		if (!atomic_load(&wanted) || client == NULL || !gw_pvtm(&w, &fix, now_ns())) {
			gw_free(&w);
			return;
		}
		if (positions++ == 0) say("the first position of the receiver's is sent");
		send("gpsdIndication", &w);
	});
}

static const struct gnss_sink sink = { .fix = on_fix, .say = say, .now_ns = now_ns };

static void *
receiver_thread(void *arg)
{
	unsigned failed_at = 0;         /* the START a failure belongs to */
	unsigned failures = 0;
	double counted = 0;
	uint64_t left_ns = 0;           /* when the last search ended; 0: the device is closed */
	unsigned state_asks = 0;        /* without the receiver's software: tries to ask the engine's state */

	(void)arg;
	for (;;) {
		const unsigned start = atomic_load(&starts);

		if (!atomic_load(&wanted) || !have || start == failed_at) {
			if (bare && state_asks < STATE_ASKS && atomic_load(&asked_for)) {
				if (gnss_ask_state() == 1 && ++state_asks < STATE_ASKS) {
					dispatch_semaphore_wait(change, dispatch_time(DISPATCH_TIME_NOW, 30 * NSEC_PER_SEC));
					continue;
				}
				state_asks = STATE_ASKS;
			}
			if (atomic_load(&receiver) == GS_SEARCHING || atomic_load(&receiver) == GS_STARTING) {
				gnss_stop();
				left_ns = now_ns();
				note(GS_OFF);
			}
			if (left_ns == 0) {
				dispatch_semaphore_wait(change, DISPATCH_TIME_FOREVER);
			} else if (now_ns() - left_ns >= REST_S * NSEC_PER_SEC) {
				gnss_off();
				left_ns = 0;
			} else {
				dispatch_semaphore_wait(change, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC));
			}
			continue;
		}
		if (atomic_load(&receiver) != GS_SEARCHING) {
			note(GS_STARTING);
			switch (gnss_start()) {
			case 0:
				counted = 0;
				failures = 0;
				note(GS_SEARCHING);
				break;
			case 1:
				dispatch_semaphore_wait(change, dispatch_time(DISPATCH_TIME_NOW, NOT_YET_S * NSEC_PER_SEC));
				break;
			default:
				failed_at = start;
				left_ns = 0;
				if (++failures >= FAILURES_MOST) {
					say("the receiver does not start: it is left alone until gpsd starts again");
					atomic_store(&have, false);
				}
				note(GS_FAILED);
				break;
			}
			continue;
		}
		if (gnss_poll(0.5) != 0) {
			failed_at = start;
			left_ns = 0;
			note(GS_FAILED);
			continue;
		}
		if ((counted += 0.5) >= COUNTS_S) {
			char line[240];

			counted = 0;
			(void)gnss_counts(line, sizeof(line));
			say(line);
		}
	}
	return NULL;
}

/*
 * Before anything of gpsd's own: the inserted library is the first whose constructors run. main() is never reached,
 * and nothing of Apple's code in this program is. The main thread has nothing more to do.
 */
__attribute__((constructor)) static void
take_over(void)
{
	pthread_t t;
	enum gnss_have what;

	if (strcmp(getprogname(), "gpsd") != 0) return;
	started_ns = now_ns();
	what = gnss_find(&sink);
	have = what == GNSS_WHOLE;
	bare = what == GNSS_BARE;
	say(have ? "in the place of gpsd: the receiver can be started" : bare ? "in the place of gpsd: the receiver's software is not in the image" :
	    "in the place of gpsd: no satellite receiver (b2l_gnss=0, or the sensors' hub does not run)");
	q = dispatch_queue_create("b2l.gnss", DISPATCH_QUEUE_SERIAL);
	change = dispatch_semaphore_create(0);
	if (pthread_create(&t, NULL, receiver_thread, NULL) != 0) have = bare = false;
	dispatch_sync(q, ^{ serve(); });
	for (;;) pause();
}

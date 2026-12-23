/*
 * SPDX-License-Identifier: MIT-0
 * After Scion-Project/scion-kernel's tools/ios27/gnss/gnss_bringup.h and receiver_s9.c at 87eb1fbed (MIT-0).
 * gnss_receiver: the satellite receiver in the sensor hub's chip as the stand-in for gpsd drives it, one thread. Its
 * bring-up is the pin of the antenna's amplifier, the hub's log to the phone (the on-chip engine's sentences come in
 * it), the stream, the ESW and the engine; a search is "disable_indoor" and "gnss_start".
 *
 * S10 port, changed: brought up when a program wants a position and put to rest a while after the last one; without the
 * ESW the engine is asked for its state once and nothing else; the MiniMe's radio table is left as it is.
 */
#ifndef GNSS_RECEIVER_H
#define GNSS_RECEIVER_H
#include "gpsd_wire.h"

#include <stddef.h>

struct gnss_sink {
	void (*fix)(const struct gw_fix *f);    /* a position the receiver itself reported */
	void (*say)(const char *line);          /* counts and steps, never a position */
	uint64_t (*now_ns)(void);               /* mach continuous time */
};

enum gnss_have {
	GNSS_NONE,              /* no device: b2l_gnss=1 is not given, or the hub does not run */
	GNSS_BARE,              /* the device, but no ESW in the image */
	GNSS_WHOLE,
};

enum gnss_have gnss_find(const struct gnss_sink *s);    /* touches nothing but the kernel */
int gnss_start(void);                   /* 0: it searches, 1: the hub cannot be asked yet, -1: it failed (closed) */
int gnss_poll(double seconds);          /* 0, or -1: the device failed (closed) */
void gnss_stop(void);                   /* the search ended; the receiver stays up */
void gnss_off(void);                    /* the receiver at rest, the device closed */
int gnss_ask_state(void);               /* for GNSS_BARE: the engine's state, for the log; 1: the hub cannot be asked yet */
int gnss_counts(char *line, size_t cap);        /* what is searched, seen and used */

#endif

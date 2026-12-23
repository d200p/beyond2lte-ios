/* SPDX-License-Identifier: BSD-2-Clause
 * S10 port: what the stand-in for gpsd answers locationd, plain C (tests/test_gnss_service.py). b2l-gnss.c has the
 * connection and the thread.
 *
 * locationd (24B156, read in its own code) does something with a success for three requests only: BUILD_DEVICE, START
 * (from then on it counts the receiver as on) and STOP. So a success is said when it is true and never otherwise: with
 * no receiver, START is "not done" and the status says "not initialized", and locationd goes on with Wi-Fi. Assistance
 * (time, position, files) is not used by this receiver's start and is said to be "not done" too.
 */
#ifndef GNSS_SERVICE_H
#define GNSS_SERVICE_H
#include "gpsd_wire.h"

enum gs_receiver { GS_OFF, GS_STARTING, GS_SEARCHING, GS_FAILED };

struct gs_answer {
	uint32_t result;                /* of the response */
	bool status;                    /* a status after it */
	int want;                       /* 1: the receiver is wanted, 0: not any more, -1: as before */
	uint32_t completed;             /* the indication sent at once: GW_IND_START_COMPLETED, _STOP_COMPLETED or 0 */
};

static inline struct gs_answer
gs_request(uint32_t type, bool have, enum gs_receiver rx)
{
	struct gs_answer a = { GW_RESULT_NONE, false, -1, 0 };

	switch (type) {
	case GW_REQ_BUILD_DEVICE:
		a.result = have ? GW_RESULT_SUCCESS : GW_RESULT_NONE;
		a.status = true;
		break;
	case GW_REQ_PING:
		a.result = GW_RESULT_SUCCESS;
		a.status = true;
		break;
	case GW_REQ_START:
		a.want = 1;             /* without the receiver's software too: it is then asked for its state, once */
		if (have) {
			a.result = GW_RESULT_SUCCESS;
			a.completed = rx == GS_SEARCHING ? GW_IND_START_COMPLETED : 0;
		}
		break;
	case GW_REQ_STOP:
		a.result = GW_RESULT_SUCCESS;
		a.want = 0;
		a.completed = rx == GS_SEARCHING || rx == GS_STARTING ? 0 : GW_IND_STOP_COMPLETED;
		break;
	case GW_REQ_EXIT:               /* nobody wants a position any more; the service stays, idle, and is there for the next */
	case GW_REQ_TERMINATION_IMMINENT:
		a.want = 0;
		a.result = GW_RESULT_SUCCESS;
		break;
	case GW_REQ_SET_PVTM_REPORT:
		a.result = have ? GW_RESULT_SUCCESS : GW_RESULT_NONE;
		break;
	case GW_REQ_CLEAR:              /* nothing is kept from one search to the next: it is as if done */
	case GW_REQ_RESET:
	case GW_REQ_DELETE_GNSS_DATA:
		a.result = GW_RESULT_SUCCESS;
		break;
	default:
		break;
	}
	return a;
}

/* the status locationd is told: a receiver that can be started, one being started, one that searches */
static inline void
gs_status(enum gs_receiver rx, bool have, bool *initialized, bool *busy, bool *active)
{
	*initialized = have && rx != GS_FAILED;
	*busy = have && rx == GS_STARTING;
	*active = have && rx == GS_SEARCHING;
}
#endif

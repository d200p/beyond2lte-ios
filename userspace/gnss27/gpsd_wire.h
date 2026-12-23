/*
 * SPDX-License-Identifier: MIT-0
 * From Scion-Project/scion-kernel, tools/ios27/gnss/gpsd_wire.h at 87eb1fbed (MIT-0).
 * S10 port: the answer for "cannot" (GW_RESULT_NONE).
 * gpsd_wire: the messages locationd (iOS 27, 24B156) exchanges with its GNSS service com.apple.gpsd when it uses the
 * legacy XPC client: protobuf-encoded bytes under the XPC dictionary keys "gpsdRequest" (to the service),
 * "gpsdResponse" and "gpsdIndication" (from it). Only what our provider needs: reading a request's head, and building
 * the response, the status, start/stop completion and a fix. Field numbers and enum values are written down, with how
 * they were read, in that tree's docs/ios27/GPSD-PROTOCOL.md. Plain C, no dependencies: the host test builds it as it is.
 */
#ifndef GPSD_WIRE_H
#define GPSD_WIRE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Request.type */
enum {
	GW_REQ_START = 1, GW_REQ_STOP = 2, GW_REQ_RESET = 3, GW_REQ_CLEAR = 4, GW_REQ_DELETE_GNSS_DATA = 5,
	GW_REQ_SET_PVTM_REPORT = 6, GW_REQ_SET_NMEA_HANDLER = 7, GW_REQ_INJECT_ASSISTANCE_POSITION = 8,
	GW_REQ_INJECT_ASSISTANCE_TIME = 9, GW_REQ_INJECT_ASSISTANCE_FILE = 10, GW_REQ_INJECT_RTI_FILE = 11,
	GW_REQ_SET_CONFIG_ENABLE_GNSS_CONSTELLATIONS = 25, GW_REQ_PING = 32, GW_REQ_BUILD_DEVICE = 34,
	GW_REQ_TERMINATION_IMMINENT = 35, GW_REQ_EXIT = 36,
};
/* Indication.type, and the Indication fields that carry each one's payload */
enum { GW_IND_PVTM = 1, GW_IND_STATUS = 2, GW_IND_STOP_COMPLETED = 20, GW_IND_START_COMPLETED = 22 };
/* S10 port: locationd takes 0 to 9, and anything but 1 as "not done" (read in 24B156's own code) */
enum { GW_RESULT_NONE = 0, GW_RESULT_SUCCESS = 1 };
/* proto.gnss.Reliability, GnssContent, EstimationTechnology (the values locationd accepts) */
enum { GW_REL_LOW = 25, GW_REL_MEDIUM = 50, GW_REL_HIGH = 75 };
enum { GW_CONTENT_2D = 4, GW_CONTENT_3D = 5 };
enum { GW_EST_FILTERED = 3 };

struct gw_buf { uint8_t *b; size_t n, cap; bool oom; };

void gw_free(struct gw_buf *w);

/* The head of a Request: its time (ns, mach continuous), transaction number and type. false: not a Request we can read */
struct gw_request { uint64_t time_ns; uint32_t transaction; uint32_t type; bool has_type; };
bool gw_read_request(const uint8_t *b, size_t n, struct gw_request *r);
const char *gw_request_name(uint32_t type);      /* NULL for a type this file does not name */

/* Response(request type, time, result) */
void gw_response(struct gw_buf *w, uint32_t type, uint64_t now_ns, uint32_t result);
/* Indication STATUS: uptimes in ms; initialized, busy, active (the receiver is running for locationd) */
void gw_status(struct gw_buf *w, uint64_t now_ns, uint64_t service_ms, uint64_t device_ms, bool initialized, bool busy,
    bool active);
/* Indication START_COMPLETED / STOP_COMPLETED for request `type`, with its result */
void gw_completed(struct gw_buf *w, uint32_t ind_type, uint32_t req_type, uint64_t now_ns, uint32_t result);

/* One position, velocity and time from the receiver */
struct gw_fix {
	uint64_t gps_time_ns;          /* GPS time: ns since 6 Jan 1980, leap seconds included */
	int32_t leap_seconds;          /* GPS - UTC */
	uint64_t received_ns;          /* when it was read, mach continuous time in ns */
	double lat, lon;               /* degrees, WGS84 */
	bool has_alt;
	double alt_wgs84, undulation;  /* m: height above the ellipsoid; geoid above the ellipsoid */
	double vacc;                   /* m, 1 sigma; used only with has_alt */
	double hacc_major, hacc_minor; /* m, 1 sigma */
	uint32_t reliability, content;
	bool has_speed;
	double speed, speed_acc;       /* m/s */
	bool has_course;
	double course, course_acc;     /* degrees from true north */
};
/* Indication PVTM with the fix; false (nothing built) when the fix is not one locationd should be given */
bool gw_pvtm(struct gw_buf *w, const struct gw_fix *f, uint64_t now_ns);
bool gw_fix_ok(const struct gw_fix *f);

#endif

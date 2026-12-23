/*
 * SPDX-License-Identifier: MIT-0
 * From Scion-Project/scion-kernel, tools/ios27/gnss/nmea_fix.h at 87eb1fbed (MIT-0).
 * S10 port: without its made-up epochs: this phone's locationd is never given a position nobody measured.
 * nmea_fix: the on-chip engine's NMEA (GGA, RMC, GSA; any talker) turned into one fix per epoch for the location
 * provider. It keeps the position in memory only and prints nothing: the caller hands it to locationd and logs counts.
 * An epoch closes on its RMC (the sentence with the date); a GGA and GSA of the same second are merged into it.
 */
#ifndef NMEA_FIX_H
#define NMEA_FIX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "gpsd_wire.h"

#define GPS_EPOCH_UNIX 315964800LL     /* 6 January 1980 00:00:00 UTC */

struct nf_epoch {
	int64_t unix_ms;               /* UTC, ms since 1970 */
	bool valid;                    /* RMC status A */
	double lat, lon;               /* degrees */
	int quality, sats_used;        /* GGA: 0 none, 1 GPS, 2 DGPS, ...; satellites used */
	int dim;                       /* GSA: 1 none, 2 2D, 3 3D; 0 not seen */
	double hdop, vdop;             /* 0: not given */
	bool has_alt;
	double alt_msl, geoid;         /* m */
	bool has_speed, has_course;
	double speed_mps, course;
};

struct nf_state {
	long gga_t, gsa_epoch_t;       /* hhmmss*100 of the last GGA; the GGA time the last GSA came with */
	struct nf_epoch gga;           /* what the GGA and GSA of gga_t said */
	unsigned sentences, bad, epochs, fixes;
};

void nf_reset(struct nf_state *s);
/* One sentence ("$..*hh", CR/LF optional). 1 when it closed an epoch (*out filled), 0 otherwise, -1 when it was refused
 * (checksum, syntax) */
int nf_feed(struct nf_state *s, const char *sentence, struct nf_epoch *out);
/* A closed epoch as a gw_fix; false when it holds no position to give (no fix, no satellites, no time) */
bool nf_to_fix(const struct nf_epoch *e, int leap_seconds, uint64_t received_ns, struct gw_fix *f);
/* Shared with the receivers that give no NMEA: days since 1970-01-01 of a Gregorian date, and what an HDOP is worth */
long long nf_days_from_civil(int y, int m, int d);
uint32_t nf_reliability(double hdop);

#endif

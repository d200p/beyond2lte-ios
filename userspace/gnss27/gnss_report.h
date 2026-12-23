/*
 * SPDX-License-Identifier: MIT-0
 * From Scion-Project/scion-kernel, tools/ios27/gnss/gnss_report.h at 87eb1fbed (MIT-0), unchanged but for a comment.
 * gnss_report.h: what the BCM4775's GNSS side says, reduced to counts that may be logged (plain C, no allocation; host
 * test tests/test_gnss_service.py). Two inputs:
 *   - the hub's log records (RPC 0x19 text, one record at a time): the measurement engine's search table
 *     ("GPS, det, det%, xcorr, xcorr%, attempts, validPR, validRR"), AGC, measured noise, the oscillator offset,
 *     engine state names; anything that may hold a position (Lat/Lon/LLA/Pos, NMEA) is ignored;
 *   - NMEA sentences from the on-chip engine (ONCHIP_NMEA): GGA (fix quality, satellites used, HDOP), GSA (2D/3D),
 *     GSV (satellites in view, the best C/N0), RMC (valid or not). Latitude, longitude, altitude, speed, course and
 *     the time of day are never parsed or kept: nothing in struct gr_state can say where the phone is.
 */
#ifndef GNSS_REPORT_H
#define GNSS_REPORT_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { GR_GPS, GR_GLO, GR_GAL, GR_BDS, GR_NCON };

struct gr_state {
	/* the search tables (one per measurement-engine unload or statistics print) */
	unsigned tables;
	unsigned det[GR_NCON], att[GR_NCON], valid_pr[GR_NCON];
	double agc_gps_db, noise_gps, noise_table;      /* last seen; 0 = none */
	bool have_agc, have_noise;
	/* NMEA */
	unsigned sentences, bad_checksum;
	unsigned gga, gga_fix;                           /* GGA seen; with quality > 0 */
	int fix_quality;                                 /* last GGA quality (0 none, 1 GPS, 2 DGPS, 6 estimated...) */
	int sats_used;                                   /* last GGA */
	double hdop;                                     /* last GGA, 0 = none */
	int fix_dim;                                     /* last GSA: 1 none, 2 2D, 3 3D; 0 none seen */
	int in_view[GR_NCON];                            /* last GSV total per system */
	int best_cn0;                                    /* best C/N0 (dB-Hz) in any GSV since the last reset; -1 none */
	unsigned rmc, rmc_valid;
	unsigned first_fix_sentence;                     /* the sentence number (1-based) of the first GGA with a fix; 0 none */
};

static inline void
gr_reset(struct gr_state *s)
{
	memset(s, 0, sizeof(*s));
	s->best_cn0 = -1;
}

/* NMEA "*hh" checksum: XOR of everything between '$' and '*' */
static inline bool
gr_nmea_checksum_ok(const char *s)
{
	unsigned x = 0, want;
	const char *p;
	char *end;

	if (s[0] != '$') return false;
	for (p = s + 1; *p && *p != '*'; p++) x ^= (unsigned char)*p;
	if (*p != '*' || !p[1] || !p[2]) return false;
	want = (unsigned)strtoul(p + 1, &end, 16);
	return end == p + 3 && (x & 0xff) == want;
}

/* field i (0 = the sentence id) of a sentence, into out; false when there is no such field */
static inline bool
gr_field(const char *s, int i, char *out, size_t max)
{
	size_t k = 0;

	for (; i > 0 && *s && *s != '*'; s++)
		if (*s == ',') i--;
	if (i > 0) return false;
	while (*s && *s != ',' && *s != '*' && k + 1 < max) out[k++] = *s++;
	out[k] = 0;
	return true;
}

static inline int
gr_talker(const char *s)        /* "$GPxxx" -> the system; GN (combined) counts as GPS for GSV-less sentences */
{
	if (strncmp(s, "$GP", 3) == 0 || strncmp(s, "$GN", 3) == 0) return GR_GPS;
	if (strncmp(s, "$GL", 3) == 0) return GR_GLO;
	if (strncmp(s, "$GA", 3) == 0) return GR_GAL;
	if (strncmp(s, "$GB", 3) == 0 || strncmp(s, "$BD", 3) == 0) return GR_BDS;
	return -1;
}

/* one NMEA sentence ("$GPGGA,...*hh", no line end needed); 1 taken, 0 not a sentence we count, -1 bad checksum */
static inline int
gr_nmea(struct gr_state *st, const char *s)
{
	char f[24], t[8];
	int sys = gr_talker(s);

	if (s[0] != '$' || strlen(s) < 7 || sys < 0) return 0;
	if (!gr_nmea_checksum_ok(s)) { st->bad_checksum++; return -1; }
	memcpy(t, s + 3, 3); t[3] = 0;
	st->sentences++;
	if (strcmp(t, "GGA") == 0) {
		st->gga++;
		st->fix_quality = gr_field(s, 6, f, sizeof(f)) && f[0] ? atoi(f) : 0;
		st->sats_used = gr_field(s, 7, f, sizeof(f)) && f[0] ? atoi(f) : 0;
		st->hdop = gr_field(s, 8, f, sizeof(f)) && f[0] ? atof(f) : 0;
		if (st->fix_quality > 0) {
			st->gga_fix++;
			if (st->first_fix_sentence == 0) st->first_fix_sentence = st->sentences;
		}
	} else if (strcmp(t, "GSA") == 0) {
		st->fix_dim = gr_field(s, 2, f, sizeof(f)) && f[0] ? atoi(f) : 0;
	} else if (strcmp(t, "GSV") == 0) {
		/* $GPGSV,msgs,msg,total,{prn,elev,az,cn0}x(1..4)*hh */
		if (gr_field(s, 3, f, sizeof(f)) && f[0]) st->in_view[sys] = atoi(f);
		for (int i = 7; i <= 19; i += 4)
			if (gr_field(s, i, f, sizeof(f)) && f[0]) {
				int c = atoi(f);
				if (c > st->best_cn0 && c < 100) st->best_cn0 = c;
			}
	} else if (strcmp(t, "RMC") == 0) {
		st->rmc++;
		if (gr_field(s, 2, f, sizeof(f)) && f[0] == 'A') st->rmc_valid++;
	} else {
		st->sentences--;
		return 0;
	}
	return 1;
}

/* true when a hub record may hold a position (never logged, never parsed) */
static inline bool
gr_text_private(const char *b)
{
	return strstr(b, "Lat") || strstr(b, "Lon") || strstr(b, "LLA") || strstr(b, "NMEA") || strstr(b, "$G") ||
	    strstr(b, "Pos") || strstr(b, "pos");
}

/* the counting of gr_text(), from the start of one record (also used on pieces of a chunk: gr_chunk()); a search-table
 * row is only taken at the start, AGC and noise anywhere in the record */
static inline int
gr_count(struct gr_state *st, const char *b)
{
	char name[8];
	int det, xc, att, vpr, vrr, c;
	double dp, xp;
	const char *m;

	if (sscanf(b, " %7[A-Z], %d, %lf, %d, %lf, %d, %d, %d", name, &det, &dp, &xc, &xp, &att, &vpr, &vrr) == 8) {
		c = strcmp(name, "GPS") == 0 ? GR_GPS : strcmp(name, "GLNS") == 0 ? GR_GLO :
		    strcmp(name, "GAL") == 0 ? GR_GAL : strcmp(name, "BDS") == 0 ? GR_BDS : -1;
		if (c < 0 || det < 0 || att < 0 || vpr < 0) return 0;
		st->det[c] += (unsigned)det;
		st->att[c] += (unsigned)att;
		st->valid_pr[c] += (unsigned)vpr;
		if (c == GR_GPS) st->tables++;
		return 1;
	}
	if ((m = strstr(b, "AGC report::")) != NULL && (m = strstr(m, "GPS_GAL AAGC ")) != NULL) {
		st->agc_gps_db = atof(m + 13);
		st->have_agc = true;
		return 1;
	}
	if ((m = strstr(b, "LogNoiseStats(GPS_GAL) Measured Noise(u:")) != NULL) {
		const char *tb = strstr(m, "Noise Table(u:");

		st->noise_gps = atof(m + 40);
		st->noise_table = tb ? atof(tb + 14) : 0;
		st->have_noise = true;
		return 1;
	}
	return 0;
}

/* one hub log record (the level tag already cut off); 1 counted, 0 not ours, -1 private (ignored) */
static inline int
gr_text(struct gr_state *st, const char *b)
{
	return gr_text_private(b) ? -1 : gr_count(st, b);
}

/*
 * one RPC 0x19 chunk of hub text, which holds several records (and pieces of records cut by the RPCs): each search-table
 * row, AGC report and noise line in it is counted once. Nothing of the chunk is kept. Returns the rows/lines counted.
 */
static inline int
gr_chunk(struct gr_state *st, const char *t)
{
	static const char *const names[] = { "GPS, ", "GLNS, ", "GAL, ", "BDS, " };
	static const char *const keys[] = { "AGC report::", "LogNoiseStats(GPS_GAL) Measured Noise(u:" };
	int n = 0;

	for (unsigned k = 0; k < sizeof(names) / sizeof(names[0]); k++)
		for (const char *m = t; (m = strstr(m, names[k])) != NULL; m += strlen(names[k]))
			if (m == t || m[-1] == ' ' || m[-1] == '.' || m[-1] == ':')
				n += gr_count(st, m) == 1;
	for (unsigned k = 0; k < sizeof(keys) / sizeof(keys[0]); k++)
		for (const char *m = t; (m = strstr(m, keys[k])) != NULL; m += strlen(keys[k]))
			n += gr_count(st, m) == 1;
	return n;
}

/* "ONCHIP_NMEA[0][$GPGGA,...*hh ..." -> the sentence after the last prefix, into out; false when none */
static inline bool
gr_onchip_sentence(const char *line, char *out, size_t max)
{
	const char *p = line, *m;
	size_t k = 0;

	while ((m = strstr(p, "ONCHIP_NMEA[")) != NULL) p = m + 12;
	if (p == line || (m = strchr(p, '$')) == NULL) return false;
	while (m[k] && m[k] != ' ' && m[k] != '\r' && m[k] != '\n' && k + 1 < max) { out[k] = m[k]; k++; }
	out[k] = 0;
	return k > 0;
}

/*
 * The stage reached, for the one-line verdict: 0 nothing heard, 1 engine searching (search tables, no detection),
 * 2 detections, 3 valid pseudoranges (satellites tracked), 4 satellites in NMEA view, 5 a fix.
 */
static inline int
gr_stage(const struct gr_state *s)
{
	unsigned d = 0, v = 0;
	int iv = 0;

	for (int c = 0; c < GR_NCON; c++) { d += s->det[c]; v += s->valid_pr[c]; iv += s->in_view[c]; }
	if (s->gga_fix > 0 || s->rmc_valid > 0) return 5;
	if (s->best_cn0 > 0 && iv > 0) return 4;
	if (v > 0) return 3;
	if (d > 0) return 2;
	if (s->tables > 0 || s->have_agc || s->sentences > 0) return 1;
	return 0;
}

#endif

/*
 * SPDX-License-Identifier: MIT-0
 * From Scion-Project/scion-kernel, tools/ios27/gnss/nmea_fix.c at 87eb1fbed (MIT-0), without its made-up epochs;
 * S10 port: a GGA that calls its position estimated, typed in or simulated (quality 6, 7, 8) is no position.
 * nmea_fix.c: see nmea_fix.h.
 */
#include "nmea_fix.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAXF 24
#define KNOT 0.514444
#define UERE 5.0                       /* m: a receiver's 1-sigma range error, to turn DOPs into metres */

void
nf_reset(struct nf_state *s)
{
	memset(s, 0, sizeof(*s));
	s->gga_t = s->gsa_epoch_t = -1;
}

static int
hex(int c)
{
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	return -1;
}

/* splits "$TTSSS,a,b*hh" into fields (f[0] = "TTSSS"); the checksum must be there and right */
static int
split(const char *in, char *buf, size_t cap, char **f)
{
	const char *star = strchr(in, '*');
	size_t len;
	unsigned sum = 0;
	int n = 0;

	if (in[0] != '$' || star == NULL || hex(star[1]) < 0 || hex(star[2]) < 0) return -1;
	len = (size_t)(star - in - 1);
	if (len + 1 > cap || len < 6) return -1;
	for (size_t i = 1; i <= len; i++) sum ^= (unsigned char)in[i];
	if (sum != (unsigned)(hex(star[1]) * 16 + hex(star[2]))) return -1;
	memcpy(buf, in + 1, len);
	buf[len] = 0;
	f[n++] = buf;
	for (char *c = buf; *c && n < MAXF; c++)
		if (*c == ',') { *c = 0; f[n++] = c + 1; }
	return n;
}

static bool
num(const char *s, double *v)
{
	char *e;

	if (s == NULL || *s == 0) return false;
	*v = strtod(s, &e);
	return *e == 0 && isfinite(*v);
}

/* ddmm.mmmm (or dddmm.mmmm) and a hemisphere letter -> signed degrees */
static bool
angle(const char *v, const char *h, double max, double *out)
{
	double x, d;

	if (!num(v, &x) || x < 0 || h == NULL || h[0] == 0 || h[1] != 0) return false;
	d = floor(x / 100);
	x = d + (x - d * 100) / 60;
	if (x - d >= 1 || x > max) return false;
	if (h[0] == 'S' || h[0] == 'W') x = -x;
	else if (h[0] != 'N' && h[0] != 'E') return false;
	*out = x;
	return true;
}

/* hhmmss[.ss] -> hhmmss*100 (centiseconds kept), -1 if it is not a time */
static long
hms(const char *s)
{
	double t;

	if (!num(s, &t) || t < 0 || t >= 240000) return -1;
	long c = lround(t * 100);
	if ((c / 100) % 100 >= 60 || (c / 10000) % 100 >= 60) return -1;
	return c;
}

long long
nf_days_from_civil(int y, int m, int d)
{
	y -= m <= 2;
	long long era = (y >= 0 ? y : y - 399) / 400;
	unsigned yoe = (unsigned)(y - era * 400);
	unsigned doy = (unsigned)((153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1);
	unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
	return era * 146097 + (long long)doe - 719468;
}

int
nf_feed(struct nf_state *s, const char *in, struct nf_epoch *out)
{
	char buf[128], *f[MAXF];
	int n = split(in, buf, sizeof(buf), f);
	const char *type;

	if (n < 0 || strlen(f[0]) != 5) { s->bad++; return -1; }
	s->sentences++;
	type = f[0] + 2;
	if (strcmp(type, "GGA") == 0) {
		long t = n >= 15 ? hms(f[1]) : -1;
		struct nf_epoch *g = &s->gga;
		double v;

		if (t < 0) { s->bad++; s->sentences--; return -1; }
		memset(g, 0, sizeof(*g));
		s->gga_t = t;
		g->quality = num(f[6], &v) ? (int)v : 0;
		g->sats_used = num(f[7], &v) ? (int)v : 0;
		if (num(f[8], &v) && v > 0) g->hdop = v;
		if (g->quality > 0 && !(angle(f[2], f[3], 90, &g->lat) && angle(f[4], f[5], 180, &g->lon))) g->quality = 0;
		if (g->quality > 0 && num(f[9], &g->alt_msl) && num(f[11], &g->geoid)) g->has_alt = true;
		return 0;
	}
	if (strcmp(type, "GSA") == 0) {
		double v;

		if (n < 18 || s->gga_t < 0) return 0;
		s->gsa_epoch_t = s->gga_t;
		s->gga.dim = num(f[2], &v) ? (int)v : 0;
		if (num(f[16], &v) && v > 0) s->gga.hdop = v;
		if (num(f[17], &v) && v > 0) s->gga.vdop = v;
		return 0;
	}
	if (strcmp(type, "RMC") == 0) {
		long t = n >= 10 ? hms(f[1]) : -1;
		double v, date;
		struct nf_epoch e;

		if (t < 0 || !num(f[9], &date) || date < 10100 || date > 311299) { s->bad++; s->sentences--; return -1; }
		memset(&e, 0, sizeof(e));
		if (t == s->gga_t) e = s->gga;
		if (s->gsa_epoch_t != t) e.dim = 0, e.vdop = 0;
		int dd = (int)date / 10000, mm = (int)date / 100 % 100, yy = (int)date % 100;
		if (dd < 1 || dd > 31 || mm < 1 || mm > 12) { s->bad++; s->sentences--; return -1; }
		long long days = nf_days_from_civil(2000 + yy, mm, dd);
		e.unix_ms = (days * 86400 + (t / 1000000) * 3600 + (t / 10000 % 100) * 60 + t / 100 % 100) * 1000 + t % 100 * 10;
		e.valid = f[2][0] == 'A' && f[2][1] == 0;
		if (e.valid && !(angle(f[3], f[4], 90, &e.lat) && angle(f[5], f[6], 180, &e.lon))) e.valid = false;
		if (!e.valid) e.has_alt = false;
		if (e.valid && num(f[7], &v) && v >= 0) { e.has_speed = true; e.speed_mps = v * KNOT; }
		if (e.valid && num(f[8], &v) && v >= 0 && v < 360) { e.has_course = true; e.course = v; }
		s->gga_t = s->gsa_epoch_t = -1;
		s->epochs++;
		if (e.valid) s->fixes++;
		*out = e;
		return 1;
	}
	return 0;
}

uint32_t
nf_reliability(double hdop)
{
	return hdop < 2 ? GW_REL_HIGH : hdop < 5 ? GW_REL_MEDIUM : GW_REL_LOW;
}

bool
nf_to_fix(const struct nf_epoch *e, int leap, uint64_t received_ns, struct gw_fix *f)
{
	double hdop = e->hdop > 0 ? e->hdop : 2.0;

	memset(f, 0, sizeof(*f));
	if (e->quality >= 6 && e->quality <= 8) return false;
	if (!e->valid || e->dim == 1 || e->unix_ms <= GPS_EPOCH_UNIX * 1000) return false;
	if (e->quality == 0 && e->sats_used == 0 && e->hdop <= 0) hdop = 10;   /* an RMC with no GGA behind it: wide */
	f->gps_time_ns = (uint64_t)(e->unix_ms - GPS_EPOCH_UNIX * 1000 + (int64_t)leap * 1000) * 1000000ULL;
	f->leap_seconds = leap;
	f->received_ns = received_ns;
	f->lat = e->lat;
	f->lon = e->lon;
	f->hacc_major = f->hacc_minor = hdop * UERE;
	f->has_alt = e->has_alt && e->dim != 2 && (e->dim == 3 || e->sats_used >= 4);
	if (f->has_alt) {
		f->alt_wgs84 = e->alt_msl + e->geoid;
		f->undulation = e->geoid;
		f->vacc = (e->vdop > 0 ? e->vdop : hdop * 1.5) * UERE;
	}
	f->content = f->has_alt ? GW_CONTENT_3D : GW_CONTENT_2D;
	f->reliability = nf_reliability(hdop);
	if (e->has_speed) {
		f->has_speed = true;
		f->speed = e->speed_mps;
		f->speed_acc = 0.5 + hdop * 0.2;
		if (e->has_course && e->speed_mps > 0.5) {
			f->has_course = true;
			f->course = e->course;
			f->course_acc = e->speed_mps > 1 ? 10.0 : 180.0;
		}
	}
	return gw_fix_ok(f);
}

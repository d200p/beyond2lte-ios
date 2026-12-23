/*
 * SPDX-License-Identifier: MIT-0
 * From Scion-Project/scion-kernel, tools/ios27/gnss/gpsd_wire.c at 87eb1fbed (MIT-0), unchanged.
 * gpsd_wire.c: see gpsd_wire.h. Protobuf's wire format (varints, 64-bit and 32-bit little-endian, length-delimited),
 * written here for the handful of messages the provider sends.
 */
#include "gpsd_wire.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

enum { WT_VARINT = 0, WT_64 = 1, WT_LEN = 2, WT_32 = 5 };

void
gw_free(struct gw_buf *w)
{
	free(w->b);
	memset(w, 0, sizeof(*w));
}

static void
raw(struct gw_buf *w, const void *d, size_t n)
{
	if (w->oom) return;
	if (w->n + n > w->cap) {
		size_t cap = (w->n + n) * 2 + 64;
		uint8_t *b = realloc(w->b, cap);

		if (b == NULL) { w->oom = true; return; }
		w->b = b;
		w->cap = cap;
	}
	memcpy(w->b + w->n, d, n);
	w->n += n;
}

static void
varint(struct gw_buf *w, uint64_t v)
{
	uint8_t c[10];
	int i = 0;

	do {
		c[i] = v & 0x7f;
		v >>= 7;
		if (v) c[i] |= 0x80;
		i++;
	} while (v);
	raw(w, c, (size_t)i);
}

static void key(struct gw_buf *w, int field, int type) { varint(w, (uint64_t)field << 3 | (unsigned)type); }
static void u64(struct gw_buf *w, int field, uint64_t v) { key(w, field, WT_VARINT); varint(w, v); }
static void i32(struct gw_buf *w, int field, int32_t v) { key(w, field, WT_VARINT); varint(w, (uint64_t)(int64_t)v); }

static void
f64(struct gw_buf *w, int field, double v)
{
	uint8_t b[8];
	uint64_t x;

	memcpy(&x, &v, 8);
	for (int i = 0; i < 8; i++) b[i] = (uint8_t)(x >> (8 * i));
	key(w, field, WT_64);
	raw(w, b, 8);
}

static void
f32(struct gw_buf *w, int field, float v)
{
	uint8_t b[4];
	uint32_t x;

	memcpy(&x, &v, 4);
	for (int i = 0; i < 4; i++) b[i] = (uint8_t)(x >> (8 * i));
	key(w, field, WT_32);
	raw(w, b, 4);
}

/* a sub-message: field, length, bytes; the sub-message's buffer is freed */
static void
msg(struct gw_buf *w, int field, struct gw_buf *m)
{
	if (m->oom) w->oom = true;
	key(w, field, WT_LEN);
	varint(w, m->n);
	raw(w, m->b, m->n);
	gw_free(m);
}

static bool
get_varint(const uint8_t *b, size_t n, size_t *i, uint64_t *v)
{
	uint64_t x = 0;

	for (int s = 0; s < 64; s += 7) {
		if (*i >= n) return false;
		uint8_t c = b[(*i)++];

		x |= (uint64_t)(c & 0x7f) << s;
		if (!(c & 0x80)) { *v = x; return true; }
	}
	return false;
}

bool
gw_read_request(const uint8_t *b, size_t n, struct gw_request *r)
{
	size_t i = 0;

	memset(r, 0, sizeof(*r));
	while (i < n) {
		uint64_t k, v;

		if (!get_varint(b, n, &i, &k) || (k >> 3) == 0) return false;
		switch (k & 7) {
		case WT_VARINT:
			if (!get_varint(b, n, &i, &v)) return false;
			if ((k >> 3) == 1) r->time_ns = v;
			else if ((k >> 3) == 2) r->transaction = (uint32_t)v;
			else if ((k >> 3) == 3) { r->type = (uint32_t)v; r->has_type = true; }
			break;
		case WT_64: if (n - i < 8) return false; i += 8; break;
		case WT_32: if (n - i < 4) return false; i += 4; break;
		case WT_LEN:
			if (!get_varint(b, n, &i, &v) || v > n - i) return false;
			i += (size_t)v;
			break;
		default: return false;
		}
	}
	return r->has_type;
}

const char *
gw_request_name(uint32_t t)
{
	switch (t) {
	case GW_REQ_START: return "START";
	case GW_REQ_STOP: return "STOP";
	case GW_REQ_RESET: return "RESET";
	case GW_REQ_CLEAR: return "CLEAR";
	case GW_REQ_DELETE_GNSS_DATA: return "DELETE_GNSS_DATA";
	case GW_REQ_SET_PVTM_REPORT: return "SET_PVTM_REPORT";
	case GW_REQ_SET_NMEA_HANDLER: return "SET_NMEA_HANDLER";
	case GW_REQ_INJECT_ASSISTANCE_POSITION: return "INJECT_ASSISTANCE_POSITION";
	case GW_REQ_INJECT_ASSISTANCE_TIME: return "INJECT_ASSISTANCE_TIME";
	case GW_REQ_INJECT_ASSISTANCE_FILE: return "INJECT_ASSISTANCE_FILE";
	case GW_REQ_INJECT_RTI_FILE: return "INJECT_RTI_FILE";
	case GW_REQ_SET_CONFIG_ENABLE_GNSS_CONSTELLATIONS: return "SET_CONFIG_ENABLE_GNSS_CONSTELLATIONS";
	case GW_REQ_PING: return "PING";
	case GW_REQ_BUILD_DEVICE: return "BUILD_DEVICE";
	case GW_REQ_TERMINATION_IMMINENT: return "TERMINATION_IMMINENT";
	case GW_REQ_EXIT: return "EXIT";
	default: return NULL;
	}
}

void
gw_response(struct gw_buf *w, uint32_t type, uint64_t now_ns, uint32_t result)
{
	u64(w, 1, type);
	u64(w, 2, now_ns);
	u64(w, 3, result);
}

void
gw_status(struct gw_buf *w, uint64_t now_ns, uint64_t service_ms, uint64_t device_ms, bool initialized, bool busy,
    bool active)
{
	struct gw_buf s = { 0 };

	u64(&s, 1, service_ms);
	u64(&s, 2, device_ms);
	u64(&s, 3, initialized);
	u64(&s, 4, busy);
	u64(&s, 5, active);
	u64(w, 1, GW_IND_STATUS);
	u64(w, 3, now_ns);
	msg(w, 9, &s);
}

void
gw_completed(struct gw_buf *w, uint32_t ind_type, uint32_t req_type, uint64_t now_ns, uint32_t result)
{
	u64(w, 1, ind_type);
	u64(w, 2, req_type);
	u64(w, 3, now_ns);
	u64(w, (int)ind_type, result);           /* stop_status is field 20, start_status field 22: the type's own number */
}

bool
gw_fix_ok(const struct gw_fix *f)
{
	if (!isfinite(f->lat) || !isfinite(f->lon) || fabs(f->lat) > 90 || fabs(f->lon) > 180) return false;
	if (fabs(f->lat) + fabs(f->lon) < 1e-6) return false;        /* 0,0: a receiver's placeholder, not a place */
	if (!(f->hacc_major > 0) || !(f->hacc_minor > 0) || !isfinite(f->hacc_major) || !isfinite(f->hacc_minor)) return false;
	if (f->has_alt && (!isfinite(f->alt_wgs84) || !isfinite(f->undulation) || !(f->vacc > 0) || !isfinite(f->vacc)))
		return false;
	if (f->gps_time_ns == 0) return false;
	return f->content == GW_CONTENT_2D || f->content == GW_CONTENT_3D;
}

bool
gw_pvtm(struct gw_buf *w, const struct gw_fix *f, uint64_t now_ns)
{
	struct gw_buf fix = { 0 }, t = { 0 }, pos = { 0 }, vel = { 0 };

	if (!gw_fix_ok(f)) return false;
	/* Time: GPS ns, its uncertainty (ns), valid, leap seconds, when received (mach continuous, ns and s), and that in s */
	u64(&t, 1, f->gps_time_ns);
	f32(&t, 2, 100.0f);
	u64(&t, 3, 1);
	i32(&t, 4, f->leap_seconds);
	u64(&t, 5, f->received_ns);
	f64(&t, 6, (double)f->received_ns / 1e9);
	f64(&t, 7, 0.001);
	/* Position: WGS84 latitude, longitude, ellipsoid height, undulation, vertical and horizontal 1-sigma, reliability */
	f64(&pos, 1, f->lat);
	f64(&pos, 2, f->lon);
	if (f->has_alt) {
		f64(&pos, 3, f->alt_wgs84);
		f64(&pos, 4, f->undulation);
		f64(&pos, 5, f->vacc);
	}
	f64(&pos, 6, f->hacc_major);
	f64(&pos, 7, f->hacc_minor);
	f64(&pos, 8, 0);
	u64(&pos, 10, f->reliability);
	u64(&pos, 12, f->content);
	if (f->has_speed) {
		f64(&vel, 1, f->speed);
		f64(&vel, 2, f->speed_acc);
		f64(&vel, 3, 0);
		f64(&vel, 4, 1.0);
		if (f->has_course) {
			f64(&vel, 5, f->course);
			f64(&vel, 6, f->course_acc);
		}
	}
	msg(&fix, 1, &t);
	msg(&fix, 2, &pos);
	if (vel.n) msg(&fix, 3, &vel);
	else gw_free(&vel);
	u64(&fix, 5, GW_EST_FILTERED);
	u64(w, 1, GW_IND_PVTM);
	u64(w, 3, now_ns);
	msg(w, 4, &fix);
	return !w->oom;
}

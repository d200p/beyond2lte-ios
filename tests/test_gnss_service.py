#!/usr/bin/env python3
"""The stand-in for gpsd (userspace/gnss27), without a phone:
- what it says to locationd, read back by a small protobuf reader of this file's own;
- what it answers when there is a receiver and when there is none: a success only when it is true;
- a position is made only of a receiver's own valid sentence, never of an estimated, typed in, simulated or empty one;
- the receiver's start against a made-up device and a made-up baseband (gnss_chip_model.h): each call is one the
  kernel's own rule lets through, every byte of the software arrives where it belongs, a damaged block is written
  again, each way of failing ends in bounded time with the device closed; without the software nothing is started."""
from pathlib import Path
import struct, subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
TEST = r'''
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "gnss_chip_model.h"
#define open t_open
#define close t_close
#define read t_read
#define write t_write
#define usleep t_usleep
#define clock_gettime t_clock_gettime
#include "gnss_chip.c"
#undef open
#undef close
#undef read
#undef write
#undef usleep
#undef clock_gettime
#include "gpsd_wire.c"
#undef key
#include "nmea_fix.c"
#include "gnss_receiver.c"
#include "gnss_service.h"

static struct gw_fix got[8];
static unsigned fixes, lines_said;
static char last_line[400];
static void on_fix(const struct gw_fix *f) { if (fixes < 8) got[fixes] = *f; fixes++; }
static void on_line(const char *l) { lines_said++; snprintf(last_line, sizeof last_line, "%s", l); }
static uint64_t t_now(void) { return (uint64_t)(m.now * 1e9); }
static const struct gnss_sink sink_ = { on_fix, on_line, t_now };

static void show(const char *what, struct gw_buf *w)
{
	assert(!w->oom);
	printf("%s ", what);
	for (size_t i = 0; i < w->n; i++) printf("%02x", w->b[i]);
	printf("\n");
	gw_free(w);
}

static const char *nmea_line(const char *body)
{
	static char s[200];
	unsigned x = 0;
	for (const char *c = body; *c; c++) x ^= (unsigned char)*c;
	snprintf(s, sizeof s, "$%s*%02X", body, x);
	return s;
}

static int epoch(const char *gga, const char *gsa, const char *rmc, struct gw_fix *f)
{
	struct nf_state s;
	struct nf_epoch e;
	nf_reset(&s);
	if (gga) assert(nf_feed(&s, nmea_line(gga), &e) == 0);
	if (gsa) assert(nf_feed(&s, nmea_line(gsa), &e) == 0);
	assert(nf_feed(&s, nmea_line(rmc), &e) == 1);
	return nf_to_fix(&e, 18, 5000000000ull, f);
}

#define GGA(q)  "GPGGA,120000.00,1030.0000,S,02015.0000,W," q ",07,1.2,100.0,M,30.0,M,,"
#define RMC(v)  "GPRMC,120000.00," v ",1030.0000,S,02015.0000,W,10.0,90.0,231226,,"

static void fresh(int kind)
{
	memset(&m, 0, sizeof m);
	m.kind = kind;
	m.state = 2;
	m.now = 1000;
	m.pieces = 3;
	fixes = lines_said = 0;
	last_line[0] = 0;
}

/* a line of the hub's log, as RPC 0x19 */
static void hub_says(const char *text)
{
	uint8_t d[400];
	size_t n = strlen(text);
	d[0] = (uint8_t)n; d[1] = (uint8_t)(n >> 8);
	memcpy(d + 2, text, n);
	if (m.log_on) m_record('R', 0, 0x19, d, (unsigned)n + 2);
}

int main(void)
{
	struct gw_buf w = { 0 };
	struct gw_request r;
	struct gw_fix f;

	/* 1. a request: time, transaction, type, an unknown field on the way; cut ones are refused */
	static const uint8_t ask[] = { 0x08, 0x96, 0x01, 0x10, 0x07, 0x2a, 0x02, 'h', 'i', 0x18, 0x22 };
	assert(gw_read_request(ask, sizeof ask, &r) && r.time_ns == 150 && r.transaction == 7 && r.type == GW_REQ_BUILD_DEVICE);
	for (size_t n = 0; n < sizeof ask; n++) { bool ok = gw_read_request(ask, n, &r); assert(!ok); }
	gw_response(&w, GW_REQ_START, 1234567890123ull, GW_RESULT_NONE); show("response", &w); w = (struct gw_buf){ 0 };
	gw_response(&w, GW_REQ_PING, 5, GW_RESULT_SUCCESS); show("done", &w); w = (struct gw_buf){ 0 };
	gw_status(&w, 99, 5000, 0, false, false, false); show("status-none", &w); w = (struct gw_buf){ 0 };
	gw_status(&w, 99, 5000, 5000, true, false, true); show("status-on", &w); w = (struct gw_buf){ 0 };
	gw_completed(&w, GW_IND_START_COMPLETED, GW_REQ_START, 7, GW_RESULT_SUCCESS); show("started", &w); w = (struct gw_buf){ 0 };

	/* 2. what is answered: without a receiver nothing is promised */
	for (uint32_t t = 0; t < 80; t++) {
		struct gs_answer a = gs_request(t, false, GS_OFF);
		if (t == GW_REQ_START || t == GW_REQ_BUILD_DEVICE || t == GW_REQ_SET_PVTM_REPORT || t == GW_REQ_INJECT_ASSISTANCE_TIME)
			assert(a.result == GW_RESULT_NONE && a.completed == 0);
		assert(gs_request(t, true, GS_STARTING).completed == 0);
		assert((a.want == 1) == (t == GW_REQ_START));
		assert((a.want == 0) == (t == GW_REQ_STOP || t == GW_REQ_EXIT || t == GW_REQ_TERMINATION_IMMINENT));
	}
	assert(gs_request(GW_REQ_START, true, GS_OFF).result == GW_RESULT_SUCCESS && gs_request(GW_REQ_START, true, GS_OFF).completed == 0);
	assert(gs_request(GW_REQ_START, true, GS_SEARCHING).completed == GW_IND_START_COMPLETED);
	assert(gs_request(GW_REQ_STOP, false, GS_OFF).completed == GW_IND_STOP_COMPLETED);
	assert(gs_request(GW_REQ_STOP, true, GS_SEARCHING).completed == 0);
	{ bool i, b, a;
	  for (int x = GS_OFF; x <= GS_FAILED; x++) { gs_status((enum gs_receiver)x, false, &i, &b, &a); assert(!i && !b && !a); }
	  gs_status(GS_SEARCHING, true, &i, &b, &a); assert(i && !b && a);
	  gs_status(GS_STARTING, true, &i, &b, &a); assert(i && b && !a);
	  gs_status(GS_FAILED, true, &i, &b, &a); assert(!i && !b && !a); }

	/* 3. sentences: a valid one becomes a position, with its own numbers; no other does */
	assert(epoch(GGA("1"), "GPGSA,A,3,01,02,03,04,05,06,07,,,,,,2.0,1.2,1.6", RMC("A"), &f));
	assert(fabs(f.lat + 10.5) < 1e-9 && fabs(f.lon + 20.25) < 1e-9 && f.has_alt && fabs(f.alt_wgs84 - 130) < 1e-9);
	assert(fabs(f.hacc_major - 6) < 1e-9 && fabs(f.vacc - 8) < 1e-9 && fabs(f.speed - 5.14444) < 1e-6 && fabs(f.course - 90) < 1e-9);
	assert(gw_pvtm(&w, &f, 6000000000ull)); show("position", &w); w = (struct gw_buf){ 0 };
	assert(!epoch(GGA("1"), NULL, RMC("V"), &f));                                   /* the receiver calls it void */
	assert(!epoch(GGA("6"), NULL, RMC("A"), &f) && !epoch(GGA("7"), NULL, RMC("A"), &f) && !epoch(GGA("8"), NULL, RMC("A"), &f));
	assert(!epoch(GGA("1"), "GPGSA,A,1,,,,,,,,,,,,,2.0,1.2,1.6", RMC("A"), &f));    /* no fix, says the GSA */
	assert(!epoch(NULL, NULL, "GPRMC,120000.00,V,,,,,,,231226,,", &f));             /* what the S9 gave under the sky */
	assert(!epoch(NULL, NULL, "GPRMC,120000.00,A,0000.0000,N,00000.0000,E,0,0,231226,,", &f));     /* 0, 0: a filler */
	f.lat = f.lon = 0; f.gps_time_ns = 1; f.content = GW_CONTENT_3D; f.hacc_major = f.hacc_minor = 5;
	assert(!gw_pvtm(&w, &f, 1) && w.n == 0);
	{ struct nf_state s; struct nf_epoch e; char bad[200];
	  nf_reset(&s); snprintf(bad, sizeof bad, "%s", nmea_line(RMC("A"))); bad[20] ^= 1;
	  assert(nf_feed(&s, bad, &e) == -1 && s.bad == 1 && s.fixes == 0); }

	/* 4. the receiver, whole */
	for (int i = 0; i < 3; i++) for (uint32_t k = 0; k < esw_len[i]; k++) esw[i][k] = (uint8_t)((k * 2654435761u + (unsigned)i * 77u) >> 23);
	fresh(M_HEALTHY);
	assert(gnss_find(&sink_) == GNSS_WHOLE && !m.open && !m.stream && m.resets == 0 && m.kinds == 0 && lines_said == 0);
	assert(gnss_start() == 0 && m.open && m.started && m.state == 5 && !m.bad);
	assert(m.pin && m.log_on && m.kinds == 4 && m.esw_ctrl == 1 && m.config == 1 && m.lna == 1 && m.resets == 2 && m.starts == 1);
	/* the third piece is written last, over the end of the first: the word that says the software is whole */
	assert(!memcmp(m.memory + esw_at[0], esw[0], 512) && !memcmp(m.memory + esw_at[0] + 524, esw[0] + 524, 4));
	for (int i = 1; i < 3; i++) assert(!memcmp(m.memory + esw_at[i], esw[i], esw_len[i]));
	assert(m.blocks == 1 + 26 + 1 && m.now < 1000 + 60);
	printf("start %d\n", (int)(m.now - 1000));
	hub_says("W ONCHIP_NMEA[0][$GPGGA,1200");                                 /* cut: refused */
	assert(gnss_poll(0.5) == 0 && fixes == 0);
	{ char t[300];
	  snprintf(t, sizeof t, "I ONCHIP_NMEA[0][%s]", nmea_line("GPRMC,120000.00,V,,,,,,,231226,,")); hub_says(t);
	  assert(gnss_poll(0.5) == 0 && fixes == 0);
	  int n = snprintf(t, sizeof t, "ONCHIP_NMEA[0][%s\r\n", nmea_line(GGA("1")));      /* two in one piece of the log */
	  snprintf(t + n, sizeof t - (size_t)n, "ONCHIP_NMEA[0][%s", nmea_line(RMC("A"))); hub_says(t);
	  assert(gnss_poll(0.5) == 0 && fixes == 1 && fabs(got[0].lat + 10.5) < 1e-9 && got[0].received_ns > 1000000000000ull); }
	/* nothing of the hub's text reached the log */
	for (unsigned i = 0; i < m.lines && i < 40; i++) assert(!strstr(m.said[i], "1030") && !strstr(m.said[i], "$G"));
	{ char c[300]; assert(gnss_counts(c, sizeof c) < 240 && !strstr(c, "1030")); printf("counts %s\n", c); }
	gnss_stop(); assert(!m.started && m.stops == 1 && m.open);
	assert(gnss_start() == 0 && m.started && m.starts == 2 && m.resets == 2);       /* up already: only the search */
	gnss_off(); assert(!m.open && m.state == 4 && !strcmp(last_line, "the receiver is at rest"));
	assert(gnss_start() == 0 && m.resets == 4 && m.starts == 3);                    /* and from the beginning again */
	gnss_off();

	/* 5. under a roof: the search is begun again every two minutes, for as long as it is wanted */
	fresh(M_HEALTHY); assert(gnss_find(&sink_) == GNSS_WHOLE && gnss_start() == 0);
	for (int i = 0; i < 520; i++) assert(gnss_poll(0.5) == 0);
	assert(m.starts == 3 && m.stops == 2 && m.started && fixes == 0);
	gnss_off();

	/* 6. a block that arrived damaged is written again; one that never arrives whole ends the start */
	fresh(M_HEALTHY); m.fail_blocks = 2; assert(gnss_find(&sink_) == GNSS_WHOLE && gnss_start() == 0 && m.blocks == 30);
	assert(!memcmp(m.memory + esw_at[1], esw[1], esw_len[1])); gnss_off();
	fresh(M_HEALTHY); m.fail_blocks = 1000; assert(gnss_find(&sink_) == GNSS_WHOLE && gnss_start() == -1 && m.blocks == 3 && !m.esw_runs && !m.open);
	assert(m.starts == 0 && strstr(last_line, "the baseband's software"));

	/* 7. the other ways to fail: each ends, soon, closed */
	fresh(M_NO_DEVICE); assert(gnss_find(&sink_) == GNSS_NONE && gnss_start() == -1 && lines_said == 0);
	fresh(M_NOT_YET); assert(gnss_find(&sink_) == GNSS_WHOLE);
	for (int i = 0; i < 5; i++) assert(gnss_start() == 1);
	assert(!m.pin && !m.stream && m.kinds == 0); gnss_off(); assert(!m.open && lines_said == 0);
	fresh(M_NO_ROM); assert(gnss_find(&sink_) == GNSS_WHOLE && gnss_start() == -1 && !m.open && m.blocks == 0 && m.now < 1000 + 60);
	fresh(M_SILENT_ENGINE); assert(gnss_find(&sink_) == GNSS_WHOLE && gnss_start() == -1 && !m.open && m.starts == 0 && m.now < 1000 + 90);
	fresh(M_FALLS); assert(gnss_find(&sink_) == GNSS_WHOLE && gnss_start() == 0 && gnss_poll(1) == 0 && gnss_poll(4) == -1 && !m.open);
	gnss_stop(); gnss_off();

	/* 8. no software in the image: the engine's state is asked for, and nothing else is */
	fresh(M_HEALTHY); m.pieces = 0; assert(gnss_find(&sink_) == GNSS_BARE);
	m.kind = M_NOT_YET; assert(gnss_ask_state() == 1 && !m.open && lines_said == 0); m.kind = M_HEALTHY;
	assert(gnss_ask_state() == 0);
	assert(!m.open && !m.stream && m.resets == 0 && m.kinds == 0 && !m.pin && m.state == 2 && strstr(last_line, "state 2"));
	assert(gnss_start() == -1 && m.resets == 0 && !m.pin && !m.open);
	puts("end");
	return 0;
}
'''


def fields(b):
    """a message's fields: [(number, value)], sub-messages left as bytes"""
    out, i = [], 0

    def varint():
        nonlocal i
        v = s = 0
        while True:
            c = b[i]
            i += 1
            v |= (c & 127) << s
            s += 7
            if not c & 128:
                return v
    while i < len(b):
        k = varint()
        if k & 7 == 0:
            v = varint()
        elif k & 7 == 1:
            v = struct.unpack_from("<d", b, i)[0]
            i += 8
        elif k & 7 == 5:
            v = struct.unpack_from("<f", b, i)[0]
            i += 4
        else:
            assert k & 7 == 2
            n = varint()
            v = b[i:i + n]
            assert len(v) == n
            i += n
        out.append((k >> 3, v))
    return out


with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    (tmp / "t.c").write_text(TEST, encoding="utf-8")
    subprocess.run(["cc", "-std=gnu11", "-O0", "-g", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "userspace/gnss27"),
                    "-I", str(ROOT / "tests"), "-I", str(ROOT / "xnu-overlay/bsd/dev/ssp"), str(tmp / "t.c"), "-o", str(tmp / "t"), "-lm"], check=True)
    out = subprocess.run([str(tmp / "t")], check=True, capture_output=True, text=True).stdout.splitlines()
assert out[-1] == "end"
build = (ROOT / "scripts/build-gpu-library.py").read_text(encoding="utf-8")
assert all(f"'{c.name}'" in build for c in (ROOT / "userspace/gnss27").glob("*.c"))
seed = (ROOT / "xnu-overlay/bsd/kern/b2l_userspace_seed.h").read_text(encoding="utf-8")
assert 'PE_parse_boot_argn("b2l_gnss_ios"' in seed and seed.count("b2l_gnss_is_ready") == 2
told = {line.split()[0]: line.split(None, 1)[1] for line in out if " " in line}
one = {k: dict(fields(bytes.fromhex(v))) for k, v in told.items() if k not in ("start", "counts")}
assert one["response"] == {1: 1, 2: 1234567890123, 3: 0} and one["done"] == {1: 32, 2: 5, 3: 1}
assert one["status-none"][1] == 2 and one["status-none"][3] == 99 and dict(fields(one["status-none"][9])) == {1: 5000, 2: 0, 3: 0, 4: 0, 5: 0}
assert dict(fields(one["status-on"][9])) == {1: 5000, 2: 5000, 3: 1, 4: 0, 5: 1}
assert one["started"] == {1: 22, 2: 1, 3: 7, 22: 1}
position = one["position"]
fix = dict(fields(position[4]))
when, place, speed = (dict(fields(fix[n])) for n in (1, 2, 3))
assert position[1] == 1 and position[3] == 6000000000 and fix[5] == 3
# 23 December 2026, 12:00:00 UTC, as GPS time: 18 s more, since 6 January 1980
assert when[1] == (1798027200 - 315964800 + 18) * 10**9 and when[3] == 1 and when[4] == 18 and when[5] == 5000000000
assert abs(place[1] + 10.5) < 1e-9 and abs(place[2] + 20.25) < 1e-9 and place[3] == 130 and place[4] == 30
assert abs(place[5] - 8) < 1e-9 and abs(place[6] - 6) < 1e-9 and place[10] == 75 and place[12] == 5 and abs(speed[5] - 90) < 1e-9
print(f"the stand-in for gpsd: words, answers, sentences, and a receiver started in {told['start']} s of made-up time: PASS")

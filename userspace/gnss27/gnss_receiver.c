/*
 * SPDX-License-Identifier: MIT-0
 * gnss_receiver.c: see gnss_receiver.h.
 */
#include "gnss_receiver.h"
#include "gnss_chip.h"
#include "gnss_report.h"
#include "nmea_fix.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#define LEAP_SECONDS    18              /* GPS - UTC, since 1 January 2017 */
#define NOTHING_S       120.0           /* no satellite tracked for so long: the search again (the engine then says what it saw) */

static const struct gnss_sink *sink;
static struct gr_state report;
static struct nf_state nmea;
static bool is_open, powered, searching;
static double searched_s;

static void
sentence(const char *s)
{
	struct nf_epoch e;
	struct gw_fix f;

	(void)gr_nmea(&report, s);
	if (nf_feed(&nmea, s, &e) == 1 && nf_to_fix(&e, LEAP_SECONDS, sink->now_ns(), &f)) sink->fix(&f);
}

/* a piece of the hub's log: the engine's sentences in it ("ONCHIP_NMEA[0][$GPGGA,...*hh"), or its counts */
static void
on_text(const char *text, void *ctx)
{
	static const char mark[] = "ONCHIP_NMEA[";
	const char *p = strstr(text, mark), *next, *d;

	(void)ctx;
	if (p == NULL) (void)gr_chunk(&report, text);
	for (; p != NULL; p = next) {
		char s[200];
		size_t k = 0;

		next = strstr(p + sizeof(mark) - 1, mark);
		if ((d = strchr(p, '$')) == NULL || (next != NULL && d > next)) continue;
		for (; d[k] > ' ' && k + 1 < sizeof(s); k++) s[k] = d[k];
		s[k] = 0;
		sentence(s);
	}
}

static void
on_log(const char *line, void *ctx)
{
	(void)ctx;
	sink->say(line);
	gc_say(line);
}

static void
line(const char *text)
{
	on_log(text, NULL);
}

static int
opened(void)
{
	static const struct gc_events ev = { .text = on_text, .log = on_log };

	if (!is_open && gc_open(&ev) == 0) is_open = true;
	return is_open ? 0 : -1;
}

static int
failed(const char *step)
{
	char s[120];

	snprintf(s, sizeof(s), "the receiver's start failed: %s", step);
	line(s);
	gc_close();
	is_open = powered = searching = false;
	return -1;
}

enum gnss_have
gnss_find(const struct gnss_sink *s)
{
	int n;

	sink = s;
	nf_reset(&nmea);
	gr_reset(&report);
	if (opened() != 0) return GNSS_NONE;
	n = gc_pieces();
	gc_close();
	is_open = false;
	return n > 0 ? GNSS_WHOLE : GNSS_BARE;
}

static const char *
power_on(void)
{
	static const uint8_t pin_mux[2] = { 17, 1 }, stream_on[1] = { 1 };
	static const unsigned kinds[] = { 0x0e, 0x16, 0x4f, 0x97 };

	if (gc_pieces() <= 0) return "no software for the baseband";
	if (gc_rpc(0x34, pin_mux, sizeof(pin_mux)) != 0) return "the amplifier's pin";
	if (gc_pvt("enable_log_to_host_LOG_INFO_Overwrite") != 0) return "the hub's log";
	for (unsigned i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++) {
		if (gc_log_facility(kinds[i]) != 0) return "a kind of the hub's log";
		if (gc_poll(2) != 0) return "the device";        /* a few, 2 s apart */
	}
	if (gc_rpc(0x1c, stream_on, sizeof(stream_on)) != 0) return "the stream";
	if (gc_esw_load() != 0) return "the baseband's software";
	if (gc_engine_on() != 0) return "the engine";
	return NULL;
}

static int
search(void)
{
	if (gc_pvt("disable_indoor") != 0 || gc_poll(1) != 0 || gc_pvt("gnss_start") != 0) return -1;
	searched_s = 0;
	searching = true;
	return 0;
}

int
gnss_start(void)
{
	const char *step;

	if (opened() != 0) return -1;
	if (!powered) {
		switch (gc_ready()) {
		case 0: return 1;
		case 1: break;
		default: return failed("the hub does not answer");
		}
		if ((step = power_on()) != NULL) return failed(step);
		powered = true;
	}
	nf_reset(&nmea);
	gr_reset(&report);
	if (search() != 0) return failed("the search");
	line("searching for satellites");
	return 0;
}

int
gnss_poll(double seconds)
{
	if (gc_poll(seconds) != 0) return failed("the device while searching");
	searched_s += seconds;
	if (searching && gr_stage(&report) < 3 && searched_s >= NOTHING_S) {
		(void)gc_pvt("gnss_stop");
		if (gc_poll(5) != 0 || search() != 0) return failed("the search again");
	}
	return 0;
}

void
gnss_stop(void)
{
	if (!searching) return;
	searching = false;
	(void)gc_pvt("gnss_stop");
	(void)gc_poll(2);
}

void
gnss_off(void)
{
	if (!is_open) return;
	gnss_stop();
	if (powered) line(gc_engine_rest() == 0 ? "the receiver is at rest" : "the receiver does not say it is at rest");
	gc_close();
	is_open = powered = false;
}

int
gnss_ask_state(void)
{
	char s[120];
	int state, ready;

	if (opened() != 0) return 0;
	if ((ready = gc_ready()) == 1) {
		state = gc_state_asked();
		snprintf(s, sizeof(s), state < 0 ? "the engine does not say its state" : "the engine is in state %d; its software is not in the image", state);
		line(s);
	}
	gc_close();
	is_open = false;
	return ready == 0;
}

int
gnss_counts(char *text, size_t cap)
{
	const struct gr_state *r = &report;

	return snprintf(text, cap, "stage %d of 5: GPS %u/%u found, %u measured, GLONASS %u/%u, Galileo %u/%u; %u sentences (%u bad), %u epochs, "
	    "%u positions; %d satellites used, best %d dB", gr_stage(r), r->det[GR_GPS], r->att[GR_GPS], r->valid_pr[GR_GPS], r->det[GR_GLO],
	    r->att[GR_GLO], r->det[GR_GAL], r->att[GR_GAL], r->sentences, r->bad_checksum, nmea.epochs, nmea.fixes, r->sats_used, r->best_cn0);
}

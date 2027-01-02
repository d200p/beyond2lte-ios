/*
 * SPDX-License-Identifier: APSL-2.0
 *
 * S10 port, round 111 (b2l_wifi_diag=26): the station side of HakiOS's station boundary (b2l_hakios_sta.h), over
 * this port's own Wi-Fi driver, osfmk/arm64/b2l_wifi_diag.c.
 *
 * The driver's one kernel thread (the "radio") is the only code that touches the chip. The boundary's thread
 * (b2l_hakios_sta.c) calls the operations below one at a time; each that needs the chip leaves its request in a
 * one-slot mailbox and sleeps until the radio has done it. The radio takes requests between its own work: when
 * it is serving a network (mode 25's loop), a request ends the service first. A scan asked for while a network
 * is joined does not go through the mailbox: the radio makes it between two frames when it may (b2l_wifi_air.h,
 * air_scan below), and else what the last scan heard stands; the link stays either way.
 *
 * Darwin's side (wifid, Settings) talks Apple80211 to b2l_hakios_apple80211.c, which asks the boundary.
 *
 * Logged: counts and verdicts only. A network's name, address, passphrase or key never reaches the log.
 */
#include <kern/clock.h>
#include <kern/locks.h>
#include <kern/sched_prim.h>
#include <libkern/libkern.h>
#include <mach/mach_time.h>
#include <mach/mach_types.h>
#include <sys/errno.h>
#include <sys/systm.h>
#include "b2l_hakios_sta.h"
#include "b2l_wifi_scan_plan.h"
#include "b2l_wifi_signal.h"
#include "b2l_wifi_air.h"

/* What the driver calls (declared there too, with C's own types). */
int b2l_wifi_sta_start(const uint8_t address[6], const uint8_t *ssid, unsigned ssid_len, const uint8_t *pass,
    unsigned pass_len);
int b2l_wifi_sta_next(unsigned wait_ms, uint8_t ssid[32], unsigned *ssid_len, uint8_t pass[64], unsigned *pass_len,
    unsigned *flags);
int b2l_wifi_sta_pending(void);
void b2l_wifi_sta_done(int error);
void b2l_wifi_sta_heard_reset(void);
void b2l_wifi_sta_heard_add(const uint8_t bssid[6], const uint8_t *ssid, unsigned ssid_len, unsigned channel,
    int rssi, unsigned beacon, unsigned capability, const uint8_t *ies, unsigned ies_len);
void b2l_wifi_sta_joined(const uint8_t bssid[6], const uint8_t *ssid, unsigned ssid_len, unsigned channel, int rssi);
void b2l_wifi_sta_left(int error);
void b2l_wifi_sta_signal(int rssi, int noise, unsigned rate, unsigned sent, unsigned failed, unsigned heard_frames,
    const uint8_t *antennas, unsigned antennas_bytes);
void b2l_wifi_sta_country(const char country[2]);
extern char b2l_wifi_country[3];
/* round 134: a scan's channels and time, what came of them, and a join of ours that lets iOS go first */
unsigned b2l_wifi_sta_scan_plan(uint16_t *chanspecs, unsigned most, unsigned *dwell_ms);
int b2l_wifi_sta_scan_planned(unsigned chanspecs, int refused, unsigned networks);
int b2l_wifi_sta_gives_way(void);
unsigned b2l_wifi_sta_heard_on(const uint8_t *ssid, unsigned ssid_len, uint16_t *chanspecs, unsigned most);
void b2l_wifi_sta_gone(void);
/* a scan while a network is joined: asked, taken by the radio's service loop, begun, over */
int b2l_wifi_sta_air_wanted(void);
int b2l_wifi_sta_air_take(uint16_t *chanspecs, unsigned most, unsigned *dwell_ms, uint8_t ssid[32],
    unsigned *ssid_len, int *passive);
void b2l_wifi_sta_air_begun(void);
int b2l_wifi_sta_air_cut(void);
void b2l_wifi_sta_air_done(int what, unsigned networks);
/* the link is served no longer and is about to end; b2l_wifi_sta_left says that it has */
void b2l_wifi_sta_ending(void);
/* round 182: the trial of Apple's direct link (osfmk/arm64/b2l_wifi_cell.h), asked for on the USB console */
int b2l_wifi_sta_cell_wanted(void);
unsigned b2l_wifi_sta_cell_take(unsigned *channel, unsigned *seconds);
int b2l_wifi_sta_cell(unsigned what, unsigned channel, unsigned seconds);
/* b2l_net.c: how good the link is, for iOS's scheduler (b2l_wifi_signal_quality; 0: no link) */
void b2l_net_quality(int quality);

enum { STA_NONE, STA_SCAN, STA_JOIN, STA_LEAVE };
#define STA_PASSIVE     1u
extern void b2l_wake_pin_kick(unsigned pin);    /* iokit/Kernel/arm/B2LWakePins.h */
#define STA_OURS        2u      /* a join: the standing network asked for again by this file (round 134) */
#define HEARD_MOST      48u

static LCK_GRP_DECLARE(b2l_sta_lck_grp, "b2l-wifi-sta");
static LCK_MTX_DECLARE(b2l_sta_lock, &b2l_sta_lck_grp);

/* The mailbox: one request at a time (the boundary's thread asks one at a time). Under b2l_sta_lock. */
static struct {
	int kind, busy, done, error;
	uint8_t ssid[32], pass[64];
	unsigned ssid_len, pass_len, flags;
} box;
static int sta_pending;                         /* read by the radio's service loop without the lock */
static unsigned box_seq, taken_seq;             /* the request asked last; the one the radio took last */
static int cell_wanted;                         /* as sta_pending: the trial below waits for the radio */
static unsigned cell_channel, cell_seconds;
static int radio_given, radio_gone;             /* round 144: the radio's thread serves this file; it has ended */

/* What the station is doing and has joined. Under b2l_sta_lock. */
static enum hakios_sta_phase phase = HAKIOS_STA_OFF;
static int last_error, powered;
static int ending;                              /* joined still, but the radio serves the link no more */
static struct hakios_sta_bss joined;            /* bssid, name, frequency, signal; elements from the scan */
static struct hakios_sta_bss heard[HEARD_MOST];
static unsigned heard_count;
static struct hakios_sta_join standing;         /* the private record's network: joined whenever the radio comes on */
static unsigned asked[4], answered[4];
/* Round 115: that network was joined with that passphrase this boot; asks left after a loss or a failed one. */
static int standing_worked;
static unsigned rejoins_left = 5;
static uint64_t joined_at;
#define REJOINS_MOST    5u
#define JOINED_WELL_S   60u             /* a link that lasted this long gives the asks back */
/*
 * Round 134. Boot 134, the fourth try with a car: the phone had left home, the five asks above went one right after
 * the other (two scans of every channel each, about 5 s, the network not there), and the scan iOS wanted for
 * CarPlay waited 23 s of the 30 it has. Three things, so that what iOS asks for never waits long behind what this
 * file asks for by itself:
 *   - an ask of ours that ends with the network not heard is not followed by the next one at once: that one is
 *     owed, and made when the radio has had nothing to do for one wait of its thread (5 s). Any other join, a
 *     leave or power off: nothing is owed any more;
 *   - the radio is told which joins are such asks (STA_OURS), and between a join's two scans it asks whether
 *     somebody waits (b2l_wifi_sta_gives_way): then the second scan is left out and the join ends, not heard;
 *   - they are asked of the boundary as "again" (hakios_sta_ask_join_again): a scan that waits goes first.
 * And the scan itself: the channels iOS names and its time on each go to the radio (b2l_wifi_scan_plan.h), which
 * until now scanned every channel whatever was asked. Under b2l_sta_lock.
 */
static int rejoin_owed;
static uint16_t plan[B2L_SCAN_PLAN_MOST];
static unsigned plan_count, plan_dwell_ms;
static int plan_believed;                       /* a scan with a list has heard a network, this boot */
static unsigned plan_refusals;                  /* the firmware would not take a list: after two, no more lists */
static unsigned plans_made, plans_again, gave_way;
/*
 * A scan while a network is joined (b2l_wifi_air.h). at: whose turn it is, read by the radio's service loop without
 * the lock; cut: whoever asked wants it over. While `on` the list holds both what was heard before (since is the
 * moment it began) and what this scan hears. Under b2l_sta_lock.
 */
enum { AIR_NONE, AIR_ASKED, AIR_TAKEN, AIR_DONE };
static struct {
	int at, cut, taken, what, on, passive, whole;
	uint8_t ssid[32];
	unsigned ssid_len;
	uint64_t since;
} air;
static unsigned air_asked, air_made, air_not[B2L_AIR_GONE + 1];
#define AIR_WAIT_MS     100u
#define AIR_WAITS       120u            /* 12 s: longer than the radio's own limit for one (9.5 s) */

static int
is_standing(const struct hakios_sta_join *what)
{
	return standing.ssid_length != 0 && what->ssid_length == standing.ssid_length &&
	    !memcmp(what->ssid, standing.ssid, standing.ssid_length) &&
	    what->passphrase_length == standing.passphrase_length &&
	    !memcmp(what->passphrase, standing.passphrase, sizeof(standing.passphrase)) &&
	    !memcmp(what->pmk, standing.pmk, sizeof(standing.pmk));
}

static unsigned
channel_mhz(unsigned channel)
{
	if (channel >= 1 && channel <= 13) {
		return 2407 + 5 * channel;
	}
	if (channel == 14) {
		return 2484;
	}
	return 5000 + 5 * channel;
}

/* Leave a request for the radio and sleep until it is done: its errno, or ETIMEDOUT. */
static int
ask(int kind, const uint8_t *ssid, unsigned ssid_len, const uint8_t *pass, unsigned pass_len, unsigned flags,
    unsigned seconds)
{
	uint64_t deadline;
	int error;

	clock_interval_to_deadline(seconds, NSEC_PER_SEC, &deadline);
	lck_mtx_lock(&b2l_sta_lock);
	if (radio_gone) {
		lck_mtx_unlock(&b2l_sta_lock);
		return ENXIO;
	}
	box.kind = kind;
	box.busy = 1;
	box.done = 0;
	box.error = 0;
	box.flags = flags;
	box.ssid_len = ssid_len <= 32 ? ssid_len : 32;
	box.pass_len = pass_len <= 64 ? pass_len : 64;
	if (ssid != NULL) {
		memcpy(box.ssid, ssid, box.ssid_len);
	}
	if (pass != NULL) {
		memcpy(box.pass, pass, box.pass_len);
	}
	asked[kind]++;
	box_seq++;
	sta_pending = 1;
	thread_wakeup((event_t)&box.kind);
	b2l_wake_pin_kick(7);                   /* round 171: the radio's thread may sleep with its chip */
	while (!box.done) {
		if (lck_mtx_sleep_deadline(&b2l_sta_lock, LCK_SLEEP_DEFAULT, (event_t)&box.done, THREAD_UNINT, deadline) ==
		    THREAD_TIMED_OUT && !box.done) {
			break;
		}
	}
	error = box.done ? box.error : ETIMEDOUT;
	answered[kind] += box.done != 0;
	/* What a request carried leaves the box with it. */
	box.kind = STA_NONE;
	box.busy = 0;
	sta_pending = 0;
	bzero(box.ssid, sizeof(box.ssid));
	bzero(box.pass, sizeof(box.pass));
	lck_mtx_unlock(&b2l_sta_lock);
	return error;
}

/* ---- the operations the boundary calls (b2l_hakios_sta.c, its thread) -------------------------------------- */

static int
op_power(bool on)
{
	int error = 0;

	lck_mtx_lock(&b2l_sta_lock);
	const int was = phase;
	powered = on;
	if (!on) {
		rejoin_owed = 0;
	}
	lck_mtx_unlock(&b2l_sta_lock);
	if (!on && (was == HAKIOS_STA_JOINED || was == HAKIOS_STA_JOINING)) {
		error = ask(STA_LEAVE, NULL, 0, NULL, 0, 0, 10);
	}
	lck_mtx_lock(&b2l_sta_lock);
	if (!on) {
		phase = HAKIOS_STA_OFF;
	} else if (phase == HAKIOS_STA_OFF) {
		phase = HAKIOS_STA_IDLE;        /* (on while on: a network joined stays joined) */
	}
	lck_mtx_unlock(&b2l_sta_lock);
	printf("B2L WIFI STA: power %s asked: %d\n", on ? "on" : "off", error);
	return error;
}

/* The scan of air_scan is over, or nobody makes it any more: with b2l_sta_lock held. */
static void
air_over(int what)
{
	air.on = 0;
	air.what = what >= 0 && what <= B2L_AIR_GONE ? what : B2L_AIR_GONE;
	__atomic_store_n(&air.at, AIR_DONE, __ATOMIC_RELAXED);
	thread_wakeup((event_t)&air.at);
}

/*
 * A scan asked for while the link is served: left for the radio's loop, which makes it if it may and says what became
 * of it. Whatever that is, what has been heard so far stands, each network with the moment it was heard, so iOS is
 * never told that a network was there later than it was. A leave, another network or power off that comes meanwhile
 * does not wait for the end of it: one the radio has begun is called off, one it has not taken yet is taken back.
 *
 * Between the end of the service and b2l_wifi_sta_left the phase still says joined and no loop takes anything (up to
 * two seconds: the firmware leaves the network, its ring goes), while iOS has seen en0's link go down and may well ask
 * for a scan at that moment. b2l_wifi_sta_left ends such a one, and so does the look at the phase here, made with the
 * lock that changes it. 1: that happened, the link is gone and the radio has not scanned: an ordinary scan is due.
 */
static int
air_scan(const struct hakios_sta_scan *what)
{
	static unsigned said;
	int result, gone;
	unsigned networks = 0;

	lck_mtx_lock(&b2l_sta_lock);
	if (phase != HAKIOS_STA_JOINED) {
		lck_mtx_unlock(&b2l_sta_lock);
		return 1;
	}
	plan_count = plan_refusals < 2 && what->frequency_count <= 64 ?
	    b2l_wifi_scan_plan(what->frequencies, what->frequency_count, plan, B2L_SCAN_PLAN_MOST) : 0;
	plan_dwell_ms = b2l_wifi_scan_dwell(what->dwell_ms);
	air.ssid_len = what->ssid_length <= 32 ? what->ssid_length : 0;
	memcpy(air.ssid, what->ssid, air.ssid_len);
	air.passive = what->passive != 0;
	air.whole = plan_count == 0 && air.ssid_len == 0;
	air.cut = air.taken = 0;
	__atomic_store_n(&air.at, AIR_ASKED, __ATOMIC_RELAXED);
	air_asked++;
	for (unsigned i = 0; i < AIR_WAITS && air.at != AIR_DONE && !(air.cut && air.at == AIR_ASKED); i++) {
		uint64_t deadline;

		clock_interval_to_deadline(AIR_WAIT_MS, NSEC_PER_MSEC, &deadline);
		lck_mtx_sleep_deadline(&b2l_sta_lock, LCK_SLEEP_DEFAULT, (event_t)&air.at, THREAD_UNINT, deadline);
		if (air.at != AIR_DONE && !air.cut) {
			/* (the boundary has a lock of its own: never asked with this one held) */
			lck_mtx_unlock(&b2l_sta_lock);
			const int waits = hakios_sta_waiting_for_link();
			lck_mtx_lock(&b2l_sta_lock);
			air.cut = waits;
		}
	}
	const int finished = air.at == AIR_DONE;
	result = finished ? air.what : air.cut && air.at == AIR_ASKED ? B2L_AIR_CUT : B2L_AIR_REFUSED;
	gone = finished && result == B2L_AIR_GONE && !air.taken;
	/* (from here a take finds nothing, and the late end of one given up on is nobody's answer) */
	__atomic_store_n(&air.at, AIR_NONE, __ATOMIC_RELAXED);
	air.on = 0;
	plan_count = 0;
	bzero(air.ssid, sizeof(air.ssid));
	air_made += result == B2L_AIR_GO;
	air_not[result] += result != B2L_AIR_GO;
	networks = heard_count;
	const unsigned n = said++;
	lck_mtx_unlock(&b2l_sta_lock);
	if (n < 20 || n % 100 == 0) {
		printf("B2L WIFI STA: a scan asked while a network is joined: %s%s; %u networks in the list (so far %u asked, "
		    "%u made, %u too soon, %u with frames passing)\n", finished || result == B2L_AIR_CUT ? b2l_air_word(result) :
		    "no answer", gone ? " before it was begun" : "", networks, air_asked, air_made, air_not[B2L_AIR_SOON],
		    air_not[B2L_AIR_BUSY]);
	}
	return gone;
}

static int
op_scan(const struct hakios_sta_scan *what)
{
	lck_mtx_lock(&b2l_sta_lock);
	const int was = phase;
	if (was == HAKIOS_STA_JOINED) {
		/* The link is served: the radio's loop makes it between two frames, or what the last scan heard stands. */
		lck_mtx_unlock(&b2l_sta_lock);
		if (!air_scan(what) || hakios_sta_waiting_for_link()) {
			return 0;
		}
		lck_mtx_lock(&b2l_sta_lock);    /* (the link is gone, only this thread joins: a scan like any other now) */
	}
	phase = HAKIOS_STA_SCANNING;
	/* round 134: the channels iOS names and its time on each, for the radio (none: every channel) */
	plan_count = plan_refusals < 2 && what->frequency_count <= 64 ?
	    b2l_wifi_scan_plan(what->frequencies, what->frequency_count, plan, B2L_SCAN_PLAN_MOST) : 0;
	plan_dwell_ms = b2l_wifi_scan_dwell(what->dwell_ms);
	plans_made += plan_count != 0;
	lck_mtx_unlock(&b2l_sta_lock);
	int error = ask(STA_SCAN, what->ssid_length ? what->ssid : NULL, what->ssid_length, NULL, 0,
	    what->passive ? STA_PASSIVE : 0, 20);
	lck_mtx_lock(&b2l_sta_lock);
	if (phase == HAKIOS_STA_SCANNING) {
		phase = HAKIOS_STA_IDLE;
	}
	plan_count = 0;
	lck_mtx_unlock(&b2l_sta_lock);
	return error;
}

static void
op_heard(void (*each)(const struct hakios_sta_bss *bss, void *context), void *context)
{
	static struct hakios_sta_bss one;
	unsigned count;

	lck_mtx_lock(&b2l_sta_lock);
	count = heard_count;
	lck_mtx_unlock(&b2l_sta_lock);
	for (unsigned i = 0; i < count; i++) {
		lck_mtx_lock(&b2l_sta_lock);
		one = heard[i];
		if (phase == HAKIOS_STA_JOINED && !ending && !memcmp(one.bssid, joined.bssid, 6)) {
			/* (round 149: the network joined is heard all the time, whatever the last scan was: now, and as loud
			 * as the link says) */
			one.heard_ns = 0;
			one.rssi = joined.rssi;
		}
		lck_mtx_unlock(&b2l_sta_lock);
		each(&one, context);
	}
}

static int
op_join(const struct hakios_sta_join *what)
{
	static const char hex[] = "0123456789abcdef";
	uint8_t pass[64];
	unsigned pass_len = 0;
	int error;

	if (what->ssid_length == 0 || what->ssid_length > 32) {
		return EINVAL;
	}
	if (what->security == HAKIOS_STA_OPEN) {
		/* Round 171: a network of a hotel's, a station's or a bar's: no key at all, which is what the radio goes by. */
		bzero(pass, sizeof(pass));
	} else if (what->passphrase_length >= 8 && what->passphrase_length <= 63) {
		memcpy(pass, what->passphrase, what->passphrase_length);
		pass_len = what->passphrase_length;
	} else {
		/* The key itself: the driver takes 64 hex digits as the PMK. */
		for (unsigned i = 0; i < 32; i++) {
			pass[2 * i] = (uint8_t)hex[what->pmk[i] >> 4];
			pass[2 * i + 1] = (uint8_t)hex[what->pmk[i] & 15];
		}
		pass_len = 64;
	}
	lck_mtx_lock(&b2l_sta_lock);
	if (phase == HAKIOS_STA_JOINED && !ending && joined.ssid_length == what->ssid_length &&
	    !memcmp(joined.ssid, what->ssid, what->ssid_length)) {
		/* That network is the one joined (wifid powering on again asks for it once more): it stays. (Unless its link
		 * is about to end: "joined" would be said of a network that is gone a moment later; it is joined again.) */
		lck_mtx_unlock(&b2l_sta_lock);
		bzero(pass, sizeof(pass));
		return 0;
	}
	phase = HAKIOS_STA_JOINING;
	last_error = 0;
	rejoin_owed = 0;                /* (round 134: a join is under way, ours or somebody's) */
	lck_mtx_unlock(&b2l_sta_lock);
	error = ask(STA_JOIN, what->ssid, what->ssid_length, pass, pass_len,
	    is_standing(what) && standing_worked ? STA_OURS : 0, 60);
	bzero(pass, sizeof(pass));
	if (is_standing(what)) {
		if (error == 0) {
			standing_worked = 1;
		} else if (error == EAUTH && standing_worked) {
			error = ETIMEDOUT;      /* the passphrase is right: it joined before (boot 114: iOS was told it was wrong) */
		}
	}
	lck_mtx_lock(&b2l_sta_lock);
	if (error != 0) {
		phase = powered ? HAKIOS_STA_IDLE : HAKIOS_STA_OFF;
		last_error = error;
	}
	lck_mtx_unlock(&b2l_sta_lock);
	printf("B2L WIFI STA: join asked: %s (%d)\n", error == 0 ? "joined" : error == EAUTH ? "the passphrase was refused" :
	    error == ETIMEDOUT ? "timed out" : error == ENOENT ? "the network was not heard" : "failed", error);
	if (error != 0 && error != EAUTH && standing_worked && is_standing(what) && powered && rejoins_left > 0) {
		rejoins_left--;
		if (error == ENOENT) {
			/* round 134: not there now; the next ask waits until the radio has nothing to do */
			lck_mtx_lock(&b2l_sta_lock);
			rejoin_owed = 1;
			lck_mtx_unlock(&b2l_sta_lock);
			printf("B2L WIFI STA: the standing network was not heard: asked for again when the radio has had nothing "
			    "to do for 5 s (%u asks left)\n", rejoins_left);
		} else {
			printf("B2L WIFI STA: the standing network is asked for again (%u asks left)\n", rejoins_left);
			hakios_sta_ask_join_again(&standing);
		}
	}
	return error;
}

static int
op_leave(void)
{
	lck_mtx_lock(&b2l_sta_lock);
	const int was = phase;
	rejoin_owed = 0;
	lck_mtx_unlock(&b2l_sta_lock);
	int error = was == HAKIOS_STA_JOINED || was == HAKIOS_STA_JOINING ? ask(STA_LEAVE, NULL, 0, NULL, 0, 0, 10) : 0;
	lck_mtx_lock(&b2l_sta_lock);
	phase = powered ? HAKIOS_STA_IDLE : HAKIOS_STA_OFF;
	bzero(&joined, sizeof(joined));
	lck_mtx_unlock(&b2l_sta_lock);
	return error;
}

static void
op_state(struct hakios_sta_state *state)
{
	lck_mtx_lock(&b2l_sta_lock);
	state->phase = phase;
	state->last_error = last_error;
	if (phase == HAKIOS_STA_JOINED) {
		state->bss = joined;
	}
	lck_mtx_unlock(&b2l_sta_lock);
}

static unsigned
op_channels(struct hakios_sta_channel *out, unsigned most)
{
	static const uint8_t five[] = { 36, 40, 44, 48, 52, 56, 60, 64, 100, 104, 108, 112, 116, 120, 124, 128, 132,
		                        136, 140, 149, 153, 157, 161, 165 };
	unsigned n = 0;

	for (unsigned c = 1; c <= 13 && n < most; c++) {
		out[n++] = (struct hakios_sta_channel){ (uint16_t)channel_mhz(c), 0 };
	}
	for (unsigned i = 0; i < sizeof(five) && n < most; i++) {
		const unsigned radar = five[i] >= 52 && five[i] <= 144;
		out[n++] = (struct hakios_sta_channel){ (uint16_t)channel_mhz(five[i]),
			                                (uint16_t)(radar ? HAKIOS_STA_CHANNEL_PASSIVE | HAKIOS_STA_CHANNEL_RADAR : 0) };
	}
	return n;
}

static struct hakios_sta_ops ops = {
	.power = op_power, .scan = op_scan, .heard = op_heard, .join = op_join, .leave = op_leave, .state = op_state,
	.channels = op_channels,
};

/* ---- what the radio (osfmk/arm64/b2l_wifi_diag.c, its thread) calls ----------------------------------------- */

/*
 * Once the radio is up: the boundary starts. A network given here is the standing one: asked for now, and again
 * when its link is lost or a join of it fails. Round 135: none is given unless the boot argument b2l_wifi_home=1
 * asks for the private record's (b2l_wifi_diag.c); with none this side asks for nothing by itself, ever: every
 * join is one iOS asked for (its owner in Settings, or its own auto-join of a network it remembers).
 */
int
b2l_wifi_sta_start(const uint8_t address[6], const uint8_t *ssid, unsigned ssid_len, const uint8_t *pass,
    unsigned pass_len)
{
	memcpy(ops.address, address, 6);
	lck_mtx_lock(&b2l_sta_lock);
	phase = HAKIOS_STA_IDLE;
	powered = 1;
	rejoin_owed = 0;
	radio_given = 1;
	radio_gone = 0;
	bzero(&standing, sizeof(standing));
	if (ssid != NULL && ssid_len >= 1 && ssid_len <= 32 && pass != NULL && pass_len >= 8 && pass_len <= 64) {
		standing.security = HAKIOS_STA_WPA2_PSK;
		memcpy(standing.ssid, ssid, ssid_len);
		standing.ssid_length = (uint8_t)ssid_len;
		if (pass_len == 64) {
			for (unsigned i = 0; i < 32; i++) {
				unsigned v = 0;
				for (unsigned h = 0; h < 2; h++) {
					const unsigned c = pass[2 * i + h];
					v = v << 4 | (c <= '9' ? c - '0' : (c | 0x20u) - 'a' + 10);
				}
				standing.pmk[i] = (uint8_t)v;
			}
		} else {
			memcpy(standing.passphrase, pass, pass_len);
			standing.passphrase_length = (uint8_t)pass_len;
		}
	}
	lck_mtx_unlock(&b2l_sta_lock);
	hakios_sta_attach(&ops);
	if (standing.ssid_length != 0) {
		const int error = hakios_sta_ask_join_standing(&standing);
		printf("B2L WIFI STA: the private record's network is the standing one: asked, %d\n", error);
	} else {
		printf("B2L WIFI STA: no standing network: nothing is joined unless iOS asks\n");
	}
	printf("B2L WIFI STA: the radio is given to Apple80211 (wifid, Settings)\n");
	return 0;
}

/*
 * The radio's next request: its kind, or 0 when none came within wait_ms (0: wait as long as it takes). What it
 * carries is copied out; the request stays the radio's until b2l_wifi_sta_done or b2l_wifi_sta_joined.
 */
int
b2l_wifi_sta_next(unsigned wait_ms, uint8_t ssid[32], unsigned *ssid_len, uint8_t pass[64], unsigned *pass_len,
    unsigned *flags)
{
	static unsigned summaries;
	uint64_t deadline = 0;
	int kind = STA_NONE, owed = 0;

	if (wait_ms) {
		clock_interval_to_deadline(wait_ms, NSEC_PER_MSEC, &deadline);
	}
	lck_mtx_lock(&b2l_sta_lock);
	while (!(box.busy && !box.done && box.kind != STA_NONE) && !cell_wanted) {
		wait_result_t w = wait_ms ? lck_mtx_sleep_deadline(&b2l_sta_lock, LCK_SLEEP_DEFAULT, (event_t)&box.kind,
		    THREAD_UNINT, deadline) : lck_mtx_sleep(&b2l_sta_lock, LCK_SLEEP_DEFAULT, (event_t)&box.kind, THREAD_UNINT);
		if (w == THREAD_TIMED_OUT) {
			break;
		}
	}
	if (box.busy && !box.done && box.kind != STA_NONE) {
		kind = box.kind;
		memcpy(ssid, box.ssid, 32);
		memcpy(pass, box.pass, 64);
		*ssid_len = box.ssid_len;
		*pass_len = box.pass_len;
		*flags = box.flags;
		taken_seq = box_seq;
	} else if (wait_ms != 0 && !cell_wanted && rejoin_owed && powered && phase == HAKIOS_STA_IDLE && standing.ssid_length != 0) {
		/* round 134: nothing was asked of the radio for a whole wait: the ask of ours that was owed */
		rejoin_owed = 0;
		owed = 1;
	}
	lck_mtx_unlock(&b2l_sta_lock);
	if (owed) {
		printf("B2L WIFI STA: the radio has had nothing to do: the standing network is asked for again\n");
		hakios_sta_ask_join_again(&standing);
	}
	if (kind == STA_NONE && summaries++ < 2) {
		hakios_apple80211_summary();
	}
	return kind;
}

/*
 * Round 134. The scan the radio has just taken: its list of channels (how many; 0: every channel) and the time on
 * each in ms (0: the firmware's own).
 */
unsigned
b2l_wifi_sta_scan_plan(uint16_t *chanspecs, unsigned most, unsigned *dwell_ms)
{
	unsigned count;

	lck_mtx_lock(&b2l_sta_lock);
	count = box.busy && !box.done && box.kind == STA_SCAN && plan_count <= most ? plan_count : 0;
	for (unsigned i = 0; i < count; i++) {
		chanspecs[i] = plan[i];
	}
	*dwell_ms = count != 0 ? plan_dwell_ms : 0;
	lck_mtx_unlock(&b2l_sta_lock);
	return count;
}

/*
 * What came of a scan with a list: refused by the firmware, or so many networks heard. 1: the radio is to do it
 * once more on every channel (b2l_wifi_scan_plan.h).
 */
int
b2l_wifi_sta_scan_planned(unsigned chanspecs, int refused, unsigned networks)
{
	int again;

	lck_mtx_lock(&b2l_sta_lock);
	if (refused) {
		plan_refusals++;
		again = chanspecs != 0;
	} else {
		again = b2l_wifi_scan_plan_again(chanspecs, networks, plan_believed, plans_again);
		if (chanspecs != 0 && networks != 0) {
			plan_believed = 1;
		}
	}
	plans_again += again != 0;
	lck_mtx_unlock(&b2l_sta_lock);
	if (refused && chanspecs != 0) {
		printf("B2L WIFI STA: the firmware refused a scan of %u channels: every channel instead%s\n", chanspecs,
		    plan_refusals >= 2 ? ", and no more lists in this boot" : "");
	}
	return again;
}

/*
 * Between the two scans of a join that is an ask of ours (STA_OURS), the network not heard by the first: 1 when
 * somebody waits for the radio, and the join is to end there.
 */
int
b2l_wifi_sta_gives_way(void)
{
	const int waits = hakios_sta_waiting();

	if (waits) {
		lck_mtx_lock(&b2l_sta_lock);
		gave_way++;
		lck_mtx_unlock(&b2l_sta_lock);
	}
	return waits;
}

/*
 * Round 135: where the last scans heard the network a join names: its channels as the firmware's chanspecs, for
 * the radio to look there first. 0: not heard, or on more channels than there is room for: every channel.
 */
unsigned
b2l_wifi_sta_heard_on(const uint8_t *ssid, unsigned ssid_len, uint16_t *chanspecs, unsigned most)
{
	unsigned n = 0;

	if (ssid == NULL || ssid_len == 0 || ssid_len > 32) {
		return 0;
	}
	lck_mtx_lock(&b2l_sta_lock);
	for (unsigned i = 0; i < heard_count; i++) {
		if (heard[i].ssid_length != ssid_len || memcmp(heard[i].ssid, ssid, ssid_len) != 0) {
			continue;
		}
		const unsigned chanspec = b2l_wifi_scan_chanspec(heard[i].frequency);
		unsigned k = 0;

		while (k < n && chanspecs[k] != chanspec) {
			k++;
		}
		if (chanspec == 0 || k < n) {
			continue;
		}
		if (n == most) {
			n = 0;
			break;
		}
		chanspecs[n++] = (uint16_t)chanspec;
	}
	lck_mtx_unlock(&b2l_sta_lock);
	return n;
}

/*
 * Round 132: the moment a result comes from the radio, on the clock iOS reads a result's timestamp against
 * (b2l_scan_result_time.h). The firmware sends each result as it hears it, so this is within the scan and close
 * to the frame.
 */
static uint64_t
heard_now(void)
{
	uint64_t ns = 0;

	absolutetime_to_nanoseconds(mach_continuous_time(), &ns);
	return ns;
}

/* ---- a scan while a network is joined: the radio's side of air_scan (its service loop calls these) ---------- */

int
b2l_wifi_sta_air_wanted(void)
{
	return __atomic_load_n(&air.at, __ATOMIC_RELAXED) == AIR_ASKED;
}

/*
 * The scan asked for, taken: its channels (how many; 0: every one), its time on each, its name if it has one. -1: it
 * was taken back between the look above and this.
 */
int
b2l_wifi_sta_air_take(uint16_t *chanspecs, unsigned most, unsigned *dwell_ms, uint8_t ssid[32], unsigned *ssid_len,
    int *passive)
{
	unsigned count;

	lck_mtx_lock(&b2l_sta_lock);
	if (air.at != AIR_ASKED) {
		lck_mtx_unlock(&b2l_sta_lock);
		return -1;
	}
	__atomic_store_n(&air.at, AIR_TAKEN, __ATOMIC_RELAXED);
	air.taken = 1;
	count = plan_count <= most ? plan_count : 0;
	for (unsigned i = 0; i < count; i++) {
		chanspecs[i] = plan[i];
	}
	*dwell_ms = count != 0 ? plan_dwell_ms : 0;
	*ssid_len = air.ssid_len;
	memcpy(ssid, air.ssid, 32);
	*passive = air.passive;
	lck_mtx_unlock(&b2l_sta_lock);
	return (int)count;
}

/* It is about to be sent: from here what is heard takes the place of what was heard before. */
void
b2l_wifi_sta_air_begun(void)
{
	lck_mtx_lock(&b2l_sta_lock);
	air.since = heard_now();
	air.on = air.at == AIR_TAKEN;
	lck_mtx_unlock(&b2l_sta_lock);
}

int
b2l_wifi_sta_air_cut(void)
{
	return __atomic_load_n(&air.cut, __ATOMIC_RELAXED);
}

/*
 * What became of it. A scan of every channel that ran to its end and heard something has heard whoever is there: the
 * networks it did not hear leave the list, all but the one joined. After any other the old ones stay, with their age.
 * (One given up on after its 12 s answers nobody, not the one asked after it either: only a scan that was taken ends.)
 */
void
b2l_wifi_sta_air_done(int what, unsigned networks)
{
	lck_mtx_lock(&b2l_sta_lock);
	if (what == B2L_AIR_GO && air.on && air.whole && networks != 0) {
		unsigned kept = 0;

		for (unsigned i = 0; i < heard_count; i++) {
			if (heard[i].heard_ns < air.since && memcmp(heard[i].bssid, joined.bssid, 6) != 0) {
				continue;
			}
			if (kept != i) {
				heard[kept] = heard[i];
			}
			kept++;
		}
		heard_count = kept;
	}
	if (air.at == AIR_TAKEN) {
		air_over(what);
	}
	lck_mtx_unlock(&b2l_sta_lock);
}

/*
 * The radio's loop has ended: the link is served no more, and b2l_wifi_sta_left follows when the firmware has left the
 * network. Until then a scan waits for that (air_scan), and a join of this same network is a real one (op_join).
 */
void
b2l_wifi_sta_ending(void)
{
	lck_mtx_lock(&b2l_sta_lock);
	ending = 1;
	lck_mtx_unlock(&b2l_sta_lock);
}

int
b2l_wifi_sta_pending(void)
{
	return __atomic_load_n(&sta_pending, __ATOMIC_RELAXED) || __atomic_load_n(&cell_wanted, __ATOMIC_RELAXED);
}

/*
 * Round 182. The trial is not a request of the boundary's and does not go through the box: it ends the service as one does, the link counts
 * as lost (iOS joins again by itself when the radio is back), and what iOS asks for meanwhile waits in the box.
 */
int
b2l_wifi_sta_cell_wanted(void)
{
	return __atomic_load_n(&cell_wanted, __ATOMIC_RELAXED);
}

/* What is to be done (b2l_wifi_cell.h), 0: nothing; the radio has it then, and it is not wanted any more. */
unsigned
b2l_wifi_sta_cell_take(unsigned *channel, unsigned *seconds)
{
	lck_mtx_lock(&b2l_sta_lock);
	const unsigned what = (unsigned)cell_wanted;
	*channel = cell_channel;
	*seconds = cell_seconds;
	cell_wanted = 0;
	lck_mtx_unlock(&b2l_sta_lock);
	return what;
}

/* The USB console's: 0: the radio does it as soon as it is free; EBUSY: one waits already; ENXIO: no radio. */
int
b2l_wifi_sta_cell(unsigned what, unsigned channel, unsigned seconds)
{
	int error = 0;

	lck_mtx_lock(&b2l_sta_lock);
	if (!radio_given || !powered) {
		error = ENXIO;
	} else if (cell_wanted) {
		error = EBUSY;
	} else {
		cell_channel = channel;
		cell_seconds = seconds;
		cell_wanted = (int)what;
	}
	lck_mtx_unlock(&b2l_sta_lock);
	if (error == 0) {
		thread_wakeup((event_t)&box.kind);
		b2l_wake_pin_kick(7);
	}
	return error;
}

void
b2l_wifi_sta_done(int error)
{
	lck_mtx_lock(&b2l_sta_lock);
	/* (a request given up on, timed out, is not answered by its late result: the one asked after it waits on) */
	if (box.busy && !box.done && taken_seq == box_seq) {
		box.error = error;
		box.done = 1;
		sta_pending = 0;
	}
	lck_mtx_unlock(&b2l_sta_lock);
	thread_wakeup((event_t)&box.done);
}

void
b2l_wifi_sta_heard_reset(void)
{
	lck_mtx_lock(&b2l_sta_lock);
	heard_count = 0;
	lck_mtx_unlock(&b2l_sta_lock);
}

/*
 * One scan result: a network heard again keeps its strongest signal, and the later moment. While a scan is made with
 * a network joined, that is among this scan's own results only: what an earlier scan said of the network is replaced,
 * and when the list is full the oldest of the earlier ones gives its place.
 */
void
b2l_wifi_sta_heard_add(const uint8_t bssid[6], const uint8_t *ssid, unsigned ssid_len, unsigned channel, int rssi,
    unsigned beacon, unsigned capability, const uint8_t *ies, unsigned ies_len)
{
	unsigned i;

	lck_mtx_lock(&b2l_sta_lock);
	for (i = 0; i < heard_count && memcmp(heard[i].bssid, bssid, 6); i++) {
	}
	int before = air.on && i < heard_count && heard[i].heard_ns < air.since;
	if (air.on && !memcmp(joined.bssid, bssid, 6)) {
		joined.rssi = (int16_t)rssi;    /* the network joined, as it is heard now and not as it was at the join */
	}
	if (air.on && i == heard_count && heard_count == HEARD_MOST) {
		uint64_t oldest = air.since;

		for (unsigned k = 0; k < heard_count; k++) {
			if (heard[k].heard_ns < oldest && memcmp(heard[k].bssid, joined.bssid, 6) != 0) {
				oldest = heard[k].heard_ns;
				i = k;
				before = 1;
			}
		}
	}
	if (i == heard_count && heard_count < HEARD_MOST) {
		heard_count++;
	} else if (i == heard_count || (!before && heard[i].rssi >= rssi)) {
		if (i < heard_count) {
			heard[i].heard_ns = heard_now();
		}
		lck_mtx_unlock(&b2l_sta_lock);
		return;
	}
	struct hakios_sta_bss *b = &heard[i];
	bzero(b, sizeof(*b));
	b->heard_ns = heard_now();
	memcpy(b->bssid, bssid, 6);
	b->ssid_length = (uint8_t)(ssid_len <= 32 ? ssid_len : 32);
	memcpy(b->ssid, ssid, b->ssid_length);
	b->frequency = (uint16_t)channel_mhz(channel);
	b->rssi = (int16_t)rssi;
	b->beacon_interval = (uint16_t)beacon;
	b->capability = (uint16_t)capability;
	b->elements_length = (uint16_t)(ies != NULL && ies_len <= HAKIOS_STA_ELEMENTS_MOST ? ies_len : 0);
	if (b->elements_length != 0) {
		memcpy(b->elements, ies, b->elements_length);
	}
	lck_mtx_unlock(&b2l_sta_lock);
}

/* Round 144: the step the link's quality is at (b2l_wifi_signal.h). Only the radio's thread. */
static int quality = -1;

/* The keys are in: the join asked for is done, and frames can pass. */
void
b2l_wifi_sta_joined(const uint8_t bssid[6], const uint8_t *ssid, unsigned ssid_len, unsigned channel, int rssi)
{
	lck_mtx_lock(&b2l_sta_lock);
	bzero(&joined, sizeof(joined));
	for (unsigned i = 0; i < heard_count; i++) {
		if (!memcmp(heard[i].bssid, bssid, 6)) {
			joined = heard[i];              /* the beacon's interval, capability and elements */
		}
	}
	memcpy(joined.bssid, bssid, 6);
	joined.ssid_length = (uint8_t)(ssid_len <= 32 ? ssid_len : 32);
	memcpy(joined.ssid, ssid, joined.ssid_length);
	joined.frequency = (uint16_t)channel_mhz(channel);
	joined.rssi = (int16_t)rssi;
	joined.heard_ns = 0;                    /* heard all the time from now on: whoever asks is told "now" (round 132) */
	phase = HAKIOS_STA_JOINED;
	ending = 0;
	last_error = 0;
	joined_at = mach_absolute_time();
	lck_mtx_unlock(&b2l_sta_lock);
	quality = b2l_wifi_signal_quality(rssi, -1);
	b2l_net_quality(quality);
	b2l_wifi_sta_done(0);
}

/* Round 144: how the network joined is heard now, for whoever asks and, through the listener, for iOS. */
void
b2l_wifi_sta_signal(int rssi, int noise, unsigned rate, unsigned sent, unsigned failed, unsigned heard_frames,
    const uint8_t *antennas, unsigned antennas_bytes)
{
	struct b2l_wifi_signal now = { .rssi = rssi, .noise = noise, .rate = rate, .sent = sent, .failed = failed,
		                       .heard = heard_frames };

	b2l_wifi_signal_antennas(antennas, antennas_bytes, now.antenna);

	lck_mtx_lock(&b2l_sta_lock);
	const int served = phase == HAKIOS_STA_JOINED;
	if (served) {
		joined.rssi = (int16_t)rssi;
		now.channel = joined.frequency;         /* (the listener makes the channel's number and flags of it) */
	}
	lck_mtx_unlock(&b2l_sta_lock);
	if (served) {
		quality = b2l_wifi_signal_quality(rssi, quality);
		b2l_net_quality(quality);
		hakios_apple80211_signal(&now);
	}
}

/* Round 148: the country the radio's firmware says it runs with, for iOS (b2l_hakios_apple80211.c). */
char b2l_wifi_country[3];

void
b2l_wifi_sta_country(const char country[2])
{
	if (country[0] >= 'A' && country[0] <= 'Z' && country[1] >= 'A' && country[1] <= 'Z') {
		b2l_wifi_country[0] = country[0];
		b2l_wifi_country[1] = country[1];
	}
}

/* The link ended: 0 when asked (a leave, another join, power off), else why (the network let us go). */
void
b2l_wifi_sta_left(int error)
{
	lck_mtx_lock(&b2l_sta_lock);
	const int was_joined = phase == HAKIOS_STA_JOINED;
	if (phase == HAKIOS_STA_JOINED) {
		phase = powered ? HAKIOS_STA_IDLE : HAKIOS_STA_OFF;
	}
	ending = 0;
	if (error != 0) {
		last_error = error;
	}
	if (air.at == AIR_ASKED || air.at == AIR_TAKEN) {
		air_over(B2L_AIR_GONE);         /* asked while the link was ending: no loop takes it any more (air_scan) */
	}
	lck_mtx_unlock(&b2l_sta_lock);
	quality = -1;
	b2l_net_quality(0);
	if (was_joined && error != 0) {
		uint64_t lasted = 0;
		hakios_sta_lost(error);
		absolutetime_to_nanoseconds(mach_absolute_time() - joined_at, &lasted);
		if (lasted >= JOINED_WELL_S * NSEC_PER_SEC) {
			rejoins_left = REJOINS_MOST;
		}
		/* As Scion's sta_rejoin: the standing network is asked for again, a few times. */
		if (standing.ssid_length != 0 && rejoins_left > 0) {
			rejoins_left--;
			printf("B2L WIFI STA: the link was lost (%d) after %llu s: the standing network asked for again (%u asks "
			    "left)\n", error, lasted / NSEC_PER_SEC, rejoins_left);
			hakios_sta_ask_join_again(&standing);
		}
	}
	printf("B2L WIFI STA: requests so far: scans %u (%u answered), joins %u (%u), leaves %u (%u)\n",
	    asked[STA_SCAN], answered[STA_SCAN], asked[STA_JOIN], answered[STA_JOIN], asked[STA_LEAVE],
	    answered[STA_LEAVE]);
	if (plans_made != 0 || gave_way != 0) {
		printf("B2L WIFI STA: scans with a list of channels %u (%u done again on every channel, lists %s, refused %u); "
		    "joins of ours that let somebody go first %u\n", plans_made, plans_again,
		    plan_believed ? "believed" : "not believed yet", plan_refusals, gave_way);
	}
}

/*
 * Round 144: the radio's thread is about to end (an access to the chip's rings failed, the firmware is halted and the
 * link to it closed). Nobody takes a request from the box any more: until now each scan iOS asked for waited its 20 s
 * and each join its 60 s, one after the other, until the phone was restarted. The request that waits is refused, what
 * comes after it too, and the boundary goes back to where it is before the radio is there. (The order matters: the
 * boundary waits for the call under way, and that call is the one refused here.)
 */
void
b2l_wifi_sta_gone(void)
{
	lck_mtx_lock(&b2l_sta_lock);
	const int given = radio_given;
	radio_given = 0;
	radio_gone = 1;
	rejoin_owed = 0;
	cell_wanted = 0;
	if (box.busy && !box.done) {
		box.error = ENXIO;
		box.done = 1;
	}
	sta_pending = 0;
	if (air.at == AIR_ASKED || air.at == AIR_TAKEN) {
		air_over(B2L_AIR_GONE);         /* nor does a scan of a joined network's wait its 12 s */
	}
	lck_mtx_unlock(&b2l_sta_lock);
	thread_wakeup((event_t)&box.done);
	if (given) {
		hakios_sta_attach(NULL);
		printf("B2L WIFI STA: the radio's thread has ended: no Wi-Fi until the phone starts again\n");
	}
}

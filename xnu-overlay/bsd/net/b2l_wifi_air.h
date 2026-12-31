/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * S10 port, Wi-Fi: may the radio leave its network's channel now, to hear what else is in the air?
 *
 * Until here a scan iOS asked for while a network was joined was answered from what the last scan before the join
 * had heard. Two things want a real one. A position without satellites is made of the networks heard around the
 * phone, each with its signal and the moment it was heard, and locationd leaves out the ones heard too long ago
 * (docs/location.md); and CarPlay looks for the car's network while the phone is still on the one of home.
 *
 * The chip does it by itself: it scans a channel or two, goes back to the network's channel for as long as it
 * likes, and so on ("home time"); every phone with this chip does it all day. For the link it is a few seconds with
 * holes of 40 to 110 ms. So the rules here are about not being in the way:
 *   - not in the kernel's first minutes, nor right after a join (the address, the first connections, a car's);
 *   - not while frames pass at the rate of a video, a call or CarPlay's picture: the last list stands then, as
 *     before, with its true ages. A short list of channels is a small hole and is let through at a higher rate;
 *   - not one after the other: a while between two, longer after a scan of every channel;
 *   - a link that ends by itself within ten seconds of such a scan, twice in a boot: no more of them. Not counted: an
 *     end the network announced itself (round 174: a car switched off was taken for the second one), nor one more
 *     end after the same scan. And eight scans which the link stood make the loss before them something else's
 *     doing: with a scan every ten seconds or so nearly every link ends right after one.
 *
 * Header-only, nothing logged; the times are milliseconds of uptime (they may wrap). tests/test_wifi_air.py.
 */
#ifndef B2L_WIFI_AIR_H
#define B2L_WIFI_AIR_H

#define B2L_AIR_UPTIME_MS       90000u  /* never earlier than this after the kernel's start */
#define B2L_AIR_JOINED_MS       20000u  /* nor this soon after a join */
#define B2L_AIR_FRAMES_WHOLE    300u    /* frames a second, both ways: more, and a scan of every channel waits */
#define B2L_AIR_FRAMES_LIST     1500u   /* ... or one of at most B2L_AIR_FEW channels */
#define B2L_AIR_FEW             4u
#define B2L_AIR_BETWEEN_MS      10000u  /* after a scan of every channel */
#define B2L_AIR_MOST_MS         8000u   /* a scan not over by then is called off */
#define B2L_AIR_CALLED_OFF_MS   1500u   /* ... and waited for this long after that */
#define B2L_AIR_BLAME_MS        10000u
#define B2L_AIR_LOSSES          2u
#define B2L_AIR_STOOD           8u

/* What became of an ask; the first four are answers of b2l_air_may. */
enum {
	B2L_AIR_GO,             /* yes; at the end: done */
	B2L_AIR_OFF,            /* switched off, or it cost the link twice */
	B2L_AIR_SOON,           /* too soon after the start, a join or the scan before */
	B2L_AIR_BUSY,           /* frames are passing */
	B2L_AIR_REFUSED,        /* the firmware would not, or did not answer */
	B2L_AIR_CUT,            /* called off: somebody wanted the radio, or it took too long */
	B2L_AIR_GONE,           /* the link ended meanwhile */
};

struct b2l_air_rules {
	unsigned began, ended;          /* the last scan: when it was sent, when it was over */
	unsigned pause;                 /* so long after it no other */
	unsigned any, losses, stood;    /* stood: scans since the last loss that were followed by another on their link */
	int off;
};

/* now: ms of uptime; joined: when the link came up; frames: in the last second; channels: how many, 0 for all. */
static inline int
b2l_air_may(const struct b2l_air_rules *r, unsigned now, unsigned joined, unsigned frames, unsigned channels)
{
	if (r->off) {
		return B2L_AIR_OFF;
	}
	if (now < B2L_AIR_UPTIME_MS || now - joined < B2L_AIR_JOINED_MS || (r->any && now - r->ended < r->pause)) {
		return B2L_AIR_SOON;
	}
	if (frames > (channels != 0 && channels <= B2L_AIR_FEW ? B2L_AIR_FRAMES_LIST : B2L_AIR_FRAMES_WHOLE)) {
		return B2L_AIR_BUSY;
	}
	return B2L_AIR_GO;
}

/*
 * Round 177: how often the channels asked for are listened to in one scan. locationd's first scans, a minute and a half after the
 * start, are of three channels, for the length of one beacon each, and with one ear to the network joined: in three starts out of
 * four such a scan heard the phone's own network and nobody else (one to four neighbours in the others), and until a
 * neighbour is heard there is no position. The Weather widget waits for one from the 81st second to the 110th and then not for hours; the
 * first came at the 127th and the 152nd. So in the first five minutes a short list that only listens is gone through three times,
 * 1.2 s in place of 0.4, when the link is quiet enough for a list of that length.
 */
#define B2L_AIR_FIRST_MS        300000u
#define B2L_AIR_PASSES          3u
static inline unsigned
b2l_air_passes(const struct b2l_air_rules *r, unsigned now, unsigned joined, unsigned frames, unsigned channels, int listens)
{
	return listens && channels != 0 && channels <= B2L_AIR_FEW && now < B2L_AIR_FIRST_MS &&
	       b2l_air_may(r, now, joined, frames, channels * B2L_AIR_PASSES) == B2L_AIR_GO ? B2L_AIR_PASSES : 1;
}

static inline void
b2l_air_began(struct b2l_air_rules *r, unsigned now)
{
	if (r->any && ++r->stood >= B2L_AIR_STOOD) {
		r->losses = 0;
	}
	r->began = r->ended = now;
	r->any = 1;
	r->pause = B2L_AIR_BETWEEN_MS;
}

static inline void
b2l_air_ended(struct b2l_air_rules *r, unsigned now, unsigned channels)
{
	r->ended = now;
	r->pause = channels == 0 || channels >= 36 ? B2L_AIR_BETWEEN_MS : 1000u + 250u * channels;
}

/* Does the network say that it goes itself? Its deauthentication or disassociation (WLC_E_DEAUTH_IND, WLC_E_DISASSOC_IND), reason
 * "leaving" (3, 8): an access point switched off or started again. What a scan can bring about has other reasons, or no word. */
static inline int
b2l_air_goes(unsigned event, unsigned reason)
{
	return (event == 6u || event == 12u) && (reason == 3u || reason == 8u);
}

/* The link ended by itself (nobody asked). 1: it is this scan's second one, there are no more in this boot. */
static inline int
b2l_air_link_lost(struct b2l_air_rules *r, unsigned now)
{
	if (r->off || !r->any || now - r->ended >= B2L_AIR_BLAME_MS) {
		return 0;
	}
	r->any = r->stood = 0;          /* (a scan is blamed once, however often the link comes and goes after it) */
	if (++r->losses >= B2L_AIR_LOSSES) {
		r->off = 1;
	}
	return r->off;
}

static inline const char *
b2l_air_word(int what)
{
	static const char *const words[] = { "done", "not any more in this boot", "too soon", "frames are passing",
		"the firmware would not", "called off", "the link ended" };

	return what >= 0 && what < (int)(sizeof(words) / sizeof(words[0])) ? words[what] : "?";
}

#endif /* B2L_WIFI_AIR_H */

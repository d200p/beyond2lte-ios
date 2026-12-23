/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * S10 port, en0, round 144: a car's AirPlay, so that the phone calls the car.
 *
 * CarPlay without a cable, boots 138 to 150: on the car's network the phone announces its CarPlay control service and
 * waits to be invited there; this car (a Marelli head unit) reads the announcement and never invites. iOS waits
 * because the car says it can: bit 37 of the "features" of its own AirPlay service, CarPlayControl. For a car without
 * that bit AirPlaySender opens the connection itself, to the port the car announces. Public logs of two other cars
 * with the same maker's head unit say that this is enough: on github.com, fw867/hypercar issue 182 (a Citroen: never
 * invited in some runs; the phone called port 7000 and had video) and 0312birdzhang/harbour-sailplay pull request 3
 * (a Fiat: the port refuses for some 10 s after the network's password was given, and a phone that tries again gets
 * in).
 *
 * So, in what comes in from the network and only for a car (bit 32, "is a car"):
 *   - the bit is taken out of the text record of _airplay._tcp: one digit of the number, and the datagram's checksum;
 *   - a refusal from port 7000 before any connection (a reset with sequence number 0) is held back, a few times: iOS
 *     asks again by itself after a second, instead of giving the car up at the first try.
 * Every other AirPlay device is left as it is. Nothing here reads or keeps an address or an identifier.
 *
 * Header-only, no calls but b2l_net_dns_name: tests/test_net_car.py runs it on a host.
 */
#ifndef B2L_NET_CAR_H
#define B2L_NET_CAR_H

#include "b2l_net_trace.h"

#define B2L_NET_CAR_PORT        7000u
#define B2L_NET_CAR_HELD        90u     /* refusals held back on one link */

/* what b2l_net_car_frame did */
#define B2L_NET_CAR_NOTHING     0
#define B2L_NET_CAR_CHANGED     1       /* the frame was changed */
#define B2L_NET_CAR_DROP        2       /* the frame is not to be passed on */

struct b2l_net_car {
	unsigned cars;                  /* text records of a car's AirPlay on this link */
	unsigned changed;               /* those that had the bit */
	unsigned held;                  /* refusals held back */
};

/* the value of a hexadecimal digit, or 16 */
static inline unsigned
b2l_net_car_digit(uint8_t c)
{
	return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10u : c >= 'A' && c <= 'F' ? c - 'A' + 10u : 16u;
}

/*
 * A text record's data, "features=0x445F8A00,0x1C340" among its strings (each with its length before it): the place in
 * it of the digit that holds bit 37 when the device is a car and has that bit, 0 otherwise. *car: it is a car.
 */
static inline size_t
b2l_net_car_bit(const uint8_t *data, size_t length, int *car)
{
	static const char key[] = "features=0x";
	size_t at = 0;

	*car = 0;
	while (at < length) {
		const size_t n = data[at++];
		const uint8_t *s = data + at;
		size_t i;

		if (n > length - at) {
			return 0;
		}
		for (i = 0; i < sizeof(key) - 1 && i < n && (s[i] | (key[i] >= 'a' ? 0x20 : 0)) == key[i]; i++) {
		}
		if (i < sizeof(key) - 1) {
			at += n;
			continue;
		}
		while (i < n && b2l_net_car_digit(s[i]) < 16) {
			i++;
		}
		if (n - i < 3 || s[i] != ',' || s[i + 1] != '0' || (s[i + 2] | 0x20) != 'x') {
			return 0;               /* only the low half: neither a car nor the bit */
		}
		const size_t first = i + 3;
		for (i = first; i < n; i++) {
			if (b2l_net_car_digit(s[i]) > 15) {
				return 0;
			}
		}
		if (n == first || (b2l_net_car_digit(s[n - 1]) & 1u) == 0) {
			return 0;               /* bit 32 */
		}
		*car = 1;
		return n - first >= 2 && (b2l_net_car_digit(s[n - 2]) & 2u) != 0 ? at + n - 2 : 0;
	}
	return 0;
}

/* One byte of a datagram at udp[] becomes another, and the checksum with it (RFC 1624); 0 stays "there is none". */
static inline void
b2l_net_car_put(uint8_t *udp, size_t at, uint8_t value)
{
	const unsigned shift = (at & 1u) ? 0 : 8;
	const unsigned had = (unsigned)(udp[6] << 8 | udp[7]);
	uint32_t sum = (~had & 0xffffu) + (~((unsigned)udp[at] << shift) & 0xffffu) + ((unsigned)value << shift);

	udp[at] = value;
	if (had == 0) {
		return;
	}
	sum = (sum & 0xffffu) + (sum >> 16);
	sum = (sum & 0xffffu) + (sum >> 16);
	sum = ~sum & 0xffffu;
	if (sum == 0) {
		sum = 0xffffu;
	}
	udp[6] = (uint8_t)(sum >> 8);
	udp[7] = (uint8_t)sum;
}

/* The records of an mDNS answer; how many text records were changed. */
static inline unsigned
b2l_net_car_answer(struct b2l_net_car *car, uint8_t *udp, size_t length)
{
	uint8_t *const m = udp + 8;
	const size_t size = length - 8;
	unsigned changed = 0;

	if (size < 12 || (m[2] & 0x80u) == 0) {
		return 0;
	}
	const unsigned asked = (unsigned)(m[4] << 8 | m[5]);
	const unsigned total = asked + (unsigned)(m[6] << 8 | m[7]) + (unsigned)(m[8] << 8 | m[9]) + (unsigned)(m[10] << 8 | m[11]);
	size_t at = 12;
	for (unsigned i = 0; i < total; i++) {
		static const char airplay[] = "_airplay._tcp";
		char service[34];
		int sub, is_car;
		const size_t after = b2l_net_dns_name(m, size, at, service, &sub);

		if (after == 0 || after + 4 > size) {
			break;
		}
		at = after + 4;
		if (i < asked) {
			continue;
		}
		if (at + 6 > size) {
			break;
		}
		const size_t data = (size_t)(m[at + 4] << 8 | m[at + 5]);
		at += 6;
		if (data > size - at) {
			break;
		}
		unsigned same = 0;
		while (same < sizeof(airplay) && service[same] == airplay[same]) {
			same++;
		}
		if (m[after] == 0 && m[after + 1] == 16 && same == sizeof(airplay)) {
			const size_t digit = b2l_net_car_bit(m + at, data, &is_car);
			car->cars += is_car ? 1u : 0u;
			if (digit != 0) {
				static const char digits[] = "0123456789abcdef0123456789ABCDEF";
				const uint8_t had = m[at + digit];
				b2l_net_car_put(udp, 8 + at + digit,
				    (uint8_t)digits[(b2l_net_car_digit(had) & ~2u) + (had >= 'A' && had <= 'F' ? 16u : 0u)]);
				car->changed++;
				changed++;
			}
		}
		at += data;
	}
	return changed;
}

/* A frame that has come in, with its Ethernet header. */
static inline int
b2l_net_car_frame(struct b2l_net_car *car, uint8_t *frame, size_t length)
{
	size_t at = 14;
	unsigned protocol;

	if (length < 14 + 20) {
		return B2L_NET_CAR_NOTHING;
	}
	if (frame[12] == 0x08 && frame[13] == 0x00 && (frame[14] >> 4) == 4) {
		const size_t header = (size_t)(frame[14] & 15u) * 4u, whole = (size_t)(frame[16] << 8 | frame[17]);
		if (header < 20 || whole < header || whole > length - 14 || (frame[20] & 0x3fu) != 0 || frame[21] != 0) {
			return B2L_NET_CAR_NOTHING;     /* broken, or a piece of a larger one */
		}
		protocol = frame[23];
		length = 14 + whole;
		at += header;
	} else if (frame[12] == 0x86 && frame[13] == 0xdd && (frame[14] >> 4) == 6 && length >= 14 + 40) {
		const size_t whole = 40 + (size_t)(frame[18] << 8 | frame[19]);
		if (whole > length - 14) {
			return B2L_NET_CAR_NOTHING;
		}
		protocol = frame[20];
		length = 14 + whole;
		at += 40;
	} else {
		return B2L_NET_CAR_NOTHING;
	}
	uint8_t *const p = frame + at;
	const size_t left = length - at;
	if (protocol == 17 && left >= 8 && (p[0] << 8 | p[1]) == 5353) {
		const size_t whole = (size_t)(p[4] << 8 | p[5]);
		return whole >= 8 && whole <= left && b2l_net_car_answer(car, p, whole) != 0 ? B2L_NET_CAR_CHANGED : B2L_NET_CAR_NOTHING;
	}
	if (protocol == 6 && left >= 20 && car->cars != 0 && (unsigned)(p[0] << 8 | p[1]) == B2L_NET_CAR_PORT && (p[13] & 0x04u) != 0 &&
	    (p[4] | p[5] | p[6] | p[7]) == 0 && car->held < B2L_NET_CAR_HELD) {
		car->held++;
		return B2L_NET_CAR_DROP;
	}
	return B2L_NET_CAR_NOTHING;
}

#endif /* B2L_NET_CAR_H */

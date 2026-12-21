/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * S10 port, en0, round 135: what the frames of one link are, by kind.
 *
 * Boot 137, the fifth try with a car. The phone was on the car's network for 23 s, had its address there, and its
 * CarPlay control service was announced; the car never opened the connection, and the log could not say whether it
 * had tried: en0 counted ARP, IPv4, IPv6, DHCP and DNS, and of TCP only the connections the phone opened. What was
 * missing is kept here, for each direction, for one link at a time (b2l_net.c starts the counts again when a link
 * comes up):
 *   - whom a frame is for: this station alone, everyone (broadcast) or a group (multicast). Whether groups come
 *     up from the chip at all is the first thing Bonjour needs;
 *   - UDP, and of it mDNS (port 5353 on either side), over IPv4 and IPv6;
 *   - TCP: connections opened (SYN alone), accepted (SYN with ACK) and refused (RST), so that "the car tried and
 *     nothing answered" reads differently from "the car never tried";
 *   - ICMP (of both IP versions: neighbour discovery is ICMPv6) and IGMP; later pieces of a packet sent in pieces
 *     are counted as such, their kind is in the first one;
 *   - the ports connections were opened to and UDP was sent to: the first B2L_NET_PORTS different ones of each,
 *     with their counts. A port number says which service was meant and is nobody's secret.
 * Never kept: an address of any kind, a name, a byte of what a frame carries.
 *
 * Header-only, no state of its own, no kernel calls but snprintf (the including file's): tests/test_net_kinds.py
 * runs it on a host.
 */
#ifndef B2L_NET_KINDS_H
#define B2L_NET_KINDS_H

#define B2L_NET_PORTS           6u

struct b2l_net_port {
	uint16_t port;
	uint32_t count;                 /* 0: the place is free, and so is every one after it */
};

struct b2l_net_kinds {
	uint32_t alone, everyone, groups;
	uint32_t udp, mdns, tcp, tcp_opened, tcp_accepted, tcp_refused, icmp, igmp, pieces;
	struct b2l_net_port opened_to[B2L_NET_PORTS], udp_to[B2L_NET_PORTS];
	uint32_t opened_to_more, udp_to_more;   /* to ports there was no place left for */
};

static inline void
b2l_net_port_note(struct b2l_net_port *ports, uint32_t *more, unsigned port)
{
	for (unsigned i = 0; i < B2L_NET_PORTS; i++) {
		if (ports[i].count == 0) {
			ports[i].port = (uint16_t)port;
			ports[i].count = 1;
			return;
		}
		if (ports[i].port == port) {
			ports[i].count++;
			return;
		}
	}
	(*more)++;
}

/* One Ethernet frame, whole, as it is sent or as it came: counted into *k. Anything too short for what it says it
 * is counts for whom it is for and nothing more. */
static inline void
b2l_net_kind(struct b2l_net_kinds *k, const uint8_t *frame, size_t length)
{
	if (length < 14) {
		return;
	}
	if ((frame[0] & frame[1] & frame[2] & frame[3] & frame[4] & frame[5]) == 0xffu) {
		k->everyone++;
	} else if (frame[0] & 1u) {
		k->groups++;
	} else {
		k->alone++;
	}
	const unsigned type = (unsigned)(frame[12] << 8 | frame[13]);
	const uint8_t *at = frame + 14;
	size_t left = length - 14;
	unsigned protocol;

	if (type == 0x0800u) {
		if (left < 20 || (at[0] >> 4) != 4) {
			return;
		}
		const size_t header = 4u * (at[0] & 15u);
		if (header < 20 || header > left) {
			return;
		}
		if (((at[6] & 0x1fu) << 8 | at[7]) != 0) {
			k->pieces++;            /* not the first piece: no ports in it */
			return;
		}
		protocol = at[9];
		at += header;
		left -= header;
	} else if (type == 0x86ddu) {
		if (left < 40 || (at[0] >> 4) != 6) {
			return;
		}
		protocol = at[6];
		at += 40;
		left -= 40;
		if (protocol == 0) {
			/* hop-by-hop options (group reports carry them): one header, then what it names */
			if (left < 8 || 8u * (at[1] + 1u) > left) {
				return;
			}
			const size_t options = 8u * (at[1] + 1u);
			protocol = at[0];
			at += options;
			left -= options;
		}
		if (protocol == 44) {
			if (left < 8) {
				return;
			}
			if (((at[2] << 8 | at[3]) & 0xfff8u) != 0) {
				k->pieces++;
				return;
			}
			protocol = at[0];
			at += 8;
			left -= 8;
		}
	} else {
		return;
	}
	if (protocol == 17) {
		if (left < 8) {
			return;
		}
		const unsigned from = (unsigned)(at[0] << 8 | at[1]), to = (unsigned)(at[2] << 8 | at[3]);
		k->udp++;
		if (from == 5353 || to == 5353) {
			k->mdns++;
		}
		b2l_net_port_note(k->udp_to, &k->udp_to_more, to);
	} else if (protocol == 6) {
		if (left < 14) {
			return;
		}
		k->tcp++;
		if (at[13] & 0x04u) {
			k->tcp_refused++;
		} else if ((at[13] & 0x12u) == 0x02u) {
			k->tcp_opened++;
			b2l_net_port_note(k->opened_to, &k->opened_to_more, (unsigned)(at[2] << 8 | at[3]));
		} else if ((at[13] & 0x12u) == 0x12u) {
			k->tcp_accepted++;
		}
	} else if (protocol == 1 || protocol == 58) {
		k->icmp++;
	} else if (protocol == 2) {
		k->igmp++;
	}
}

/* The ports of one list as words: " 5353 x12, 67 x2, 3 to others", or " none". Always ended; what does not fit in
 * `room` is left out. */
static inline void
b2l_net_ports_text(const struct b2l_net_port *ports, uint32_t more, char *out, size_t room)
{
	size_t n = 0;

	if (room == 0) {
		return;
	}
	out[0] = 0;
	for (unsigned i = 0; i < B2L_NET_PORTS && ports[i].count != 0 && n + 1 < room; i++) {
		const int w = snprintf(out + n, room - n, "%s %u x%u", i ? "," : "", (unsigned)ports[i].port,
		    (unsigned)ports[i].count);
		if (w < 0) {
			break;
		}
		n += (size_t)w;
	}
	if (more != 0 && n + 1 < room) {
		const int w = snprintf(out + n, room - n, "%s %u to others", n ? "," : "", (unsigned)more);
		if (w > 0) {
			n += (size_t)w;
		}
	}
	if (n == 0) {
		snprintf(out, room, " none");
	}
}

#endif /* B2L_NET_KINDS_H */

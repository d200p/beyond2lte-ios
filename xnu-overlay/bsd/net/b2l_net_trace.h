/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * S10 port, en0, round 135: one frame as a few words.
 *
 * Boot 138, the sixth try with a car. This time the phone was on the car's network 3.4 s after it was told the
 * password, had its address a second later and announced its CarPlay control service at once; the car's own AirPlay
 * service was seen. The car still never opened the control connection, gave up after 30 s and dropped Bluetooth. In
 * the 55 s of that link 20 frames came in and 50 went out, and the counts could not say what any of them was. So the
 * first frames of every link are now written down, each as a few words:
 *   - whom it is for: "one" (this station), "all" (broadcast) or "grp" (a group);
 *   - what it is: ARP (asking, answering, about itself, a probe), IPv4 or IPv6 with UDP or TCP and both port
 *     numbers, the TCP flags as letters (S A F R P) and how many bytes of data, DHCP's message, ICMP's and
 *     neighbour discovery's kind, IGMP, a later piece of a packet in pieces;
 *   - of mDNS (port 5353): asking or answering, how many records of each of the four sections, and for the first
 *     records their type and the service they are about, as "_carplay-ctrl._tcp": the last two labels of the name
 *     that begin with "_" and are made the way a service's name is. Whether a question wants its answer sent back
 *     to the asker alone ("QU"), a service's port, a text record's size, a goodbye;
 *   - its length.
 * Never written: an address of any kind, a name of a person's thing (the instance and host names of mDNS are not
 * read at all, nor the labels before a "_sub"), what a text record says, a byte of what a connection carries.
 *
 * Header-only, no state, no calls at all: tests/test_net_trace.py runs it on a host.
 */
#ifndef B2L_NET_TRACE_H
#define B2L_NET_TRACE_H

#define B2L_NET_TRACE_NOTABLE   1u      /* a connection asked for, accepted or refused, or "cannot be reached" */
#define B2L_NET_TRACE_WORDS     200u    /* room that holds any frame's words */
#define B2L_NET_TRACE_RECORDS   6u      /* mDNS records told one by one; the rest is a count */

struct b2l_net_text {
	char *at;
	size_t room, used;              /* always ended when room is not 0; what does not fit is left out */
};

static inline void
b2l_net_text_s(struct b2l_net_text *t, const char *s)
{
	while (*s != 0 && t->used + 1 < t->room) {
		t->at[t->used++] = *s++;
	}
	if (t->room != 0) {
		t->at[t->used] = 0;
	}
}

static inline void
b2l_net_text_u(struct b2l_net_text *t, unsigned v)
{
	char digits[10];
	unsigned n = 0;

	do {
		digits[n++] = (char)('0' + v % 10u);
		v /= 10u;
	} while (v != 0 && n < sizeof(digits));
	while (n != 0 && t->used + 1 < t->room) {
		t->at[t->used++] = digits[--n];
	}
	if (t->room != 0) {
		t->at[t->used] = 0;
	}
}

/*
 * The DNS name at message[at]: where what follows it is, or 0 when the name is broken. Into service[] (34 bytes)
 * goes the service the name is about, "_airplay._tcp", or nothing: the name's last two labels that begin with "_",
 * each of at most 16 letters, digits and hyphens after it. *sub is set when the name has a "_sub" label; the labels
 * before it (the subtype, which can be an identifier) are dropped. No other label is looked at beyond its length.
 */
static inline size_t
b2l_net_dns_name(const uint8_t *message, size_t length, size_t at, char service[34], int *sub)
{
	char kept[2][17] = { { 0 }, { 0 } };
	unsigned have = 0, jumps = 0, labels = 0;
	size_t after = 0;

	service[0] = 0;
	*sub = 0;
	for (;;) {
		if (at >= length) {
			return 0;
		}
		const unsigned n = message[at];
		if (n == 0) {
			if (after == 0) {
				after = at + 1;
			}
			break;
		}
		if ((n & 0xc0u) == 0xc0u) {
			/* the rest of the name is elsewhere in the message */
			if (at + 1 >= length || ++jumps > 8) {
				return 0;
			}
			if (after == 0) {
				after = at + 2;
			}
			at = (size_t)(n & 0x3fu) << 8 | message[at + 1];
			continue;
		}
		if (n > 63 || at + 1 + n > length || ++labels > 40) {
			return 0;
		}
		const uint8_t *label = message + at + 1;
		if (label[0] == '_') {
			if (n == 4 && label[1] == 's' && label[2] == 'u' && label[3] == 'b') {
				*sub = 1;
				have = 0;
			} else {
				int plain = n >= 2 && n <= 16;
				for (unsigned i = 1; i < n && plain; i++) {
					const uint8_t c = label[i];
					plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-';
				}
				if (!plain) {
					have = 0;
				} else {
					if (have == 2) {
						for (unsigned i = 0; i < sizeof(kept[0]); i++) {
							kept[0][i] = kept[1][i];
						}
						have = 1;
					}
					for (unsigned i = 0; i < n; i++) {
						kept[have][i] = (char)label[i];
					}
					kept[have][n] = 0;
					have++;
				}
			}
		}
		at += 1 + n;
	}
	struct b2l_net_text t = { service, 34, 0 };
	for (unsigned i = 0; i < have; i++) {
		b2l_net_text_s(&t, i ? "." : "");
		b2l_net_text_s(&t, kept[i]);
	}
	return after;
}

/* An mDNS message as words: "mDNS ask 1/0/0/0: PTR _carplay-ctrl._tcp QU". The four numbers are its questions,
 * answers, records it lays claim to (while a name is being tried) and additional records. */
static inline void
b2l_net_mdns_text(struct b2l_net_text *t, const uint8_t *m, size_t length)
{
	if (length < 12) {
		b2l_net_text_s(t, "mDNS, cut short");
		return;
	}
	const unsigned count[4] = {
		(unsigned)(m[4] << 8 | m[5]), (unsigned)(m[6] << 8 | m[7]), (unsigned)(m[8] << 8 | m[9]),
		(unsigned)(m[10] << 8 | m[11]),
	};
	const unsigned total = count[0] + count[1] + count[2] + count[3];
	unsigned told = 0, read = 0;
	size_t at = 12;

	b2l_net_text_s(t, (m[2] & 0x80u) ? "mDNS answer " : "mDNS ask ");
	for (unsigned i = 0; i < 4; i++) {
		b2l_net_text_s(t, i ? "/" : "");
		b2l_net_text_u(t, count[i]);
	}
	for (; read < total && told < B2L_NET_TRACE_RECORDS; read++) {
		char service[34];
		int sub;
		const int question = read < count[0];
		const size_t after = b2l_net_dns_name(m, length, at, service, &sub);
		if (after == 0 || after + 4 > length) {
			break;
		}
		const unsigned type = (unsigned)(m[after] << 8 | m[after + 1]);
		const unsigned asked = (unsigned)(m[after + 2] << 8 | m[after + 3]);   /* the class, and one more bit */
		unsigned data = 0;
		at = after + 4;
		if (!question) {
			if (at + 6 > length) {
				break;
			}
			data = (unsigned)(m[at + 4] << 8 | m[at + 5]);
			if (at + 6 + data > length) {
				break;
			}
		}
		b2l_net_text_s(t, told ? ", " : ": ");
		told++;
		switch (type) {
		case 1: b2l_net_text_s(t, "A"); break;
		case 12: b2l_net_text_s(t, "PTR"); break;
		case 16: b2l_net_text_s(t, "TXT"); break;
		case 28: b2l_net_text_s(t, "AAAA"); break;
		case 33: b2l_net_text_s(t, "SRV"); break;
		case 47: b2l_net_text_s(t, "NSEC"); break;
		case 255: b2l_net_text_s(t, "ANY"); break;
		default:
			b2l_net_text_s(t, "type ");
			b2l_net_text_u(t, type);
			break;
		}
		if (service[0] != 0) {
			b2l_net_text_s(t, " ");
			b2l_net_text_s(t, service);
		}
		if (sub) {
			b2l_net_text_s(t, " (a subtype)");
		}
		if (question) {
			if (asked & 0x8000u) {
				b2l_net_text_s(t, " QU");
			}
			continue;
		}
		if (type == 33 && data >= 6) {
			b2l_net_text_s(t, " port ");
			b2l_net_text_u(t, (unsigned)(m[at + 10] << 8 | m[at + 11]));
		} else if (type == 16) {
			b2l_net_text_s(t, " ");
			b2l_net_text_u(t, data);
			b2l_net_text_s(t, "b");
		}
		if ((m[at] | m[at + 1] | m[at + 2] | m[at + 3]) == 0) {
			b2l_net_text_s(t, " bye");
		}
		if (read >= count[0] + count[1]) {
			b2l_net_text_s(t, read < count[0] + count[1] + count[2] ? " (claimed)" : " (added)");
		}
		at += 6 + data;
	}
	if (read < total) {
		b2l_net_text_s(t, told ? ", and " : ": ");
		b2l_net_text_u(t, total - read);
		b2l_net_text_s(t, told ? " more" : " not read");
	}
}

/* A DHCP message's kind (option 53), from the UDP payload. */
static inline void
b2l_net_dhcp_text(struct b2l_net_text *t, const uint8_t *m, size_t length)
{
	static const char *const kinds[] = {
		"discover", "offer", "request", "decline", "ack", "nak", "release", "inform",
	};

	b2l_net_text_s(t, "DHCP");
	if (length < 240 || m[236] != 0x63 || m[237] != 0x82 || m[238] != 0x53 || m[239] != 0x63) {
		return;
	}
	for (size_t at = 240; at < length && m[at] != 255;) {
		if (m[at] == 0) {
			at++;
			continue;
		}
		if (at + 2 > length || at + 2 + m[at + 1] > length) {
			return;
		}
		if (m[at] == 53 && m[at + 1] == 1) {
			const unsigned kind = m[at + 2];
			b2l_net_text_s(t, " ");
			if (kind >= 1 && kind <= 8) {
				b2l_net_text_s(t, kinds[kind - 1]);
			} else {
				b2l_net_text_u(t, kind);
			}
			return;
		}
		at += 2u + m[at + 1];
	}
}

/*
 * One Ethernet frame, whole, as it is sent or as it came, as words in out[room]: "one 4 TCP 50112>49153 S 74b".
 * Returns B2L_NET_TRACE_NOTABLE for the frames a look at a link must not miss: a connection asked for, accepted or
 * refused, and "cannot be reached".
 */
static inline unsigned
b2l_net_trace(const uint8_t *frame, size_t length, char *out, size_t room)
{
	struct b2l_net_text t = { out, room, 0 };
	unsigned notable = 0, protocol;

	if (room != 0) {
		out[0] = 0;
	}
	if (length < 14) {
		b2l_net_text_s(&t, "not a frame");
		return 0;
	}
	if ((frame[0] & frame[1] & frame[2] & frame[3] & frame[4] & frame[5]) == 0xffu) {
		b2l_net_text_s(&t, "all ");
	} else {
		b2l_net_text_s(&t, (frame[0] & 1u) ? "grp " : "one ");
	}
	const unsigned type = (unsigned)(frame[12] << 8 | frame[13]);
	const uint8_t *at = frame + 14;
	size_t left = length - 14;

	if (type == 0x0806u) {
		b2l_net_text_s(&t, "ARP");
		if (left >= 28) {
			const unsigned op = (unsigned)(at[6] << 8 | at[7]);
			b2l_net_text_s(&t, op == 1 ? " ask" : op == 2 ? " answer" : " other");
			if ((at[14] | at[15] | at[16] | at[17]) == 0) {
				b2l_net_text_s(&t, " (a probe)");
			} else if (at[14] == at[24] && at[15] == at[25] && at[16] == at[26] && at[17] == at[27]) {
				b2l_net_text_s(&t, " (about itself)");
			}
		}
		goto size;
	}
	if (type == 0x0800u) {
		b2l_net_text_s(&t, "4 ");
		if (left < 20 || (at[0] >> 4) != 4) {
			b2l_net_text_s(&t, "cut short");
			goto size;
		}
		const size_t header = 4u * (at[0] & 15u), whole = (size_t)(at[2] << 8 | at[3]);
		if (header < 20 || header > left) {
			b2l_net_text_s(&t, "cut short");
			goto size;
		}
		if (whole >= header && whole < left) {
			left = whole;           /* what follows is the frame's padding */
		}
		protocol = at[9];
		if (((at[6] & 0x1fu) << 8 | at[7]) != 0) {
			b2l_net_text_s(&t, "a later piece");
			goto size;
		}
		at += header;
		left -= header;
	} else if (type == 0x86ddu) {
		b2l_net_text_s(&t, "6 ");
		if (left < 40 || (at[0] >> 4) != 6) {
			b2l_net_text_s(&t, "cut short");
			goto size;
		}
		const size_t whole = (size_t)(at[4] << 8 | at[5]);
		protocol = at[6];
		at += 40;
		left -= 40;
		if (whole < left) {
			left = whole;
		}
		if (protocol == 0) {
			if (left < 8 || 8u * (at[1] + 1u) > left) {
				b2l_net_text_s(&t, "cut short");
				goto size;
			}
			const size_t options = 8u * (at[1] + 1u);
			protocol = at[0];
			at += options;
			left -= options;
		}
		if (protocol == 44) {
			if (left < 8) {
				b2l_net_text_s(&t, "cut short");
				goto size;
			}
			if (((at[2] << 8 | at[3]) & 0xfff8u) != 0) {
				b2l_net_text_s(&t, "a later piece");
				goto size;
			}
			protocol = at[0];
			at += 8;
			left -= 8;
		}
	} else {
		b2l_net_text_s(&t, "kind ");
		b2l_net_text_u(&t, type);
		goto size;
	}
	if (protocol == 17) {
		b2l_net_text_s(&t, "UDP ");
		if (left < 8) {
			b2l_net_text_s(&t, "cut short");
			goto size;
		}
		const unsigned from = (unsigned)(at[0] << 8 | at[1]), to = (unsigned)(at[2] << 8 | at[3]);
		b2l_net_text_u(&t, from);
		b2l_net_text_s(&t, ">");
		b2l_net_text_u(&t, to);
		b2l_net_text_s(&t, " ");
		if (from == 5353 || to == 5353) {
			b2l_net_mdns_text(&t, at + 8, left - 8);
		} else if ((from == 67 && to == 68) || (from == 68 && to == 67)) {
			b2l_net_dhcp_text(&t, at + 8, left - 8);
		} else {
			b2l_net_text_u(&t, (unsigned)(left - 8));
			b2l_net_text_s(&t, "b of data");
		}
	} else if (protocol == 6) {
		b2l_net_text_s(&t, "TCP ");
		if (left < 20) {
			b2l_net_text_s(&t, "cut short");
			goto size;
		}
		const size_t header = 4u * (at[12] >> 4);
		b2l_net_text_u(&t, (unsigned)(at[0] << 8 | at[1]));
		b2l_net_text_s(&t, ">");
		b2l_net_text_u(&t, (unsigned)(at[2] << 8 | at[3]));
		b2l_net_text_s(&t, " ");
		b2l_net_text_s(&t, (at[13] & 0x02u) ? "S" : "");
		b2l_net_text_s(&t, (at[13] & 0x10u) ? "A" : "");
		b2l_net_text_s(&t, (at[13] & 0x01u) ? "F" : "");
		b2l_net_text_s(&t, (at[13] & 0x04u) ? "R" : "");
		b2l_net_text_s(&t, (at[13] & 0x08u) ? "P" : "");
		if ((at[13] & 0x1fu) == 0) {
			b2l_net_text_s(&t, "no flag");
		}
		if (header >= 20 && header < left) {
			b2l_net_text_s(&t, " ");
			b2l_net_text_u(&t, (unsigned)(left - header));
			b2l_net_text_s(&t, "b of data");
		}
		if (at[13] & 0x06u) {
			notable = B2L_NET_TRACE_NOTABLE;
		}
	} else if (protocol == 1) {
		b2l_net_text_s(&t, "ICMP ");
		if (left < 2) {
			b2l_net_text_s(&t, "cut short");
			goto size;
		}
		if (at[0] == 8 || at[0] == 0) {
			b2l_net_text_s(&t, at[0] ? "echo ask" : "echo answer");
		} else if (at[0] == 3) {
			b2l_net_text_s(&t, "cannot be reached, code ");
			b2l_net_text_u(&t, at[1]);
			notable = B2L_NET_TRACE_NOTABLE;
		} else {
			b2l_net_text_s(&t, "type ");
			b2l_net_text_u(&t, at[0]);
		}
	} else if (protocol == 58) {
		b2l_net_text_s(&t, "ICMP ");
		if (left < 2) {
			b2l_net_text_s(&t, "cut short");
			goto size;
		}
		switch (at[0]) {
		case 1:
			b2l_net_text_s(&t, "cannot be reached, code ");
			b2l_net_text_u(&t, at[1]);
			notable = B2L_NET_TRACE_NOTABLE;
			break;
		case 128: b2l_net_text_s(&t, "echo ask"); break;
		case 129: b2l_net_text_s(&t, "echo answer"); break;
		case 130: b2l_net_text_s(&t, "group question"); break;
		case 131:
		case 143: b2l_net_text_s(&t, "group report"); break;
		case 132: b2l_net_text_s(&t, "group left"); break;
		case 133: b2l_net_text_s(&t, "router ask"); break;
		case 134: b2l_net_text_s(&t, "router answer"); break;
		case 135: b2l_net_text_s(&t, "neighbour ask"); break;
		case 136: b2l_net_text_s(&t, "neighbour answer"); break;
		default:
			b2l_net_text_s(&t, "type ");
			b2l_net_text_u(&t, at[0]);
			break;
		}
	} else if (protocol == 2) {
		b2l_net_text_s(&t, "IGMP");
	} else {
		b2l_net_text_s(&t, "protocol ");
		b2l_net_text_u(&t, protocol);
	}
size:
	b2l_net_text_s(&t, " ");
	b2l_net_text_u(&t, (unsigned)length);
	b2l_net_text_s(&t, "b");
	return notable;
}

#endif /* B2L_NET_TRACE_H */

/* SPDX-License-Identifier: BSD-2-Clause
 * awdl0, the interface by which an iPhone talks to another one without a network between them (AirDrop, AirPlay to a
 * neighbour), as far as this phone can have it (round 171, docs/power.md).
 *
 * Every iPhone has it from the moment its radio is there, and iOS counts on it: without one, AirPlay's server looked for it
 * every two seconds for as long as the phone was on (night of 28 December: 6,897 times in 13,793 seconds, each time all the
 * way through wifid, a sixth of what the processors did in the dark). Here it is found: its place in the registry, its role and
 * the interface it belongs to. It says the truth about the rest: the firmware of this phone's radio does not know the protocol,
 * so the interface is down, stays down when somebody would have it up, sends nothing, and refuses every other request.
 *
 * Round 179: it was not found. Boot 197 had the same question every two seconds again, 24,000 times in what is left of its log, and
 * wifid first of all programs in the dark. Before CoreWiFi looks at the role and the parent it binds to the interface, and the last
 * step of that (Apple80211BindToInterfaceWithService) is to read what the card can do, request 12: refused here, the whole interface
 * was left out of CoreWiFi's list ("Failed to create CWFApple80211"). Now it is answered, with the truth: no bit is set.
 *
 * b2l_awdl=0: there is none, as before. Nothing but C's own types: tests/test_awdl.py compiles this file as it is.
 */
#ifndef B2L_AWDL_H
#define B2L_AWDL_H
#include <stdint.h>

#define B2L_AWDL_NAME           "awdl0"
#define B2L_AWDL_PARENT         "en0"
#define B2L_AWDL_MTU            1484u   /* an iPhone's own */
#define B2L_AWDL_IOC_CAPS       12      /* APPLE80211_IOC_CARD_CAPABILITIES: bits alone, 13 bytes as en0's (the framework has room for 23) */
#define B2L_AWDL_CAPS_SIZE      13u
#define B2L_AWDL_IOC_ROLE       96      /* APPLE80211_IOC_VIRTUAL_IF_ROLE: in the request's value */
#define B2L_AWDL_IOC_PARENT     97      /* APPLE80211_IOC_VIRTUAL_IF_PARENT: a name, in 16 bytes */
#define B2L_AWDL_ROLE           6       /* CoreWiFi's table: 0 the network's own, 3 to 5 p2p, 6 awdl, 7 ap-sta, 8 to 10 nan */

enum b2l_awdl_answer { B2L_AWDL_REFUSED, B2L_AWDL_VALUE, B2L_AWDL_DATA };

/* What a question gets: a value, `*length' bytes in `data' (at least 16 of room), or a refusal. Whatever is asked to be set is. */
static inline enum b2l_awdl_answer
b2l_awdl_get(int32_t type, uint32_t room, int32_t *value, uint8_t data[16], uint32_t *length)
{
	static const char parent[16] = B2L_AWDL_PARENT;

	*length = 0;
	if (type == B2L_AWDL_IOC_ROLE) {
		*value = B2L_AWDL_ROLE;
		return B2L_AWDL_VALUE;
	}
	if (type == B2L_AWDL_IOC_CAPS) {
		*length = room < B2L_AWDL_CAPS_SIZE ? room : B2L_AWDL_CAPS_SIZE;
		for (unsigned i = 0; i < *length; i++) {
			data[i] = 0;
		}
		return B2L_AWDL_DATA;
	}
	if (type == B2L_AWDL_IOC_PARENT && room >= sizeof(parent)) {
		for (unsigned i = 0; i < sizeof(parent); i++) {
			data[i] = (uint8_t)parent[i];
		}
		*length = sizeof(parent);
		return B2L_AWDL_DATA;
	}
	return B2L_AWDL_REFUSED;
}

/* An address of its own, as every interface of an iPhone's radio but the first has: made up (random), nobody's, for one. */
static inline void
b2l_awdl_address(uint8_t address[6])
{
	address[0] = (uint8_t)((address[0] & 0xfcu) | 2u);
}
#endif

/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * S10 port, round 149: a call to the car made before the phone has an address.
 *
 * Boot 158: the car found the phone by itself, iOS joined the car's Wi-Fi by itself, and CarPlay still had to be started by
 * hand. On a network it has no lease for, iOS's DHCP client keeps collecting offers for a second after the first one. The
 * car's AirPlay is found over IPv6 a third of a second after the link comes up, and is called on its IPv4 address at once: the
 * phone has none, connect() answers ENETUNREACH, and AirPlay does nothing more with that call until its 30 seconds are over.
 * The car called back in the meantime and was not listened to.
 *
 * So that one program's call waits for the address, which came 0.6 s later, and is made again then. It is on a queue of its
 * own, and AirPlay's 30 seconds go on counting. Plain C: tests/test_connect_wait.py runs it on a computer.
 * The file it is used in is compiled with -fbounds-safety: a name is an array of a known size here, never a bare pointer.
 */
#ifndef B2L_CONNECT_WAIT_H
#define B2L_CONNECT_WAIT_H

#define B2L_CONNECT_WAIT_NAME 17        /* MAXCOMLEN + 1 */
#define B2L_CONNECT_WAIT_MS   50
#define B2L_CONNECT_WAIT_MOST 100       /* times: 5 s, as long as a DHCP server that is there takes */

/* 1: wait B2L_CONNECT_WAIT_MS and call again. `error` is what connect() answered, `times` how often it has been called again. */
static inline int
b2l_connect_waits(const char program[B2L_CONNECT_WAIT_NAME], int family, int type, int error, unsigned int times)
{
	static const char who[] = "airplayd";
	unsigned int i;

	if (family != 2 /* AF_INET */ || type != 1 /* SOCK_STREAM */ || times >= B2L_CONNECT_WAIT_MOST) {
		return 0;
	}
	if (error != 51 /* ENETUNREACH */ && error != 49 /* EADDRNOTAVAIL */) {
		return 0;
	}
	for (i = 0; i < sizeof(who); i++) {     /* with the zero at its end */
		if (program[i] != who[i]) {
			return 0;
		}
	}
	return 1;
}
#endif

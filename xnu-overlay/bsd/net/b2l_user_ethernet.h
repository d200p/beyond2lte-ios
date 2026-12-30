/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Round 176: a network interface whose other end is a program (docs/bluetooth-network.md).
 *
 * bluetoothd speaks the whole of "a phone's internet over Bluetooth" (PAN) and asks IOKit for an Ethernet interface to
 * put it behind: a service called IOUserEthernetResource gives it one, and its frames go back and forth through a
 * socket of the kernel control "com.apple.userspace_ethernet". An iPhone's kernel has both in an extension that is not
 * in this one, so there was no network over Bluetooth here: while a car has the phone's Wi-Fi for CarPlay, none at all.
 *
 * Here: whose an interface is. A program takes a place (method 0 of the service), says which one its socket is for by
 * the number of the interface in the registry (option 12), and nobody else's socket gets it. The rest is in
 * b2l_user_ethernet_if.h (the interface) and iokit/Kernel/arm/B2LUserEthernet.cpp (the service).
 *
 * Nothing but C's own types: tests/test_user_ethernet.py.
 */
#ifndef B2L_USER_ETHERNET_H
#define B2L_USER_ETHERNET_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define B2L_UETH_CONTROL        "com.apple.userspace_ethernet"
#define B2L_UETH_OPTION_ID      12
#define B2L_UETH_PLACES         2u              /* the phone's own way out, and the one it gives others */
#define B2L_UETH_FIRST_UNIT     2u              /* en2: en1 is an iPhone's own */
#define B2L_UETH_HEADER         14u
#define B2L_UETH_MTU            1500u
#define B2L_UETH_MTU_LEAST      576u

struct b2l_ueth_place {
	void *client;                           /* the service's; NULL: free */
	uint64_t id;                            /* the interface's number in the registry */
	int32_t pid;
	uint32_t unit;                          /* its socket's; 0: none yet */
	bool link;                              /* the other end says there is a network */
};

/* A place for a program: its index, or -1. */
static inline int
b2l_ueth_take(struct b2l_ueth_place *p, unsigned places, void *client, int32_t pid)
{
	for (unsigned i = 0; client != NULL && i < places; i++) {
		if (p[i].client == NULL) {
			p[i] = (struct b2l_ueth_place){ .client = client, .pid = pid };
			return (int)i;
		}
	}
	return -1;
}

/* A socket says whose it is. Only the program that took the place, and one socket a place. */
static inline int
b2l_ueth_bind(struct b2l_ueth_place *p, unsigned places, uint64_t id, int32_t pid, uint32_t unit)
{
	for (unsigned i = 0; id != 0 && unit != 0 && i < places; i++) {
		if (p[i].client != NULL && p[i].id == id && p[i].pid == pid && p[i].unit == 0) {
			p[i].unit = unit;
			return (int)i;
		}
	}
	return -1;
}

static inline int
b2l_ueth_of(const struct b2l_ueth_place *p, unsigned places, uint32_t unit)
{
	for (unsigned i = 0; unit != 0 && i < places; i++) {
		if (p[i].client != NULL && p[i].unit == unit) {
			return (int)i;
		}
	}
	return -1;
}

/* May a frame go through, either way? */
static inline bool
b2l_ueth_open(const struct b2l_ueth_place *p)
{
	return p->client != NULL && p->unit != 0 && p->link;
}

static inline bool
b2l_ueth_length(size_t bytes, unsigned mtu)
{
	return bytes >= B2L_UETH_HEADER && bytes <= (size_t)mtu + B2L_UETH_HEADER;
}

/* The most a frame carries, as the program would have it (0: it did not say). */
static inline unsigned
b2l_ueth_mtu(uint32_t wanted)
{
	return wanted == 0 || wanted > B2L_UETH_MTU ? B2L_UETH_MTU : wanted < B2L_UETH_MTU_LEAST ? B2L_UETH_MTU_LEAST : wanted;
}

/* An address one station can have: not empty, and not a group's. */
static inline bool
b2l_ueth_address(const uint8_t *a, size_t bytes)
{
	return a != NULL && bytes == 6 && (a[0] & 1) == 0 && (a[0] | a[1] | a[2] | a[3] | a[4] | a[5]) != 0;
}
#endif

/* SPDX-License-Identifier: BSD-2-Clause
 * S10 port, round 128: what passes between iOS and the Bluetooth chip, counted.
 *
 * Boot 128's log has the first 80 commands of bluetoothd and the chip's
 * refusals, and nothing after: whether iOS ever asks for a scan, whether the
 * chip reports a device, whether anything connects, could not be told from
 * it. The H4 worker of B2LBluetooth.cpp sees every packet's first 8 bytes
 * anyway (struct bt_h4); these two functions count them, and the worker says
 * the sums every half minute in which something passed.
 *
 * Opcodes and event codes: Bluetooth Core Specification, Vol 4, Part E, 7.
 */
#ifndef B2L_BT_TRAFFIC_H
#define B2L_BT_TRAFFIC_H
#include <stdint.h>

struct b2l_bt_traffic {
	uint32_t commands, vendor, data_out;            /* from iOS */
	uint32_t events, data_in;                       /* from the chip */
	uint32_t reports;                               /* LE advertising reports: a device heard */
	uint32_t inquiry_results;
	uint32_t connected, disconnected, failed;       /* connection complete (failed: with a status), disconnection */
	uint32_t scans, inquiries, connects, advertises;/* asked by iOS: LE scan on, inquiry, create connection, advertising on */
	uint8_t scanning, advertising;                  /* the last LE scan and advertising enable iOS sent */
};

/* A whole packet iOS sent; `cap`: its first 8 bytes, the H4 type first. */
static inline void
b2l_bt_traffic_out(struct b2l_bt_traffic *t, const uint8_t *cap)
{
	if (cap[0] == 2) {
		t->data_out++;
		return;
	}
	if (cap[0] != 1) {
		return;
	}
	const unsigned op = cap[1] | (unsigned)cap[2] << 8;
	const unsigned first = cap[3] != 0 ? cap[4] : 0;
	t->commands++;
	t->vendor += (op >> 10) == 0x3f;
	switch (op) {
	case 0x200c:            /* LE Set Scan Enable */
	case 0x2042:            /* LE Set Extended Scan Enable */
		t->scanning = first != 0;
		t->scans += first != 0;
		break;
	case 0x200a:            /* LE Set Advertising Enable */
	case 0x2039:            /* LE Set Extended Advertising Enable */
		t->advertising = first != 0;
		t->advertises += first != 0;
		break;
	case 0x0401:            /* Inquiry */
	case 0x0403:            /* Periodic Inquiry Mode */
		t->inquiries++;
		break;
	case 0x0405:            /* Create Connection */
	case 0x200d:            /* LE Create Connection */
	case 0x2043:            /* LE Extended Create Connection */
		t->connects++;
		break;
	default:
		break;
	}
}

/* A whole packet the chip sent. */
static inline void
b2l_bt_traffic_in(struct b2l_bt_traffic *t, const uint8_t *cap)
{
	if (cap[0] == 2) {
		t->data_in++;
		return;
	}
	if (cap[0] != 4) {
		return;
	}
	t->events++;
	switch (cap[1]) {
	case 0x02:              /* Inquiry Result */
	case 0x22:              /* ... with RSSI */
	case 0x2f:              /* Extended Inquiry Result */
		t->inquiry_results++;
		break;
	case 0x03:              /* Connection Complete: status first */
		if (cap[3] == 0) {
			t->connected++;
		} else {
			t->failed++;
		}
		break;
	case 0x05:              /* Disconnection Complete */
		t->disconnected++;
		break;
	case 0x3e:              /* LE Meta: the subevent first */
		switch (cap[3]) {
		case 0x02:      /* Advertising Report */
		case 0x0b:      /* Directed Advertising Report */
		case 0x0d:      /* Extended Advertising Report */
			t->reports++;
			break;
		case 0x01:      /* Connection Complete: status next */
		case 0x0a:      /* Enhanced Connection Complete */
			if (cap[4] == 0) {
				t->connected++;
			} else {
				t->failed++;
			}
			break;
		default:
			break;
		}
		break;
	default:
		break;
	}
}

/* Whether anything was counted since `before`. */
static inline int
b2l_bt_traffic_moved(const struct b2l_bt_traffic *t, const struct b2l_bt_traffic *before)
{
	return t->commands != before->commands || t->events != before->events || t->data_out != before->data_out ||
	       t->data_in != before->data_in;
}
#endif

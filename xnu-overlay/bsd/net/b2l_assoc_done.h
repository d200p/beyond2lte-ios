/*
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * S10 port, round 133: the data of the event "a join is over", in the form of the system that reads it.
 *
 * Boot 133, the third try with a car: iOS found the car's network, asked for the join, and the radio joined (the
 * handshake's check passed, the keys were set, the link came up). iOS still wrote the join down as failed, with its
 * error for "unknown", told CarPlay so and went on to try again. Read in iOS 27.2.1's own code:
 *
 *   - the Wi-Fi framework ends a join it asked for with the data of event 9: ten records about the tries, then a
 *     tail with a status, the join's result (the numbers ASSOCIATE_RESULT gives: 1 is "joined") and a word that
 *     says the result is in the event;
 *   - in iOS 26 a record is 44 bytes, so the tail's result is at 452 and the word at 456, in 464 bytes; iOS 27 added
 *     two numbers to a record (the signal and the age), which makes it 52 bytes: the result is at 532 and the word
 *     at 536, in 544 bytes;
 *   - the framework does not look at the data's length (but for the 4 bytes of the oldest form). Given iOS 26's
 *     464 bytes, iOS 27 read its result and its word past their end: a result that is none of the known ones
 *     becomes the error "unknown".
 *
 * The tail is the same six words in both, after the ten records. Which system is asking is known from the sizes of
 * its own requests: a scan's result is 2272 bytes for iOS 26 and 2280 for iOS 27, a join 908 and 656.
 *
 * Nothing but C's own types: the host test (tests/test_wifi_assoc_done.py) compiles this file as it is.
 */
#ifndef B2L_ASSOC_DONE_H
#define B2L_ASSOC_DONE_H

#include <stddef.h>
#include <stdint.h>

#define B2L_ASSOC_DONE_IOS26            26u
#define B2L_ASSOC_DONE_IOS27            27u

#define B2L_ASSOC_DONE_TRIES            10u
#define B2L_ASSOC_DONE_TAIL             24u     /* six words: [2] a status, [3] the result, [4] "the result is here" */
#define B2L_ASSOC_DONE_MOST             544u    /* the longer of the two forms */

/* A try's record in that system's form; anything but iOS 27 is the form this port has always sent. */
static inline size_t
b2l_assoc_done_record(unsigned reader)
{
	return reader == B2L_ASSOC_DONE_IOS27 ? 52u : 44u;
}

static inline size_t
b2l_assoc_done_size(unsigned reader)
{
	return B2L_ASSOC_DONE_TRIES * b2l_assoc_done_record(reader) + B2L_ASSOC_DONE_TAIL;
}

/* Where the join's result is, and the word after it that says so. */
static inline size_t
b2l_assoc_done_result_at(unsigned reader)
{
	return B2L_ASSOC_DONE_TRIES * b2l_assoc_done_record(reader) + 12u;
}

/*
 * Which system's framework is asking, from one of its requests: `type` is Apple80211's request number, `length`
 * the size it came with. A request that says nothing leaves what was known (`reader`, 0 for "not yet").
 */
static inline unsigned
b2l_assoc_done_reader(unsigned reader, int type, uint32_t length)
{
	if (type == 11 || type == 103) {        /* a scan's result, the network joined */
		return length == 2280u ? B2L_ASSOC_DONE_IOS27 : length == 2272u ? B2L_ASSOC_DONE_IOS26 : reader;
	}
	if (type == 20) {                       /* a join */
		return length == 656u ? B2L_ASSOC_DONE_IOS27 : length == 908u ? B2L_ASSOC_DONE_IOS26 : reader;
	}
	return reader;
}

/*
 * The event's data for that system into `data`: zeroes (no try is described, no status), the result low byte
 * first and the word that says it is there. How many bytes that is; 0, and nothing written, without room.
 */
static inline size_t
b2l_assoc_done_fill(uint8_t *data, size_t room, unsigned reader, uint32_t result)
{
	const size_t size = b2l_assoc_done_size(reader), at = b2l_assoc_done_result_at(reader);

	if (data == NULL || room < size) {
		return 0;
	}
	for (size_t i = 0; i < size; i++) {
		data[i] = 0;
	}
	for (unsigned i = 0; i < 4; i++) {
		data[at + i] = (uint8_t)(result >> (8 * i));
	}
	data[at + 4] = 1;
	return size;
}

#endif /* B2L_ASSOC_DONE_H */

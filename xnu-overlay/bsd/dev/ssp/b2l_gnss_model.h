/* SPDX-License-Identifier: BSD-2-Clause
 * S10 port: the satellite side of the BCM47752 as one program may ask it (b2l_shub_gnss.h has the device, b2l_shub.c
 * the hub). Plain C, tests/test_gnss_pipe.py.
 *
 * What a request looks like and which ones there are: Scion-Project's docs/gnss.md and userland/src/gnss_chip.c, read
 * as facts; the records are those of its /dev/hakios-gnss. The hub's program does not forgive: a length that does not
 * fit the text in it (0x401) or the bytes that follow it (0x1E) ends in an assertion, and the sensors with it. So only
 * the requests the receiver's start needs go through, each one checked down to its bytes, and nothing that writes the
 * hub's memory, starts a program or moves the hub's firmware does.
 */
#ifndef B2L_GNSS_MODEL_H
#define B2L_GNSS_MODEL_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* the chip's remote calls */
#define B2L_GNSS_RPC_STREAM     0x1C            /* [u8 on]: the receiver's messages to the phone, on or off */
#define B2L_GNSS_RPC_TO_CHIP    0x1E            /* [u16 n][n bytes]: a piece of a message to the receiver */
#define B2L_GNSS_RPC_FROM_CHIP  0x1F            /* the same, from it */
#define B2L_GNSS_RPC_LOG_KIND   0x2B            /* [1][kind][u32 mask]: one kind of the hub's log on */
#define B2L_GNSS_RPC_PIN        0x34            /* [17][u8 on]: the pin of the antenna's amplifier */
#define B2L_GNSS_RPC_WORD       0x401           /* [u16 n][text and its 0, n bytes][u8 0]: a word to the receiver's engine */

/* what the program writes, one request a write(), and the records it reads back: [kind][flags][u16 id][u16 n][n bytes] */
#define B2L_GNSS_ASK_RPC        'R'             /* [u16 id][data]; its outcome comes back as an 'A' record, flags 1: the hub has it */
#define B2L_GNSS_ASK_PIECE      'E'             /* [u16 piece][u32 offset]; an 'E' record: [u32 address][u32 length][bytes], flags 0: none */
#define B2L_GNSS_ASK_SAY        'L'             /* [text]: a line for the kernel's log; never a position */
#define B2L_GNSS_GIVE_RPC       'R'             /* a call from the hub */
#define B2L_GNSS_GIVE_OUTCOME   'A'
#define B2L_GNSS_GIVE_PIECE     'E'

#define B2L_GNSS_DATA_MOST      1000u           /* of one call */
#define B2L_GNSS_ASK_MOST       (3u + B2L_GNSS_DATA_MOST)
#define B2L_GNSS_PIECE_MOST     1000u           /* of one 'E' record's bytes */
#define B2L_GNSS_SAY_MOST       160u
#define B2L_GNSS_SAYS           200u            /* lines a boot */
#define B2L_GNSS_SETTLE_MS      180000u         /* the hub's program runs this long before it is asked anything (Scion: asked for its log earlier, its calls jam) */
#define B2L_GNSS_KINDS_APART_MS 1500u           /* between two kinds of log */
#define B2L_GNSS_LOOK_MS        5u              /* the hub's line is looked at this often while the receiver is in use */

enum b2l_gnss_verdict {
	B2L_GNSS_GOOD,
	B2L_GNSS_UNKNOWN,       /* not a call the receiver's start needs */
	B2L_GNSS_SHAPE,         /* a length or a value the hub would fall over */
	B2L_GNSS_SOON,          /* a kind of log too soon after the one before */
};

/* the words the receiver's engine is told, and what they do to it */
enum b2l_gnss_word { B2L_GNSS_WORD_NONE, B2L_GNSS_WORD_START, B2L_GNSS_WORD_STOP, B2L_GNSS_WORD_OTHER };

static inline enum b2l_gnss_word
b2l_gnss_word(const uint8_t *text, size_t bytes)
{
	static const struct { const char *text; enum b2l_gnss_word word; } words[] = {
		{ "gnss_start", B2L_GNSS_WORD_START },
		{ "gnss_stop", B2L_GNSS_WORD_STOP },
		{ "disable_indoor", B2L_GNSS_WORD_OTHER },
		{ "enable_log_to_host_LOG_INFO_Overwrite", B2L_GNSS_WORD_OTHER },
	};

	for (size_t w = 0; w < sizeof(words) / sizeof(words[0]); w++) {
		size_t i = 0;

		while (i < bytes && words[w].text[i] != '\0' && (uint8_t)words[w].text[i] == text[i]) {
			i++;
		}
		if (i + 1 == bytes && words[w].text[i] == '\0' && text[i] == 0) {
			return words[w].word;
		}
	}
	return B2L_GNSS_WORD_NONE;
}

/* one call to the hub: `since_kind_ms` is the time since a kind of its log was last switched on */
static inline enum b2l_gnss_verdict
b2l_gnss_check(uint16_t id, const uint8_t *d, size_t n, uint64_t since_kind_ms)
{
	const size_t told = n >= 2 ? (size_t)(d[0] | d[1] << 8) : 0;

	switch (id) {
	case B2L_GNSS_RPC_STREAM:
		return n == 1 && d[0] <= 1 ? B2L_GNSS_GOOD : B2L_GNSS_SHAPE;
	case B2L_GNSS_RPC_PIN:
		return n == 2 && d[0] == 17 && d[1] <= 1 ? B2L_GNSS_GOOD : B2L_GNSS_SHAPE;
	case B2L_GNSS_RPC_TO_CHIP:
		return n >= 3 && n <= B2L_GNSS_DATA_MOST && told == n - 2 ? B2L_GNSS_GOOD : B2L_GNSS_SHAPE;
	case B2L_GNSS_RPC_LOG_KIND:
		/* the four the receiver's start is followed with; others flood the link (0x0c), or are not known */
		if (n != 6 || d[0] != 1 || (d[1] != 0x0e && d[1] != 0x16 && d[1] != 0x4f && d[1] != 0x97)) {
			return B2L_GNSS_SHAPE;
		}
		return since_kind_ms < B2L_GNSS_KINDS_APART_MS ? B2L_GNSS_SOON : B2L_GNSS_GOOD;
	case B2L_GNSS_RPC_WORD:
		return n >= 4 && told == n - 3 && d[n - 1] == 0 && b2l_gnss_word(d + 2, told) != B2L_GNSS_WORD_NONE ? B2L_GNSS_GOOD : B2L_GNSS_SHAPE;
	default:
		return B2L_GNSS_UNKNOWN;
	}
}

/* what comes back, kept until it is read; a record that does not fit is left out whole and counted */
#define B2L_GNSS_RING           (64u * 1024u)
struct b2l_gnss_queue {
	uint32_t in, out, lost;
	uint8_t bytes[B2L_GNSS_RING];
};

static inline uint32_t
b2l_gnss_waits(const struct b2l_gnss_queue *q)
{
	return q->in - q->out;
}

static inline void
b2l_gnss_put(struct b2l_gnss_queue *q, const uint8_t *p, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		q->bytes[q->in++ % B2L_GNSS_RING] = p[i];
	}
}

/* a record of two parts; false: no room */
static inline bool
b2l_gnss_record(struct b2l_gnss_queue *q, uint8_t kind, uint8_t flags, uint16_t id, const uint8_t *a, uint16_t an, const uint8_t *b, uint16_t bn)
{
	const uint16_t n = (uint16_t)(an + bn);
	const uint8_t head[6] = { kind, flags, (uint8_t)id, (uint8_t)(id >> 8), (uint8_t)n, (uint8_t)(n >> 8) };

	if (B2L_GNSS_RING - b2l_gnss_waits(q) < sizeof(head) + n) {
		q->lost++;
		return false;
	}
	b2l_gnss_put(q, head, sizeof(head));
	b2l_gnss_put(q, a, an);
	b2l_gnss_put(q, b, bn);
	return true;
}

static inline size_t
b2l_gnss_take(struct b2l_gnss_queue *q, uint8_t *to, size_t most)
{
	size_t n = 0;

	while (n < most && q->out != q->in) {
		to[n++] = q->bytes[q->out++ % B2L_GNSS_RING];
	}
	return n;
}
#endif

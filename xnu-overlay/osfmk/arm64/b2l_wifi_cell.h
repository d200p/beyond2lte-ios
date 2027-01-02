/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef B2L_WIFI_CELL_H
#define B2L_WIFI_CELL_H
/*
 * S10 port, round 182: whether this chip can take part in Apple's direct link (AWDL), which AirDrop goes over, though its firmware
 * does not know it ("awdl": -23, boot 200). A trial asked for over the cable ("airdrop" on the USB console), nothing by itself.
 *
 * The link is made of two things any 802.11 station has. What its stations tell one another (who they are, when they listen and on
 * which channel, whose clock counts) are vendor action frames to everybody, about nine a second; the data are plain data frames with
 * neither "to" nor "from" a network. Both carry one fixed address in the network's place, 00:25:00:ff:94:73. Others (OWL, Owly) take
 * part with cards that have an ad-hoc mode: a cell with that very address, on one channel all the time, makes the card hear the frames
 * and acknowledge what is for it. The stock driver for this chip knows how to start such a cell with an address of its choosing and how
 * to send an action frame ("actframe"); whether the firmware does both with these is what the trial finds out.
 *
 * Here, apart from the chip: the names of the questions, the two frames a station tells of itself with, and what is read of the
 * others'. The layouts are Owly's specification's (github.com/t4t5/owly, docs/SPEC.md 3.2 to 3.4, MIT; docs/third-party.md). A station
 * that stays on one channel cannot follow another's clock, so ours claims a metric above what Apple's devices claim (up to some 520) and
 * they follow: their frames then name us as their master, which is the proof that they hear us.
 *
 * Nothing here is logged: the driver says counts, channels and levels, never an address or a name. tests/test_wifi_cell.py.
 */
#define B2L_CELL_TU_US          1024u
#define B2L_CELL_EVERY_US       (110u * B2L_CELL_TU_US) /* from one frame of ours to the next */
#define B2L_CELL_METRIC         1000u
#define B2L_CELL_COUNTER        1000u
#define B2L_CELL_PEERS          12u
#define B2L_CELL_FRAME_MOST     320u
#define B2L_CELL_ACTION_HEAD    52u             /* wl_af_params_v2 with wl_action_frame_v2 in it */
#define B2L_CELL_SECONDS_MOST   60u

enum { B2L_CELL_ASK = 1, B2L_CELL_OPEN = 2, B2L_CELL_LISTEN = 4, B2L_CELL_SEND = 8 };   /* what the trial is to do */

static const uint8_t b2l_cell_bssid[6] = { 0x00, 0x25, 0x00, 0xff, 0x94, 0x73 };

struct b2l_cell_peer {
    uint8_t address[6], version, device;        /* device: 1 a Mac, 2 an iPhone or iPad, 8 a TV; 0: not said yet */
    uint8_t follows, slots;                     /* names us as its master; of its 16 slots, those on our channel */
    int rssi;
    unsigned frames, mif;
    uint32_t metric;
};

struct b2l_cell {
    uint8_t self[6];
    unsigned channel;
    unsigned action, others, malformed, psf, mif;       /* events 75; not Apple's; not read; the two kinds */
    unsigned peers, crowd;                              /* stations kept; frames of stations there was no room for */
    struct b2l_cell_peer peer[B2L_CELL_PEERS];
};

/* A channel 20 MHz wide as the firmware writes it (b2l_wifi_chanspec.h). Apple's stations meet on these three. */
static inline unsigned
b2l_cell_chanspec(unsigned channel)
{
    return channel == 6 ? 0x1000u | 6u : channel == 44 || channel == 149 ? 0xd000u | channel : 0;
}

static inline uint8_t *
b2l_cell_put(uint8_t *p, uint32_t value, unsigned bytes)
{
    for (unsigned i = 0; i < bytes; i++) *p++ = (uint8_t)(value >> 8 * i);
    return p;
}

static inline uint32_t
b2l_cell_get(const uint8_t *p, unsigned bytes)
{
    uint32_t v = 0;
    for (unsigned i = 0; i < bytes; i++) v |= (uint32_t)p[i] << 8 * i;
    return v;
}

/* A record: its type and length are written by b2l_cell_close once its end is known. */
static inline uint8_t *
b2l_cell_close(uint8_t *record, uint8_t type, uint8_t *end)
{
    record[0] = type;
    b2l_cell_put(record + 1, (uint32_t)(end - record - 3), 2);
    return end;
}

/* The sixteen slots, all on the one channel we stay on. */
static inline uint8_t *
b2l_cell_slots(uint8_t *p, unsigned channel)
{
    *p++ = 15;                                  /* sixteen slots */
    *p++ = 3;                                   /* each a channel and its operating class */
    *p++ = 0;
    *p++ = 3;                                   /* four windows a slot */
    p = b2l_cell_put(p, 0xffff, 2);
    for (unsigned i = 0; i < 16; i++) {
        *p++ = (uint8_t)channel;
        *p++ = channel <= 14 ? 0x51 : 0x80;
    }
    return p;
}

/*
 * What we say of ourselves: the short form (mif 0), or the long one with a name, without which nobody takes a station for one. now_us: our
 * clock, the link's too as long as we are its master; a window is 16 TU, a slot four of them. Returns the length, 0: no room or a
 * channel that is not one of the three.
 */
static inline unsigned
b2l_cell_frame(uint8_t *out, unsigned room, const uint8_t self[6], unsigned channel, uint64_t now_us, int mif, const char country[2])
{
    const uint64_t tu = now_us / B2L_CELL_TU_US;
    const uint32_t stamp = (uint32_t)now_us;
    uint8_t *p = out, *r;

    if (room < B2L_CELL_FRAME_MOST || !b2l_cell_chanspec(channel)) return 0;
    static const uint8_t head[6] = { 127, 0x00, 0x17, 0xf2, 8, 0x10 };
    memcpy(p, head, 6);
    p += 6;
    *p++ = mif ? 3 : 0;
    *p++ = 0;
    p = b2l_cell_put(p, stamp, 4);              /* when it goes out, and when it was to */
    p = b2l_cell_put(p, stamp, 4);

    r = p;                                      /* 4: the clock */
    p += 3;
    *p++ = (uint8_t)channel;
    p = b2l_cell_put(p, (uint32_t)(64 - tu % 64), 2);
    *p++ = (uint8_t)channel;
    *p++ = 0;
    p = b2l_cell_put(p, 16, 2);
    p = b2l_cell_put(p, 110, 2);
    p = b2l_cell_put(p, 0x1800, 2);
    p = b2l_cell_put(p, 16, 2);
    p = b2l_cell_put(p, 16, 2);
    p = b2l_cell_put(p, (uint32_t)(16 - tu % 16), 2);
    p = b2l_cell_put(p, 0x03030303, 4);
    memcpy(p, self, 6);
    p += 6;
    *p++ = 4;
    *p++ = 0;
    p = b2l_cell_put(p, (uint32_t)(tu / 16), 2);
    p = b2l_cell_put(p, 0, 2);
    p = b2l_cell_slots(p, channel);
    p = b2l_cell_put(p, 0, 2);
    b2l_cell_close(r, 4, p);

    r = p;                                      /* 5: whose clock counts, as it was said first */
    p = b2l_cell_put(p + 3, 0, 4);
    *p++ = 0;
    memcpy(p, self, 6);
    p += 6;
    p = b2l_cell_put(p, B2L_CELL_METRIC, 4);
    p = b2l_cell_put(p, B2L_CELL_METRIC, 4);
    p = b2l_cell_put(p, 0, 2);
    b2l_cell_close(r, 5, p);

    r = p;                                      /* 18: where we are in each slot */
    p = b2l_cell_slots(p + 3, channel);
    p = b2l_cell_put(p, 0, 3);
    b2l_cell_close(r, 18, p);

    r = p;                                      /* 24: whose clock counts, as it is said now */
    p += 3;
    memcpy(p, self, 6);
    memcpy(p + 6, self, 6);
    p += 12;
    p = b2l_cell_put(p, B2L_CELL_COUNTER, 4);
    p = b2l_cell_put(p, 0, 4);
    p = b2l_cell_put(p, B2L_CELL_METRIC, 4);
    p = b2l_cell_put(p, B2L_CELL_METRIC, 4);
    p = b2l_cell_put(p, 0, 4);
    p = b2l_cell_put(p, 0, 4);
    p = b2l_cell_put(p, B2L_CELL_COUNTER, 4);
    b2l_cell_close(r, 24, p);

    r = p;                                      /* 6: services: none */
    memset(p + 3, 0, 9);
    p += 12;
    b2l_cell_close(r, 6, p);

    r = p;                                      /* 7: the rates: one stream, 20 MHz */
    p = b2l_cell_put(p + 3, 0, 2);
    p = b2l_cell_put(p, 0x000c, 2);
    *p++ = 0x17;
    *p++ = 0xff;
    p = b2l_cell_put(p, 0, 2);
    b2l_cell_close(r, 7, p);

    if (mif) {
        r = p;                                  /* 16: the name, "b2l" of .local: the phone's own is not said */
        p += 3;
        *p++ = 3;
        *p++ = 3;
        memcpy(p, "b2l", 3);
        p += 3;
        *p++ = 0xc0;
        *p++ = 0x0c;
        b2l_cell_close(r, 16, p);
    }

    r = p;                                      /* 12: the country, the channels to meet on, our address */
    p = b2l_cell_put(p + 3, 0x0304, 2);
    *p++ = (uint8_t)country[0];
    *p++ = (uint8_t)country[1];
    *p++ = 0;
    p = b2l_cell_put(p, channel == 6 ? 1 : channel == 44 ? 2 : 4, 2);
    memcpy(p, self, 6);
    p += 6;
    b2l_cell_close(r, 12, p);

    r = p;                                      /* 21: the protocol's version, and what we are: an iPhone */
    p += 3;
    *p++ = 0x40;
    *p++ = 2;
    b2l_cell_close(r, 21, p);
    return (unsigned)(p - out);
}

/* The head "actframe" wants before a frame of so many bytes: on this channel, for everybody, staying so many ms. */
static inline void
b2l_cell_action_head(uint8_t *h, unsigned channel, unsigned dwell_ms, uint32_t id, unsigned frame_bytes)
{
    memset(h, 0, B2L_CELL_ACTION_HEAD);
    b2l_cell_put(h, 2, 2);                      /* the form's version and whole length */
    b2l_cell_put(h + 2, B2L_CELL_ACTION_HEAD + frame_bytes, 2);
    b2l_cell_put(h + 4, b2l_cell_chanspec(channel), 4);
    b2l_cell_put(h + 8, dwell_ms, 4);
    memcpy(h + 12, b2l_cell_bssid, 6);
    b2l_cell_put(h + 22, 32 + frame_bytes, 2);  /* of the frame with its own head, and where it begins after that */
    b2l_cell_put(h + 24, 32, 2);
    memset(h + 26, 0xff, 6);
    b2l_cell_put(h + 32, id, 4);
    b2l_cell_put(h + 50, frame_bytes, 2);
}

/* Of a station's slots, those on this channel; -1: not a list of slots as known. */
static inline int
b2l_cell_slots_on(const uint8_t *v, unsigned bytes, unsigned channel)
{
    const unsigned each = bytes >= 6 ? v[1] == 0 ? 1 : v[1] == 1 || v[1] == 3 ? 2 : 0 : 0;
    int on = 0;

    if (!each || v[0] != 15 || bytes < 6 + 16 * each) return -1;
    for (unsigned i = 0; i < 16; i++) on += v[6 + i * each + (v[1] == 1)] == channel;
    return on;
}

/*
 * One action frame that came in, from its category on. 1: Apple's and read; 0: another's; -1: Apple's, but not as known. What a
 * station said before something broken in its frame is not taken.
 */
static inline int
b2l_cell_heard(struct b2l_cell *c, const uint8_t from[6], int rssi, const uint8_t *f, unsigned bytes)
{
    struct b2l_cell_peer now;
    unsigned at = 16, k;

    if (bytes < 5 || f[0] != 127 || f[1] != 0x00 || f[2] != 0x17 || f[3] != 0xf2 || f[4] != 8) {
        c->others++;
        return 0;
    }
    if (bytes < 16 || (f[6] != 0 && f[6] != 3)) {
        c->malformed++;
        return -1;
    }
    for (k = 0; k < c->peers && memcmp(c->peer[k].address, from, 6) != 0; k++) { }
    if (k < c->peers) {
        now = c->peer[k];
    } else {
        memset(&now, 0, sizeof(now));
        memcpy(now.address, from, 6);
        now.rssi = -128;
    }
    while (at + 3 <= bytes) {
        const unsigned type = f[at], length = b2l_cell_get(f + at + 1, 2);
        const uint8_t *v = f + at + 3;

        if (length > bytes - at - 3) break;
        if (type == 21 && length >= 2) {
            now.version = v[0];
            now.device = v[1];
        } else if (type == 24 && length >= 24) {
            now.follows = !memcmp(v, c->self, 6);
            now.metric = b2l_cell_get(v + 20, 4);
        } else if (type == 18) {
            const int on = b2l_cell_slots_on(v, length, c->channel);

            if (on >= 0) now.slots = (uint8_t)on;
        }
        at += 3 + length;
    }
    for (; at < bytes && f[at] == 0 && bytes - at < 3; at++) { }        /* some end with one or two zeroes */
    if (at != bytes) {
        c->malformed++;
        return -1;
    }
    if (f[6] == 3) c->mif++;
    else c->psf++;
    now.frames++;
    now.mif += f[6] == 3;
    if (rssi > now.rssi) now.rssi = rssi;
    if (k == c->peers) {
        if (k == B2L_CELL_PEERS) {
            c->crowd++;
            return 1;
        }
        c->peers++;
    }
    c->peer[k] = now;
    return 1;
}

/*
 * The firmware's event 75, an action frame with its reception before it: the event's own head (big-endian, as all of it) is at byte 24
 * of the packet, its data at 72. Two forms of the reception are known, 16 and 24 bytes long; the frame comes from its category on, and
 * one with its 802.11 head is taken too.
 */
static inline int
b2l_cell_event(struct b2l_cell *c, const uint8_t *packet, unsigned length)
{
    const uint8_t *m = packet + 24, *d = packet + 72;
    unsigned bytes, head;

    c->action++;
    if (length < 72 + 16) {
        c->malformed++;
        return -1;
    }
    bytes = (unsigned)m[20] << 24 | (unsigned)m[21] << 16 | (unsigned)m[22] << 8 | m[23];
    const unsigned version = (unsigned)(d[0] << 8 | d[1]);
    head = version == 1 ? 16 : version == 2 ? 24 : 0;
    if (!head || bytes > length - 72 || bytes < head) {
        c->malformed++;
        return -1;
    }
    const uint8_t *r = d + (version == 1 ? 4 : 8);
    const int rssi = (int)((uint32_t)r[0] << 24 | (uint32_t)r[1] << 16 | (uint32_t)r[2] << 8 | r[3]);
    d += head;
    bytes -= head;
    if (bytes > 24 + 5 && d[0] == 0xd0 && d[24] == 127) {
        d += 24;
        bytes -= 24;
    }
    return b2l_cell_heard(c, m + 24, rssi, d, bytes);
}
#endif /* B2L_WIFI_CELL_H */

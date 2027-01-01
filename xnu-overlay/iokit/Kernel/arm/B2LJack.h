/* SPDX-License-Identifier: BSD-2-Clause
 * The headphone jack, for iOS: the kernel's side of /dev/hakios-jack and /dev/hakios-phones (bsd/kern/b2l_jack_dev.h).
 * Part of B2LSound.cpp, after B2LMic.h, whose codec it shares. Written for the S10 port, round 151; the registers' places
 * and values are facts of the CS47L93 and of this phone (its device tree, Samsung's published kernel and mixer settings:
 * read, nothing copied). docs/audio-bringup.md, "The headphone jack".
 *
 * WHAT IT DOES. It knows whether something is in the jack and whether it has a microphone, tells the plug-in
 * (userspace/hakios-audio), which shows iOS a pair of headphones or a headset then, plays what iOS sends there, and gives
 * iOS the three buttons of a headset. The headset's microphone is B2LMic.h's.
 *
 * THE WATCH. The codec watches its two jack pins (its "clamp": both low is a plug all the way in) with its core off, and
 * pulls a line to the processor low when that changes, as on Android. The line is on the pin bank that B2LInput.cpp reads
 * for the volume keys anyway, so watching it costs nothing: b2l_jack_line(). That the line gets here is tried once, without
 * a plug: the codec has something to say each time it starts, and is let say it. If it does not get here, the codec is asked
 * instead, every two seconds while the display is on (some 20 ms of its core each time).
 *
 * THE SOUND. ABOX's second reader, RDMA1 -> SPUS 1 -> SIFS1 -> UAIF0 -> the codec's AIF1 -> its output 2 (HPOUT2, where
 * this phone's jack is), 48 kHz, 2 x 16 bits: a way of its own, the loudspeakers' is not touched. The output's level is
 * Samsung's for headphones of 14 to 25 ohm, 5.5 dB under full scale: how many ohm are in the jack is not measured.
 *
 * THE FIRST TIME of a kernel both the watch and the sound run under a mark on the disk (bsd/dev/b2l_try.h): a kernel that
 * hung there twice leaves them alone. Nothing at all happens before the plug-in opens /dev/hakios-jack.
 *
 * Round 171: how many ohm there are is measured each time something goes in (b2l_phones_load.h), and sets the level and the
 * output's thresholds; and the codec's line gets here, now that the codec is told to say only what is wanted.
 *
 * Not done: water in the jack (Samsung measures for it; here a wet jack is a plug), a call's own settings.
 *
 * Boot arguments: b2l_jack=0 no jack (no devices either), 1 the watch and the headphones (the default), 2 the same without the
 * line (only asked). Log lines start with "B2L JACK:".
 */
#ifndef B2L_JACK_H
#define B2L_JACK_H
#include "b2l_phones_load.h"

extern "C" bool b2l_try_begin(const char *path);        /* bsd/dev/b2l_try.c; never with a lock held */
extern "C" void b2l_try_end(const char *path);
extern "C" int b2l_fb_display_is_off(void);
extern "C" void b2l_sleep_end(const char *why);          /* B2LSleep.h: iOS is told while it is awake */
extern "C" void b2l_hid_key(int key, int down);         /* hid/B2LHID.cpp: 1 volume up, 2 down, 4 the headset's play/pause */

#define B2L_JACK_MARK           "/usr/local/lib/.b2l-jack"
#define B2L_JACK_PHONES_MARK    "/usr/local/lib/.b2l-phones"

/* the codec */
#define B2L_JACK_CLK32K         0x0100u     /* its 32 kHz: on [6], from [1:0] its second clock pin (1) or its own clock (2) */
#define B2L_JACK_CLAMP          0x02c6u     /* mode [3:0]; [4] the microphone's pin is held down whatever the clamp says */
#define B2L_JACK_DET_MODE       0x02a2u     /* [15]: measure once, into 0x2ab */
#define B2L_JACK_DET            0x02a3u     /* on [0] */
#define B2L_JACK_DET_LEVEL      0x02a5u     /* STS [0], VALID [1], one of nine levels [10:2] */
#define B2L_JACK_DET_ADC        0x02abu     /* [6:0] */
#define B2L_JACK_DET_EVENT      0x1805u     /* [8]: a measure is there */
#define B2L_JACK_RAW            0x1886u     /* [4]: the clamp has let go: nothing in the jack */
#define B2L_JACK_EVENT          0x1806u
#define B2L_JACK_OUTPUTS        0x000cu     /* 0x0400: output 2's two sides */
#define B2L_JACK_LEVEL          0x75u       /* 0x80 is 0 dB, half a dB a step: Samsung's 0x70, and 5 for 14 to 25 ohm: when the ohms are not known */
#define B2L_JACK_HPD_PINS       0x0299u     /* which pins: ground [2:0], sense [7:4], force [11:8], output [14:12]; [15] the outputs held off */
#define B2L_JACK_HPD            0x029bu     /* go [0], range [10:9] */
#define B2L_JACK_HPD_LEVEL      0x029cu     /* done [15], half ohms [14:0] */
#define B2L_JACK_HPD_DAC        0x029du
/* the codec's line to the processor: gpa2-2 */
#define B2L_JACK_LINE_PA        0x15850000u
#define B2L_JACK_LINE_DAT       0x0044u
#define B2L_JACK_LINE_BIT       0x4u
/* ABOX: RDMA1, and the part of the shared registers that is SPUS 1's, SIFS1's and UAIF0's speaker side */
#define B2L_JACK_X_RDMA1        0x1100u
#define B2L_JACK_X_SBANK        0x0224u
#define B2L_JACK_X_SPUS0        0x0200u     /* SPUS 1: [9:5] all 0 is RDMA1 in, SIFS1 out, no rate converter */
#define B2L_JACK_X_SPUS1        0x0204u     /* SIFS1 from [14:12] */
#define B2L_JACK_X_SIFS1_CNT    0x0294u
#define B2L_JACK_X_ROUTE0       0x0040u     /* UAIF0's speaker side from [3:0]: 2 is SIFS1 */
#define B2L_JACK_PERIOD_BYTES   3840u
#define B2L_JACK_RING_BYTES     (16u * B2L_JACK_PERIOD_BYTES)   /* 320 ms */
#define B2L_JACK_RING_FRAMES    (B2L_JACK_RING_BYTES / 4)
#define B2L_JACK_LEAD           2048u       /* as the loudspeakers' */
#define B2L_JACK_GUARD          512u
#define B2L_JACK_LAG            256u
/* its life */
#define B2L_JACK_STEP_MS        50u         /* while it plays: what was played is wiped (the ring holds 320), the jack and the buttons looked at every other time */
#define B2L_JACK_SETTLE_MS      60u         /* a plug going in scrapes along the contacts: three looks alike, so far apart */
#define B2L_JACK_ASK_MS         2000u       /* the line has never spoken yet: asked instead, while the display is on */
#define B2L_JACK_DOWN_MS        300u        /* the line down for so long, and nobody has looked: a look */
#define B2L_JACK_VAIN_MOST      8u          /* so many looks for its sake that found nothing new, and it is not believed for a minute */
#define B2L_JACK_CHECK_MS       60000u      /* it has: a look now and then all the same */
#define B2L_JACK_IN_MS          3000u       /* in, and nothing plays */
#define B2L_JACK_LINGER_MS      3000u       /* the output stays on after the last player went */
#define B2L_JACK_BUTTONS_MS     120000u     /* ...and with a headset, whose button is what makes it play again */
#define B2L_JACK_AGAIN_MS       5000u
#define B2L_JACK_FAILS_MOST     3u
#define B2L_JACK_MIC_OHMS       1258u       /* Samsung's: less than this on the microphone's contact is a button, or no microphone */

struct b2l_jack {
    IOLock *lock;                       /* the state; never held over the hardware's waits */
    IOSimpleLock *ring_lock;
    int mode;
    bool thread, start, armed, dead, no_sound;
    volatile bool rang;                 /* the line has fallen since the last look */
    volatile bool looking;              /* a look has the codec's core on: what the line does meanwhile is its doing */
    volatile uint8_t *pins;
    bool line_low, line_known, line_works, line_said;
    bool in, has_mic, seen_in;          /* what iOS is told; and what the last look saw */
    unsigned alike;
    uint32_t gen;                       /* of what iOS is told */
    uint32_t rings, looks, fails, in_vain, vain, vain_said;
    uint64_t rang_ms, woke_ms;
    bool want, up;                      /* somebody plays; the output is on */
    uint64_t left_ms, looked_ms, in_ms;
    unsigned turn;
    int key, key_seen;                  /* the button held down, and what the last look saw; -1 none */
    bool detecting, said;
    uint8_t level, stage;               /* what the ohms of this pair ask for */
    bool shorted;
    int32_t load;                       /* hundredths of an ohm; -1 not known */
    uint64_t loaded_ms;
    uint8_t told;                       /* the watch's registers, the supply's: said once each */
    /* the ring */
    void *mem;
    int16_t *ring;
    uint64_t pa;
    uint32_t wpos, zpos, wahead;
    bool wvalid, flowing;
    uint64_t played, lost, resyncs;
    uint32_t save_spus0, save_spus1, save_route0, save_sbank, save_cnt;
    bool path;
};
static struct b2l_jack b2l_jack = { .key = -1, .key_seen = -1, .level = B2L_JACK_LEVEL, .stage = 1, .load = -1 };

/* ---- what the codec is told each time its core comes on ---- */
static const struct b2l_mic_reg b2l_jack_watched[] = {
    { B2L_JACK_CLK32K, 0x0043, 0x0041, 0 },
    { 0x02c8, 0x000f, 0x0003, 0 },              /* its switch between the jack's ground and microphone contacts: by the clamp */
    { B2L_JACK_CLAMP, 0x001f, 0x0018, 0 },      /* both jack pins low is a plug; the microphone's pin held down until it is wanted */
    { 0x1a06, 0x0015, 0x0000, 0 },              /* no wait of its own: that takes a clock, and the looks here do it */
    { B2L_JACK_DET_MODE, 0x80f7, 0x0001, 0 },   /* the microphone's contact against the ground beside it */
    { B2L_JACK_DET, 0xfff3, 0x1742, 0 },        /* fed by MICBIAS2A, every 64th of a second or so, off */
    { 0x02a4, 0x00ff, 0x009f, 0 },              /* five levels for the buttons: 116, 173, 321, 752, 1257 ohm */
    { 0x02a9, 0x3f3f, 0x252b, 0 }, { 0x02a8, 0x3f3f, 0x333c, 0 }, { 0x02a7, 0x3f3f, 0x3f3f, 0 }, { 0x02a6, 0x3f3f, 0x3f3f, 0 },
    { 0x0299, 0x0007, 0x0001, 0 }, { 0x041a, 0x0007, 0x0001, 0 },       /* the headphones' ground is beside the microphone's */
    { 0x1840, 0x0080, 0x0080, 0 },              /* its line: not for having started, */
    { 0x1846, 0x0030, 0x0000, 0 },              /* only for the clamp, either way: all the others are shut before this table (a bit that the
                                                 * chip has not reads 0: asked for here, it kept the jack dead from round 171 to 178) */
    { 0x02d3, 0x0003, 0x0003, 2 },              /* and both jack pins looked at */
};
/* Registers one after the other in one word on the wires, as the chip takes them. */
static void b2l_jack_many(struct b2l_mic *c, uint32_t reg, uint16_t *v, unsigned n, bool read)
{
    b2l_aud_bits(c->p0, B2L_MIC_GPP0 + 4, 1u << B2L_MIC_CS, 0);
    IODelay(1);
    const uint32_t address = reg | (read ? 0x80000000u : 0);
    for (int i = 3; i >= 0; i--) (void)b2l_mic_byte(c->p0, (uint8_t)(address >> (8 * i)));
    (void)b2l_mic_byte(c->p0, 0);
    (void)b2l_mic_byte(c->p0, 0);
    for (unsigned i = 0; i < n; ++i) {
        const uint8_t high = b2l_mic_byte(c->p0, read ? 0 : (uint8_t)(v[i] >> 8)), low = b2l_mic_byte(c->p0, read ? 0 : (uint8_t)v[i]);
        if (read) v[i] = (uint16_t)(high << 8 | low);
    }
    b2l_aud_bits(c->p0, B2L_MIC_GPP0 + 4, 1u << B2L_MIC_CS, 1u << B2L_MIC_CS);
    IODelay(1);
}
/*
 * Round 171. In 127 tries out of 127 the line was low before anybody had said anything, and so the jack was asked every two seconds
 * (20 ms of the codec's core each). It was not the wire: the chip begins with a good many of its events let through (its clocks', its
 * outputs', its own switches'), and any one of them, once, holds the line down until it is taken back. Nobody did. Stock shuts them
 * all, takes them all back, and lets through what it wants: here the clamp alone, which the table below opens.
 */
#define B2L_JACK_EVENTS         0x1800u
#define B2L_JACK_MASKS          0x1840u
#define B2L_JACK_EVENTS_N       33u
static void b2l_jack_hear_out(struct b2l_mic *c)        /* everything it has said, taken back */
{
    uint16_t v[B2L_JACK_EVENTS_N];
    b2l_jack_many(c, B2L_JACK_EVENTS, v, B2L_JACK_EVENTS_N, true);
    b2l_jack_many(c, B2L_JACK_EVENTS, v, B2L_JACK_EVENTS_N, false);
}
static void b2l_jack_shut_up(struct b2l_mic *c)
{
    uint16_t v[B2L_JACK_EVENTS_N];
    for (unsigned i = 0; i < B2L_JACK_EVENTS_N; ++i) v[i] = 0xffff;
    b2l_jack_many(c, B2L_JACK_MASKS, v, B2L_JACK_EVENTS_N, false);
}
static bool b2l_jack_steps(struct b2l_mic *c, uint8_t bit, const char *what, const struct b2l_mic_reg *r, unsigned n)
{
    const bool was = c->said;
    c->said = (b2l_jack.told & bit) != 0;
    const bool ok = b2l_mic_steps(c, what, r, n);
    c->said = was;
    if (ok) b2l_jack.told |= bit;
    return ok;
}
static bool b2l_jack_watch(struct b2l_mic *c)
{
    b2l_jack.detecting = false;
    b2l_jack_shut_up(c);
    const unsigned n = sizeof(b2l_jack_watched) / sizeof(b2l_jack_watched[0]), half = n / 2;        /* (two lines of the log) */
    return b2l_jack_steps(c, 1, "jack", b2l_jack_watched, half) && b2l_jack_steps(c, 2, "jack too", b2l_jack_watched + half, n - half);
}
/* How it is now. The line is let back up first: a change after this look makes it fall again. */
static bool b2l_jack_is_in(struct b2l_mic *c)
{
    b2l_mic_write(c, B2L_JACK_EVENT, 0x003f);
    return (b2l_mic_read(c, B2L_JACK_RAW) & 0x0010u) == 0;
}
/* The same, once it says the same twice: the core has only just come on. */
static bool b2l_jack_settled(struct b2l_mic *c)
{
    bool in = b2l_jack_is_in(c);
    for (unsigned i = 0; i < 6; ++i) {
        b2l_mic_rest(c, 4);
        const bool again = b2l_jack_is_in(c);
        if (again == in) break;
        in = again;
    }
    return in;
}
static void b2l_jack_wake(struct b2l_jack *j)
{
    IOLockLock(j->lock);
    j->rang = true;
    j->woke_ms = b2l_mic_clock();
    IOLockWakeup(j->lock, (void *)(uintptr_t)&j->rang, false);
    IOLockUnlock(j->lock);
}
/* The line back up before the core goes off, and what changed meanwhile not lost. */
static void b2l_jack_hush(struct b2l_mic *c)
{
    if (b2l_mic_read(c, B2L_JACK_CLK32K) & 2u) b2l_mic_write(c, B2L_JACK_CLK32K, 0x0041);
    b2l_jack_hear_out(c);
    if (b2l_jack_is_in(c) != b2l_jack.seen_in && b2l_jack.armed) b2l_jack_wake(&b2l_jack);
}
/* Does the line get to the processor? The codec's core has just come on, and "I have started" stands in it unread. */
static bool b2l_jack_line_try(struct b2l_jack *j, struct b2l_mic *c)
{
    if (!j->pins) j->pins = (volatile uint8_t *)ml_io_map(B2L_JACK_LINE_PA, 0x1000);
    if (!j->pins) return false;
    const uint16_t mask = b2l_mic_read(c, 0x1840);
    uint16_t said[B2L_JACK_EVENTS_N];
    /* the clamp's event of its own switching on is taken back, and what stands is said, should the line be low all the same; "I have
     * started" is left where it is: it is what speaks here */
    b2l_mic_write(c, B2L_JACK_EVENT, 0x003f);
    IODelay(200);
    b2l_jack_many(c, B2L_JACK_EVENTS, said, B2L_JACK_EVENTS_N, true);
    const uint16_t had = said[0];
    const uint32_t rest = b2l_aud_rd(j->pins, B2L_JACK_LINE_DAT);
    b2l_mic_write(c, 0x1840, (uint16_t)(mask & ~0x0080u));
    IODelay(200);
    const uint32_t says = b2l_aud_rd(j->pins, B2L_JACK_LINE_DAT);
    b2l_mic_write(c, 0x1800, 0x0080);
    IODelay(200);
    const uint32_t after = b2l_aud_rd(j->pins, B2L_JACK_LINE_DAT);
    b2l_mic_write(c, 0x1840, mask);
    const bool ok = (rest & B2L_JACK_LINE_BIT) && !(says & B2L_JACK_LINE_BIT) && (after & B2L_JACK_LINE_BIT);
    b2l_diag_record("B2L JACK: the codec's line, tried: %u at rest, %u when it speaks, %u after (events %04x): %s\n",
        (rest & B2L_JACK_LINE_BIT) != 0, (says & B2L_JACK_LINE_BIT) != 0, (after & B2L_JACK_LINE_BIT) != 0, had,
        ok ? "it gets here" : "it does NOT get here");
    if (!(rest & B2L_JACK_LINE_BIT)) {
        struct b2l_aud_txt t = { {0}, 0 };
        b2l_aud_ts(&t, "B2L JACK: low before that; it had said");
        for (unsigned i = 0; i < B2L_JACK_EVENTS_N; ++i)
            if (said[i]) { b2l_aud_ts(&t, " "); b2l_aud_tx(&t, B2L_JACK_EVENTS + i, 4); b2l_aud_ts(&t, ":"); b2l_aud_tx(&t, said[i], 4); }
        b2l_aud_ts(&t, "\n");
        b2l_diag_record("%s", t.s);
    }
    return ok;
}

/* ---- the headset's microphone: its supply, whether there is one, and its buttons. The codec's clock is on. ---- */
static bool b2l_jack_bias(struct b2l_mic *c)
{
    /* MICVDD 3.0 V, then MICBIAS2: 2.8 V, external capacitor, a slow start (the device tree's), to the jack */
    static const struct b2l_mic_reg on[] = {
        { 0x0213, 0x07e0, 0x0480, 0 }, { 0x0200, 0x0003, 0x0001, 3 }, { 0x0219, 0x81eb, 0x81a9, 0 }, { 0x021e, 0x0003, 0x0003, 5 },
        { B2L_JACK_CLK32K, 0x0043, 0x0042, 0 }, { B2L_JACK_CLAMP, 0x0010, 0x0000, 0 },
    };
    return b2l_jack_steps(c, 4, "headset's supply", on, sizeof(on) / sizeof(on[0]));
}
static void b2l_jack_bias_off(struct b2l_mic *c)
{
    b2l_mic_write(c, B2L_JACK_DET, (uint16_t)(b2l_mic_read(c, B2L_JACK_DET) & ~1u));
    b2l_mic_write(c, B2L_JACK_CLAMP, (uint16_t)(b2l_mic_read(c, B2L_JACK_CLAMP) | 0x0010u));
    b2l_mic_write(c, 0x021e, (uint16_t)(b2l_mic_read(c, 0x021e) & ~1u));
    b2l_mic_write(c, 0x0219, (uint16_t)(b2l_mic_read(c, 0x0219) & ~1u));
    if (!(c->users & B2L_CODEC_MIC)) b2l_mic_write(c, 0x0200, (uint16_t)(b2l_mic_read(c, 0x0200) & ~1u));
    b2l_jack.detecting = false;
}
/* what the codec's converter reads on the microphone's contact, in ohm */
static uint32_t b2l_jack_ohms(uint16_t adc)
{
    static const uint16_t ohms[] = { 3, 6, 8, 11, 13, 16, 18, 21, 23, 26, 28, 31, 34, 36, 39, 41, 44, 46, 49, 52, 54, 57, 60, 62, 65, 67, 70, 73, 75,
        78, 81, 83, 89, 94, 100, 105, 111, 116, 122, 127, 139, 150, 161, 173, 186, 196, 209, 220, 245, 270, 295, 321, 348, 375, 402, 430, 489,
        550, 614, 681, 752, 903, 1071, 1257, 30000 };
    adc &= 0x7fu;
    return adc < sizeof(ohms) / sizeof(ohms[0]) ? ohms[adc] : 0xffffffffu;
}
/* Three measures, the middle one: a plug just in still moves. An open contact counts as a microphone, as Samsung has it
 * ("open circuit declare"): some headsets' are fed only when they are wanted. */
static uint32_t b2l_jack_measure(struct b2l_mic *c)
{
    uint32_t v[3];
    b2l_mic_write(c, B2L_JACK_DET_MODE, (uint16_t)(b2l_mic_read(c, B2L_JACK_DET_MODE) | 0x8000u));
    for (unsigned i = 0; i < 3; ++i) {
        b2l_mic_write(c, B2L_JACK_DET_EVENT, 0x0100);
        b2l_mic_write(c, B2L_JACK_DET, (uint16_t)(b2l_mic_read(c, B2L_JACK_DET) | 1u));
        for (unsigned ms = 0; ms < 150 && !(b2l_mic_read(c, B2L_JACK_DET_EVENT) & 0x0100u); ms += 10) b2l_mic_rest(c, 10);
        b2l_mic_write(c, B2L_JACK_DET, (uint16_t)(b2l_mic_read(c, B2L_JACK_DET) & ~1u));
        v[i] = b2l_jack_ohms(b2l_mic_read(c, B2L_JACK_DET_ADC));
    }
    b2l_mic_write(c, B2L_JACK_DET_MODE, (uint16_t)(b2l_mic_read(c, B2L_JACK_DET_MODE) & ~0x8000u));
    const uint32_t low = v[0] < v[1] ? v[0] : v[1], high = v[0] < v[1] ? v[1] : v[0];
    const uint32_t mid = v[2] < low ? low : v[2] > high ? high : v[2];
    b2l_diag_record("B2L JACK: on the microphone's contact: %u, %u, %u ohm: %s\n", v[0], v[1], v[2],
        mid >= B2L_JACK_MIC_OHMS ? "a headset with a microphone" : "headphones without one");
    return mid;
}
static uint32_t b2l_jack_read32(struct b2l_mic *c, uint32_t reg)
{
    uint16_t v[2];
    b2l_jack_many(c, reg, v, 2, true);
    return (uint32_t)v[0] << 16 | v[1];
}
/* The ohms of what is plugged in, as Samsung's driver has the codec measure them; -1: it did not say. The output is off, MICBIAS2 on. */
static int32_t b2l_jack_load(struct b2l_mic *c)
{
    const uint16_t pins = b2l_mic_read(c, B2L_JACK_HPD_PINS), det = b2l_mic_read(c, B2L_JACK_DET), mode = b2l_mic_read(c, B2L_JACK_DET_MODE);
    unsigned range = B2L_LOAD_FIRST;
    uint16_t level = 0;
    int32_t load = -1;
    b2l_mic_write(c, B2L_JACK_HPD_PINS, (uint16_t)((pins & 0x0008u) | 0xa551u));       /* ground 1, HPDET2 both ways, output 2, held */
    b2l_mic_write(c, B2L_JACK_DET_MODE, (uint16_t)(mode | 0x8000u));
    b2l_mic_write(c, B2L_JACK_DET, (uint16_t)((det & 0x00fcu) | 1u));                  /* its supply as it is; no wait, no average */
    const uint16_t hpd = (uint16_t)(b2l_mic_read(c, B2L_JACK_HPD) & ~0x0601u);
    for (; range < B2L_LOAD_RANGES; ++range) {
        b2l_mic_write(c, B2L_JACK_HPD, (uint16_t)(hpd | range << 9));
        b2l_mic_write(c, B2L_JACK_HPD, (uint16_t)(hpd | range << 9 | 1u));
        for (unsigned ms = 0; ms < 300 && !((level = b2l_mic_read(c, B2L_JACK_HPD_LEVEL)) & 0x8000u); ms += 20) b2l_mic_rest(c, 20);
        if (!(level & 0x8000u) || level == 0xffffu) break;
        level &= 0x7fffu;
        if (range + 1 < B2L_LOAD_RANGES && level / 2 >= b2l_load_ranges[range].most) continue;
        load = b2l_load_ohms(range, b2l_mic_read(c, B2L_JACK_HPD_DAC), level, b2l_jack_read32(c, 0x20004), b2l_jack_read32(c, 0x20006));
        break;
    }
    b2l_mic_write(c, B2L_JACK_DET, (uint16_t)(det & ~1u));
    IODelay(300);
    b2l_mic_write(c, B2L_JACK_DET_EVENT, 0x0101);
    b2l_mic_write(c, B2L_JACK_HPD, (uint16_t)(hpd | B2L_LOAD_FIRST << 9));
    b2l_mic_write(c, B2L_JACK_HPD_PINS, pins);
    b2l_mic_write(c, B2L_JACK_DET_MODE, mode);
    if (load < 0) b2l_diag_record("B2L JACK: the codec did not measure the headphones (range %u, %04x): the usual level\n", range, level);
    else b2l_diag_record("B2L JACK: %s%d.%02d ohm (range %u): level %02x, output stage %u%s\n", load >= B2L_LOAD_OPEN ? "more than " : "", load / 100, load % 100,
        range, b2l_load_level(load), b2l_load_stage(load), load <= B2L_LOAD_SHORT ? ", a SHORT: it stays off" : "");
    return load;
}
/* and what follows from them: nothing known, as before */
static void b2l_jack_loaded(struct b2l_jack *j, int32_t load)
{
    const bool known = load >= 0 && load < B2L_LOAD_OPEN;
    j->load = load; j->loaded_ms = b2l_mic_clock();
    j->shorted = load >= 0 && load <= B2L_LOAD_SHORT;
    j->level = known && !j->shorted ? b2l_load_level(load) : B2L_JACK_LEVEL;
    j->stage = known && !j->shorted ? (uint8_t)b2l_load_stage(load) : 1;
}
/* The button that is held: 4 play/pause, 1 louder, 2 quieter (b2l_hid_key()'s numbers), -1 none. */
static int b2l_jack_button(struct b2l_mic *c)
{
    if (!b2l_jack.detecting) {
        b2l_mic_write(c, B2L_JACK_DET, (uint16_t)(b2l_mic_read(c, B2L_JACK_DET) | 1u));
        b2l_jack.detecting = true;
        return -1;
    }
    const uint16_t v = b2l_mic_read(c, B2L_JACK_DET_LEVEL);
    if ((v & 3u) != 3u || !(v & 0x03fcu)) return -1;        /* nothing there, or more than all the levels: the microphone */
    unsigned level = 0;
    while (!(v >> (2 + level) & 1u)) ++level;
    static const signed char keys[5] = { 4, -1, 1, 2, -1 }; /* (Android's "voice" and "search" have no place on an iPhone) */
    return level < 5 ? keys[level] : -1;
}

/* ---- the sound ---- */

/* What Cirrus corrects in this revision of the chip after each of its starts, and the thresholds of its output stages for
 * headphones of 14 to 25 ohm. The second table is the chip's own list of steps for switching its outputs. */
static const uint16_t b2l_jack_fix[][2] = {
    { 0x03a2, 0x2c29 }, { 0x03a3, 0x0e00 }, { 0x0281, 0 }, { 0x0282, 0 }, { 0x04ea, 0x0100 }, { 0x022b, 0 }, { 0x04a0, 0x0080 }, { 0x04a1, 0 },
    { 0x04a2, 0 }, { 0x180b, 0x033f }, { 0x190b, 0x033f }, { 0x0442, 0x0304 }, { 0x034c, 0x0003 }, { 0x0124, 0x0c49 }, { 0x0120, 0x0345 },
    { 0x0120, 0x0305 }, { 0x04fa, 0x5064 }, { 0x1300, 0x050e }, { 0x1302, 0x0101 }, { 0x1380, 0x02e0 }, { 0x1381, 0xf942 }, { 0x1382, 0x04ce },
    { 0x1383, 0xff06 }, { 0x1390, 0x0304 }, { 0x1391, 0xf8ff }, { 0x1392, 0x04f3 }, { 0x1393, 0xff00 }, { 0x13a0, 0x02e0 }, { 0x13a1, 0xf942 },
    { 0x13a2, 0x04ce }, { 0x13a3, 0xff06 }, { 0x13b0, 0x0304 }, { 0x13b1, 0xf8ff }, { 0x13b2, 0x04f3 }, { 0x13b3, 0xff00 }, { 0x0412, 0x0005 },
    { 0x0422, 0x0005 },
    { 0x0460, 0x0c21 }, { 0x0461, 0xb53c }, { 0x0462, 0x0c21 }, { 0x0463, 0xa186 }, { 0x0464, 0x0c21 }, { 0x0465, 0x8ff6 }, { 0x0466, 0x0c21 },
    { 0x0467, 0x804e }, { 0x0468, 0x0c21 }, { 0x0469, 0x725a }, { 0x046a, 0x0c21 }, { 0x046b, 0x65ea }, { 0x046c, 0x0021 }, { 0x046d, 0x5ad5 },
    { 0x046e, 0x0021 }, { 0x046f, 0x50f4 }, { 0x0470, 0x0021 }, { 0x0471, 0x4827 }, { 0x0472, 0x0021 }, { 0x0473, 0x404e }, { 0x0474, 0x0021 },
    { 0x0475, 0x3950 }, { 0x0476, 0x0821 }, { 0x0477, 0x3314 }, { 0x0478, 0x0420 }, { 0x0479, 0x2d86 }, { 0x047a, 0x0421 }, { 0x047b, 0x2893 },
    { 0x047c, 0x0421 }, { 0x047d, 0x203a }, { 0x047e, 0x0421 },
};
static const struct { uint16_t reg; uint32_t value; } b2l_jack_fix32[] = {
    { 0x3030, 0x04a00c01 }, { 0x3032, 0x0225f501 }, { 0x3044, 0x04a00c00 }, { 0x3046, 0x0225ff01 }, { 0x3080, 0x04a00c01 }, { 0x3082, 0x0226f501 },
    { 0x3094, 0x04a00c00 }, { 0x3096, 0x0226ff01 }, { 0x30d1, 0x04a10c01 }, { 0x30d2, 0x0227f501 }, { 0x30e4, 0x04a10c00 }, { 0x30e6, 0x0227ff01 },
    { 0x3120, 0x04a10c01 }, { 0x3122, 0x0228f501 }, { 0x3134, 0x04a10c00 }, { 0x3136, 0x0228ff01 }, { 0x3170, 0x04a20c01 }, { 0x3172, 0x022b0101 },
    { 0x3174, 0x0229f501 }, { 0x3184, 0x04a20c00 }, { 0x3186, 0x022b0100 }, { 0x3188, 0x0229ff01 }, { 0x31c0, 0x04a20c01 }, { 0x31c2, 0x022b0001 },
    { 0x31c4, 0x022af501 }, { 0x31d4, 0x04a20c00 }, { 0x31d6, 0x022b0000 }, { 0x31d8, 0x022aff01 },
};
/* a register of the chip's upper part: 32 bits of value */
static void b2l_jack_write32(struct b2l_mic *c, uint32_t reg, uint32_t v)
{
    b2l_aud_bits(c->p0, B2L_MIC_GPP0 + 4, 1u << B2L_MIC_CS, 0);
    IODelay(1);
    for (int i = 3; i >= 0; i--) (void)b2l_mic_byte(c->p0, (uint8_t)(reg >> (8 * i)));
    (void)b2l_mic_byte(c->p0, 0);
    (void)b2l_mic_byte(c->p0, 0);
    for (int i = 3; i >= 0; i--) (void)b2l_mic_byte(c->p0, (uint8_t)(v >> (8 * i)));
    b2l_aud_bits(c->p0, B2L_MIC_GPP0 + 4, 1u << B2L_MIC_CS, 1u << B2L_MIC_CS);
    IODelay(1);
}

/* RDMA1's place in the ring, in frames; B2L_JACK_RING_FRAMES: it does not say */
static uint32_t b2l_jack_rpos(volatile uint8_t *x)
{
    const uint32_t st = b2l_aud_rd(x, B2L_JACK_X_RDMA1 + 0x30), off = ((st >> 12) & 0xffffu) << 4;
    const uint32_t p = off - off % B2L_JACK_PERIOD_BYTES + (st & 0xfffu);
    return (st >> 31) && p < B2L_JACK_RING_BYTES ? p / 4 : B2L_JACK_RING_FRAMES;
}
static void b2l_jack_ring_out(const struct b2l_jack *j, uint32_t from, uint32_t n)
{
    const uint32_t first = n < B2L_JACK_RING_FRAMES - from ? n : B2L_JACK_RING_FRAMES - from;
    if (first) b2l_aud_dma_clean((int32_t *)(void *)(j->ring + 2 * from), first * 4);
    if (n > first) b2l_aud_dma_clean((int32_t *)(void *)j->ring, (n - first) * 4);
}

/* ABOX's part of the way. The ring is silent; false: RDMA1 does not move. */
static bool b2l_jack_path_on(struct b2l_jack *j, struct b2l_mic *c)
{
    volatile uint8_t *x = c->x;
    const uint32_t d = B2L_JACK_X_RDMA1, pa = (uint32_t)j->pa;
    if ((b2l_aud_rd(x, d) & 1u) || (b2l_aud_rd(x, d + 0x30) >> 31)) { b2l_diag_record("B2L JACK: RDMA1 is running already\n"); return false; }
    j->save_spus0 = b2l_aud_rd(x, B2L_JACK_X_SPUS0); j->save_spus1 = b2l_aud_rd(x, B2L_JACK_X_SPUS1);
    j->save_route0 = b2l_aud_rd(x, B2L_JACK_X_ROUTE0); j->save_sbank = b2l_aud_rd(x, B2L_JACK_X_SBANK);
    j->save_cnt = b2l_aud_rd(x, B2L_JACK_X_SIFS1_CNT);
    j->path = true;
    b2l_aud_wr(x, B2L_JACK_X_SBANK, (j->save_sbank & ~0x3ff03ff0u) | (0x20u << 20) | 0x0200u);  /* 512 bytes, after RDMA0's */
    b2l_aud_wr(x, B2L_JACK_X_SPUS0, j->save_spus0 & ~0x3e0u);
    b2l_aud_wr(x, B2L_JACK_X_SPUS1, (j->save_spus1 & ~0x7000u) | 0x1000u);
    b2l_aud_wr(x, B2L_JACK_X_SIFS1_CNT, j->save_cnt & ~0xffffffu);                              /* paced by UAIF0 */
    b2l_aud_wr(x, B2L_JACK_X_ROUTE0, (j->save_route0 & ~0xfu) | 2u);
    b2l_aud_wr(x, d + 0x18, (b2l_aud_rd(x, d + 0x18) & 0xff000000u) | 0x800000u);               /* 0 dB */
    b2l_aud_wr(x, d + 0x08, (b2l_aud_rd(x, d + 0x08) & 0xfu) | pa);
    b2l_aud_wr(x, d + 0x0c, (b2l_aud_rd(x, d + 0x0c) & 0xfu) | (pa + B2L_JACK_RING_BYTES));
    b2l_aud_wr(x, d + 0x14, (b2l_aud_rd(x, d + 0x14) & 0xfu) | pa);
    b2l_aud_wr(x, d + 0x10, (b2l_aud_rd(x, d + 0x10) & ~0xfff0u) | B2L_JACK_PERIOD_BYTES);
    const uint32_t ctrl = (b2l_aud_rd(x, d) & ~0x007f3f21u) | (0x9u << 8) | (1u << 5) | (8u << 19);     /* 16 bits x 2, burst 8 */
    if (((b2l_aud_rd(x, d + 0x08) ^ pa) | (b2l_aud_rd(x, d + 0x14) ^ pa) | (b2l_aud_rd(x, d + 0x0c) ^ (pa + B2L_JACK_RING_BYTES))) & ~0xfu) {
        b2l_diag_record("B2L JACK: RDMA1 did not take the ring's address: not started\n");
        return false;
    }
    b2l_aud_wr(x, d, ctrl);
    b2l_aud_wr(x, B2L_MIC_X_UAIF0_CTRL0, b2l_aud_rd(x, B2L_MIC_X_UAIF0_CTRL0) | 1u);            /* SPK_ENABLE */
    b2l_aud_wr(x, d, ctrl | 1u);
    const uint32_t st0 = b2l_aud_rd(x, d + 0x30);
    uint32_t st1 = st0;
    for (unsigned i = 0; i < 30 && st1 == st0; ++i) { b2l_mic_rest(c, 1); st1 = b2l_aud_rd(x, d + 0x30); }
    if (!j->said || st1 == st0) {
        b2l_diag_record("B2L JACK: rdma1 ring %08x ctrl %08x status %08x > %08x, spus %08x %08x route0 %08x uaif0 %08x: %s\n", pa, b2l_aud_rd(x, d),
            st0, st1, b2l_aud_rd(x, B2L_JACK_X_SPUS0), b2l_aud_rd(x, B2L_JACK_X_SPUS1), b2l_aud_rd(x, B2L_JACK_X_ROUTE0),
            b2l_aud_rd(x, B2L_MIC_X_UAIF0_CTRL0), st1 != st0 ? "moving" : "NOT MOVING");
    }
    return st1 != st0;
}
static void b2l_jack_path_off(struct b2l_jack *j, struct b2l_mic *c)
{
    volatile uint8_t *x = c->x;
    const uint32_t d = B2L_JACK_X_RDMA1;
    if (!j->path) return;
    b2l_aud_wr(x, d, b2l_aud_rd(x, d) & ~1u);
    unsigned ms = 0;
    for (; ms < 40 && (b2l_aud_rd(x, d + 0x30) >> 31); ++ms) b2l_mic_rest(c, 1);
    const bool idle = !(b2l_aud_rd(x, d + 0x30) >> 31);
    if (!idle) { j->no_sound = true; b2l_diag_record("B2L JACK: RDMA1 DOES NOT STOP: no headphones until the next boot\n"); }
    b2l_aud_wr(x, B2L_MIC_X_UAIF0_CTRL0, b2l_aud_rd(x, B2L_MIC_X_UAIF0_CTRL0) & ~1u);
    /* only the bits that are this way's: the others may have changed since */
    b2l_aud_wr(x, B2L_JACK_X_ROUTE0, (b2l_aud_rd(x, B2L_JACK_X_ROUTE0) & ~0xfu) | (j->save_route0 & 0xfu));
    b2l_aud_wr(x, B2L_JACK_X_SPUS1, (b2l_aud_rd(x, B2L_JACK_X_SPUS1) & ~0x7000u) | (j->save_spus1 & 0x7000u));
    b2l_aud_wr(x, B2L_JACK_X_SPUS0, (b2l_aud_rd(x, B2L_JACK_X_SPUS0) & ~0x3e0u) | (j->save_spus0 & 0x3e0u));
    b2l_aud_wr(x, B2L_JACK_X_SIFS1_CNT, j->save_cnt);
    if (idle) b2l_aud_wr(x, B2L_JACK_X_SBANK, j->save_sbank);
    j->path = false;
}

/* The output off and what it stood on back, however far it had come. */
static void b2l_jack_sound_down(struct b2l_jack *j, struct b2l_mic *c)
{
    const bool entered = b2l_mic_enter(c);
    j->flowing = false;
    if (c->clocked & B2L_CODEC_PHONES) {
        b2l_mic_write(c, 0x0419, 0x0300u | j->level);           /* muted, slowly; then off */
        b2l_mic_write(c, 0x041d, 0x0300u | j->level);
        b2l_mic_rest(c, 12);
        b2l_mic_write(c, 0x0400, (uint16_t)(b2l_mic_read(c, 0x0400) & ~B2L_JACK_OUTPUTS));
        b2l_mic_rest(c, 4);
        b2l_mic_write(c, 0x051a, (uint16_t)(b2l_mic_read(c, 0x051a) & ~3u));
    }
    b2l_jack_path_off(j, c);
    b2l_uaif0_off(c, B2L_CODEC_PHONES);
    b2l_codec_off(c, B2L_CODEC_PHONES);
    b2l_mic_leave(c, entered);
}
static bool b2l_jack_sound_steps(struct b2l_jack *j, struct b2l_mic *c)
{
    static const struct b2l_mic_reg out[] = {
        { 0x041a, 0x0007, 0x0001, 0 }, { 0x0408, 0x0007, 0x0000, 0 },
        { 0x0690, 0x00ff, 0x0020, 0 }, { 0x0691, 0x00fe, 0x0080, 0 }, { 0x0698, 0x00ff, 0x0021, 0 }, { 0x0699, 0x00fe, 0x0080, 0 },
        { 0x0440, 0x000c, 0x000c, 0 }, { 0x0448, 0x000c, 0x000c, 0 }, { 0x051a, 0x0003, 0x0003, 0 },
        { 0x0400, B2L_JACK_OUTPUTS, B2L_JACK_OUTPUTS, 20 },
    };
    if (!b2l_codec_wake(c, B2L_CODEC_PHONES) || !b2l_codec_clock(c, B2L_CODEC_PHONES)) return false;
    for (unsigned i = 0; i < sizeof(b2l_jack_fix) / sizeof(b2l_jack_fix[0]); ++i) b2l_mic_write(c, b2l_jack_fix[i][0], b2l_jack_fix[i][1]);
    for (unsigned i = 0; i < sizeof(b2l_jack_fix32) / sizeof(b2l_jack_fix32[0]); ++i) b2l_jack_write32(c, b2l_jack_fix32[i].reg, b2l_jack_fix32[i].value);
    if (j->stage == 0) for (unsigned i = 0; i < sizeof(b2l_load_low) / sizeof(b2l_load_low[0]); ++i) b2l_mic_write(c, b2l_load_low[i][0], b2l_load_low[i][1]);
    if (j->stage == 2) for (unsigned i = 0; i < sizeof(b2l_load_high) / sizeof(b2l_load_high[0]); ++i) b2l_mic_write(c, b2l_load_high[i][0], b2l_load_high[i][1]);
    b2l_mic_write(c, 0x0419, 0x0300u | j->level);
    b2l_mic_write(c, 0x041d, 0x0300u | j->level);
    if (!b2l_uaif0_on(c) || !b2l_jack_path_on(j, c) || !b2l_jack_steps(c, 8, "output 2", out, sizeof(out) / sizeof(out[0]))) return false;
    if (!j->said) b2l_diag_record("B2L JACK: output 2 on: enables %04x, status %04x\n", b2l_mic_read(c, 0x0400), b2l_mic_read(c, 0x0406));
    b2l_mic_write(c, 0x0419, 0x0200u | j->level);
    b2l_mic_write(c, 0x041d, 0x0200u | j->level);
    return true;
}
static bool b2l_jack_sound_up(struct b2l_jack *j, struct b2l_mic *c)
{
    memset(j->ring, 0, B2L_JACK_RING_BYTES);
    b2l_aud_dma_clean((int32_t *)(void *)j->ring, B2L_JACK_RING_BYTES);
    j->wvalid = false;
    j->wahead = j->zpos = 0;
    const bool entered = b2l_mic_enter(c);
    const bool ok = b2l_jack_sound_steps(j, c);
    b2l_mic_leave(c, entered);
    if (!ok) { b2l_jack_sound_down(j, c); return false; }
    j->said = j->flowing = true;
    return true;
}

/* Called from write() on any thread; never waits. `whole` is what is left of the write. Returns the frames taken. */
extern "C" uint32_t b2l_phones_sink(const int16_t *lr, uint32_t n)
{
    struct b2l_jack *j = &b2l_jack;
    const uint32_t N = B2L_JACK_RING_FRAMES;
    uint32_t taken = 0;
    if (!j->ring_lock) return 0;
    IOSimpleLockLock(j->ring_lock);
    const uint32_t r = j->flowing ? b2l_jack_rpos(b2l_mic.x) : N;
    if (r < N) {
        uint32_t ahead = (j->wpos + N - r) % N;
        if (!j->wvalid || ahead > j->wahead || ahead < 64 || ahead > N - B2L_JACK_GUARD) {     /* the first one, or it came too late */
            ahead = B2L_JACK_LEAD; j->wpos = (r + ahead) % N; j->wvalid = true; j->resyncs++;
        }
        const uint32_t room = N - B2L_JACK_GUARD - ahead;
        taken = n < room ? n : room;
        for (uint32_t i = 0; i < taken; ++i) {
            int16_t *f = j->ring + 2 * ((j->wpos + i) % N);
            f[0] = lr[2 * i]; f[1] = lr[2 * i + 1];
        }
        b2l_jack_ring_out(j, j->wpos, taken);
        j->wpos = (j->wpos + taken) % N; j->wahead = ahead + taken;
        j->played += taken;
    }
    j->lost += n - taken;
    IOSimpleLockUnlock(j->ring_lock);
    return taken;
}
/* What RDMA1 has played is wiped, up to where the writer is: nothing is ever heard twice. */
static void b2l_jack_wipe(struct b2l_jack *j, struct b2l_mic *c)
{
    const uint32_t N = B2L_JACK_RING_FRAMES;
    IOSimpleLockLock(j->ring_lock);
    const uint32_t r = j->flowing ? b2l_jack_rpos(c->x) : N;
    if (r < N) {
        const uint32_t to = (r + N - B2L_JACK_LAG) % N, after = (to + N - j->wpos) % N;
        uint32_t n = (to + N - j->zpos) % N;
        if (n < N - B2L_JACK_LAG) {     /* (just after the start RDMA1 has not gone as far as the lag: nothing yet) */
            /* a late turn: the writer has been round and written over the first of these (as the loudspeakers', B1L-0279) */
            if (n > after && j->wvalid && (j->wpos + N - r) % N <= j->wahead) { j->zpos = j->wpos; n = after; }
            for (uint32_t i = 0; i < n; ++i) { int16_t *f = j->ring + 2 * ((j->zpos + i) % N); f[0] = f[1] = 0; }
            b2l_jack_ring_out(j, j->zpos, n);
            j->zpos = to;
        }
        const uint32_t ahead = (j->wpos + N - r) % N;
        if (j->wvalid && ahead > j->wahead) j->wvalid = false;      /* it has gone past what was written: silence, and a new start */
        else j->wahead = ahead;
    }
    IOSimpleLockUnlock(j->ring_lock);
}

/* ---- its life ---- */

/* for iOS: bit 0 something is in, bit 1 with a microphone; and the number of that answer */
extern "C" uint32_t b2l_jack_state(uint32_t *gen)
{
    struct b2l_jack *j = &b2l_jack;
    if (!j->lock) { *gen = 0; return 0; }
    IOLockLock(j->lock);
    const uint32_t v = (j->in ? 1u : 0) | (j->in && j->has_mic ? 2u : 0);
    *gen = j->gen;
    IOLockUnlock(j->lock);
    return v;
}
/* From B2LInput.cpp's look at the pins, every few milliseconds with the display on and a few times a second without. */
extern "C" void b2l_jack_line(int low)
{
    struct b2l_jack *j = &b2l_jack;
    if (!j->armed || j->mode == 2 || j->looking) return;
    const bool fell = low && j->line_known && !j->line_low;
    j->line_low = low != 0;
    j->line_known = true;
    if (!low) { j->in_vain = 0; return; }
    if (j->rang) return;
    /* It fell; or it is down and nobody has seen it up: it went up and down again between two of these looks. But a line
     * that is down whatever the codec is told says nothing. */
    const uint64_t now = b2l_mic_clock();
    if (!fell && (now - j->rang_ms < B2L_JACK_DOWN_MS || j->in_vain >= B2L_JACK_VAIN_MOST)) return;
    if (!fell && ++j->in_vain == B2L_JACK_VAIN_MOST) {
        j->line_works = false;
        b2l_diag_record("B2L JACK: the codec's line stays down: it is asked instead\n");
    }
    j->rang_ms = now;
    j->rings++;
    b2l_jack_wake(j);
}

/* One look at the jack: true, it was looked. */
static bool b2l_jack_look(struct b2l_jack *j, struct b2l_mic *c, bool *in)
{
    const bool entered = b2l_mic_enter(c);
    j->looking = true;
    const bool alone = !c->users, ok = b2l_codec_wake(c, B2L_CODEC_LOOK) && c->jack;
    if (ok && !j->armed && alone && j->mode != 2) j->line_works = b2l_jack_line_try(j, c);
    if (ok) { *in = b2l_jack_settled(c); j->seen_in = *in; j->looks++; }
    b2l_codec_off(c, B2L_CODEC_LOOK);
    j->looking = false;
    b2l_mic_leave(c, entered);
    return ok;
}
/* Something is in: does it have a microphone? */
static bool b2l_jack_ask(struct b2l_jack *j, struct b2l_mic *c, bool *mic)
{
    const bool entered = b2l_mic_enter(c);
    bool ok = b2l_codec_wake(c, B2L_CODEC_LOOK) && b2l_codec_clock(c, B2L_CODEC_LOOK) && b2l_jack_bias(c);
    if (!(c->clocked & B2L_CODEC_PHONES)) b2l_jack_loaded(j, -1);
    if (ok) {
        b2l_mic_rest(c, 100);
        *mic = b2l_jack_measure(c) >= B2L_JACK_MIC_OHMS;
        c->headset = *mic;
        if (!(c->clocked & B2L_CODEC_PHONES)) b2l_jack_loaded(j, b2l_jack_load(c));
        if (!*mic) b2l_jack_bias_off(c);
        j->seen_in = b2l_jack_is_in(c);
        if (!j->seen_in && *mic) {      /* out again: iOS is told nothing, so nobody else takes the microphone's supply back */
            b2l_jack_bias_off(c);
            *mic = c->headset = false;
        }
    }
    b2l_codec_off(c, B2L_CODEC_LOOK);
    b2l_mic_leave(c, entered);
    return ok;
}
static void b2l_jack_key(struct b2l_jack *j, int key)
{
    if (key == j->key) return;
    if (j->key >= 0) b2l_hid_key(j->key, 0);
    if (key >= 0) b2l_hid_key(key, 1);
    j->key = key;
}
/* What iOS is told, when it changes. With the lock held; the plug-in waits in b2l_jack_wait(). */
static void b2l_jack_tell(struct b2l_jack *j, bool in, bool mic, uint64_t now, const char *by)
{
    if (j->in == in && (!in || j->has_mic == mic)) return;
    j->in = in; j->has_mic = in && mic; j->gen++; j->in_ms = now;
    b2l_diag_record("B2L JACK: %s (%s)\n", !in ? "nothing in it any more" : mic ? "a headset is in" : "headphones are in", by);
    IOLockWakeup(j->lock, &j->gen, false);
    b2l_sleep_end("the headphones' socket");
}
static uint32_t b2l_jack_rest_ms(const struct b2l_jack *j)
{
    if (j->rang || j->alike) return B2L_JACK_SETTLE_MS;
    if (j->in && j->want && j->shorted && !j->no_sound) return B2L_JACK_AGAIN_MS;       /* (measured again by then) */
    if (j->in) return j->line_works && j->mode != 2 ? 10 * B2L_JACK_IN_MS : b2l_fb_display_is_off() ? 3 * B2L_JACK_IN_MS : B2L_JACK_IN_MS / 3;
    return j->line_works && j->mode != 2 ? B2L_JACK_CHECK_MS : B2L_JACK_ASK_MS;
}

/*
 * One turn, with the lock held; let go around everything that waits. Returns the milliseconds until the next one.
 */
static uint32_t b2l_jack_step(struct b2l_jack *j, struct b2l_mic *c)
{
    const uint64_t now = b2l_mic_clock();
    if (!j->start || j->dead || (c->gone && !j->up)) return 0;
    if (!j->armed) {                                    /* the first time: under a mark, and the whole of it, off included */
        IOLockUnlock(j->lock);
        const char *no = b2l_path_look(c);
        bool in = false, may = false, ok = false;
        if (!no && (may = b2l_try_begin(B2L_JACK_MARK))) {
            const bool entered = b2l_mic_enter(c);
            c->jack = true;
            b2l_mic_leave(c, entered);
            ok = b2l_jack_look(j, c, &in);
            if (ok) b2l_try_end(B2L_JACK_MARK);
        }
        IOLockLock(j->lock);
        if (no) return B2L_JACK_ASK_MS;                 /* the loudspeakers' path is not there yet */
        if (!ok) {
            j->dead = true;
            b2l_diag_record("B2L JACK: %s: no jack until %s\n", may ? "the codec did not take its watch" : "two tries never ended",
                may ? "the next boot" : "another build");
            if (may) {
                IOLockUnlock(j->lock);
                const bool entered = b2l_mic_enter(c);
                c->jack = false;
                b2l_mic_leave(c, entered);
                b2l_try_end(B2L_JACK_MARK);             /* it said no and did no harm */
                IOLockLock(j->lock);
            }
            return 0;
        }
        j->armed = true;
        b2l_diag_record("B2L JACK: watched, the codec's core off: %s now; %s\n", in ? "something is in it" : "nothing in it",
            j->line_works ? "it says so when that changes" : "it is asked every two seconds while the display is on");
        j->looked_ms = now;
        j->alike = in ? 1 : 0;
        return b2l_jack_rest_ms(j);
    }
    /* a short is not played on: a plug half in may have gone in the rest of the way, so it is measured again. Or it went out: what
     * the line says is looked at first (below). */
    if (j->want && !j->up && !j->no_sound && j->in && j->shorted && !j->rang && !j->alike) {
        if (now - j->loaded_ms < B2L_JACK_AGAIN_MS) return B2L_JACK_AGAIN_MS;
        bool mic = false;
        IOLockUnlock(j->lock);
        const bool asked = b2l_jack_ask(j, c, &mic);
        IOLockLock(j->lock);
        if (asked && !j->seen_in) { j->shorted = j->rang = true; return B2L_JACK_SETTLE_MS; }      /* nothing in it is no short either: a look */
        if (j->shorted) return B2L_JACK_AGAIN_MS;
        if (asked) b2l_jack_tell(j, true, mic, now, "measured again");      /* half in, a headset's microphone is not found */
    }
    /* the output: on when somebody plays, off a while after the last one went */
    if (j->want && !j->up && !j->no_sound && j->in && !j->shorted) {
        IOLockUnlock(j->lock);
        const char *no = b2l_path_look(c);
        bool may = true, ok = false;
        if (!no && !j->mem) {
            int32_t *va = nullptr;
            j->mem = b2l_aud_dma_alloc(B2L_JACK_RING_BYTES, &va, &j->pa);
            j->ring = (int16_t *)(void *)va;
            if (!j->mem) no = "no memory for the ring below 4 GB";
        }
        if (!no && (may = b2l_try_begin(B2L_JACK_PHONES_MARK))) ok = b2l_jack_sound_up(j, c);
        IOLockLock(j->lock);
        if (no) { if (!j->fails++) b2l_diag_record("B2L JACK: no sound yet: %s\n", no); return 500; }
        if (!may) { j->no_sound = true; b2l_diag_record("B2L JACK: the headphones' sound: two tries never ended: none in this build\n"); return 1; }
        if (!ok) {
            if (++j->fails >= B2L_JACK_FAILS_MOST) j->no_sound = true;
            b2l_diag_record("B2L JACK: the output does not go on (%u)%s\n", j->fails, j->no_sound ? ": no headphones until the next boot" : "");
            return 1000;
        }
        j->up = true; j->fails = 0; j->turn = 0; j->alike = 0; j->key_seen = -1;
        b2l_diag_record("B2L JACK: the headphones play after %llu ms\n", (unsigned long long)(b2l_mic_clock() - now));
        return B2L_JACK_STEP_MS;
    }
    if (j->up) {
        const uint64_t idle = j->want ? 0 : now - j->left_ms;
        const bool off = c->gone || !j->in || idle >= (j->has_mic ? B2L_JACK_BUTTONS_MS : B2L_JACK_LINGER_MS);
        if (off) {
            IOLockUnlock(j->lock);
            b2l_jack_sound_down(j, c);
            b2l_try_end(B2L_JACK_PHONES_MARK);          /* on and off again without harm (written the first time only) */
            IOLockLock(j->lock);
            j->up = false;
            j->rang = true;                             /* and a look, for the line may have fallen meanwhile */
            b2l_jack_key(j, -1);
            b2l_diag_record("B2L JACK: the output is off: %llu.%u s played, %llu frames lost, %llu starts\n", (unsigned long long)(j->played / 48000),
                (unsigned)(j->played % 48000 / 4800), (unsigned long long)j->lost, (unsigned long long)j->resyncs);
            j->played = j->lost = j->resyncs = 0;
            return b2l_jack_rest_ms(j);
        }
        b2l_jack_wipe(j, c);
        if (!(++j->turn & 1u)) return B2L_JACK_STEP_MS;
        IOLockUnlock(j->lock);
        const bool entered = b2l_mic_enter(c);
        const bool in = b2l_jack_is_in(c);
        const int key = in && j->has_mic && now - j->in_ms > 1500 ? b2l_jack_button(c) : -1;
        j->seen_in = in;
        b2l_mic_leave(c, entered);
        IOLockLock(j->lock);
        j->rang = false;
        if (!in) {
            if (++j->alike >= 2) {
                j->alike = 0;
                b2l_jack_key(j, -1);
                b2l_jack_tell(j, false, false, now, "while it played");
                IOLockUnlock(j->lock);
                const bool again = b2l_mic_enter(c);
                if (c->headset && c->clocked) b2l_jack_bias_off(c);
                c->headset = false;
                b2l_mic_leave(c, again);
                IOLockLock(j->lock);
            }
        } else {
            j->alike = 0;
            if (key == j->key_seen) b2l_jack_key(j, key);       /* two looks alike, a tenth of a second apart */
            j->key_seen = key;
        }
        return B2L_JACK_STEP_MS;
    }
    /* nothing plays: a look because the line fell, because the last look saw something new, or because it is time */
    /* Round 156: not for a line that was believed in vain time after time.  On this phone it says something at every look,
     * because of the look: each asked for the next one, 60 ms later, in the dark too, and that was between a third and a half
     * of a processor from the first minute on (boots 162 to 166).  Then the jack is asked, as if there were no line. */
    if (j->vain && now - j->woke_ms >= B2L_JACK_CHECK_MS) j->vain = 0;
    if (j->vain >= B2L_JACK_VAIN_MOST) j->rang = false;
    const bool line = j->rang;
    if (!line && !j->alike && !j->fails && now - j->looked_ms < b2l_jack_rest_ms(j)) return (uint32_t)(b2l_jack_rest_ms(j) - (now - j->looked_ms));
    if (!line && !j->alike && !j->fails && !j->in && b2l_fb_display_is_off()) { j->looked_ms = now; return b2l_jack_rest_ms(j); }
    j->rang = false;
    if (line) j->line_said = true;
    IOLockUnlock(j->lock);
    bool in = j->in, mic = false;
    const bool ok = b2l_jack_look(j, c, &in);
    IOLockLock(j->lock);
    j->looked_ms = now;
    if (!ok) {
        if (++j->fails < B2L_JACK_FAILS_MOST) return 1000;
        j->dead = true;
        b2l_diag_record("B2L JACK: the codec does not answer: no jack until the next boot\n");
        b2l_jack_tell(j, false, false, now, "not watched any more");
        IOLockUnlock(j->lock);
        const bool entered = b2l_mic_enter(c);
        c->jack = c->headset = false;
        b2l_mic_leave(c, entered);
        IOLockLock(j->lock);
        return 0;
    }
    j->fails = 0;
    if (in == j->in) {
        j->alike = 0;
        j->line_said = false;
        if (line && j->vain < B2L_JACK_VAIN_MOST && ++j->vain == B2L_JACK_VAIN_MOST) {
            j->line_works = false;
            if (j->vain_said++ < 2) b2l_diag_record("B2L JACK: %u looks because of the line found nothing new: it is asked instead\n", j->vain);
        }
        if (j->vain >= B2L_JACK_VAIN_MOST) j->rang = false;
        return b2l_jack_rest_ms(j);
    }
    j->vain = 0;
    if (line && !j->line_works && j->rings && j->in_vain < B2L_JACK_VAIN_MOST) j->line_works = true;       /* the line fell, and there was something: it gets here after all */
    if (++j->alike < 3) return B2L_JACK_SETTLE_MS;
    j->alike = 0;
    const bool line_said = j->line_said;
    j->line_said = false;
    if (in) {
        IOLockUnlock(j->lock);
        const bool asked = b2l_jack_ask(j, c, &mic);
        IOLockLock(j->lock);
        if (!asked) b2l_diag_record("B2L JACK: the microphone could not be looked for: headphones\n");
        if (!j->seen_in) return B2L_JACK_SETTLE_MS;     /* out again meanwhile */
    } else {
        IOLockUnlock(j->lock);
        const bool entered = b2l_mic_enter(c);
        if (c->headset && c->clocked) b2l_jack_bias_off(c);
        c->headset = false;
        b2l_mic_leave(c, entered);
        IOLockLock(j->lock);
    }
    b2l_jack_tell(j, in, mic, now, line_said ? "the line said so" : "asked");
    return j->want ? 1 : b2l_jack_rest_ms(j);
}

/* B2LMic.h's b2l_mic_quiesce(): the phone is off and still there on a charger. No locks, no sleep. */
static void b2l_jack_gone(struct b2l_mic *c)
{
    if (c->users & B2L_CODEC_PHONES) b2l_jack_sound_down(&b2l_jack, c);
}

#ifndef B2L_AUDIO_HOST_TEST
static void b2l_jack_thread(void *, wait_result_t)
{
    struct b2l_jack *j = &b2l_jack;
    IOLockLock(j->lock);
    for (;;) {
        const uint32_t ms = b2l_jack_step(j, &b2l_mic);
        if (!ms) {
            IOLockSleep(j->lock, (void *)(uintptr_t)&j->rang, THREAD_UNINT);
        } else {        /* never without a sleep, which is when others get the lock; a short one when the line has rung meanwhile */
            uint64_t at = 0;
            clock_interval_to_deadline(j->rang && ms > B2L_JACK_SETTLE_MS ? B2L_JACK_SETTLE_MS : ms, kMillisecondScale, &at);
            IOLockSleepDeadline(j->lock, (void *)(uintptr_t)&j->rang, at, THREAD_UNINT);
        }
    }
}
/* Round 156: under whatever draws (an app's own thread is at 47).  A kernel's thread starts at 81, and a look keeps its
 * processor for some 15 ms, the codec's wires being moved by hand: a picture of the screen's sixty was late for each. */
#define B2L_JACK_PRIORITY       37
extern "C" kern_return_t kernel_thread_start_priority(thread_continue_t, void *, integer_t, thread_t *);
extern "C" void thread_set_thread_name(thread_t, const char *);
/* a service nobody waits for: on the small cores, unless they are full (osfmk/arm64/b2l_acpm_dvfs.c; b2l_light=0) */
extern "C" void b2l_light_thread(thread_t);
static bool b2l_jack_thread_start(void)
{
    thread_t th;
    if (kernel_thread_start_priority(b2l_jack_thread, nullptr, B2L_JACK_PRIORITY, &th) != KERN_SUCCESS) return false;
    thread_set_thread_name(th, "b2l jack"); b2l_light_thread(th);
    thread_deallocate(th);
    return true;
}
#endif

/* Once, before launchd: the boot argument and the locks. False: there are to be no devices. */
extern "C" int b2l_jack_prepare(void)
{
    struct b2l_jack *j = &b2l_jack;
    int mode = 1;
    PE_parse_boot_argn("b2l_jack", &mode, sizeof(mode));
    if (mode < 1 || mode > 2 || !b2l_mic.hw) {
        b2l_diag_record("B2L JACK: none (%s)\n", b2l_mic.hw ? "b2l_jack=0" : "no microphones either");
        return 0;
    }
    j->mode = mode;
    if (!j->lock) j->lock = IOLockAlloc();
    if (!j->ring_lock) j->ring_lock = IOSimpleLockAlloc();
    return j->lock != nullptr && j->ring_lock != nullptr;
}
/* The plug-in is there: from now on the jack is watched. */
extern "C" int b2l_jack_open(void)
{
    struct b2l_jack *j = &b2l_jack;
    if (!j->lock) return ENXIO;
    IOLockLock(j->lock);
    if (!j->thread) j->thread = b2l_jack_thread_start();
    const bool ok = j->thread;
    if (ok && !j->start) { j->start = true; IOLockWakeup(j->lock, (void *)(uintptr_t)&j->rang, false); }
    IOLockUnlock(j->lock);
    return ok ? 0 : ENOMEM;
}
extern "C" int b2l_phones_open(void)
{
    struct b2l_jack *j = &b2l_jack;
    int e = 0;
    if (!j->lock) return ENXIO;
    IOLockLock(j->lock);
    if (j->dead || j->no_sound) e = ENXIO;
    else if (j->want) e = EBUSY;
    else { j->want = true; IOLockWakeup(j->lock, (void *)(uintptr_t)&j->rang, false); }
    IOLockUnlock(j->lock);
    return e;
}
extern "C" void b2l_phones_close(void)
{
    struct b2l_jack *j = &b2l_jack;
    if (!j->lock) return;
    IOLockLock(j->lock);
    j->want = false;
    j->left_ms = b2l_mic_clock();
    IOLockUnlock(j->lock);
}
#ifndef B2L_AUDIO_HOST_TEST
/* until what iOS is told is another than answer number `gen`, or the time is over. 0, or EINTR */
extern "C" int b2l_jack_wait(uint32_t gen, uint32_t ms)
{
    struct b2l_jack *j = &b2l_jack;
    int e = 0;
    uint64_t at = 0;
    if (!j->lock) return ENXIO;
    clock_interval_to_deadline(ms, kMillisecondScale, &at);
    IOLockLock(j->lock);
    if (j->gen == gen) {
        const int why = IOLockSleepDeadline(j->lock, &j->gen, at, THREAD_ABORTSAFE);
        if (why == THREAD_INTERRUPTED) e = EINTR;
    }
    IOLockUnlock(j->lock);
    return e;
}
#endif
#endif /* B2L_JACK_H */

/* SPDX-License-Identifier: BSD-2-Clause
 * The microphones, for iOS: the kernel's side of /dev/hakios-mic2 (bsd/kern/b2l_mic_dev.h). Part of B2LSound.cpp, after
 * B2LAudio.h, whose helpers it uses. docs/audio-bringup.md, "The microphones", has the whole story.
 *
 * From malthiscode/ios-b1lte (branch ios-27, commit 8063f4d, drivers/audio/B2LMic.h, BSD-2-Clause), the same phone,
 * MODIFIED on 23 December 2026: the wiring, the registers and their order are theirs; when it runs is not. There the
 * codec is powered from the boot on. Here nothing at all happens before iOS opens the device, and everything is off
 * again half a second after iOS closes it.
 *
 * THE PATH. The S10 has two microphones of its own, both digital, both on the Cirrus CS47L93 codec and fed by its
 * MICBIAS1 (1.8 V): the main one at the bottom (IN3L, switch 1A) and a second one at the top (IN4L, switch 1B). The
 * codec (SPI on gpp0-4..7, reset on gpg1-0, its core on LDO18M of the PMIC) sends the main one on the left slot of its
 * AIF1, an I2S slave, and the top one on the right slot, as Samsung's own recorder has them. ABOX, the sound block of the
 * SoC, is the master: UAIF0 clocks the codec with 2 x 16 bits at 48 kHz, and UAIF0 -> NSRC0 -> SIFM0 -> WDMA1 writes the
 * two slots into a ring in memory. A reader gets both, side by side.
 *
 * ONE THAT IS SILENT. A digital microphone is never still: its own noise moves the last bits. One whose sample has been the
 * same for B2L_MIC_STUCK frames gives nothing, and the reader gets the other one in its place; so does iOS when the codec
 * switches only one of the two on. Which one, and how loud each was, is said when iOS stops listening.
 *
 * WHAT WAS SEEN ON A PHONE, AND WHERE
 *   - this model, ios-b1lte's boots 0496 and 0515: LDO18M on, the codec answers (ID 6371), FLL1 locks on MCLK1, the
 *     main microphone's supply and IN3L go on, AIF1 is ready.
 *   - the Galaxy S9 (Scion-Project/scion-kernel, docs/ios27/MICROPHONES.md): the same codec and the same steps, and
 *     sound from UAIF0 -> NSRC0 -> SIFM0 -> WDMA1 on the ABOX before this one; iOS 27 records with the same plug-in.
 *   - this phone, boot 156 (24 December 2026): the main microphone through WDMA1, no gap; whoever listened to it found it
 *     good. WDMA1's registers' places are Samsung's (abox_soc.h, ABOX 2.0.1: public, read for facts), its format and
 *     burst fields where RDMA0's are.
 *   - the top microphone: the device tree's word and Samsung's settings only, until round 148 is on a phone.
 *
 * THE FIRST TIME. While the mark on the disk does not say that this build has done it before, the first start is a whole
 * round made for nobody: on, more than a turn of the ring, off; then on again for iOS. So the switching-off, which could
 * stop the bus as well as the switching-on, runs for the first time while the mark still says "trying", however long the
 * recording is. It costs the first recording of a build another half a second of silence.
 *
 * WHO WAITS FOR WHOM. open() and close() only say what is wanted; a thread of its own does the work. read() never
 * waits: it gives what came, and nothing before the first sample. iOS's sound thread therefore never stands on an SPI
 * transfer or a supply's ramp; the plug-in plays silence into the first tenth of a second.
 *
 * WHAT THE LOUDSPEAKER SEES OF IT: nothing. Shared with B2LAudio.h's path are ABOX's SYSPOWER (DRAM, on already: only
 * looked at) and QCHANNEL_DISABLE (only bit 2, UAIF0's, is set and taken back). It starts only while that path runs, so
 * the power domain, the PLL and ABOX's clocks are known to be up; they are looked at again each time.
 *
 * WHAT IS NOT A FAILURE. As long as something it stands on is missing (the loudspeaker's path not up yet, no memory for the
 * ring, no mark on the disk) nothing is touched, nothing is counted, and it asks again while iOS listens. Three starts
 * that did touch the hardware and came to nothing are the last of the boot.
 *
 * THE HEADSET (round 151). The jack is on the same codec, and what plays into headphones comes over the same UAIF0
 * (B2LJack.h). So the codec and UAIF0 have users: the first one switches them on, the last one off, and everything done
 * to them is done with b2l_mic.hw held. A headset's own microphone (IN1L, fed by MICBIAS2) is read through the same ring
 * by the same reader: iOS listens to the phone's microphones or to the headset's, never to both, and whoever asks last has
 * it. Without a jack to watch nothing of this changes what happens here.
 *
 * Boot arguments: b2l_mic=0 no microphone (no device either), 1 the main one on both slots, 2 the top one, 3 both (default);
 * b2l_mic_vol= the digital volume, 0x80 is 0 dB, 0.5 dB a step, 0x90 (+8 dB) by itself, 0x9a (+13 dB) at most: more is
 * refused. Log lines start with "B2L MIC:".
 */
#ifndef B2L_MIC_H
#define B2L_MIC_H
#include "b2l_mic_level.h"

extern "C" int b2l_pmic_rw(uint32_t type, uint32_t reg, uint32_t func, uint8_t *v);     /* B2LMali.cpp: 0 done; func 0 read, 1 write */

/* PERIC0, where the codec's SPI pins and its reset are */
#define B2L_MIC_CMU_PERIC0_PA   0x10400000ULL
#define B2L_MIC_P0_GPIO_PCLK    0x2018u
#define B2L_MIC_P0_GPIO_QCH     0x3008u
#define B2L_MIC_TOP_PERIC0_BUS  0x20bcu     /* CMU_TOP: GATE_CLKCMU_PERIC0_BUS */
#define B2L_MIC_GPP0            0x000u
#define B2L_MIC_CLK             4u
#define B2L_MIC_MOSI            5u
#define B2L_MIC_MISO            6u
#define B2L_MIC_CS              7u
#define B2L_MIC_SPI_CON         0xffff0000u /* the four pins' functions; the bank's other pins are not ours */
#define B2L_MIC_SPI_DAT         0xf0u
/* S2MPS19: LDO18M, "vdd_codec_1p2": enable [7:6] = 3, voltage [5:0] = 700 mV + 12.5 mV a step. The device tree: 1.2 V */
#define B2L_MIC_PMIC_TYPE       1u
#define B2L_MIC_L18CTRL         0x57u
#define B2L_MIC_L18_ON_1V2      0xe8u
#define B2L_MIC_L18_OFF_1V2     0x28u       /* as S-Boot leaves it on this model (ios-b1lte's reading) */
#define B2L_MIC_PMU_CLKOUT0     0x0a00u     /* SEL [13:8] 1 the 26 MHz crystal, bit 0 clear: on. The codec's MCLK1 */
#define B2L_MIC_ID              0x6371u
/* ABOX, UAIF0's half */
#define B2L_MIC_A_MUX_UAIF0     0x100cu
#define B2L_MIC_A_DIV_UAIF0     0x182cu
#define B2L_MIC_A_BCLK_UAIF0    0x2020u
#define B2L_MIC_X_SYSPOWER      0x0010u
#define B2L_MIC_X_ROUTE1        0x0044u     /* NSRC0 [3:0]: 8 is UAIF0 */
#define B2L_MIC_X_SPUM0         0x0300u     /* NSRC0: its rate converter [4], to WDMA (0) or back to the speakers [7] */
#define B2L_MIC_X_SPUM3         0x030cu     /* SIFM0's flush [0] */
#define B2L_MIC_X_SBANK_NSRC0   0x0328u     /* a buffer of ABOX's own: 0 bytes after the boot, and then nothing moves */
#define B2L_MIC_X_UAIF0_CTRL0   0x0500u     /* SPK_ENABLE 0, MIC_ENABLE 1, MODE (master) 2, IRQ_MODE 3, DATA_MODE 4 */
#define B2L_MIC_X_UAIF0_CTRL1   0x0504u
#define B2L_MIC_X_UAIF0_STATUS  0x050cu     /* ERROR_OF_MIC 1 */
#define B2L_MIC_UAIF0_CTRL1     0x0984f000u /* 16 bits x 2, I2S as Samsung's driver sets it: BCLK inverted, 2 slots of 16 */
#define B2L_MIC_X_WDMA1         0x3100u     /* CTRL; +8 start, +c end, +10 period, +14 first, +18 volume, +30 status */
#define B2L_MIC_BCLK_HZ         1536000u
#define B2L_MIC_PERIOD_BYTES    3840u       /* 960 frames, 20 ms; under 4096, for STATUS counts in 12 bits */
#define B2L_MIC_RING_BYTES      (16u * B2L_MIC_PERIOD_BYTES)    /* 320 ms */
#define B2L_MIC_RING_FRAMES     (B2L_MIC_RING_BYTES / 4)
#define B2L_MIC_FENCE_BYTES     4096u       /* after the ring, and never to be written: looked at when a capture ends */
#define B2L_MIC_FENCE           0x5a5a5a5au
/* how the reader follows */
#define B2L_MIC_FRESH           64u         /* the newest frames: counted by ABOX, perhaps not in memory yet */
#define B2L_MIC_LAG             960u        /* how far behind them the reader starts: a late turn of iOS's thread is no gap */
#define B2L_MIC_LAG_MOST        4800u       /* further behind than this it leaves some out, or the delay would stay */
#define B2L_MIC_READ_MOST       4096u
/* its life */
#define B2L_MIC_LINGER_MS       500u        /* iOS stops and starts again within this when a route changes */
#define B2L_MIC_LOOK_MS         100u
#define B2L_MIC_STILL_LOOKS     3u          /* so many looks without a new frame: it stands still */
#define B2L_MIC_AGAIN_MS        1000u
#define B2L_MIC_RARELY_MS       5000u       /* after three that found something missing */
#define B2L_MIC_FAILS_MOST      3u
#define B2L_MIC_TURN_MS         400u        /* the round for nobody: a turn of the ring is 320 ms */
#define B2L_MIC_MARK_MS         2000u       /* the mark on the disk becomes "done" after this much listening */
#define B2L_MIC_QUIESCE_MS      1500u       /* longer than a first start, or a stop with its wait, can take */
#define B2L_MIC_VOL             0x90u
#define B2L_MIC_VOL_MOST        0x9au
#define B2L_MIC_STUCK           2400u       /* 50 ms of one and the same sample: not a microphone's */

/* one codec register: the bits of mask, read back; then ms of wait */
struct b2l_mic_reg { uint16_t reg, mask, value; uint8_t ms; };

/* FLL1 from MCLK1's 26 MHz to 49.152 MHz: 26 / 2 x (22 + 1114 / 1625) / 6; Cirrus's settings for a fraction (gains, HP,
 * lock threshold, fast source), as ios-b1lte's b2l_mic_fll1() works them out and its phone locked with them. */
static const struct b2l_mic_reg b2l_mic_fll1[] = {
    { 0x0171, 0x0004, 0x0004, 0 },  /* HOLD */
    { 0x0172, 0xffff, 22, 0 },      /* N */
    { 0x0173, 0xffff, 1114, 0 },    /* THETA */
    { 0x0174, 0xffff, 1625, 0 },    /* LAMBDA */
    { 0x0175, 0x03ff, 1, 0 },       /* FB_DIV */
    { 0x0176, 0x00c0, 0x0040, 0 },  /* the reference halved */
    { 0x0178, 0xffff, 0x21f0, 0 },  /* gains */
    { 0x017a, 0xd000, 0xd000, 0 },  /* HP, PHASEDET */
    { 0x017b, 0x001e, 0x0010, 0 },  /* LOCKDET_THR */
    { 0x017d, 0x0103, 0x0003, 0 },
    { 0x0171, 0xf000, 0x0000, 0 },  /* from MCLK1 */
    { 0x0171, 0x0001, 0x0001, 0 },  /* on */
    { 0x017b, 0x0001, 0x0001, 0 },
};
static const struct b2l_mic_reg b2l_mic_sysclk[] = {
    { 0x0102, 0x001f, 0x0003, 0 },  /* 48 kHz */
    { 0x0101, 0x870f, 0x0404, 0 },  /* SYSCLK 98.304 MHz, from FLL1 */
    { 0x0101, 0x0040, 0x0040, 0 },  /* on */
};
/* AIF1: pins GPIO5-8, a slave, I2S, 32 bit clocks a frame, 16 in 16. The microphone's number goes into both slots. */
static const struct b2l_mic_reg b2l_mic_aif1[] = {
    { 0x1708, 0x63ff, 0x6000, 0 }, { 0x170a, 0x63ff, 0x6000, 0 }, { 0x170c, 0x63ff, 0x6000, 0 }, { 0x170e, 0x63ff, 0x6000, 0 },
    { 0x0500, 0x0020, 0x0000, 0 }, { 0x0503, 0xf800, 0x0000, 0 }, { 0x0504, 0x0007, 0x0002, 0 }, { 0x0506, 0x1fff, 0x0020, 0 },
    { 0x0507, 0x3fff, 0x1010, 0 }, { 0x0508, 0x3fff, 0x1010, 0 }, { 0x0701, 0x00fe, 0x0080, 0 }, { 0x0709, 0x00fe, 0x0080, 0 },
};
/* MICVDD 3.0 V and its charge pump, then MICBIAS1: 1.8 V, external capacitor (all the device tree's) */
static const struct b2l_mic_reg b2l_mic_bias[] = {
    { 0x0213, 0x07e0, 0x0480, 0 }, { 0x0200, 0x0003, 0x0001, 3 }, { 0x0218, 0x81eb, 0x8061, 0 },
};
/* a microphone's place on the codec (the top one's: Scion's hakios.cs47l93_mic.h, MIT-0, and this phone's device tree) */
struct b2l_mic_place { const char *name; uint16_t sw, control, clock, volume, enable, source; };
static const struct b2l_mic_place b2l_mic_places[3] = {
    { "bottom", 0x0003, 0x0320, 0x0322, 0x0321, 0x0020, 0x14 },     /* the main one, IN3L */
    { "top", 0x0030, 0x0328, 0x032a, 0x0329, 0x0080, 0x16 },        /* IN4L */
    { "headset's", 0, 0x0310, 0, 0x0311, 0x0002, 0x10 },            /* IN1L, analogue; its supply is the jack's (B2LJack.h) */
};
#define B2L_MIC_INPUTS          0x00a2u     /* INPUT_ENABLES' bits that are used here */
/* What both have in common, as Samsung's recorder sets it: the high-pass filter's corner at 20 Hz instead of 10 (a hand's and
 * the wind's rumble), and a volume that rises 6 dB in 4 ms instead of 1 (no click where a recording begins). */
static const struct b2l_mic_reg b2l_mic_filter[] = {
    { 0x030c, 0x0007, 0x0003, 0 }, { 0x0309, 0x0007, 0x0004, 0 },
};

/* who has the codec and UAIF0 on (b2l_mic.users) */
enum { B2L_CODEC_MIC = 1, B2L_CODEC_PHONES = 2, B2L_CODEC_LOOK = 4 };
struct b2l_mic {
    IOLock *hw;                 /* the codec, its pins and UAIF0: held around every sequence on them, waits and all */
    volatile uint32_t users;    /* with hw held */
    uint32_t clocked;           /* of them, who has the codec's clock and UAIF0 going */
    uint8_t told;               /* what of these two was said: bit 0 the codec, 1 its clock, 2 UAIF0 */
    bool answers;               /* it did the last time its supply came on */
    bool jack, asleep;          /* the jack is watched: the codec keeps its watch when the last user goes (its core off, its
                                 * reset not held); and it is in that state */
    bool headset;               /* a headset with a microphone is in: MICBIAS2 is on whenever the codec is clocked */
    uint32_t kind, up_kind;     /* 0 the phone's microphones, 1 the headset's: asked for, and what is up */
    IOLock *lock;               /* what the reader, open(), close() and the thread share; never held over hardware's waits */
    uint32_t which, slot[2];    /* bit 0 the main one, bit 1 the top one; and whose samples the left and the right slot are */
    uint32_t vol;
    volatile uint8_t *pmu, *top, *cmu0, *p0, *cmu, *x, *pins;
    void *mem;                  /* the ring, kept once made: a WDMA that would not stop could still write it */
    int16_t *ring;
    uint64_t pa;
    bool thread, want, on, up, dead, said;              /* on: samples may be taken; up: the thread has it powered */
    bool primed;
    bool harm;                  /* WDMA1 did not stop, or wrote past its ring: not a thing the mark may call done */
    volatile bool gone;         /* the phone is off (b2l_mic_quiesce): no more starts, and no sleep */
    uint32_t fails, waits, still, wlast, gaps, late;
    const char *missing;        /* the last thing said to be missing */
    uint64_t wtotal, rtotal, wseen, start, given, now_ms, left_ms, up_ms, again_ms;      /* frames since the capture began */
    struct b2l_mic_level level[2];      /* by slot */
    uint64_t apart;                     /* the two slots' squared difference: 0, and it is one signal twice */
    int16_t last[2];
    uint32_t stuck[2];                  /* for so many frames the slot has given one and the same sample */
    char (*mark_read)(void);            /* bsd/kern/b2l_mic_dev.h: the letter this kernel left on the disk, or 0 */
    int (*mark_write)(char state);      /* 1: it is on the disk */
    char mark, before;                  /* that letter, '?' until it was read; and what it was before this try */
    /* what is to be put back, and what of it was touched: not 0 from before the first register is changed until the last
     * one is back */
    volatile unsigned stage;
    uint8_t l18;
    uint32_t clkout, gpp_con, gpp_dat, rst_con, rst_dat;
    uint32_t div, mux, gate, pin_con, pin_pud, qch, route, spum0, sbank, c0, c1;
};
static struct b2l_mic b2l_mic;
enum { B2L_MIC_S_RESET = 1, B2L_MIC_S_L18 = 2, B2L_MIC_S_PINS = 4, B2L_MIC_S_MCLK = 8, B2L_MIC_S_CODEC = 16, B2L_MIC_S_ABOX = 32,
    B2L_MIC_S_UAIF = 64 };

#ifndef B2L_JACK_H              /* B2LJack.h's, which comes after this file */
static bool b2l_jack_watch(struct b2l_mic *c);          /* what the codec is told to watch the jack with; false: it did not take */
static bool b2l_jack_bias(struct b2l_mic *c);           /* the headset's microphone's supply on */
static void b2l_jack_hush(struct b2l_mic *c);           /* what the codec has to say is taken note of: its line goes back up */
static void b2l_jack_gone(struct b2l_mic *c);           /* the phone goes off: the headphones' sound off */
#endif
/* The phone going off does not wait for ever for whoever has it (b2l_mic_quiesce). True: b2l_mic_leave() is to be called. */
static bool b2l_mic_enter(struct b2l_mic *c)
{
    if (!c->hw) return false;
    if (!c->gone) { IOLockLock(c->hw); return true; }
    for (unsigned ms = 0; ms < 600; ++ms) { if (IOLockTryLock(c->hw)) return true; IODelay(1000); }
    return false;
}
static void b2l_mic_leave(struct b2l_mic *c, bool entered) { if (entered) IOLockUnlock(c->hw); }

static uint64_t b2l_mic_clock(void)
{
    uint64_t t = 0, ns = 0;
    clock_get_uptime(&t);
    absolutetime_to_nanoseconds(t, &ns);
    return ns / 1000000;
}

/* the wait of what runs when the phone goes off too: there nobody may sleep */
static void b2l_mic_rest(const struct b2l_mic *c, unsigned ms) { if (c->gone) IODelay(ms * 1000); else IOSleep(ms); }

/* Pins made outputs at a level. It is written before the pin turns round and again after it: in between another driver may
 * have changed a pin of its own in the bank, and written back what these read while they were inputs: their wires. */
static void b2l_mic_out(volatile uint8_t *p0, uint32_t bank, uint32_t cons, uint32_t con, uint32_t dats, uint32_t dat)
{
    b2l_aud_bits(p0, bank + 4, dats, dat);
    b2l_aud_bits(p0, bank, cons, con);
    b2l_aud_bits(p0, bank + 4, dats, dat);
}

/* ---- the codec's SPI, by hand: mode 0, most significant bit first; 32 bits of address (its top bit: a read), 16 of
 * padding, 16 of value. The chip takes 25 MHz; this is one or two.
 *
 * Round 161: half a clock was a microsecond of waiting, and one look at the jack 50 ms of a processor, every two seconds
 * with the display on. A read of the pins' own register is wait enough: it is answered after the write before it has got to
 * the pins, some tenth of a microsecond later. Should the codec not say who it is that way, it is asked slowly as before. ---- */
static bool b2l_mic_slow;
static void b2l_mic_half(volatile uint8_t *p0) { if (b2l_mic_slow) IODelay(1); else (void)b2l_aud_rd(p0, B2L_MIC_GPP0 + 4); }
static uint8_t b2l_mic_byte(volatile uint8_t *p0, uint8_t out)
{
    uint8_t in = 0;
    for (int b = 7; b >= 0; b--) {
        b2l_aud_bits(p0, B2L_MIC_GPP0 + 4, 1u << B2L_MIC_CLK | 1u << B2L_MIC_MOSI, ((out >> b) & 1u) << B2L_MIC_MOSI);
        b2l_mic_half(p0);
        b2l_aud_bits(p0, B2L_MIC_GPP0 + 4, 1u << B2L_MIC_CLK, 1u << B2L_MIC_CLK);
        b2l_mic_half(p0);
        in = (uint8_t)(in << 1 | ((b2l_aud_rd(p0, B2L_MIC_GPP0 + 4) >> B2L_MIC_MISO) & 1u));
    }
    b2l_aud_bits(p0, B2L_MIC_GPP0 + 4, 1u << B2L_MIC_CLK, 0);
    return in;
}

static uint16_t b2l_mic_xfer(volatile uint8_t *p0, uint32_t address, uint16_t out)
{
    uint16_t in = 0;
    b2l_aud_bits(p0, B2L_MIC_GPP0 + 4, 1u << B2L_MIC_CS, 0);
    IODelay(1);
    for (int i = 3; i >= 0; i--) (void)b2l_mic_byte(p0, (uint8_t)(address >> (8 * i)));
    (void)b2l_mic_byte(p0, 0);
    (void)b2l_mic_byte(p0, 0);
    in = (uint16_t)(b2l_mic_byte(p0, (uint8_t)(out >> 8)) << 8);
    in = (uint16_t)(in | b2l_mic_byte(p0, (uint8_t)out));
    b2l_aud_bits(p0, B2L_MIC_GPP0 + 4, 1u << B2L_MIC_CS, 1u << B2L_MIC_CS);
    IODelay(1);
    return in;
}
static uint16_t b2l_mic_read(struct b2l_mic *c, uint32_t reg) { return b2l_mic_xfer(c->p0, reg | 0x80000000u, 0); }
static void b2l_mic_write(struct b2l_mic *c, uint32_t reg, uint16_t v) { (void)b2l_mic_xfer(c->p0, reg, v); }

/* the bits of mask, then read back: false, and said, if they did not take. Every change is said the first time only. */
static bool b2l_mic_set(struct b2l_mic *c, uint32_t reg, uint16_t mask, uint16_t value, struct b2l_aud_txt *t)
{
    const uint16_t was = b2l_mic_read(c, reg);
    b2l_mic_write(c, reg, (uint16_t)((was & ~mask) | (value & mask)));
    const uint16_t back = b2l_mic_read(c, reg);
    if (!c->said) {
        b2l_aud_ts(t, " "); b2l_aud_tx(t, reg, 4); b2l_aud_ts(t, ":"); b2l_aud_tx(t, was, 4);
        b2l_aud_ts(t, ">"); b2l_aud_tx(t, back, 4);
    }
    if (((back ^ value) & mask) == 0) return true;
    b2l_diag_record("B2L MIC: codec register %04x did not take: %04x, %04x wanted in %04x\n", reg, back, value, mask);
    return false;
}

static bool b2l_mic_steps(struct b2l_mic *c, const char *what, const struct b2l_mic_reg *r, unsigned n)
{
    struct b2l_aud_txt t = { {0}, 0 };
    bool ok = true;
    b2l_aud_ts(&t, "B2L MIC: "); b2l_aud_ts(&t, what); b2l_aud_ts(&t, ":");
    for (unsigned i = 0; ok && i < n; ++i) {
        ok = b2l_mic_set(c, r[i].reg, r[i].mask, r[i].value, &t);
        if (r[i].ms) IOSleep(r[i].ms);
    }
    if (!c->said) { b2l_aud_ts(&t, "\n"); b2l_diag_record("%s", t.s); }
    return ok;
}

/* ---- before anything is touched: everything this path stands on is up and clocked. A register of a block without its
 * clock stops the bus, so the order is B2LAudio.h's: what is always on first, then what it says is open. ---- */
static const char *b2l_path_look(struct b2l_mic *c)     /* what is missing, or null */
{
    const char *no = nullptr;
    if (!c->pmu) c->pmu = (volatile uint8_t *)ml_io_map(B2L_AUD_PMU_PA, 0x3000);
    if (!c->top) c->top = (volatile uint8_t *)ml_io_map(B2L_AUD_CMU_TOP_PA, 0x3000);
    if (!c->cmu0) c->cmu0 = (volatile uint8_t *)ml_io_map(B2L_MIC_CMU_PERIC0_PA, 0x4000);
    if (!c->p0) c->p0 = (volatile uint8_t *)ml_io_map(B2L_AUD_PERIC0_PIN_PA, 0x1000);
    if (!c->cmu) c->cmu = (volatile uint8_t *)ml_io_map(B2L_AUD_CMU_AUD_PA, 0x4000);
    if (!c->x) c->x = (volatile uint8_t *)ml_io_map(B2L_AUD_ABOX_SFR_PA, 0x4000);
    if (!c->pins) c->pins = (volatile uint8_t *)ml_io_map(B2L_AUD_AUD_PIN_PA, 0x1000);
    if (!c->pmu || !c->top || !c->cmu0 || !c->p0 || !c->cmu || !c->x || !c->pins) no = "a block could not be mapped";
    else if (!__atomic_load_n(&b2l_aud_svc.running, __ATOMIC_ACQUIRE)) no = "the loudspeaker's path does not run";
    else if (!(b2l_aud_rd(c->pmu, B2L_AUD_PMU_PD_AUD + 4) & 1u)) no = "the sound's power domain is off";
    else if (!(b2l_aud_rd(c->pmu, B2L_AUD_PMU_ABOX_PAD) & 0x800u)) no = "the sound's pins are held";
    else if (!b2l_aud_gate_open(b2l_aud_rd(c->top, B2L_AUD_TOP_AUD_CPU))) no = "the sound's clock is gated";
    else if (!b2l_aud_gate_open(b2l_aud_rd(c->top, B2L_MIC_TOP_PERIC0_BUS))) no = "PERIC0's clock is gated";
    else if (!b2l_aud_gate_open(b2l_aud_rd(c->cmu0, B2L_MIC_P0_GPIO_PCLK)) ||
        !b2l_aud_qch_open(b2l_aud_rd(c->cmu0, B2L_MIC_P0_GPIO_QCH))) no = "PERIC0's pins are gated";
    else if (((b2l_aud_rd(c->cmu, B2L_AUD_A_PLL_AUD0) >> 29) & 5u) != 5u) no = "PLL_AUD0 is not locked";
    else if (!b2l_aud_gate_open(b2l_aud_rd(c->cmu, B2L_AUD_A_ABOX_ACLK)) ||
        !b2l_aud_qch_open(b2l_aud_rd(c->cmu, B2L_AUD_A_QCH_ACLK))) no = "ABOX is gated";
    else if (!b2l_aud_gate_open(b2l_aud_rd(c->cmu, B2L_AUD_A_GPIO_PCLK)) ||
        !b2l_aud_qch_open(b2l_aud_rd(c->cmu, B2L_AUD_A_QCH_GPIO))) no = "the sound's pins are gated";
    else if (!(b2l_aud_rd(c->x, 0x14) & 1u)) no = "ABOX has no way to memory";
    return no;
}
/* UAIF0's bit of QCH_DISABLE; the speakers' service changes its own beside it (round 171). The service runs: b2l_path_look. */
static void b2l_mic_qch(volatile uint8_t *x, uint32_t value)
{
    IOSimpleLockLock(b2l_aud_svc.lock);
    b2l_aud_qch_bits(x, 1u << 2, value);
    IOSimpleLockUnlock(b2l_aud_svc.lock);
}
static const char *b2l_mic_look(struct b2l_mic *c)
{
    const char *no = b2l_path_look(c);
    if (!no && ((b2l_aud_rd(c->x, B2L_MIC_X_WDMA1) & 1u) || (b2l_aud_rd(c->x, B2L_MIC_X_WDMA1 + 0x30) >> 31))) no = "WDMA1 is running already";
    if (!no && c->kind == 1 && !c->headset) no = "there is no headset in the jack";
    return no;
}

/* the ring, once in a boot, and the first time iOS listens: contiguous memory may be short for a while, not for good */
static const char *b2l_mic_memory(struct b2l_mic *c)
{
    int32_t *va = nullptr;
    if (c->mem) return nullptr;
    c->mem = b2l_aud_dma_alloc(B2L_MIC_RING_BYTES + B2L_MIC_FENCE_BYTES, &va, &c->pa);
    c->ring = (int16_t *)(void *)va;
    return c->mem ? nullptr : "no memory for the ring below 4 GB";
}

/* ---- the codec, from nothing until it answers; with a jack to watch, also told to watch it. With hw held. ---- */
static bool b2l_codec_wake(struct b2l_mic *c, uint32_t who)
{
    if (c->users) { c->users = c->users | who; return true; }
    /* The reset held, then the supply, 5 ms (its ramp), then let go. Not when it only slept: its watch goes on meanwhile, and
     * Samsung's driver wakes it by its supply alone. */
    const bool slept = c->asleep;
    if (!slept) { c->rst_con = b2l_aud_rd(c->p0, B2L_AUD_GPG1); c->rst_dat = b2l_aud_rd(c->p0, B2L_AUD_GPG1 + 4); }
    c->asleep = c->answers = false;
    c->stage = B2L_MIC_S_RESET;
    if (!slept) b2l_mic_out(c->p0, B2L_AUD_GPG1, 0xfu, 1u, 1u, 0);

    uint8_t v = B2L_MIC_L18_ON_1V2, back = 0;
    int e = b2l_pmic_rw(B2L_MIC_PMIC_TYPE, B2L_MIC_L18CTRL, 0, &c->l18);
    if (!e) {
        c->stage = c->stage | B2L_MIC_S_L18;
        e = b2l_pmic_rw(B2L_MIC_PMIC_TYPE, B2L_MIC_L18CTRL, 1, &v);
        if (!e) e = b2l_pmic_rw(B2L_MIC_PMIC_TYPE, B2L_MIC_L18CTRL, 0, &back);
    }
    if (e || back != B2L_MIC_L18_ON_1V2) {
        b2l_diag_record("B2L MIC: the codec's supply does not go on: L18CTRL %02x -> %02x (err %d)\n", c->l18, back, e);
        return false;
    }
    IOSleep(5);

    c->gpp_con = b2l_aud_rd(c->p0, B2L_MIC_GPP0); c->gpp_dat = b2l_aud_rd(c->p0, B2L_MIC_GPP0 + 4);
    c->stage = c->stage | B2L_MIC_S_PINS;
    /* clock, out and select outputs, nobody selected; in an input. All while the reset is held (or, woken, with nobody selected) */
    b2l_mic_out(c->p0, B2L_MIC_GPP0, B2L_MIC_SPI_CON, 0x10110000u, B2L_MIC_SPI_DAT, 1u << B2L_MIC_CS);
    if (!slept) b2l_aud_bits(c->p0, B2L_AUD_GPG1 + 4, 1u, 1u);
    unsigned ms = 0;
    uint16_t id = 0, done = 0;
    IOSleep(5);
    for (; ms < 100 && !(id == B2L_MIC_ID && (done & 0x80u)); ++ms) {                       /* IRQ1_RAW_STATUS_1's BOOT_DONE */
        IOSleep(1);
        id = b2l_mic_read(c, 0);
        if (id == B2L_MIC_ID) done = b2l_mic_read(c, 0x1880);
        if (ms >= 20 && id != B2L_MIC_ID) {
            if (b2l_mic_slow) break;
            b2l_mic_slow = true;
            b2l_diag_record("B2L MIC: the codec is not heard at the fast clock (%04x): slowly from now on\n", id);
            ms = 0;
        }
    }
    if (id != B2L_MIC_ID) {
        b2l_diag_record("B2L MIC: the codec does not answer: register 0 is %04x, not 6371\n", id);
        return false;
    }
    if (!(done & 0x80u)) b2l_diag_record("B2L MIC: the codec has not said it started (%04x): going on\n", done);

    c->answers = true;
    if (c->jack && !b2l_jack_watch(c)) c->jack = false;     /* B2LJack.h finds it so; the microphones go on without */
    c->users = who;
    if (!(c->told & 1u)) b2l_diag_record("B2L MIC: codec %04x after %u ms, L18CTRL %02x -> %02x, gpp0 con %08x dat %02x, gpg1 con %08x dat %02x\n",
        id, ms + 5, c->l18, back, c->gpp_con, c->gpp_dat & 0xffu, c->rst_con, c->rst_dat & 0xffu);
    c->told |= 1u;
    return true;
}

/* ---- the codec's clock, and AIF1 for both ways. After b2l_codec_wake(), with hw held. ---- */
static bool b2l_codec_clock_steps(struct b2l_mic *c);
static bool b2l_codec_clock(struct b2l_mic *c, uint32_t who)
{
    if (c->clocked) { c->clocked |= who; return true; }
    c->clkout = b2l_aud_rd(c->pmu, B2L_MIC_PMU_CLKOUT0);
    c->stage = c->stage | B2L_MIC_S_MCLK;
    b2l_aud_wr(c->pmu, B2L_MIC_PMU_CLKOUT0, (c->clkout & ~(0x3fu << 8 | 1u)) | 1u << 8);
    IOSleep(1);
    const bool said = c->said;
    c->said = (c->told & 2u) != 0;
    const bool ok = b2l_codec_clock_steps(c);
    c->said = said;
    if (!ok || (c->headset && !b2l_jack_bias(c))) return false;
    c->told |= 2u;
    c->clocked = who;
    return true;
}
static bool b2l_codec_clock_steps(struct b2l_mic *c)
{
    if (!c->said) b2l_diag_record("B2L MIC: CLKOUT0 %08x -> %08x\n", c->clkout, b2l_aud_rd(c->pmu, B2L_MIC_PMU_CLKOUT0));

    if (!b2l_mic_steps(c, "fll1", b2l_mic_fll1, sizeof(b2l_mic_fll1) / sizeof(b2l_mic_fll1[0]))) return false;
    b2l_mic_write(c, 0x0172, (uint16_t)(b2l_mic_read(c, 0x0172) | 0x8000u));                /* CTRL_UPD, clears itself */
    b2l_mic_write(c, 0x0171, (uint16_t)(b2l_mic_read(c, 0x0171) & ~0x0004u));               /* HOLD off */
    bool lock = false;
    for (unsigned i = 0; i < 40 && !lock; ++i) {
        lock = (b2l_mic_read(c, 0x1881) & 0x0100u) != 0;                                    /* IRQ1_RAW_STATUS_2's FLL1_LOCK */
        if (!lock) IOSleep(1);
    }
    if (!lock) {
        b2l_diag_record("B2L MIC: FLL1 has not locked in 40 ms (IRQ1_RAW_STATUS_2 %04x)\n", b2l_mic_read(c, 0x1881));
        return false;
    }
    if (!b2l_mic_steps(c, "sysclk", b2l_mic_sysclk, sizeof(b2l_mic_sysclk) / sizeof(b2l_mic_sysclk[0])) ||
        !b2l_mic_steps(c, "aif1", b2l_mic_aif1, sizeof(b2l_mic_aif1) / sizeof(b2l_mic_aif1[0]))) return false;
    return true;
}

/* The last user's going: everything of the codec's back, however far it had come. With a jack to watch it is left as
 * Samsung's driver leaves it: its core without supply, its reset not held, its watch on (what that takes is the 1.8 V
 * supply's, which is on all day). */
static void b2l_codec_off(struct b2l_mic *c, uint32_t who)
{
    const unsigned stage = c->stage;
    c->clocked &= ~who;
    c->users = c->users & ~who;
    if (c->users) {
        if (!c->clocked && (stage & B2L_MIC_S_MCLK)) {  /* somebody only looks: not worth the clock */
            b2l_mic_write(c, 0x0101, (uint16_t)(b2l_mic_read(c, 0x0101) & ~0x0040u));
            b2l_mic_write(c, 0x0171, (uint16_t)(b2l_mic_read(c, 0x0171) & ~0x0001u));
            b2l_aud_wr(c->pmu, B2L_MIC_PMU_CLKOUT0, c->clkout);
            c->stage = stage & ~(unsigned)B2L_MIC_S_MCLK;
        }
        return;
    }
    c->clocked = 0;
    const bool sleep = c->jack && c->answers && !c->gone;
    if (sleep) b2l_jack_hush(c);
    if (!sleep && (stage & B2L_MIC_S_RESET)) b2l_aud_bits(c->p0, B2L_AUD_GPG1 + 4, 1u, 0);
    if (stage & B2L_MIC_S_MCLK) b2l_aud_wr(c->pmu, B2L_MIC_PMU_CLKOUT0, c->clkout);
    if (stage & B2L_MIC_S_PINS) {
        b2l_aud_bits(c->p0, B2L_MIC_GPP0, B2L_MIC_SPI_CON, c->gpp_con & B2L_MIC_SPI_CON);
        b2l_aud_bits(c->p0, B2L_MIC_GPP0 + 4, B2L_MIC_SPI_DAT, c->gpp_dat & B2L_MIC_SPI_DAT);
    }
    if (stage & B2L_MIC_S_L18) {
        /* Off, however it was found. Nothing but the codec hangs from this supply (the device tree) and S-Boot leaves it off:
         * found on, it was a recording's that a panic cut short, and put back "as found" it would stay on for good. */
        uint8_t v = (c->l18 & 0xc0u) || (c->l18 & 0x3fu) > B2L_MIC_L18_OFF_1V2 ? (uint8_t)B2L_MIC_L18_OFF_1V2 : c->l18;
        if (b2l_pmic_rw(B2L_MIC_PMIC_TYPE, B2L_MIC_L18CTRL, 1, &v) != 0) {
            b2l_diag_record("B2L MIC: the codec's supply did not go off (found at %02x)\n", c->l18);
        }
    }
    if (!sleep && (stage & B2L_MIC_S_RESET)) {      /* held low while the supply went; then as it was found */
        b2l_aud_bits(c->p0, B2L_AUD_GPG1 + 4, 1u, c->rst_dat & 1u);
        b2l_aud_bits(c->p0, B2L_AUD_GPG1, 0xfu, c->rst_con & 0xfu);
    }
    c->asleep = sleep;
    c->stage = stage & (B2L_MIC_S_ABOX | B2L_MIC_S_UAIF);
}

/* ---- a microphone on both slots of AIF1: the phone's two, or the headset's ---- */
static bool b2l_mic_headset_up(struct b2l_mic *c)
{
    const struct b2l_mic_place *m = &b2l_mic_places[2];
    c->stage = c->stage | B2L_MIC_S_CODEC;
    b2l_mic_write(c, m->volume, 0x4200u | 0x79u);                                           /* taken now (IN_VU) */
    const struct b2l_mic_reg one[] = {
        { m->control, 0x88fe, 0x80a0, 0 },          /* the high-pass filter, 16 dB, as Samsung records a headset */
        { m->volume, 0x61ff, 0x4079, 0 },           /* the input's second pair of pins (its "Mux B"), -3.5 dB, not muted */
        { 0x0300, m->enable, m->enable, 0 }, { 0x0519, 0x0003, 0x0003, 0 },
        { 0x0700, 0x00ff, m->source, 0 }, { 0x0708, 0x00ff, m->source, 0 },
    };
    if (!c->headset) { b2l_diag_record("B2L MIC: iOS asks for a headset's microphone, and there is none\n"); return false; }
    if (!b2l_mic_steps(c, "filter", b2l_mic_filter, sizeof(b2l_mic_filter) / sizeof(b2l_mic_filter[0])) ||
        !b2l_mic_steps(c, m->name, one, sizeof(one) / sizeof(one[0]))) return false;
    c->slot[0] = c->slot[1] = 2;
    return true;
}
static bool b2l_mic_inputs_up(struct b2l_mic *c)
{
    if (c->up_kind) return b2l_mic_headset_up(c);
    uint16_t sw = 0, enable = 0;
    c->stage = c->stage | B2L_MIC_S_CODEC;
    if (!b2l_mic_steps(c, "micbias1", b2l_mic_bias, sizeof(b2l_mic_bias) / sizeof(b2l_mic_bias[0]))) return false;
    if (!b2l_mic_steps(c, "filter", b2l_mic_filter, sizeof(b2l_mic_filter) / sizeof(b2l_mic_filter[0]))) return false;
    for (unsigned k = 0; k < 2; ++k) if (c->which & (1u << k)) { sw |= b2l_mic_places[k].sw; enable |= b2l_mic_places[k].enable; }
    /* MICBIAS1's switches to them, discharged when off; the bias settles */
    const struct b2l_mic_reg supply = { 0x021c, sw, sw, 5 };
    if (!b2l_mic_steps(c, "supply", &supply, 1)) return false;
    for (unsigned k = 0; k < 2; ++k) {
        const struct b2l_mic_place *m = &b2l_mic_places[k];
        if (!(c->which & (1u << k))) continue;
        b2l_mic_write(c, m->volume, (uint16_t)(0x0200u | c->vol));                          /* IN_VU: taken now; it reads back 0 */
        const struct b2l_mic_reg one[] = {
            { m->control, 0x9800, 0x8800, 0 },          /* the high-pass filter, its clock at MICBIAS1's level */
            { m->clock, 0x0700, 0x0500, 0 },            /* 3.072 MHz */
            { m->volume, 0x01ff, (uint16_t)c->vol, 0 }, /* not muted */
        };
        if (!b2l_mic_steps(c, m->name, one, sizeof(one) / sizeof(one[0]))) return false;
    }
    const struct b2l_mic_reg on[] = { { 0x0300, enable, enable, 0 }, { 0x0519, 0x0003, 0x0003, 0 } };   /* and AIF1's two slots */
    if (!b2l_mic_steps(c, "on", on, sizeof(on) / sizeof(on[0]))) return false;
    uint16_t st = 0;
    for (unsigned i = 0; i < 20 && (st & enable) != enable; ++i) { IOSleep(1); st = b2l_mic_read(c, 0x0301); }
    if (!(st & enable)) {
        b2l_diag_record("B2L MIC: the codec's inputs do not go on (INPUT_ENABLES_STATUS %04x)\n", st);
        return false;
    }
    /* the main one left, the top one right; one that is not wanted, or did not go on, is the other one */
    for (unsigned k = 0; k < 2; ++k) {
        c->slot[k] = st & enable & b2l_mic_places[k].enable ? k : 1 - k;
        if ((enable & b2l_mic_places[k].enable) && c->slot[k] != k) {
            b2l_diag_record("B2L MIC: the %s microphone does not go on (INPUT_ENABLES_STATUS %04x): the %s one twice\n", b2l_mic_places[k].name,
                st, b2l_mic_places[1 - k].name);
        }
    }
    const struct b2l_mic_reg slots[] = {
        { 0x0700, 0x00ff, b2l_mic_places[c->slot[0]].source, 0 }, { 0x0708, 0x00ff, b2l_mic_places[c->slot[1]].source, 0 },
    };
    return b2l_mic_steps(c, "slots", slots, sizeof(slots) / sizeof(slots[0]));
}

/* ---- ABOX's side: UAIF0 the master of the wires to the codec, neither side of it on yet. For the first of its users,
 * with hw held. ---- */
static bool b2l_uaif0_on(struct b2l_mic *c)
{
    volatile uint8_t *x = c->x, *cmu = c->cmu;
    if (c->stage & B2L_MIC_S_UAIF) return true;

    /* AUDIF / n = 1.536 MHz; PLL_AUD0 as B2LAudio.h's A2 reads it */
    const uint32_t pll0 = b2l_aud_rd(cmu, B2L_AUD_A_PLL_AUD0), pll3 = b2l_aud_rd(cmu, B2L_AUD_A_PLL_AUD0_K);
    const uint64_t m = (pll0 >> 16) & 0x3ffu, p = (pll0 >> 8) & 0x3fu, sh = pll0 & 7u;
    const uint64_t hz = p ? ((26000000ull * (uint64_t)((int64_t)(m << 16) + (int16_t)(pll3 & 0xffffu))) / (p << sh)) >> 16 : 0;
    const uint64_t f = hz / ((b2l_aud_rd(cmu, B2L_AUD_A_DIV_AUDIF) & 0x1ffu) + 1), n = (f + B2L_MIC_BCLK_HZ / 2) / B2L_MIC_BCLK_HZ;
    const uint64_t miss = f > n * B2L_MIC_BCLK_HZ ? f - n * B2L_MIC_BCLK_HZ : n * B2L_MIC_BCLK_HZ - f;
    if (n < 1 || n > 512 || miss * 1000 > f) {
        b2l_diag_record("B2L MIC: AUDIF at %llu Hz gives no 1.536 MHz\n", (unsigned long long)f);
        return false;
    }

    c->div = b2l_aud_rd(cmu, B2L_MIC_A_DIV_UAIF0); c->mux = b2l_aud_rd(cmu, B2L_MIC_A_MUX_UAIF0);
    c->gate = b2l_aud_rd(cmu, B2L_MIC_A_BCLK_UAIF0);
    c->pin_con = b2l_aud_rd(c->pins, 0x00); c->pin_pud = b2l_aud_rd(c->pins, 0x08);
    c->qch = b2l_aud_rd(x, B2L_AUD_X_QCH_DISABLE);
    c->c0 = b2l_aud_rd(x, B2L_MIC_X_UAIF0_CTRL0); c->c1 = b2l_aud_rd(x, B2L_MIC_X_UAIF0_CTRL1);
    c->stage = c->stage | B2L_MIC_S_UAIF;

    b2l_aud_wr(cmu, B2L_MIC_A_DIV_UAIF0, (c->div & ~0x1ffu) | (uint32_t)(n - 1));
    for (unsigned i = 0; i < 100 && (b2l_aud_rd(cmu, B2L_MIC_A_DIV_UAIF0) & (1u << 16)); ++i) IODelay(1);
    b2l_aud_wr(cmu, B2L_MIC_A_MUX_UAIF0, c->mux & ~1u);
    if (!b2l_aud_gate_open(c->gate)) b2l_aud_wr(cmu, B2L_MIC_A_BCLK_UAIF0, c->gate | (1u << 21));
    b2l_aud_bits(c->pins, 0x08, 0xffff0u, 0x11110u);                        /* aud-i2s0-bus: gpb0-1 to -4, function 2 */
    b2l_aud_bits(c->pins, 0x00, 0xffff0u, 0x22220u);

    b2l_aud_wr(x, B2L_MIC_X_UAIF0_CTRL1, B2L_MIC_UAIF0_CTRL1);
    b2l_aud_wr(x, B2L_MIC_X_UAIF0_CTRL0, (c->c0 & ~0x1bu) | 0x14u);         /* master, DATA_MODE; neither side on yet */
    b2l_mic_qch(x, 1u << 2);  /* UAIF0's bit clock stays on */
    if (!(c->told & 4u)) {
        c->told |= 4u;
        b2l_diag_record("B2L MIC: uaif0 bclk %llu Hz (%llu / %llu), ctrl0 %08x > %08x ctrl1 %08x > %08x, qch_disable %08x > %08x\n",
            (unsigned long long)(f / n), (unsigned long long)f, (unsigned long long)n, c->c0, b2l_aud_rd(x, B2L_MIC_X_UAIF0_CTRL0), c->c1,
            b2l_aud_rd(x, B2L_MIC_X_UAIF0_CTRL1), c->qch, b2l_aud_rd(x, B2L_AUD_X_QCH_DISABLE));
    }
    return true;
}
/* for the last of its users: both its sides are off by then */
static void b2l_uaif0_off(struct b2l_mic *c, uint32_t who)
{
    volatile uint8_t *x = c->x;
    if (!(c->stage & B2L_MIC_S_UAIF) || (c->clocked & ~who)) return;
    b2l_aud_wr(x, B2L_MIC_X_UAIF0_CTRL0, c->c0);
    b2l_aud_wr(x, B2L_MIC_X_UAIF0_CTRL1, c->c1);
    /* only UAIF0's bit: the others are the loudspeaker's */
    b2l_mic_qch(x, c->qch & (1u << 2));
    b2l_aud_bits(c->pins, 0x00, 0xffff0u, c->pin_con & 0xffff0u);
    b2l_aud_bits(c->pins, 0x08, 0xffff0u, c->pin_pud & 0xffff0u);
    b2l_aud_wr(c->cmu, B2L_MIC_A_BCLK_UAIF0, c->gate);
    b2l_aud_wr(c->cmu, B2L_MIC_A_MUX_UAIF0, c->mux);
    b2l_aud_wr(c->cmu, B2L_MIC_A_DIV_UAIF0, c->div);
    c->stage = c->stage & ~(unsigned)B2L_MIC_S_UAIF;
}

/* ---- UAIF0's microphone side, and WDMA1 into the ring ---- */
static bool b2l_mic_wdma_up(struct b2l_mic *c)
{
    volatile uint8_t *x = c->x;
    const uint32_t w = B2L_MIC_X_WDMA1;
    c->route = b2l_aud_rd(x, B2L_MIC_X_ROUTE1);
    c->spum0 = b2l_aud_rd(x, B2L_MIC_X_SPUM0); c->sbank = b2l_aud_rd(x, B2L_MIC_X_SBANK_NSRC0);
    c->stage = c->stage | B2L_MIC_S_ABOX;
    b2l_aud_wr(x, B2L_MIC_X_ROUTE1, (c->route & ~0xfu) | 8u);
    b2l_aud_wr(x, B2L_MIC_X_SPUM0, c->spum0 & ~((1u << 4) | (1u << 7)));    /* no rate converter, out to WDMA */
    b2l_aud_wr(x, B2L_MIC_X_SPUM3, 1u);
    b2l_aud_wr(x, B2L_MIC_X_SBANK_NSRC0, (c->sbank & ~0x3ff03ff0u) | (0x20u << 20) | 0x1000u);  /* 512 bytes at 0x1000 */

    b2l_aud_wr(x, w + 0x18, (b2l_aud_rd(x, w + 0x18) & 0xff000000u) | 0x800000u);            /* 0 dB */
    b2l_aud_wr(x, w + 0x08, (b2l_aud_rd(x, w + 0x08) & 0xfu) | (uint32_t)c->pa);
    b2l_aud_wr(x, w + 0x0c, (b2l_aud_rd(x, w + 0x0c) & 0xfu) | (uint32_t)(c->pa + B2L_MIC_RING_BYTES));
    b2l_aud_wr(x, w + 0x14, (b2l_aud_rd(x, w + 0x14) & 0xfu) | (uint32_t)c->pa);
    b2l_aud_wr(x, w + 0x10, (b2l_aud_rd(x, w + 0x10) & ~0xfff0u) | B2L_MIC_PERIOD_BYTES);
    const uint32_t ctrl = (b2l_aud_rd(x, w) & ~0x007f3f21u) | (0x9u << 8) | (1u << 5) | (8u << 19);     /* 16 bits x 2, burst 8 */
    /* never let it loose on an address it did not take */
    if (((b2l_aud_rd(x, w + 0x08) ^ (uint32_t)c->pa) & ~0xfu) || ((b2l_aud_rd(x, w + 0x14) ^ (uint32_t)c->pa) & ~0xfu) ||
        ((b2l_aud_rd(x, w + 0x0c) ^ (uint32_t)(c->pa + B2L_MIC_RING_BYTES)) & ~0xfu)) {
        b2l_diag_record("B2L MIC: WDMA1 did not take the ring's address (%08x %08x %08x): not started\n",
            b2l_aud_rd(x, w + 0x08), b2l_aud_rd(x, w + 0x0c), b2l_aud_rd(x, w + 0x14));
        return false;
    }
    b2l_aud_wr(x, w, ctrl);
    b2l_aud_wr(x, w, ctrl | 1u);
    for (unsigned i = 0; i < 200 && !(b2l_aud_rd(x, w + 0x30) >> 31); ++i) IODelay(10);
    const uint32_t st0 = b2l_aud_rd(x, w + 0x30);
    b2l_aud_wr(x, B2L_MIC_X_UAIF0_CTRL0, b2l_aud_rd(x, B2L_MIC_X_UAIF0_CTRL0) | 2u);        /* MIC_ENABLE */
    uint32_t st1 = st0;
    for (unsigned i = 0; i < 30 && st1 == st0; ++i) { IOSleep(1); st1 = b2l_aud_rd(x, w + 0x30); }
    if (!c->said || st1 == st0) {
        b2l_diag_record("B2L MIC: uaif0 ctrl0 %08x status %08x, route1 %08x, spum %08x > %08x, sbank %08x > %08x\n",
            b2l_aud_rd(x, B2L_MIC_X_UAIF0_CTRL0), b2l_aud_rd(x, B2L_MIC_X_UAIF0_STATUS), b2l_aud_rd(x, B2L_MIC_X_ROUTE1),
            c->spum0, b2l_aud_rd(x, B2L_MIC_X_SPUM0), c->sbank, b2l_aud_rd(x, B2L_MIC_X_SBANK_NSRC0));
        b2l_diag_record("B2L MIC: wdma1 ring %08x ctrl %08x status %08x > %08x: %s\n", (uint32_t)c->pa, b2l_aud_rd(x, w), st0, st1,
            st1 != st0 ? "moving" : "NOT MOVING");
    }
    return st1 != st0;
}

/* ---- everything back, in reverse, however far it had come. Nothing here waits without an end. ---- */
static void b2l_mic_down(struct b2l_mic *c)
{
    const bool entered = b2l_mic_enter(c);
    const unsigned stage = c->stage;
    if (stage & B2L_MIC_S_ABOX) {
        volatile uint8_t *x = c->x;
        const uint32_t w = B2L_MIC_X_WDMA1;
        b2l_aud_wr(x, B2L_MIC_X_UAIF0_CTRL0, b2l_aud_rd(x, B2L_MIC_X_UAIF0_CTRL0) & ~2u);
        b2l_aud_wr(x, w, b2l_aud_rd(x, w) & ~1u);
        unsigned ms = 0;
        for (; ms < 40 && (b2l_aud_rd(x, w + 0x30) >> 31); ++ms) b2l_mic_rest(c, 1);
        const bool idle = !(b2l_aud_rd(x, w + 0x30) >> 31);
        if (!idle) {            /* it may write the ring still: the ring stays, and so does what it hangs from */
            c->dead = c->harm = true;
            b2l_diag_record("B2L MIC: WDMA1 DOES NOT STOP (status %08x): no microphone until the next boot\n", b2l_aud_rd(x, w + 0x30));
        }
        b2l_aud_wr(x, B2L_MIC_X_ROUTE1, c->route);
        b2l_aud_wr(x, B2L_MIC_X_SPUM0, c->spum0);
        if (idle) b2l_aud_wr(x, B2L_MIC_X_SBANK_NSRC0, c->sbank);
        /* the fence after the ring: a WDMA told the wrong size would have run over it */
        b2l_aud_dma_clean((int32_t *)(void *)((uint8_t *)c->ring + B2L_MIC_RING_BYTES), B2L_MIC_FENCE_BYTES);
        const volatile uint32_t *fence = (const volatile uint32_t *)(const void *)((const uint8_t *)c->ring + B2L_MIC_RING_BYTES);
        unsigned broken = 0;
        for (unsigned i = 0; i < B2L_MIC_FENCE_BYTES / 4; ++i) broken += fence[i] != B2L_MIC_FENCE;
        if (broken) {
            c->dead = c->harm = true;
            b2l_diag_record("B2L MIC: WDMA1 WROTE PAST ITS RING (%u words): no microphone until the next boot\n", broken);
        }
    }
    b2l_uaif0_off(c, B2L_CODEC_MIC);
    if (stage & B2L_MIC_S_CODEC) {          /* the input, then its supplies; the reset takes the rest */
        const bool alone = !(c->users & ~(uint32_t)B2L_CODEC_MIC);
        b2l_mic_write(c, 0x0300, alone ? 0 : (uint16_t)(b2l_mic_read(c, 0x0300) & ~B2L_MIC_INPUTS));
        if (!alone) b2l_mic_write(c, 0x0519, (uint16_t)(b2l_mic_read(c, 0x0519) & ~3u));
        if (!c->up_kind) {
            b2l_mic_write(c, 0x021c, (uint16_t)(b2l_mic_read(c, 0x021c) & ~((c->which & 1u ? 0x0001u : 0u) | (c->which & 2u ? 0x0010u : 0u))));
            b2l_mic_write(c, 0x0218, (uint16_t)(b2l_mic_read(c, 0x0218) & ~1u));
            if (alone || !c->headset) b2l_mic_write(c, 0x0200, (uint16_t)(b2l_mic_read(c, 0x0200) & ~1u));
        }
    }
    c->stage = c->stage & ~(unsigned)(B2L_MIC_S_ABOX | B2L_MIC_S_CODEC);
    b2l_codec_off(c, B2L_CODEC_MIC);
    b2l_mic_leave(c, entered);
}

/* after b2l_mic_look() and b2l_mic_memory() found nothing missing */
static bool b2l_mic_up(struct b2l_mic *c)
{
    memset(c->ring, 0, B2L_MIC_RING_BYTES);         /* nothing of the last capture is there for the next one */
    uint32_t *fence = (uint32_t *)(void *)((uint8_t *)c->ring + B2L_MIC_RING_BYTES);
    for (unsigned i = 0; i < B2L_MIC_FENCE_BYTES / 4; ++i) fence[i] = B2L_MIC_FENCE;
    b2l_aud_dma_clean((int32_t *)(void *)c->ring, B2L_MIC_RING_BYTES + B2L_MIC_FENCE_BYTES);
    const bool entered = b2l_mic_enter(c);
    c->up_kind = c->kind;
    const bool ok = b2l_codec_wake(c, B2L_CODEC_MIC) && b2l_codec_clock(c, B2L_CODEC_MIC) && b2l_mic_inputs_up(c) && b2l_uaif0_on(c) &&
        b2l_mic_wdma_up(c);
    b2l_mic_leave(c, entered);
    if (!ok) b2l_mic_down(c);
    return ok;
}

/* on for iOS, and before that, while the mark says "trying", the round for nobody. What b2l_mic_look() looked at half a
 * second before is not looked at again: none of it goes off while the kernel runs. */
static bool b2l_mic_begin(struct b2l_mic *c)
{
    if (c->mark != 'D') {
        if (!b2l_mic_up(c)) return false;
        IOSleep(B2L_MIC_TURN_MS);
        b2l_mic_down(c);
        if (c->harm || c->gone) return false;
        c->said = true;
        b2l_diag_record("B2L MIC: the first time of this kernel: on, a turn of the ring, and off again without harm\n");
    }
    return b2l_mic_up(c);
}

/* ---- the reader ---- */

/* WDMA1's place in the ring, in frames, as B2LAudio.h reads RDMA0's; B2L_MIC_RING_FRAMES: it does not say */
static uint32_t b2l_mic_wpos(volatile uint8_t *x)
{
    const uint32_t st = b2l_aud_rd(x, B2L_MIC_X_WDMA1 + 0x30), off = ((st >> 12) & 0xffffu) << 4;
    const uint32_t p = off - off % B2L_MIC_PERIOD_BYTES + (st & 0xfffu);
    return (st >> 31) && p < B2L_MIC_RING_BYTES ? p / 4 : B2L_MIC_RING_FRAMES;
}

/* the frames written since the capture began; looked at often enough (B2L_MIC_LOOK_MS) that the ring cannot go round twice */
static void b2l_mic_follow(struct b2l_mic *c)
{
    const uint32_t w = b2l_mic_wpos(c->x);
    if (w >= B2L_MIC_RING_FRAMES) return;
    const uint32_t went = (w + B2L_MIC_RING_FRAMES - c->wlast) % B2L_MIC_RING_FRAMES;
    /* a step back of up to two periods is STATUS caught between its two fields, not a turn of the whole ring */
    if (went > B2L_MIC_RING_FRAMES - 2 * (B2L_MIC_PERIOD_BYTES / 4)) return;
    c->wtotal += went;
    c->wlast = w;
}

/* a new listener: nothing from before it opened the device */
static void b2l_mic_listen(struct b2l_mic *c)
{
    b2l_mic_follow(c);
    c->rtotal = c->start = c->wtotal;
    c->primed = false;
    c->gaps = c->late = 0;
    c->given = 0;
    memset(c->level, 0, sizeof(c->level));
    c->apart = 0;
}

/*
 * How many of the want frames a read may take now: all of them or none. The reader starts a little behind the newest
 * frame and stays there; when it comes too early it gets nothing this once and is let fall back, instead of a short
 * piece now and at every turn after. Nothing is given twice.
 */
extern "C" uint32_t b2l_mic_ready(uint32_t want, uint32_t kind)
{
    struct b2l_mic *c = &b2l_mic;
    if (!c->lock) return 0;
    if (want > B2L_MIC_READ_MOST) want = B2L_MIC_READ_MOST;
    IOLockLock(c->lock);
    if (!c->on || !want || kind != c->kind || kind != c->up_kind) { IOLockUnlock(c->lock); return 0; }
    b2l_mic_follow(c);
    const uint64_t fresh = c->wtotal > c->rtotal + B2L_MIC_FRESH ? c->wtotal - c->rtotal - B2L_MIC_FRESH : 0;
    const uint64_t need = c->primed ? want : (uint64_t)want + B2L_MIC_LAG;
    if (fresh < need) {
        if (c->primed) { c->primed = false; c->gaps++; }
        want = 0;
    } else {
        const uint64_t behind = (uint64_t)want + B2L_MIC_LAG;
        if (!c->given || fresh > (uint64_t)want + B2L_MIC_LAG_MOST) {       /* the first read begins here, whenever it comes */
            if (c->given) c->late += (uint32_t)(fresh - behind);
            c->rtotal += fresh - behind;
        }
        c->primed = true;
    }
    IOLockUnlock(c->lock);
    return want;
}

/* the frames b2l_mic_ready() promised, in pieces, two samples each: left the main microphone, right the top one */
extern "C" uint32_t b2l_mic_take(int16_t *out, uint32_t n, uint32_t kind)
{
    struct b2l_mic *c = &b2l_mic;
    uint32_t got = 0;
    if (!c->lock) return 0;
    IOLockLock(c->lock);
    if (c->on && c->primed && kind == c->kind && kind == c->up_kind) {
        const uint64_t most = c->wtotal > c->rtotal + B2L_MIC_FRESH ? c->wtotal - c->rtotal - B2L_MIC_FRESH : 0;
        if (n > most) n = (uint32_t)most;
        while (got < n) {
            const uint32_t at = (uint32_t)(c->rtotal % B2L_MIC_RING_FRAMES);
            const uint32_t run = n - got < B2L_MIC_RING_FRAMES - at ? n - got : B2L_MIC_RING_FRAMES - at;
            const int16_t *from = c->ring + 2 * at;
            b2l_aud_dma_clean((int32_t *)(void *)(c->ring + 2 * at), run * 4);      /* no processor writes the ring: this only
                                                                                     * drops what the cache holds of it */
            for (uint32_t i = 0; i < run; ++i) {
                int16_t *const to = out + 2 * (got + i);
                for (unsigned k = 0; k < 2; ++k) {
                    to[k] = from[2 * i + k];
                    b2l_mic_level_add(&c->level[k], to[k]);
                    c->stuck[k] = to[k] != c->last[k] ? 0 : c->stuck[k] < B2L_MIC_STUCK ? c->stuck[k] + 1 : B2L_MIC_STUCK;
                    c->last[k] = to[k];
                }
                const int32_t d = (int32_t)to[0] - to[1];
                c->apart += (uint64_t)((int64_t)d * d);
                if (c->stuck[0] >= B2L_MIC_STUCK) to[0] = to[1];
                else if (c->stuck[1] >= B2L_MIC_STUCK) to[1] = to[0];
            }
            got += run;
            c->rtotal += run;
        }
        c->given += got;
    }
    IOLockUnlock(c->lock);
    return got;
}

/* ---- its life ---- */

/* one more start that came to nothing; the third in a row is the last. With the lock held. */
static void b2l_mic_failed(struct b2l_mic *c, uint64_t now)
{
    c->again_ms = now + B2L_MIC_AGAIN_MS;
    if (++c->fails < B2L_MIC_FAILS_MOST || c->dead) return;
    c->dead = true;
    b2l_diag_record("B2L MIC: failed %u times: no microphone until the next boot\n", c->fails);
}
static void b2l_mic_report(const struct b2l_mic *c)
{
    b2l_diag_record("B2L MIC: iOS stops listening: %llu.%02llu s given of %llu.%02llu s recorded, %u gaps, %u frames left out as late\n",
        (unsigned long long)(c->given / 48000), (unsigned long long)(c->given % 48000 * 100 / 48000),
        (unsigned long long)((c->wtotal - c->start) / 48000), (unsigned long long)((c->wtotal - c->start) % 48000 * 100 / 48000),
        c->gaps, c->late);
    for (unsigned k = 0; k < 2 && (k == 0 || c->slot[0] != c->slot[1]); ++k) {
        const struct b2l_mic_level *l = &c->level[k];
        const uint32_t rms = b2l_mic_rms10(l);
        b2l_diag_record("B2L MIC: %s: RMS %u.%u, peak %u of 32768, zeroes %u of 1000 (noise of this RMS has %u): %s%s\n",
            b2l_mic_places[c->slot[k]].name, rms / 10, rms % 10, l->peak, b2l_mic_zeroes(l), b2l_mic_noise_zeroes(rms), b2l_mic_verdict(l),
            c->stuck[k] >= B2L_MIC_STUCK ? "; it STANDS STILL: iOS gets the other one" : "");
    }
    if (c->slot[0] != c->slot[1] && c->given) {
        const uint32_t apart = b2l_mic_isqrt(c->apart * 100 / c->given);
        b2l_diag_record("B2L MIC: the two apart: RMS %u.%u%s\n", apart / 10, apart % 10, apart ? "" : ": one signal twice, NOT two microphones");
    }
}

/* The mark on the disk, as the sensor hub's (b2l_shub.c): S, or T the second time, before the first register that this kernel
 * changes; D when all of it has been on and off again; F when it came to nothing and did no harm. Two tries that never ended
 * are the last. False: this kernel had its two. */
static bool b2l_mic_may(struct b2l_mic *c)
{
    if (c->mark == '?') {
        c->mark = c->mark_read();
        if (c->mark == 'T') {
            b2l_diag_record("B2L MIC: TWO TRIES NEVER ENDED: this kernel leaves the microphones alone; another build tries again\n");
            return false;
        }
    }
    return true;
}
/* The last thing before the hardware. Without a mark on the disk nothing would stop a phone that hangs here from hanging at
 * every recording: no mark, no start. */
static const char *b2l_mic_mark_first(struct b2l_mic *c)
{
    if (c->mark == 'D') return nullptr;                 /* it has all run before: nothing to write */
    const char next = c->mark == 'S' ? 'T' : 'S';
    c->before = c->mark;
    if (!c->mark_write(next)) return "the mark on the disk could not be written";
    c->mark = next;
    return nullptr;
}
/* A start that came to nothing is not "done": what comes after the place it stopped at has not run yet (ABOX's half, when the
 * codec does not answer), and is to run under a mark when it does. A try that never ended, before this one, stays counted. */
static void b2l_mic_mark_back(struct b2l_mic *c)
{
    const char back = c->before == 'S' ? 'S' : 'F';
    if (c->mark_write(back)) c->mark = back;
}
static void b2l_mic_mark_done(struct b2l_mic *c)
{
    c->mark = 'D';
    if (!c->mark_write('D')) b2l_diag_record("B2L MIC: the mark on the disk could not be made \"done\": the next boot tries afresh\n");
}

/*
 * One look at what is wanted and what is. Called and left with the lock held; let go around everything that waits.
 * Returns the milliseconds until the next look, 0: when somebody opens the device.
 */
static uint32_t b2l_mic_step(struct b2l_mic *c)
{
    const uint64_t now = b2l_mic_clock();
    if (c->up) {
        const char *why = nullptr;
        b2l_mic_follow(c);
        c->still = c->wtotal == c->wseen ? c->still + 1 : 0;
        c->wseen = c->wtotal;
        if (c->gone) why = "the phone goes off";
        else if (c->still >= B2L_MIC_STILL_LOOKS) why = "WDMA1 stands still";
        else if (!c->want && now - c->left_ms >= B2L_MIC_LINGER_MS) why = "nobody listens";
        else if (c->want && c->kind != c->up_kind) why = "iOS listens to the other one";
        else if (c->up_kind && !c->headset) why = "the headset is out";
        const bool mark = c->mark != 'D' && !c->gone && (why || now - c->up_ms >= B2L_MIC_MARK_MS);
        if (why) {
            c->on = false;
            if (c->still >= B2L_MIC_STILL_LOOKS) b2l_mic_failed(c, now);
            else c->fails = 0;
        }
        if (why || mark) {
            IOLockUnlock(c->lock);
            if (why) {
                b2l_mic_down(c);
                b2l_diag_record("B2L MIC: off after %llu ms: %s\n", (unsigned long long)(b2l_mic_clock() - c->up_ms), why);
            }
            if (mark && !c->harm) b2l_mic_mark_done(c);
            IOLockLock(c->lock);
            if (why) c->up = false;
        }
        return why ? 1 : B2L_MIC_LOOK_MS;
    }
    if (!c->want || c->dead || c->gone) return 0;
    if (now < c->again_ms) return (uint32_t)(c->again_ms - now);

    const char *const missed = c->missing;
    IOLockUnlock(c->lock);
    const bool may = b2l_mic_may(c);
    const char *no = nullptr;
    bool ok = false;
    if (may && !(no = b2l_mic_look(c)) && !(no = b2l_mic_memory(c)) && !(no = b2l_mic_mark_first(c))) {
        ok = b2l_mic_begin(c);
        if (!ok && c->mark != 'D' && !c->harm && !c->gone) b2l_mic_mark_back(c);
    }
    if (no && (!missed || strcmp(no, missed))) {
        b2l_diag_record("B2L MIC: not started, nothing touched: %s; asking again while iOS listens\n", no);
    }
    const uint64_t then = b2l_mic_clock();
    if (ok && c->up_kind) {
        b2l_diag_record("B2L MIC: listening after %llu ms: the headset's microphone\n", (unsigned long long)(then - now));
    } else if (ok) {
        c->said = true;
        b2l_diag_record("B2L MIC: listening after %llu ms: left the %s microphone, right the %s one, at %s%u.%u dB\n",
            (unsigned long long)(then - now), b2l_mic_places[c->slot[0]].name, b2l_mic_places[c->slot[1]].name, c->vol < 0x80 ? "-" : "+", (c->vol < 0x80 ? 0x80 - c->vol : c->vol - 0x80) / 2, (c->vol & 1u) * 5);
    }
    IOLockLock(c->lock);
    c->missing = no;
    if (!may) c->dead = true;
    if (no) {
        const uint32_t ms = ++c->waits > 3 ? B2L_MIC_RARELY_MS : B2L_MIC_AGAIN_MS;
        c->again_ms = then + ms;
        return ms;
    }
    c->waits = 0;
    if (!ok) {
        if (!c->dead) b2l_mic_failed(c, then);
        return c->dead ? 0 : B2L_MIC_AGAIN_MS;
    }
    c->up_ms = then;
    c->up = c->on = true;
    c->still = 0;
    c->wtotal = c->wseen = 0;
    c->wlast = b2l_mic_wpos(c->x) % B2L_MIC_RING_FRAMES;
    b2l_mic_listen(c);
    return B2L_MIC_LOOK_MS;
}

/*
 * The phone was told to go off and is still there, on a charger (B2LPower.cpp): iOS has gone and with it its last close(),
 * so as a rule nothing is up. If something is, its thread is let finish; if that does not run any more, it is done here.
 * No lock (its holder may have been stopped for good) and no sleep.
 */
extern "C" void b2l_mic_quiesce(void)
{
    struct b2l_mic *c = &b2l_mic;
    c->gone = true;
    for (unsigned ms = 0; c->stage && ms < B2L_MIC_QUIESCE_MS; ms += 10) IODelay(10000);
    if (!c->stage) return;
    b2l_diag_record("B2L MIC: still up with the phone off (%02x): switched off by hand\n", c->stage);
    b2l_jack_gone(c);
    b2l_mic_down(c);
}

#ifndef B2L_AUDIO_HOST_TEST
static void b2l_mic_thread(void *, wait_result_t)
{
    struct b2l_mic *c = &b2l_mic;
    IOLockLock(c->lock);
    for (;;) {
        const uint32_t ms = b2l_mic_step(c);
        if (!ms) {
            /* (open() needs the lock to ask: it cannot do so between the look and the sleep) */
            IOLockSleep(c->lock, &b2l_mic.want, THREAD_UNINT);
        } else {
            uint64_t at = 0;
            clock_interval_to_deadline(ms, kMillisecondScale, &at);
            IOLockSleepDeadline(c->lock, &b2l_mic.want, at, THREAD_UNINT);
        }
    }
}
extern "C" void thread_set_thread_name(thread_t, const char *);
static bool b2l_mic_thread_start(void)
{
    thread_t th;
    if (kernel_thread_start(b2l_mic_thread, nullptr, &th) != KERN_SUCCESS) return false;
    thread_set_thread_name(th, "b2l microphone");
    thread_deallocate(th);
    return true;
}
#endif

/* Once, before launchd: the boot arguments and a lock; no register, no thread. False: there is to be no device. */
extern "C" int b2l_mic_prepare(char (*mark_read)(void), int (*mark_write)(char state))
{
    struct b2l_mic *c = &b2l_mic;
    uint32_t which = 3, vol = B2L_MIC_VOL;
    PE_parse_boot_argn("b2l_mic", &which, sizeof(which));
    PE_parse_boot_argn("b2l_mic_vol", &vol, sizeof(vol));
    if (!which) { b2l_diag_record("B2L MIC: none (b2l_mic=0)\n"); return 0; }
    if (vol > B2L_MIC_VOL_MOST) {
        b2l_diag_record("B2L MIC: b2l_mic_vol=0x%x is more than 0x%x: refused, 0x%x\n", vol, B2L_MIC_VOL_MOST, B2L_MIC_VOL);
        vol = B2L_MIC_VOL;
    }
    c->which = which > 3 ? 3 : which;
    c->vol = vol;
    c->mark_read = mark_read;
    c->mark_write = mark_write;
    c->mark = '?';
    if (!c->hw) c->hw = IOLockAlloc();
    if (!c->lock) c->lock = IOLockAlloc();
    return c->lock != nullptr && c->hw != nullptr;
}

/* One listener at a time to each kind (the kernel calls close() at the last close only), and the last kind asked for is
 * the one that is heard: when a headset goes in or out iOS opens the new one before it closes the old. Only asks: the
 * thread does the rest. */
extern "C" int b2l_mic_open(uint32_t kind)
{
    struct b2l_mic *c = &b2l_mic;
    int e = 0;
    if (!c->lock) return ENXIO;
    IOLockLock(c->lock);
    if (c->dead) e = ENXIO;
    else if (kind > 1) e = ENXIO;
    else if (c->want && c->kind == kind) e = EBUSY;
    else if (!c->thread && !(c->thread = b2l_mic_thread_start())) e = ENOMEM;
    if (!e) {
        c->want = true;
        c->kind = kind;
        if (c->waits) { c->waits = 0; c->again_ms = 0; c->missing = nullptr; }  /* nothing was touched: look at once, and say it anew */
        if (c->on) b2l_mic_listen(c);       /* it is still up from the last one */
        else { c->given = c->wtotal = c->start = 0; c->gaps = c->late = 0; c->apart = 0; memset(c->level, 0, sizeof(c->level)); }
        IOLockWakeup(c->lock, (void *)&b2l_mic.want, false);
    }
    IOLockUnlock(c->lock);
    return e;
}

extern "C" void b2l_mic_close(uint32_t kind)
{
    struct b2l_mic *c = &b2l_mic;
    if (!c->lock) return;
    IOLockLock(c->lock);
    if (c->want && c->kind == kind) {
        c->want = false;
        c->left_ms = b2l_mic_clock();
        if (c->on) b2l_mic_follow(c);
        b2l_mic_report(c);
        IOLockWakeup(c->lock, &b2l_mic.want, false);
    }
    IOLockUnlock(c->lock);
}
#endif /* B2L_MIC_H */

/* SPDX-License-Identifier: BSD-2-Clause
 * Round 151: the speakers' protection: the program in each amplifier's own
 * processor, given to it, started and spoken to.
 *
 * Part of B2LAudio.h, which includes it: the bus, its helpers and the log are
 * defined there. b2l_amp_plan.h says what the program is and how it lies in
 * the image; without it nothing here runs and the sound goes straight to the
 * amplifiers, as in every build before this one.
 *
 * The registers, their values and the order are facts from Samsung's drivers
 * for this phone (sound/soc/codecs/cs35l41.c, wm_adsp.c, drivers/mfd/cirrus-*.c;
 * no code is taken from them) and from the phone's device tree and mixer paths:
 *
 * 1. with the amplifier in standby, the three memories (26 KB of program, 4 KB
 *    of tuning each);
 * 2. the processor's sample rates (0: the amplifier's own), its memory
 *    protection opened to it, the processor on;
 * 3. what it listens to: the sound twice (Android's "DSP RX2 Source" ASPRX1),
 *    the voltage and the current of the coil (the chip's defaults), battery,
 *    class H, temperature; the noise gate of the two channels (device tree:
 *    threshold 6, delay 2);
 * 4. the coil's resistance and the room's temperature as measured at the
 *    factory: this phone has no such file (/efs/cirrus, looked for in round
 *    151), and Samsung's driver then gives 8580 and 23, which is done here.
 * To play, the amplifier takes its sound from the processor instead of from
 * the bus, with the four measuring converters on; when it is up, the program is
 * told to go on (a mailbox, with an answer), and before it goes down, to pause.
 * No answer, or not the right one: the sound comes from the bus again, as
 * before, until the next boot.
 *
 * iOS's volume: on Android the sound that reaches the amplifier already has the
 * volume in it, and that is what the program must see to judge the membrane.
 * So once a program is there the volume is in the samples (b2l_audio_sink())
 * and the amplifier's own stays at its ceiling.
 *
 * The bus is two pins moved by hand, 30 KB for each amplifier: a piece every
 * step of the service's thread, only while nothing plays; some five seconds
 * after the boot's own silent check it is over. b2l_audio_dsp=0: never.
 */
#ifndef B2L_AMP_GUARD_H
#define B2L_AMP_GUARD_H
#include "b2l_amp_plan.h"

#define B2L_GUARD_PIECE       240u   /* bytes a step: whole groups of 12 (X, Y) and of 20 (P), as Samsung's writes are */
#define B2L_GUARD_NONE        0u
#define B2L_GUARD_WAITS       1u     /* to be loaded, or being loaded */
#define B2L_GUARD_READY       2u
#define B2L_GUARD_OUT         3u     /* something went wrong: not before the next boot */

struct b2l_aud_guard {
    const uint8_t *plan;
    uint32_t length, at, done;       /* the piece being sent begins at `at`; `done` of its bytes are there */
    uint32_t bytes, began;           /* sent to the amplifier being loaded, and the step it began at */
    volatile uint32_t state[2];
    unsigned amp, tries;             /* whose turn it is (2: over), and how often this piece failed */
    unsigned said, reports, late;    /* log lines; and the orders to pause that had no answer */
};

/* registers */
#define B2L_CS_PCM_SOURCE       0x04c00u   /* 6:0: 0x08 the bus's first slot, 0x32 the processor's first output */
#define B2L_CS_IRQ1_STATUS2     0x10014u
#define B2L_CS_IRQ2_STATUS2     0x10814u
#define B2L_CS_IRQ2_MASK2       0x10914u
#define B2L_CS_MBOX_STATE       0x13004u   /* 0 running, 1 paused, 2 ready to begin again */
#define B2L_CS_MBOX_ORDER       0x13020u   /* 1 pause, 2 go on */
#define B2L_CS_ORDER_GIVEN      (1u << 20) /* IRQ2: an order is there for the program */
#define B2L_CS_ORDER_TAKEN      (1u << 21) /* IRQ1: it took it */
#define B2L_CS_CORE             0x02bc1000u
#define B2L_CS_LOCK             0x02bc3140u
#define B2L_CS_STATE            0x02800050u   /* the program's own words, a register each: state, heartbeat */
#define B2L_CS_BEAT             0x02800054u
#define B2L_CS_REPORT           0x02800434u   /* since last read: the coil's highest temperature (14 bits of fraction), the
                                               * membrane's farthest (19), how often each limit was passed, mutes */

/* `n` bytes (a multiple of 4) to registers one after the other, one transfer.  0, or the step that failed. */
static unsigned b2l_aud_block(struct b2l_aud_bus *b, uint8_t addr, uint32_t reg, const uint8_t *data, uint32_t n)
{
    unsigned step = 0;
    b2l_aud_start(b);
    if (!b2l_aud_put(b, (uint8_t)(addr << 1))) step = 1;
    for (unsigned i = 0; !step && i < 4; ++i) if (!b2l_aud_put(b, (uint8_t)(reg >> (24 - 8 * i)))) step = 2 + i;
    for (uint32_t i = 0; !step && i < n; ++i) if (!b2l_aud_put(b, data[i])) step = 10;
    b2l_aud_stop(b);
    return b->stuck ? 7 : step;
}

/* An order to the program and its answer.  0 = taken, and the program is in the state `want`; 1 the bus, 2 not taken
 * within 10 ms, 3 another state (in *state). */
static unsigned b2l_aud_guard_order(struct b2l_aud_bus *b, uint8_t addr, uint32_t order, uint32_t want, uint32_t *state)
{
    uint32_t v = 0;
    bool taken = false;
    *state = ~0u;
    if (b2l_aud_write32(b, addr, B2L_CS_IRQ2_STATUS2, B2L_CS_ORDER_GIVEN) || b2l_aud_write32(b, addr, B2L_CS_IRQ1_STATUS2, B2L_CS_ORDER_TAKEN) ||
        b2l_aud_upd(b, addr, B2L_CS_IRQ2_MASK2, B2L_CS_ORDER_GIVEN, 0, nullptr) == 2 || b2l_aud_write32(b, addr, B2L_CS_MBOX_ORDER, order)) return 1;
    for (unsigned ms = 0; ms < 10 && !taken; ++ms) {
        IOSleep(1);
        if (b2l_aud_read32(b, addr, B2L_CS_IRQ1_STATUS2, &v)) return 1;
        taken = (v & B2L_CS_ORDER_TAKEN) != 0;
    }
    if (taken) b2l_aud_write32(b, addr, B2L_CS_IRQ1_STATUS2, B2L_CS_ORDER_TAKEN);
    if (b2l_aud_upd(b, addr, B2L_CS_IRQ2_MASK2, B2L_CS_ORDER_GIVEN, B2L_CS_ORDER_GIVEN, nullptr) == 2 ||
        b2l_aud_read32(b, addr, B2L_CS_MBOX_STATE, state)) return 1;
    return !taken ? 2 : *state != want ? 3 : 0;
}

/* The three memories are there: the processor on.  0 = on, 1 the bus, 2 its memories have no size, 3 the program's
 * first words do not read back. */
static unsigned b2l_aud_guard_start(struct b2l_aud_bus *b, unsigned a, uint32_t id[2])
{
    const uint8_t addr = (uint8_t)(0x40 + a);
    static const uint8_t open[18] = { 0x08, 0x0c, 0x14, 0x18, 0x1c, 0x20, 0x24, 0x2c, 0x30, 0x34, 0x38, 0x3c, 0x44, 0x48, 0x4c, 0x50, 0x54, 0x5c };
    static const uint32_t hears[8] = { 0x08, 0x08, 0x18, 0x19, 0x28, 0x21, 0x3a, 0x3b };   /* the sound twice, coil's voltage and
                                                                                           * current, battery, class H, temperature, none */
    uint32_t size[4] = { 0, 0, 0, 0 };
    /* the program's name for itself, a word a register (its header is at the start of X) */
    if (b2l_aud_read32(b, addr, 0x0280000cu, &id[0]) || b2l_aud_read32(b, addr, 0x02800028u, &id[1])) return 1;
    if (id[0] == 0 || id[0] == 0xffffffu || id[1] == 0) return 3;
    for (unsigned i = 0; i < 8; ++i)
        if (b2l_aud_upd(b, addr, 0x02b80080u + 8 * i, 0x1f, 0, nullptr) == 2 || b2l_aud_upd(b, addr, 0x02b80280u + 8 * i, 0x1f, 0, nullptr) == 2) return 1;
    IODelay(300);
    static const uint32_t sizes[4] = { 0x025e0010, 0x025e0038, 0x025e0018, 0x025e003c };   /* X: all, a bank; Y: all, a bank */
    for (unsigned i = 0; i < 4; ++i) if (b2l_aud_read32(b, addr, sizes[i], &size[i])) return 1;
    if (!size[1] || !size[3]) return 2;
    if (b2l_aud_write32(b, addr, B2L_CS_LOCK, 0x5555) || b2l_aud_write32(b, addr, B2L_CS_LOCK, 0xaaaa)) return 1;
    for (unsigned i = 0; i < 2; ++i) {
        const uint32_t banks = size[2 * i] / size[2 * i + 1];
        if (b2l_aud_write32(b, addr, 0x02bc3000u + 4 * i, banks >= 32 ? ~0u : (1u << banks) - 1)) return 1;
    }
    for (unsigned i = 0; i < sizeof(open); ++i) if (b2l_aud_write32(b, addr, 0x02bc3000u + open[i], ~0u)) return 1;
    if (b2l_aud_write32(b, addr, B2L_CS_LOCK, 0)) return 1;
    for (unsigned i = 0; i < 8; ++i) if (b2l_aud_write32(b, addr, 0x04c40u + 4 * i, hears[i])) return 1;
    for (unsigned i = 0; i < 2; ++i) if (b2l_aud_upd(b, addr, 0x12004u + 4 * i, 0x10f07u, 0x10206u, nullptr) == 2) return 1;
    if (b2l_aud_upd(b, addr, B2L_CS_CORE, 1, 1, nullptr) == 2) return 1;
    /* resistance, room, "there is one", their sum */
    static const uint32_t factory[4] = { 8580, 23, 1, 8581 };
    for (unsigned i = 0; i < 4; ++i) if (b2l_aud_write32(b, addr, 0x02800224u + 4 * i, factory[i])) return 1;
    return 0;
}
#endif

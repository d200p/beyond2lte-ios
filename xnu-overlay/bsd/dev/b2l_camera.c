// SPDX-License-Identifier: APSL-2.0
/*
 * S10 port, round 144: the Galaxy S10's cameras behind /dev/hakios-camera: a sensor powered and told its registers, its
 * frames taken off the wire by the Exynos's own camera link and DMA, its exposure and its lens set as the library in
 * cameracaptured asks (userspace/camera27), which makes the picture.
 *
 * From malthiscode/ios-b1lte (branch ios-27 at 8063f4d), drivers/camera/B2LCamSensor.h, B2LCamStream.h and B2LCamFocus.h,
 * under the Apple Public Source License 2.0 by that tree's NOTICE; its design follows Scion's drivers for the Galaxy S9.
 * There the wide camera was SEEN in iOS's viewfinder on this phone's model. MODIFIED on 23 December 2026, in C and in one
 * file. What is theirs: the order of the power-up, of the link's and the DMA's start and stop, the pointer checked
 * against the filled slots, the two buses driven by their pins. What is this tree's:
 *   - the DMA reaches memory through the domain's SysMMU, as the video block does here (b2l_mfc.c): any pages will do, so
 *     nothing is kept from the boot on for the camera (24 MB in one piece there), and a DMA gone wrong faults rather than
 *     write over something else;
 *   - four sensors in one table (camera/b2l_cam_model.h), one at a time; the front one is new, and like the telephoto and
 *     the ultra-wide NOT SEEN by anybody outside Samsung's kernel;
 *   - the wait for a frame sleeps; a frame says the exposure it was taken with, not the one written last;
 *   - the register tables come from the kernel image's slot (camera/b2l_cam_slot.h), filled on the owner's computer;
 *   - the shared pins' banks through b2l_pins_rmw(), the S2MPB02 through B2LTorch.cpp, which has its bus.
 *
 * What is safe about it. No camera is touched before a program reads the device, nor in the first 45 seconds of a boot
 * (cameracaptured looks at its cameras at every start of iOS): until then a read is told to come back. Two minutes into a
 * boot the supplies are looked at, once: a restart with a camera in use leaves them on. Until a kernel has seen a sensor
 * through (frames for a while, and off again), a mark is on the disk while it is switched on or off, and two that never
 * ended keep that kernel from trying it again (b2l_cam_mark_next). Every wait ends; whatever fails, everything that was
 * switched on is switched off, in order, and the reader is told to come back, or, when the camera is not to be tried
 * again, EIO. A camera nobody reads for five seconds is switched off too. The power domain and the panel's, which feeds
 * it, are looked at before any register behind them: an access to a block without power hangs this chip.
 *
 * Boot arguments: b2l_camera=0 leaves the test pattern (as an empty slot does); b2l_camera_lenses= the sensors offered, a
 * bit for each number (2 wide, 4 front, 8 ultra-wide, 0x10 telephoto; 0x1e by itself; 6: the two of the builds before the
 * 142nd), which kern.b2l_camera_lenses tells the library in cameracaptured; b2l_camera_rear=N the back camera's frames from sensor N instead, to look at one in the Camera app;
 * b2l_camera_focus=0 leaves the lens motors alone, b2l_camera_iris=0 the wide camera's aperture (2: only without its test after the start), b2l_camera_steady=0 its lens as it hangs, not held against the
 * hand's shaking (round 168); b2l_camera_fast=0 no more than 30 frames a second (round 177); b2l_camera_bayer= the order of the colours told to iOS (0 RGGB, 1 GRBG,
 * 2 GBRG, 3 BGGR; 1 by itself) and b2l_camera_black= the black level (64), should the picture's colours be wrong. Log lines
 * start with "B2L CAMERA:". docs/camera-bringup.md.
 */
#if defined(ARM64_BOARD_CONFIG_B2L)
#include <kern/clock.h>
#include <kern/locks.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include <kern/thread_call.h>
#include <libkern/libkern.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include <sys/errno.h>
#include <sys/fcntl.h>
#include <sys/kauth.h>
#include <sys/mount.h>
#include <sys/param.h>
#include <sys/proc.h>
#include <sys/sysctl.h>
#include <sys/systm.h>
#include <sys/uio.h>
#include <sys/vnode.h>
#include <sys/vnode_if.h>
#include <arm64/b2l_diag.h>
#include "camera/b2l_cam_model.h"
#include "camera/b2l_cam_slot.h"
#include "camera/b2l_cam_steady.h"
#include "mfc/b2l_mfc.h"
#include "mfc/b2l_mfc_mark.h"
#include "b2l_try.h"
#include "mfc/b2l_sysmmu.h"
#undef bits                      /* kern/bits.h's, should a header bring it: this file has its own */

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern void delay(int usec);
extern void b2l_sha256(const void *, size_t, uint8_t[32]);
extern void b2l_pins_rmw(volatile uint32_t *reg, uint32_t mask, uint32_t value);        /* b2l_shub.c */
extern void b2l_pins_low(volatile uint32_t *bank, unsigned pin);
extern int b2l_s2mpb02_read(uint8_t reg, uint8_t *value);                               /* iokit/Kernel/arm/B2LTorch.cpp */
extern int b2l_s2mpb02_write(uint8_t reg, uint8_t value);
extern bool b2l_rate_camera(bool on);                                                   /* iokit/Kernel/arm/B2LMali.cpp */

void b2l_camera_init(void);
int b2l_camera_open(struct proc *p);
bool b2l_camera_streams(void);
int b2l_camera_read(struct uio *uio);
int b2l_camera_command(uint32_t command, uint32_t a, uint32_t b, uint32_t c);
void b2l_camera_close(void);
void b2l_camera_quiesce(void);

#define say(...)                b2l_diag_record("B2L CAMERA: " __VA_ARGS__)

#define GPIO_PERIC0_PA          0x10430000ull
#define GPIO_PERIC1_PA          0x10830000ull
#define GPIO_CMGP_PA            0x15c30000ull
#define PIN_CON                 0x0
#define PIN_DAT                 0x4
#define PB03_ADDRESS            0x56            /* the S2MPB03, on a pin of each of two CMGP banks */
#define PB03_SCL_BANK           0xc0            /* gpm6 */
#define PB03_SDA_BANK           0xe0            /* gpm7 */

#define PMU_PA                  0x15860000ull
#define PMU_PANEL_STATUS        0x1e04          /* the display's domain, this one's parent; bit 0: on */
#define PMU_DOMAIN_CONFIG       0x2500
#define PMU_DOMAIN_STATUS       0x2504
#define CMU_TOP_PA              0x1a240000ull
#define TOP_SENSOR_MUX(n)       (0x1010 + 4 * (n))      /* 0: the 26 MHz oscillator */
#define TOP_SENSOR_DIV(n)       (0x180c + 4 * (n))
#define TOP_SENSOR_GATE(n)      (0x2028 + 4 * (n))
#define TOP_SENSOR_QCH(n)       (0x3008 + 4 * (n))
#define TOP_BUS_MUX             0x1094
#define TOP_BUS_DIV             0x1884
#define TOP_BUS_GATE            0x20a0
#define GATE_ON                 ((1u << 20) | (1u << 21))       /* manual, open */
#define CMU_PA                  0x17000000ull   /* the domain's own clocks */
#define CMU_BUS_USER            0x0100          /* bit 4: CMU_TOP's clock rather than the oscillator's; bit 7: busy */
#define CMU_BUSP_DIV            0x1804          /* [2:0] the divider of the registers' clock, less one; bit 16: busy */
#define CMU_QCH_LINK(n)         (0x304c + 4 * (n))
#define CMU_QCH_DMA             0x305c
#define CMU_QCH_TOP             0x3064
#define CMU_QCH_SYSMMU          0x3088
#define QCH_REQ                 (1u << 1)
#define SYSREG_PA               0x17020000ull
#define SYSREG_DMA_INPUT(n)     (0x40c + 4 * (n))       /* 0: the link of the same number */
#define SYSREG_PHY_RESET        0x500           /* a bit a PHY; 0 holds it */
#define LINK_PA(n)              (0x17030000ull + 0x10000ull * (n))
#define DMA_PA(n)               (0x170a0000ull + 0x10000ull * (n))
#define DMA_TOP_PA              0x170e0000ull
#define SYSMMU_PA               0x17210000ull
#define PHY_PA                  0x19160000ull
#define MONITOR_DOMAIN          0x82000410u     /* the secure monitor's "a power domain came on (1), goes off (0)" call */
#define MONITOR_THIS            0x17010204u
#define MONITOR_GROUP           2u

/* a link */
#define LINK_CTRL               0x004           /* 0 on, 1 reset, [9:8] lanes - 1, [11:10] by channel, [19:16] take the shadow, 20 its Q-channel, 21 C-PHY */
#define LINK_MASK0              0x010
#define LINK_SOURCE0            0x014
#define  LINK_ERRORS0           0x000fff1fu
#define LINK_MASK1              0x018
#define LINK_SOURCE1            0x01c
#define LINK_CONFIG(c)          (0x040 + 0x10 * (c))
#define LINK_SIZE(c)            (0x044 + 0x10 * (c))
#define LINK_FRAMES             0x100
#define LINK_DEBUG              0x500
#define LINK_PHY_STATUS         0x700
#define LINK_PHY_CTRL           0x704           /* 0 clock lane, [4:1] data lanes */
#define FORMAT_RAW10            0x2bu
#define FORMAT_USER             0x3fu
/* its DMA's first channel, and what the four channels share */
#define DMA_CTRL                0x000           /* 0 on, 1 the pointer moves by itself, 2.. a frame's bit */
#define DMA_FORMAT              0x004
#define DMA_ADDRESS(i)          (0x010 + 4 * (i))
#define DMA_NOW                 0x090           /* 0 at work, [6:2] the pointer */
#define DMA_WIDTH               0x0a4
#define DMA_SEQUENCE            0x0b0
#define DMA_DATA                0x400
#define DMA_MASK                0x404
#define DMA_SOURCE              0x408
#define  DMA_FRAME_BEGAN        (1u << 4)
#define  DMA_FRAME_ENDED        (1u << 8)
#define  DMA_ERROR              (1u << 12)
#define  DMA_ABORTED            (1u << 16)
#define DMA_ABORT               0x414
#define DMA_ERROR_CODE          0x418
#define DMA_INPUT_FORMAT        0x41c

#define START_AFTER_MS          45000u          /* of the boot: iOS has started, the torch's driver has found the S2MPB02 */
#define SWEEP_AFTER_MS          120000u         /* of the boot: the supplies a restart left on */
#define COME_BACK_MS            100u
#define FRAME_WAIT_MS           1000u           /* more than two of the longest frames, B2L_CAM_FRAME_MS_MOST */
#define FRAME_LOOK_US           500u
#define FIRST_WAIT_MS           300u            /* the first one of a stream that has begun: two frames more than this, and it is known not to come */
#define BAD_ROW_MOST            3u              /* frames in a row with an error on their way that are not given; a fourth is, so that no lens goes dark for it */
#define FRAME_EARLY_US          3000u           /* looked for from so long before its end is due: a sleep may last a millisecond longer than asked */
#define FAILED_REST_MS          300u            /* after a start that failed: what the supplies fed is to be empty before the next */
/* a rest on a bus, of which a clock is three (two low, one high): under 400 kHz with the pins' own time. Samsung runs these at 400 kHz and 1 MHz */
#define SENSOR_BUS_NS           700u
#define LENS_BUS_NS             2000u
#define IRIS_BUS_NS             1000u
#define IRIS_TEST_AFTER_MS      50000u          /* of the boot */
#define IRIS_TEST_REST_MS       400u            /* between two moves, for who looks at the lens */
#define PB03_BUS_NS             5000u
#define STREAM_ON_MS            300u            /* and a frame: a sensor counts whole ones */
#define UNREAD_MS               5000u           /* nobody reads: off */
#define TRY_LASTS_NS            (2 * NSEC_PER_SEC)      /* a stream that lasts this long was a good start */
#define AWAKE_MOST_US           5000u           /* as the phone goes off: a longer pause ends what it is in */
#define LOCK_WAIT_MS            500u            /* the phone going off waits this long for a camera being switched on or off */
#define FAILURES_MOST           3u              /* starts of one sensor that fail, in one boot */
#define EXPLAIN_MOST            8u              /* the registers written to the log, in one boot */
#define FILL                    0xa5a5a5a5a5a5a5a5ull
#define LENSES_USUAL            ((1u << B2L_CAM_WIDE) | (1u << B2L_CAM_FRONT) | (1u << B2L_CAM_TELE) | (1u << B2L_CAM_ULTRA))
#define STRIDE_MOST             5760u           /* the ultra-wide's, every pixel */
#define ROWS_AT_ONCE            4u

/* the commands of userspace/camera27/hakios.camera.h, and its frame */
enum { COMMAND_EXPOSURE = 1, COMMAND_KEEP, COMMAND_SENSOR, COMMAND_FOCUS, COMMAND_APERTURE, COMMAND_RATE };
struct frame_header {
	char magic[8];
	uint32_t header_bytes, width, height, stride, format, bayer, black;
	uint64_t sequence, time;
	uint32_t exposure_lines, line_ns, gain, gain_unity, gain_max, frame_lines, frame_lines_min, frame_lines_max, margin;
	uint32_t sensor, focus;
	uint32_t lenses;                /* the sensors that can be asked for, a bit each (reserved[0]: 0 from another kernel) */
	uint32_t aperture;              /* tenths: 15, 24; 0xffff while it moves (reserved[1]: 0 from another kernel, and where there is one alone) */
	uint32_t focus_far, focus_near; /* the lens's places for what is far and what is nearest (0: not known) */
	uint32_t whole;                 /* 2: it is of every pixel; 1: the sensor could be asked for that; 0: it could not */
	uint32_t module_red, module_blue;       /* what this module gives for its maker's white, in 1/4096ths of green (0: not known) */
};
_Static_assert(sizeof(struct frame_header) == 128, "hakios.camera.h's frame");

/* Filled by the script; volatile, because a compiler sees only zeros here. */
__attribute__((used, aligned(16)))
volatile struct b2l_cam_slot b2l_cam_slot_image = { B2L_CAM_SLOT_MAGIC_INIT, 0, 0, { 0 }, { 0 } };

static LCK_GRP_DECLARE(camera_grp, "b2l_camera");
static LCK_MTX_DECLARE(camera_lock, &camera_grp);       /* all of what follows, and the hardware */

static bool offered;                            /* the slot holds tables, and no boot argument says no */
static uint32_t lenses, rear;
static bool focus_wanted = true, iris_wanted = true, iris_seen;     /* (seen: it has moved in this boot, by its test or in a stream) */
static uint32_t iris_last = B2L_CAM_F15;        /* where the last stream left it */
static bool steady_wanted = true;
static uint32_t bayer = B2L_CAM_BAYER_GRBG, black = B2L_CAM_BLACK;
static uint64_t made_at;
static uint8_t kernel_digest[32];
static thread_call_t unread_call, sweep_call, iris_call;

static vm_offset_t pins[2], cmgp, pmu, cmu_top, cmu, sysreg, dma_top, sysmmu, phy, links[B2L_CAM_LINKS], dmas[B2L_CAM_LINKS];
static uint32_t *tables;
static struct ring { void *memory; uint8_t *at; bool mapped; } rings[2];        /* the viewfinder's slots, and those of every pixel */
static uint8_t *ring;                           /* the one in use */
static void *tables_memory;
static uint8_t packed[STRIDE_MOST * ROWS_AT_ONCE];

static uint32_t wanted = B2L_CAM_WIDE;          /* the sensor asked for last */
/*
 * Every pixel (round 153): a stream of the viewfinder's becomes, when a photograph is asked for, one of the sensor's whole
 * resolution, and goes back after it (mode_to()).
 */
static bool whole_wanted;                       /* COMMAND_SENSOR's b is 1 */
static uint32_t wholes;                         /* the sensors that have such a mode in this image, a bit each */
static bool whole_bad[B2L_CAM_COUNT];           /* it did not work in this boot: no more */
static struct b2l_cam_sensor whole_sensor;      /* the one that is on, as it is then */
/* Round 177: sixty frames a second (b2l_cam_fast_of()): asked for; the sensors that can, a bit each; the one that is on, as it is then */
static bool fast_wanted;
static uint32_t fasts;
static struct b2l_cam_sensor fast_sensor;
static uint32_t failures[B2L_CAM_COUNT];
static bool gave[B2L_CAM_COUNT];         /* frames, in this boot: it is there, and works */
static bool marked[2 * B2L_CAM_COUNT];          /* this kernel has seen it through (then: with every pixel): no mark any more */
static char mark_before[2 * B2L_CAM_COUNT];     /* the letter on the disk before the one under way */
static bool swept;                              /* the supplies have been looked at in this boot */
static bool based;                              /* and what the phone keeps on, which iOS found off */
static struct b2l_cam_exposure last_exposure[B2L_CAM_COUNT];    /* where a stream left it: the next one begins there */
static bool broken;                             /* the DMA did not stop: its memory is kept, and no camera until the next boot */
static volatile bool halting;                   /* the phone goes off: no sleeping, no waiting for others */

/*
 * Round 149: the processor's own I2C controllers of the wide, the ultra-wide and the front camera (HSI2C, n 0 to 2). By hand the
 * wide one's registers took 874 ms (boot 157), the greater part of what opening the camera takes, with a processor at it all
 * along. Fed from the 26 MHz crystal, which always runs: at 1 MHz's settings that gives 867 kHz, and no other clock is touched.
 * The registers are Samsung's i2c-exynos5.c, the clocks its cal-if tables; facts, no line of theirs.
 */
#define HARD_BUSES              3u
#define CMU_PERIC1_PA           0x10800000ull
#define HARD_PA(n)              (0x10860000ull + 0x10000ull * (n))
#define HARD_USER(n)            (0x0120 + 0x20 * (n))   /* bit 4: CMU_TOP's clock rather than the crystal's; bit 7: busy */
#define HARD_DIV(n)             (0x1800 + 4 * (n))      /* [3:0] less one; bit 16: busy */
#define HARD_RESET_GATE(n)      (0x2008 + 4 * (n))
#define HARD_BIT_GATE(n)        (0x2034 + 8 * (n))
#define HARD_BUS_GATE(n)        (0x2038 + 8 * (n))
#define HARD_QCH(n)             (0x3014 + 4 * (n))
#define HARD_MARK_PATH          "/usr/local/lib/.b2l-camera-bus"
#define I2C_CTL                 0x00
#define  I2C_MASTER             (1u << 3)
#define  I2C_RECEIVES           (1u << 6)
#define  I2C_SENDS              (1u << 7)
#define  I2C_RESET              (1u << 31)
#define I2C_FIFO_CTL            0x04
#define I2C_TRAILING            0x08
#define I2C_INT_ENABLE          0x20    /* (the line to the processor is not taken: these only show in the status) */
#define I2C_INT_STATUS          0x24
#define  I2C_DONE               (1u << 7)
#define  I2C_WRONG              (0xfu << 8)     /* nobody answered, the bus lost, a time gone by */
#define I2C_FIFO_STATUS         0x30
#define  I2C_IN_EMPTY           (1u << 24)
#define  I2C_OUT_EMPTY          (1u << 8)
#define  I2C_OUT_FULL           (1u << 7)
#define I2C_OUT                 0x34
#define I2C_IN                  0x38
#define I2C_CONF                0x40
#define  I2C_AUTO               (1u << 31)
#define I2C_AUTO_CONF           0x44
#define  I2C_READ               (1u << 16)
#define  I2C_STOP               (1u << 17)
#define  I2C_RUN                (1u << 31)
#define I2C_TIMEOUT             0x48
#define I2C_STATE               0x50
#define  I2C_BUSY               (1u << 17)
#define I2C_FS1                 0x60
#define I2C_FS2                 0x64
#define I2C_FS3                 0x68
#define I2C_ADDRESS             0x70
#define I2C_USI                 0xc4
#define HARD_FS_DIV             1u              /* 26 MHz / (1 MHz * 15): a bit is 15 * (1 + 1) clocks */
#define HARD_FS_HIGH            0xe0u           /* 4 * 26 / (2 * 10) = 5 zeros from the right */
#define HARD_FS_START           0xf0u           /* one less */
#define HARD_MOST               62u             /* bytes of a message: they fit in the controller whole, whatever takes the processor away */
#define HARD_BYTE_NS            11000u
#define HARD_SLACK_NS           2000000u        /* a sensor may hold the clock */

/* two lines of a bus, driven by their pins: an input is high, by the board's resistor; an output is low */
struct wires {
	vm_offset_t block;
	uint8_t bank[2], pin[2];                /* 0 the clock, 1 the data */
	uint16_t ns;                            /* a rest: a third of a clock */
	bool stuck;
	vm_offset_t hard;                       /* round 149: the controller that drives them instead; 0: by hand */
};

static vm_offset_t cmu_peric1, hard_blocks[HARD_BUSES];
static bool hard_looked, hard_there, hard_never_rests;
static bool hard_bad[HARD_BUSES];               /* it did not do what the pins by hand then did: by hand for the rest of the boot */

static struct {
	const struct b2l_cam_sensor *s;         /* NULL: nothing is on */
	uint32_t which, given_as;
	struct wires bus, lens_bus;
	/* what was switched on, and as it was found */
	bool powered, domain_mine, clocked, linked, isolated, translating;
	uint32_t rails_mine;                    /* a bit a rail */
	uint8_t rail_was[B2L_CAM_RAILS + 1];
	uint8_t buck_volts_was;
	bool sensor_clock;
	uint32_t sensor_clock_was[4];
	bool hard_on;
	uint32_t hard_was[6];
	uint32_t top_gate_was, top_mux_was, top_div_was, user_was, qch_was[4], input_was, dma_top_was[4];
	/* the stream */
	struct b2l_cam_exposures exposures;
	uint32_t gain_most;
	bool lens;
	uint32_t lens_at;
	struct b2l_cam_lens_moves lens_moves;
	struct b2l_cam_lens_places places;
	struct wires iris_bus;
	struct b2l_cam_iris iris;
	uint64_t iris_up_at;            /* 0: it is not switched on */
	bool steady;                    /* its processor holds the lens against the hand's shaking, */
	uint8_t steady_at;              /* and was told this place of the focus */
	uint32_t slot_bytes, slot_offset, written;
	uint64_t sequence, started_at, read_at, ended_at;       /* nanoseconds */
	uint32_t last;                  /* where the DMA's pointer was for the frame handled last; B2L_CAM_SLOTS: there was none */
	bool sure;                      /* the frame given is the one that ended at ended_at, not perhaps one before it */
	bool proven;                    /* it has given frames for TRY_LASTS_NS */
	bool stuck;                     /* the DMA did not stop */
	bool whole;                     /* the frames are of every pixel */
	uint32_t given;                 /* frames, since the mode was last changed */
	struct b2l_cam_exposure back_to;        /* the viewfinder's exposure, while they are */
	uint32_t late, link_errors, link_error_bits, dma_errors, overtaken;
	uint32_t bad_row, bad;          /* not given for an error, in a row and in all */
	bool quiet;                     /* its lines are read twice since this stream began: it is not stopped in its first three frames */
} cam;

/* round 171: frames come: the memory is not to slow down under a picture that stands still (B2LMali.cpp) */
static volatile bool streams;
bool
b2l_camera_streams(void)
{
	return streams;
}

/* ---- registers, time ------------------------------------------------------------------------------------------------ */

static inline uint32_t
rd(vm_offset_t base, uint32_t off)
{
	return *(volatile uint32_t *)(base + off);
}

static inline void
wr(vm_offset_t base, uint32_t off, uint32_t value)
{
	__builtin_arm_dsb(15);
	*(volatile uint32_t *)(base + off) = value;
	__builtin_arm_dsb(15);
}

static inline void
bits(vm_offset_t base, uint32_t off, uint32_t mask, uint32_t value)
{
	wr(base, off, (rd(base, off) & ~mask) | (value & mask));
}

static uint64_t
now_ns(void)
{
	uint64_t ns = 0;

	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	return ns;
}

/*
 * Not for less than this: asleep when it is worth it, awake when the phone is going off, which wakes a sleeper too
 * (b2l_camera_quiesce). What is left of a short pause is then passed awake; a long one ends there: false, and what it is a
 * part of is to be given up.
 */
static bool
pause_us(uint32_t us)
{
	if (us >= 200 && !halting) {
		const uint64_t until = now_ns() + us * NSEC_PER_USEC;
		uint64_t now;

		assert_wait_timeout((event_t)&cam, THREAD_UNINT, us, NSEC_PER_USEC);
		thread_block(THREAD_CONTINUE_NULL);
		now = now_ns();
		us = now < until ? (uint32_t)((until - now) / NSEC_PER_USEC) : 0;
	}
	if (halting && us > AWAKE_MOST_US) {
		return false;
	}
	for (; us > 1000; us -= 1000) {
		delay(1000);
	}
	if (us != 0) {
		delay((int)us);
	}
	return true;
}

static bool
wait_bits(vm_offset_t base, uint32_t off, uint32_t mask, uint32_t want, uint32_t us)
{
	for (uint32_t i = 0; i < us; i += 10) {
		if ((rd(base, off) & mask) == want) {
			return true;
		}
		delay(10);
	}
	return (rd(base, off) & mask) == want;
}

static uint64_t
monitor(uint64_t function, uint64_t first, uint64_t second, uint64_t third)
{
	register uint64_t x0 __asm__("x0") = function;
	register uint64_t x1 __asm__("x1") = first;
	register uint64_t x2 __asm__("x2") = second;
	register uint64_t x3 __asm__("x3") = third;

	__asm__ volatile ("smc #0" : "+r" (x0), "+r" (x1), "+r" (x2), "+r" (x3) : :
	    "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
	return x0;
}

/* ---- the buses: I2C by hand, as seen working there ------------------------------------------------------------------------ */

enum { BUS_OK, BUS_NO_ANSWER, BUS_HELD };

/*
 * A rest shorter than a sleep, looked for on the clock. Not delay(): where the processor's idle latency is not known, and here
 * it is not, XNU's puts the thread to sleep however little is asked, and a microsecond was eighteen (boot 154: 3.7 seconds
 * to tell the wide camera its registers, 1.5 the front one, which is what opening and changing the camera took).
 */
static void
rest_ns(uint32_t ns)
{
	const uint64_t until = now_ns() + ns;

	while (now_ns() < until) {
	}
}

static void
wire(struct wires *w, unsigned line, bool low)
{
	if (low) {
		b2l_pins_low((volatile uint32_t *)(w->block + w->bank[line]), w->pin[line]);
	} else {
		b2l_pins_rmw((volatile uint32_t *)(w->block + w->bank[line] + PIN_CON), 0xfu << (4 * w->pin[line]), 0);
	}
}

static bool
wire_high(const struct wires *w, unsigned line)
{
	return ((rd(w->block, w->bank[line] + PIN_DAT) >> w->pin[line]) & 1) != 0;
}

/* the clock let go, and up: whoever is spoken to may hold it down for a while */
static bool
clock_up(struct wires *w)
{
	wire(w, 0, false);
	for (unsigned i = 0; i < 1000 && !wire_high(w, 0); i++) {
		if (i < 50) {
			rest_ns(1000);
		} else {
			delay(20);
		}
	}
	w->stuck = w->stuck || !wire_high(w, 0);
	rest_ns(w->ns);
	return !w->stuck;
}

static void
clock_down(struct wires *w)
{
	wire(w, 0, true);
	rest_ns(w->ns);
}

static bool
bus_begin(struct wires *w)
{
	w->stuck = false;
	wire(w, 1, false);
	wire(w, 0, false);
	rest_ns(w->ns);
	w->stuck = !wire_high(w, 0) || !wire_high(w, 1);
	return !w->stuck;
}

static bool
bus_start(struct wires *w)
{
	wire(w, 1, false);
	rest_ns(w->ns);
	if (!clock_up(w) || !wire_high(w, 1)) {
		w->stuck = true;
		return false;
	}
	wire(w, 1, true);
	rest_ns(w->ns);
	if (!wire_high(w, 0)) {         /* no start was seen, and what follows would be data */
		w->stuck = true;
		return false;
	}
	clock_down(w);
	return true;
}

static bool
bus_out(struct wires *w, uint8_t byte)
{
	for (int i = 7; i >= 0; i--) {
		const bool one = ((byte >> i) & 1) != 0;

		wire(w, 1, !one);
		rest_ns(w->ns);
		if (!clock_up(w) || (one && !wire_high(w, 1))) {
			w->stuck = true;
			return false;
		}
		clock_down(w);
	}
	wire(w, 1, false);
	rest_ns(w->ns);
	if (!clock_up(w)) {
		return false;
	}
	const bool taken = !wire_high(w, 1);

	clock_down(w);
	return taken;
}

static uint8_t
bus_in(struct wires *w, bool more)
{
	uint8_t byte = 0;

	wire(w, 1, false);
	for (unsigned i = 0; i < 8; i++) {
		rest_ns(w->ns);
		if (!clock_up(w)) {
			return 0;
		}
		byte = (uint8_t)(byte << 1 | wire_high(w, 1));
		clock_down(w);
	}
	wire(w, 1, more);
	rest_ns(w->ns);
	if (clock_up(w)) {
		clock_down(w);
	}
	return byte;
}

static int
bus_end(struct wires *w, bool ok)
{
	if (!w->stuck) {
		wire(w, 1, true);
		rest_ns(w->ns);
		(void)clock_up(w);
		wire(w, 1, false);
		rest_ns(w->ns);
		w->stuck = w->stuck || !wire_high(w, 1);
	}
	wire(w, 1, false);
	wire(w, 0, false);
	return w->stuck ? BUS_HELD : ok ? BUS_OK : BUS_NO_ANSWER;
}

/* the controller from its reset, as the stock driver sets it */
static void
hard_begin(vm_offset_t h)
{
	bits(h, I2C_CTL, I2C_RESET, I2C_RESET);
	bits(h, I2C_CTL, I2C_RESET, 0);
	bits(h, I2C_FS3, 0xffu << 16, HARD_FS_DIV << 16);
	bits(h, I2C_FS2, 0xffu, HARD_FS_HIGH);
	bits(h, I2C_FS1, 0xffu << 16, HARD_FS_START << 16);
	wr(h, I2C_CTL, I2C_MASTER);
	wr(h, I2C_TRAILING, 0xffffff);
	bits(h, I2C_CONF, I2C_AUTO, I2C_AUTO);
	bits(h, I2C_TIMEOUT, 1u << 31, 0);
	wr(h, I2C_FIFO_CTL, 3u | 8u << 4 | 8u << 16);
	wr(h, I2C_INT_ENABLE, I2C_DONE | I2C_WRONG);
}

/* one way of a message, at most HARD_MOST bytes */
static int
hard_way(vm_offset_t h, uint8_t address, const uint8_t *out, uint8_t *in, unsigned bytes, bool last)
{
	const uint64_t most = (uint64_t)(bytes + 1) * HARD_BYTE_NS + HARD_SLACK_NS;
	uint64_t until = now_ns() + most;
	const uint32_t what = bytes | (in != NULL ? I2C_READ : 0) | (last ? I2C_STOP : 0);
	unsigned at = 0;

	wr(h, I2C_INT_STATUS, rd(h, I2C_INT_STATUS));
	wr(h, I2C_ADDRESS, 7u << 24 | (uint32_t)address << 10);
	wr(h, I2C_CTL, I2C_MASTER | (in != NULL ? I2C_RECEIVES : I2C_SENDS));
	wr(h, I2C_AUTO_CONF, what);
	wr(h, I2C_AUTO_CONF, what | I2C_RUN);
	for (;;) {
		/* (looked at before the state: a thread that slept meanwhile finds it done, not late) */
		const bool late = now_ns() > until;
		const uint32_t status = rd(h, I2C_INT_STATUS);
		uint32_t fifo = rd(h, I2C_FIFO_STATUS);
		const unsigned before = at;

		while (at < bytes && (fifo & (in != NULL ? I2C_IN_EMPTY : I2C_OUT_FULL)) == 0) {
			if (in != NULL) {
				in[at++] = (uint8_t)rd(h, I2C_IN);
			} else {
				wr(h, I2C_OUT, out[at++]);
			}
			fifo = rd(h, I2C_FIFO_STATUS);
		}
		if ((status & I2C_WRONG) != 0) {
			hard_begin(h);
			return BUS_NO_ANSWER;
		}
		if (at == bytes && (status & I2C_DONE) != 0 && (in != NULL || (fifo & I2C_OUT_EMPTY) != 0)) {
			break;
		}
		if (at != before) {
			until = now_ns() + most;
		} else if (late) {
			hard_begin(h);
			return BUS_HELD;
		}
		rest_ns(1000);
	}
	/* the stop condition itself; a controller whose bit says something else is waited for once */
	for (unsigned i = 0; last && !hard_never_rests && (rd(h, I2C_STATE) & I2C_BUSY) != 0; i++) {
		hard_never_rests = i == 100;
		rest_ns(1000);
	}
	return BUS_OK;
}

/* one message: `out` written, then `in` read */
static int
bus_message(struct wires *w, uint8_t address, const uint8_t *out, unsigned outs, uint8_t *in, unsigned ins)
{
	bool ok;

	if (w->hard != 0) {
		const int answer = hard_way(w->hard, address, out, NULL, outs, ins == 0);

		return answer != BUS_OK || ins == 0 ? answer : hard_way(w->hard, address, NULL, in, ins, true);
	}
	if (!bus_begin(w)) {
		return BUS_HELD;
	}
	ok = bus_start(w) && bus_out(w, (uint8_t)(address << 1));
	for (unsigned i = 0; ok && i < outs; i++) {
		ok = bus_out(w, out[i]);
	}
	if (ok && ins != 0) {
		ok = bus_start(w) && bus_out(w, (uint8_t)(address << 1 | 1));
	}
	for (unsigned i = 0; ok && i < ins; i++) {
		in[i] = bus_in(w, i + 1 < ins);
		ok = !w->stuck;
	}
	return bus_end(w, ok);
}

static const char *
bus_said(int result)
{
	return result == BUS_OK ? "answered" : result == BUS_HELD ? "bus held" : "no answer";
}

/* the sensor's registers: 16 bits of address, one or two bytes */
static bool
sensor_put(uint16_t reg, uint16_t value, uint8_t bytes)
{
	const uint8_t out[4] = { (uint8_t)(reg >> 8), (uint8_t)reg, (uint8_t)(bytes == 2 ? value >> 8 : value), (uint8_t)value };

	return bus_message(&cam.bus, cam.s->address, out, 2u + bytes, NULL, 0) == BUS_OK;
}

static int
sensor_get(uint16_t reg, uint8_t *in, unsigned bytes)
{
	const uint8_t out[2] = { (uint8_t)(reg >> 8), (uint8_t)reg };

	return bus_message(&cam.bus, cam.s->address, out, 2, in, bytes);
}

static bool
sensor_list(const struct b2l_cam_write list[B2L_CAM_WRITES_MOST])
{
	for (unsigned i = 0; i < B2L_CAM_WRITES_MOST && list[i].reg != 0; i++) {
		if (list[i].bytes == 0) {
			if (!pause_us(list[i].value * 1000u)) {
				return false;
			}
		} else if (!sensor_put(list[i].reg, list[i].value, list[i].bytes)) {
			return false;
		}
	}
	return true;
}

/* many words to one place, or from it on. The controller is given as many at a time as it holds */
static bool
sensor_burst(const struct b2l_cam_op *op)
{
	struct wires *w = &cam.bus;
	uint32_t i = 0;

	if (w->hard != 0) {
		uint8_t out[HARD_MOST];
		bool ok = true;

		while (ok && i < op->count && !halting) {
			/* (0x6f12 is a window that moves by itself) */
			const uint16_t reg = op->reg == 0x6f12 ? op->reg : (uint16_t)(op->reg + 2 * i);
			unsigned bytes = 2;

			out[0] = (uint8_t)(reg >> 8);
			out[1] = (uint8_t)reg;
			for (; i < op->count && bytes < HARD_MOST; i++, bytes += 2) {
				const uint32_t word = op->data[3 * i + 1];

				out[bytes] = (uint8_t)(word >> 8);
				out[bytes + 1] = (uint8_t)word;
			}
			ok = bus_message(w, cam.s->address, out, bytes, NULL, 0) == BUS_OK;
		}
		return ok && i == op->count;
	}
	if (!bus_begin(w)) {
		return false;
	}
	bool ok = bus_start(w) && bus_out(w, (uint8_t)(cam.s->address << 1)) && bus_out(w, (uint8_t)(op->reg >> 8)) && bus_out(w, (uint8_t)op->reg);

	for (; ok && i < op->count; i++) {
		const uint32_t word = op->data[3 * i + 1];

		ok = !halting && bus_out(w, (uint8_t)(word >> 8)) && bus_out(w, (uint8_t)word);
	}
	return bus_end(w, ok) == BUS_OK;
}

/* the frames a sensor has sent since its stream began; 0xff: it sends none */
static uint8_t
sensor_count(void)
{
	uint8_t count = 0xee;

	(void)sensor_get(0x0005, &count, 1);
	return count;
}

/* ---- the supplies, the pins, the sensor's clock ------------------------------------------------------------------------------- */

static bool
chip_get(unsigned chip, uint8_t reg, uint8_t *value)
{
	struct wires w = { cmgp, { PB03_SCL_BANK, PB03_SDA_BANK }, { 0, 0 }, PB03_BUS_NS, false };

	return chip != 0 ? b2l_s2mpb02_read(reg, value) == 0 : bus_message(&w, PB03_ADDRESS, &reg, 1, value, 1) == BUS_OK;
}

static bool
chip_put(unsigned chip, uint8_t reg, uint8_t value)
{
	struct wires w = { cmgp, { PB03_SCL_BANK, PB03_SDA_BANK }, { 0, 0 }, PB03_BUS_NS, false };
	const uint8_t out[2] = { reg, value };
	uint8_t back = 0;

	if (chip != 0) {
		return b2l_s2mpb02_write(reg, value) == 0;
	}
	if (bus_message(&w, PB03_ADDRESS, out, 2, NULL, 0) == BUS_OK && chip_get(0, reg, &back) && back == value) {
		return true;
	}
	say("S2MPB03 register %02x: wrote %02x, reads %02x\n", reg, value, back);
	return false;
}

static bool
rail_get(unsigned rail, uint8_t *now, uint8_t *buck_volts)
{
	uint8_t on;
	const struct b2l_cam_rail r = b2l_cam_rail_of(rail, &on);

	return chip_get(r.chip, r.reg, now) && (rail != B2L_CAM_RAIL_BUCK || chip_get(1, B2L_CAM_BUCK_VOLTS, buck_volts));
}

/*
 * The supplies found on though no camera of ours is, once in a boot: the two chips are not the main one, and a restart by the
 * keys or after a panic switches nothing off. Whether they keep their outputs through it is not known: the line says it.
 * Off again they go, the buck that feeds the 1.05 V ones last. One at another voltage is not ours, and is left.
 */
static void
supplies_rest(void)
{
	uint32_t on = 0, off = 0, other = 0, unread = 0;

	for (unsigned rail = 0; rail <= B2L_CAM_RAIL_BUCK; rail++) {
		uint8_t now = 0, volts = 0, bits_on;
		const struct b2l_cam_rail r = b2l_cam_rail_of(rail, &bits_on);

		if (!rail_get(rail, &now, &volts)) {
			unread |= 1u << rail;
			continue;
		}
		switch (b2l_cam_rail_found(rail, now, volts)) {
		case B2L_CAM_FOUND_ON:
			on |= 1u << rail;
			off |= chip_put(r.chip, r.reg, now & (uint8_t)~bits_on) ? 1u << rail : 0;
			break;
		case B2L_CAM_FOUND_HALF:
		case B2L_CAM_FOUND_OTHER:
			other |= 1u << rail;
			break;
		}
	}
	swept = unread == 0;
	say("supplies as this boot finds them (a bit each): on %#x, switched off %#x; at another voltage or half on %#x; not read %#x\n", on, off,
	    other, unread);
	if (on != 0) {
		(void)pause_us(20000);          /* a sensor switched on again too soon does not begin from nothing */
	}
}

/*
 * The two converters Samsung's kernel has on all the time (b2l_cam_bases), on: the voltage first, then both of its bits. Said
 * once in a boot, and whenever one was not as it was left. One that does not come on is no reason to stop: a sensor that
 * needs it does not answer, and says so.
 */
static void
bases_up(void)
{
	bool wrote = false;

	for (unsigned i = 0; i < B2L_CAM_BASES; i++) {
		const struct b2l_cam_base *b = &b2l_cam_bases[i];
		uint8_t ctrl = 0, volts = 0;
		bool ok = true, told, on;

		if (!chip_get(1, b->ctrl, &ctrl) || !chip_get(1, b->volts, &volts)) {
			say("%s cannot be read\n", b->name);
			continue;
		}
		told = b->want == 0 || volts == b->want;
		on = (ctrl & B2L_CAM_BUCK_ON) == B2L_CAM_BUCK_ON;
		if (!told) {
			ok = chip_put(1, b->volts, b->want);
		}
		if (ok && !on) {
			ok = (told ? volts : b->want) <= b->most && chip_put(1, b->ctrl, ctrl | B2L_CAM_BUCK_ON);
		}
		wrote = wrote || !told || !on;
		if (!based || !told || !on) {
			say("%s as found %02x %02x: %s\n", b->name, ctrl, volts, told && on ? "on" : ok ? "on now, and it stays on, as under Android" : "NOT ON");
		}
	}
	based = true;
	if (wrote) {
		(void)pause_us(B2L_CAM_BASE_US);
	}
}

/* a supply on, at the one voltage it may have; at the end it is off, however it was found */
static bool
rail_on(unsigned rail)
{
	const bool buck = rail == B2L_CAM_RAIL_BUCK;
	uint8_t was = 0, volts = 0, on;
	const struct b2l_cam_rail r = b2l_cam_rail_of(rail, &on);
	unsigned found;

	if (!rail_get(rail, &was, &volts)) {
		say("%s: supply %u (chip %u register %02x) cannot be read\n", cam.s->name, rail, r.chip, r.reg);
		return false;
	}
	found = b2l_cam_rail_found(rail, was, volts);
	if (found == B2L_CAM_FOUND_OTHER) {
		say("%s: supply %u is on at another voltage (%02x %02x): not used\n", cam.s->name, rail, was, volts);
		return false;
	}
	cam.rail_was[rail] = was & (uint8_t)~on;
	cam.rails_mine |= 1u << rail;
	if (buck) {
		cam.buck_volts_was = volts;
	}
	if (found != B2L_CAM_FOUND_OFF) {
		say("%s: supply %u is %s (%02x %02x)\n", cam.s->name, rail, found == B2L_CAM_FOUND_ON ? "on already" : "half on", was, volts);
		if (found == B2L_CAM_FOUND_ON) {
			return true;
		}
		if (!chip_put(r.chip, r.reg, was & (uint8_t)~on)) {
			return false;
		}
	}
	if (buck) {
		if (!chip_put(1, B2L_CAM_BUCK_VOLTS, B2L_CAM_BUCK_VALUE) || !chip_put(1, B2L_CAM_BUCK_CTRL, was | B2L_CAM_BUCK_ON)) {
			return false;
		}
		return pause_us(B2L_CAM_BUCK_US);
	}
	return chip_put(r.chip, r.reg, r.value) && pause_us(B2L_CAM_RAIL_US(r.chip));
}

static bool
rail_off(unsigned rail)
{
	uint8_t on;
	const struct b2l_cam_rail r = b2l_cam_rail_of(rail, &on);

	if ((cam.rails_mine & (1u << rail)) == 0) {
		return true;
	}
	/* (tried twice: a supply left on empties the battery) */
	for (unsigned tries = 0; tries < 2; tries++) {
		if (chip_put(r.chip, r.reg, cam.rail_was[rail])) {
			cam.rails_mine &= ~(1u << rail);
			if (rail == B2L_CAM_RAIL_BUCK) {
				(void)chip_put(1, B2L_CAM_BUCK_VOLTS, cam.buck_volts_was);
			}
			return true;
		}
	}
	return false;
}

/* an output: the level first, so that it never drives the other one */
static void
pin_out(unsigned block, uint32_t bank, unsigned pin, bool high)
{
	b2l_pins_rmw((volatile uint32_t *)(pins[block] + bank + PIN_DAT), 1u << pin, high ? 1u << pin : 0);
	b2l_pins_rmw((volatile uint32_t *)(pins[block] + bank + PIN_CON), 0xfu << (4 * pin), 1u << (4 * pin));
}

static void
sensor_clock(bool on)
{
	const unsigned n = cam.s->clock, pin = 4 + n;
	const uint32_t regs[4] = { TOP_SENSOR_GATE(n), TOP_SENSOR_QCH(n), TOP_SENSOR_DIV(n), TOP_SENSOR_MUX(n) };

	if (on && !cam.sensor_clock) {
		for (unsigned i = 0; i < 4; i++) {
			cam.sensor_clock_was[i] = rd(cmu_top, regs[i]);
		}
		cam.sensor_clock = true;
		b2l_pins_rmw((volatile uint32_t *)(pins[1] + B2L_CAM_GPC1 + PIN_CON), 0xfu << (4 * pin), 2u << (4 * pin));
		bits(cmu_top, TOP_SENSOR_MUX(n), 1, 0);
		bits(cmu_top, TOP_SENSOR_DIV(n), 0x1f, 0);
		bits(cmu_top, TOP_SENSOR_QCH(n), 3, 3);
		bits(cmu_top, TOP_SENSOR_GATE(n), GATE_ON, GATE_ON);
	} else if (!on && cam.sensor_clock) {
		for (unsigned i = 0; i < 4; i++) {
			wr(cmu_top, regs[i], cam.sensor_clock_was[i]);
		}
		cam.sensor_clock = false;
		pin_out(1, B2L_CAM_GPC1, pin, false);
	}
}

/* ---- the processor's own I2C ---------------------------------------------------------------------------------------------------- */

static uint32_t
hard_clock_at(unsigned n, unsigned i)
{
	const uint32_t at[6] = { HARD_USER(n), HARD_DIV(n), HARD_RESET_GATE(n), HARD_BIT_GATE(n), HARD_BUS_GATE(n), HARD_QCH(n) };

	return at[i];
}

static bool
hard_clocks(unsigned n, uint32_t was[6])
{
	for (unsigned i = 0; i < 6; i++) {
		was[i] = rd(cmu_peric1, hard_clock_at(n, i));
	}
	bits(cmu_peric1, HARD_USER(n), 1u << 4, 0);
	bits(cmu_peric1, HARD_DIV(n), 0xf, 0);
	bits(cmu_peric1, HARD_QCH(n), QCH_REQ, QCH_REQ);
	bits(cmu_peric1, HARD_RESET_GATE(n), GATE_ON, GATE_ON);
	bits(cmu_peric1, HARD_BIT_GATE(n), GATE_ON, GATE_ON);
	bits(cmu_peric1, HARD_BUS_GATE(n), GATE_ON, GATE_ON);
	return wait_bits(cmu_peric1, HARD_USER(n), 1u << 7, 0, 1000) && wait_bits(cmu_peric1, HARD_DIV(n), 1u << 16, 0, 1000);
}

static void
hard_clocks_back(unsigned n, const uint32_t was[6])
{
	for (unsigned i = 6; i-- > 0;) {
		wr(cmu_peric1, hard_clock_at(n, i), was[i]);
	}
}

/*
 * Once in a boot, before any camera's own mark: are they there, and do they take what they are told? Their registers have never
 * been read on this phone, and a block without its clock stops it: a mark of their own, so that the cameras go on by hand then.
 */
static void
hard_look(void)
{
	int wanted = 1;
	uint32_t conf[HARD_BUSES] = { 0, 0, 0 };

	if (hard_looked) {
		return;
	}
	hard_looked = true;
	PE_parse_boot_argn("b2l_camera_bus", &wanted, sizeof(wanted));
	if (!wanted) {
		return;
	}
	if (!b2l_try_begin(HARD_MARK_PATH)) {
		say("TWO LOOKS AT THE BUS CONTROLLERS NEVER ENDED (%s): the buses are driven by hand\n", HARD_MARK_PATH);
		return;
	}
	cmu_peric1 = ml_io_map(CMU_PERIC1_PA, 0x4000);
	hard_there = cmu_peric1 != 0;
	for (unsigned n = 0; n < HARD_BUSES; n++) {
		uint32_t was[6];

		hard_blocks[n] = ml_io_map(HARD_PA(n), 0x1000);
		if (!hard_there || hard_blocks[n] == 0) {
			hard_there = false;
			break;
		}
		hard_bad[n] = !hard_clocks(n, was);
		if (!hard_bad[n]) {
			wr(hard_blocks[n], I2C_USI, 0);
			hard_begin(hard_blocks[n]);
			conf[n] = rd(hard_blocks[n], I2C_CONF);
			hard_bad[n] = (conf[n] & I2C_AUTO) == 0 || (rd(hard_blocks[n], I2C_FS3) >> 16 & 0xff) != HARD_FS_DIV;
		}
		say("bus controller %u: clocks as found %08x %08x %08x %08x %08x %08x, set up as %08x: %s\n", n, was[0], was[1], was[2], was[3], was[4],
		    was[5], conf[n], hard_bad[n] ? "NOT USED" : "used");
		hard_clocks_back(n, was);
	}
	b2l_try_end(HARD_MARK_PATH);
}

/* the sensor's two lines to its controller, or back to where the hand finds them */
static bool
hard_bus(bool on)
{
	const struct b2l_cam_sensor *s = cam.s;
	const unsigned n = s->scl / 2;

	if (on && !cam.hard_on && hard_there && s->bus_block == 1 && s->bus_bank == B2L_CAM_GPC0 && n < HARD_BUSES && !hard_bad[n]) {
		cam.hard_on = true;
		if (hard_clocks(n, cam.hard_was)) {
			wr(hard_blocks[n], I2C_USI, 0);
			hard_begin(hard_blocks[n]);
			b2l_pins_rmw((volatile uint32_t *)(pins[1] + s->bus_bank + PIN_CON), 0xffu << (4 * s->scl), 0x22u << (4 * s->scl));
			cam.bus.hard = hard_blocks[n];
			return true;
		}
	}
	if (cam.hard_on) {
		cam.bus.hard = 0;
		b2l_pins_rmw((volatile uint32_t *)(pins[1] + s->bus_bank + PIN_CON), 0xffu << (4 * s->scl), 0);
		hard_clocks_back(n, cam.hard_was);
		cam.hard_on = false;
	}
	return false;
}

static bool
power_step(const struct b2l_cam_step *step, bool up)
{
	bool ok = true;

	switch (step->kind) {
	case B2L_CAM_STEP_RAIL:
		ok = up ? rail_on(step->which) : rail_off(step->which);
		break;
	case B2L_CAM_STEP_RESET:
		pin_out(cam.s->reset_block, cam.s->reset_bank, cam.s->reset_pin, step->which != 0);
		break;
	case B2L_CAM_STEP_SELECT:
		pin_out(0, B2L_CAM_GPG4, B2L_CAM_SELECT_PIN, step->which != 0);
		break;
	case B2L_CAM_STEP_CLOCK:
		sensor_clock(step->which != 0);
		break;
	}
	return ok && pause_us(step->us);
}

/* what a sensor lives on, read back when it does not do what it should: every register of its way on, its pins, its clock */
static void
explain_power(const char *when)
{
	const struct b2l_cam_sensor *s = cam.s;
	const unsigned n = s->clock, pin = 4 + n;
	const uint8_t reg = B2L_CAM_LENS_PRODUCT;
	struct wires lens = { pins[1], { s->lens_bank, s->lens_bank }, { s->lens_scl, s->lens_sda }, LENS_BUS_NS, false };
	uint8_t status[2] = { 0xee, 0xee }, base[4] = { 0xee, 0xee, 0xee, 0xee }, product = 0;
	char list[B2L_CAM_STEPS_MOST * 12 + 1];
	size_t at = 0;
	static uint32_t explained;

	if (explained++ >= EXPLAIN_MOST || halting) {
		return;
	}
	list[0] = '\0';
	for (unsigned i = 0; i < s->on_steps; i++) {
		uint8_t on, now = 0xee;

		if (s->on[i].kind == B2L_CAM_STEP_RAIL) {
			const struct b2l_cam_rail r = b2l_cam_rail_of(s->on[i].which, &on);

			(void)chip_get(r.chip, r.reg, &now);    /* (ee: not read) */
			at += (size_t)snprintf(list + at, sizeof(list) - at, " %u:%02x=%02x", r.chip, r.reg, now);
		}
	}
	(void)chip_get(0, 1, &status[0]);
	(void)chip_get(0, 2, &status[1]);
	for (unsigned i = 0; i < 4; i++) {
		(void)chip_get(1, i & 1 ? b2l_cam_bases[i / 2].volts : b2l_cam_bases[i / 2].ctrl, &base[i]);
	}
	say("%s: supplies (chip:register=value)%s; the S2MPB03's status %02x %02x; BUCK1 %02x %02x, buck-boost %02x %02x\n", when, list, status[0], status[1],
	    base[0], base[1], base[2], base[3]);
	say("%s: reset pin %x, reads %u; clock pin %x, mux %08x divider %08x gate %08x %08x; the bus reads %u %u; the lens motor: %s\n", when,
	    rd(pins[s->reset_block], s->reset_bank + PIN_CON) >> (4 * s->reset_pin) & 0xf, rd(pins[s->reset_block], s->reset_bank + PIN_DAT) >> s->reset_pin & 1,
	    rd(pins[1], B2L_CAM_GPC1 + PIN_CON) >> (4 * pin) & 0xf, rd(cmu_top, TOP_SENSOR_MUX(n)), rd(cmu_top, TOP_SENSOR_DIV(n)),
	    rd(cmu_top, TOP_SENSOR_GATE(n)), rd(cmu_top, TOP_SENSOR_QCH(n)), rd(pins[s->bus_block], s->bus_bank + PIN_DAT) >> s->scl & 1,
	    rd(pins[s->bus_block], s->bus_bank + PIN_DAT) >> s->sda & 1,
	    s->lens_address == 0 ? "none" : bus_said(bus_message(&lens, s->lens_address, &reg, 1, &product, 1)));
}

/* ---- the lens ------------------------------------------------------------------------------------------------------------------ */

static bool
lens_put(uint8_t reg, uint8_t value)
{
	const uint8_t out[2] = { reg, value };

	return bus_message(&cam.lens_bus, cam.s->lens_address, out, 2, NULL, 0) == BUS_OK;
}

static bool
lens_go(uint32_t position)
{
	uint8_t b[2];

	b2l_cam_lens_bytes(position, b);
	if (!lens_put(0x00, b[0]) || !lens_put(0x01, b[1])) {
		return false;
	}
	cam.lens_at = position > B2L_CAM_LENS_MOST ? B2L_CAM_LENS_MOST : position;
	b2l_cam_lens_told(&cam.lens_moves, cam.lens_at * 2, now_ns());
	return true;
}

/* what its maker wrote down of this lens, read once in a boot: only read, and only these bytes */
static void
lens_measured(void)
{
	static struct b2l_cam_lens_places known[B2L_CAM_COUNT];
	static uint8_t tries[B2L_CAM_COUNT];
	const uint16_t from = cam.s->lens_rom;
	const uint8_t out[2] = { (uint8_t)(from >> 8), (uint8_t)from };
	uint8_t rom[B2L_CAM_ROM_BYTES];

	if (from != 0 && known[cam.which].far == 0 && tries[cam.which] < 3) {
		tries[cam.which]++;
		bzero(rom, sizeof(rom));

		const int answer = bus_message(&cam.lens_bus, B2L_CAM_ROM_ADDRESS, out, 2, rom, sizeof(rom));

		if (answer == BUS_OK) {
			known[cam.which] = b2l_cam_lens_measured(rom, cam.which == B2L_CAM_WIDE);
		}
		say("%s: its lens, as its maker measured it: %s; %u for what is far, %u for the nearest%s\n", cam.s->name, bus_said(answer),
		    known[cam.which].far, known[cam.which].near, known[cam.which].far == 0 ? " (not known: its whole travel is searched)" : "");
	}
	cam.places = known[cam.which];
}

/*
 * ... and of how the module sees white (round 158): likewise. By hand, and before the sensor's bus goes over to its controller: the
 * ultra-wide's memory is on that one, and is no faster than the lens motors.
 */
static struct b2l_cam_white white_known[B2L_CAM_COUNT];
static struct b2l_cam_shift shift;                      /* the telephoto's */

static void
white_measured(void)
{
	static uint8_t tries[B2L_CAM_COUNT];
	const struct b2l_cam_sensor *s = cam.s;
	struct wires bus = { pins[1], { s->white_bank, s->white_bank }, { s->white_scl, s->white_sda }, LENS_BUS_NS, false };
	const uint8_t out[2] = { (uint8_t)(s->white_rom >> 8), (uint8_t)s->white_rom };
	uint8_t rom[B2L_CAM_WHITE_BYTES];

	if (s->white_address == 0 || white_known[cam.which].red != 0 || tries[cam.which] >= 3) {
		return;
	}
	tries[cam.which]++;
	bzero(rom, sizeof(rom));

	const int answer = bus_message(&bus, s->white_address, out, 2, rom, sizeof(rom));

	if (answer == BUS_OK) {
		white_known[cam.which] = b2l_cam_white_measured(rom);
	}
	say("%s: white, as its maker measured this module: %s; red %u, blue %u of 4096%s\n", s->name, bus_said(answer), white_known[cam.which].red,
	    white_known[cam.which].blue, white_known[cam.which].red == 0 ? " (not known: as the sensor's kind)" : "");
	/* round 171: and the module its tables were made with; only told */
	const uint8_t first[2] = { (uint8_t)(s->master_rom >> 8), (uint8_t)s->master_rom };

	bzero(rom, sizeof(rom));
	if (answer == BUS_OK && s->master_rom != 0 && bus_message(&bus, s->white_address, first, 2, rom, sizeof(rom)) == BUS_OK) {
		const struct b2l_cam_white master = b2l_cam_white_measured(rom);

		say("%s: and the module its maker went by: red %u, blue %u\n", s->name, master.red, master.blue);
	}
	if (answer == BUS_OK && cam.which == B2L_CAM_TELE) {
		const uint8_t at[2] = { B2L_CAM_SHIFT_ROM >> 8, B2L_CAM_SHIFT_ROM & 0xff };
		uint8_t place[2] = { 0, 0 };

		if (bus_message(&bus, s->white_address, at, 2, place, sizeof(place)) == BUS_OK) {
			shift = b2l_cam_shift_measured(place);
			say("%s: its middle, as its maker measured it (%u %u): moved by %d, %d\n", s->name, place[0], place[1], shift.x, shift.y);
		}
	}
}

/* the telephoto's window moved to where its lens looks, after a mode's table */
static bool
shift_apply(void)
{
	static const struct { uint16_t reg; bool down; } window[4] = { { 0x0344, false }, { 0x0346, true }, { 0x0348, false }, { 0x034a, true } };
	uint16_t at[4];

	if (cam.which != B2L_CAM_TELE || (shift.x == 0 && shift.y == 0)) {
		return true;
	}
	for (unsigned i = 0; i < 4; i++) {
		uint8_t b[2];

		if (sensor_get(window[i].reg, b, 2) != BUS_OK) {
			return false;
		}
		at[i] = (uint16_t)(b[0] << 8 | b[1]);
	}
	if (at[0] >= at[2] || at[1] >= at[3] || (int)at[0] + shift.x < 0 || (int)at[1] + shift.y < 0) {
		return true;            /* not a window it could be moved in: as it is */
	}
	for (unsigned i = 0; i < 4; i++) {
		if (!sensor_put(window[i].reg, (uint16_t)(at[i] + (window[i].down ? shift.y : shift.x)), 2)) {
			return false;
		}
	}
	return true;
}

/*
 * What its maker measured of the lens's shade, left on the disk once: as the camera goes off, with its supplies still there. The
 * buffer of the frames' rows is free then.
 */
static void
shades_keep(void)
{
	static uint8_t tries[B2L_CAM_SHADES];
	const struct b2l_cam_sensor *s = cam.s;
	const vfs_context_t ctx = vfs_context_kernel();
	struct wires bus = (struct wires){ pins[1], { s->white_bank, s->white_bank }, { s->white_scl, s->white_sda }, LENS_BUS_NS, false };

	for (unsigned n = 0; n < B2L_CAM_SHADES && !halting; n++) {
		const struct b2l_cam_shade *w = &b2l_cam_shades[n];
		char path[] = B2L_CAM_SHADE_PATH "0";
		vnode_t vp = NULLVP;
		uint8_t sum[4];
		bool ok = true;
		int resid = 0;

		_Static_assert(sizeof(packed) >= 0x32e0 + 4, "a table's room");
		if (w->which != cam.which || s->white_address == 0 || tries[n] >= 2) {
			continue;
		}
		tries[n]++;
		path[sizeof(path) - 2] = (char)('0' + n);
		if (vnode_open(path, FREAD, 0, VNODE_LOOKUP_NOFOLLOW, &vp, ctx) == 0) {
			(void)vnode_close(vp, FREAD, ctx);
			tries[n] = 2;           /* it is there */
			continue;
		}
		for (uint32_t at = 0; ok && at < w->bytes && !halting; at += B2L_CAM_SHADE_PIECE) {
			const uint32_t left = w->bytes - at, from = w->from + at;
			const uint8_t out[2] = { (uint8_t)(from >> 8), (uint8_t)from };

			ok = bus_message(&bus, s->white_address, out, 2, packed + at, left < B2L_CAM_SHADE_PIECE ? left : B2L_CAM_SHADE_PIECE) == BUS_OK;
		}
		const uint8_t out[2] = { (uint8_t)(w->sum_at >> 8), (uint8_t)w->sum_at };

		ok = ok && !halting && bus_message(&bus, s->white_address, out, 2, sum, sizeof(sum)) == BUS_OK;
		const uint32_t want = ok ? (uint32_t)sum[0] | (uint32_t)sum[1] << 8 | (uint32_t)sum[2] << 16 | (uint32_t)sum[3] << 24 : 0;
		const uint32_t is = ok ? b2l_cam_sum(packed, w->bytes) : 0;

		say("%s: its lens's shade, table %u: %s\n", s->name, n, !ok ? "not read" : is == want ? "read, its sum is right: kept" : "read, its sum is WRONG");
		if (ok && is == want && vnode_open(path, FREAD | FWRITE | O_CREAT, 0644, VNODE_LOOKUP_NOFOLLOW, &vp, ctx) == 0) {
			if (vnode_isreg(vp)) {
				(void)vn_rdwr(UIO_WRITE, vp, (caddr_t)packed, (int)w->bytes, 0, UIO_SYSSPACE, 0, vfs_context_ucred(ctx), &resid,
				    vfs_context_proc(ctx));
			}
			(void)vnode_close(vp, FREAD | FWRITE, ctx);
			tries[n] = 2;
		}
	}
}

static void
lens_up(void)
{
	uint8_t reg = B2L_CAM_LENS_PRODUCT, product = 0;
	int answer;

	cam.lens = false;
	if (cam.s->lens_address == 0 || !focus_wanted) {
		return;
	}
	cam.lens_bus = (struct wires){ pins[1], { cam.s->lens_bank, cam.s->lens_bank }, { cam.s->lens_scl, cam.s->lens_sda }, LENS_BUS_NS, false };
	answer = bus_message(&cam.lens_bus, cam.s->lens_address, &reg, 1, &product, 1);
	if (answer != BUS_OK || product != B2L_CAM_LENS_AK7374) {
		say("%s: no lens motor at %#x (%s, product %02x): the picture is not focused\n", cam.s->name, cam.s->lens_address, bus_said(answer), product);
		return;
	}
	lens_measured();
	cam.lens = lens_put(B2L_CAM_LENS_MODE, B2L_CAM_LENS_SLEEP) && lens_go(B2L_CAM_LENS_FIRST);
	cam.lens = pause_us(2000) && cam.lens && lens_put(B2L_CAM_LENS_MODE, B2L_CAM_LENS_ACTIVE);
	/* (what is far is sharp from the first frame on, or nearly: iOS's side takes it from there; a step at a time) */
	while (cam.lens && cam.lens_at + B2L_CAM_LENS_BELOW < cam.places.far && pause_us(2000)) {
		const uint32_t to = cam.places.far - B2L_CAM_LENS_BELOW;

		cam.lens = lens_go(to - cam.lens_at > B2L_CAM_LENS_STEP ? cam.lens_at + B2L_CAM_LENS_STEP : to);
	}
}

/* before its supply goes: walked to where it rests, then asleep */
static void
lens_down(void)
{
	if (!cam.lens) {
		return;
	}
	while (cam.lens_at > 0 && lens_go(cam.lens_at > B2L_CAM_LENS_STEP ? cam.lens_at - B2L_CAM_LENS_STEP : 0)) {
		(void)pause_us(3000);
	}
	(void)lens_put(B2L_CAM_LENS_MODE, B2L_CAM_LENS_SLEEP);
	cam.lens = false;
}

static bool map_all(void);

/* ---- the wide camera's iris (round 152: b2l_cam_model.h) --------------------------------------------------------------------------------- */

static int
iris_get(uint16_t reg, uint8_t *value)
{
	const uint8_t out[2] = { (uint8_t)(reg >> 8), (uint8_t)reg };

	return bus_message(&cam.iris_bus, B2L_CAM_IRIS_ADDRESS, out, 2, value, 1);
}

static bool
iris_put(uint16_t reg, uint8_t value)
{
	const uint8_t out[3] = { (uint8_t)(reg >> 8), (uint8_t)reg, value };

	return bus_message(&cam.iris_bus, B2L_CAM_IRIS_ADDRESS, out, 3, NULL, 0) == BUS_OK;
}

/* round 171: once more after 10 ms, as Samsung's driver: its bus has the loudspeakers' and the sensors' pins beside it */
static bool
iris_put_again(uint16_t reg, uint8_t value)
{
	return iris_put(reg, value) || (pause_us(10000) && iris_put(reg, value));
}

static bool
iris_write(uint16_t reg, const uint8_t *bytes, unsigned count)
{
	uint8_t out[2 + 4] = { (uint8_t)(reg >> 8), (uint8_t)reg };

	if (count > 4) {
		return false;
	}
	memcpy(out + 2, bytes, count);
	return bus_message(&cam.iris_bus, B2L_CAM_IRIS_ADDRESS, out, 2 + count, NULL, 0) == BUS_OK;
}

/* the processor has nothing to do */
static bool
iris_idle(unsigned tries)
{
	uint8_t status = 0;

	for (unsigned i = 0; i < tries && status != 1 && status != B2L_CAM_STEADY_IDLE; i++) {
		if ((i != 0 && !pause_us(1000)) || iris_get(B2L_CAM_IRIS_STATUS, &status) != BUS_OK) {
			return false;
		}
	}
	return status == 1 || status == B2L_CAM_STEADY_IDLE;
}

/*
 * ---- the lens held against the hand's shaking (round 168: b2l_cam_steady.h) ------------------------------------------------------
 *
 * How far this very lens goes for what it is told, from the module's memory: read once in a boot, only these bytes.
 */
static struct b2l_cam_steady_write steady_plan[B2L_CAM_STEADY_WRITES];
static unsigned steady_writes;

static bool
steady_measured(void)
{
	static uint8_t tries;
	uint8_t gains[B2L_CAM_STEADY_BYTES], shifts[B2L_CAM_STEADY_BYTES];
	const uint8_t from[2][2] = { { B2L_CAM_STEADY_GAINS >> 8, B2L_CAM_STEADY_GAINS & 0xff }, { B2L_CAM_STEADY_SHIFTS >> 8, B2L_CAM_STEADY_SHIFTS & 0xff } };

	if (steady_writes == 0 && tries < 3) {
		tries++;
		bzero(gains, sizeof(gains));
		bzero(shifts, sizeof(shifts));

		const int first = bus_message(&cam.lens_bus, B2L_CAM_ROM_ADDRESS, from[0], 2, gains, sizeof(gains));
		const int second = bus_message(&cam.lens_bus, B2L_CAM_ROM_ADDRESS, from[1], 2, shifts, sizeof(shifts));

		if (first == BUS_OK && second == BUS_OK) {
			steady_writes = b2l_cam_steady_plan(gains, shifts, steady_plan);
		}
		if (steady_writes == 0) {
			say("the lens against the hand: what its maker measured: %s, %s, and not to be believed: it stays as it hangs\n", bus_said(first), bus_said(second));
		}
	}
	return steady_writes != 0;
}

/* where the focus is; a message that is lost costs a little of the sharpness, and the next one is another */
static void
steady_focus(void)
{
	const uint8_t at = (uint8_t)(cam.lens_at / 2);

	if (cam.steady && at != cam.steady_at && iris_put(B2L_CAM_STEADY_FOCUS, at)) {
		cam.steady_at = at;
	}
}

/* after the iris and the lens motor, on whose bus the memory is */
static void
steady_begin(void)
{
	static uint32_t told;
	uint8_t moving = 1;
	bool ok = true;

	if (cam.iris_up_at == 0 || !cam.lens || !steady_wanted || !steady_measured()) {
		return;
	}
	for (unsigned i = 0; ok && moving != 0 && i < 20; i++) {        /* (the blades first: Samsung's kernel waits for them too) */
		ok = (i == 0 || pause_us(1000)) && iris_get(B2L_CAM_IRIS_GO, &moving) == BUS_OK;
	}
	ok = ok && moving == 0;
	for (unsigned i = 0; ok && i < steady_writes; i++) {
		ok = iris_write(steady_plan[i].reg, steady_plan[i].value, steady_plan[i].bytes);
	}
	cam.steady = ok && iris_idle(20) && iris_put(B2L_CAM_STEADY_GO, 1);
	cam.steady_at = 0;
	steady_focus();
	if (!cam.steady || told == 0) {
		if (told++ < 4) {
			say("the lens against the hand: %s\n", cam.steady ? "held" : "its processor does not take it: it stays as it hangs");
		}
	}
}

/* let go, and the gyroscope's second door shut, before the supplies go */
static void
steady_end(void)
{
	if (!cam.steady) {
		return;
	}
	cam.steady = false;
	(void)iris_put(B2L_CAM_STEADY_GO, 0);
	(void)iris_idle(20);
	(void)iris_put(B2L_CAM_STEADY_SLEEP, 3);
	(void)pause_us(1000);
}

/* With the iris's test, once in a boot: the maker's own. A lens that nobody can push stays as it hangs, as in every build before. */
static void
steady_test(void)
{
	uint8_t busy = 1, result = 0xff, seen[8] = { 0 };
	const uint8_t from[2] = { B2L_CAM_STEADY_SEEN >> 8, B2L_CAM_STEADY_SEEN & 0xff };
	bool ok = iris_idle(20);

	for (unsigned i = 0; ok && i < sizeof(b2l_cam_steady_test) / sizeof(b2l_cam_steady_test[0]); i++) {
		ok = iris_write(b2l_cam_steady_test[i].reg, b2l_cam_steady_test[i].value, b2l_cam_steady_test[i].bytes);
	}
	for (unsigned waited = 0; ok && busy != 0 && waited < B2L_CAM_STEADY_TESTS_MS; waited += 50) {
		ok = pause_us(50000) && iris_get(B2L_CAM_STEADY_TEST, &busy) == BUS_OK;
	}
	ok = ok && busy == 0 && iris_get(B2L_CAM_STEADY_RESULT, &result) == BUS_OK &&
	    bus_message(&cam.iris_bus, B2L_CAM_IRIS_ADDRESS, from, 2, seen, sizeof(seen)) == BUS_OK;
	steady_wanted = ok && result == 0;
	say("the lens against the hand, its test: %s (%02x); too far off %d and %d times, by %d and %d at the most\n",
	    !ok ? "NOT DONE, and it is not used" : result == 0 ? "it goes where it is sent" : "IT DOES NOT, and is not used", result,
	    (int16_t)(seen[1] << 8 | seen[0]), (int16_t)(seen[3] << 8 | seen[2]), (int16_t)(seen[5] << 8 | seen[4]), (int16_t)(seen[7] << 8 | seen[6]));
	(void)iris_put(B2L_CAM_STEADY_SLEEP, 3);
}

static void
iris_down(void)
{
	if (cam.iris_up_at == 0) {
		return;
	}
	steady_end();
	pin_out(0, B2L_CAM_GPG0, B2L_CAM_IRIS_RESET_PIN, false);
	(void)rail_off(B2L_CAM_RAIL_IRIS_CORE);
	(void)rail_off(B2L_CAM_RAIL_IRIS_MOTOR);
	cam.iris_up_at = 0;
	bzero(&cam.iris, sizeof(cam.iris));
}

/* its supplies and its reset, in Samsung's order. It is ready 20 ms later: the sensor's registers take longer than that */
static void
iris_up(void)
{
	const vm_offset_t boot = cmgp + B2L_CAM_IRIS_BOOT_BANK;

	if (cam.which != B2L_CAM_WIDE || !iris_wanted) {
		return;
	}
	cam.iris_up_at = now_ns();
	cam.iris_bus = (struct wires){ pins[1], { B2L_CAM_IRIS_BANK, B2L_CAM_IRIS_BANK }, { B2L_CAM_IRIS_SCL, B2L_CAM_IRIS_SDA }, IRIS_BUS_NS, false };
	pin_out(0, B2L_CAM_GPG0, B2L_CAM_IRIS_RESET_PIN, false);
	b2l_pins_rmw((volatile uint32_t *)(boot + PIN_DAT), 1, 0);
	b2l_pins_rmw((volatile uint32_t *)(boot + PIN_CON), 0xf, 1);
	if (!rail_on(B2L_CAM_RAIL_IRIS_MOTOR) || !rail_on(B2L_CAM_RAIL_IRIS_CORE) || !pause_us(1000)) {
		say("the iris cannot be switched on: it stays where it is\n");
		iris_down();
		return;
	}
	pin_out(0, B2L_CAM_GPG0, B2L_CAM_IRIS_RESET_PIN, true);
	cam.iris_up_at = now_ns();
}

/* the blades sent there: this does not wait for them, the frames say when they stand */
static bool
iris_go(uint32_t tenths, bool exposed)
{
	uint8_t busy = 1;

	for (unsigned tries = 0; tries < 6 && busy != 0; tries++) {
		if ((tries != 0 && !pause_us(1000)) || (iris_get(B2L_CAM_IRIS_GO, &busy) != BUS_OK && (!pause_us(10000) || iris_get(B2L_CAM_IRIS_GO, &busy) != BUS_OK))) {
			return false;
		}
	}
	if (busy != 0 || !iris_put_again(B2L_CAM_IRIS_WHERE, b2l_cam_iris_place(tenths)) || !iris_put_again(B2L_CAM_IRIS_GO, 1)) {
		return false;
	}
	cam.iris = (struct b2l_cam_iris){ cam.iris.now, tenths, now_ns(), exposed };
	iris_last = tenths;
	return true;
}

/* it is ready: true; *answer says how it was with the bus, *status what it said last */
static bool
iris_wait(uint8_t *status, int *answer)
{
	const uint64_t since = now_ns() - cam.iris_up_at;

	*status = 0;
	*answer = BUS_HELD;
	if (since < B2L_CAM_IRIS_BOOT_US * NSEC_PER_USEC) {
		(void)pause_us((uint32_t)(B2L_CAM_IRIS_BOOT_US - since / NSEC_PER_USEC));
	}
	for (unsigned tries = 0; tries < 10 && *status != 1 && !halting; tries++) {
		if (tries != 0) {
			(void)pause_us(3000);
		}
		*answer = iris_get(B2L_CAM_IRIS_STATUS, status);
	}
	return *answer == BUS_OK;
}

/* where the blades are, by the sensor beside them, 0 to 1023; -1: it does not say. (Open it says 0 on the phone, boot 164.) */
static int32_t
iris_hall(void)
{
	uint8_t busy = 1, low = 0, high = 0;

	if (!iris_put(B2L_CAM_IRIS_GO, B2L_CAM_IRIS_LOOK)) {
		return -1;
	}
	for (unsigned tries = 0; tries < 8 && busy != 0; tries++) {
		if (!pause_us(5000) || iris_get(B2L_CAM_IRIS_GO, &busy) != BUS_OK) {
			return -1;
		}
	}
	return busy == 0 && iris_get(B2L_CAM_IRIS_HALL, &low) == BUS_OK && iris_get(B2L_CAM_IRIS_HALL + 1, &high) == BUS_OK ? high << 8 | low : -1;
}

/*
 * Once in a boot, as the phone's owner asked for: the iris open, closed and open again, slowly enough to be seen in the lens, and
 * each time where its sensor finds it. One that answers and does not move would have every picture's exposure wrong by 2.6 times:
 * it is not used then. With the camera open there is no test: the stream has moved it already.
 */
static void
iris_test(thread_call_param_t p0 __unused, thread_call_param_t p1 __unused)
{
	static const uint32_t to[3] = { B2L_CAM_F15, B2L_CAM_F24, B2L_CAM_F15 };
	static uint32_t tries;
	int32_t found = -1, at[3] = { -1, -1, -1 };
	uint8_t supply = 0, status = 0;
	int answer = BUS_HELD;
	unsigned moves = 0;

	lck_mtx_lock(&camera_lock);
	if (halting || broken || cam.s != NULL || iris_seen || !iris_wanted) {
		lck_mtx_unlock(&camera_lock);
		return;
	}
	if (!map_all() || b2l_s2mpb02_read(B2L_CAM_BUCK_CTRL, &supply) != 0) {
		uint64_t later = 0;

		lck_mtx_unlock(&camera_lock);
		if (++tries < 4) {
			clock_interval_to_deadline(5, NSEC_PER_SEC, &later);
			thread_call_enter_delayed(iris_call, later);
		}
		return;
	}
	if (!swept) {
		supplies_rest();
	}
	bases_up();
	bzero(&cam, sizeof(cam));
	cam.s = &b2l_cam_sensors[B2L_CAM_WIDE];
	cam.which = B2L_CAM_WIDE;
	/*
	 * Its bus's resistors may hang on the sensor's 1.8 V, which Samsung's kernel has on alone to read the calibration. And the
	 * blades have their force from the lens motor's 3.3 V, which a stream has on and Samsung's own test too: without it the
	 * processor answered to everything, nothing moved, and the sensor beside them said 16 every time (boot 163).
	 */
	if (rail_on(B2L_CAM_RAIL_WIDE_LENS) && rail_on(B2L_CAM_RAIL_IO) && pause_us(1000)) {
		iris_up();
	}
	if (cam.iris_up_at != 0 && iris_wait(&status, &answer)) {
		found = iris_hall();
		while (moves < 3 && !halting && iris_go(to[moves], false) && pause_us(IRIS_TEST_REST_MS * 1000)) {
			at[moves++] = iris_hall();
		}
	}
	const int32_t open = at[0] > at[2] ? at[0] - at[2] : at[2] - at[0], apart = at[0] > at[1] ? at[0] - at[1] : at[1] - at[0];
	const bool told = moves == 3 && at[0] >= 0 && at[1] >= 0 && at[2] >= 0 && (found > 0 || (at[0] | at[1] | at[2]) != 0);    /* (all 0: it is mute) */
	const bool still = told && (apart < (int32_t)B2L_CAM_IRIS_HALL_LEAST || open >= apart);

	if (moves == 3 && !still && steady_wanted && !halting) {
		steady_test();
	}
	iris_down();
	(void)rail_off(B2L_CAM_RAIL_WIDE_LENS);
	(void)rail_off(B2L_CAM_RAIL_IO);
	iris_seen = moves == 3;
	iris_wanted = moves == 3 && !still;
	iris_last = B2L_CAM_F15;
	say("the iris's test: its processor %s (status %02x), %u moves of 3; its sensor says %d as found, %d at f/1.5, %d at f/2.4, %d at f/1.5 again: %s%s\n",
	    bus_said(answer), status, moves, found, at[0], at[1], at[2], moves < 3 ? "IT CANNOT BE USED" : still ? "IT DOES NOT MOVE, and is not used" :
	    told ? "it opens and closes" : "told to move, not seen", cam.rails_mine == 0 ? "" : "; A SUPPLY MAY BE LEFT ON");
	bzero(&cam, sizeof(cam));
	lck_mtx_unlock(&camera_lock);
}

/* before the stream: does it answer, and to where the last stream had it. Without it there is a camera as there was before */
static void
iris_begin(void)
{
	static uint32_t told;
	uint8_t status = 0;
	int answer = BUS_HELD;

	if (cam.iris_up_at == 0) {
		return;
	}
	if (!iris_wait(&status, &answer) || !iris_go(iris_last, false)) {
		say("the iris's processor at %#x: %s, status %02x: the aperture stays as it is\n", B2L_CAM_IRIS_ADDRESS, bus_said(answer), status);
		iris_down();
		return;
	}
	iris_seen = true;
	if (told++ < 4) {
		say("the iris's processor answers (status %02x): f/%u.%u\n", status, iris_last / 10, iris_last % 10);
	}
}

/* ---- the exposure ------------------------------------------------------------------------------------------------------------------ */

static bool
expose(uint32_t lines, uint32_t gain, uint32_t frame)
{
	struct b2l_cam_exposure e = b2l_cam_exposure_fit(cam.s, cam.gain_most, lines, gain, frame);
	const struct b2l_cam_write alike = cam.whole ? b2l_cam_wholes[cam.which].alike : (struct b2l_cam_write){ 0, 0, 0 };
	bool ok = sensor_put(0x0104, 1, 1) && sensor_put(0x0340, (uint16_t)e.frame, 2) &&
	    (alike.reg == 0 || sensor_put(alike.reg, alike.value, alike.bytes)) && sensor_put(0x0202, (uint16_t)e.lines, 2) &&
	    sensor_put(0x0204, (uint16_t)e.gain, 2);

	/* the group let go whatever happened: held, the sensor would take nothing more */
	ok = sensor_put(0x0104, 0, 1) && ok;
	e.at = now_ns();
	if (ok) {
		b2l_cam_exposure_written(&cam.exposures, e);
		if (!cam.whole) {
			last_exposure[cam.which] = e;   /* (its lines are the viewfinder's) */
		}
	}
	return ok;
}

/* a sensor as the viewfinder has it, at the rate that is asked for */
static const struct b2l_cam_sensor *
viewfinder_of(uint32_t which)
{
	return fast_wanted && (fasts & 1u << which) != 0 && b2l_cam_fast_of(&fast_sensor, which) ? &fast_sensor : &b2l_cam_sensors[which];
}

/*
 * Sixty a second, or thirty again. Only the frame's length changes, with an exposure that fits in it, as with any other exposure: the stream goes on. Off, or
 * with every pixel, it is so from the next frame of the viewfinder's on.
 */
static bool
rate_to(bool fast)
{
	static uint32_t told;

	if (fast == fast_wanted) {
		return true;
	}
	fast_wanted = fast;
	if (cam.s == NULL || cam.whole || cam.exposures.count == 0) {
		return true;
	}
	const struct b2l_cam_exposure e = cam.exposures.q[cam.exposures.count - 1];

	cam.s = viewfinder_of(cam.which);
	if (!expose(e.lines, e.gain, 0)) {
		return false;
	}
	if (told++ < 16) {
		say("%s: %u frames a second from here on (%u lines, %u of them exposed)\n", cam.s->name,
		    (uint32_t)((NSEC_PER_SEC + B2L_CAM_FRAME_NS(cam.s, cam.s->frame_lines) / 2) / B2L_CAM_FRAME_NS(cam.s, cam.s->frame_lines)),
		    cam.exposures.q[cam.exposures.count - 1].frame, cam.exposures.q[cam.exposures.count - 1].lines);
	}
	return true;
}

/* a frame's length as it was told last, and the shortest of those that may be under way: as a long exposure is let go the
 * frames are short again before its settings are known to be out of force */
static uint32_t
frame_ms(void)
{
	return cam.exposures.count == 0 ? 0 : (uint32_t)(B2L_CAM_FRAME_NS(cam.s, cam.exposures.q[cam.exposures.count - 1].frame) / NSEC_PER_MSEC);
}

static uint64_t
frame_least_ns(void)
{
	uint64_t least = B2L_CAM_FRAME_NS(cam.s, cam.exposures.q[0].frame);

	for (uint32_t i = 1; i < cam.exposures.count; i++) {
		const uint64_t other = B2L_CAM_FRAME_NS(cam.s, cam.exposures.q[i].frame);

		least = other < least ? other : least;
	}
	return least;
}

static bool mark_begin(uint32_t which);
static void mark_end(uint32_t which, bool well);

/* ---- off ------------------------------------------------------------------------------------------------------------------------------- */

static void
clocks_back(void)
{
	const unsigned n = cam.s->link;

	if (!cam.clocked) {
		return;
	}
	wr(cmu, CMU_QCH_SYSMMU, cam.qch_was[3]);
	wr(cmu, CMU_QCH_TOP, cam.qch_was[2]);
	wr(cmu, CMU_QCH_DMA, cam.qch_was[1]);
	wr(cmu, CMU_QCH_LINK(n), cam.qch_was[0]);
	wr(cmu, CMU_BUS_USER, cam.user_was);
	/* the divider first: the clock is never faster than it was asked to be. The voltage goes when it is slow; and what the firmware
	 * made of the clock then is as it was found once more */
	wr(cmu_top, TOP_BUS_DIV, cam.top_div_was);
	wr(cmu_top, TOP_BUS_MUX, cam.top_mux_was);
	(void)b2l_rate_camera(false);
	wr(cmu_top, TOP_BUS_DIV, cam.top_div_was);
	wr(cmu_top, TOP_BUS_MUX, cam.top_mux_was);
	wr(cmu_top, TOP_BUS_GATE, cam.top_gate_was);
	cam.clocked = false;
}

/* the domain, if this start switched it on, off in Samsung's order: the monitor first, then the power. Nothing behind it is touched after */
static void
domain_down(void)
{
	uint64_t answer;

	if (!cam.domain_mine) {
		return;
	}
	cam.domain_mine = false;
	answer = monitor(MONITOR_DOMAIN, 0, MONITOR_THIS, MONITOR_GROUP);
	if ((uint32_t)answer != 0) {
		say("the monitor does not let the cameras' power domain go (%#llx): it stays on\n", answer);
		return;
	}
	bits(pmu, PMU_DOMAIN_CONFIG, 1, 0);
	if (wait_bits(pmu, PMU_DOMAIN_STATUS, 1, 0, 20000)) {
		return;
	}
	/* half off is the one state nothing may be read in: on again, and the monitor told so, or no camera any more */
	bits(pmu, PMU_DOMAIN_CONFIG, 1, 1);
	answer = monitor(MONITOR_DOMAIN, 1, MONITOR_THIS, MONITOR_GROUP);
	broken = broken || (uint32_t)answer != 0 || !wait_bits(pmu, PMU_DOMAIN_STATUS, 1, 1, 20000);
	say("the cameras' power domain does not go off: on again (the monitor answers %#llx)%s\n", answer, broken ? ", and no camera until the next boot" : "");
}

/* what the hardware says of itself, when a stream does not do what it should */
static void
explain(const char *when)
{
	const vm_offset_t link = links[cam.s->link], dma = dmas[cam.s->link];
	static uint32_t explained;

	if (explained++ >= EXPLAIN_MOST) {
		return;
	}
	say("%s: link control %08x sources %08x %08x frames %x phy %08x; config %08x %08x, %08x %08x\n", when, rd(link, LINK_CTRL),
	    rd(link, LINK_SOURCE0), rd(link, LINK_SOURCE1), rd(link, LINK_FRAMES), rd(link, LINK_PHY_STATUS), rd(link, LINK_CONFIG(0)),
	    rd(link, LINK_SIZE(0)), rd(link, LINK_CONFIG(1)), rd(link, LINK_SIZE(1)));
	say("%s: DMA control %08x now %08x sources %08x error %08x format %x width %x sequence %x; top %08x %08x %08x %08x\n", when,
	    rd(dma, DMA_CTRL), rd(dma, DMA_NOW), rd(dma, DMA_SOURCE), rd(dma, DMA_ERROR_CODE), rd(dma, DMA_FORMAT), rd(dma, DMA_WIDTH),
	    rd(dma, DMA_SEQUENCE), rd(dma_top, 0), rd(dma_top, 8), rd(dma_top, 0xc), rd(dma_top, 0x10));
	say("%s: clocks: bus %08x %08x %08x, user %08x, gates %08x %08x %08x %08x; the sensor has sent %02x frames (ff: none)\n", when,
	    rd(cmu_top, TOP_BUS_MUX), rd(cmu_top, TOP_BUS_DIV), rd(cmu_top, TOP_BUS_GATE), rd(cmu, CMU_BUS_USER),
	    rd(cmu, CMU_QCH_LINK(cam.s->link)), rd(cmu, CMU_QCH_DMA), rd(cmu, CMU_QCH_TOP), rd(cmu, CMU_QCH_SYSMMU), sensor_count());
	for (uint32_t i = 0; ring != NULL && i < B2L_CAM_SLOTS; i++) {
		uint32_t pages = 0, last = 0;

		for (uint32_t at = 0; at + 4096 <= cam.slot_bytes; at += 4096) {
			const uint8_t *p = ring + i * cam.slot_bytes + at;

			b2l_mfc_out(p, 64);
			if (*(const volatile uint64_t *)(const void *)p != 0) {
				pages++;
				last = at;
			}
		}
		say("%s: slot %u: %u of %u pages written, the last at %#x\n", when, i, pages, cam.slot_bytes / 4096, last);
	}
}

static bool
sysmmu_fault(const char *when)
{
	const uint32_t status = cam.translating ? rd(sysmmu, B2L_SYSMMU_INT_STATUS) : 0;

	if (status == 0) {
		return false;
	}
	say("%s: the SysMMU says %#x: a %s at %#x (%#x), which its table has not\n", when, status,
	    (rd(sysmmu, B2L_SYSMMU_FAULT_INFO) & (1u << 20)) ? "write" : "read", rd(sysmmu, B2L_SYSMMU_FAULT_AT), rd(sysmmu, B2L_SYSMMU_FAULT_INFO));
	wr(sysmmu, B2L_SYSMMU_INT_CLEAR, status);
	return true;
}

/* the sensor sends no more, and its link and DMA are as they were found. False: the DMA is still at work */
static bool
stream_down(void)
{
	const struct b2l_cam_sensor *s = cam.s;

	if (cam.linked) {
		const vm_offset_t link = links[s->link], dma = dmas[s->link];

		cam.linked = false;
		streams = false;
		/* round 171: a sensor told to read its lines twice wants three frames before it is stopped */
		for (uint32_t ms = 0; cam.quiet && cam.given < 3 && ms < 300 && !halting && sensor_count() < 3; ms += 10) {
			(void)pause_us(10000);
		}
		cam.quiet = false;
		(void)sensor_list(s->stream_off);
		for (uint32_t ms = 0; ms < (halting ? 40 : STREAM_ON_MS + frame_ms()) && sensor_count() != 0xff; ms += 4) {
			(void)pause_us(4000);
		}
		(void)sysmmu_fault("at the stop");
		wr(dma, DMA_SOURCE, DMA_ABORTED);                       /* the frame in flight dropped */
		bits(dma, DMA_ABORT, 1, 1);
		(void)wait_bits(dma, DMA_SOURCE, DMA_ABORTED, DMA_ABORTED, 10000);
		bits(dma, DMA_ABORT, 1, 0);
		bits(dma, DMA_CTRL, 3, 0);
		bits(link, LINK_PHY_CTRL, 0x1f, 0);
		bits(link, LINK_CTRL, 1, 0);
		bits(link, LINK_CTRL, 1u << 20, 1u << 20);
		bits(link, LINK_CTRL, 2, 2);
		(void)wait_bits(link, LINK_CTRL, 2, 0, 100);
		wr(link, LINK_MASK0, 0);
		wr(link, LINK_MASK1, 0);
		wr(dma, DMA_MASK, 0);
		cam.stuck = !wait_bits(dma, DMA_NOW, 1, 0, 1000);
		for (unsigned i = 0; i < 4; i++) {
			static const uint8_t regs[4] = { 0x0, 0x8, 0xc, 0x10 };

			wr(dma_top, regs[i], cam.dma_top_was[i]);
		}
		wr(sysreg, SYSREG_DMA_INPUT(s->link), cam.input_was);
	}
	return !cam.stuck;
}

/* no slots any more, and their memory the kernel's again if the DMA is known to be done with it */
static void
rings_back(bool give)
{
	for (unsigned i = 0; i < 2; i++) {
		if (rings[i].memory != NULL && give) {
			b2l_mfc_memory_free(rings[i].memory);
		}
		rings[i] = (struct ring){ NULL, NULL, false };
	}
	ring = NULL;
}

/* everything that is on, off in the reverse order. The power domain stays on if it was found so; a supply does not */
static void
stop(const char *why)
{
	const struct b2l_cam_sensor *s = cam.s;
	const uint32_t which = cam.which;
	const uint64_t from = now_ns();
	const bool whole = cam.whole;
	bool idle, clean = true;

	if (s == NULL) {
		return;
	}
	/* (one that did not get far still has its start's mark; as the phone goes off the disk is no longer there to be written) */
	const bool proven = cam.proven && !halting;

	if (proven) {
		(void)mark_begin(which);
	}
	idle = stream_down();
	if (cam.isolated) {
		bits(sysreg, SYSREG_PHY_RESET, 1u << b2l_cam_links[s->link].reset_bit, 0);
		bits(pmu, b2l_cam_links[s->link].isolation, 1, 0);
	}
	if (cam.translating) {
		/* the tables emptied, and nothing let through any more: the pages may go */
		wr(sysmmu, B2L_SYSMMU_CTRL, B2L_SYSMMU_BLOCKED);
		if (idle) {
			bzero(tables + B2L_CAM_L1_BYTES / 4, B2L_CAM_TABLE_BYTES - B2L_CAM_L1_BYTES);
			b2l_mfc_out(tables, B2L_CAM_TABLE_BYTES);
		}
		wr(sysmmu, B2L_SYSMMU_FLUSH_ALL, 1);
		(void)rd(sysmmu, B2L_SYSMMU_STATUS);
	}
	if (!idle) {
		broken = true;
		say("the DMA is still at work: its memory is kept, and there is no camera until the next boot\n");
	} else {
		clocks_back();
		domain_down();
	}
	rings_back(idle && !halting);
	lens_down();
	iris_down();
	(void)hard_bus(false);
	if (proven && idle) {
		shades_keep();
	}
	if (cam.powered) {
		for (unsigned i = 0; i < s->off_steps; i++) {
			clean = power_step(&s->off[i], false) && clean;
		}
	}
	say("%s off (%s), %llu ms: %llu frames given, %u late, %u overtaken; the link's errors %u (%08x), the DMA's %u, %u not given for them%s\n", s->name, why,
	    (now_ns() - from) / NSEC_PER_MSEC, cam.sequence, cam.late, cam.overtaken, cam.link_errors, cam.link_error_bits, cam.dma_errors, cam.bad,
	    clean && cam.rails_mine == 0 ? "" : "; A SUPPLY MAY BE LEFT ON");
	bzero(&cam, sizeof(cam));
	if (!halting) {
		mark_end(which, proven && idle);
		if (whole) {
			mark_end(which + B2L_CAM_COUNT, false);         /* (it is seen through when it has gone back) */
		}
	}
}

/* ---- on ----------------------------------------------------------------------------------------------------------------------------------- */

static bool
map_all(void)
{
	if (pins[0] == 0) {
		pins[1] = ml_io_map(GPIO_PERIC1_PA, 0x1000);
		cmgp = ml_io_map(GPIO_CMGP_PA, 0x1000);
		pmu = ml_io_map(PMU_PA, 0x3000);
		cmu_top = ml_io_map(CMU_TOP_PA, 0x4000);
		cmu = ml_io_map(CMU_PA, 0x4000);
		sysreg = ml_io_map(SYSREG_PA, 0x1000);
		dma_top = ml_io_map(DMA_TOP_PA, 0x1000);
		sysmmu = ml_io_map(SYSMMU_PA, 0x9000);
		phy = ml_io_map(PHY_PA, 0x4000);
		for (unsigned i = 0; i < B2L_CAM_LINKS; i++) {
			links[i] = ml_io_map(LINK_PA(i), 0x1000);
			dmas[i] = ml_io_map(DMA_PA(i), 0x1000);
		}
		pins[0] = ml_io_map(GPIO_PERIC0_PA, 0x1000);
	}
	return pins[0] != 0 && pins[1] != 0 && cmgp != 0 && pmu != 0 && cmu_top != 0 && cmu != 0 && sysreg != 0 && dma_top != 0 && sysmmu != 0 &&
	       phy != 0 && links[2] != 0 && dmas[2] != 0;
}

static bool
sensor_table(uint32_t kind, bool needed)
{
	uint32_t words = 0, entries = 0;
	const volatile uint32_t *table = b2l_cam_table(b2l_cam_slot_image.data, b2l_cam_slot_image.length, b2l_cam_slot_image.tables, cam.which,
	    kind, &words);
	struct b2l_cam_op op;

	/* (at sixty a second the frame is shorter than the table has it: the mode's own numbers are what it must say) */
	if (table == NULL || (kind >= B2L_CAM_TABLE_MODE && !b2l_cam_mode_ok(cam.whole ? cam.s : &b2l_cam_sensors[cam.which], table, words))) {
		if (needed) {
			say("%s: the image has no table %u for it\n", cam.s->name, kind);
		}
		return !needed;
	}
	if (!pause_us(3000)) {
		return false;
	}
	for (uint32_t at = 0; (op = b2l_cam_table_next(table, words, &at)).kind != B2L_CAM_OP_END; entries++) {
		bool ok = false;

		if (halting) {
			return false;
		}
		if (op.kind == B2L_CAM_OP_PAUSE) {
			ok = pause_us(op.value);
		} else if (op.kind == B2L_CAM_OP_WRITE) {
			ok = sensor_put(op.reg, (uint16_t)op.value, op.bytes);
		} else if (op.kind == B2L_CAM_OP_BURST) {
			ok = sensor_burst(&op);
		}
		if (!ok) {
			say("%s: table %u stopped at entry %u of %u\n", cam.s->name, kind, entries, words / 3);
			return false;
		}
	}
	return true;
}

/* the sensor on, told everything, and still */
static bool
sensor_up(void)
{
	const struct b2l_cam_sensor *s = cam.s;
	uint8_t id[2] = { 0, 0 }, most[2] = { 0, 0 };
	int answer;

	cam.powered = true;
	for (unsigned i = 0; i < s->on_steps; i++) {
		if (!power_step(&s->on[i], true)) {
			return false;
		}
	}
	iris_up();
	white_measured();
	cam.bus = (struct wires){ pins[s->bus_block], { s->bus_bank, s->bus_bank }, { s->scl, s->sda }, SENSOR_BUS_NS, false };
	(void)hard_bus(true);
	answer = sensor_get(0x0000, id, 2);
	if (answer != BUS_OK && pause_us(20000)) {
		const bool hard = cam.bus.hard != 0;

		(void)hard_bus(false);
		answer = sensor_get(0x0000, id, 2);
		if (hard && answer == BUS_OK) {
			hard_bad[s->scl / 2] = true;
			say("%s: answers by hand and not its bus controller, which is left alone from here on\n", s->name);
		}
	}
	if (answer != BUS_OK || (id[0] << 8 | id[1]) != s->id) {
		say("%s: %s at %#x, identity %02x%02x, want %04x\n", s->name, bus_said(answer), s->address, id[0], id[1], s->id);
		return false;
	}
	if (!sensor_table(B2L_CAM_TABLE_PATCH, false) || !sensor_table(B2L_CAM_TABLE_GLOBAL, true) || !sensor_list(s->before_mode) ||
	    !sensor_table(B2L_CAM_TABLE_MODE, true) || !sensor_list(s->after_mode) || !shift_apply()) {
		if (cam.bus.hard != 0 && !halting) {
			hard_bad[s->scl / 2] = true;    /* (the next try is by hand) */
		}
		return false;
	}
	cam.gain_most = s->gain_most;
	if (cam.gain_most == 0) {
		cam.gain_most = sensor_get(0x0086, most, 2) == BUS_OK ? (uint32_t)(most[0] << 8 | most[1]) : 0;
		cam.gain_most = b2l_cam_exposure_fit(s, cam.gain_most, 0, B2L_CAM_GAIN_CAP, 0).gain;
	}
	const struct b2l_cam_exposure from = last_exposure[cam.which];

	/* (at sixty a second the frame it had may be a longer one than it has to be) */
	if (!(from.lines != 0 ? expose(from.lines, from.gain, fast_wanted ? 0 : from.frame) : expose(s->frame_lines / 3, 2 * B2L_CAM_GAIN_UNITY, 0))) {
		say("%s: its exposure cannot be set\n", s->name);
		return false;
	}
	cam.exposures.q[0].at = 0;
	iris_begin();
	lens_up();
	steady_begin();
	return true;
}

static uint64_t
tables_pa(void *ctx __unused, uint32_t at)
{
	return b2l_mfc_memory_pa(tables_memory, at);
}

static uint64_t
ring_pa(void *ctx, uint32_t at)
{
	return b2l_mfc_memory_pa(((const struct ring *)ctx)->memory, at);
}

/* one of the two rings from here on, the end of each slot filled, to be found written over */
static void
ring_take(bool whole)
{
	ring = rings[whole].at;
	cam.slot_bytes = B2L_CAM_SLOT(cam.s);
	for (uint32_t i = 0; i < B2L_CAM_SLOTS; i++) {
		uint8_t *last = ring + i * cam.slot_bytes + B2L_CAM_FRAME(cam.s) - 8;

		*(uint64_t *)(void *)last = FILL;
		b2l_mfc_out(last, 8);
	}
}

/* the slots' memory, if there is any. Whoever has the camera open asks ten times a second: said at first, and then every minute */
static bool
memory_take(const struct b2l_cam_sensor *s, bool whole)
{
	static uint32_t refused;
	struct ring *r = &rings[whole];
	const uint32_t slot = B2L_CAM_SLOT(s);

	if (tables_memory == NULL) {
		tables_memory = b2l_mfc_memory(B2L_CAM_TABLE_BYTES, (uint8_t **)&tables);
	}
	if (tables_memory != NULL && r->memory == NULL) {
		r->memory = b2l_mfc_memory(slot * B2L_CAM_SLOTS, &r->at);
	}
	if (tables_memory == NULL || r->memory == NULL) {
		if (refused++ % 600 == 0) {
			say("no memory for %u frames of %u KB (%u times so far): not now\n", B2L_CAM_SLOTS, slot >> 10, refused);
		}
		return false;
	}
	if (refused != 0) {
		say("memory for %u frames of %u KB, after it was refused %u times\n", B2L_CAM_SLOTS, slot >> 10, refused);
		refused = 0;
	}
	return true;
}

/* the slots, and the tables that give them, and nothing else, to the DMA. (Those of every pixel are 127 MB at the most: taken for the
 * first photograph, given back when the camera goes off) */
static bool
memory_up(const struct b2l_cam_sensor *s, bool whole)
{
	struct ring *r = &rings[whole];
	const uint32_t slot = B2L_CAM_SLOT(s);

	if (r->mapped) {
		return true;
	}
	if (!memory_take(s, whole)) {
		return false;
	}
	if (!b2l_cam_dma_map(tables, whole, B2L_CAM_FRAME(s), tables_pa, ring_pa, r)) {
		say("the memory's addresses will not do (the tables at %#llx)\n", tables_pa(NULL, 0));
		return false;
	}
	/* nothing of ours left in the caches, to be written back over a frame */
	b2l_mfc_out(r->at, slot * B2L_CAM_SLOTS);
	b2l_mfc_out(tables, B2L_CAM_TABLE_BYTES);
	r->mapped = true;
	return true;
}

static void
sysmmu_put(void *ctx, uint32_t reg, uint32_t value)
{
	wr((vm_offset_t)ctx, reg, value);
}

static uint32_t
sysmmu_get(void *ctx, uint32_t reg)
{
	return rd((vm_offset_t)ctx, reg);
}

/* off again before anything behind it was touched. One that stays on would be taken by the next start for one found on, and open */
static void
domain_refused(void)
{
	bits(pmu, PMU_DOMAIN_CONFIG, 1, 0);
	if (!wait_bits(pmu, PMU_DOMAIN_STATUS, 1, 0, 20000)) {
		broken = true;
		say("the cameras' power domain neither works nor goes off: no camera until the next boot\n");
	}
}

static bool
domain_up(void)
{
	static struct b2l_sysmmu_port ports[1 + B2L_CAM_PORTS];
	const uint32_t base = (uint32_t)(tables_pa(NULL, 0) >> 12), n = cam.s->link;
	uint32_t found;

	if ((rd(pmu, PMU_PANEL_STATUS) & 1) == 0) {
		say("the panel's power domain went off\n");
		return false;
	}
	if ((rd(pmu, PMU_DOMAIN_STATUS) & 1) == 0) {
		/* (on the phone where this was seen the bootloader had left it on) */
		uint64_t answer;

		bits(pmu, PMU_DOMAIN_CONFIG, 1, 1);
		if (!wait_bits(pmu, PMU_DOMAIN_STATUS, 1, 1, 20000)) {
			say("the cameras' power domain does not come on (%#x)\n", rd(pmu, PMU_DOMAIN_STATUS));
			domain_refused();
			return false;
		}
		answer = monitor(MONITOR_DOMAIN, 1, MONITOR_THIS, MONITOR_GROUP);
		say("the cameras' power domain was off, now it is on; the monitor's call answered %#llx\n", answer);
		if ((uint32_t)answer != 0) {
			domain_refused();
			return false;
		}
		cam.domain_mine = true;
	}
	/* the bus at its full rate: at the one the bootloader leaves the link overflows at every frame (seen) */
	cam.top_gate_was = rd(cmu_top, TOP_BUS_GATE);
	cam.top_mux_was = rd(cmu_top, TOP_BUS_MUX);
	cam.top_div_was = rd(cmu_top, TOP_BUS_DIV);
	bits(cmu_top, TOP_BUS_GATE, GATE_ON, GATE_ON);
	cam.user_was = rd(cmu, CMU_BUS_USER);
	cam.qch_was[0] = rd(cmu, CMU_QCH_LINK(n));
	cam.qch_was[1] = rd(cmu, CMU_QCH_DMA);
	cam.qch_was[2] = rd(cmu, CMU_QCH_TOP);
	cam.qch_was[3] = rd(cmu, CMU_QCH_SYSMMU);
	cam.clocked = true;
	if (cam.domain_mine) {
		/* its clocks begin from their reset; Samsung's tables have the registers at half the bus, which is about to go faster */
		bits(cmu, CMU_BUSP_DIV, 7, 1);
		if (!wait_bits(cmu, CMU_BUSP_DIV, 1u << 16, 0, 1000)) {
			say("the domain's divider stays busy (%#x)\n", rd(cmu, CMU_BUSP_DIV));
			return false;
		}
	}
	/* round 174: the voltage before the rate (B2LMali.cpp says what came of a bus that ran without) */
	if (!b2l_rate_camera(true)) {
		say("nobody answers for the bus's voltage: pictures may have wrong sites\n");
	}
	bits(cmu_top, TOP_BUS_MUX, 3, 0);
	bits(cmu_top, TOP_BUS_DIV, 0xf, 0);
	bits(cmu, CMU_BUS_USER, 1u << 4, 1u << 4);
	if (!wait_bits(cmu, CMU_BUS_USER, 1u << 7, 0, 1000)) {
		say("the domain's clock stays busy (%#x)\n", rd(cmu, CMU_BUS_USER));
		return false;
	}
	bits(cmu, CMU_QCH_LINK(n), QCH_REQ, QCH_REQ);
	bits(cmu, CMU_QCH_DMA, QCH_REQ, QCH_REQ);
	bits(cmu, CMU_QCH_TOP, QCH_REQ, QCH_REQ);
	bits(cmu, CMU_QCH_SYSMMU, QCH_REQ, QCH_REQ);
	delay(20);

	/* the SysMMU before the DMA, and read back: one that did not take its table would let addresses through as they are */
	ports[0] = (struct b2l_sysmmu_port){ B2L_CAM_PORT_REST, 0 };
	for (unsigned i = 0; i < B2L_CAM_PORTS; i++) {
		ports[1 + i] = (struct b2l_sysmmu_port){ B2L_CAM_PORT_SETTING(b2l_cam_ports[i]), B2L_CAM_PORT_ID(b2l_cam_ports[i]) };
	}
	found = rd(sysmmu, B2L_SYSMMU_CTRL);
	b2l_sysmmu_start((void *)sysmmu, sysmmu_put, sysmmu_get, ports, 1 + B2L_CAM_PORTS, tables_pa(NULL, 0));
	cam.translating = true;
	if (rd(sysmmu, B2L_SYSMMU_CTRL) != B2L_SYSMMU_ON || rd(sysmmu, B2L_SYSMMU_BASE) != base) {
		say("the SysMMU (version %#x, control %#x as found) did not take its table: control %#x, base %#x\n", rd(sysmmu, B2L_SYSMMU_VERSION),
		    found, rd(sysmmu, B2L_SYSMMU_CTRL), rd(sysmmu, B2L_SYSMMU_BASE));
		return false;
	}
	say("clocks: bus mux %x divider %x gate %x as found, now %x %x, the registers' divider %x; SysMMU version %#x, control %#x as found, translates\n",
	    cam.top_mux_was, cam.top_div_was, cam.top_gate_was, rd(cmu_top, TOP_BUS_MUX), rd(cmu_top, TOP_BUS_DIV), rd(cmu, CMU_BUSP_DIV),
	    rd(sysmmu, B2L_SYSMMU_VERSION), found);
	return true;
}

static void
phy_put(void *ctx __unused, uint32_t reg, uint32_t mask, uint32_t value)
{
	bits(phy, b2l_cam_links[cam.s->link].phy + reg, mask, value);
}

static bool
link_up(void)
{
	const struct b2l_cam_sensor *s = cam.s;
	const struct b2l_cam_link *l = &b2l_cam_links[s->link];
	const vm_offset_t link = links[s->link], dma = dmas[s->link];

	if ((rd(pmu, l->isolation) & 1) == 0) {
		cam.isolated = true;
		bits(pmu, l->isolation, 1, 1);
	}
	bits(sysreg, SYSREG_PHY_RESET, 1u << l->reset_bit, 0);
	bits(sysreg, SYSREG_PHY_RESET, 1u << l->reset_bit, 1u << l->reset_bit);
	bits(link, LINK_CTRL, 2, 2);
	if (!wait_bits(link, LINK_CTRL, 2, 0, 1000)) {
		say("%s: the link's reset does not end (%08x)\n", s->name, rd(link, LINK_CTRL));
		return false;
	}
	cam.input_was = rd(sysreg, SYSREG_DMA_INPUT(s->link));
	cam.dma_top_was[0] = rd(dma_top, 0x0);
	cam.dma_top_was[1] = rd(dma_top, 0x8);
	cam.dma_top_was[2] = rd(dma_top, 0xc);
	cam.dma_top_was[3] = rd(dma_top, 0x10);
	cam.linked = true;                                      /* from here on the stop resets the link again */
	/* the sources latch only what is not masked; no interrupt of theirs is let through to a processor */
	wr(link, LINK_MASK0, 0x011fff1f);
	wr(link, LINK_MASK1, 0x0000fff0);
	wr(link, LINK_SOURCE0, rd(link, LINK_SOURCE0));
	wr(link, LINK_SOURCE1, rd(link, LINK_SOURCE1));
	b2l_cam_phy(l, s->mbps, s->settle, phy_put, NULL);
	bits(link, LINK_CTRL, 3u << 8, 3u << 8);                /* four lanes */
	bits(link, LINK_PHY_CTRL, 0xfu << 1, 0xfu << 1);
	bits(link, LINK_CTRL, 3u << 10, 2u << 10);              /* told apart by virtual channel alone */
	wr(link, LINK_DEBUG, 1);
	for (uint32_t c = 0; c < 4; c++) {
		const bool picture = c == 0, beside = c == 1 && s->vc1_width != 0;
		const uint32_t pixels = beside ? s->vc1_pixels : 1, format = picture || beside ? FORMAT_RAW10 : FORMAT_USER;

		bits(link, LINK_CONFIG(c), 0x3fff, pixels << 12 | format << 2 | c);
		wr(link, LINK_SIZE(c), picture ? (uint32_t)s->height << 16 | s->width : beside ? (uint32_t)s->vc1_height << 16 | s->vc1_width : 0);
	}
	/* the picture's channel to memory, a pixel in 16 bits, round the slots */
	bits(dma, DMA_FORMAT, 0x7f, 0);
	bits(dma, DMA_WIDTH, 0x3fff, s->width);
	wr(dma, DMA_SEQUENCE, 0);
	for (uint32_t i = 0; i < B2L_CAM_SLOTS; i++) {
		bits(dma, DMA_CTRL, 1u << (2 + i), 0);
		wr(dma, DMA_ADDRESS(i), B2L_CAM_DMA_AT(cam.whole) + i * B2L_CAM_DMA_PLACE(cam.whole));
		bits(dma, DMA_SEQUENCE, 1u << i, 1u << i);
	}
	bits(dma, DMA_INPUT_FORMAT, 3, 0);
	bits(dma, DMA_DATA, 1, 0);
	wr(dma, DMA_MASK, 0x00f11f00);
	wr(dma, DMA_SOURCE, rd(dma, DMA_SOURCE));
	wr(sysreg, SYSREG_DMA_INPUT(s->link), 0);
	wr(dma_top, 0x0, (cam.dma_top_was[0] & ~0xfu) | 6);
	wr(dma_top, 0x8, cam.dma_top_was[1] | 2);
	wr(dma_top, 0xc, (cam.dma_top_was[2] & ~0x0fff0fffu) | 0x04800480u);
	wr(dma_top, 0x10, cam.dma_top_was[3] & ~0x1fu);
	bits(dma, DMA_CTRL, 3, 3);
	bits(link, LINK_CTRL, 0xfu << 16, 0xfu << 16);
	bits(link, LINK_CTRL, 1u << 21, 0);
	bits(link, LINK_PHY_CTRL, 1, 1);
	bits(link, LINK_CTRL, 1u << 20, 0);
	bits(link, LINK_CTRL, 1, 1);
	return true;
}

static bool
stream_up(void)
{
	uint8_t count = 0xff;

	if (!sensor_list(cam.s->stream_on)) {
		say("%s: it cannot be told to stream\n", cam.s->name);
		return false;
	}
	for (uint32_t ms = 0; ms < STREAM_ON_MS + frame_ms() && !halting && (count = sensor_count()) == 0xff; ms += 4) {
		(void)pause_us(4000);
	}
	if (count == 0xff) {
		say("%s: it does not begin to stream\n", cam.s->name);
		return false;
	}
	streams = true;
	return true;
}

/* ---- the mark on the disk (see b2l_cam_mark_next) -------------------------------------------------------------------------------------- */

static vnode_t
mark_open(uint32_t which, int flags, vfs_context_t ctx)
{
	char path[] = B2L_CAM_MARK_PATH "0";
	vnode_t vp = NULLVP;

	path[sizeof(path) - 2] = (char)('0' + which);
	if (vnode_open(path, flags, 0644, VNODE_LOOKUP_NOFOLLOW, &vp, ctx) != 0) {
		return NULLVP;
	}
	if (!vnode_isreg(vp)) {
		(void)vnode_close(vp, flags & (FREAD | FWRITE), ctx);
		return NULLVP;
	}
	return vp;
}

static void
mark_write(uint32_t which, char state)
{
	const vfs_context_t ctx = vfs_context_kernel();
	const vnode_t vp = mark_open(which, FREAD | FWRITE | O_CREAT, ctx);
	static bool told;
	char text[B2L_MFC_MARK_BYTES];
	int resid = 0;

	if (vp == NULLVP) {
		if (!told) {
			told = true;
			say("no mark can be left on the disk (%s%u): a start that hangs would not be known\n", B2L_CAM_MARK_PATH, which);
		}
		return;
	}
	b2l_mfc_mark_make(text, state, kernel_digest);
	if (vn_rdwr(UIO_WRITE, vp, text, (int)sizeof(text), 0, UIO_SYSSPACE, IO_SYNC, vfs_context_ucred(ctx), &resid, vfs_context_proc(ctx)) == 0) {
		(void)VNOP_IOCTL(vp, F_FULLFSYNC, NULL, 0, ctx);
	}
	(void)vnode_close(vp, FREAD | FWRITE, ctx);
}

/* the letter this kernel left on the disk, or '\0' */
static char
mark_read(uint32_t which)
{
	const vfs_context_t ctx = vfs_context_kernel();
	const vnode_t vp = mark_open(which, FREAD, ctx);
	char text[B2L_MFC_MARK_BYTES], mine[B2L_MFC_MARK_BYTES], left = '\0';
	int resid = 0;

	if (vp == NULLVP) {
		return left;
	}
	if (vn_rdwr(UIO_READ, vp, text, (int)sizeof(text), 0, UIO_SYSSPACE, 0, vfs_context_ucred(ctx), &resid, vfs_context_proc(ctx)) == 0 && resid == 0) {
		b2l_mfc_mark_make(mine, text[0], kernel_digest);
		left = memcmp(text, mine, sizeof(text)) == 0 ? text[0] : '\0';
	}
	(void)vnode_close(vp, FREAD, ctx);
	return left;
}

/* a sensor not yet seen through is about to be switched on or off: said on the disk first. False: two of those never ended */
static bool
mark_begin(uint32_t which)
{
	char left, next;

	if (marked[which]) {
		return true;
	}
	left = mark_read(which);
	if (left == B2L_CAM_MARK_DONE) {
		marked[which] = true;
		return true;
	}
	next = b2l_cam_mark_next(left);
	if (next == '\0') {
		return false;
	}
	mark_before[which] = left == '\0' ? B2L_CAM_MARK_NONE : left;
	mark_write(which, next);
	return true;
}

/* it ended, and the phone still runs: `well`, or as if it had not been tried */
static void
mark_end(uint32_t which, bool well)
{
	if (marked[which]) {
		return;
	}
	marked[which] = well;
	mark_write(which, well ? B2L_CAM_MARK_DONE : mark_before[which]);
}

/* ---- one camera from nothing to frames ------------------------------------------------------------------------------------------------- */

static uint32_t
lenses_now(void)
{
	uint32_t can = lenses;

	for (uint32_t i = 1; i < B2L_CAM_COUNT; i++) {
		if (failures[i] >= (i == B2L_CAM_WIDE || i == B2L_CAM_FRONT || gave[i] ? FAILURES_MOST : 1)) {
			can &= ~(1u << i);      /* (a lens of the back camera's others stand in for: one failure is enough, if it never worked) */
		}
	}
	return broken ? 0 : can;
}

/* kern.b2l_camera_lenses: the sensors that can be asked for, a bit each; 0: no camera here (userspace/camera27/camera_lenses.c) */
static int
sysctl_lenses SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
	const int can = offered ? (int)lenses_now() : 0;

	return SYSCTL_OUT(req, &can, sizeof(can));
}

SYSCTL_PROC(_kern, OID_AUTO, b2l_camera_lenses, CTLTYPE_INT | CTLFLAG_RD | CTLFLAG_LOCKED, 0, 0, sysctl_lenses, "I",
    "the camera sensors there are");

/* kern.b2l_camera_fast: those of them that give sixty frames a second (COMMAND_RATE) */
static int
sysctl_fast SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
	const int can = offered ? (int)(lenses_now() & fasts) : 0;

	return SYSCTL_OUT(req, &can, sizeof(can));
}

SYSCTL_PROC(_kern, OID_AUTO, b2l_camera_fast, CTLTYPE_INT | CTLFLAG_RD | CTLFLAG_LOCKED, 0, 0, sysctl_fast, "I",
    "the camera sensors that give 60 frames a second");

static void
unread_later(void)
{
	uint64_t at = 0;

	clock_interval_to_deadline(UNREAD_MS / 2, NSEC_PER_MSEC, &at);
	thread_call_enter_delayed(unread_call, at);
}

/* a camera that did not start or gave no more frames: may it be tried again? The reader is told by the error */
static int
failed(uint32_t which)
{
	failures[which]++;
	return (lenses_now() & 1u << which) != 0 ? EAGAIN : EIO;
}

/* 0: frames come; EAGAIN: not now, or not this time; EIO: there is no use in asking again */
static int
start(uint32_t given_as)
{
	static bool dark_told;
	const uint32_t which = given_as == B2L_CAM_WIDE ? rear : given_as;
	const uint64_t from = now_ns();
	uint64_t told;
	uint8_t supply = 0;

	if (which == B2L_CAM_NONE || which >= B2L_CAM_COUNT || (lenses_now() & (1u << which)) == 0) {
		say("camera %u is asked for: %s\n", given_as, which == B2L_CAM_NONE || which >= B2L_CAM_COUNT ? "there is none" :
		    broken || failures[which] != 0 ? "it has failed, not again in this boot" : "not offered (b2l_camera_lenses)");
		return EIO;
	}
	/* before the mark and the count: that the panel sleeps is no failure of the camera's */
	if (!map_all()) {
		say("a block could not be mapped\n");
		return EIO;
	}
	if ((rd(pmu, PMU_PANEL_STATUS) & 1) == 0) {
		if (!dark_told) {
			dark_told = true;
			say("the panel's power domain is off, and the cameras' hangs on it: not now\n");
		}
		return EAGAIN;
	}
	dark_told = false;
	/* the S2MPB02 feeds all four; and its driver is who opened the clocks of the pins' banks, touched next */
	if (b2l_s2mpb02_read(B2L_CAM_BUCK_CTRL, &supply) != 0) {
		say("camera %u: the S2MPB02 does not answer (B2LTorch.cpp; b2l_torch=0?): nothing is switched on\n", which);
		return failed(which);
	}
	hard_look();
	/*
	 * Before the mark and the count too: after thirty applications the kernel had no room left for 24 MB in one piece (boot 175),
	 * three starts were counted as failures of the camera, and it was dark until the phone was started again. Whoever asks is told
	 * to come back.
	 */
	if (!memory_take(&b2l_cam_sensors[which], false)) {
		return EAGAIN;
	}
	if (!mark_begin(which)) {
		rings_back(true);
		failures[which] = FAILURES_MOST;
		say("TWO STARTS OR STOPS OF CAMERA %u NEVER ENDED (%s%u): this kernel leaves it alone; another build tries again\n", which,
		    B2L_CAM_MARK_PATH, which);
		return EIO;
	}
	if (!swept) {
		supplies_rest();
	}
	bases_up();
	bzero(&cam, sizeof(cam));
	cam.s = viewfinder_of(which);
	cam.last = B2L_CAM_SLOTS;
	cam.which = which;
	cam.given_as = given_as;
	if (memory_up(cam.s, false) && (ring_take(false), sensor_up()) && (told = now_ns()) != 0 && !halting && domain_up() && link_up() && stream_up()) {
		cam.started_at = cam.read_at = cam.ended_at = now_ns();
		say("%s on%s: %ux%u, %u Mb/s a lane on link %u, black %u; exposure %u lines of %u, gain %u/32 of %u; lens %s; %llu ms to tell it%s, %llu in all\n",
		    cam.s->name, cam.s->seen ? "" : " (NOT SEEN BEFORE)", cam.s->width, cam.s->height, cam.s->mbps, cam.s->link, black,
		    cam.exposures.q[0].lines, cam.exposures.q[0].frame, cam.exposures.q[0].gain, cam.gain_most, cam.lens ? "found" : "none",
		    (told - from) / NSEC_PER_MSEC, cam.bus.hard != 0 ? " by its bus controller" : "", (cam.started_at - from) / NSEC_PER_MSEC);
		unread_later();
		return 0;
	}
	if (halting) {
		stop("the phone goes off");
		return EIO;
	}
	if (cam.powered) {
		explain_power("did not start");
	}
	if (cam.linked) {
		explain("did not start");
	}
	stop("it did not start");
	return failed(which);
}

/* the sensor's lines read twice, in the revisions that can; what it is, once */
static bool
sensor_quiet(const struct b2l_cam_whole *w)
{
	static uint32_t told;
	uint8_t revision[2] = { 0, 0 };
	bool ok = true;

	if (w->quiet_from == 0 || sensor_get(0x0002, revision, 2) != BUS_OK || (revision[0] << 8 | revision[1]) < w->quiet_from) {
		if (w->quiet_from != 0 && told++ == 0) {
			say("%s: revision %02x%02x: its lines are read once\n", w->name, revision[0], revision[1]);
		}
		return true;
	}
	for (unsigned i = 0; ok && i < B2L_CAM_QUIET_MOST; i++) {
		ok = sensor_put(w->quiet[i].reg, w->quiet[i].value, w->quiet[i].bytes);
	}
	cam.quiet = ok;
	if (told++ == 0) {
		say("%s: revision %02x%02x: its lines are read twice\n", w->name, revision[0], revision[1]);
	}
	return ok;
}

/*
 * The viewfinder's stream becomes the one of every pixel, or the other way. The sensor stays on, its lens and its iris where they
 * are, and it is told only the mode's own registers, as Samsung's kernel does (its general ones are written at the first mode
 * alone). The exposure goes with it: the same time and the same gain.
 * 0: frames come, of the mode asked for or, when that one cannot be had, still the viewfinder's (their header says which).
 * EAGAIN: the camera is off, and the next read starts it for the viewfinder; the other mode is then left alone in this boot.
 */
static int
mode_to(bool whole)
{
	const struct b2l_cam_sensor *was = cam.s;
	const uint32_t which = cam.which, mark = which + B2L_CAM_COUNT;
	const struct b2l_cam_whole *w = &b2l_cam_wholes[which];
	const uint64_t from = now_ns();
	const struct b2l_cam_exposure e = cam.exposures.q[cam.exposures.count - 1];
	uint64_t still, told;
	bool ok = true;

	if (whole) {
		if ((wholes & 1u << which) == 0 || whole_bad[which] || !b2l_cam_whole_of(&whole_sensor, which) || !memory_up(&whole_sensor, true)) {
			whole_wanted = false;
			return 0;
		}
		wr(sysmmu, B2L_SYSMMU_FLUSH_ALL, 1);            /* (its tables have more in them than before) */
		if (!mark_begin(mark)) {
			say("%s: two of its streams never ended: this kernel leaves them alone\n", w->name);
			whole_bad[which] = true;
			whole_wanted = false;
			return 0;
		}
		cam.back_to = e;
	}
	ok = stream_down();
	still = now_ns();
	if (ok) {
		cam.whole = whole;
		cam.s = whole ? &whole_sensor : viewfinder_of(which);
		cam.exposures.count = 0;
		cam.written = cam.slot_offset = cam.given = 0;
		cam.last = B2L_CAM_SLOTS;
		cam.sure = false;
		ring_take(whole);
	}
	for (unsigned i = 0; ok && !whole && i < 2 && w->back[i].reg != 0; i++) {
		ok = sensor_put(w->back[i].reg, w->back[i].value, w->back[i].bytes);
	}
	ok = ok && sensor_list(cam.s->before_mode) && sensor_table(whole ? B2L_CAM_TABLE_WHOLE : B2L_CAM_TABLE_MODE, true) &&
	    sensor_list(cam.s->after_mode) && shift_apply() && (!whole || sensor_quiet(w)) &&
	    (whole ? expose(b2l_cam_lines_as(e.lines, was, cam.s), e.gain, 0) : expose(cam.back_to.lines, cam.back_to.gain, fast_wanted ? 0 : cam.back_to.frame));
	told = now_ns();
	ok = ok && link_up() && stream_up();
	if (!ok) {
		if (!halting) {
			explain(whole ? "every pixel asked for" : "back to the viewfinder");
			whole_bad[which] = true;
		}
		whole_wanted = false;
		stop(whole ? "it does not give every pixel" : "it does not go back to the viewfinder");
		if (halting) {
			return EIO;
		}
		mark_end(mark, false);
		return EAGAIN;
	}
	cam.read_at = cam.ended_at = now_ns();
	if (!whole) {
		mark_end(mark, true);
	}
	say("%s: %ux%u from here on, %u lines of %u, gain %u/32; %llu ms: %llu until the stream before was still, %llu to tell it, %llu for its first frame's beginning\n",
	    cam.s->name, cam.s->width, cam.s->height, cam.exposures.q[0].lines, cam.exposures.q[0].frame, cam.exposures.q[0].gain,
	    (cam.ended_at - from) / NSEC_PER_MSEC, (still - from) / NSEC_PER_MSEC, (told - still) / NSEC_PER_MSEC, (cam.ended_at - told) / NSEC_PER_MSEC);
	return 0;
}

/* a bit for each slot whose fill the DMA has written over */
static uint32_t
slots_written(void)
{
	uint32_t mask = 0;

	for (uint32_t i = 0; i < B2L_CAM_SLOTS; i++) {
		const uint8_t *p = ring + i * cam.slot_bytes + B2L_CAM_FRAME(cam.s) - 8;

		b2l_mfc_out(p, 8);
		mask |= *(const volatile uint64_t *)(const void *)p != FILL ? 1u << i : 0;
	}
	return mask;
}

/*
 * The slot of the newest whole frame, waited for; -1: none came in a second, or the phone goes off. The thread sleeps until
 * just before the next frame's end is due and then looks twice a millisecond: no interrupt, and no processor kept busy.
 */
static int
frame_wait(void)
{
	const vm_offset_t dma = dmas[cam.s->link];
	const uint64_t frame = frame_least_ns();
	const uint64_t until = now_ns() + (cam.written == 0 ? FIRST_WAIT_MS + 3ull * frame_ms() : FRAME_WAIT_MS) * NSEC_PER_MSEC;
	bool harmed = false;            /* the DMA said that something went wrong in the frame under way */
	bool alone = false;             /* its beginning was seen, and nothing after it: the pointer can be trusted to be this frame's */
	bool waited = false;            /* it had not ended at the first look: its end was seen */
	uint64_t now = now_ns();

	/* the first frame is looked for from the start: which slot it is in is learnt from it, and its beginning has to be seen */
	if (cam.written != 0 && cam.ended_at + frame > now + (FRAME_EARLY_US + 500) * NSEC_PER_USEC && cam.ended_at + frame < now + NSEC_PER_SEC) {
		(void)pause_us((uint32_t)((cam.ended_at + frame - now) / NSEC_PER_USEC) - FRAME_EARLY_US);
	}
	for (;;) {
		uint32_t source = rd(dma, DMA_SOURCE);

		if ((source & DMA_ERROR) != 0) {
			cam.dma_errors++;
			harmed = true;
			wr(dma, DMA_SOURCE, DMA_ERROR);
		}
		if ((source & (DMA_FRAME_BEGAN | DMA_FRAME_ENDED)) == DMA_FRAME_BEGAN) {
			wr(dma, DMA_SOURCE, DMA_FRAME_BEGAN);
			alone = true;
			source = rd(dma, DMA_SOURCE);
		}
		now = now_ns();
		if ((source & DMA_FRAME_ENDED) != 0) {
			const uint32_t pointer = (rd(dma, DMA_NOW) >> 2) & 0x1f, after = rd(dma, DMA_SOURCE), errors = rd(links[cam.s->link], LINK_SOURCE0) & LINK_ERRORS0;
			const bool lately = now < cam.ended_at + 3 * frame, own = pointer % B2L_CAM_SLOTS == (cam.last + 1) % B2L_CAM_SLOTS;
			const bool next_began = b2l_cam_next_began((after & DMA_FRAME_BEGAN) != 0, pointer, cam.last, lately);
			uint32_t fresh = 0, slot;

			wr(dma, DMA_SOURCE, DMA_FRAME_ENDED | (after & DMA_FRAME_BEGAN));
			if (errors != 0) {
				cam.link_errors++;
				cam.link_error_bits |= errors;
				wr(links[cam.s->link], LINK_SOURCE0, errors);
			}
			if (cam.written != (1u << B2L_CAM_SLOTS) - 1) {
				const uint32_t all = slots_written();

				fresh = alone ? all & ~cam.written : 0;
				cam.written |= all;
			}
			/* late: the frame ended some time ago. When, by the sensor's own beat: the next wait is measured from there */
			cam.sure = waited || frame == 0 || (lately && cam.last < B2L_CAM_SLOTS && own);
			if (waited || frame == 0) {
				cam.ended_at = now;
			} else {
				cam.late++;
				cam.ended_at = b2l_cam_beat(cam.ended_at, now, frame);
			}
			slot = b2l_cam_slot_of(pointer % B2L_CAM_SLOTS, next_began, &cam.slot_offset, fresh);
			cam.last = (slot + B2L_CAM_SLOTS - cam.slot_offset) % B2L_CAM_SLOTS;
			/* round 171: one that lost something on its way is no picture, as Samsung's driver has it */
			const bool bad = (errors != 0 || harmed) && cam.bad_row < BAD_ROW_MOST;

			harmed = false;
			cam.bad_row = bad ? cam.bad_row + 1 : 0;
			cam.bad += bad;
			if ((cam.written & 1u << slot) != 0 && !bad) {
				return (int)slot;
			}
			alone = false;          /* a slot no frame has filled yet is not a picture: the next one */
		}
		waited = true;
		if (now > until || halting) {
			return -1;
		}
		(void)pause_us(FRAME_LOOK_US);
	}
}

/*
 * What a frame says of two things no source told: the mean of each of a cell's four sites (two of them alike on anything
 * grey: the greens; red under a lamp, blue at a window is the stronger of the others) and the least value there is (with
 * the lens covered, the black level).
 */
static void
describe(const uint16_t *frame)
{
	const uint32_t w = cam.s->width, h = cam.s->height;
	uint32_t sum[4] = { 0, 0, 0, 0 }, count = 0, least = 0xffff, most = 0;

	for (uint32_t y = 16; y + 1 < h; y += 32) {
		for (uint32_t x = 16; x + 1 < w; x += 32, count++) {
			for (uint32_t i = 0; i < 4; i++) {
				const uint32_t v = frame[(size_t)(y + (i >> 1)) * w + x + (i & 1)];

				sum[i] += v;
				least = v < least ? v : least;
				most = v > most ? v : most;
			}
		}
	}
	say("%s: frame %llu, %u places: a cell's means %u %u / %u %u, least %u, most %u; told to iOS as order %u, black %u\n", cam.s->name,
	    cam.sequence, count, sum[0] / count, sum[1] / count, sum[2] / count, sum[3] / count, least, most, bayer, black);
}

static int
frame_give(struct uio *uio, uint32_t slot)
{
	const struct b2l_cam_sensor *s = cam.s;
	/* a frame that was waiting may be the one before the last: then what it was exposed with is the older too */
	const uint64_t one = B2L_CAM_FRAME_NS(s, cam.exposures.q[0].frame);
	const uint64_t ended = cam.sure || cam.ended_at < one ? cam.ended_at : cam.ended_at - one;
	const struct b2l_cam_exposure e = b2l_cam_exposure_of(&cam.exposures, s, ended);
	const uint8_t *frame = ring + slot * cam.slot_bytes;
	const uint32_t stride = B2L_CAM_STRIDE(s), line = B2L_CAM_LINE(s);
	const user_ssize_t asked = uio_resid(uio);
	struct frame_header h;
	int error;

	bzero(&h, sizeof(h));
	memcpy(h.magic, "RWFRAME1", 8);
	h.header_bytes = sizeof(h);
	h.width = s->width;
	h.height = s->height;
	h.stride = stride;
	h.format = 1;                   /* MIPI RAW10 */
	h.bayer = bayer;
	h.black = black;
	h.sequence = ++cam.sequence;
	nanoseconds_to_absolutetime(cam.ended_at, &h.time);
	h.exposure_lines = e.lines;
	h.line_ns = s->line_ns;
	h.gain = e.gain;
	h.gain_unity = B2L_CAM_GAIN_UNITY;
	h.gain_max = cam.gain_most;
	h.frame_lines = e.frame;
	h.frame_lines_min = s->frame_lines;
	h.frame_lines_max = b2l_cam_frame_most(s);
	h.margin = s->margin;
	h.sensor = cam.given_as;
	h.focus = cam.lens ? b2l_cam_lens_of(&cam.lens_moves, s, &e, ended) : B2L_CAM_NO_FOCUS;
	h.focus_far = cam.lens ? cam.places.far * 2u : 0;
	h.focus_near = cam.lens ? cam.places.near * 2u : 0;
	h.lenses = lenses_now();
	h.module_red = white_known[cam.which].red;
	h.module_blue = white_known[cam.which].blue;
	h.whole = cam.whole ? 2 : (wholes & 1u << cam.which) != 0 && !whole_bad[cam.which] ? 1 : 0;
	h.aperture = b2l_cam_iris_of(&cam.iris, s, &e, ended);
	error = uiomove((const char *)&h, (int)sizeof(h), uio);
	if (error != 0 || uio_resid(uio) <= 0) {
		return error;           /* a buffer the size of the header asks what the frames are */
	}
	b2l_mfc_out(frame, B2L_CAM_FRAME(s));                   /* what the DMA wrote, not lines read before it */
	cam.given++;
	if (cam.sequence <= 2 || cam.sequence == 60 || cam.sequence % 1800 == 0 || (cam.whole && cam.given == 1)) {
		describe((const uint16_t *)(const void *)frame);
	}
	for (uint32_t y = 0; y < s->height && uio_resid(uio) > 0 && error == 0; y += ROWS_AT_ONCE) {
		const uint32_t rows = s->height - y < ROWS_AT_ONCE ? s->height - y : ROWS_AT_ONCE;
		const user_ssize_t left = uio_resid(uio);

		for (uint32_t i = 0; i < rows; i++) {
			b2l_cam_pack((const uint16_t *)(const void *)(frame + (y + i) * line), packed + i * stride, s->width);
		}
		error = uiomove((const char *)packed, (int)(left < (user_ssize_t)(rows * stride) ? left : (user_ssize_t)(rows * stride)), uio);
	}
	/*
	 * The slots go round in four frames: a copy that took as long as three may have a part of a newer frame in it, and is
	 * no picture. The next read has a whole one. (The bytes are asked for again: read() makes a success of EAGAIN once
	 * some have gone.)
	 */
	if (error == 0 && now_ns() - cam.ended_at > 3 * frame_least_ns()) {
		cam.overtaken++;
		uio_setresid(uio, asked);
		error = EAGAIN;
	}
	return error;
}

/* ---- what the device calls (bsd/kern/b2l_hakios_dev.h) ------------------------------------------------------------------------------------- */

/* ENODEV: no camera in this kernel, the test pattern is the device's */
int
b2l_camera_read(struct uio *uio)
{
	uint32_t rest = 0;
	int slot = -1, error = EIO;
	bool changed = false;

	if (!offered) {
		return ENODEV;
	}
	if (uio_resid(uio) < (user_ssize_t)sizeof(struct frame_header)) {
		return EINVAL;
	}
	if (now_ns() - made_at < START_AFTER_MS * NSEC_PER_MSEC) {
		(void)pause_us(COME_BACK_MS * 1000);
		return EAGAIN;
	}
	lck_mtx_lock(&camera_lock);
	if (cam.s != NULL && cam.given_as != wanted) {
		stop("another camera is asked for");
	}
	if (!halting) {
		error = cam.s != NULL ? 0 : start(wanted);
		if (error == 0 && cam.whole != whole_wanted) {
			error = mode_to(whole_wanted);
			changed = true;
		}
	}
	if (error != 0) {
		/* (EAGAIN: there is such a camera) */
		rest = error != EAGAIN ? 0 : changed || failures[wanted == B2L_CAM_WIDE ? rear : wanted] != 0 ? FAILED_REST_MS : COME_BACK_MS;
	} else {
		slot = frame_wait();
		if (slot < 0 && halting) {
			stop("the phone goes off");
			error = EIO;
		} else if (slot < 0) {
			const uint32_t which = cam.which;
			const bool whole = cam.whole;

			(void)sysmmu_fault("no frame in a second");
			explain("no frame in a second");
			stop("no frames come");
			if (whole) {
				whole_bad[which] = true;        /* (the sensor's other mode has done nothing wrong) */
				whole_wanted = false;
				error = EAGAIN;
			} else {
				error = failed(which);
			}
			rest = FAILED_REST_MS;
		} else {
			cam.read_at = now_ns();
			error = frame_give(uio, (uint32_t)slot);
			if (cam.sequence == 1 || cam.sequence == 30 || cam.sequence % 1800 == 0) {
				say("%s: frame %llu after %llu ms, slot %d (counted from %u); %u late, the link's errors %u (%08x), the DMA's %u\n", cam.s->name,
				    cam.sequence, (cam.ended_at - cam.started_at) / NSEC_PER_MSEC, slot, cam.slot_offset, cam.late, cam.link_errors,
				    cam.link_error_bits, cam.dma_errors);
				(void)sysmmu_fault("while it runs");
			}
			if (!cam.proven && now_ns() - cam.started_at > TRY_LASTS_NS) {
				/* the start did no harm; the mark is there again while it is switched off for the first time */
				cam.proven = true;
				failures[cam.which] = 0;
				gave[cam.which] = true;
				mark_end(cam.which, false);
			}
		}
	}
	lck_mtx_unlock(&camera_lock);
	if (rest != 0) {
		(void)pause_us(rest * 1000);            /* the reader is back at once; the supplies want to be off for a while */
	}
	return error;
}

int
b2l_camera_command(uint32_t command, uint32_t a, uint32_t b, uint32_t c)
{
	static uint32_t missed;
	int error = 0;

	if (!offered) {
		return ENODEV;
	}
	lck_mtx_lock(&camera_lock);
	switch (command) {
	case COMMAND_SENSOR:
		/* (one that there is not: the next read says so); b 1: every pixel of it, until it is asked for without */
		wanted = a;
		whole_wanted = b == 1;
		break;
	case COMMAND_EXPOSURE:
		error = cam.s == NULL ? ENXIO : expose(a, b, c) ? 0 : EIO;
		break;
	case COMMAND_FOCUS:
		error = cam.s == NULL || !cam.lens ? ENXIO : a > 1023 ? EINVAL : lens_go(a >> 1) ? 0 : EIO;
		steady_focus();
		break;
	case COMMAND_APERTURE:
		/* a: tenths; b, c: the lines and the gain that go with it, 0: as they are */
		error = cam.s == NULL || cam.iris.now == 0 ? ENXIO : b2l_cam_iris_place(a) == 0 ? EINVAL : a != cam.iris.now && !iris_go(a, b != 0) ? EIO :
		    b != 0 && !expose(b, c, 0) ? EIO : 0;
		break;
	case COMMAND_RATE:
		/* a: 60 frames a second, or 30 */
		error = a != 30 && a != 60 ? EINVAL : a == 60 && (fasts & (cam.s != NULL ? 1u << cam.which : ~0u)) == 0 ? ENOTSUP : rate_to(a == 60) ? 0 : EIO;
		break;
	default:
		error = ENOTSUP;        /* (COMMAND_KEEP is a debugging tool's) */
		break;
	}
	if (error == EIO && missed++ < 8) {
		say("%s: command %u (%u, %u, %u) did not reach it\n", cam.s->name, command, a, b, c);
	}
	lck_mtx_unlock(&camera_lock);
	return error;
}

/*
 * cameracaptured is who gives an app the camera, and who asks the owner first. The device is open to all (its test pattern
 * was nobody's secret); an app that came from outside iOS and goes to it directly would go round that question. Who cannot
 * be told, because its program was taken away under it, may be one, and is refused as well.
 */
int
b2l_camera_open(struct proc *p)
{
	static const char apps[] = "/private/var/containers/Bundle/";
	static uint32_t refused;
	char path[MAXPATHLEN];
	int bytes = sizeof(path), error;
	vnode_t vp;

	if (!offered) {
		return 0;
	}
	vp = proc_getexecutablevnode(p);
	error = vp == NULLVP ? ENOENT : vn_getpath(vp, path, &bytes);
	if (vp != NULLVP) {
		(void)vnode_put(vp);
	}
	if (error != 0 || strncmp(path, apps, sizeof(apps) - 1) == 0) {
		if (refused++ < 4 && error != 0) {
			say("a program whose place is not known (%d) opens the device: refused\n", error);
		} else if (refused <= 4) {
			say("an app goes to the device itself (%s): refused\n", path + sizeof(apps) - 1);
		}
		return EPERM;
	}
	return 0;
}

/* the last one that had the device open is gone, by itself or killed */
void
b2l_camera_close(void)
{
	if (!offered) {
		return;
	}
	lck_mtx_lock(&camera_lock);
	stop("closed");
	wanted = B2L_CAM_WIDE;
	whole_wanted = false;
	fast_wanted = false;
	lck_mtx_unlock(&camera_lock);
}

static void
unread(thread_call_param_t p0 __unused, thread_call_param_t p1 __unused)
{
	lck_mtx_lock(&camera_lock);
	if (cam.s != NULL) {
		if (now_ns() - cam.read_at > UNREAD_MS * NSEC_PER_MSEC) {
			stop("nobody reads it");
		} else {
			unread_later();
		}
	}
	lck_mtx_unlock(&camera_lock);
}

/* two minutes into the boot, unless a camera was started before: nothing but the two power chips' buses is used */
static void
sweep(thread_call_param_t p0 __unused, thread_call_param_t p1 __unused)
{
	uint8_t supply = 0;

	lck_mtx_lock(&camera_lock);
	/* (the S2MPB02 first: as in start(), its driver is who opened the clocks of the pins' banks) */
	if (!swept && cam.s == NULL && !halting && map_all() && b2l_s2mpb02_read(B2L_CAM_BUCK_CTRL, &supply) == 0) {
		supplies_rest();
	}
	lck_mtx_unlock(&camera_lock);
}

/*
 * iokit/Kernel/arm/B2LPower.cpp, as the phone goes off or restarts in good order: the two power chips would keep a sensor on
 * through it. Not after a panic: there the registers may be what brought the kernel down, and the next boot's look at the
 * supplies does it.
 */
void
b2l_camera_quiesce(void)
{
	halting = true;
	if (!offered) {
		return;
	}
	/*
	 * Who has the lock sees `halting' within a few milliseconds, woken if it sleeps, and switches its camera off itself
	 * (start(), b2l_camera_read()). One that never lets go does not keep the phone from going off.
	 */
	for (unsigned ms = 0; ms < LOCK_WAIT_MS; ms++) {
		if (lck_mtx_try_lock(&camera_lock)) {
			stop("the phone goes off");
			lck_mtx_unlock(&camera_lock);
			return;
		}
		thread_wakeup((event_t)&cam);
		delay(1000);
	}
	say("in use to the end: not known to be off\n");
}

/* once, as the devices are made; no hardware is touched */
void
b2l_camera_init(void)
{
	const uint32_t length = b2l_cam_slot_image.length;
	uint32_t on = 1, focus = 1, iris = 1, steady = 1, whole = 1, fast = 1;
	uint64_t at = 0;
	uint8_t digest[32];

	PE_parse_boot_argn("b2l_camera", &on, sizeof(on));
	lenses = LENSES_USUAL;
	PE_parse_boot_argn("b2l_camera_lenses", &lenses, sizeof(lenses));
	rear = B2L_CAM_WIDE;
	PE_parse_boot_argn("b2l_camera_rear", &rear, sizeof(rear));
	rear = rear == B2L_CAM_NONE || rear >= B2L_CAM_COUNT ? B2L_CAM_WIDE : rear;
	lenses = (lenses & ((1u << B2L_CAM_COUNT) - 2)) | 1u << rear;
	PE_parse_boot_argn("b2l_camera_focus", &focus, sizeof(focus));
	PE_parse_boot_argn("b2l_camera_bayer", &bayer, sizeof(bayer));
	bayer &= 3;
	PE_parse_boot_argn("b2l_camera_black", &black, sizeof(black));
	black = black > 256 ? B2L_CAM_BLACK : black;
	focus_wanted = focus != 0;
	PE_parse_boot_argn("b2l_camera_iris", &iris, sizeof(iris));
	iris_wanted = iris != 0;
	PE_parse_boot_argn("b2l_camera_steady", &steady, sizeof(steady));
	steady_wanted = steady != 0;
	made_at = now_ns();
	if (on == 0 || length == 0) {
		say("%s: /dev/hakios-camera gives the test pattern\n", on == 0 ? "b2l_camera=0" :
		    "no register tables in this image (scripts/attach-camera-tables.py puts them there)");
		return;
	}
	if (length > B2L_CAM_SLOT_CAP) {
		say("the image's register tables are longer than their place\n");
		return;
	}
	b2l_sha256((const void *)(uintptr_t)b2l_cam_slot_image.data, length, digest);
	for (unsigned i = 0; i < sizeof(digest); i++) {
		if (digest[i] != b2l_cam_slot_image.sha256[i]) {
			say("the image's register tables are not whole: the test pattern\n");
			return;
		}
	}
	PE_parse_boot_argn("b2l_camera_whole", &whole, sizeof(whole));
	for (uint32_t i = 1; whole != 0 && i < B2L_CAM_COUNT; i++) {
		uint32_t words = 0;
		const volatile uint32_t *table = b2l_cam_table(b2l_cam_slot_image.data, length, b2l_cam_slot_image.tables, i, B2L_CAM_TABLE_WHOLE, &words);

		if (table != NULL && b2l_cam_whole_of(&whole_sensor, i) && b2l_cam_mode_ok(&whole_sensor, table, words)) {
			wholes |= 1u << i;
		}
	}
	PE_parse_boot_argn("b2l_camera_fast", &fast, sizeof(fast));
	for (uint32_t i = 1; fast != 0 && i < B2L_CAM_COUNT; i++) {
		fasts |= b2l_cam_fast_of(&fast_sensor, i) ? 1u << i : 0;
	}
	b2l_sha256(version, strlen(version), kernel_digest);
	unread_call = thread_call_allocate(unread, NULL);
	sweep_call = thread_call_allocate(sweep, NULL);
	offered = unread_call != NULL && sweep_call != NULL;
	say("%u register tables, %u bytes; sensors offered %#x, with every pixel %#x, at 60 a second %#x, the back camera's is %u; nothing is powered before a program reads the device\n",
	    b2l_cam_slot_image.tables, length, lenses, wholes, fasts & lenses, rear);
	if (offered && iris == 1 && (lenses & 1u << B2L_CAM_WIDE) != 0 && (iris_call = thread_call_allocate(iris_test, NULL)) != NULL) {
		clock_interval_to_deadline(IRIS_TEST_AFTER_MS, NSEC_PER_MSEC, &at);
		thread_call_enter_delayed(iris_call, at);
	}
	if (offered) {
		clock_interval_to_deadline(SWEEP_AFTER_MS, NSEC_PER_MSEC, &at);
		thread_call_enter_delayed(sweep_call, at);
	}
}
#endif

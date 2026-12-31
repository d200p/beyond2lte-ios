/* SPDX-License-Identifier: APSL-2.0
 * S10 port, round 144: what is known of the Galaxy S10's four cameras, as plain C (b2l_camera.c does the rest).
 *
 * From malthiscode/ios-b1lte (branch ios-27 at 8063f4d), drivers/camera/B2LCamSensor.h, B2LCamStream.h and
 * B2LCamFocus.h, under the Apple Public Source License 2.0 by that tree's NOTICE. MODIFIED on 23 December 2026: C
 * rather than C++, one table for the four sensors, the front camera added, the frame's exposure told late as the sensor
 * applies it. The numbers are facts of the hardware, as Samsung's kernel for this phone and the phone's own device tree
 * give them; no code and no register table of theirs is here.
 *
 * What was SEEN on this phone's model, by that project: the wide camera's whole way (power, tables, link, DMA, frames,
 * exposure, lens). Of the telephoto and the ultra-wide only that they answer with their identities. The front camera has
 * been powered by nobody but Samsung. What is not seen says so below ("not seen").
 *
 * No kernel names in this file: tests/test_camera_model.py runs it on the computer.
 */
#ifndef B2L_CAM_MODEL_H
#define B2L_CAM_MODEL_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "b2l_cam_slot.h"

/* the cameras, by the numbers /dev/hakios-camera's frames carry (userspace/camera27/hakios.camera.h) */
enum { B2L_CAM_NONE, B2L_CAM_WIDE, B2L_CAM_FRONT, B2L_CAM_ULTRA, B2L_CAM_TELE, B2L_CAM_COUNT };

/* ---- the supplies -------------------------------------------------------------------------------------------------- */

/*
 * Two small power chips: the S2MPB03 (0x56, the wide camera's; a bus of its own) and the S2MPB02 (0x59, the others' and
 * the flash LED's: iokit/Kernel/arm/B2LTorch.cpp has its bus). An LDO's register: bit 7 on, the rest the voltage. The
 * values are the only ones ever written, each the voltage the phone's device tree gives that rail.
 */
enum {
	B2L_CAM_RAIL_CORE, B2L_CAM_RAIL_LINK, B2L_CAM_RAIL_IO, B2L_CAM_RAIL_KEEP, B2L_CAM_RAIL_ANALOG24, B2L_CAM_RAIL_ANALOG28,
	B2L_CAM_RAIL_TELE_CORE, B2L_CAM_RAIL_ULTRA_CORE, B2L_CAM_RAIL_FRONT_CORE, B2L_CAM_RAIL_FRONT_IO, B2L_CAM_RAIL_TELE_IO,
	B2L_CAM_RAIL_ULTRA_IO, B2L_CAM_RAIL_TELE_ANALOG, B2L_CAM_RAIL_TELE_LENS, B2L_CAM_RAIL_FRONT_ANALOG, B2L_CAM_RAIL_WIDE_LENS,
	B2L_CAM_RAIL_ULTRA_ANALOG, B2L_CAM_RAIL_FRONT_LENS, B2L_CAM_RAIL_IRIS_MOTOR, B2L_CAM_RAIL_IRIS_CORE, B2L_CAM_RAILS,
	B2L_CAM_RAIL_BUCK = B2L_CAM_RAILS       /* BUCK2, what the S2MPB02's 1.05 V LDOs are made from */
};
struct b2l_cam_rail {
	uint8_t chip;           /* 0: S2MPB03; 1: S2MPB02 */
	uint8_t reg, value;
};
static const struct b2l_cam_rail b2l_cam_rails[B2L_CAM_RAILS] = {
	[B2L_CAM_RAIL_CORE]         = { 0, 0x03, 0x9c },        /* LDO1  1.05 V */
	[B2L_CAM_RAIL_LINK]         = { 0, 0x04, 0xa0 },        /* LDO2  1.1 V */
	[B2L_CAM_RAIL_IO]           = { 0, 0x05, 0xac },        /* LDO3  1.8 V: the rear sensors' buses too */
	[B2L_CAM_RAIL_KEEP]         = { 0, 0x06, 0x9a },        /* LDO4  1.025 V */
	[B2L_CAM_RAIL_ANALOG24]     = { 0, 0x07, 0x98 },        /* LDO5  2.4 V */
	[B2L_CAM_RAIL_ANALOG28]     = { 0, 0x08, 0xa8 },        /* LDO6  2.8 V */
	[B2L_CAM_RAIL_TELE_CORE]    = { 1, 0x20, 0xa4 },        /* LDO3  1.05 V */
	[B2L_CAM_RAIL_ULTRA_CORE]   = { 1, 0x21, 0xa4 },        /* LDO4  1.05 V */
	[B2L_CAM_RAIL_FRONT_CORE]   = { 1, 0x22, 0xa4 },        /* LDO5  1.05 V */
	[B2L_CAM_RAIL_FRONT_IO]     = { 1, 0x23, 0xb0 },        /* LDO6  1.8 V */
	[B2L_CAM_RAIL_TELE_IO]      = { 1, 0x24, 0xb0 },        /* LDO7  1.8 V */
	[B2L_CAM_RAIL_ULTRA_IO]     = { 1, 0x25, 0xb0 },        /* LDO8  1.8 V */
	[B2L_CAM_RAIL_TELE_ANALOG]  = { 1, 0x28, 0xd8 },        /* LDO11 2.8 V */
	[B2L_CAM_RAIL_TELE_LENS]    = { 1, 0x29, 0xd8 },        /* LDO12 2.8 V */
	[B2L_CAM_RAIL_FRONT_ANALOG] = { 1, 0x2a, 0xde },        /* LDO13 2.95 V */
	[B2L_CAM_RAIL_WIDE_LENS]    = { 1, 0x2b, 0xec },        /* LDO14 3.3 V */
	[B2L_CAM_RAIL_ULTRA_ANALOG] = { 1, 0x2c, 0xd8 },        /* LDO15 2.8 V */
	[B2L_CAM_RAIL_FRONT_LENS]   = { 1, 0x2d, 0xd8 },        /* LDO16 2.8 V */
	[B2L_CAM_RAIL_IRIS_MOTOR]   = { 0, 0x09, 0xa8 },        /* LDO7  2.8 V */
	[B2L_CAM_RAIL_IRIS_CORE]    = { 1, 0x27, 0xb0 },        /* LDO10 1.8 V */
};
#define B2L_CAM_RAIL_ON         0x80u
#define B2L_CAM_RAIL_VOLTS(chip) ((chip) != 0 ? 0x7fu : 0x3fu)
#define B2L_CAM_RAIL_US(chip)   ((chip) != 0 ? 180u : 150u)     /* until it stands */
#define B2L_CAM_BUCK_CTRL       0x0du           /* BUCK2: both of bits 7 and 6 on */
#define B2L_CAM_BUCK_ON         0xc0u
#define B2L_CAM_BUCK_VOLTS      0x0eu
#define B2L_CAM_BUCK_VALUE      0x90u           /* 1.3 V */
#define B2L_CAM_BUCK_US         100u

/* the chip, the register and the value a supply is switched on with, and which of its bits mean "on" */
static inline struct b2l_cam_rail
b2l_cam_rail_of(unsigned rail, uint8_t *on)
{
	*on = rail == B2L_CAM_RAIL_BUCK ? B2L_CAM_BUCK_ON : B2L_CAM_RAIL_ON;
	return rail == B2L_CAM_RAIL_BUCK ? (struct b2l_cam_rail){ 1, B2L_CAM_BUCK_CTRL, 0 } : b2l_cam_rails[rail];
}

/*
 * What a supply was found as. The device tree gives every one of these to the cameras alone and lets none be on by itself,
 * and only this driver uses them here: on at its one voltage means that a camera of ours was cut off, by a restart, before
 * its supplies were. At another voltage it is nobody's we know. HALF is BUCK2 with one of its two bits: Samsung's driver
 * takes it for on and ios-b1lte's for off; it is switched off whole before it is told its voltage.
 */
enum { B2L_CAM_FOUND_OFF, B2L_CAM_FOUND_HALF, B2L_CAM_FOUND_ON, B2L_CAM_FOUND_OTHER };
static inline unsigned
b2l_cam_rail_found(unsigned rail, uint8_t now, uint8_t buck_volts)
{
	uint8_t on = 0;
	const struct b2l_cam_rail r = b2l_cam_rail_of(rail, &on);

	if ((now & on) != on) {
		return (now & on) != 0 ? B2L_CAM_FOUND_HALF : B2L_CAM_FOUND_OFF;
	}
	return (rail == B2L_CAM_RAIL_BUCK ? buck_volts == B2L_CAM_BUCK_VALUE :
	       ((now ^ r.value) & B2L_CAM_RAIL_VOLTS(r.chip)) == 0) ? B2L_CAM_FOUND_ON : B2L_CAM_FOUND_OTHER;
}

/*
 * What Samsung's kernel keeps on from its start to its end, and nobody did under iOS (iokit/Kernel/arm/b2l_s2mpb02_model.h
 * tells what boots 151 and 152 showed): the S2MPB02's BUCK1 at 1.3 V, from which the other chip's outputs of 1.0 to 1.1 V
 * are taken to come, the wide camera's cores and its link among them; and the buck-boost, at the voltage it has. Before a
 * camera is started they are put on as they are under Android, and they stay on.
 */
struct b2l_cam_base {
	const char *name;
	uint8_t ctrl, volts;            /* registers of the S2MPB02; on: B2L_CAM_BUCK_ON */
	uint8_t want;                   /* the voltage told; 0: left as it is, */
	uint8_t most;                   /* and not switched on above this */
};
#define B2L_CAM_BASES           2u
static const struct b2l_cam_base b2l_cam_bases[B2L_CAM_BASES] = {
	{ "BUCK1", 0x0b, 0x0c, B2L_CAM_BUCK_VALUE, B2L_CAM_BUCK_VALUE },
	{ "the buck-boost", 0x0f, 0x10, 0, 0x70 },
};
#define B2L_CAM_BASE_US         250u            /* until it stands */

/* ---- one step of a power-up or a power-down ------------------------------------------------------------------------- */

enum { B2L_CAM_STEP_RAIL, B2L_CAM_STEP_RESET, B2L_CAM_STEP_SELECT, B2L_CAM_STEP_CLOCK };
struct b2l_cam_step {
	uint8_t kind;
	uint8_t which;          /* the rail; or the level: reset, select; or the sensor's clock on or off */
	uint16_t us;            /* waited after it */
};
#define B2L_CAM_S_RAIL(r, t)    { B2L_CAM_STEP_RAIL, B2L_CAM_RAIL_ ## r, (t) }
#define B2L_CAM_S_RESET(v, t)   { B2L_CAM_STEP_RESET, (v), (t) }
#define B2L_CAM_S_SELECT(v, t)  { B2L_CAM_STEP_SELECT, (v), (t) }       /* gpg4-3: which of telephoto (1) and front (0) has the third link */
#define B2L_CAM_S_CLOCK(v, t)   { B2L_CAM_STEP_CLOCK, (v), (t) }
#define B2L_CAM_STEPS_MOST      12

/* a register of the sensor's own, or (bytes 0) a wait of `value` milliseconds */
struct b2l_cam_write {
	uint16_t reg, value;
	uint8_t bytes;
};
#define B2L_CAM_WRITES_MOST     6
#define B2L_CAM_QUIET_MOST      8

struct b2l_cam_sensor {
	const char *name;
	uint16_t id;                    /* register 0x0000 */
	uint8_t address;                /* 7 bits */
	uint8_t bus_block;              /* 0: PERIC0's pins; 1: PERIC1's */
	uint8_t bus_bank, scl, sda;
	uint8_t reset_block, reset_bank, reset_pin;
	uint8_t clock;                  /* CIS_CLKn, out on gpc1-(4 + n) */
	uint8_t link;                   /* CSISn, and with it write DMA n */
	uint16_t mbps, settle;          /* a lane's data rate, and the PHY's settle count for it */
	uint16_t width, height;
	uint16_t vc1_width, vc1_height; /* the focus pixels beside the picture (not stored); 0: none */
	uint8_t vc1_pixels;             /* the link's pixel mode for them */
	uint16_t frame_lines;           /* the shortest frame used: 30 a second */
	uint16_t margin, lines_least;
	uint16_t lines_step;            /* round 171: an exposure is so many lines at a time (Samsung's cis driver); 0: any */
	uint32_t line_ns;
	uint16_t gain_most;             /* analog, 0x20 is 1x; 0: the sensor says (register 0x0086) */
	uint8_t lens_address;           /* AK7374; 0: none */
	uint8_t lens_bank, lens_scl, lens_sda;  /* on PERIC1's pins */
	uint16_t lens_rom;              /* where its maker's measurement is in the module's memory, beside the motor on its bus; 0: none */
	/* round 158: where its maker wrote down how this very module sees white, in the same memory: 7 bits of address, the pins it is on */
	uint8_t white_address, white_bank, white_scl, white_sda;
	uint16_t white_rom, master_rom;         /* round 171: and the same of the module its maker's tables were made with */
	bool seen;                      /* frames of it were seen on this phone's model */
	struct b2l_cam_step on[B2L_CAM_STEPS_MOST], off[B2L_CAM_STEPS_MOST];
	uint8_t on_steps, off_steps;
	/* lists that end with register 0 or with their last place: before the mode's table, after it, the stream on, the stream off */
	struct b2l_cam_write before_mode[B2L_CAM_WRITES_MOST], after_mode[B2L_CAM_WRITES_MOST], stream_on[B2L_CAM_WRITES_MOST],
	    stream_off[B2L_CAM_WRITES_MOST];
};

#define B2L_CAM_GPC0    0x60u
#define B2L_CAM_GPC1    0x80u
#define B2L_CAM_GPP4    0x00u
#define B2L_CAM_GPP5    0x20u
#define B2L_CAM_GPG0    0x80u           /* PERIC0; shared: the hub's standby and the Wi-Fi chip's power */
#define B2L_CAM_GPG2    0xc0u           /* PERIC0; shared: the torch */
#define B2L_CAM_GPG3    0xc0u           /* PERIC1; shared: the flash */
#define B2L_CAM_GPG4    0xe0u           /* PERIC0; shared: the hub's two lines */
#define B2L_CAM_SELECT_PIN 3u

static const struct b2l_cam_sensor b2l_cam_sensors[B2L_CAM_COUNT] = {
	[B2L_CAM_WIDE] = {
		.name = "wide S5K2L4", .id = 0x20c4, .address = 0x10, .bus_block = 1, .bus_bank = B2L_CAM_GPC0, .scl = 0, .sda = 1,
		.reset_block = 0, .reset_bank = B2L_CAM_GPG2, .reset_pin = 6, .clock = 0, .link = 0, .mbps = 1352, .settle = 67,
		.width = 2016, .height = 1512, .vc1_width = 2016, .vc1_height = 378, .vc1_pixels = 2,
		.frame_lines = 0x62c0, .margin = 0x30, .lines_least = 0x10, .lines_step = 2, .line_ns = 1318, .gain_most = 0x200,
		.lens_address = 0x0c, .lens_bank = B2L_CAM_GPC0, .lens_scl = 6, .lens_sda = 7, .lens_rom = 0x7424, .seen = true,
		.white_address = 0x50, .white_bank = B2L_CAM_GPC0, .white_scl = 6, .white_sda = 7, .white_rom = 0x7474, .master_rom = 0x7450,
		.on = { B2L_CAM_S_RESET(0, 0), B2L_CAM_S_RAIL(KEEP, 1), B2L_CAM_S_RAIL(ANALOG28, 0), B2L_CAM_S_RAIL(ANALOG24, 1),
		    B2L_CAM_S_RAIL(CORE, 1), B2L_CAM_S_RAIL(WIDE_LENS, 1), B2L_CAM_S_RAIL(IO, 1), B2L_CAM_S_RAIL(LINK, 1000),
		    B2L_CAM_S_CLOCK(1, 1500), B2L_CAM_S_RESET(1, 23000) }, .on_steps = 10,     /* (3 ms, and Samsung's 20 for the stabilizer beside it) */
		.off = { B2L_CAM_S_RAIL(WIDE_LENS, 10), B2L_CAM_S_RAIL(LINK, 1), B2L_CAM_S_RAIL(CORE, 10), B2L_CAM_S_RAIL(ANALOG28, 0),
		    B2L_CAM_S_RAIL(ANALOG24, 0), B2L_CAM_S_CLOCK(0, 0), B2L_CAM_S_RESET(0, 10), B2L_CAM_S_RAIL(KEEP, 100),
		    B2L_CAM_S_RAIL(IO, 10) }, .off_steps = 9,
		.before_mode = { { 0x602a, 0x1090, 2 }, { 0x6f12, 0, 2 }, { 0x6f12, 0, 2 } },
		.stream_on = { { 0x0104, 1, 1 }, { 0x0100, 0x0103, 2 }, { 0x0104, 0, 1 } },
		.stream_off = { { 0x0100, 0, 1 } },
	},
	[B2L_CAM_FRONT] = {     /* not seen: every number is Samsung's driver's and the device tree's, the identity a Linux driver's for the same chip */
		.name = "front S5K3J1", .id = 0x30a1, .address = 0x10, .bus_block = 1, .bus_bank = B2L_CAM_GPC0, .scl = 4, .sda = 5,
		.reset_block = 0, .reset_bank = B2L_CAM_GPG2, .reset_pin = 5, .clock = 1, .link = 2, .mbps = 1807, .settle = 9,
		.width = 1824, .height = 1368, .vc1_pixels = 1,
		.frame_lines = 0x05a3, .margin = 4, .lines_least = 2, .line_ns = 23088, .gain_most = 0,
		.lens_address = 0x0c, .lens_bank = B2L_CAM_GPP5, .lens_scl = 2, .lens_sda = 3, .seen = false,
		.white_address = 0x51, .white_bank = B2L_CAM_GPP5, .white_scl = 2, .white_sda = 3, .white_rom = 0x1a4c, .master_rom = 0x1a40,
		.on = { B2L_CAM_S_RESET(0, 0), B2L_CAM_S_RAIL(BUCK, 0), B2L_CAM_S_SELECT(0, 2000), B2L_CAM_S_RAIL(FRONT_LENS, 0),
		    B2L_CAM_S_RAIL(FRONT_ANALOG, 0), B2L_CAM_S_RAIL(FRONT_IO, 0), B2L_CAM_S_RAIL(FRONT_CORE, 1000), B2L_CAM_S_RESET(1, 0),
		    B2L_CAM_S_CLOCK(1, 9000) }, .on_steps = 9,
		.off = { B2L_CAM_S_SELECT(0, 9), B2L_CAM_S_CLOCK(0, 1), B2L_CAM_S_RESET(0, 0), B2L_CAM_S_RAIL(FRONT_LENS, 0),
		    B2L_CAM_S_RAIL(FRONT_CORE, 0), B2L_CAM_S_RAIL(FRONT_ANALOG, 0), B2L_CAM_S_RAIL(FRONT_IO, 0), B2L_CAM_S_RAIL(BUCK, 0) },
		.off_steps = 8,
		.stream_on = { { 0x0104, 0, 1 }, { 0x0001, 8, 0 }, { 0x0a70, 1, 2 }, { 0x0a72, 0x0100, 2 }, { 0x0100, 1, 1 }, { 0x021e, 0, 1 } },
		.stream_off = { { 0x0100, 0, 1 } },
	},
	[B2L_CAM_ULTRA] = {     /* its identity seen, its frames not */
		.name = "ultra-wide S5K3P9", .id = 0x3109, .address = 0x2d, .bus_block = 1, .bus_bank = B2L_CAM_GPC0, .scl = 2, .sda = 3,
		.reset_block = 0, .reset_bank = B2L_CAM_GPG0, .reset_pin = 3, .clock = 3, .link = 1, .mbps = 2054, .settle = 10,
		.width = 2304, .height = 1728, .vc1_pixels = 1,
		.frame_lines = 2 * 0x0728, .margin = 8, .lines_least = 7, .line_ns = 9092, .gain_most = 0x200, .seen = false,
		.white_address = 0x51, .white_bank = B2L_CAM_GPC0, .white_scl = 2, .white_sda = 3, .white_rom = 0x2224, .master_rom = 0x2200,
		.on = { B2L_CAM_S_RAIL(BUCK, 0), B2L_CAM_S_RESET(0, 0), B2L_CAM_S_RAIL(ULTRA_ANALOG, 0), B2L_CAM_S_RAIL(ULTRA_CORE, 0),
		    B2L_CAM_S_RAIL(ULTRA_IO, 10), B2L_CAM_S_RESET(1, 0), B2L_CAM_S_CLOCK(1, 1100) }, .on_steps = 7,
		.off = { B2L_CAM_S_RESET(0, 0), B2L_CAM_S_RAIL(ULTRA_IO, 0), B2L_CAM_S_RAIL(ULTRA_CORE, 0), B2L_CAM_S_RAIL(ULTRA_ANALOG, 0),
		    B2L_CAM_S_CLOCK(0, 0), B2L_CAM_S_RAIL(BUCK, 0) }, .off_steps = 6,
		.stream_on = { { 0xfcfc, 0x4000, 2 }, { 0x0100, 0x0100, 2 } },
		.stream_off = { { 0xfcfc, 0x4000, 2 }, { 0x0100, 0, 2 } },
	},
	[B2L_CAM_TELE] = {      /* its identity seen, its frames not */
		.name = "telephoto S5K3M3", .id = 0x30d3, .address = 0x2d, .bus_block = 1, .bus_bank = B2L_CAM_GPP4, .scl = 6, .sda = 7,
		.reset_block = 1, .reset_bank = B2L_CAM_GPG3, .reset_pin = 0, .clock = 0, .link = 2, .mbps = 1196, .settle = 59,
		.width = 2016, .height = 1512, .vc1_width = 128, .vc1_height = 736, .vc1_pixels = 1,
		.frame_lines = 0x0667, .margin = 0x1c, .lines_least = 7, .line_ns = 20308, .gain_most = 0,
		.lens_address = 0x0f, .lens_bank = B2L_CAM_GPC0, .lens_scl = 6, .lens_sda = 7, .lens_rom = 0xae34, .seen = false,
		.white_address = 0x50, .white_bank = B2L_CAM_GPC0, .white_scl = 6, .white_sda = 7, .white_rom = 0xae84, .master_rom = 0xae60,
		.on = { B2L_CAM_S_RESET(0, 0), B2L_CAM_S_RAIL(BUCK, 0), B2L_CAM_S_SELECT(1, 2000), B2L_CAM_S_RAIL(TELE_ANALOG, 0),
		    B2L_CAM_S_RAIL(TELE_CORE, 0), B2L_CAM_S_RAIL(TELE_LENS, 2000), B2L_CAM_S_RAIL(IO, 100), B2L_CAM_S_RAIL(TELE_IO, 100),
		    B2L_CAM_S_CLOCK(1, 10), B2L_CAM_S_RESET(1, 8000) }, .on_steps = 10,
		.off = { B2L_CAM_S_SELECT(0, 9), B2L_CAM_S_RESET(0, 0), B2L_CAM_S_RAIL(TELE_LENS, 9), B2L_CAM_S_RAIL(IO, 0),
		    B2L_CAM_S_RAIL(TELE_IO, 0), B2L_CAM_S_RAIL(TELE_ANALOG, 0), B2L_CAM_S_RAIL(TELE_CORE, 0), B2L_CAM_S_CLOCK(0, 0),
		    B2L_CAM_S_RAIL(BUCK, 0) }, .off_steps = 9,
		.after_mode = { { 0x30da, 0x0016, 2 }, { 0x30dc, 0x0016, 2 } },
		.stream_on = { { 0x0100, 0x0100, 2 } },
		.stream_off = { { 0x0100, 0, 2 } },
	},
};

#define B2L_CAM_FRAME_NS(s, lines)      ((uint64_t)(lines) * (s)->line_ns)

/*
 * Every pixel (round 153). The modes above make one pixel of four, thirty times a second, which is what the viewfinder needs;
 * a photograph is read with all of them, for as long as it takes. Size, rate and timing are Samsung's for these modes at 30
 * frames a second (its driver's tables of clocks, the device tree's list of modes); the settle count of a rate is the one the
 * other mode at that rate has. All else about a sensor is as above.
 */
struct b2l_cam_whole {
	const char *name;
	uint16_t mbps, settle, width, height, vc1_width, vc1_height, frame_lines;
	uint32_t line_ns;
	/* from this revision of the sensor on (register 0x0002), each line read twice for less noise, as Samsung has it in this mode */
	uint16_t quiet_from;
	struct b2l_cam_write quiet[B2L_CAM_QUIET_MOST];
	struct b2l_cam_write back[2];           /* what the other mode's table takes for granted */
	/*
	 * Round 155: the wide sensor's table for this mode turns on its two exposures at once, some of the pixels with a short one in a
	 * zigzag, for a picture with bright lights (0x021e; the other mode's table turns it off). They are never told a time of their own
	 * here. Samsung's driver writes 0 with every exposure when it does not want them, and so does expose().
	 */
	struct b2l_cam_write alike;
};
static const struct b2l_cam_whole b2l_cam_wholes[B2L_CAM_COUNT] = {
	[B2L_CAM_WIDE] = { "wide S5K2L4, every pixel", 2054, 10, 4032, 3024, 4032, 756, 0x3160, 2636, .quiet_from = 0xa002,
		.quiet = { { 0x0104, 0x0101, 2 }, { 0x6028, 0x2000, 2 }, { 0x602a, 0xff22, 2 }, { 0x6f12, 1, 2 }, { 0x3012, 0x0201, 2 },
		    { 0x0a7a, 0, 2 }, { 0x0a7c, 0x00d0, 2 }, { 0x0104, 1, 2 } },
		.back = { { 0x3012, 0x0101, 2 } }, .alike = { 0x021e, 0, 2 } },
	[B2L_CAM_FRONT] = { "front S5K3J1, every pixel", 1807, 9, 3648, 2736, 0, 0, 0x0b45, 11554 },
	[B2L_CAM_ULTRA] = { "ultra-wide S5K3P9, every pixel", 2054, 10, 4608, 3456, 0, 0, 0x0e52, 9092 },
	[B2L_CAM_TELE] = { "telephoto S5K3M3, every pixel", 1196, 59, 4032, 3024, 128, 736, 0x0d48, 9796 },
};

/* the sensor as it is with every pixel read; false: it has no such mode here */
static inline bool
b2l_cam_whole_of(struct b2l_cam_sensor *to, uint32_t which)
{
	const struct b2l_cam_whole *w = &b2l_cam_wholes[which < B2L_CAM_COUNT ? which : 0];

	if (w->width == 0) {
		return false;
	}
	*to = b2l_cam_sensors[which];
	to->name = w->name;
	to->mbps = w->mbps;
	to->settle = w->settle;
	to->width = w->width;
	to->height = w->height;
	to->vc1_width = w->vc1_width;
	to->vc1_height = w->vc1_height;
	to->frame_lines = w->frame_lines;
	to->line_ns = w->line_ns;
	to->lines_step = w->quiet_from != 0 ? 4 : to->lines_step;       /* (its lines are read twice: 4 at a time, 32 at least) */
	to->lines_least = w->quiet_from != 0 && to->lines_least < 0x20 ? 0x20 : to->lines_least;
	return true;
}

/*
 * Round 177: sixty frames a second in the viewfinder's mode, for films. No other table is needed: a frame is only made shorter, by the lines in which
 * nothing is read. The ultra-wide's table says 0x0728 lines itself, which is 60 a second (all others here run it at half of that). The wide sensor
 * counts four lines for each row it gives in the modes that join its pixels (Samsung's mode of 240 a second has 5112 lines for 1134 rows): 1512 rows
 * are read in a quarter of its frame of 25280, and half of that frame is still twice what it needs. The rows come no faster than they did: the link's
 * rate, the clocks and the supplies are the same. The other two sensors read for the whole of their thirtieth of a second.
 */
static inline bool
b2l_cam_fast_of(struct b2l_cam_sensor *to, uint32_t which)
{
	static const uint16_t lines[B2L_CAM_COUNT] = { [B2L_CAM_WIDE] = 0x3160, [B2L_CAM_ULTRA] = 0x0728 };

	if (which >= B2L_CAM_COUNT || lines[which] == 0) {
		return false;
	}
	*to = b2l_cam_sensors[which];
	to->frame_lines = lines[which];
	return true;
}

/* so many lines of one mode in the other's, the same time */
static inline uint32_t
b2l_cam_lines_as(uint32_t lines, const struct b2l_cam_sensor *from, const struct b2l_cam_sensor *to)
{
	return (uint32_t)(((uint64_t)lines * from->line_ns + to->line_ns / 2) / to->line_ns);
}

/* ---- the links: a CSIS block, its D-PHY --------------------------------------------------------------------------- */

#define B2L_CAM_LINKS   3u
struct b2l_cam_link {
	uint32_t phy;           /* from 0x19160000 */
	uint16_t isolation;     /* the PMU's register that joins the PHY to the rest; bit 0 */
	uint8_t reset_bit;      /* in the domain's SYSREG, +0x500 */
	bool combo;             /* the PHY whose first three lanes are of the kind that also does C-PHY */
};
static const struct b2l_cam_link b2l_cam_links[B2L_CAM_LINKS] = {
	{ 0x0b00, 0x70c, 0, true },     /* seen */
	{ 0x2b00, 0x730, 2, false },
	{ 0x2300, 0x730, 1, true },
};

/* The PHY's setting for four lanes, a register at a time (the bits in `mask`), in the order they are written. Seen at 1352 Mb/s. */
static inline void
b2l_cam_phy(const struct b2l_cam_link *link, uint32_t mbps, uint32_t settle, void (*put)(void *ctx, uint32_t reg, uint32_t mask, uint32_t value),
    void *ctx)
{
	const bool fast = mbps >= 1500;
	const uint32_t skew = !fast ? 0 : mbps < 2000 ? 3 : mbps < 3000 ? 2 : 1;
	const uint32_t bytes = ((3 - 1) * mbps) >> 2, count = (bytes + 25) / 26, divide = count < 5 ? 5 - count : 0;

	put(ctx, 0x000, ~0u, 0x1);
	put(ctx, 0x004, ~0u, 0x1450);
	put(ctx, 0x008, ~0u, 0x4);
	put(ctx, 0x00c, ~0u, 0x9000);
	put(ctx, 0x010, ~0u, 0x5 | divide << 8);
	put(ctx, 0x014, ~0u, 0x600);
	put(ctx, 0x030, ~0u, 0x301);
	for (uint32_t lane = 0; lane < 4; lane++) {
		const uint32_t at = 0x100 * (lane + 1);

		put(ctx, at + 0x00, ~0u, 0x1);
		put(ctx, at + 0x04, ~0u, 0x1450);
		put(ctx, at + 0x08, ~0u, 0x4);
		put(ctx, at + 0x0c, ~0u, 0x9000);
		put(ctx, at + 0x10, ~0u, 0x5 | skew << 8);
		put(ctx, at + 0x14, ~0u, 0x600);
		if (link->combo && lane < 3) {
			put(ctx, at + 0x24, ~0u, 0x40);
		}
		put(ctx, at + 0x30, 0x1ff, (settle & 0xff) | (fast ? 0 : 1u << 8));
		put(ctx, at + 0x34, ~0u, 0x3);
		put(ctx, at + 0x40, 0x1, fast ? 1 : 0);
		put(ctx, at + 0x50, ~0u, 0x81a);
	}
}

/* ---- the register tables --------------------------------------------------------------------------------------------- */

#define B2L_CAM_BURST_AT        0xf0000001u     /* what follows goes to this register, two bytes at a time, in one message */
#define B2L_CAM_BURST_DATA      0xf0000002u
#define B2L_CAM_PAUSE           0xf0000003u     /* microseconds */
#define B2L_CAM_PAUSE_MOST      100000u

enum { B2L_CAM_OP_END, B2L_CAM_OP_WRITE, B2L_CAM_OP_BURST, B2L_CAM_OP_PAUSE, B2L_CAM_OP_WRONG };
struct b2l_cam_op {
	uint8_t kind, bytes;
	uint16_t reg;
	uint32_t value;                 /* or the microseconds */
	const volatile uint32_t *data;  /* a burst's entries: data[3 * i + 1] is a word of it */
	uint32_t count;
};

/* the entry at *at (in words), and *at moved past it (a burst: past all of its data) */
static inline struct b2l_cam_op
b2l_cam_table_next(const volatile uint32_t *table, uint32_t words, uint32_t *at)
{
	struct b2l_cam_op op = { B2L_CAM_OP_END, 0, 0, 0, NULL, 0 };

	if (*at + 3 > words) {
		op.kind = *at == words ? B2L_CAM_OP_END : B2L_CAM_OP_WRONG;
		return op;
	}
	const uint32_t reg = table[*at], value = table[*at + 1], bytes = table[*at + 2];

	*at += 3;
	op.kind = B2L_CAM_OP_WRONG;
	op.value = value;
	if (reg <= 0xffff && ((bytes == 2 && value <= 0xffff) || (bytes == 1 && value <= 0xff))) {
		op.kind = B2L_CAM_OP_WRITE;
		op.reg = (uint16_t)reg;
		op.bytes = (uint8_t)bytes;
	} else if (reg == B2L_CAM_PAUSE && value <= B2L_CAM_PAUSE_MOST) {
		op.kind = B2L_CAM_OP_PAUSE;
	} else if (reg == B2L_CAM_BURST_AT && value <= 0xffff) {
		op.reg = (uint16_t)value;
		op.data = table + *at;
		while (*at + 3 <= words && table[*at] == B2L_CAM_BURST_DATA && table[*at + 1] <= 0xffff) {
			op.count++;
			*at += 3;
		}
		op.kind = op.count != 0 ? B2L_CAM_OP_BURST : B2L_CAM_OP_WRONG;
	}
	return op;
}

/* the table of this kind for this sensor in the slot's data, whole and walkable, or NULL; *words its length */
static inline const volatile uint32_t *
b2l_cam_table(const volatile uint8_t *data, uint32_t length, uint32_t tables, uint32_t sensor, uint32_t kind, uint32_t *words)
{
	const volatile struct b2l_cam_table *d = (const volatile struct b2l_cam_table *)(const volatile void *)data;

	if (length > B2L_CAM_SLOT_CAP || tables > 32 || tables * sizeof(*d) > length) {
		return NULL;
	}
	for (uint32_t i = 0; i < tables; i++) {
		const uint32_t at = d[i].at, count = d[i].words;

		if (d[i].sensor != sensor || d[i].kind != kind) {
			continue;
		}
		if ((at & 3) != 0 || at < tables * sizeof(*d) || at > length || count == 0 || count > (length - at) / 4) {
			return NULL;
		}
		const volatile uint32_t *table = (const volatile uint32_t *)(const volatile void *)(data + at);
		struct b2l_cam_op op;

		for (uint32_t walk = 0; (op = b2l_cam_table_next(table, count, &walk)).kind != B2L_CAM_OP_END;) {
			if (op.kind == B2L_CAM_OP_WRONG) {
				return NULL;
			}
		}
		*words = count;
		return table;
	}
	return NULL;
}

/* the last value a table gives a register, or `none` */
static inline uint32_t
b2l_cam_table_says(const volatile uint32_t *table, uint32_t words, uint16_t reg, uint32_t none)
{
	struct b2l_cam_op op;

	for (uint32_t at = 0; (op = b2l_cam_table_next(table, words, &at)).kind != B2L_CAM_OP_END && op.kind != B2L_CAM_OP_WRONG;) {
		none = op.kind == B2L_CAM_OP_WRITE && op.reg == reg ? op.value : none;
	}
	return none;
}

/* does a mode's table set the size and the timing the rest of this file counts on? */
static inline bool
b2l_cam_mode_ok(const struct b2l_cam_sensor *s, const volatile uint32_t *table, uint32_t words)
{
	const uint32_t frame = b2l_cam_table_says(table, words, 0x0340, 0);

	return b2l_cam_table_says(table, words, 0x034c, 0) == s->width && b2l_cam_table_says(table, words, 0x034e, 0) == s->height &&
	       (frame == s->frame_lines || frame * 2 == s->frame_lines);
}

/* ---- the exposure ----------------------------------------------------------------------------------------------------- */

struct b2l_cam_exposure {
	uint32_t lines, gain, frame;    /* gain in 1/32ths; frame: its length in lines */
	uint64_t at;                    /* when it was written, nanoseconds */
};
#define B2L_CAM_GAIN_UNITY      0x20u
#define B2L_CAM_GAIN_USUAL      0x200u          /* 16x: when the sensor does not say */
#define B2L_CAM_GAIN_CAP        0x7c0u          /* 62x: the most any of the four gives (the front one) */

/*
 * The longest a frame may be, in lines. The register would take 65535: 1.5 seconds for the front camera, and a driver that
 * gives a camera up after one second without a frame would take a healthy one for a dead one. The first frame of a stream
 * takes up to two lengths, so 400 ms.
 */
#define B2L_CAM_FRAME_MS_MOST   400u
static inline uint32_t
b2l_cam_frame_most(const struct b2l_cam_sensor *s)
{
	const uint32_t lines = B2L_CAM_FRAME_MS_MOST * 1000000u / s->line_ns;

	return lines > 0xffff ? 0xffff : lines;
}

/* what is asked, held to what the sensor can do; frame 0: the shortest that holds the lines */
static inline struct b2l_cam_exposure
b2l_cam_exposure_fit(const struct b2l_cam_sensor *s, uint32_t gain_most, uint32_t lines, uint32_t gain, uint32_t frame)
{
	const uint32_t most = b2l_cam_frame_most(s);
	struct b2l_cam_exposure e;

	gain_most = gain_most < B2L_CAM_GAIN_UNITY || gain_most > B2L_CAM_GAIN_CAP ? B2L_CAM_GAIN_USUAL : gain_most;
	e.gain = gain < B2L_CAM_GAIN_UNITY ? B2L_CAM_GAIN_UNITY : gain > gain_most ? gain_most : gain;
	lines = lines > most ? most : lines;
	frame = frame > most ? most : frame;
	if (frame < lines + s->margin) {
		frame = lines + s->margin;
	}
	e.frame = frame < s->frame_lines ? s->frame_lines : frame > most ? most : frame;
	e.lines = lines > e.frame - s->margin ? e.frame - s->margin : lines;
	e.lines -= s->lines_step != 0 ? e.lines % s->lines_step : 0;
	e.lines = e.lines < s->lines_least ? s->lines_least : e.lines;
	e.at = 0;
	return e;
}

/*
 * What the frame ending at `now` was exposed with. A sensor applies what it is told from the next frame it begins to
 * expose, which is read out after that: what was written while frame N was read out shows in frame N + 2. A frame that
 * said the new exposure and showed the old one would have the processor's auto exposure correct twice.
 * `q` holds the settings written, oldest first, q[0] the one in force.
 */
#define B2L_CAM_EXPOSURES       4u
struct b2l_cam_exposures {
	struct b2l_cam_exposure q[B2L_CAM_EXPOSURES];
	uint32_t count;
};
static inline void
b2l_cam_exposure_written(struct b2l_cam_exposures *x, struct b2l_cam_exposure e)
{
	if (x->count == B2L_CAM_EXPOSURES) {
		for (uint32_t i = 1; i < B2L_CAM_EXPOSURES; i++) {
			x->q[i - 1] = x->q[i];
		}
		x->count--;
	}
	x->q[x->count++] = e;
}
static inline struct b2l_cam_exposure
b2l_cam_exposure_of(struct b2l_cam_exposures *x, const struct b2l_cam_sensor *s, uint64_t now)
{
	/* the frame being read when it was written has the old length, the one after it already the new */
	while (x->count > 1 && now >= x->q[1].at + B2L_CAM_FRAME_NS(s, x->q[0].frame) + B2L_CAM_FRAME_NS(s, x->q[1].frame) / 16 * 15) {
		for (uint32_t i = 1; i < x->count; i++) {
			x->q[i - 1] = x->q[i];
		}
		x->count--;
	}
	return x->q[0];
}

/* ---- the frames --------------------------------------------------------------------------------------------------------- */

#define B2L_CAM_SLOTS           4u
#define B2L_CAM_LINE(s)         ((uint32_t)(s)->width * 2)      /* the DMA writes a pixel in 16 bits, the value in [9:0] */
#define B2L_CAM_FRAME(s)        (B2L_CAM_LINE(s) * (s)->height)
#define B2L_CAM_SLOT(s)         ((B2L_CAM_FRAME(s) + 4095) & ~4095u)
#define B2L_CAM_STRIDE(s)       ((uint32_t)(s)->width / 4 * 5)  /* a line for user space: MIPI RAW10 */
#define B2L_CAM_BLACK           64u             /* assumed: usual of these sensors at 10 bits, in no source that was read */
#define B2L_CAM_BAYER_GRBG      1u

/* MIPI RAW10: of four pixels the four high bytes, then the four low pairs. pixels: a multiple of 4 */
static inline void
b2l_cam_pack(const uint16_t *from, uint8_t *to, uint32_t pixels)
{
	const uint64_t *four = (const uint64_t *)(const void *)from;

	for (uint32_t i = 0; i < pixels / 4; i++, to += 5) {
		const uint64_t v = four[i];
		uint64_t high = (v >> 2) & 0x00ff00ff00ff00ffull, low = v & 0x0003000300030003ull;

		high = (high | high >> 8) & 0x0000ffff0000ffffull;
		high |= high >> 16;
		to[0] = (uint8_t)high;
		to[1] = (uint8_t)(high >> 8);
		to[2] = (uint8_t)(high >> 16);
		to[3] = (uint8_t)(high >> 24);
		to[4] = (uint8_t)(low | low >> 14 | low >> 28 | low >> 42);
	}
}

/* ---- the DMA's addresses: the domain's SysMMU, tables as the video block's (mfc/b2l_sysmmu.h) ----------------------------- */

/* two rings, each where the other's addresses never come: the viewfinder's frames, and those of every pixel */
#define B2L_CAM_DMA_AT(whole)   ((whole) ? 0x20000000u : 0x10000000u)
/* a slot's place, 9 MB and 32 MB: the largest frames are 7.6 and 30.4, so between two is nothing */
#define B2L_CAM_DMA_PLACE(whole) ((whole) ? 0x02000000u : 0x00900000u)
#define B2L_CAM_DMA_MB(whole)   (B2L_CAM_SLOTS * B2L_CAM_DMA_PLACE(whole) / 0x100000u)
#define B2L_CAM_L1_BYTES        16384u
#define B2L_CAM_L2_BYTES        1024u
#define B2L_CAM_L2_AT(whole)    (B2L_CAM_L1_BYTES + ((whole) ? B2L_CAM_DMA_MB(false) * B2L_CAM_L2_BYTES : 0))
#define B2L_CAM_TABLE_BYTES     (B2L_CAM_L1_BYTES + (B2L_CAM_DMA_MB(false) + B2L_CAM_DMA_MB(true)) * B2L_CAM_L2_BYTES)

/*
 * The viewfinder's ring, and with it the whole of the tables made anew; or the other's, added to them. `table_pa` gives the
 * tables' own pages, `ring_pa` the ring's, which holds the slots one after another, each `frame` bytes rounded up to pages.
 * False: an address that will not do, and nothing is to be started.
 */
static inline bool
b2l_cam_dma_map(uint32_t *tables, bool whole, uint32_t frame, uint64_t (*table_pa)(void *ctx, uint32_t at),
    uint64_t (*ring_pa)(void *ctx, uint32_t at), void *ctx)
{
	const uint64_t base = table_pa(ctx, 0);
	const uint32_t slot = (frame + 4095) & ~4095u;

	if (base == 0 || base >> 36 != 0 || (base & (B2L_CAM_L1_BYTES - 1)) != 0 || slot == 0 || slot >= B2L_CAM_DMA_PLACE(whole)) {
		return false;
	}
	for (uint32_t at = 4096; at < B2L_CAM_L1_BYTES; at += 4096) {
		if (table_pa(ctx, at) != base + at) {
			return false;
		}
	}
	for (uint32_t i = 0; !whole && i < B2L_CAM_TABLE_BYTES / 4; i++) {
		tables[i] = 0;
	}
	for (uint32_t mb = 0; mb < B2L_CAM_DMA_MB(whole); mb++) {
		const uint64_t pa = table_pa(ctx, B2L_CAM_L2_AT(whole) + mb * B2L_CAM_L2_BYTES);

		if (pa == 0 || pa >> 36 != 0 || (pa & (B2L_CAM_L2_BYTES - 1)) != 0) {
			return false;
		}
		tables[(B2L_CAM_DMA_AT(whole) >> 20) + mb] = (uint32_t)(pa >> 4) | 1;
	}
	for (uint32_t n = 0; n < B2L_CAM_SLOTS; n++) {
		for (uint32_t at = 0; at < slot; at += 4096) {
			const uint64_t pa = ring_pa(ctx, n * slot + at);

			if (pa == 0 || pa >> 36 != 0 || (pa & 4095) != 0) {
				return false;
			}
			tables[B2L_CAM_L2_AT(whole) / 4 + (n * B2L_CAM_DMA_PLACE(whole) + at) / 4096] = (uint32_t)(pa >> 4) | 2;
		}
	}
	return true;
}

/*
 * When the frame ended that is found ended already: a whole number of the sensor's beats after the one before, an eighth of
 * a beat allowed for what its clock and ours do not agree in. Later than the one before whatever happens (two frames of
 * one time are not two frames to iOS), and not after now.
 */
static inline uint64_t
b2l_cam_beat(uint64_t before, uint64_t now, uint64_t frame)
{
	const uint64_t since = now > before ? now - before : 1, beats = (since + frame / 8) / frame, on = (beats != 0 ? beats : 1) * frame;

	return before + (on < since ? on : since);
}

/*
 * That SysMMU's TLB ports as the phone's own device tree gives them, after the first, which is everyone else's (setting
 * 0x10a): each a setting, 0x1010a for reads or 0x1020a for writes, and whose requests it is for, 0x7f0000 and a byte. Here
 * 0x100 or 0x200 and that byte.
 */
#define B2L_CAM_PORT_REST       0x0000010au
#define B2L_CAM_PORT_SETTING(p) (0x0001000au | ((uint32_t)(p) & 0x300))
#define B2L_CAM_PORT_ID(p)      (0x007f0000u | ((uint32_t)(p) & 0xff))
static const uint16_t b2l_cam_ports[] = {
	0x10a, 0x112, 0x202, 0x20a, 0x212, 0x21a, 0x222, 0x22a, 0x232, 0x23a, 0x242, 0x24a,
	0x252, 0x103, 0x10b, 0x113, 0x203, 0x20b, 0x213, 0x21b, 0x223, 0x22b, 0x233, 0x23b,
	0x243, 0x24b, 0x253, 0x100, 0x108, 0x200, 0x208, 0x210, 0x218, 0x220, 0x228, 0x230,
	0x238, 0x240, 0x248, 0x250, 0x258, 0x260, 0x268, 0x270, 0x278, 0x101, 0x201, 0x209,
	0x211, 0x219, 0x221, 0x229, 0x231, 0x239, 0x241, 0x249, 0x251, 0x259, 0x261, 0x269,
	0x271, 0x279, 0x20d, 0x215,
};
#define B2L_CAM_PORTS           (sizeof(b2l_cam_ports) / sizeof(b2l_cam_ports[0]))

/*
 * The slot a frame's end belongs to: the pointer the DMA shows is of the frame it writes now, so one less when the next
 * one has begun. Which slot the pointer counts from is found with the first frames: the end of each slot is filled
 * before the start, and the one whose fill is gone is the one that was written. `fresh`: a bit for each slot newly
 * written; none, or more than one, says nothing.
 */
static inline uint32_t
b2l_cam_slot_of(uint32_t pointer, bool next_began, uint32_t *offset, uint32_t fresh)
{
	uint32_t slot = ((next_began ? pointer + B2L_CAM_SLOTS - 1 : pointer) + *offset) % B2L_CAM_SLOTS;

	if (fresh != 0 && (fresh & (fresh - 1)) == 0 && fresh < 1u << B2L_CAM_SLOTS) {
		uint32_t truth = 0;

		while ((fresh >> truth) != 1) {
			truth++;
		}
		*offset = (*offset + truth + B2L_CAM_SLOTS - slot) % B2L_CAM_SLOTS;
		slot = truth;
	}
	return slot;
}

/*
 * A frame has ended and "a frame began" is latched too: is that the next one, so that the pointer has moved on, or the ended
 * one's own beginning, which nobody was there to see? The pointer tells: one place after the frame handled last (`last`, as
 * the pointer counts; B2L_CAM_SLOTS: none) it is still the ended frame's. Taken for the next one's, the frame given would be
 * the last one again (boots 151 and 152: 275 frames of 381 were found so). With more than three frames gone by (`lately`
 * false) the pointer may have been all the way round, and the frame before it is the one that is surely whole.
 */
static inline bool
b2l_cam_next_began(bool began, uint32_t pointer, uint32_t last, bool lately)
{
	return began && (!lately || last >= B2L_CAM_SLOTS || pointer % B2L_CAM_SLOTS != (last + 1) % B2L_CAM_SLOTS);
}

/* ---- the lens motor, an AK7374: 9 bits, 0 far to 511 near; the frames and iOS's side count to 1023 --------------------------- */

#define B2L_CAM_LENS_PRODUCT    0xf3u
#define B2L_CAM_LENS_AK7374     0x0eu
#define B2L_CAM_LENS_MODE       0x02u
#define B2L_CAM_LENS_SLEEP      0x20u
#define B2L_CAM_LENS_ACTIVE     0x00u
#define B2L_CAM_LENS_FIRST      120u
#define B2L_CAM_LENS_MOST       511u
#define B2L_CAM_LENS_BELOW      25u             /* under its maker's place for far things they were sharpest (boot 162) */
/*
 * The maker's measurement of a lens (the device tree's rom_af_cal_*): 32 bits each, the lowest byte first: its place for what is
 * far, 4 further for half a metre, 12 further for the nearest, which the telephoto's has not: then it is half a metre's way from
 * the far place, taken twice (a quarter of a metre).
 */
#define B2L_CAM_ROM_ADDRESS     0x50u
#define B2L_CAM_ROM_BYTES       16u
struct b2l_cam_lens_places { uint16_t far, near; };             /* both 0: not known */

static inline struct b2l_cam_lens_places
b2l_cam_lens_measured(const uint8_t rom[B2L_CAM_ROM_BYTES], bool nearest)
{
	uint32_t at[4];

	for (unsigned i = 0; i < 4; i++) {
		at[i] = (uint32_t)rom[4 * i] | (uint32_t)rom[4 * i + 1] << 8 | (uint32_t)rom[4 * i + 2] << 16 | (uint32_t)rom[4 * i + 3] << 24;
	}
	if (at[0] < 60 || at[0] > 400 || at[1] <= at[0] || at[1] - at[0] > 120 || (nearest && (at[3] <= at[1] || at[3] > B2L_CAM_LENS_MOST))) {
		return (struct b2l_cam_lens_places){ 0, 0 };
	}
	const uint32_t near = nearest ? at[3] : 2 * at[1] - at[0];

	return (struct b2l_cam_lens_places){ (uint16_t)at[0], (uint16_t)(near > B2L_CAM_LENS_MOST ? B2L_CAM_LENS_MOST : near) };
}

/*
 * ... and of how it sees white (rom_awb_module_addr): the levels of the four sites of a cell under the maker's lamp, 16 bits each, the
 * lowest byte first: red, two greens, blue. No two modules are alike: this phone's telephoto gives a seventh less red and a tenth less
 * blue than what is published of its sensor. Red and blue in 1/4096ths of green; both 0: not known.
 */
#define B2L_CAM_WHITE_BYTES     8u
struct b2l_cam_white { uint16_t red, blue; };

static inline struct b2l_cam_white
b2l_cam_white_measured(const uint8_t rom[B2L_CAM_WHITE_BYTES])
{
	uint32_t at[4];

	for (unsigned i = 0; i < 4; i++) {
		at[i] = (uint32_t)rom[2 * i] | (uint32_t)rom[2 * i + 1] << 8;
		if (at[i] < 100 || at[i] > 1023) {
			return (struct b2l_cam_white){ 0, 0 };
		}
	}
	const uint32_t green = at[1] + at[2], apart = at[1] > at[2] ? at[1] - at[2] : at[2] - at[1];

	if (apart * 20 > green || at[0] > green || at[3] > green) {
		return (struct b2l_cam_white){ 0, 0 };
	}
	return (struct b2l_cam_white){ (uint16_t)(at[0] * 8192 / green), (uint16_t)(at[3] * 8192 / green) };
}

/*
 * Round 171. The telephoto's maker looked for the middle of its lens and wrote down by how much the picture is to be moved on the
 * sensor: 7, then a place of nine (4 instead of the 7: the middle place); what else it measured of that module holds for the picture so
 * moved. Samsung's driver adds it to the window's four registers after each mode's table.
 */
#define B2L_CAM_SHIFT_ROM       0xb696u
struct b2l_cam_shift { int16_t x, y; };
static inline struct b2l_cam_shift
b2l_cam_shift_measured(const uint8_t rom[2])
{
	const unsigned place = rom[0] == 4 ? 5 : rom[0] == 7 && rom[1] >= 1 && rom[1] <= 9 ? rom[1] : 0;
	const int column = place == 0 ? 0 : (int)(place - 1) % 3, row = place == 0 ? 0 : (int)(place - 1) / 3;

	return place == 0 ? (struct b2l_cam_shift){ 0, 0 } :
	       (struct b2l_cam_shift){ (int16_t)(column == 0 ? -64 : column == 1 ? -8 : 64), (int16_t)((row - 1) * 48) };
}

/*
 * Round 171. How each lens darkens and tints towards its corners, measured by its maker in the module's memory, with a sum: read once
 * in the phone's life and left on the disk as it is (/usr/local/lib/.b2l-lens-N), to be understood; only read, never written.
 * The wide lens has one for each of its two irises. (The front one's lies in a longer piece that has one sum.)
 */
struct b2l_cam_shade { uint8_t which; uint16_t from, bytes, sum_at; };
static const struct b2l_cam_shade b2l_cam_shades[] = {
	{ B2L_CAM_WIDE, 0x0200, 0x19fc, 0x1bfc }, { B2L_CAM_WIDE, 0x1c00, 0x19fc, 0x35fc }, { B2L_CAM_TELE, 0x7f00, 0x19fc, 0x98fc },
	{ B2L_CAM_ULTRA, 0x0100, 0x19fc, 0x1afc }, { B2L_CAM_FRONT, 0x0200, 0x32e0, 0x34fc }
};
#define B2L_CAM_SHADES          (sizeof(b2l_cam_shades) / sizeof(b2l_cam_shades[0]))
#define B2L_CAM_SHADE_PATH      "/usr/local/lib/.b2l-lens-"
#define B2L_CAM_SHADE_PIECE     256u

/* the usual CRC-32, its lowest bit first */
static inline uint32_t
b2l_cam_sum(const uint8_t *p, uint32_t bytes)
{
	uint32_t c = 0xffffffffu;

	for (uint32_t i = 0; i < bytes; i++) {
		c ^= p[i];
		for (unsigned k = 0; k < 8; k++) {
			c = (c >> 1) ^ ((c & 1) != 0 ? 0xedb88320u : 0);
		}
	}
	return ~c;
}

#define B2L_CAM_LENS_STEP       24u             /* the walk to rest: thrown there it knocks */

/*
 * Where the lens stood for a frame (round 170). Until now a frame said where the lens had been told to go last; which frames showed
 * that was left to iOS's side to guess, and boot 182's photographs were out of focus by a step for it. A sensor reads its lines one
 * after the other: the middle of the picture, where the focus is looked for, was exposed for a while that ended about half a frame before
 * the frame did. B2L_CAM_LENS_MOVED: it was told to go elsewhere so shortly before that, or during it, that the middle is of two places.
 */
#define B2L_CAM_LENS_MOVES      6u
#define B2L_CAM_LENS_LATE_NS    5000000ull      /* half its way after so long, */
#define B2L_CAM_LENS_REST_NS    12000000ull     /* and still */
#define B2L_CAM_LENS_MOVED      0x10000u
struct b2l_cam_lens_moves {
	struct { uint32_t at; uint64_t told; } q[B2L_CAM_LENS_MOVES];   /* the last one first */
};
static inline void
b2l_cam_lens_told(struct b2l_cam_lens_moves *m, uint32_t at, uint64_t now)
{
	for (unsigned i = B2L_CAM_LENS_MOVES - 1; i > 0; i--) {
		m->q[i] = m->q[i - 1];
	}
	m->q[0].at = at;
	m->q[0].told = now;
}
static inline uint32_t
b2l_cam_lens_of(const struct b2l_cam_lens_moves *m, const struct b2l_cam_sensor *s, const struct b2l_cam_exposure *e, uint64_t ended)
{
	const uint64_t frame = B2L_CAM_FRAME_NS(s, s->frame_lines), exposed = B2L_CAM_FRAME_NS(s, e->lines);
	/* (from the first of the middle's lines on, to the last's end) */
	const uint64_t back = frame / 4 * 3 + exposed + B2L_CAM_LENS_REST_NS, from = ended > back ? ended - back : 0, to = ended - (ended > frame / 8 ? frame / 8 : 0);
	const uint64_t half = frame / 2 + exposed / 2 + B2L_CAM_LENS_LATE_NS, middle = ended > half ? ended - half : 0;
	bool moved = false;
	unsigned i = 0;

	for (unsigned k = 0; k + 1 < B2L_CAM_LENS_MOVES; k++) {
		moved = moved || (m->q[k].told > from && m->q[k].told < to && m->q[k].at != m->q[k + 1].at);
	}
	while (i + 1 < B2L_CAM_LENS_MOVES && m->q[i].told > middle) {
		i++;
	}
	return m->q[i].at | (moved ? B2L_CAM_LENS_MOVED : 0);
}
#define B2L_CAM_NO_FOCUS        0xffffffffu

/* ---- the wide camera's iris (round 152) ----------------------------------------------------------------------------------- */

/*
 * The S10's main lens has two apertures, f/1.5 and f/2.4. A small processor beside it moves the blades (and the lens against the
 * hand's shaking, which is left off here): on two pins of a bus of its own, registers of 16 bits of address and one byte.
 * Told a position and to go, it is there within 15 ms by the phone's own device tree. The numbers are facts of the hardware, as
 * Samsung's kernel for this phone and its device tree have them; nobody else had moved it under iOS (not seen).
 */
#define B2L_CAM_IRIS_ADDRESS    0x51u
#define B2L_CAM_IRIS_BANK       0xe0u           /* gph0, PERIC1's: shared with the hub's bus and the amplifiers' */
#define B2L_CAM_IRIS_SCL        4u
#define B2L_CAM_IRIS_SDA        5u
#define B2L_CAM_IRIS_RESET_PIN  6u              /* of gpg0 */
#define B2L_CAM_IRIS_BOOT_BANK  0x3a0u          /* gpm29, pin 0: low, or it waits for a new program instead of running its own */
#define B2L_CAM_IRIS_STATUS     0x0001u         /* 1: ready */
#define B2L_CAM_IRIS_GO         0x0061u         /* 1: go; 0 again once there */
#define B2L_CAM_IRIS_WHERE      0x0063u
#define B2L_CAM_IRIS_LOOK       0x10u           /* told to B2L_CAM_IRIS_GO: measure where the blades are, */
#define B2L_CAM_IRIS_HALL       0x002cu         /* then here, the lower byte first */
#define B2L_CAM_IRIS_HALL_LEAST 24u             /* two places that differ by less are one: what that sensor gives is not known */
#define B2L_CAM_IRIS_BOOT_US    20000u
#define B2L_CAM_IRIS_MOVE_US    20000u
#define B2L_CAM_F15             15u             /* tenths */
#define B2L_CAM_F24             24u
#define B2L_CAM_IRIS_MOVES      0xffffu         /* a frame that is of neither */
static inline uint8_t
b2l_cam_iris_place(uint32_t tenths)
{
	return tenths == B2L_CAM_F15 ? 2 : tenths == B2L_CAM_F24 ? 1 : 0;
}

struct b2l_cam_iris {
	uint32_t before, now;           /* tenths; 0: no iris */
	uint64_t moved;                 /* when it was told to go */
	bool exposed;                   /* and a new exposure with it */
};
/*
 * The aperture the frame that ended at `ended' was taken with. Its first line began to be exposed as long before that as the
 * read-out and the exposure take; from the first line on the blades must have stood still, and where an exposure was told with
 * the move the frame must have that one: one of the two alone is 2.6 times too bright or too dark.
 */
static inline uint32_t
b2l_cam_iris_of(const struct b2l_cam_iris *i, const struct b2l_cam_sensor *s, const struct b2l_cam_exposure *e, uint64_t ended)
{
	const uint64_t taken = ((uint64_t)s->frame_lines + e->lines) * s->line_ns;

	if (i->now == 0 || i->moved == 0) {
		return i->now;
	}
	if (ended <= i->moved) {
		return i->before != 0 ? i->before : B2L_CAM_IRIS_MOVES;
	}
	return ended < i->moved + B2L_CAM_IRIS_MOVE_US * 1000ull + taken || (i->exposed && e->at < i->moved) ? B2L_CAM_IRIS_MOVES : i->now;
}

/*
 * ---- the mark on the disk: it is there while a sensor this kernel has not seen through is switched on or off --------------------
 * A start or a stop that never ended (the phone hung) leaves it; it is tried once more, and then no more. One that ended,
 * well or badly, puts back what was there before: only a start that gave frames for a while and a stop after it make it
 * "done", after which no mark is left any more.
 */
#define B2L_CAM_MARK_PATH       "/usr/local/lib/.b2l-camera-"   /* and the sensor's number */
#define B2L_CAM_MARK_FIRST      'S'
#define B2L_CAM_MARK_SECOND     'T'
#define B2L_CAM_MARK_DONE       'D'
#define B2L_CAM_MARK_NONE       'N'             /* nothing under way, and nothing seen to hang */

/* the letter to write before a start, given the one this kernel left ('\0': none); '\0': no start */
static inline char
b2l_cam_mark_next(char left)
{
	return left == B2L_CAM_MARK_SECOND ? '\0' : left == B2L_CAM_MARK_FIRST ? B2L_CAM_MARK_SECOND : B2L_CAM_MARK_FIRST;
}

static inline void
b2l_cam_lens_bytes(uint32_t position, uint8_t out[2])
{
	position = position > B2L_CAM_LENS_MOST ? B2L_CAM_LENS_MOST : position;
	out[0] = (uint8_t)(position >> 1);              /* register 0x00 */
	out[1] = (uint8_t)((position & 1) << 7);        /* register 0x01 */
}
#endif

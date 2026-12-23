/* SPDX-License-Identifier: BSD-2-Clause
 * The S2MPS19 PMIC's real-time clock, read through ACPM's MFD channel.
 *
 * From malthiscode/ios-b1lte (BSD-2-Clause, "the B2L port authors"),
 * platform/s10/kernel/b2l_rtc.h and B2LCPU.cpp b2l_pmic_rtc_seconds (their
 * build 0207), rewritten over this tree's b2l_acpm.h channel client.
 *
 * Facts (Samsung rtc-s2mps19.c, acpm_mfd.c, the S10 DT): the PMIC sits behind
 * ACPM IPC channel 2 (s2mps19mfd acpm-ipc-channel 2, speedy channel 0); the RTC
 * block is speedy type 0x02; SEC..YEAR are registers 0x05..0x0B, binary, 24 h,
 * year = 2000 + (YEAR & 0x7f), kept in UTC by Android. A read first latches the
 * counters with RUDR in the update register 0x02, as the Linux driver does.
 *
 * A request is cmd[0] = type << 8 | reg | speedy << 12, cmd[1] = func | arg << 8;
 * the reply's cmd[1] bits 24-31 are the APM status, bits 8-15 a read byte, and a
 * bulk read's bytes come in cmd[2] (first four) and cmd[3].
 *
 * Round 144: and set, once iOS has the time from the network, so that the next start has the right date from its first
 * second (b2l_rtc_set, below). The order is the one of Samsung's driver: the seven registers, which are a buffer, then
 * WUDR in the update register, which moves them into the counters.
 *
 * Free of kernel types so the host test can run it.
 */
#ifndef _B2L_RTC_H
#define _B2L_RTC_H

#include <stdint.h>
#include "b2l_acpm.h"

#define B2L_RTC_CHANNEL     2u      /* ACPM IPC channel of the PMIC (MFD) */
#define B2L_RTC_TYPE        0x02u
#define B2L_RTC_REG_UPDATE  0x02u
#define B2L_RTC_REG_SEC     0x05u
#define B2L_RTC_NREGS       7u
#define B2L_RTC_RUDR        0x01u   /* latch the counters into the read buffer */
#define B2L_RTC_WUDR        0x02u   /* move the buffer written into the counters */
#define B2L_RTC_UDR_BITS    0x17u   /* WUDR | FREEZE | RUDR | AUDR, cleared before RUDR */
#define B2L_RTC_REG_CTRL    0x00u
#define B2L_RTC_MODEL24     0x02u   /* CTRL: hours to 24 */
#define B2L_RTC_BCD         0x01u   /* CTRL: not binary */
#define B2L_RTC_FUNC_READ   0u
#define B2L_RTC_FUNC_WRITE  1u
#define B2L_RTC_FUNC_BULK   3u
/* Nothing before 2025-01-01 is taken: a PMIC that lost its time counts from 2000. */
#define B2L_RTC_FLOOR       1735689600

/* d = {sec, min, hour, weekday, date, month, year}; seconds since 1970 UTC, 0 if not a plausible date. */
static inline int64_t
b2l_rtc_to_epoch(const uint8_t d[B2L_RTC_NREGS])
{
	int64_t s = d[0] & 0x7f, mi = d[1] & 0x7f, h = d[2] & 0x1f, day = d[4] & 0x1f, mon = d[5] & 0x0f;
	int64_t y = 2000 + (d[6] & 0x7f);
	if (s > 59 || mi > 59 || h > 23 || day < 1 || day > 31 || mon < 1 || mon > 12) {
		return 0;
	}
	/* days from civil (Howard Hinnant) */
	y -= mon <= 2;
	int64_t era = y / 400, yoe = y - era * 400;
	int64_t doy = (153 * (mon + (mon > 2 ? -3 : 9)) + 2) / 5 + day - 1;
	int64_t days = era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
	return days * 86400 + h * 3600 + mi * 60 + s;
}

/* One MFD request on the PMIC's RTC block. 0 on a reply with status 0. */
static inline int
b2l_rtc_mfd(const struct b2l_acpm_io *io, struct b2l_acpm_channel *c, uint32_t reg, uint32_t func, uint32_t arg,
    uint32_t cmd[4])
{
	cmd[0] = (B2L_RTC_TYPE & 0xf) << 8 | (reg & 0xff);
	cmd[1] = (func & 0xff) | (arg & 0xff) << 8;
	cmd[2] = cmd[3] = 0;
	if (!b2l_acpm_call(io, c, cmd)) {
		return -1;
	}
	return (cmd[1] >> 24) & 0xff ? -2 : 0;
}

/*
 * Read the RTC: seconds since 1970 UTC, or 0. *why says which step failed
 * (0 none, 1 channel, 2 update read, 3 latch, 4 bulk read, 5 implausible date).
 * The only PMIC write is the update register's RUDR latch. d gets the raw bytes.
 */
static inline int64_t
b2l_rtc_read(const struct b2l_acpm_io *io, uint8_t d[B2L_RTC_NREGS], int *why)
{
	struct b2l_acpm_channel c;
	uint32_t cmd[4], i;

	*why = 1;
	if (!b2l_acpm_open(io, B2L_RTC_CHANNEL, &c)) {
		return 0;
	}
	/* Drop replies the bootloader left, so none can match our sequence numbers. */
	if (io->sram_read(io->ctx, c.rx_front) < c.len) {
		io->sram_write(io->ctx, c.rx_rear, io->sram_read(io->ctx, c.rx_front));
	}
	*why = 2;
	if (b2l_rtc_mfd(io, &c, B2L_RTC_REG_UPDATE, B2L_RTC_FUNC_READ, 0, cmd)) {
		return 0;
	}
	*why = 3;
	uint32_t update = (((cmd[1] >> 8) & 0xff) & ~B2L_RTC_UDR_BITS) | B2L_RTC_RUDR;
	if (b2l_rtc_mfd(io, &c, B2L_RTC_REG_UPDATE, B2L_RTC_FUNC_WRITE, update, cmd)) {
		return 0;
	}
	io->delay_us(io->ctx, 1000);
	*why = 4;
	if (b2l_rtc_mfd(io, &c, B2L_RTC_REG_SEC, B2L_RTC_FUNC_BULK, B2L_RTC_NREGS, cmd)) {
		return 0;
	}
	for (i = 0; i < B2L_RTC_NREGS; i++) {
		d[i] = (uint8_t)(i < 4 ? cmd[2] >> (8 * i) : cmd[3] >> (8 * (i - 4)));
	}
	int64_t t = b2l_rtc_to_epoch(d);
	*why = t >= B2L_RTC_FLOOR ? 0 : 5;
	return *why ? 0 : t;
}

/* The registers' bytes for that many seconds since 1970 UTC; 0 when the chip cannot hold the date (2000 to 2099). */
static inline int
b2l_rtc_from_epoch(int64_t t, uint8_t d[B2L_RTC_NREGS])
{
	if (t < 946684800 || t >= 4102444800) {
		return 0;
	}
	const int64_t days = t / 86400, left = t % 86400, z = days + 719468;
	const int64_t era = z / 146097, doe = z - era * 146097;
	const int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
	const int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
	const int64_t month = mp < 10 ? mp + 3 : mp - 9, year = yoe + era * 400 + (month <= 2), hour = left / 3600;

	d[0] = (uint8_t)(left % 60);
	d[1] = (uint8_t)(left / 60 % 60);
	d[2] = (uint8_t)(hour | (hour >= 12 ? 0x40 : 0));       /* bit 6: afternoon, which Samsung sets with 24 hours too */
	d[3] = (uint8_t)(1u << ((days + 4) % 7));               /* 1970 began on a Thursday; Sunday is bit 0 */
	d[4] = (uint8_t)(doy - (153 * mp + 2) / 5 + 1);
	d[5] = (uint8_t)month;
	d[6] = (uint8_t)(year - 2000);
	return 1;
}

/* One register of the block, read (value < 0) or written; the byte read, 0 for a write, or -1. */
typedef int (*b2l_rtc_reg_fn)(void *ctx, uint8_t reg, int value);

/*
 * Set the counters, and read them back. 0 done; else the step that failed: 1 no such date, 2 the control register not read,
 * 3 the chip does not count to 24 in binary (its mode is left alone), 4 the update register, 5 the buffer, 6 the move
 * into the counters, 7 the counters say something else afterwards. Up to step 5 the counters are as they were.
 */
static inline int
b2l_rtc_set(b2l_rtc_reg_fn reg, void *ctx, void (*delay_us)(void *ctx, uint32_t us), int64_t t)
{
	uint8_t d[B2L_RTC_NREGS], back[B2L_RTC_NREGS];

	if (!b2l_rtc_from_epoch(t, d)) {
		return 1;
	}
	const int mode = reg(ctx, B2L_RTC_REG_CTRL, -1);
	if (mode < 0) {
		return 2;
	}
	if ((mode & (B2L_RTC_MODEL24 | B2L_RTC_BCD)) != B2L_RTC_MODEL24) {
		return 3;
	}
	int update = reg(ctx, B2L_RTC_REG_UPDATE, -1);
	if (update < 0) {
		return 4;
	}
	update &= (int)~B2L_RTC_UDR_BITS;
	for (uint8_t i = 0; i < B2L_RTC_NREGS; i++) {
		if (reg(ctx, (uint8_t)(B2L_RTC_REG_SEC + i), d[i]) != 0) {
			return 5;
		}
	}
	if (reg(ctx, B2L_RTC_REG_UPDATE, update | (int)B2L_RTC_WUDR) != 0) {
		return 6;
	}
	delay_us(ctx, 1000);
	if (reg(ctx, B2L_RTC_REG_UPDATE, update | (int)B2L_RTC_RUDR) != 0) {
		return 7;
	}
	delay_us(ctx, 1000);
	for (uint8_t i = 0; i < B2L_RTC_NREGS; i++) {
		const int v = reg(ctx, (uint8_t)(B2L_RTC_REG_SEC + i), -1);
		if (v < 0) {
			return 7;
		}
		back[i] = (uint8_t)v;
	}
	const int64_t is = b2l_rtc_to_epoch(back);
	return is >= t && is <= t + 2 ? 0 : 7;
}

#endif /* _B2L_RTC_H */

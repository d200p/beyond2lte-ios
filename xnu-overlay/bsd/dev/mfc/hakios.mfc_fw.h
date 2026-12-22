// SPDX-License-Identifier: MIT-0
/*
 * drivers/media/mfc/hakios.mfc_fw.h: the Exynos video codec block's firmware file as the iOS 27 kernel takes it, and
 * what the block says once it runs it. Plain C, so that tools/mfc-stream-test.sh runs it on a computer; the fork's
 * bsd/dev/starlte_mfc.c includes it (profiles/ios-27.copy).
 *
 * Where the file comes from. mfc_fw.bin is Samsung's. It is in no repository of ours and in no image this project
 * makes: the kernel reads it, at boot and read only, from the phone's own VENDOR partition (/vendor/firmware/mfc_fw.bin
 * of the Android the phone carries, which is /firmware/mfc_fw.bin of that partition's ext4), as the 16.5 line's
 * hakios.exynos_mfc.c did from its first day. The partition is never mounted and never written: the reader
 * (drivers/modem/hakios.ext4ro.h) has no write path. Only when VENDOR has no such file (another ROM's, or wiped) is a
 * copy the image's builder put beside the kernel taken (the device tree's /scion-firmware, tools/ios27/adt-firmware.py:
 * the builder's own file, checked against devices/starlte/firmware/media/SHA256SUMS). With neither, the phone has no
 * hardware video, and says so.
 *
 * What is checked. On this path the driver copies the image to memory and starts the block's processor on it, and
 * nothing checked a signature when the 16.5 line did so (its phone runs loaded the file and decoded with it), so the
 * driver's own checks are all there is between a bad read and the block's processor running it: the size (the block
 * gives the image 1 MB), that the bytes are not one value repeated (an erased or unreadable range reads so), and
 * after the start, that the firmware answers and names a date. A CRC-32 of the file is logged so that two runs, or two
 * phones, can be told apart; none is required, since each Android release carries its own build.
 */
#ifndef HAKIOS_MFC_FW_H
#define HAKIOS_MFC_FW_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MFC_FW_PARTITION        "VENDOR"
#define MFC_FW_PATH             "/firmware/mfc_fw.bin"          /* /vendor/firmware/mfc_fw.bin on the phone's Android */
#define MFC_FW_ROOM             (1u << 20)      /* the image's place: 1 MB at RISC_BASE_ADDRESS */
#define MFC_FW_DEV_CONTEXT      0x8000u         /* the firmware's device context, right after the image */
#define MFC_FW_LEAST            (64u << 10)     /* no build of it is this small (LineageOS 24's vendor build: 682192 bytes) */

/* why a file is not given to the block; 0: it is */
enum mfc_fw_fault {
	MFC_FW_OK = 0,
	MFC_FW_SHORT,                   /* under MFC_FW_LEAST: a wrong file, or a read cut short */
	MFC_FW_LONG,                    /* over MFC_FW_ROOM: it would run into the device context */
	MFC_FW_BLANK,                   /* one byte value repeated over its first 4 KB or its last: not a program */
};

static inline bool
mfc_fw_run_of_one(const uint8_t *p, size_t bytes)
{
	for (size_t i = 1; i < bytes; i++) {
		if (p[i] != p[0]) {
			return false;
		}
	}
	return true;
}

static inline enum mfc_fw_fault
mfc_fw_check(const uint8_t *data, uint64_t size)
{
	if (data == NULL || size < MFC_FW_LEAST) {
		return MFC_FW_SHORT;
	}
	if (size > MFC_FW_ROOM) {
		return MFC_FW_LONG;
	}
	if (mfc_fw_run_of_one(data, 4096) || mfc_fw_run_of_one(data + size - 4096, 4096)) {
		return MFC_FW_BLANK;
	}
	return MFC_FW_OK;
}

static inline const char *
mfc_fw_fault_name(enum mfc_fw_fault f)
{
	switch (f) {
	case MFC_FW_OK:         return "taken";
	case MFC_FW_SHORT:      return "too short to be the firmware";
	case MFC_FW_LONG:       return "longer than the block's 1 MB for it";
	case MFC_FW_BLANK:      return "one byte repeated: not a program";
	}
	return "?";
}

/*
 * The block's FW_VERSION register once SYS_INIT has answered: the build's date as three binary-coded-decimal bytes
 * (year, month, day) and one character for its kind in the top byte, as the 16.5 line's hakios.exynos_mfc.c prints it
 * ("its date %02x-%02x-%02x (kind %c)").
 */
struct mfc_fw_version {
	uint8_t year, month, day;       /* as numbers: 18, 3, 28 */
	char kind;                      /* the top byte when it is a printable character, '?' otherwise */
	bool plausible;                 /* each byte decimal digits, month 1-12, day 1-31 */
};

static inline bool
mfc_fw_bcd(uint32_t byte, uint8_t *value)
{
	if ((byte & 0xf) > 9 || ((byte >> 4) & 0xf) > 9) {
		return false;
	}
	*value = (uint8_t)(((byte >> 4) & 0xf) * 10 + (byte & 0xf));
	return true;
}

static inline struct mfc_fw_version
mfc_fw_version(uint32_t reg)
{
	struct mfc_fw_version v = { 0, 0, 0, '?', false };
	uint32_t kind = reg >> 24;
	/* all three read, whatever the first says (no short circuit) */
	bool year = mfc_fw_bcd((reg >> 16) & 0xff, &v.year);
	bool month = mfc_fw_bcd((reg >> 8) & 0xff, &v.month);
	bool day = mfc_fw_bcd(reg & 0xff, &v.day);
	bool digits = year && month && day;

	if (kind >= 0x20 && kind < 0x7f) {
		v.kind = (char)kind;
	}
	v.plausible = digits && v.month >= 1 && v.month <= 12 && v.day >= 1 && v.day <= 31;
	return v;
}

/*
 * How a start of the block's processor ended, and what the driver owes the block then. From the moment RISC_ON is written
 * 1 the processor runs the image. Every ending but MFC_START_RUNS has to stop it again (RISC_ON 0) before the driver
 * gives up: a processor still running an image nobody is talking to is not a block "left alone", and a log that says
 * so would be contradicted by the registers.
 */
enum mfc_start {
	MFC_START_RUNS = 0,             /* it answered, SYS_INIT answered, its version register is a date: left running */
	MFC_START_SILENT,               /* no first answer */
	MFC_START_NO_INIT,              /* SYS_INIT not answered, or answered with something else */
	MFC_START_NO_DATE,              /* SYS_INIT answered, but its version register is no date */
};

static inline enum mfc_start
mfc_start_end(bool first_answer, bool init_answer, bool date)
{
	if (!first_answer) {
		return MFC_START_SILENT;
	}
	if (!init_answer) {
		return MFC_START_NO_INIT;
	}
	return date ? MFC_START_RUNS : MFC_START_NO_DATE;
}

/* must RISC_ON be written 0 after a start that ended so? */
static inline bool
mfc_start_must_stop(enum mfc_start end)
{
	return end != MFC_START_RUNS;
}

static inline const char *
mfc_start_name(enum mfc_start end)
{
	switch (end) {
	case MFC_START_RUNS:    return "the firmware runs";
	case MFC_START_SILENT:  return "no first answer";
	case MFC_START_NO_INIT: return "SYS_INIT not answered as it should be";
	case MFC_START_NO_DATE: return "the firmware's version is no date";
	}
	return "?";
}

/*
 * Where the pieces go in the block's memory window [base, base + bytes), all addresses 32 bits wide (the block's
 * registers are): the image first, at the window's base, its device context right after, and the rest for sessions.
 * False when the window cannot hold them, is not page aligned, or reaches 4 GB.
 */
struct mfc_fw_layout {
	uint32_t image, context, sessions, sessions_bytes;
};

static inline bool
mfc_fw_layout(uint64_t base, uint64_t bytes, struct mfc_fw_layout *out)
{
	uint64_t need = (uint64_t)MFC_FW_ROOM + MFC_FW_DEV_CONTEXT;

	if ((base & 0xfff) != 0 || (bytes & 0xfff) != 0 || bytes < need || base > 0xffffffffull || bytes > 0x100000000ull - base) {
		return false;
	}
	out->image = (uint32_t)base;
	out->context = (uint32_t)(base + MFC_FW_ROOM);
	out->sessions = (uint32_t)(base + need);
	out->sessions_bytes = (uint32_t)(bytes - need);
	return true;
}

/* IEEE CRC-32 (the one zlib and cksum -o 3 give), a bit at a time: once over 1 MB at boot is nothing */
static inline uint32_t
mfc_fw_crc32(const uint8_t *p, uint64_t bytes)
{
	uint32_t crc = 0xffffffffu;

	for (uint64_t i = 0; i < bytes; i++) {
		crc ^= p[i];
		for (int k = 0; k < 8; k++) {
			crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
		}
	}
	return ~crc;
}

#ifdef HAKIOS_EXT4RO_H
/*
 * The firmware file out of an ext4 partition, for an includer that included drivers/modem/hakios.ext4ro.h first: `read`
 * reads the partition (the kernel's: hakios_ufs_read_partition(MFC_FW_PARTITION, ...); the test's: a file), blk and blk2
 * are two scratch blocks of blk_bytes each, dst has MFC_FW_ROOM bytes. 0 with *size and *fault (mfc_fw_check()'s answer:
 * the file was read, and is or is not taken); an errno when no file was read: ENOENT (the partition has none), ENOSPC
 * (it is longer than MFC_FW_ROOM), EFBIG (the file system's blocks are larger than the scratch), and ext4ro's own.
 * Nothing is written anywhere but dst and the scratch.
 */
static inline int
mfc_fw_from_partition(ext4ro_read_fn read, void *ctx, uint8_t *blk, uint8_t *blk2, uint32_t blk_bytes, uint8_t *dst,
    uint64_t *size, enum mfc_fw_fault *fault)
{
	struct ext4ro fs = { .read = read, .ctx = ctx };
	int e;

	*size = 0;
	*fault = MFC_FW_SHORT;
	if ((e = ext4ro_open(&fs)) != 0) {
		return e;
	}
	if (fs.block_size > blk_bytes) {
		return EFBIG;
	}
	fs.blk = blk;
	fs.blk2 = blk2;
	if ((e = ext4ro_read_file(&fs, MFC_FW_PATH, dst, MFC_FW_ROOM, size)) != 0) {
		return e;
	}
	*fault = mfc_fw_check(dst, *size);
	return 0;
}
#endif /* HAKIOS_EXT4RO_H */

#endif /* HAKIOS_MFC_FW_H */

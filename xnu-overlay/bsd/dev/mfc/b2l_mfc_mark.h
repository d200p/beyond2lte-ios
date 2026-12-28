/* SPDX-License-Identifier: BSD-2-Clause
 * S10 port, round 136: the mark that keeps the video block from restarting the phone again and again.
 *
 * The block is switched on when a program first asks for video, and iOS may ask by itself soon after boot (a widget's
 * picture is enough). Were the block's first registers to bring the kernel down on this phone, every boot would end the
 * same way. So a small file says "trying" before the hardware is touched and "done" after: a boot that finds "trying"
 * written by this very kernel makes no video device. A new kernel (another build) tries again.
 *
 * The file holds one letter, a space, and the first 8 bytes of the SHA-256 of the kernel's version string in hexadecimal.
 * This part is plain C (tests/test_mfc_driver.py); the file itself is b2l_mfc_dec.c's.
 */
#ifndef B2L_MFC_MARK_H
#define B2L_MFC_MARK_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define B2L_MFC_MARK_PATH       "/usr/local/lib/.b2l-mfc-start"
#define B2L_MFC_MARK_BYTES      19u             /* "T 0123456789abcdef\n" */
#define B2L_MFC_MARK_TRYING     'T'
#define B2L_MFC_MARK_DONE       'D'

static inline void
b2l_mfc_mark_make(char out[B2L_MFC_MARK_BYTES], char state, const uint8_t digest[32])
{
	static const char hex[] = "0123456789abcdef";

	out[0] = state;
	out[1] = ' ';
	for (unsigned i = 0; i < 8; i++) {
		out[2 + 2 * i] = hex[digest[i] >> 4];
		out[3 + 2 * i] = hex[digest[i] & 15];
	}
	out[18] = '\n';
}

/* The letter of a mark in the form above, whichever kernel wrote it; '\0' for anything else. */
static inline char
b2l_mfc_mark_letter(const char *text, size_t bytes)
{
	if (bytes != B2L_MFC_MARK_BYTES || text[1] != ' ' || text[B2L_MFC_MARK_BYTES - 1] != '\n') {
		return '\0';
	}
	for (unsigned i = 2; i < B2L_MFC_MARK_BYTES - 1; i++) {
		if (!(text[i] >= '0' && text[i] <= '9') && !(text[i] >= 'a' && text[i] <= 'f')) {
			return '\0';
		}
	}
	return text[0];
}

/* does what was read from the file say that this kernel's last try never ended? Anything not understood: no. */
static inline bool
b2l_mfc_mark_stops(const char *text, size_t bytes, const uint8_t digest[32])
{
	char trying[B2L_MFC_MARK_BYTES];

	if (bytes != B2L_MFC_MARK_BYTES) {
		return false;
	}
	b2l_mfc_mark_make(trying, B2L_MFC_MARK_TRYING, digest);
	for (unsigned i = 0; i < B2L_MFC_MARK_BYTES; i++) {
		if (text[i] != trying[i]) {
			return false;
		}
	}
	return true;
}
#endif

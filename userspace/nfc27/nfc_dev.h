/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * S10 port, round 177: /dev/hakios-nfc, the wires of the phone's NFC chip for the one program that reads tags (the kernel's side:
 * xnu-overlay/bsd/dev/b2l_nfc.c, whose words these are too; tests/test_nfc.py compares them).
 *
 * open()   for /usr/libexec/nfcd alone, one at a time. The chip stays off.
 * POWER    1: its clock and its bus on, the chip let go; 0, and close(), and the end of the program: all off as it was found.
 * WAIT     in: how many ms at most; out: 1 the chip has something to say, 0 it has not.
 * read()   one message of the chip's, 258 bytes of room; EAGAIN when it has nothing to say.
 * write()  one message to it.
 * HOW      the kernel's b2l_nfc=: 3 tags for the apps that ask, 4 for iOS in the background too.
 * SAY      a line for the kernel's log.
 */
#ifndef B2L_NFC27_DEV_H
#define B2L_NFC27_DEV_H
#include <stdint.h>
#include <sys/ioctl.h>

#define B2L_NFC_DEVICE  "/dev/hakios-nfc"
#define B2L_NFC_HOW     _IOR('N', 1, uint32_t)
#define B2L_NFC_POWER   _IOW('N', 2, uint32_t)
#define B2L_NFC_WAIT    _IOWR('N', 3, uint32_t)
#define B2L_NFC_SAY     _IOW('N', 4, char[120])
#endif

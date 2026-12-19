/* SPDX-License-Identifier: BSD-2-Clause */
/* bluetoothd's platform, read from its code (userspace/b2l-bluetool.c; tests/test_bt_site.py).
 *
 * A build of bluetoothd that b2l-bluetool.c's table does not know. The table is the same code in each build (ios-b1lte
 * found it unchanged from iOS 26 23G90 to iOS 27 24B119): one MobileGestalt question for each list of devices, and
 * if the answer is yes, a platform object made with its id,
 *     bl   MGIsDeviceOneOfType
 *     cbz  w0, next              <- the return address
 *     mov  w0, #size ; bl operator new
 *     ...  mov w1, #id ; bl constructor
 * so the id of the platform a "yes" would make is read from the instructions after the call, and nothing has to
 * be known of the build. Checked on iOS 27.2.1's bluetoothd (24B156, UUID 5BC9E651-...), read from the phone: 91 of
 * its 92 calls have this shape, and the first one for platform 0x16 is at +0x517f8c (24B119: +0x517f80).
 * 0: the code after this call is not of that shape (another question of bluetoothd's, left
 * to MobileGestalt). Only instructions of bluetoothd's own text are read, at most 24 after the call. */
#ifndef B2L_BT_SITE_H
#define B2L_BT_SITE_H
#include <stdint.h>
#include <stdbool.h>
static inline uint32_t
b2l_site_platform(const uint32_t *code)
{
	uint32_t w = code[0];
	bool skip = (w & 0xff00001f) == 0x34000000 || (w & 0xfff8001f) == 0x36000000;   /* cbz w0 / tbz w0, #0 */
	if (!skip) return 0;
	unsigned i = 1;
	for (; i < 8; i++) {                                    /* mov w0, #size of the object */
		w = code[i];
		if ((w & 0xfc000000) == 0x94000000 || (w & 0xfc000000) == 0x14000000) return 0;   /* a call or a jump first */
		if ((w & 0xffe0001f) == 0x52800000) break;
	}
	if (i == 8) return 0;
	uint32_t size = (w >> 5) & 0xffff;
	if (size < 0x200 || size > 0x2000) return 0;
	for (i++; i < 12; i++) if ((code[i] & 0xfc000000) == 0x94000000) break;   /* bl operator new */
	if (i >= 12) return 0;
	for (i++; i < 24; i++) {                                /* mov w1, #id before the constructor's bl */
		w = code[i];
		if ((w & 0xffe0001f) == 0x52800001) return (w >> 5) & 0xffff;
		if ((w & 0xfc000000) == 0x94000000 || (w & 0xfc000000) == 0x14000000) return 0;
	}
	return 0;
}
#endif

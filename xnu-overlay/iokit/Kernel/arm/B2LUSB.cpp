/* SPDX-License-Identifier: BSD-2-Clause
 * The S10's USB port in iOS: started here once IOKit runs, done in
 * bsd/dev/b2l_usb_gadget.c (round 115: a serial port with the log and a small
 * console). b2l_usb=N does the first N of its five steps, 0 nothing.
 *
 * Round 101 read the blocks here (b2l_usb=1) and took the power domain for
 * off: its status is 0x1 and only bit 0 says on. docs/usb-bringup.md.
 */
#include <IOKit/IOService.h>
#include <pexpert/pexpert.h>

extern "C" void b2l_usb_gadget_start(unsigned wanted);

class B2LUSB : public IOService {
	OSDeclareDefaultStructors(B2LUSB);
public:
	bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
};
OSDefineMetaClassAndStructors(B2LUSB, IOService);

bool
B2LUSB::start(IOService *provider)
{
	if (!IOService::start(provider)) return false;
	unsigned steps = 0;
	if (!PE_parse_boot_argn("b2l_usb", &steps, sizeof(steps)) || steps == 0) {
		return false;
	}
	b2l_usb_gadget_start(steps);
	return true;
}

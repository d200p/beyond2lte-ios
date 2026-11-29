/* SPDX-License-Identifier: BSD-2-Clause
 * The S10's USB port in iOS, step 1: what the boot left, read only.
 *
 * In iOS the PC sees no device on the cable: XNU has no USB device
 * controller driver here. The controller is a DWC3 (DesignWare USB 3 DRD) at
 * 0x10C00000, as on the Galaxy S9; its PHY control ("USBCON") is at
 * 0x10B00000 (0x11100000 on the S9) and the PHY's PMU isolation bit is
 * 0x1586072C bit 0 (the S10's device tree: usb@10C00000, phy@10B00000,
 * pmu_offset 0x72C). The block is FSYS0A: its power domain at PMU 0x15862200
 * (pd-fsys0a), its clocks in CMU_FSYS0A at 0x10A00000 (exynos9820's
 * cmucal-sfr.c, GPL-2.0, read for facts only): USB31DRD gates +0x2014 to
 * +0x2030, Q-channels +0x3020/+0x3028/+0x302C/+0x3030, the user mux +0x120.
 * Scion's S9 brings this up as a USB serial console (Scion-Project/
 * scion-kernel drivers/usb, APSL 2.0); that is for the next steps.
 *
 * Step 1 (b2l_usb=1) writes nothing. It reads the power domain first; the
 * clocks only when the domain is on; the controller and USBCON only when
 * their clocks are on (or left to the hardware), so a block that is off is
 * never touched.
 */
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <pexpert/pexpert.h>
#include <arm64/b2l_diag.h>

#define B2L_USB_PMU_PAGE        0x15860000ull
#define B2L_USB_PMU_PHY_ISO     0x072C
#define B2L_USB_PMU_DP_ISO      0x0704
#define B2L_USB_PMU_FSYS0A      0x2200          /* pd-fsys0a: CONFIGURATION, STATUS at +4 */
#define B2L_USB_CMU_FSYS0A      0x10A00000ull
#define B2L_USB_DWC3            0x10C00000ull
#define B2L_USB_USBCON          0x10B00000ull

class B2LUSB : public IOService {
	OSDeclareDefaultStructors(B2LUSB);
	static IOMemoryMap *mapRange(uint64_t phys, IOByteCount length);
	static uint32_t rd(IOMemoryMap *m, unsigned off) {
		uint32_t v = *(volatile uint32_t *)(m->getVirtualAddress() + off);
		__asm__ volatile("dmb oshld" ::: "memory");
		return v;
	}
	static bool clocked(uint32_t gate) {
		return ((gate & (1u << 20)) && (gate & (1u << 21))) || (gate & (1u << 28));
	}
	void look();
public:
	bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
};
OSDefineMetaClassAndStructors(B2LUSB, IOService);

IOMemoryMap *
B2LUSB::mapRange(uint64_t phys, IOByteCount length)
{
	IOMemoryDescriptor *d = IOMemoryDescriptor::withPhysicalAddress(phys, length, kIODirectionInOut);
	IOMemoryMap *m = d ? d->map(kIOMapInhibitCache) : NULL;
	OSSafeReleaseNULL(d);
	return m;
}

void
B2LUSB::look()
{
	IOMemoryMap *pmu = mapRange(B2L_USB_PMU_PAGE, 0x4000);
	if (pmu == NULL) {
		b2l_diag_record("B2L USB: 1: the PMU could not be mapped\n");
		return;
	}
	const uint32_t config = rd(pmu, B2L_USB_PMU_FSYS0A), status = rd(pmu, B2L_USB_PMU_FSYS0A + 4);
	const bool on = (status & 0xF) == 0xF;
	b2l_diag_record("B2L USB: 1: FSYS0A power domain config 0x%x status 0x%x (%s); USB PHY isolation 0x%x (bit 0 "
	    "set: out of isolation), DP PHY 0x%x\n", config, status, on ? "on" : "off", rd(pmu, B2L_USB_PMU_PHY_ISO),
	    rd(pmu, B2L_USB_PMU_DP_ISO));
	OSSafeReleaseNULL(pmu);
	if (!on) {
		b2l_diag_record("B2L USB: 1: the block is off: its clocks and the controller are not read\n");
		return;
	}
	IOMemoryMap *cmu = mapRange(B2L_USB_CMU_FSYS0A, 0x4000);
	if (cmu == NULL) {
		b2l_diag_record("B2L USB: 1: CMU_FSYS0A could not be mapped\n");
		return;
	}
	static const unsigned gates[] = { 0x2014, 0x2018, 0x201C, 0x2020, 0x2024, 0x2028, 0x202C, 0x2030 };
	uint32_t g[8];
	for (unsigned i = 0; i < 8; i++) g[i] = rd(cmu, gates[i]);
	b2l_diag_record("B2L USB: 1: CMU_FSYS0A mux 0x%x; USB31DRD gates aclk_bus 0x%x bus_phyctrl 0x%x aclk_phyctrl 0x%x "
	    "bus_early 0x%x ref40 0x%x dpphy_ref 0x%x dpphy_apb 0x%x pcs_apb 0x%x; Q-channels apb 0x%x pcs 0x%x slv_ctrl "
	    "0x%x slv_link 0x%x\n", rd(cmu, 0x120), g[0], g[1], g[2], g[3], g[4], g[5], g[6], g[7], rd(cmu, 0x3020),
	    rd(cmu, 0x3028), rd(cmu, 0x302C), rd(cmu, 0x3030));
	const bool link = clocked(g[0]) && clocked(g[3]), phyctrl = clocked(g[1]) && clocked(g[2]);
	OSSafeReleaseNULL(cmu);
	if (phyctrl) {
		IOMemoryMap *con = mapRange(B2L_USB_USBCON, 0x1000);
		if (con != NULL) {
			uint32_t w[32];
			for (unsigned i = 0; i < 32; i++) w[i] = rd(con, 4 * i);
			for (unsigned i = 0; i < 32; i += 8) {
				b2l_diag_record("B2L USB: 1: USBCON +0x%02x: %08x %08x %08x %08x %08x %08x %08x %08x\n", 4 * i,
				    w[i], w[i + 1], w[i + 2], w[i + 3], w[i + 4], w[i + 5], w[i + 6], w[i + 7]);
			}
			OSSafeReleaseNULL(con);
		}
	} else {
		b2l_diag_record("B2L USB: 1: the PHY control's clocks are off: USBCON is not read\n");
	}
	if (link) {
		IOMemoryMap *dwc = mapRange(B2L_USB_DWC3, 0x10000);
		if (dwc != NULL) {
			b2l_diag_record("B2L USB: 1: DWC3 GSNPSID 0x%x GCTL 0x%x GSTS 0x%x GUSB2PHYCFG 0x%x GUSB3PIPECTL 0x%x; DCFG "
			    "0x%x DCTL 0x%x (run %u) DSTS 0x%x\n", rd(dwc, 0xC120), rd(dwc, 0xC110), rd(dwc, 0xC118),
			    rd(dwc, 0xC200), rd(dwc, 0xC2C0), rd(dwc, 0xC700), rd(dwc, 0xC704), rd(dwc, 0xC704) >> 31,
			    rd(dwc, 0xC70C));
			OSSafeReleaseNULL(dwc);
		}
	} else {
		b2l_diag_record("B2L USB: 1: the controller's clocks are off: the DWC3 is not read\n");
	}
}

bool
B2LUSB::start(IOService *provider)
{
	if (!IOService::start(provider)) return false;
	unsigned step = 0;
	if (!PE_parse_boot_argn("b2l_usb", &step, sizeof(step)) || step == 0) {
		return false;
	}
	look();
	return false;           /* step 1 keeps nothing */
}

/* SPDX-License-Identifier: BSD-2-Clause
 * Exynos 9820 (Galaxy S10) blocks that more than one driver uses, named once. Values from the S10's own DTB/DTS
 * (beyond1lte). Only #defines: XnuLoader and host tests include it as well. A block one driver alone uses stays in that driver.
 * From malthiscode/ios-b1lte (branch ios-27, 8063f4d, platform/s10/kernel/b2l_soc.h), unchanged below this line.
 */
#ifndef _PEXPERT_ARM64_B2L_SOC_H
#define _PEXPERT_ARM64_B2L_SOC_H
#define B2L_SOC_PMU_PA              0x15860000ULL   /* PMU (power domains, PHY control, reset reason): audio, USB, Wi-Fi, Mali */
#define B2L_SOC_GPIO_ALIVE_PA       0x15850000ULL   /* pinctrl ALIVE: gpa0..4, gpq0 */
#define B2L_SOC_GPIO_PERIC0_PA      0x10430000ULL   /* pinctrl PERIC0: gpp0..3, gpg0..2, gpg4 */
#define B2L_SOC_GPIO_PERIC1_PA      0x10830000ULL   /* pinctrl PERIC1: gpp4..6, gph0..1, gpg3 */
#define B2L_SOC_CMU_FSYS0A_PA       0x10A00000ULL   /* clock unit of the USB 3.1 DRD */
#define B2L_SOC_USB_PHY_PA          0x10B00000ULL   /* USB PHY control (usbcon) */
#define B2L_SOC_USB_DWC3_PA         0x10C00000ULL   /* USB DWC3 controller */
#define B2L_SOC_MALI_PA             0x18500000ULL   /* Mali-G76 MP12 (mali@18500000) */
#endif

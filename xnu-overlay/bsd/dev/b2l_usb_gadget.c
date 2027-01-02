/*
 * Apple Public Source License 2.0 (https://opensource.apple.com/apsl/).
 *
 * Round 115: the S10's USB port as a serial port to a PC, so that the phone's log can be followed while iOS runs,
 * without restarting into TWRP. Windows shows a COM port (usbser.sys), Linux /dev/ttyACM0, macOS /dev/cu.usbmodem*;
 * scripts/usb-console.ps1 reads it. USB 2.0 only: a DesignWare DWC3 in device mode, polled, no interrupt.
 *
 * From redwood_dwc3.c of Jesvi-iOS (the HakiOS authors, https://github.com/jesvi-eulah/Jesvi-iOS) and
 * b2l_exynos9820_usb.c, as malthiscode/ios-b1lte has them (commit 0dfd340, drivers/usb, APSL 2.0), where they work on
 * another Galaxy S10. Modified for this port on 2026-12-16:
 *   - kept: the PHY's sequence, the controller, endpoint 0, the serial port's endpoints, the link's recovery;
 *   - left out: the network and phone-sync functions, pictures, files, touches, signals to processes, the programs'
 *     logs, the watch on VBUS (nothing here reads the MAX77705's USB side, and nothing writes to it);
 *   - the log is read from the console's ring (b2l_usb_log.h), so the first one to open the port gets the whole start;
 *   - bytes go out only while the PC has the port open, and those it did not take are sent again;
 *   - a configured port that the PC has put to sleep is left alone (the original restarted the link), and polled less;
 *   - the console: help, stat, uptime, log, ps, stack NAME, memory NAME, sysctl NAME, usb ..., recovery.
 *
 * Register facts as the originals give them: Samsung's exynos9810 and exynos9820 kernels (GPL-2.0, read for facts
 * only, no code taken) and the S10's own device tree. The dwc3 names are Linux core.h's.
 *
 * b2l_usb=N does the first N steps, each said in the log; 0 nothing:
 *   1  look: the power domain, the clocks, then the PHY control and the controller as the boot left them (reads only)
 *   2  the PHY out of isolation and up, high speed, device mode, VBUS forced valid (the pad is not wired to it)
 *   3  the controller reset and set up as a device, its pull-up off: the PC sees nothing
 *   4  the pull-up on: the PC sees a device and asks
 *   5  the log goes out and the console takes lines
 */
#include <stdarg.h>
#include <stdint.h>
#include <kern/clock.h>
#include <mach/mach_time.h>
#include <kern/kalloc.h>
#include <kern/thread.h>
#include <kern/thread_call.h>
#include <libkern/crc.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <mach/vm_param.h>
#include <pexpert/pexpert.h>
#include <sys/errno.h>
#include <sys/param.h>
#include <sys/sysctl.h>
#include <sys/systm.h>
#include <sys/proc_internal.h>
#include <vm/vm_kern.h>
#include <vm/vm_kern_xnu.h>
#include <vm/memory_types.h>
#include <arm64/b2l_diag.h>
#include <arm64/b2l_persistent_log.h>
#include "b2l_usb_acm.h"
#include "b2l_usb_log.h"
#include "b2l_usb_remote.h"
#include "b2l_usb_send.h"

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern vm_offset_t ml_io_map_unmappable(vm_offset_t phys_addr, vm_size_t size, unsigned int flags);
extern uint64_t kvtophys(vm_offset_t va);
extern void FlushPoC_DcacheRegion(vm_offset_t va, size_t length);
extern void delay(int usec);
extern int kernel_sysctlbyname(const char *name, void *oldp, size_t *oldlenp, void *newp, size_t newlen);
extern void b2l_power_request_recovery(void);   /* B2LPower.cpp */
void b2l_usb_gadget_start(unsigned wanted);     /* called by B2LUSB.cpp */

/* (round 136: not while `hush`, the slow retries that are not written to the log) */
static bool hush;
#define say(...)                do { if (!hush) { b2l_diag_record("B2L USB: " __VA_ARGS__); } } while (0)

static inline uint32_t
reg_rd(vm_offset_t b, uint32_t o)
{
	return *(volatile uint32_t *)(b + o);
}

static inline void
reg_wr(vm_offset_t b, uint32_t o, uint32_t v)
{
	__asm__ volatile ("dsb sy" ::: "memory");
	*(volatile uint32_t *)(b + o) = v;
	__asm__ volatile ("dsb sy" ::: "memory");
}

/* ---- the Exynos 9820's side: power, clocks, the 2.0 PHY ---- */

#define PMU_PA                  0x15860000ull
#define PMU_FSYS0A_CONFIG       0x2200u         /* the block's power domain; its status is at +4, bit 0: on */
#define PMU_USBDRD_PHY_CTRL     0x072Cu
#define  PMU_PHY_ENABLE         (1u << 0)       /* out of isolation */
#define CMU_FSYS0A_PA           0x10A00000ull
#define USBCON_PA               0x10B00000ull
#define DWC3_PA                 0x10C00000ull
#define DWC3_SIZE               0x10000u

#define CTRL_VER                0x00u
#define LINK_CTRL               0x04u
#define LINK_PORT               0x08u
#define CLKRST                  0x20u
#define PWR                     0x24u
#define COMBO_PMA_CTRL          0x48u
#define UTMI                    0x50u
#define HSP                     0x54u
#define HSP_TUNE                0x58u
#define HSP_TEST                0x5Cu

#define LINKCTRL_PIPE3_FORCE_RX_ELEC_IDLE (1u << 18)
#define LINKCTRL_PIPE3_FORCE_PHY_STATUS   (1u << 17)
#define LINKCTRL_PIPE3_FORCE_EN           (1u << 16)
#define LINKCTRL_DIS_QACT_LINKGATE        (1u << 12)
#define LINKCTRL_DIS_QACT_ID0             (1u << 11)
#define LINKCTRL_DIS_QACT_VBUS_VALID      (1u << 10)
#define LINKCTRL_DIS_QACT_BVALID          (1u << 9)
#define LINKCTRL_FORCE_QACT               (1u << 8)
#define LINKCTRL_BUS_FILTER_BYPASS(x)     (((x) & 0xFu) << 4)
#define LINKPORT_HUB_PORT_SEL_OCD_U3      (1u << 3)
#define LINKPORT_HUB_PORT_SEL_OCD_U2      (1u << 2)
#define CLKRST_PHY20_SW_RST               (1u << 13)
#define CLKRST_PHY20_RST_SEL              (1u << 12)
#define CLKRST_PHY30_SW_RST               (1u << 3)
#define CLKRST_PHY30_RST_SEL              (1u << 2)
#define CLKRST_PORT_RST                   (1u << 1)
#define PMA_LOW_PWRN                      (1u << 4)
#define UTMI_FORCE_VBUSVALID              (1u << 5)
#define UTMI_FORCE_BVALID                 (1u << 4)
#define UTMI_DP_PULLDOWN                  (1u << 3)
#define UTMI_DM_PULLDOWN                  (1u << 2)
#define UTMI_FORCE_SUSPEND                (1u << 1)
#define UTMI_FORCE_SLEEP                  (1u << 0)
#define HSP_VBUSVLDEXTSEL                 (1u << 13)
#define HSP_VBUSVLDEXT                    (1u << 12)
#define HSP_EN_UTMISUSPEND                (1u << 9)
#define HSP_COMMONONN                     (1u << 8)
#define HSP_TEST_SIDDQ                    (1u << 24)
#define HSP_TEST_LINESTATE(x)             (((x) >> 20) & 3u)
#define GUSB3_SUSPHY                      (1u << 17)

static vm_offset_t usbcon, pmu, cmu;
static const char *const linestates[4] = { "SE0", "J", "K", "SE1" };

static bool
phy_map(void)
{
	pmu = ml_io_map(PMU_PA, 0x3000);
	cmu = ml_io_map(CMU_FSYS0A_PA, 0x4000);
	usbcon = ml_io_map(USBCON_PA, 0x1000);
	return pmu != 0 && cmu != 0 && usbcon != 0;
}

static void
say_usbcon(const char *when)
{
	uint32_t test = reg_rd(usbcon, HSP_TEST);

	say("%s: PMU USBDRD_PHY_CTRL %08x; USBCON VER %08x LINK_CTRL %08x LINK_PORT %08x CLKRST %08x PWR %08x "
	    "PMA %08x\n", when, reg_rd(pmu, PMU_USBDRD_PHY_CTRL), reg_rd(usbcon, CTRL_VER), reg_rd(usbcon, LINK_CTRL), reg_rd(usbcon, LINK_PORT),
	    reg_rd(usbcon, CLKRST), reg_rd(usbcon, PWR), reg_rd(usbcon, COMBO_PMA_CTRL));
	say("%s: UTMI %08x HSP %08x HSP_TUNE %08x HSP_TEST %08x (SIDDQ %u, line %s)\n", when, reg_rd(usbcon, UTMI),
	    reg_rd(usbcon, HSP), reg_rd(usbcon, HSP_TUNE), test, (test & HSP_TEST_SIDDQ) ? 1 : 0, linestates[HSP_TEST_LINESTATE(test)]);
}

/*
 * The power domain first, then the clocks, so that no block that is off is ever read (the bus would hang). Status bit 0
 * is "on": round 101 wanted all four low bits and took this phone's 0x1 for off.
 */
static bool
phy_look(void)
{
	uint32_t status = reg_rd(pmu, PMU_FSYS0A_CONFIG + 4);

	say("1: FSYS0A power domain config %08x status %08x (%s)\n", reg_rd(pmu, PMU_FSYS0A_CONFIG), status, (status & 1) ? "on" : "off");
	if (!(status & 1)) {
		return false;
	}
	const uint32_t gates[3] = { reg_rd(cmu, 0x2014), reg_rd(cmu, 0x2020), reg_rd(cmu, 0x202c) };

	say("1: gates aclk_bus %08x bus_early %08x dpphy_apb %08x; Q-channels %08x %08x %08x %08x\n", gates[0], gates[1], gates[2],
	    reg_rd(cmu, 0x3020), reg_rd(cmu, 0x3028), reg_rd(cmu, 0x302c), reg_rd(cmu, 0x3030));
	for (int i = 0; i < 3; i++) {
		/* a gate is shut when MANUAL (bit 20) is set and CG_VALUE (bit 21) clear */
		if ((gates[i] & (1u << 20)) && !(gates[i] & (1u << 21))) {
			say("1: a USB clock gate is shut: stopping\n");
			return false;
		}
	}
	say_usbcon("1: as the boot left it");
	uint32_t ver = reg_rd(usbcon, CTRL_VER);
	return ver != 0 && ver != 0xffffffffu;
}

static bool phy_quiet;          /* the link's restarts do not say every write again */

static void
change(const char *name, uint32_t off, uint32_t set, uint32_t clear)
{
	uint32_t before = reg_rd(usbcon, off), want = (before & ~clear) | set, after;

	reg_wr(usbcon, off, want);
	after = reg_rd(usbcon, off);
	if (!phy_quiet) {
		say("2: %s %08x -> %08x%s\n", name, before, after, after == want ? "" : " (NOT as written)");
	}
}

/* phy_exynos_usb_v3p1_enable's order for USBCON 3.0 with minor >= 1, high speed only */
static int
phy_on(void)
{
	uint32_t ver, v = reg_rd(pmu, PMU_USBDRD_PHY_CTRL);

	reg_wr(pmu, PMU_USBDRD_PHY_CTRL, v | PMU_PHY_ENABLE);
	if (!phy_quiet) {
		say("2: PMU USBDRD_PHY_CTRL %08x -> %08x (isolation off)\n", v, reg_rd(pmu, PMU_USBDRD_PHY_CTRL));
	}
	delay(10);
	ver = reg_rd(usbcon, CTRL_VER);
	if (ver == 0 || ver == 0xffffffffu) {
		say("2: USBCON VER %08x: the PHY's block does not answer, stopping\n", ver);
		return ENXIO;
	}
	/* exynos_cal_usbphy_q_ch(1) */
	change("LINK_CTRL (Q-channel, FORCE_QACT off)", LINK_CTRL, LINKCTRL_DIS_QACT_ID0 | LINKCTRL_DIS_QACT_VBUS_VALID |
	    LINKCTRL_DIS_QACT_BVALID | LINKCTRL_DIS_QACT_LINKGATE, LINKCTRL_FORCE_QACT);
	delay(500);
	change("LINK_CTRL (FORCE_QACT)", LINK_CTRL, LINKCTRL_FORCE_QACT, 0);
	delay(500);
	/* phy_sw_rst_high */
	change("CLKRST (PHY resets asserted)", CLKRST, CLKRST_PHY20_SW_RST | CLKRST_PHY20_RST_SEL | CLKRST_PHY30_SW_RST |
	    CLKRST_PHY30_RST_SEL, 0);
	change("UTMI (out of suspend, no pull-downs)", UTMI, 0, UTMI_FORCE_SUSPEND | UTMI_FORCE_SLEEP | UTMI_DP_PULLDOWN |
	    UTMI_DM_PULLDOWN);
	change("HSP (UTMI suspend, common on)", HSP, HSP_EN_UTMISUSPEND | HSP_COMMONONN, 0);
	delay(100);
	/* link_vbus_filter_en(false), then VBUS and BVALID forced (is_not_vbus_pad) */
	change("LINK_CTRL (bus filter bypass)", LINK_CTRL, LINKCTRL_BUS_FILTER_BYPASS(0xF), 0);
	change("UTMI (VBUS, BVALID forced)", UTMI, UTMI_FORCE_BVALID | UTMI_FORCE_VBUSVALID, 0);
	change("HSP (VBUS valid external)", HSP, HSP_VBUSVLDEXTSEL | HSP_VBUSVLDEXT, 0);
	/* phy_power_en(1) for USBCON 3.0: SIDDQ off */
	change("HSP_TEST (SIDDQ off: powered)", HSP_TEST, 0, HSP_TEST_SIDDQ);
	delay(10);
	/* phy_sw_rst_low */
	change("CLKRST (resets let go)", CLKRST, CLKRST_PHY20_RST_SEL, CLKRST_PHY20_SW_RST | CLKRST_PHY30_SW_RST |
	    CLKRST_PORT_RST);
	delay(75);
	/* phy_exynos_usb_v3p1_pipe_ovrd: no SuperSpeed, PIPE3 held idle, PMA low power */
	change("LINK_CTRL (PIPE3 forced idle)", LINK_CTRL, LINKCTRL_PIPE3_FORCE_EN | LINKCTRL_PIPE3_FORCE_RX_ELEC_IDLE,
	    LINKCTRL_PIPE3_FORCE_PHY_STATUS);
	change("COMBO_PMA_CTRL (low power)", COMBO_PMA_CTRL, PMA_LOW_PWRN, 0);
	/* Round 171: the strength of the signal for this phone's board, from its device tree: level 12, pre-emphasis 3, resistance 3, squelch 3,
	 * disconnect 7. The rest of the word stays. */
	change("HSP_TUNE (this board's signal)", HSP_TUNE, 0xc06c0307u, 0x30000400u);
	/* use_io_for_ovc 0 */
	change("LINK_PORT (OCD selects)", LINK_PORT, LINKPORT_HUB_PORT_SEL_OCD_U3 | LINKPORT_HUB_PORT_SEL_OCD_U2, 0);
	if (!phy_quiet) {
		say_usbcon("2: done");
	}
	return 0;
}

/*
 * Round 149: phy_exynos_usb_v3p1_disable's order, then the isolation. From here to phy_on() no register of the DWC3 may be
 * touched: its clock is the PHY's.
 */
static void
phy_off(void)
{
	reg_wr(usbcon, UTMI, reg_rd(usbcon, UTMI) | UTMI_FORCE_SUSPEND | UTMI_FORCE_SLEEP);
	reg_wr(usbcon, HSP_TEST, reg_rd(usbcon, HSP_TEST) | HSP_TEST_SIDDQ);
	reg_wr(usbcon, LINK_CTRL, (reg_rd(usbcon, LINK_CTRL) & ~LINKCTRL_FORCE_QACT) | LINKCTRL_DIS_QACT_ID0 |
	    LINKCTRL_DIS_QACT_VBUS_VALID | LINKCTRL_DIS_QACT_BVALID | LINKCTRL_DIS_QACT_LINKGATE);
	delay(10);
	reg_wr(pmu, PMU_USBDRD_PHY_CTRL, reg_rd(pmu, PMU_USBDRD_PHY_CTRL) & ~PMU_PHY_ENABLE);
}

/* ---- the DWC3's registers (drivers/usb/dwc3/core.h of the BSP, line by line) ---- */
#define GSBUSCFG0               0xc100u         /* :83 */
#define  GSBUSCFG0_INCRBRSTEN   (1u << 0)       /* :161 */
#define  GSBUSCFG0_INCR16BRSTEN (1u << 3)       /* :164 */
#define  GSBUSCFG0_REQINFO      ((2u << 16) | (2u << 20) | (2u << 24) | (2u << 28))    /* :169-172 */
#define GSBUSCFG1               0xc104u         /* :84 */
#define  GSBUSCFG1_BREQLIMIT(n) ((n) << 8)      /* :177 */
#define GCTL                    0xc110u         /* :87 */
#define  GCTL_SCALEDOWN_MASK    (3u << 4)       /* :222-223 */
#define  GCTL_SOFITPSYNC        (1u << 10)      /* :207, 221 */
#define  GCTL_PRTCAPDIR_MASK    (3u << 12)      /* :215, 218 */
#define  GCTL_PRTCAP_DEVICE     (2u << 12)      /* :215, 217 */
#define GSTS                    0xc118u         /* :89 */
#define GSNPSID                 0xc120u         /* :91; 0x5533xxxx DWC_usb3, 0x3331xxxx DWC_usb31 (core.c:804-807) */
#define GUCTL                   0xc12cu         /* :94 */
#define  GUCTL_USBHSTINAUTORETRYEN (1u << 14)   /* :231 */
#define GHWPARAMS0              0xc140u         /* :99 */
#define GHWPARAMS1              0xc144u         /* :100 */
#define GHWPARAMS3              0xc14cu         /* :102 */
#define GUSB2PHYCFG             0xc200u         /* :118, port 0 */
#define  GUSB2_U2_FREECLK_EXISTS (1u << 30)     /* :236 */
#define  GUSB2_SUSPHY           (1u << 6)       /* :237 */
#define  GUSB2_ENBLSLPM         (1u << 8)       /* :239 */
#define GUSB3PIPECTL            0xc2c0u         /* :123, port 0 */
#define GEVNTADRLO              0xc400u         /* :128, buffer 0 */
#define GEVNTADRHI              0xc404u         /* :129 */
#define GEVNTSIZ                0xc408u         /* :130 */
#define  GEVNTSIZ_INTMASK       (1u << 31)      /* :281 */
#define GEVNTCOUNT              0xc40cu         /* :131 */
#define  GEVNTCOUNT_MASK        0xfffcu         /* :68 */
#define DCFG                    0xc700u         /* :137 */
#define  DCFG_SPEED_MASK        7u              /* :345 */
#define  DCFG_HIGHSPEED         0u              /* :348 */
#define  DCFG_DEVADDR_MASK      (0x7fu << 3)    /* :342-343 */
#define  DCFG_DEVADDR(a)        ((uint32_t)(a) << 3)
#define  DCFG_LPM_CAP           (1u << 22)      /* :356 */
#define DCTL                    0xc704u         /* :138 */
#define  DCTL_RUN_STOP          (1u << 31)      /* :359 */
#define  DCTL_CSFTRST           (1u << 30)      /* :360 */
#define  DCTL_KEEP_CONNECT      (1u << 19)      /* :381 */
#define  DCTL_U1U2_MASK         (0xfu << 9)     /* :386-389: INITU2ENA, ACCEPTU2ENA, INITU1ENA, ACCEPTU1ENA */
#define DEVTEN                  0xc708u         /* :139 */
#define  DEVTEN_DISCONNEVTEN    (1u << 0)       /* :416 */
#define  DEVTEN_USBRSTEN        (1u << 1)       /* :415 */
#define  DEVTEN_CONNECTDONEEN   (1u << 2)       /* :414 */
#define  DEVTEN_ULSTCNGEN       (1u << 3)       /* :413 */
#define DSTS                    0xc70cu         /* :140 */
#define  DSTS_CONNECTSPD        7u              /* :439; 0 high, 1 full (and 3), 4 super (:442-444) */
#define  DSTS_USBLNKST(v)       (((v) >> 18) & 0xfu)   /* :431-432 */
#define  DSTS_DEVCTRLHLT        (1u << 22)      /* :429 */
#define DALEPENA                0xc720u         /* :143; bit n: physical endpoint n (:498) */
#define DEP_BASE(n)             (0xc800u + (n) * 0x10u)        /* :145 */
#define  DEPCMDPAR2             0x00u           /* :146 */
#define  DEPCMDPAR1             0x04u           /* :147 */
#define  DEPCMDPAR0             0x08u           /* :148 */
#define  DEPCMD                 0x0cu           /* :149 */
#define  DEPCMD_PARAM(x)        ((uint32_t)(x) << 16)  /* :475-476 */
#define  DEPCMD_RSC_IDX(x)      (((x) >> 16) & 0x7fu)  /* :477 */
#define  DEPCMD_STATUS(x)       (((x) >> 12) & 0xfu)   /* :478 */
#define  DEPCMD_HIPRI_FORCERM   (1u << 11)      /* :479 */
#define  DEPCMD_CMDACT          (1u << 10)      /* :481 */
#define  CMD_SETEPCONFIG        0x01u           /* :495 */
#define  CMD_SETTRANSFRESOURCE  0x02u           /* :494 */
#define  CMD_SETSTALL           0x04u           /* :489 */
#define  CMD_CLEARSTALL         0x05u           /* :488 */
#define  CMD_STARTTRANSFER      0x06u           /* :487 */
#define  CMD_ENDTRANSFER        0x08u           /* :485 */
#define  CMD_DEPSTARTCFG        0x09u           /* :484 */
/* DEPCFG's parameters (gadget.h) */
#define DEPCFG_EP_TYPE(t)       (((t) & 3u) << 1)              /* gadget.h:44 */
#define DEPCFG_MPS(n)           (((n) & 0x7ffu) << 3)          /* gadget.h:45 */
#define DEPCFG_FIFO_NUMBER(n)   (((n) & 0x1fu) << 17)          /* gadget.h:46 */
#define DEPCFG_ACTION_INIT      (0u << 30)                     /* gadget.h:52 */
#define DEPCFG_ACTION_MODIFY    (2u << 30)                     /* gadget.h:54 */
#define DEPCFG_XFER_COMPLETE_EN (1u << 8)                      /* gadget.h:32 */
#define DEPCFG_XFER_IN_PROGRESS_EN (1u << 9)                   /* gadget.h:33 */
#define DEPCFG_XFER_NOT_READY_EN (1u << 10)                    /* gadget.h:34 */
#define DEPCFG_BINTERVAL_M1(n)  (((n) & 0xffu) << 16)          /* gadget.h:37 */
#define DEPCFG_EP_NUMBER(n)     (((n) & 0x1fu) << 25)          /* gadget.h:39 */
#define DEPXFERCFG_NUM_XFER_RES(n) ((n) & 0xffffu)             /* gadget.h:57 */
/* the TRB (core.h:676-710) */
#define TRB_SIZE_MASK           0x00ffffffu     /* :682 */
#define TRB_SIZE_TRBSTS(s)      (((s) >> 28) & 0xfu)   /* :685; SETUP_PENDING 2 (:689) */
#define TRB_CTRL_HWO            (1u << 0)       /* :693 */
#define TRB_CTRL_LST            (1u << 1)       /* :694 */
#define TRB_CTRL_ISP_IMI        (1u << 10)      /* :698 */
#define TRB_CTRL_IOC            (1u << 11)      /* :699 */
#define TRBCTL_NORMAL           (1u << 4)       /* :697, 703-707 */
#define TRBCTL_CONTROL_SETUP    (2u << 4)
#define TRBCTL_CONTROL_STATUS2  (3u << 4)
#define TRBCTL_CONTROL_STATUS3  (4u << 4)
#define TRBCTL_CONTROL_DATA     (5u << 4)
#define TRBSTS_SETUP_PENDING    2u
/* events (core.h:52-66, 1095-1205): bit 0 clear, an endpoint's: [5:1] the endpoint, [9:6] the event, [15:12] status */
#define DEPEVT_XFERCOMPLETE     1u              /* :1103 */
#define DEPEVT_XFERNOTREADY     3u              /* :1105 */
#define DEPEVT_STATUS_CONTROL_STATUS 2u         /* :1151 */
#define DEVT_DISCONNECT         0u              /* :56-59 */
#define DEVT_RESET              1u
#define DEVT_CONNECT_DONE       2u

/* physical endpoints: 0 ep0 OUT, 1 ep0 IN, 2 EP1 OUT, 3 EP1 IN, 5 EP2 IN */
#define PEP_OUT                 2
#define PEP_IN                  3
#define PEP_NOTIFY              5
#define NPEPS                   6

/* memory the controller reaches: one block, mapped uncached */
#define DMA_SIZE                (96 * 1024)
#define EVT_OFF                 0x0000u
#define EVT_SIZE                4096u
#define TRB_OFF(slot)           (0x1000u + (slot) * 64u)       /* one TRB per cache line */
#define EP0_OFF                 0x2000u         /* 512 bytes */
#define OUT_OFF                 0x2400u         /* 512 bytes */
#define IN_OFF                  0x4000u
#define IN_CHUNK                16384u
#define RECV_OFF                0x8000u         /* round 172: a file's bytes, so many at a time: a packet a tick is 256 KB/s */
#define RECV_CHUNK              65536u

#define POLL_BUSY_MS            2u              /* something moved in the last 200 ms */
#define POLL_IDLE_MS            8u              /* a PC there, nothing moving */
#define POLL_AWAY_MS            50u             /* no PC, or one that put the port to sleep */

struct trb {
	uint32_t bpl, bph, size, ctrl;
};

enum { EP0_IDLE, EP0_SETUP, EP0_DATA, EP0_STATUS_WAIT, EP0_STATUS };

static unsigned steps;
static vm_offset_t regs;
static volatile uint8_t *dma;
static uint64_t dma_pa;
static uint32_t ev_pos;
static thread_call_t call;
static int stage;                       /* how far the bring-up got: 0 none ... 5 */
static bool started, connected, high_speed;

/*
 * The link's own state is all there is to tell a cable that went and came back: VBUS is forced valid, so no disconnect
 * is seen. A PC's reset without a SETUP after it, four in a row (or twelve without a configuration), means the link is
 * stuck on the old transfers: it is restarted, as Android does on every attach, at most every 2 s, doubling to 30 s.
 * No PC heard for 5 s and never configured: the same, five times at most (a wall charger never talks).
 *
 * Round 136 (boot 139): after those five (49 s) nothing tried again, and a PC whose port had given up on the phone
 * while it restarted did not see it for 18 minutes, until the cable was taken out and put back. Nothing here can tell
 * a cable from none, so after the five it goes on, slowly: every half minute the pull-up is taken off for a second
 * (a cable taken out, to the PC) and the link restarted. The first three say so, then one in thirty.
 */
#define STORM_NO_SETUP          4
#define STORM_NO_CONFIG         12
#define RESTART_WAIT_FIRST      2       /* seconds */
#define RESTART_WAIT_MOST       30
#define QUIET_SECONDS           5
#define QUIET_RESTARTS          5
#define SLOW_DROP_MS            1000    /* round 136: the pull-up off this long before a slow retry */
#define SLOW_SAID               3       /* slow retries that say so; then one in SLOW_SAID_EVERY */
#define SLOW_SAID_EVERY         30
#define ASLEEP_SECONDS          2       /* no frame from the PC for this long: polled less */
/*
 * Round 149: the charger's chip does tell a cable from none (B2LBattery.cpp reads it every second or so). In boot 157 the
 * link was restarted 425 times with nothing in the socket, its analogue part on for all of three and a half hours; the stock
 * phone has it off. Now it goes off five seconds after the socket lost its voltage, and nothing polls but for the cable.
 * When the charger is not heard it is as before. Allowed by the dark's measures (b2l_dark.h), b2l_usb_rest=0 leaves it out.
 */
#define REST_AFTER_MS           5000
#define REST_LOOK_MS            1000
#define REST_SAID               6       /* times it says so; then one in twenty */
extern int b2l_battery_cable(void);     /* 1: the socket has a voltage, 0: none, -1: not known */
void b2l_usb_rest_allow(void);
static volatile bool rest_allowed;
static bool resting;
static uint64_t no_cable_since;         /* 0: there is one, or nobody knows */
static uint32_t n_rests;
static bool watch_storms = true;        /* the console's usb watch */
static bool want_restart;               /* the console's usb restart */
static uint32_t want_drop_ms;           /* the console's usb drop */
static uint32_t resets_no_setup, resets_no_config, quiet_restarts;
static uint32_t slow_restarts;          /* round 136: the retries after the five */
static uint64_t slow_drop_until;        /* the pull-up is off for a slow retry until then; 0: it is not */
static bool restart_unsaid;             /* this restart is not written to the log */
static uint64_t last_heard;             /* mach_absolute_time of the PC's last frame or reset, or of the last restart */
static uint32_t last_sof;
static uint32_t restart_wait = RESTART_WAIT_FIRST;
static uint64_t restart_after;          /* mach_absolute_time before which nothing restarts the link */
static uint64_t n_restarts;
static uint32_t say_resets = 16, say_setups = 64, say_waits = 3;       /* log lines left; a restart gives some back */

static struct usbacm acm;
static struct usbacm_line cline;
static int ep0_state;
static bool ep0_in, ep0_three;          /* the data stage's direction; a data stage there was */
static uint16_t ep0_out_len;
static int ep0_status_pep = -1, ep0_notready_pep = -1;
static struct { bool active; uint32_t rsc; uint32_t len; } pep[NPEPS];

/*
 * Round 158, b2l_usb_remote.h: the phone from the PC. Open from the owner's key until the port closes, the cable goes or
 * `shut`; closed again, no finger and no key stays down. What is asked for is done in its order, one thing after the
 * other, in this driver's own thread.
 */
#define REMOTE_ACTS             64u
#define REMOTE_TELL_MS          4u      /* a moving finger is told this often: 250 times a second */
#define REMOTE_REFUSED_MS       2000u   /* no key is looked at for so long after a wrong one */
extern void b2l_hid_touch_shown(int second, int down, int x, int y);    /* hid/B2LHID.cpp */
extern void b2l_hid_key(int key, int down);
extern void b2l_sleep_ask(uint32_t seconds, bool chip);        /* B2LSleep.h */
extern void b2l_sleep_switch(int what, char *out, size_t room);        /* the same */
extern int b2l_fb_display_is_off(void);         /* B2LFramebuffer.cpp */
extern void b2l_fb_answer_finger(int down);
extern void b2l_fb_shown_size(uint32_t *width, uint32_t *height);
extern int b2l_fb_grab(unsigned by, uint8_t *out, uint32_t room);
extern void b2l_cpu_touch_boost(void);          /* B2LMali.cpp */
/* B2LKeyStore.cpp, docs/passcode.md: does the phone ask for its unlock code; one from here, looked at on a thread of its own as it
 * takes a while, and counted like any other; what came of it: -1 not yet, 0 right, 1 wrong, 2 wait, 3 it cannot be looked at */
extern bool b2l_code_asked_for(void);
extern bool b2l_code_by_cable(const char *code, size_t n);
extern int b2l_code_cable_answer(void);
/*
 * Round 179, docs/vault.md: what the vault is asked for, by whoever has opened the remote. It walks the files' tree and waits for the
 * disk, so a thread of its own does it. Its answer is in the log; the number on paper, which opens the files without the code, goes
 * to the PC beside the log, as a picture does, and is kept nowhere.
 */
#define VAULT_NUMBER            45u             /* B2L_VAULT_TEXT */
extern void apfs_rw_vault(const char *path, const char *verb, const char *arg, char *out, size_t room, char aside[VAULT_NUMBER]);
enum { VAULT_IDLE, VAULT_ASKED, VAULT_SAID };
static struct {
	uint32_t state;
	char ask[B2L_REMOTE_CODE_MOST + 1], out[3072], number[VAULT_NUMBER];
} vault;
volatile struct b2l_remote_slot b2l_remote_slot_image = { B2L_REMOTE_MAGIC_INIT, { 0 } };
static struct {
	bool open, running, finger, key;
	bool going;                             /* the transfer under way is of the picture */
	uint32_t first, count, done;
	uint64_t since, told, refused;          /* mach_absolute_time */
	int x, y, apart;                        /* apart: 0 with one finger */
	struct b2l_remote_act acts[REMOTE_ACTS];
	struct b2l_remote_shot shot;
	uint8_t *pixels;                        /* the picture on its way; NULL: none */
	char code[B2L_REMOTE_CODE_MOST + 2];    /* until it is handed over; or what the vault is asked */
	bool secret;                            /* (what is on its way is the number, not a picture) */
	uint32_t room;
} remote;
/*
 * Round 172, b2l_usb_send.h: a file from the PC, for whoever opened the remote. After the line `send' and the phone's word that it is
 * ready, the port carries the file's bytes and no lines. Were it to end before all of them came -- the disk, the PC -- those still on
 * their way are bytes of a file and would be read as lines: they are thrown away, to the last or until the port is opened anew.
 */
#define SEND_RING               (4u << 20)      /* a power of two */
static struct b2l_send sending;
static uint64_t send_due;               /* bytes of it still to come */
static bool send_waste;                 /* and nobody wants them */
static bool send_told;
static uint64_t send_since;
static uint32_t out_at = OUT_OFF;       /* where the transfer from the PC under way goes */
static void send_drop(void);
static void remote_shot_drop(void);
static void remote_shut(void);
static void remote_step(void);
static bool remote_line(const char *verb, char *arg);

static uint64_t n_resets, n_setups, n_stalls, n_in, n_out, n_events, last_phy_say;
static const char *usb_state = "off";

static struct b2l_usb_log log_out;
static const struct b2l_usb_log_source log_source = {
	.end = b2l_log_console_end, .read = b2l_log_console_read, .kept = B2L_LOG_TEXT_CAPACITY - 65536u,
};

static inline uint32_t
rd(uint32_t off)
{
	return reg_rd(regs, off);
}

static inline void
wr(uint32_t off, uint32_t value)
{
	reg_wr(regs, off, value);
}

static uint64_t
ms_since(uint64_t then)
{
	uint64_t now = mach_absolute_time(), ns = 0;

	absolutetime_to_nanoseconds(now > then ? now - then : 0, &ns);
	return ns / NSEC_PER_MSEC;
}

static inline volatile struct trb *
trb_of(int p)
{
	return (volatile struct trb *)(uintptr_t)(dma + TRB_OFF((uint32_t)p));
}

static inline uint64_t
trb_pa(int p)
{
	return dma_pa + TRB_OFF((uint32_t)p);
}

/* ---- endpoint commands ---- */

static int
depcmd(int p, uint32_t cmd, uint32_t p0, uint32_t p1, uint32_t p2, uint32_t *out)
{
	uint32_t base = DEP_BASE((uint32_t)p), v = 0;

	wr(base + DEPCMDPAR2, p2);
	wr(base + DEPCMDPAR1, p1);
	wr(base + DEPCMDPAR0, p0);
	wr(base + DEPCMD, cmd | DEPCMD_CMDACT);
	for (int us = 0; us < 5000; us++) {
		v = rd(base + DEPCMD);
		if (!(v & DEPCMD_CMDACT)) {
			if (out != NULL) {
				*out = v;
			}
			if (DEPCMD_STATUS(v) != 0) {
				say("endpoint %d command %x: status %u\n", p, cmd & 0xf, DEPCMD_STATUS(v));
				return EIO;
			}
			return 0;
		}
		delay(1);
	}
	say("endpoint %d command %x: no answer in 5 ms (DEPCMD %08x)\n", p, cmd & 0xf, v);
	return ETIMEDOUT;
}

static int
start_xfer(int p, uint64_t buf_pa, uint32_t len, uint32_t trbctl)
{
	volatile struct trb *t = trb_of(p);
	uint32_t v = 0;
	uint64_t tp = trb_pa(p);

	t->bpl = (uint32_t)buf_pa;
	t->bph = (uint32_t)(buf_pa >> 32);
	t->size = len & TRB_SIZE_MASK;
	t->ctrl = trbctl | TRB_CTRL_LST | TRB_CTRL_IOC | TRB_CTRL_ISP_IMI | TRB_CTRL_HWO;
	__asm__ volatile ("dsb sy" ::: "memory");
	if (depcmd(p, CMD_STARTTRANSFER, (uint32_t)(tp >> 32), (uint32_t)tp, 0, &v) != 0) {
		return EIO;
	}
	pep[p].active = true;
	pep[p].rsc = DEPCMD_RSC_IDX(v);
	pep[p].len = len;
	return 0;
}

static void
end_xfer(int p)
{
	if (!pep[p].active) {
		return;
	}
	(void)depcmd(p, CMD_ENDTRANSFER | DEPCMD_HIPRI_FORCERM | DEPCMD_PARAM(pep[p].rsc), 0, 0, 0, NULL);
	delay(100);             /* as gadget.c's dwc3_stop_active_transfer waits */
	pep[p].active = false;
	if (p == PEP_IN && remote.going) {
		remote.going = false;
		remote_shot_drop();             /* half a picture is none: the PC asks again */
	} else if (p == PEP_IN) {
		b2l_usb_log_again(&log_out);    /* the PC did not take it all: the same again when it can */
	}
}

static int
ep_config(int p, uint32_t type, uint32_t mps, uint32_t action, uint32_t interval_m1)
{
	uint32_t p0 = DEPCFG_EP_TYPE(type) | DEPCFG_MPS(mps) | action;
	uint32_t p1 = DEPCFG_XFER_COMPLETE_EN | DEPCFG_EP_NUMBER((uint32_t)p);

	if (p & 1) {
		p0 |= DEPCFG_FIFO_NUMBER((uint32_t)p >> 1);
	}
	if (type == 0) {
		p1 |= DEPCFG_XFER_NOT_READY_EN;
	} else {
		p1 |= DEPCFG_XFER_IN_PROGRESS_EN;
	}
	if (type == 3) {
		p1 |= DEPCFG_BINTERVAL_M1(interval_m1);
	}
	return depcmd(p, CMD_SETEPCONFIG, p0, p1, 0, NULL);
}

/* ---- endpoint 0 ---- */

static void
ep0_setup_start(void)
{
	ep0_state = EP0_SETUP;
	ep0_status_pep = -1;
	ep0_notready_pep = -1;
	if (start_xfer(0, dma_pa + EP0_OFF, 8, TRBCTL_CONTROL_SETUP) != 0) {
		ep0_state = EP0_IDLE;
	}
}

static void
ep0_stall(void)
{
	n_stalls++;
	(void)depcmd(0, CMD_SETSTALL, 0, 0, 0, NULL);
	ep0_setup_start();
}

static void
ep0_try_status(void)
{
	if (ep0_state != EP0_STATUS_WAIT || ep0_notready_pep != ep0_status_pep) {
		return;
	}
	ep0_state = EP0_STATUS;
	if (start_xfer(ep0_status_pep, dma_pa + EP0_OFF, 0, ep0_three ? TRBCTL_CONTROL_STATUS3 : TRBCTL_CONTROL_STATUS2) != 0) {
		ep0_stall();
	}
}

static void bulk_down(void);
static void bulk_up(void);
static void out_start(void);

static void
apply(const struct usbacm_reply *r)
{
	if (r->effects & USBACM_EFF_ADDRESS) {
		wr(DCFG, (rd(DCFG) & ~DCFG_DEVADDR_MASK) | DCFG_DEVADDR(r->value));    /* before the status stage (ep0.c:553) */
		say("address %u\n", r->value);
		usb_state = r->value ? "address" : "default";
	}
	if (r->effects & USBACM_EFF_CONFIG) {
		bulk_down();
		if (r->value) {
			bulk_up();
			usb_state = "configured";
			resets_no_config = 0;
			quiet_restarts = 0;
			slow_restarts = 0;
			restart_wait = RESTART_WAIT_FIRST;
			say("configured (%s speed)\n", high_speed ? "high" : "full");
		} else {
			usb_state = "address";
			say("unconfigured\n");
		}
	}
	if (r->effects & (USBACM_EFF_HALT | USBACM_EFF_CLEAR_HALT)) {
		int p = r->ep == USBACM_EP_OUT ? PEP_OUT : r->ep == USBACM_EP_IN ? PEP_IN : PEP_NOTIFY;

		if (r->effects & USBACM_EFF_HALT) {
			end_xfer(p);
			(void)depcmd(p, CMD_SETSTALL, 0, 0, 0, NULL);
		} else {
			end_xfer(p);    /* as __dwc3_gadget_ep_set_halt(0): a transfer left started never completes */
			(void)depcmd(p, CMD_CLEARSTALL, 0, 0, 0, NULL);
			if (p == PEP_OUT && steps >= 5) {
				out_start();
			}
		}
	}
	if (r->effects & USBACM_EFF_LINES) {
		say("the host %s the port (DTR %u RTS %u)\n", (acm.lines & 1) ? "opened" : "closed", acm.lines & 1, (acm.lines >> 1) & 1);
		if (!(acm.lines & 1)) {
			end_xfer(PEP_IN);
			remote_shut();
		} else if (send_waste) {
			/* opened anew: what comes from here on is lines */
			end_xfer(PEP_OUT);
			send_waste = false;
			send_due = 0;
			memset(&cline, 0, sizeof(cline));
			out_start();
		}
	}
}

static void
ep0_complete(int p)
{
	volatile struct trb *t = trb_of(p);
	uint32_t sts = TRB_SIZE_TRBSTS(t->size);
	struct usbacm_reply r;
	uint8_t pkt[8];

	switch (ep0_state) {
	case EP0_SETUP:
		for (int i = 0; i < 8; i++) {
			pkt[i] = dma[EP0_OFF + (uint32_t)i];
		}
		n_setups++;
		resets_no_setup = 0;
		usbacm_setup(&acm, pkt, &r);
		if (say_setups > 0 || n_setups % 100 == 0) {
			say_setups -= say_setups > 0 ? 1 : 0;
			static const char *const what[4] = { "stall", "status", "in", "out" };
			say("setup %llu: %02x %02x %02x%02x %02x%02x %02x%02x -> %s %u\n", n_setups, pkt[0], pkt[1], pkt[3], pkt[2],
			    pkt[5], pkt[4], pkt[7], pkt[6], what[r.action & 3], r.len);
		}
		apply(&r);
		switch (r.action) {
		case USBACM_STATUS:
			ep0_three = false;
			ep0_status_pep = 1;
			ep0_state = EP0_STATUS_WAIT;
			ep0_try_status();
			break;
		case USBACM_IN:
			for (uint32_t i = 0; i < r.len; i++) {
				dma[EP0_OFF + i] = r.data[i];
			}
			ep0_in = true;
			ep0_three = true;
			ep0_state = EP0_DATA;
			if (start_xfer(1, dma_pa + EP0_OFF, r.len, TRBCTL_CONTROL_DATA) != 0) {
				ep0_stall();
			}
			break;
		case USBACM_OUT:
			ep0_in = false;
			ep0_three = true;
			ep0_out_len = r.len;
			ep0_state = EP0_DATA;
			/* an OUT data stage is received in whole packets (ep0.c __dwc3_ep0_do_control_data) */
			if (start_xfer(0, dma_pa + EP0_OFF, USBACM_EP0_MPS, TRBCTL_CONTROL_DATA) != 0) {
				ep0_stall();
			}
			break;
		default:
			ep0_stall();
			break;
		}
		break;
	case EP0_DATA:
		if (sts == TRBSTS_SETUP_PENDING) {
			ep0_setup_start();
			break;
		}
		if (!ep0_in) {
			uint32_t got = USBACM_EP0_MPS - (t->size & TRB_SIZE_MASK);
			uint8_t data[USBACM_EP0_MPS];

			for (uint32_t i = 0; i < got && i < sizeof(data); i++) {
				data[i] = dma[EP0_OFF + i];
			}
			if (usbacm_out_done(&acm, data, MIN(got, (uint32_t)ep0_out_len), &r) == USBACM_STALL) {
				ep0_stall();
				break;
			}
			apply(&r);
		}
		ep0_status_pep = ep0_in ? 0 : 1;
		ep0_state = EP0_STATUS_WAIT;
		ep0_try_status();
		break;
	case EP0_STATUS:
		ep0_setup_start();
		break;
	default:
		break;
	}
}

static void
ep0_notready(int p, uint32_t status)
{
	if (status == DEPEVT_STATUS_CONTROL_STATUS) {
		ep0_notready_pep = p;
		ep0_try_status();
	}
}

/* ---- the serial port's endpoints ---- */

static void
bulk_down(void)
{
	end_xfer(PEP_OUT);
	end_xfer(PEP_IN);
	end_xfer(PEP_NOTIFY);
	wr(DALEPENA, rd(DALEPENA) & ~((1u << PEP_OUT) | (1u << PEP_IN) | (1u << PEP_NOTIFY)));
}

static void
out_start(void)
{
	const uint32_t mps = high_speed ? USBACM_HS_BULK : USBACM_FS_BULK;
	uint32_t n = mps;

	if (acm.config == 0 || (acm.halted & 1) || pep[PEP_OUT].active) {
		return;
	}
	out_at = OUT_OFF;
	if (send_due != 0) {
		/* (no more than is to come: a transfer that ends with a whole packet ends only when it is full) */
		n = send_due < RECV_CHUNK ? ((uint32_t)send_due + mps - 1) / mps * mps : RECV_CHUNK;
		if (!send_waste && (b2l_send_state(&sending) == B2L_SEND_OPENING || b2l_send_free(&sending.ring) < n)) {
			return;                 /* the PC waits; send_step() comes back here */
		}
		out_at = RECV_OFF;
	}
	(void)start_xfer(PEP_OUT, dma_pa + out_at, n, TRBCTL_NORMAL);
}

static void
bulk_up(void)
{
	uint32_t mps = high_speed ? USBACM_HS_BULK : USBACM_FS_BULK;

	if (ep_config(PEP_OUT, 2, mps, DEPCFG_ACTION_INIT, 0) != 0 || ep_config(PEP_IN, 2, mps, DEPCFG_ACTION_INIT, 0) != 0 ||
	    ep_config(PEP_NOTIFY, 3, 16, DEPCFG_ACTION_INIT, high_speed ? 8 : 0) != 0) {
		say("the bulk endpoints could not be configured\n");
		return;
	}
	wr(DALEPENA, rd(DALEPENA) | (1u << PEP_OUT) | (1u << PEP_IN) | (1u << PEP_NOTIFY));
	if (steps >= 5) {
		out_start();
	}
}

/* the log, one bulk IN transfer at a time, while the PC has the port open; a picture goes before it, whole */
static void
pump_in(void)
{
	uint32_t n = 0;

	if (stage < 5 || acm.config == 0 || !(acm.lines & 1) || pep[PEP_IN].active || (acm.halted & 2)) {
		return;
	}
	remote.going = false;
	if (remote.pixels != NULL) {
		n = b2l_remote_shot_fill(&remote.shot, dma + IN_OFF, IN_CHUNK);
		if (n != 0 && start_xfer(PEP_IN, dma_pa + IN_OFF, n, TRBCTL_NORMAL) == 0) {
			remote.going = true;
			return;
		}
		remote_shot_drop();             /* all of it is there, or it cannot go */
		n = 0;
	}
	if (log_out.unsaid != 0) {
		n = (uint32_t)snprintf((char *)(uintptr_t)(dma + IN_OFF), 80, "\r\n[B2L USB: %u bytes of log overwritten before being read]\r\n",
		    log_out.unsaid);
		log_out.unsaid = 0;
	}
	n += b2l_usb_log_fill(&log_out, &log_source, dma + IN_OFF + n, IN_CHUNK - n);
	if (n != 0 && start_xfer(PEP_IN, dma_pa + IN_OFF, n, TRBCTL_NORMAL) != 0) {
		b2l_usb_log_again(&log_out);
	}
}

static void console(char *line);

static void
bulk_complete(int p)
{
	volatile struct trb *t = trb_of(p);
	uint32_t left = t->size & TRB_SIZE_MASK, done = pep[p].len > left ? pep[p].len - left : 0;

	if (p == PEP_IN) {
		n_in += done;
		pump_in();
	} else if (p == PEP_OUT) {
		uint32_t i = 0;

		n_out += done;
		if (send_due != 0) {
			i = done < send_due ? done : (uint32_t)send_due;
			if (!send_waste && b2l_send_state(&sending) == B2L_SEND_GOING) {
				b2l_send_put(&sending.ring, (const uint8_t *)(uintptr_t)(dma + out_at), i);
				b2l_send_wake(&sending);
			}
			send_due -= i;
			send_waste = send_waste && send_due != 0;
		}
		while (i < done) {
			if (usbacm_line_feed(&cline, dma[out_at + i++])) {
				console(cline.line);
				if (send_due != 0) {
					break;          /* (a line's second end, say: the file begins after the phone's word) */
				}
			}
		}
		out_start();
	}
}

/* ---- device events ---- */

static void
on_reset(void)
{
	n_resets++;
	last_heard = mach_absolute_time();
	resets_no_setup++;
	resets_no_config++;
	if (say_resets > 0) {
		say_resets--;
		say("bus reset %llu\n", n_resets);
	}
	bulk_down();
	(void)depcmd(PEP_OUT, CMD_CLEARSTALL, 0, 0, 0, NULL);
	(void)depcmd(PEP_IN, CMD_CLEARSTALL, 0, 0, 0, NULL);
	(void)depcmd(PEP_NOTIFY, CMD_CLEARSTALL, 0, 0, 0, NULL);
	wr(DCFG, rd(DCFG) & ~DCFG_DEVADDR_MASK);
	usbacm_reset(&acm);
	usb_state = "default";
	if (ep0_state != EP0_SETUP) {
		end_xfer(0);
		end_xfer(1);
		ep0_setup_start();
	}
}

static void
on_connect_done(void)
{
	uint32_t speed = rd(DSTS) & DSTS_CONNECTSPD;

	high_speed = speed == 0;
	acm.high_speed = high_speed;
	connected = true;
	(void)ep_config(0, 0, USBACM_EP0_MPS, DEPCFG_ACTION_MODIFY, 0);
	(void)ep_config(1, 0, USBACM_EP0_MPS, DEPCFG_ACTION_MODIFY, 0);
	if (say_resets > 0 || n_resets % 100 == 0) {
		say("connected at %s speed (DSTS %08x)\n", speed == 0 ? "high" : speed == 4 ? "super (unexpected)" : "full", rd(DSTS));
	}
}

static void
events(void)
{
	uint32_t count = rd(GEVNTCOUNT) & GEVNTCOUNT_MASK;

	/* Round 144: the events, and the TRBs and data they speak of, are read after the count, as Linux's readl does it.
	 * The count is a device's register and they are ordinary memory: without this the processor may have read an
	 * event's word before the controller wrote it, and an old event would be taken for the new one. */
	__asm__ volatile ("dmb oshld" ::: "memory");
	while (count >= 4) {
		uint32_t ev = *(volatile uint32_t *)(dma + EVT_OFF + ev_pos);

		ev_pos = (ev_pos + 4) % EVT_SIZE;
		count -= 4;
		n_events++;
		if (!(ev & 1)) {
			int p = (int)((ev >> 1) & 0x1f);
			uint32_t type = (ev >> 6) & 0xf, status = (ev >> 12) & 0xf;

			if (p < NPEPS && type == DEPEVT_XFERCOMPLETE) {
				pep[p].active = false;
				if (p <= 1) {
					ep0_complete(p);
				} else {
					bulk_complete(p);
				}
			} else if (p <= 1 && type == DEPEVT_XFERNOTREADY) {
				ep0_notready(p, status & 3);
			}
		} else if (((ev >> 1) & 0x7f) == 0) {
			switch ((ev >> 8) & 0xf) {
			case DEVT_DISCONNECT:
				say("disconnected\n");
				connected = false;
				bulk_down();
				usbacm_reset(&acm);
				usb_state = "waiting";
				break;
			case DEVT_RESET:
				on_reset();
				break;
			case DEVT_CONNECT_DONE:
				on_connect_done();
				break;
			default:
				break;
			}
		}
		wr(GEVNTCOUNT, 4);
	}
}

/* ---- the console: a line from the PC, the answers into the log and so back to it ---- */

static void
phy_state(char *out, unsigned size)
{
	uint32_t test = reg_rd(usbcon, HSP_TEST);

	snprintf(out, size, "line %s, UTMI %08x, SIDDQ %u", linestates[HSP_TEST_LINESTATE(test)], reg_rd(usbcon, UTMI),
	    (test & HSP_TEST_SIDDQ) ? 1 : 0);
}

static void
say_link(const char *when)
{
	char st[80];

	phy_state(st, sizeof(st));
	say("link %s: %s (%s); DCTL %08x DCFG %08x DSTS %08x DALEPENA %08x events %08x\n", when, usb_state, st, rd(DCTL), rd(DCFG),
	    rd(DSTS), rd(DALEPENA), rd(GEVNTCOUNT));
	say("link %s: ep0 state %d, OUT %d (%08x %08x), IN %d (%08x %08x); bulk IN %d OUT %d, config %u lines %u; %llu resets, "
	    "%llu requests, %u/%u resets since a SETUP/a configuration, %llu restarts\n", when, ep0_state, pep[0].active,
	    trb_of(0)->size, trb_of(0)->ctrl, pep[1].active, trb_of(1)->size, trb_of(1)->ctrl, pep[PEP_IN].active,
	    pep[PEP_OUT].active, acm.config, acm.lines, n_resets, n_setups, resets_no_setup, resets_no_config, n_restarts);
}

/* A value too long for one line of the log (kern.apfs_rw's counts): by its own lines, a long one in pieces. */
#define CONSOLE_LONG            8192u
static void
console_sysctl_long(const char *name)
{
	size_t len = CONSOLE_LONG - 1;
	char *text = kalloc_data(CONSOLE_LONG, Z_WAITOK | Z_ZERO);
	int error = text == NULL ? ENOMEM : kernel_sysctlbyname(name, text, &len, NULL, 0);

	if (error != 0) {
		say("sysctl %s: error %d\n", name, error);
	}
	for (char *at = text; error == 0 && *at != 0;) {
		char piece[181];
		size_t n = 0;

		while (n < sizeof(piece) - 1 && at[n] != 0 && at[n] != '\n') {
			piece[n] = at[n];
			n++;
		}
		piece[n] = 0;
		say("%s\n", piece);
		at += n + (at[n] == '\n');
	}
	if (text != NULL) {
		kfree_data(text, CONSOLE_LONG);
	}
}

/* sysctl NAME: an integer's or a string's value, read only. The kernel may reach only those marked CTLFLAG_KERN. */
static void
console_sysctl(const char *name)
{
	union { char s[256]; int32_t i; int64_t q; } v;
	size_t len = sizeof(v.s) - 1;
	bool text = true;

	memset(&v, 0, sizeof(v));
	int error = kernel_sysctlbyname(name, &v, &len, NULL, 0);
	if (error == ENOMEM) {
		console_sysctl_long(name);
		return;
	}
	if (error != 0) {
		say("sysctl %s: error %d%s\n", name, error, error == EPERM ? " (not one the kernel may read)" : "");
		return;
	}
	for (size_t i = 0; i < len; i++) {
		if (v.s[i] == 0 && i + 1 == len) {
			break;
		}
		if (v.s[i] < 32 || v.s[i] > 126) {
			text = false;
		}
	}
	if (text && len > 0) {
		say("%s = %s\n", name, v.s);
	} else if (len == 4) {
		say("%s = %d\n", name, v.i);
	} else if (len == 8) {
		say("%s = %lld\n", name, v.q);
	} else {
		say("%s: %lu bytes, not shown\n", name, (unsigned long)len);
	}
}

static int
console_ps_one(proc_t p, void *count)
{
	char name[64];
	int pid = proc_pid(p);

	proc_name(pid, name, sizeof(name));
	say("%6d %6d %s\n", pid, proc_ppid(p), name);
	(*(int *)count)++;
	return PROC_RETURNED;
}

static void
console_usb(const char *arg)
{
	if (*arg == 0) {
		say_link("now");
	} else if (strcmp(arg, "restart") == 0) {
		want_restart = true;            /* tick() does it, after this event */
	} else if (strncmp(arg, "drop ", 5) == 0) {
		uint32_t ms = 0;

		for (const char *p = arg + 5; *p >= '0' && *p <= '9' && ms < 10000; p++) {
			ms = ms * 10 + (uint32_t)(*p - '0');
		}
		want_drop_ms = ms == 0 ? 3000 : ms > 10000 ? 10000 : ms;
	} else if (strcmp(arg, "watch off") == 0 || strcmp(arg, "watch on") == 0) {
		watch_storms = arg[7] == 'n';
		say("the check for a stuck link: %s\n", watch_storms ? "on" : "off");
	} else {
		say("usb [restart | drop MS | watch on|off]\n");
	}
}

/*
 * metal [NAME[,NAME...] | all | off]: the programs that see the Metal device besides backboardd
 * and the widgets', and with -NAME one that does not, from their next start to the next boot. kern.bootargs carries the list to
 * them (patch 0077): programs in a sandbox can read that one.
 */
extern char b2l_metal_apps[160];
extern void b2l_task_dump(const char *name);    /* osfmk/arm64/b2l_task_dump.h */
extern void b2l_task_memory_named(const char *name);    /* the same */

static void
console_metal(const char *arg)
{
	size_t n = strlen(arg);

	for (size_t i = 0; i < n; i++) {
		char c = arg[i];
		if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' ||
		    c == '-' || c == ',')) {
			say("metal [NAME[,NAME...] | -NAME | all | off]\n");
			return;
		}
	}
	if (n >= sizeof(b2l_metal_apps)) {
		say("metal: %lu characters at most\n", (unsigned long)sizeof(b2l_metal_apps) - 1);
		return;
	}
	if (strcmp(arg, "off") == 0) {
		b2l_metal_apps[0] = 0;
	} else if (n != 0) {
		memcpy(b2l_metal_apps, arg, n + 1);
	}
	say("metal: also shown to %s (a -NAME: not shown), from their next start\n", b2l_metal_apps[0] ? b2l_metal_apps : "no one");
}

/* flip [one | newest | queue], touch [raw | HZ]: round 140's two changes to how motion looks, switched on a running
 * phone to compare them by eye. Until the next boot. */
extern const char *b2l_fb_flip_set(int mode);   /* B2LFramebuffer.cpp, b2l_flip.h */
extern unsigned b2l_touch_hz_set(int hz);       /* B2LInput.cpp, b2l_touch_pace.h */

static void
console_flip(const char *arg)
{
	static const char *const names[] = { "one", "newest", "queue" };
	int mode = -1;

	for (int i = 0; i < 3; i++) {
		if (strcmp(arg, names[i]) == 0) {
			mode = i;
		}
	}
	if (mode < 0 && *arg != 0) {
		say("flip [one | newest | queue]\n");
		return;
	}
	say("flip: %s for the panel's pictures\n", b2l_fb_flip_set(mode));
}

/* pages [on | off]: round 176, iOS's own pictures on the panel, enlarged by the display controller (B2LPages.h) */
extern int b2l_fb_pages_set(int on, uint64_t out[5]);

static void
console_pages(const char *arg)
{
	const int on = strcmp(arg, "on") == 0 ? 1 : strcmp(arg, "off") == 0 ? 0 : -1;
	uint64_t n[5];

	if (on < 0 && *arg != 0) {
		say("pages [on | off]\n");
		return;
	}
	const int now = b2l_fb_pages_set(on, n);
	say("pages: %s; %llu pictures without a copy, %llu copied because one waited, %llu because their memory is in pieces; iOS was told "
	    "\"busy\" %llu times, and waited in vain %llu\n", now == 1 ? "on" : now == 0 ? "off" : now == -1 ? "off until the next start (see the log)" :
	    "never in this start (b2l_pages=0)", n[0], n[1], n[2], n[3], n[4]);
}

/* ease [on | off]: round 176, the GPU's clock with little to do (b2l_gpu_ease.h), to compare the two on a running phone */
extern int b2l_gpu_ease_set(int on, uint32_t *khz);     /* B2LMali.cpp */
static void
console_ease(const char *arg)
{
	const int on = strcmp(arg, "on") == 0 ? 1 : strcmp(arg, "off") == 0 ? 0 : -1;
	uint32_t khz = 0;

	if (on < 0 && *arg != 0) {
		say("ease [on | off]\n");
		return;
	}
	const int is = b2l_gpu_ease_set(on, &khz);
	say("ease: the GPU's clock %s; for work now %u MHz\n", is ? "comes down with little to do" : "is at the top for any work", khz / 1000);
}

/* Round 177: where the camera's hole is, in tenths of a point (b2l_home_screen.c): seen when the island next changes */
extern int b2l_island_change(const char *arg, int32_t now[7]);
static void
console_island(const char *arg)
{
	int32_t v[7];

	if (b2l_island_change(arg, v) < 0) {
		say("island [on | off | X Y [ACROSS [SENSOR [CLEAR [DOT]]]]] in tenths of a point\n");
		return;
	}
	say("island: %s; the hole at %d,%d, %d wide; %d for iOS, content %d away, the dot at %d\n", v[0] ? "around the hole" : "iOS's own", v[1], v[2], v[3],
	    v[4], v[5], v[6]);
}

/*
 * Round 182: what this phone's Wi-Fi can do for AirDrop, for the kernel's log (osfmk/arm64/b2l_wifi_cell.h; docs/airdrop.md). "ask" asks the
 * chip; "cell" is on the air, as a station of Apple's direct link, for some seconds on one of its three channels; "listen" the same without
 * a cell. The network is left for as long as it takes.
 */
extern int b2l_wifi_sta_cell(unsigned what, unsigned channel, unsigned seconds);        /* b2l_wifi_sta.c */
extern int b2l_bt_linked(void);         /* B2LBluetooth.cpp */
static void
console_airdrop(const char *arg)
{
	static const struct { const char *word; unsigned what; } words[] = { { "ask", 1 }, { "cell", 2 | 8 }, { "listen", 4 | 8 }, { "hear", 2 } };
	unsigned what = 0, n[2] = { 44, 30 };
	size_t length = 0;

	for (unsigned i = 0; i < sizeof(words) / sizeof(words[0]) && what == 0; i++) {
		length = strlen(words[i].word);
		what = strncmp(arg, words[i].word, length) == 0 && (arg[length] == 0 || arg[length] == ' ') ? words[i].what : 0;
	}
	arg += what ? length : 0;
	for (int i = 0; what != 0 && i < 2; i++) {
		unsigned v = 0;

		while (*arg == ' ') {
			arg++;
		}
		if (*arg == 0) {
			break;
		}
		while (*arg >= '0' && *arg <= '9' && v < 1000) {
			v = v * 10 + (unsigned)(*arg++ - '0');
		}
		n[i] = v;
	}
	if (what == 0 || *arg != 0 || (n[0] != 6 && n[0] != 44 && n[0] != 149) || n[1] < 5 || n[1] > 60) {
		say("airdrop ask | cell | hear | listen [6 | 44 | 149 [SECONDS, 5 to 60]]: a trial; the network is left meanwhile\n");
		return;
	}
	if (b2l_bt_linked()) {
		say("airdrop: not with a Bluetooth link, which may be the car's\n");
		return;
	}
	const int error = b2l_wifi_sta_cell(what, n[0], n[1]);
	say("airdrop: %s (%d)%s\n", error == 0 ? "asked of the radio" : error == EBUSY ? "one waits already" : "the radio is off", error,
	    error == 0 ? ": what comes of it is in the log" : "");
}

/* Round 176: a file's clones with its own blocks, as Apple's. On the volume itself it is said: builds before 165 then refuse it */
extern int apfs_rw_clones(const char *path, int on, uint64_t sum[6]);  /* apfs_rw.c */
static void
console_clones(const char *arg)
{
	const int on = strcmp(arg, "on") == 0 ? 1 : strcmp(arg, "off") == 0 ? 0 : -1;
	uint64_t n[6];

	if (on < 0 && *arg != 0) {
		say("clones [on | off]: off gives each file its own blocks again, for a build before 165\n");
		return;
	}
	const int is = apfs_rw_clones("/private/var", on, n);
	say("clones: %s; since the start %llu shared their blocks (%llu MB), %llu were copies (%llu MB); %llu MB copied when written, %llu MB shared now\n",
	    is < 0 ? "no such volume" : is ? "share their blocks" : "are copies", n[0], n[1] >> 8, n[2], n[3] >> 8, n[4] >> 8, n[5] >> 8);
}

static void
console_touch(const char *arg)
{
	int hz = -1;

	if (strcmp(arg, "raw") == 0) {
		hz = 0;
	} else if (*arg != 0) {
		hz = 0;
		for (const char *c = arg; *c != 0; c++) {
			hz = *c >= '0' && *c <= '9' && hz < 10000 ? hz * 10 + (*c - '0') : 10000;
		}
		if (hz < 60 || hz > 1000) {
			say("touch [raw | HZ], from 60 to 1000\n");
			return;
		}
	}
	const unsigned now = b2l_touch_hz_set(hz);
	if (now == 0) {
		say("touch: a moving finger is told as the panel's reports come\n");
	} else {
		say("touch: a moving finger is told %u times a second\n", now);
	}
}

extern int b2l_kbd_is_ready(void);      /* bsd/kern/b2l_userspace_seed.h */
extern void b2l_kbd_set(int on);

/* library [on | off]: our library in the apps that start from now on (userspace/b2l-kbd.c), until the next boot. */
static void
console_library(const char *arg)
{
	if (strcmp(arg, "on") == 0 || strcmp(arg, "off") == 0) {
		b2l_kbd_set(arg[1] == 'n');
	} else if (*arg != 0) {
		say("library [on | off]\n");
		return;
	}
	say("library: %s the apps that start from now on\n", b2l_kbd_is_ready() ? "in" : "not in");
}

/* launch [on | off]: what the apps that start from now on do in their first three seconds, in the log. Until the next boot.
 * launch NAME: what this program, which runs already, does in the next three. */
extern int b2l_launch_set(int on);      /* osfmk/arm64/b2l_persistent_log.c */
extern int b2l_launch_follow(const char *name);

static void
console_launch(const char *arg)
{
	int on = -1;

	if (strcmp(arg, "on") == 0 || strcmp(arg, "off") == 0) {
		on = arg[1] == 'n';
	} else if (*arg != 0) {
		if (b2l_launch_follow(arg)) {
			say("launch: %s, for 3 s\n", arg);
		} else {
			say("launch: one at a time, not %s now (launch [on | off | NAME])\n", arg);
		}
		return;
	}
	say("launch: the apps that start are %s\n", b2l_launch_set(on) ? "followed for 3 s" : "not followed");
}

/* ---- the phone from the PC ---- */

static void
remote_shot_drop(void)
{
	if (remote.pixels != NULL) {
		if (remote.secret) {
			memset_s(remote.pixels, remote.room, 0, remote.room);
		}
		kfree_data(remote.pixels, remote.room);
	}
	remote.pixels = NULL;
	remote.secret = false;
	remote.shot = (struct b2l_remote_shot){ .at = 0 };
}

/* One finger, or two at their distance from the middle. */
static void
remote_fingers(int down)
{
	b2l_hid_touch_shown(0, down, remote.x - remote.apart, remote.y);
	if (remote.apart != 0) {
		b2l_hid_touch_shown(1, down, remote.x + remote.apart, remote.y);
	}
}

static void
remote_release(void)
{
	if (remote.finger) {
		remote.finger = false;
		remote_fingers(0);
		b2l_fb_answer_finger(0);
	}
	if (remote.key) {
		remote.key = false;
		b2l_hid_key(remote.acts[remote.first].number, 0);
	}
}

static void
remote_shut(void)
{
	if (!remote.open) {
		return;
	}
	remote_release();
	send_drop();
	remote_shot_drop();             /* (what the controller has is a copy) */
	remote.open = remote.running = false;
	remote.first = remote.count = 0;
	memset(remote.code, 0, sizeof(remote.code));
	say("remote: shut after %u\n", remote.done);
}

/* The picture made ready to go. */
static void
remote_look(unsigned by)
{
	uint32_t w = 0, h = 0;
	int answer;

	b2l_fb_shown_size(&w, &h);
	w /= by;
	h /= by;
	if (w == 0 || h == 0) {
		say("remote: no picture: none yet\n");
		return;
	}
	remote.room = w * h * 3;
	remote.pixels = kalloc_data(remote.room, Z_WAITOK);
	if (remote.pixels == NULL) {
		say("remote: no picture: no memory\n");
		return;
	}
	answer = b2l_fb_grab(by, remote.pixels, remote.room);
	if (answer > 1) {
		remote_shot_drop();
		say("remote: no picture: %s\n", answer == ENXIO ? "the display is off" : "none yet");
		return;
	}
	remote.shot = (struct b2l_remote_shot){ .data = remote.pixels, .len = remote.room };
	remote.shot.head_len = (uint32_t)snprintf(remote.shot.head, sizeof(remote.shot.head), "\r\n<<B2L-SCREEN %u %u %u %u %u %08x>>\r\n",
	    w, h, by, answer, remote.room, (uint32_t)crc32(0, remote.pixels, remote.room));
}

static void
vault_thread(__unused void *arg, __unused wait_result_t wr)
{
	char *word = vault.ask;

	while (*word != 0 && *word != ' ') {
		word++;
	}
	while (*word == ' ') {
		*word++ = 0;
	}
	apfs_rw_vault("/private/var", vault.ask, word, vault.out, sizeof(vault.out), vault.number);
	memset_s(vault.ask, sizeof(vault.ask), 0, sizeof(vault.ask));
	__atomic_store_n(&vault.state, VAULT_SAID, __ATOMIC_RELEASE);
}

/* The vault asked; what is wrong, or NULL: it is being done. */
static const char *
vault_ask(const char *what)
{
	thread_t th;

	if (__atomic_load_n(&vault.state, __ATOMIC_ACQUIRE) == VAULT_ASKED) {
		return "what it was asked before is still being done";
	}
	/* (how it stands may be read, and the number on paper typed, on a phone that is locked: they open nothing that the code does not) */
	if (*what != 0 && strncmp(what, "key ", 4) != 0 && b2l_code_asked_for()) {
		return "the phone is locked (code CODE)";
	}
	snprintf(vault.ask, sizeof(vault.ask), "%s", what);
	vault.state = VAULT_ASKED;
	if (kernel_thread_start(vault_thread, NULL, &th) != KERN_SUCCESS) {
		vault.state = VAULT_IDLE;
		return "no thread";
	}
	thread_deallocate(th);
	return NULL;
}

/* What it said, and the number to the PC alone; false: not yet. */
static bool
vault_say(void)
{
	char *line = vault.out;

	if (__atomic_load_n(&vault.state, __ATOMIC_ACQUIRE) == VAULT_ASKED || (vault.number[0] != 0 && remote.pixels != NULL)) {
		return false;                   /* (the picture before it first) */
	}
	while (*line != 0) {
		char *end = line;

		while (*end != 0 && *end != '\n') {
			end++;
		}
		const bool more = *end != 0;
		*end = 0;
		while (*line == ' ') {
			line++;
		}
		say("remote: %s%s\n", strncmp(line, "vault:", 6) == 0 ? "" : "vault: ", line);
		line = more ? end + 1 : end;
	}
	if (vault.number[0] != 0) {
		remote.room = VAULT_NUMBER - 1;
		if ((remote.pixels = kalloc_data(remote.room, Z_WAITOK)) == NULL) {
			say("remote: vault: no memory to send the number with (vault paper makes another)\n");
		} else {
			memcpy(remote.pixels, vault.number, remote.room);
			remote.secret = true;
			remote.shot = (struct b2l_remote_shot){ .data = remote.pixels, .len = remote.room };
			remote.shot.head_len = (uint32_t)snprintf(remote.shot.head, sizeof(remote.shot.head), "\r\n<<B2L-PAPER %u %08x>>\r\n", remote.room,
			    (uint32_t)crc32(0, remote.pixels, remote.room));
		}
	}
	memset_s(&vault, sizeof(vault), 0, sizeof(vault));
	return true;
}

/* What the act at hand wants now; true once it is done. */
static bool
remote_act(const struct b2l_remote_act *act)
{
	const bool begins = !remote.running;
	uint64_t ms;
	int x, y;

	/* Whoever has the cable is not by that who knows the code. Asked when an act runs, not when it is typed: the code may be
	 * the one before it. The keys stay, as they do to a hand that holds the phone. */
	if ((act->kind == B2L_REMOTE_SCREEN || act->kind == B2L_REMOTE_TOUCH) && b2l_code_asked_for()) {
		say("remote: no %s: the phone is locked (code CODE)\n", act->kind == B2L_REMOTE_SCREEN ? "picture" : "finger");
		return true;
	}
	if (begins) {
		if (act->kind == B2L_REMOTE_SCREEN && remote.pixels != NULL) {
			return false;           /* the one before it first */
		}
		if (act->kind == B2L_REMOTE_TOUCH && b2l_fb_display_is_off()) {
			say("remote: no finger: the display is off\n");
			return true;            /* as the panel, which is not read then */
		}
		remote.running = true;
		remote.since = mach_absolute_time();
	}
	ms = ms_since(remote.since);
	switch (act->kind) {
	case B2L_REMOTE_SCREEN:
		remote_look(act->number);
		return true;
	case B2L_REMOTE_CODE: {
		static const char *const came[] = { "right", "WRONG", "wait: too many wrong ones", "none is set, or it could not be looked at" };
		int answer;

		if (begins) {
			const bool taken = b2l_code_by_cable(remote.code, strlen(remote.code));

			memset(remote.code, 0, sizeof(remote.code));
			if (!taken) {
				say("remote: no code: one is being looked at\n");
				return true;
			}
		}
		answer = b2l_code_cable_answer();
		if (answer < 0) {
			return false;
		}
		say("remote: code: %s\n", came[answer & 3]);
		return true;
	}
	case B2L_REMOTE_VAULT:
		if (begins) {
			const char *wrong = vault_ask(remote.code + 1);

			memset(remote.code, 0, sizeof(remote.code));
			if (wrong != NULL) {
				say("remote: vault: no: %s\n", wrong);
				return true;
			}
		}
		return vault_say();
	case B2L_REMOTE_PRESS:
		if (begins) {
			b2l_cpu_touch_boost();
			remote.key = true;
			b2l_hid_key(act->number, 1);
		}
		break;
	case B2L_REMOTE_TOUCH:
		if (!b2l_remote_finger(act, ms, &x, &y)) {
			remote.x = x;           /* it leaves from the end of its way */
			remote.y = y;
			remote.apart = b2l_remote_apart(act, ms);
			remote_fingers(1);
			break;
		}
		if (begins || ms / REMOTE_TELL_MS != remote.told) {
			remote.told = ms / REMOTE_TELL_MS;
			remote.x = x;
			remote.y = y;
			remote.apart = b2l_remote_apart(act, ms);
			if (begins) {
				b2l_cpu_touch_boost();
			}
			remote_fingers(1);
			if (begins) {
				remote.finger = true;
				b2l_fb_answer_finger(1);
			}
		}
		return false;
	default:
		break;
	}
	return ms >= (uint64_t)act->ms + act->hold;
}

static void
remote_step(void)
{
	if (!remote.open) {
		if (__atomic_load_n(&vault.state, __ATOMIC_ACQUIRE) == VAULT_SAID) {
			memset_s(&vault, sizeof(vault), 0, sizeof(vault));      /* (who asked has gone) */
		}
		return;
	}
	if (acm.config == 0 || !(acm.lines & 1)) {
		remote_shut();
		return;
	}
	if (remote.count == 0 || !remote_act(&remote.acts[remote.first])) {
		return;
	}
	remote_release();
	remote.running = false;
	remote.first = (remote.first + 1) % REMOTE_ACTS;
	remote.count--;
	remote.done++;
	if (remote.count == 0) {
		say("remote: idle after %u\n", remote.done);
	}
}

/* A line of the phone from the PC; false: it is another command's. */
/* `send N S SUM' */
static void
send_line(const char *arg)
{
	struct b2l_send_ask ask;
	const char *wrong = b2l_send_state(&sending) != B2L_SEND_NONE ? "one is being written" :
	    b2l_code_asked_for() ? "the phone is locked" : b2l_send_parse(arg, &ask);
	uint8_t *ring;

	if (wrong != NULL || (ring = kalloc_data(SEND_RING, Z_WAITOK)) == NULL) {
		say("send: no: %s\n", wrong != NULL ? wrong : "no memory");
		return;
	}
	memset(&sending, 0, sizeof(sending));
	sending.ask = ask;
	sending.ring = (struct b2l_send_ring){ .bytes = ring, .room = SEND_RING };
	sending.state = B2L_SEND_OPENING;
	if (b2l_send_begin(&sending) != 0) {
		sending.state = B2L_SEND_NONE;
		kfree_data(ring, SEND_RING);
		say("send: no: no thread\n");
		return;
	}
	send_due = ask.name + ask.size;
	send_told = false;
}

/* the port was closed, or the cable went */
static void
send_drop(void)
{
	if (b2l_send_state(&sending) != B2L_SEND_NONE) {
		__atomic_store_n(&sending.stop, true, __ATOMIC_RELEASE);
		b2l_send_wake(&sending);
	}
	send_due = send_told ? send_due : 0;    /* (before the word that it may come, nothing does) */
	send_waste = send_due != 0;
}

/* what the thread came to is said here: a line at the beginning, one at the end */
static void
send_step(void)
{
	const int state = b2l_send_state(&sending);

	if (state == B2L_SEND_GOING && !send_told) {
		send_told = true;
		send_since = mach_absolute_time();
		say("send: go\n");
	} else if (state == B2L_SEND_OVER) {
		const int error = sending.error;

		kfree_data(sending.ring.bytes, SEND_RING);
		sending.state = B2L_SEND_NONE;
		send_due = send_told ? send_due : 0;
		send_waste = send_due != 0;
		if (error == 0) {
			say("send: there: %llu bytes in %llu ms\n", sending.ask.size, ms_since(send_since));
		} else {
			say("send: NOT there: %s (%d)\n", error == B2L_SEND_DAMAGED ? "it came damaged" : error == B2L_SEND_STOPPED ? "the PC went away" :
			    error == ENOENT ? "no installer yet" : error == EBUSY ? "the one before was not taken" : error == ENOSPC ? "no room" :
			    error == EINVAL ? "not a name" : "an error", error);
		}
	}
	if (state != B2L_SEND_NONE || send_due != 0) {
		out_start();            /* (none was begun while the thread opened the file, or had no room) */
	}
}

static bool
remote_line(const char *verb, char *arg)
{
	static const char *const verbs[] = { "tap", "swipe", "pinch", "press", "wait", "screen", "shut", "send", "code", "vault" };
	struct b2l_remote_act act;
	uint32_t w = 0, h = 0;
	const char *wrong;
	unsigned i = 0;

	if (strcmp(verb, "open") == 0) {
		if (remote.refused != 0 && ms_since(remote.refused) < REMOTE_REFUSED_MS) {
			say("remote: not yet\n");
		} else if (b2l_remote_opens(&b2l_remote_slot_image, arg)) {
			remote.refused = 0;
			remote.done = 0;
			remote.open = true;
			b2l_fb_shown_size(&w, &h);
			say("remote: open, %u x %u, the display is %s\n", w, h, b2l_fb_display_is_off() ? "off" : "on");
		} else {
			remote.refused = mach_absolute_time();
			say("remote: refused\n");
		}
		return true;
	}
	while (i < sizeof(verbs) / sizeof(verbs[0]) && strcmp(verb, verbs[i]) != 0) {
		i++;
	}
	if (i == sizeof(verbs) / sizeof(verbs[0])) {
		return false;
	}
	if (!remote.open) {
		say("remote: shut (open KEY)\n");
		return true;
	}
	if (strcmp(verb, "shut") == 0) {
		remote_shut();
		return true;
	}
	if (strcmp(verb, "send") == 0) {
		send_line(arg);
		return true;
	}
	b2l_fb_shown_size(&w, &h);
	wrong = b2l_remote_parse(verb, arg, w, h, &act);
	if (wrong != NULL) {
		say("remote: no: %s\n", wrong);
	} else if (remote.count == REMOTE_ACTS) {
		say("remote: no: %u are waiting\n", REMOTE_ACTS);
	} else if ((act.kind == B2L_REMOTE_CODE || act.kind == B2L_REMOTE_VAULT) && remote.code[0] != 0) {
		say("remote: no: there is a code before this one\n");
	} else {
		if (act.kind == B2L_REMOTE_CODE || act.kind == B2L_REMOTE_VAULT) {
			snprintf(remote.code, sizeof(remote.code), "%s%s", act.kind == B2L_REMOTE_VAULT ? " " : "", arg);
		}
		remote.acts[(remote.first + remote.count++) % REMOTE_ACTS] = act;
	}
	return true;
}

/*
 * The phone's sleep (iokit/Kernel/arm/B2LSleep.h). `sleep on', `sleep chip', `sleep off': from now on and for every start, kept on the disk
 * (round 179); `sleep' alone says how it is and how it went. `sleep 60': once (round 177). Not with this cable in: it waits until it is out
 * and the display dark.
 */
static void
console_sleep(char *arg)
{
	static const char *const words[] = { "off", "on", "chip" };
	uint32_t seconds = 0;
	int what = -1;

	for (int i = 0; i < 3; i++) {
		what = strcmp(arg, words[i]) == 0 ? i : what;
	}
	if (what >= 0 || *arg == 0) {
		char answer[480], *at = answer, *end;

		answer[0] = 0;
		b2l_sleep_switch(what, answer, sizeof(answer));
		while (at != NULL) {
			end = strchr(at, '\n');
			if (end != NULL) {
				*end++ = 0;
			}
			say("sleep: %s\n", at);
			at = end;
		}
		return;
	}
	while (*arg >= '0' && *arg <= '9' && seconds < 100000) {
		seconds = seconds * 10 + (uint32_t)(*arg++ - '0');
	}
	while (*arg == ' ') {
		arg++;
	}
	const bool chip = strcmp(arg, "chip") == 0;
	if ((*arg != 0 && !chip) || (seconds != 0 && seconds < 20)) {
		say("sleep: sleep [on | chip | off], or once: sleep SECONDS (20 or more; 0: as iOS wants) [chip]\n");
		return;
	}
	b2l_sleep_ask(seconds, chip);
	say("sleep: once, for %u s at most (0: as iOS wants), %s: take the cable out and switch the display off within 10 minutes; a key ends it\n",
	    seconds, chip ? "the chip too" : "the programs alone");
}

static void
console(char *line)
{
	char *arg = line;

	while (*arg != 0 && *arg != ' ') {
		arg++;
	}
	while (*arg == ' ') {
		*arg++ = 0;
	}
	if (remote_line(line, arg)) {
		return;                 /* before the line is said: the key, and what the finger types, stay out of the log */
	}
	say("> %s%s%s\n", line, *arg ? " " : "", arg);
	if (strcmp(line, "help") == 0) {
		say("help, stat, uptime, log (all the log kept, again), ps, stack NAME, memory NAME, sysctl NAME, usb [restart | drop MS | watch on|off], "
		    "metal [NAME,... | -NAME | all | off], library [on|off], flip [one|newest|queue], touch [raw|HZ], ease [on|off], island [on|off|X Y ACROSS SENSOR CLEAR DOT], airdrop [ask|cell|hear|listen], pages [on|off], clones [on|off], launch [on|off|NAME], sleep [on|chip|off|S [chip]], open KEY (then tap, swipe, pinch, press, wait, screen, code, send, vault, shut), recovery (the log synced, then TWRP)\n");
	} else if (strcmp(line, "stat") == 0) {
		say("%s, %s speed, %llu resets, %llu requests (%llu stalled), %llu bytes sent, %llu received, %llu overwritten, "
		    "%llu dropped by the console, %llu events, %llu restarts\n", usb_state, high_speed ? "high" : "full", n_resets,
		    n_setups, n_stalls, n_in, n_out, log_out.lost, log_out.holes, n_events, n_restarts);
	} else if (strcmp(line, "uptime") == 0) {
		uint64_t ms = ms_since(0);

		say("up %llu.%03llu s\n", ms / 1000, ms % 1000);
	} else if (strcmp(line, "log") == 0) {
		b2l_usb_log_rewind(&log_out, &log_source);
	} else if (strcmp(line, "ps") == 0) {
		int count = 0;

		proc_iterate(PROC_ALLPROCLIST, console_ps_one, &count, NULL, NULL);
		say("%d processes\n", count);
	} else if (strcmp(line, "sysctl") == 0 && *arg != 0) {
		console_sysctl(arg);
	} else if (strcmp(line, "usb") == 0) {
		console_usb(arg);
	} else if (strcmp(line, "stack") == 0 && *arg != 0) {
		b2l_task_dump(arg);             /* where a stuck program's threads wait (boot 120: Photos) */
	} else if (strcmp(line, "memory") == 0 && *arg != 0) {
		b2l_task_memory_named(arg);     /* what it has its memory for (round 176) */
	} else if (strcmp(line, "metal") == 0) {
		console_metal(arg);
	} else if (strcmp(line, "library") == 0) {
		console_library(arg);
	} else if (strcmp(line, "flip") == 0) {
		console_flip(arg);
	} else if (strcmp(line, "touch") == 0) {
		console_touch(arg);
	} else if (strcmp(line, "ease") == 0) {
		console_ease(arg);
	} else if (strcmp(line, "island") == 0) {
		console_island(arg);
	} else if (strcmp(line, "airdrop") == 0) {
		console_airdrop(arg);
	} else if (strcmp(line, "pages") == 0) {
		console_pages(arg);
	} else if (strcmp(line, "clones") == 0) {
		console_clones(arg);
	} else if (strcmp(line, "launch") == 0) {
		console_launch(arg);
	} else if (strcmp(line, "sleep") == 0) {
		console_sleep(arg);
	} else if (strcmp(line, "recovery") == 0) {
		b2l_power_request_recovery();
	} else {
		say("%s: not a command (help)\n", line);
	}
}

/* ---- bring-up ---- */

static void
say_dwc3(const char *when)
{
	say("DWC3 %s: GSNPSID %08x GCTL %08x GSTS %08x GUSB2PHYCFG %08x GUSB3PIPECTL %08x GHWPARAMS0/1/3 %08x %08x %08x\n", when,
	    rd(GSNPSID), rd(GCTL), rd(GSTS), rd(GUSB2PHYCFG), rd(GUSB3PIPECTL), rd(GHWPARAMS0), rd(GHWPARAMS1), rd(GHWPARAMS3));
	say("DWC3 %s: DCFG %08x DCTL %08x (RUN_STOP %u) DSTS %08x (link state %u, halted %u) DEVTEN %08x event buffer %08x%08x size %08x count %08x\n",
	    when, rd(DCFG), rd(DCTL), (rd(DCTL) & DCTL_RUN_STOP) ? 1 : 0, rd(DSTS), DSTS_USBLNKST(rd(DSTS)),
	    (rd(DSTS) & DSTS_DEVCTRLHLT) ? 1 : 0, rd(DEVTEN), rd(GEVNTADRHI), rd(GEVNTADRLO), rd(GEVNTSIZ), rd(GEVNTCOUNT));
}

/* the controller stopped: pull-up off, then its events masked (gadget.c dwc3_gadget_run_stop(, 0), 1733-1800) */
static bool
stop_controller(void)
{
	wr(DCTL, rd(DCTL) & ~DCTL_RUN_STOP);
	for (int i = 0; i < 100; i++) {
		uint32_t pending = rd(GEVNTCOUNT) & GEVNTCOUNT_MASK;

		if (rd(DSTS) & DSTS_DEVCTRLHLT) {
			break;
		}
		if (pending != 0) {
			wr(GEVNTCOUNT, pending);        /* the controller does not halt with events waiting to be taken */
			ev_pos = (ev_pos + pending) % EVT_SIZE;
		}
		delay(1000);
	}
	wr(GEVNTSIZ, GEVNTSIZ_INTMASK | rd(GEVNTSIZ));
	return (rd(DSTS) & DSTS_DEVCTRLHLT) != 0;
}

static int
dma_alloc(void)
{
	vm_offset_t va = 0;
	if (kmem_alloc_contig(kernel_map, &va, round_page(DMA_SIZE), PAGE_MASK, 0, 0,
	    KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
		return ENOMEM;
	}
	FlushPoC_DcacheRegion(va, round_page(DMA_SIZE));
	dma_pa = kvtophys(va);
	dma = (volatile uint8_t *)ml_io_map_unmappable((vm_offset_t)dma_pa, round_page(DMA_SIZE), VM_WIMG_WCOMB);
	if (dma == NULL) {
		return ENOMEM;
	}
	for (uint32_t i = 0; i < DMA_SIZE; i += 4) {
		*(volatile uint32_t *)(dma + i) = 0;
	}
	return 0;
}

/* step 3: the core reset and set up as a device, the pull-up still off */
static int
core_init(void)
{
	uint32_t id = rd(GSNPSID), v;
	int us;

	if ((id & 0xffff0000u) != 0x55330000u && (id & 0xffff0000u) != 0x33310000u) {
		say("3: GSNPSID %08x is not a DWC3's: stopping\n", id);
		return ENODEV;
	}
	say("3: device soft reset (DCTL CSFTRST)\n");
	wr(DCTL, DCTL_CSFTRST);
	for (us = 0; us < 500000 && (rd(DCTL) & DCTL_CSFTRST); us += 10) {
		delay(10);
	}
	if (rd(DCTL) & DCTL_CSFTRST) {
		say("3: the soft reset did not finish in 500 ms (DCTL %08x): the PHY's clock is not there? stopping\n", rd(DCTL));
		return ETIMEDOUT;
	}
	say("3: reset done in %d us\n", us);

	/* the 2.0 PHY interface: dwc3_phy_setup (core.c:637-765); the dt's snps,dis-u2-freeclk-exists-quirk (core.c:761) */
	wr(GUSB2PHYCFG, rd(GUSB2PHYCFG) & ~(GUSB2_U2_FREECLK_EXISTS | GUSB2_ENBLSLPM | GUSB2_SUSPHY));
	wr(GUSB3PIPECTL, rd(GUSB3PIPECTL) | GUSB3_SUSPHY);
	say("3: GUSB2PHYCFG %08x GUSB3PIPECTL %08x GFLADJ %08x\n", rd(GUSB2PHYCFG), rd(GUSB3PIPECTL), rd(0xc630u));

	/* GCTL: device mode; SOFITPSYNC for the same quirk (core.c:921) */
	v = rd(GCTL) & ~(GCTL_SCALEDOWN_MASK | GCTL_PRTCAPDIR_MASK);
	wr(GCTL, v | GCTL_PRTCAP_DEVICE | GCTL_SOFITPSYNC);

	/* the bus: dwc3_core_config (core.c:140-186) */
	v = rd(GSBUSCFG0) | GSBUSCFG0_INCRBRSTEN | GSBUSCFG0_INCR16BRSTEN;
	if ((id & 0xffff0000u) == 0x33310000u || id >= 0x5533220au) {
		v |= GSBUSCFG0_REQINFO;
	}
	wr(GSBUSCFG0, v);
	wr(GSBUSCFG1, rd(GSBUSCFG1) | GSBUSCFG1_BREQLIMIT(3));
	wr(GUCTL, rd(GUCTL) | GUCTL_USBHSTINAUTORETRYEN);       /* REFCLKPER as the boot left it */

	/* the event buffer (core.c dwc3_event_buffers_setup, 476-495) */
	ev_pos = 0;
	wr(GEVNTADRLO, (uint32_t)(dma_pa + EVT_OFF));
	wr(GEVNTADRHI, (uint32_t)((dma_pa + EVT_OFF) >> 32));
	wr(GEVNTSIZ, EVT_SIZE);
	wr(GEVNTCOUNT, 0);

	/* DCFG: the speed, address 0, no LPM (bcdUSB 2.00) */
	v = rd(DCFG) & ~(DCFG_SPEED_MASK | DCFG_DEVADDR_MASK | DCFG_LPM_CAP);
	wr(DCFG, v | DCFG_HIGHSPEED);
	wr(DEVTEN, DEVTEN_DISCONNEVTEN | DEVTEN_USBRSTEN | DEVTEN_CONNECTDONEEN | DEVTEN_ULSTCNGEN);

	/* endpoint 0 (gadget.c __dwc3_gadget_ep_enable -> dwc3_gadget_start_config, 533-562) */
	if (depcmd(0, CMD_DEPSTARTCFG, 0, 0, 0, NULL) != 0) {
		return EIO;
	}
	for (int p = 0; p < NPEPS; p++) {
		if (depcmd(p, CMD_SETTRANSFRESOURCE, DEPXFERCFG_NUM_XFER_RES(1), 0, 0, NULL) != 0) {
			return EIO;
		}
	}
	if (ep_config(0, 0, USBACM_EP0_MPS, DEPCFG_ACTION_INIT, 0) != 0 || ep_config(1, 0, USBACM_EP0_MPS, DEPCFG_ACTION_INIT, 0) != 0) {
		return EIO;
	}
	wr(DALEPENA, 3);
	usbacm_init(&acm);
	ep0_setup_start();
	if (ep0_state != EP0_SETUP) {
		return EIO;
	}
	say_dwc3("set up");
	return 0;
}

static int
run(void)
{
	uint32_t v = rd(DCTL) & ~(DCTL_KEEP_CONNECT | DCTL_U1U2_MASK);

	wr(DCTL, v | DCTL_RUN_STOP);
	for (int i = 0; i < 100; i++) {
		if (!(rd(DSTS) & DSTS_DEVCTRLHLT)) {
			return 0;
		}
		delay(1000);
	}
	say("4: still halted 100 ms after RUN_STOP (DSTS %08x)\n", rd(DSTS));
	return ETIMEDOUT;
}

static bool
bring_up(void)
{
	say("steps 1-%u of 5 (look, PHY, controller, pull-up, log and console)\n", steps);
	if (!phy_map()) {
		say("1: the PMU, the clocks or the PHY control could not be mapped; off\n");
		return false;
	}
	if (!phy_look()) {
		return false;
	}
	regs = ml_io_map(DWC3_PA, DWC3_SIZE);
	if (regs == 0) {
		say("1: the controller could not be mapped; off\n");
		return false;
	}
	say_dwc3("as the boot left it");
	stage = 1;
	if (steps < 2) {
		return false;
	}
	if (rd(DCTL) & DCTL_RUN_STOP) {
		say("2: the controller was left running: %s\n", stop_controller() ? "halted" : "NOT halted after 100 ms; going on");
	}
	if (phy_on() != 0) {
		return false;
	}
	stage = 2;
	usb_state = "phy";
	if (steps < 3) {
		return false;
	}
	if (dma_alloc() != 0) {
		say("3: no memory for the controller; off\n");
		return false;
	}
	if (core_init() != 0) {
		return false;
	}
	stage = 3;
	usb_state = "core";
	if (steps < 4) {
		return false;
	}
	say("4: pull-up on: a PC should see %04x:%04x\n", USBACM_VID, USBACM_PID);
	if (run() != 0) {
		return false;
	}
	stage = steps >= 5 ? 5 : 4;
	usb_state = "waiting";
	return true;
}

/* The link again as from the start (Android's dwc3_otg_start_gadget), in the memory it already has. */
static void
link_restart(const char *why)
{
	uint64_t wait;
	bool ok = false;

	n_restarts++;
	hush = restart_unsaid;
	if (!resting) {         /* (at rest the controller has no clock) */
		say_link(why);
		for (int p = 0; p < NPEPS; p++) {
			end_xfer(p);
		}
		(void)stop_controller();
	}
	resting = false;
	connected = false;
	usbacm_reset(&acm);
	memset(&cline, 0, sizeof(cline));
	phy_quiet = true;
	if (phy_on() == 0) {
		for (uint32_t i = 0; i < EVT_SIZE + 0x1000u; i += 4) {
			*(volatile uint32_t *)(uintptr_t)(dma + i) = 0;        /* the event buffer and the TRBs */
		}
		memset(pep, 0, sizeof(pep));
		ok = core_init() == 0 && run() == 0;
	}
	hush = restart_unsaid && ok;    /* one that fails is always said */
	say("the link restarted (%llu; %s): %s\n", n_restarts, why, ok ? "up" : "NOT up");
	hush = restart_unsaid = false;
	resets_no_setup = ok ? 0 : STORM_NO_SETUP;      /* a failed one is tried again */
	resets_no_config = 0;
	say_resets = say_resets < 4 ? 4 : say_resets;
	say_setups = say_setups < 16 ? 16 : say_setups;
	usb_state = ok ? "waiting" : "stuck";
	nanoseconds_to_absolutetime((uint64_t)restart_wait * NSEC_PER_SEC, &wait);
	restart_after = mach_absolute_time() + wait;
	last_heard = mach_absolute_time();
	restart_wait = restart_wait * 2 > RESTART_WAIT_MOST ? RESTART_WAIT_MOST : restart_wait * 2;
}

void
b2l_usb_rest_allow(void)
{
	rest_allowed = true;
}

/* Round 151: whether a PC is heard on the cable, for the switch on its data wires (B2LBattery.cpp, b2l_socket_path.h). */
int b2l_usb_has_pc(void);
int
b2l_usb_has_pc(void)
{
	return connected && last_heard != 0 && ms_since(last_heard) < ASLEEP_SECONDS * 1000;
}

/* Round 149: true while there is nothing in the socket and all is off: no other part of the tick may run then. */
static bool
cable_watch(void)
{
	const uint64_t now = mach_absolute_time();
	const int cable = rest_allowed ? b2l_battery_cable() : -1;
	const bool said = n_rests <= REST_SAID || n_rests % 20 == 0;

	if (resting) {
		if (cable == 0) {
			return true;
		}
		quiet_restarts = slow_restarts = 0;
		restart_wait = RESTART_WAIT_FIRST;
		restart_unsaid = !said;
		link_restart("a cable is there");
		return false;
	}
	/* a PC that talks is a cable, whatever the charger says */
	if (cable != 0 || (last_heard != 0 && connected && ms_since(last_heard) < ASLEEP_SECONDS * 1000)) {
		no_cable_since = 0;
		return false;
	}
	if (no_cable_since == 0) {
		no_cable_since = now;
	}
	if (ms_since(no_cable_since) < REST_AFTER_MS) {
		return false;
	}
	for (int p = 0; p < NPEPS; p++) {
		end_xfer(p);
	}
	(void)stop_controller();
	connected = false;
	usbacm_reset(&acm);
	memset(&cline, 0, sizeof(cline));
	slow_drop_until = 0;
	want_drop_ms = 0;
	want_restart = false;
	phy_off();
	resting = true;
	no_cable_since = 0;
	usb_state = "no cable";
	n_rests++;
	if (n_rests <= REST_SAID || n_rests % 20 == 0) {
		say("nothing in the socket: the link is off (%u)\n", n_rests);
	}
	return true;
}

/* what the link says should happen now */
static void
link_watch(void)
{
	uint64_t now = mach_absolute_time();
	uint32_t sof = (rd(DSTS) >> 3) & 0x3fffu;       /* [16:3], SOFFN: the PC's frame counter */

	if (slow_drop_until != 0) {     /* round 136: a slow retry's second half, once the pull-up was off long enough */
		if (now < slow_drop_until) {
			return;
		}
		slow_drop_until = 0;
		restart_unsaid = slow_restarts > SLOW_SAID && slow_restarts % SLOW_SAID_EVERY != 0;
		link_restart("no PC talking, the pull-up off for a second first");
		return;
	}
	if (want_restart) {
		want_restart = false;
		link_restart("asked on the console");
		return;
	}
	if (want_drop_ms != 0) {
		uint64_t wait;

		say("the pull-up off for %u ms\n", want_drop_ms);
		nanoseconds_to_absolutetime((uint64_t)want_drop_ms * NSEC_PER_MSEC, &wait);
		want_drop_ms = 0;
		wr(DCTL, rd(DCTL) & ~DCTL_RUN_STOP);
		clock_delay_until(now + wait);
		link_restart("after the drop");
		return;
	}
	if (watch_storms && now >= restart_after) {
		if (resets_no_setup >= STORM_NO_SETUP) {
			link_restart("bus resets, no SETUP");
			return;
		}
		if (resets_no_config >= STORM_NO_CONFIG) {
			link_restart("bus resets, no configuration");
			return;
		}
	}
	if (sof != last_sof || last_heard == 0) {
		last_sof = sof;
		last_heard = now;
	}
	if (watch_storms && acm.config == 0 && now >= restart_after && ms_since(last_heard) > QUIET_SECONDS * 1000) {
		if (quiet_restarts < QUIET_RESTARTS) {
			quiet_restarts++;
			link_restart("no PC talking");
		} else {
			uint64_t wait;

			slow_restarts++;
			wr(DCTL, rd(DCTL) & ~DCTL_RUN_STOP);
			nanoseconds_to_absolutetime((uint64_t)SLOW_DROP_MS * NSEC_PER_MSEC, &wait);
			slow_drop_until = now + wait;
		}
	}
}

static void
tick(__unused thread_call_param_t p0, __unused thread_call_param_t p1)
{
	static uint64_t seen_events, seen_in, busy_at;
	uint64_t deadline;
	uint32_t period;

	if (!started) {
		started = true;
		if (!bring_up()) {
			return;         /* as far as it got; nothing polls */
		}
	}
	send_step();
	if (cable_watch()) {
		remote_shut();
		clock_interval_to_deadline(REST_LOOK_MS, NSEC_PER_MSEC, &deadline);
		thread_call_enter_delayed(call, deadline);
		return;
	}
	link_watch();
	events();
	remote_step();
	pump_in();
	if (!connected && say_waits > 0 && (last_phy_say == 0 || ms_since(last_phy_say) > 10000)) {
		char st[80];

		phy_state(st, sizeof(st));
		say("waiting for a PC: %s; DSTS %08x\n", st, rd(DSTS));
		last_phy_say = mach_absolute_time();
		say_waits--;
	}
	if (n_events != seen_events || n_in != seen_in) {
		seen_events = n_events;
		seen_in = n_in;
		busy_at = mach_absolute_time();
	}
	period = remote.count != 0 || (busy_at != 0 && ms_since(busy_at) < 200) ? POLL_BUSY_MS :
	    connected && ms_since(last_heard) < ASLEEP_SECONDS * 1000 ? POLL_IDLE_MS : POLL_AWAY_MS;
	clock_interval_to_deadline(period, NSEC_PER_MSEC, &deadline);
	thread_call_enter_delayed(call, deadline);
}

/*
 * From B2LUSB::start. The kernel-high group: thread_call_allocate()'s own runs its calls one at a time, and the bring-up
 * waits (a soft reset, the PHY) some milliseconds.
 */
void
b2l_usb_gadget_start(unsigned wanted)
{
	if (wanted == 0 || call != NULL) {
		return;
	}
	steps = wanted > 5 ? 5 : wanted;
	call = thread_call_allocate_with_priority(tick, NULL, THREAD_CALL_PRIORITY_KERNEL_HIGH);
	if (call != NULL) {
		thread_call_enter(call);
	}
}

/*
 * CPU scanout bridge for the S10+ firmware-provided framebuffer. Physical
 * range, width, height and stride come from the loader/PE console, not A5.
 * AppleCLCD matches the samsung,beyond2lte-display arm-io nub.
 *
 * iOS 26.6.2 IOMobileFramebuffer client contract inspected locally:
 *   3 default IOSurface port; 4 swap id; 5 swap record (0x588 bytes)
 *   record +0x98 swap id, +0x9c surface IDs, +0xac source rects,
 *   +0x10c destination rects, +0x14c updated-layer mask, +0x150 disabled-layer mask (four layers).
 *   6 wait; 7 display id; 8 dimensions; 18 main; 28 dot pitch;
 *   72 notification control. Unsupported selectors return Unsupported.
 *
 * BGRA layers are copied without resizing, inside SwapEnd: each layer is
 * compared with a cached shadow of the panel and only the changed span of
 * each row, widened to 64-byte boundaries, is written to the uncached panel
 * memory. A 60 Hz software timer supplies
 * notification type 5, not hardware scanout synchronization. After the first
 * accepted copy only console drawing is suppressed; persistent logging and
 * panic drawing remain active. GPU acceleration is not provided.
 */
#include "B2LSurface.h"
#include "B2LBlit.h"
#include "b2l_decon_dump.h"
#include "b2l_flip.h"
#include "b2l_colours.h"
#include "b2l_pace.h"
#include "b2l_answer.h"
#include "b2l_behind.h"
#include "b2l_ahead.h"
#include "b2l_shrink.h"
#include "b2l_early.h"
#include "b2l_told.h"
#include "b2l_always_on.h"
#include "b2l_panel_power.h"
#include <sys/errno.h>
extern "C" void thread_set_thread_name(thread_t, const char *);
extern "C" void b2l_hid_set_display_inset(uint32_t inset_rows, uint32_t panel_rows);
extern "C" void flush_dcache64(addr64_t addr, unsigned count, int phys);
/* S10 port: B2LMali draws the scaled frame onto the panel (see runCopy). */
extern "C" void b2l_mif_for_display(int on);           /* 2: up, without waking the larger processors */
extern "C" void b2l_home_screen_display(int off);     /* bsd/dev/b2l_home_screen.c */
extern "C" void b2l_shub_screen(int on);                /* bsd/dev/b2l_shub.c: the sensors slower, or off, in the dark */
extern "C" int b2l_mali_present_scaled(uint32_t source_id, uint32_t panel_id, uint32_t width, uint32_t height,
    uint64_t *gpu_ns);
extern "C" uint64_t b2l_mali_drawn_chain(void);         /* round 148 (b2l_ahead.h): B2LMali.cpp */
extern "C" bool b2l_mali_chain_done(uint64_t seq, uint64_t milliseconds);
extern "C" void b2l_mali_picture_due(uint64_t seq, bool due);
extern "C" bool b2l_try_begin(const char *path);        /* bsd/dev/b2l_try.c */
extern "C" kern_return_t b2l_spi_attach(unsigned intid, int (*handler)(void *context, unsigned intid), void *context);
extern "C" void b2l_wake_pin_kick(unsigned pin);                /* B2LWakePins.h */
extern "C" void b2l_try_end(const char *path);
extern "C" bool b2l_try_done(const char *path);

#if defined(B2L)
#include <IOKit/IOService.h>
#include <arm64/b2l_diag.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/system.h>
#include <pexpert/pexpert.h>
#include <kern/clock.h>
#include <mach/mach_time.h>
#include <kern/thread_call.h>
#include <sys/proc.h>
#include <arm64/b2l_early.h>

/* A picture's drawing (b2l_pace.h), taken at SwapEnd: where it began, 0 when no chain was queued for it, and its chains. */
struct b2l_fb_picture { uint64_t from, chains; };

static IOSimpleLock *b2l_fb_answer_lock;        /* b2l_fb_answer_finger, below; made by start() */

enum {
	kB2LFBGetLayerDefaultSurface  = 3,
	kB2LFBSwapBegin               = 4,
	kB2LFBSwapEnd                 = 5,
	kB2LFBSwapWait                = 6,
	kB2LFBGetID                   = 7,
	kB2LFBGetDisplaySize          = 8,
	kB2LFBIsMainDisplay           = 18,
	kB2LFBGetDotPitch             = 28,
	kB2LFBSetMatrix               = 55,     /* round 171 (b2l_colours.h) */
	kB2LFBSwapSetColorMatrix      = 69,
	kB2LFBNotifications           = 72,
	kB2LFBFrameInfoSelect         = 73,
	kB2LFBFrameInfoDescriptor     = 74,
	kB2LFBSetContrast             = 84,
	kB2LFBSelectDisplay           = 88,
};

/* What kern_SwapEnd sends (client+0x18): 1416 bytes in iOS 26 (23G90), 1760 in
 * 27.2.1 (24B156, kern_SwapEnd at 0x22cda3334). The swap ID, the surface IDs,
 * the rectangles and the two masks are at the same places in both (24B156's
 * kern_SwapBegin and kern_SwapSetLayer: client+0xb0, +0xb4, +0xc4, +0x124,
 * +0x164, +0x168); only the first part is read here. */
#define B2L_FB_SWAP_REC_SIZE          0x588
#define B2L_FB_SWAP_REC_SIZE_27       0x6e0
#define B2L_FB_LAYERS                 4
#define B2L_FB_NOTIFY_TYPES           12    /* 0 to 11 in 24B156's IOMobileFramebuffer */
#define B2L_FB_NOTIFY_FRAME_INFO      3
#define B2L_FB_NOTIFY_VSYNC           5
#define B2L_FB_VSYNC_US               16667
#define B2L_FB_DOT_PITCH              522     /* S10+ panel; geometry still comes from GOP */
/* S10: DSIM0 (live device tree dsim@0x19080000), exynos9820 regs-dsim.h. */
#define B2L_DSIM_BASE                 0x19080000ull
#define B2L_DSIM_BYTES                0x1000
#define B2L_DSIM_LINK_STATUS1         0x0c
#define B2L_DSIM_INTSRC               0x50
#define B2L_DSIM_INT_PH_FIFO_EMPTY    (1u << 28)
#define B2L_DSIM_PKTHDR               0x58
#define B2L_DSIM_PAYLOAD              0x5c
#define B2L_DSIM_FIFOCTRL             0x68
#define B2L_DSIM_FIFO_EMPTY_PH        (1u << 10)
#define B2L_DSIM_RXFIFO               0x60
#define B2L_DSIM_FIFO_EMPTY_RX        (1u << 12)
#define B2L_DSIM_INT_RX_DATA_DONE     (1u << 18)
#define B2L_DSIM_INT_UNDER_RUN        (1u << 19)
#define B2L_DSIM_INT_BTA_TOUT         (1u << 20)
#define B2L_DSIM_INT_LPRX_TOUT        (1u << 21)
/* The black painted while the panel sleeps: black to the eye, but no iOS
 * frame holds it across a row, so rows that keep it after a wake are found. */
#define B2L_FB_SLEEP_PAINT            0xff010101u
/* DECON_F frame triggers and state (Samsung exynos9820 dpu20 regs-decon.h). */
#define B2L_DECON_GLOBAL_IDLE         (1u << 5)       /* GLOBAL_CONTROL: between frames */
#define B2L_DECON_TRIG_CONTROL        0x70            /* HW_SW_TRIG_CONTROL */
#define B2L_DECON_TRIG_MASK           (1u << 4)       /* HW_TRIG_MASK_DECON: TE ignored */
/* Round 139: a new picture asked for. Bit 31 the controller's own settings, 0-5 its windows; the whole register reads
 * 0 once the next refresh has taken them (the same source, and its driver's order for a frame). */
#define B2L_DECON_UPDATE              0x60
#define B2L_DECON_UPDATE_ALL          (1u << 31 | 0x3f)
#define B2L_DECON_FRAMES              0x2a0           /* refreshes begun since the controller started */
/* Round 166 (b2l_told.h): INTERRUPT_ENABLE and INTERRUPT_PENDING (written back to clear), the same source; the start of a
 * refresh is the first of decon_f@19030000's interrupts in the phone's own device tree. */
#define B2L_DECON_INT_ENABLE          0x40
#define B2L_DECON_INT_PENDING         0x4c
#define B2L_DECON_INT_ALL             (1u << 0)
#define B2L_DECON_INT_START           (1u << 12)
#define B2L_DECON_START_INTID         (32 + 183)
#define B2L_DMA0_IRQ                  0x1004          /* DPU_DMA channel 0 */
#define B2L_DMA0_SRC_SIZE             0x1010
#define B2L_DMA0_SRC_OFFSET           0x1014
#define B2L_DMA0_BASE                 0x1040
#define B2L_FB_FORMAT_BGRA            0x42475241
/* Rows kept black above iOS for the S10+ front-camera hole (top right). 136
 * leaves 1440x2904, exactly 480x968 points at 3x, and keeps every row start
 * 64-byte aligned. Boot argument b2l_fb_top_inset overrides it. */
#define B2L_FB_TOP_INSET              136
#define B2L_FB_SEL_DISPLAY_POWER      12      /* S10 port: one scalar, 0 off / 1 on */

class IOMobileFramebuffer : public IOService {
	OSDeclareDefaultStructors(IOMobileFramebuffer);
};

OSDefineMetaClassAndStructors(IOMobileFramebuffer, IOService);

class IOMobileFramebufferUserClient;

class AppleCLCD : public IOMobileFramebuffer {
	OSDeclareDefaultStructors(AppleCLCD);

	IOWorkLoop         *fWorkLoop;
	IOTimerEventSource *fVsync;
	uint64_t            fVsyncCount;
	bool                fVsyncRuns;         /* under fLock: the timer is set */

	void publishLayerLimits(void);
	void publishRefresh(void);
	static void vsyncFired(OSObject *owner, IOTimerEventSource *sender);
	static void deconDumpMain(void *owner, wait_result_t result);
	void deconDump(void);
	/* b2l_fb_probe=1: a panel-sized buffer that is never presented. Its
	 * physical runs are logged, per-page hashes are checked every 5 s to
	 * catch writes from outside the kernel, and at 60 s uptime it is filled
	 * with a pattern, as the dirty copy's first fill would. */
	uint8_t      *fProbe;
	uint64_t     *fProbeHash;
	uint32_t      fProbePages, fProbeReports;
	bool          fProbeFilled;
	void probeStart(void);
	void probeTick(void);

public:
	uint64_t      fPhys;
	uint32_t      fWidth, fHeight, fRowBytes;
	uintptr_t     fPixels;          /* kernel mapping of the presented area */
	uintptr_t     fPanelPixels;     /* kernel mapping of the whole panel */
	uint32_t      fTopInset;        /* black rows above the presented area */
	IOMemoryMap  *fMap;
	B2LSurface *fSurface;         /* the panel memory as an IOSurface */
	IOLock       *fLock;            /* swaps and client list */
	OSArray      *fClients;
	void vsyncStart(void);
	uint32_t      fSwapID;
	bool          fConsolePaused;
	/* Present-path counters, reported every 10 s for the first 60 reports;
	 * guarded by fLock. */
	uint32_t      fPerfSwaps, fPerfCopies, fPerfFull, fPerfWaits, fCopyLogs;
	uint64_t      fPerfPixels, fPerfTicks, fPerfMaxTicks, fPerfWritten, fPerfWaitTicks;
	/* One queued presentation (guarded by fLock) and the copy worker. */
	struct Layer { B2LSurface *s; int32_t sx, sy, dx, dy, w, h; };
	/* Round 148: the picture's last chain when the GPU was still at it (0: done), and when its drawing began. */
	struct Job { uint32_t count; Layer layer[B2L_FB_LAYERS]; uint64_t chain; b2l_fb_picture begun; b2l_told_picture told; };
	Job           fJob;
	bool          fBusy;            /* a job is queued or being copied */
	thread_call_t fCopyCall;
	/* Round 144 (b2l_behind.h): the GPU's picture drawn by a thread of its own; all under fLock. */
	bool          fBehindOn, fBehindJob;
	uint32_t      fJobSwap;         /* the swap fJob is of */
	uint32_t      fBehindRuns, fBehindWaits;
	uint64_t      fBehindTicks, fBehindMaxTicks, fBehindWaitTicks;
	void behindRun(void);
	void waitSwap(uint32_t id);
	static void behindMain(void *owner, wait_result_t result);
	static void behindTrial(void *owner, wait_result_t result);
	/* Round 148 (b2l_ahead.h): pictures handed over before the GPU had drawn them, and what was waited for that; the
	 * last three since the last line. Whoever has fBusy. */
	uint32_t      fAheadRuns, fAheadLate;
	uint64_t      fAheadLast, fAheadTicks, fAheadMaxTicks;
	void aheadWait(const Job *job);
	void aheadTry(bool early);
	uint8_t      *fShadow;          /* cached copy of what the panel shows */
	bool          fShadowValid;     /* set once a copy covered the whole panel */
	/* S10 port: rendering below panel resolution (boot argument
	 * b2l_fb_render_width). iOS draws fWidth x fHeight (GetDisplaySize); the
	 * shadow holds that frame, and each changed span is scaled up (nearest
	 * texel) into fOutWidth x fOutHeight panel pixels. Unscaled, fOut* equal
	 * fWidth/fHeight and fShadowStride equals fRowBytes. */
	bool          fScaled;
	uint32_t      fOutWidth, fOutHeight, fShadowStride, fDotPitch;
	uint16_t     *fXMap;            /* source column of each panel column */
	uint16_t     *fYFirst;          /* first panel row of each source row */
	uint8_t      *fYCount;          /* panel rows of each source row */
	uint32_t     *fExpand;          /* one scaled panel row, cacheable; guarded by fBusy */
	/* GPU present (b2l_fb_gpu, default on): a full-frame single layer is scaled
	 * onto the panel by the Mali instead of the CPU. The shadow is not updated
	 * then, so it is marked invalid after each GPU frame. */
	bool          fGpuPresent;
	uint32_t      fGpuLogs, fGpuFallbacks;
	uint64_t      fGpuFrames;
	bool scaledSetup(uint32_t renderWidth);
	void presentSpan(uint32_t sy, uint32_t sx0, uint32_t sx1);
	void presentAll(void);
	int copyScaled(B2LSurface *s, const Layer *l, bool shadowValid, uint64_t *written,
	    uint64_t *pixels, bool *covered);
	/* S10 port: display off. This port has no panel power control, so iOS's
	 * "display off" left the last frame lit (Always-On could not be turned
	 * off). Off shows black, which an OLED pixel does not emit, and frames go
	 * to the shadow only. On, the panel stays black for iOS's next frame (the
	 * shadow then still holds the frame from before off, shown for about a
	 * second in boot 16); only if none comes within a second is the shadow
	 * written back. Guarded by fLock + fBusy. */
	bool          fBlanked;
	int           fBlankWanted;     /* atomic: 1 off, 0 on */
	/* S10: real panel sleep. DSIM0 (0x19080000) sends DCS short writes to the
	 * panel's driver IC: display off + sleep in after blanking, sleep out +
	 * display on before the next frame. Register offsets from Samsung's
	 * exynos9820 dpu20 regs-dsim.h. b2l_fb_panel_sleep=0 keeps blanking only. */
	IOMemoryMap  *fDsimMap;
	volatile uint32_t *fDsim;
	bool          fPanelSleep;      /* DSIM accepted commands at start */
	bool          fPanelAsleep;
	bool dsimShortWrite(uint8_t command);
	/* S10: any command packet (short, DCS long, DSC PPS) and the panel's own
	 * power-on sequence (b2l_fb_panel_init, default on). */
	bool          fPanelInit;
	/* S10: DECON's DSC encoders (DSC0 at +0x4000, DSC1 at +0x5000) hold the
	 * picture parameter set the boot chain programmed; the panel must get
	 * that one, not a table's. Bytes 0-59 come from DSC_PPS00_03..56_59. */
	IOMemoryMap  *fDscMap;
	volatile uint32_t *fDsc;
	uint8_t       fPps[128];
	bool          fPpsFromDecon;
	void readPps(void);
	bool dsimPacket(uint8_t type, const uint8_t *data, uint32_t length);
	bool dcsWrite(const uint8_t *data, uint32_t length);
	unsigned panelOn(void);
	unsigned panelSetUp(void);
	unsigned panelLit(void);
	unsigned panelOff(void);
	void panelRested(unsigned ms);
	uint64_t fSleepOut;             /* round 171: when the panel was told to leave its sleep, ns */
	unsigned fSleepOutWait;         /* and how long nothing is sent after it, ms (boot-arg b2l_panel_wait) */
	/* Round 167: the time on a display that is off (B2LAlwaysOn.h). fPanelLock. */
	bool          fAonShown;
	uint32_t      fAonTop, fAonRows, fAonFailures, fAonTimes, fAonPictures;
	struct b2l_aon_light fAonLight;         /* fBrightLock */
	unsigned alwaysOnEnter(unsigned level);
	unsigned alwaysOnLeave(void);
	void alwaysOnDraw(const uint8_t *grey, uint32_t rows, uint32_t top);
	void alwaysOnSend(void);
	bool firstLight(void);
	void tellPanelWarmth(void);
	void tellPanelCount(void);
	bool alwaysOnShow(const uint8_t *grey, uint32_t rows, uint32_t top, unsigned level);
	void alwaysOnDark(void);
	bool alwaysOnWake(void);
	/* Round 171: the panel without power in the dark (B2LPanelPower.h). fPanelLock. */
	struct b2l_panel_power fPower;
	volatile uint32_t *fPowerWire[2], *fPowerReset, *fPowerPll;
	uint32_t      fPowerWireWas[2];
	bool          fPowerDeep;
	bool powerMap(void);
	void powerCut(void);
	void powerFailed(const char *when);
	bool powerGiven(void);
	void powerSurvey(bool before);
	int powerTrial(bool first);
	/* Round 115: the brightness slider (B2LBacklight.h). fPanelLock: one user of
	 * the command path at a time, the display's on and off or a fade's step;
	 * taken before fLock. fAorWanted: the level to send again after a wake, 0
	 * while the panel still has the boot loader's. */
	IOLock       *fPanelLock;
	uint32_t      fAorWanted;
	bool          fPanelLimit;      /* the panel's current limit is on: sent again after a wake too */
	IOLock       *fBrightLock;
	uint32_t      fBrightNits, fBrightAsked;
	bool          fBrightLive;
	void brightnessStart(void);
	void brightnessAsk(uint32_t nits16, bool live);
	void brightnessRun(void);
	static void brightnessMain(void *owner, wait_result_t result);
	uint32_t aorRead(void);
	bool aorPackets(uint32_t aor);
	bool currentLimit(bool look);
	int aorWrite(uint32_t aor, bool verify);
	IOReturn setProperties(OSObject *properties) APPLE_KEXT_OVERRIDE;
	/* S10: stripes from the second wake on (boots 33-36). DSIM 0x000-0x0fc and
	 * DECON 0x000-0x0fc, 0x200-0x27c as the boot chain left them; at every
	 * display change the words that differ are logged. Reads only, and not
	 * DSIM 0x58-0x60 (packet FIFOs: a read could pop the RX FIFO). */
	uint32_t      fWatch[160];
	bool          fWatchReady;
	unsigned      fWatchEvents;
	uint32_t watchRead(unsigned i);
	void panelWatch(const char *when);
	/* S10: no frame transfer while the panel gets commands (b2l_fb_hold). */
	bool          fHoldFrames;
	bool holdFrames(bool hold);
	/* Round 151: no frames either while the picture does not change (stillLook). Under fRingLock. */
	bool          fHeldForPanel;    /* holdFrames(true) */
	bool          fStillWanted;     /* b2l_still */
	bool          fStill, fStillSet;        /* the frames stand still; the next look is on its way */
	uint64_t      fStillSince;      /* the last picture, or anything else the panel has to see */
	uint64_t      fStillBegan, fStillTicks;
	uint32_t      fStillTimes;
	thread_call_t fStillCall;
	void triggerApply(void);
	void stillTouch(void);
	void stillLook(void);
	static void stillWorker(thread_call_param_t owner, thread_call_param_t unused);
	/* S10, build 40: the stripes after a wake, located. The panel's own state
	 * read over DSI (power mode, signal mode, DSI error count, error flags),
	 * and the scanout compared with the frame the GPU last put there. */
	unsigned      fPanelReads;
	bool dsimRead(uint8_t reg, uint8_t *buf, unsigned want, unsigned *got, uint32_t *intsrc, uint32_t *report);
	void panelRead(const char *when, bool hold);
	B2LSurface   *fLastSource;      /* surface of the last GPU present, retained */
	uint32_t      fLastSeed;
	uint64_t      fLastGpuFrame;    /* fGpuFrames after it; 0 once a CPU copy followed */
	thread_call_t fScanCall;
	unsigned      fScanStep, fScans;
	bool          fScanWanted;      /* b2l_fb_scan=1: scans after each wake (build 42: off) */
	void stripeScan(const char *when, bool locked);
	static void scanWorker(thread_call_param_t owner, thread_call_param_t unused);
	thread_call_t fBlankCall, fRestoreCall;
	bool          fWakeRestore;     /* the shadow may be shown if no frame comes */
	uint64_t      fWakeCopies;      /* fPerfCopies when the display came on */
	void applyBlank(void);
	void restoreAfterWake(void);
	static void blankWorker(thread_call_param_t owner, thread_call_param_t unused);
	static void restoreWorker(thread_call_param_t owner, thread_call_param_t unused);

	/* Scanout straight from a surface: DECON_F window 5, DMA channel 0, as the
	 * boot chain set them up for the panel memory (0147 dump). */
	IOMemoryMap  *fDeconMap, *fDmaMap;
	volatile uint32_t *fDecon, *fDma;
	bool          fScanout;         /* b2l_scanout, default on */
	bool          fFlipped;         /* the channel points at a surface, not the panel */
	B2LSurface   *fShown[2];        /* the surface on screen and the one before it */
	uint32_t      fPerfFlips, fPerfFallbacks;
	uint64_t      fPerfFlipTicks, fPerfCleanTicks;
	bool flipTo(B2LSurface *s, const Layer *l);
	void pointAtPanel(void);
	/* Rounds 139 and 140 (b2l_flip.h): the GPU draws the scaled picture into a buffer the panel is not reading, and the
	 * controller is then pointed at it. fRing[0] is fSurface, the boot loader's buffer. Guarded by fRingLock; a
	 * buffer ringTarget() gave is the caller's until ringShow() or the next ringTarget(), under fBusy. */
	struct b2l_flip fFlip;
	IOLock       *fRingLock;
	thread_call_t fRingCall;        /* asks for the queued picture once the one before it is taken */
	B2LSurface   *fRing[B2L_FLIP_BUFFERS];
	uint32_t      fRingBase[B2L_FLIP_BUFFERS];
	struct b2l_pace_panel fSeen;    /* under fRingLock */
	uint32_t      fSeenFrame;      /* the panel's refreshes when it was last asked to show another picture */
	uint64_t      fFlipAsked;       /* since when the controller has a request to take (mach_absolute_time) */
	uint64_t      fRefreshSeen;     /* a refresh, when a look before it and one after it told its time; 0: not known */
	uint64_t      fRingLooked;      /* when ringPump() last knew of a request not taken yet */
	void ringStart(void);
	B2LSurface *ringTarget(unsigned *buffer);
	void ringShow(unsigned buffer);
	void ringAsk(unsigned buffer);
	bool          fFlipBeside;      /* round 172: what the controller has to take is no picture (ringBeside()) */
	void ringBeside(void);
	struct b2l_colours fColours;    /* round 171 (B2LColours.h), under fRingLock */
	volatile uint32_t *fCm, *fCmChannel;
	bool          fColoursOff;
	bool coloursApply(void);
	IOReturn coloursSet(bool need, const int64_t m[9]);
	void ringPump(void);
	void ringPumpLater(void);
	bool ringTaken(void);
	static void ringWorker(thread_call_param_t owner, thread_call_param_t unused);
	/* Round 166 (b2l_told.h): iOS is told when a picture came to the panel. fTold under fToldLock, interrupts off. */
	struct b2l_told fTold;
	struct b2l_told_clock fToldClock;
	IOSimpleLock *fToldLock;
	IOInterruptState fToldState;    /* of whoever holds the lock from toldBefore() to toldAfter() */
	thread_call_t fToldCall;
	uint32_t      fToldAnswer;      /* B2L_TOLD_UNASKED and on: is there anything to tell? */
	bool          fToldOn;          /* a client listens */
	bool          fToldMore;        /* toldBefore() to toldAfter() */
	uint32_t      fToldCount;
	void toldStart(void);
	bool toldAsk(void);
	void toldListen(void);
	void toldBefore(unsigned buffer);
	void toldAfter(void);
	void toldNow(const Job *job);
	void toldTell(void);
	static void toldDecide(void *owner, wait_result_t result);
	static int toldInterrupt(void *owner, unsigned intid);
	static void toldWorker(thread_call_param_t owner, thread_call_param_t unused);
	void programChannel(uint32_t base, uint32_t stride_px, uint32_t w, uint32_t h, uint32_t top);

	bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
	void addClient(IOMobileFramebufferUserClient *client);
	void removeClient(IOMobileFramebufferUserClient *client);
	void swap(const uint8_t *rec);
	void waitIdle(void);
	void runCopy(void);
	static void copyWorker(thread_call_param_t owner, thread_call_param_t unused);
};

OSDefineMetaClassAndStructors(AppleCLCD, IOMobileFramebuffer);
static AppleCLCD *gB2LCLCD;     /* S10 port: target of b2l_fb_display_power */

class IOMobileFramebufferUserClient : public IOUserClient {
	OSDeclareDefaultStructors(IOMobileFramebufferUserClient);

public:
	AppleCLCD          *fFB;
	task_t              fTask;
	mach_port_t         fPort[B2L_FB_NOTIFY_TYPES];  /* one for each kind of message: iOS listens to each on a thread of its own */
	uint32_t            fPortLast;
	uint32_t            fToldMask;  /* b2l_told.h: what of a picture it wants to hear */
	io_user_reference_t fFunc[B2L_FB_NOTIFY_TYPES];
	io_user_reference_t fRefcon[B2L_FB_NOTIFY_TYPES];

	bool initWithTask(task_t owningTask, void *securityID, UInt32 type) APPLE_KEXT_OVERRIDE;
	bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
	IOReturn clientClose(void) APPLE_KEXT_OVERRIDE;
	IOReturn registerNotificationPort(mach_port_t port, UInt32 type,
	    io_user_reference_t refCon) APPLE_KEXT_OVERRIDE;
	IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args,
	    IOExternalMethodDispatch *dispatch, OSObject *target,
	    void *reference) APPLE_KEXT_OVERRIDE;
	/* fLock held: somebody waits for these. */
	bool wants(uint32_t type) const
	{
		return type < B2L_FB_NOTIFY_TYPES && fFunc[type] != 0 && port(type) != MACH_PORT_NULL;
	}
	/* Its own, or the last one given (until round 166 the only one: a second kind's port took the first one's place). */
	mach_port_t port(uint32_t type) const
	{
		return fPort[type] != MACH_PORT_NULL ? fPort[type] : fPort[fPortLast];
	}
	void notify(uint32_t type, const uint64_t *values, uint32_t count);
};

OSDefineMetaClassAndStructors(IOMobileFramebufferUserClient, IOUserClient);

/* Level-2 key of the panel's command set: the brightness is behind it too. */
static const uint8_t kPanelKey2On[] = { 0xf0, 0x5a, 0x5a }, kPanelKey2Off[] = { 0xf0, 0xa5, 0xa5 };
#include "B2LBacklight.h"

bool
AppleCLCD::start(IOService *provider)
{
	PE_Video video;

	if (!IOService::start(provider)) {
		return false;
	}
	PE_current_console(&video);
	uint64_t mapped_bytes=0;
    if(!b2l_early_range(&fPhys,&mapped_bytes))return false;
	fWidth = (uint32_t)video.v_width;
	fHeight = (uint32_t)video.v_height;
	fRowBytes = (uint32_t)video.v_rowBytes;
	if (fPhys == 0 || fWidth == 0 || fHeight == 0 || fWidth>8192 || fHeight>8192 || fRowBytes < fWidth * 4 || (uint64_t)fRowBytes*fHeight>mapped_bytes) {
		IOLog("B2L FB: no boot framebuffer\n");
		return false;
	}
	fLock = IOLockAlloc();
	if (b2l_fb_answer_lock == NULL) {
		b2l_fb_answer_lock = IOSimpleLockAlloc();
	}
	fPanelLock = IOLockAlloc();
	fRingLock = IOLockAlloc();
	fClients = OSArray::withCapacity(4);
	fSurface = b2l_surface_create_physical(fPhys, fWidth, fHeight, fRowBytes, B2L_FB_FORMAT_BGRA);
	fPanelPixels = fSurface != NULL ? fSurface->kernelAddress() : 0;
	fWorkLoop = IOWorkLoop::workLoop();
	if (fLock == NULL || fPanelLock == NULL || fClients == NULL || fPanelPixels == 0 || fWorkLoop == NULL) {
		IOLog("B2L FB: setup failed\n");
		OSSafeReleaseNULL(fSurface);    /* stays published: also held by the table */
		OSSafeReleaseNULL(fWorkLoop);
		return false;
	}
	/* From here on fPixels/fHeight describe only the area below the camera
	 * band: GetDisplaySize, copies, clipping and the shadow all use it. The
	 * default surface stays the whole physical panel and is never copied. */
	uint32_t inset = B2L_FB_TOP_INSET;
	PE_parse_boot_argn("b2l_fb_top_inset", &inset, sizeof(inset));
	if (inset > fHeight / 4) inset = 0;
	fTopInset = inset;
	fPixels = fPanelPixels + (uintptr_t)fRowBytes * inset;
	fHeight -= inset;
	b2l_hid_set_display_inset(inset, fHeight + inset);
	IOLog("B2L FB: top inset %u rows, presenting %ux%u\n", inset, fWidth, fHeight);
	/* Without a shadow every copy is a full write; without the thread call it
	 * runs in SwapEnd as before. Both are allowed to fail. */
	/* Dirty-span copy (64-byte aligned spans, see B2LBlit.h); boot argument
	 * b2l_fb_dirty=0 restores full-frame copies. */
	uint32_t dirty = 1;
	PE_parse_boot_argn("b2l_fb_dirty", &dirty, sizeof(dirty));
	fOutWidth = fWidth;
	fOutHeight = fHeight;
	fShadowStride = fRowBytes;
	fDotPitch = B2L_FB_DOT_PITCH;
	uint32_t renderWidth = 0;
	PE_parse_boot_argn("b2l_fb_render_width", &renderWidth, sizeof(renderWidth));
	if (dirty && renderWidth >= 320 && renderWidth < fWidth && !scaledSetup(renderWidth)) {
		IOLog("B2L FB: rendering at %u wide unavailable, full resolution\n", renderWidth);
	}
	fShadow = dirty ? (uint8_t *)IOMallocData((vm_size_t)fShadowStride * fHeight) : NULL;
	if (fScaled && fShadow == NULL) {
		/* The scaled path draws only from the shadow: without one, full size. */
		fScaled = false;
		fWidth = fOutWidth;
		fHeight = fOutHeight;
		fShadowStride = fRowBytes;
		fDotPitch = B2L_FB_DOT_PITCH;
	}
	IOLog("B2L FB: iOS renders %ux%u, panel %ux%u%s, dot pitch %u\n", fWidth, fHeight, fOutWidth, fOutHeight,
	    fScaled ? " (scaled up)" : "", fDotPitch);
	uint32_t gpuPresent = 1;
	PE_parse_boot_argn("b2l_fb_gpu", &gpuPresent, sizeof(gpuPresent));
	fGpuPresent = gpuPresent && fScaled && fTopInset == 0;
	IOLog("B2L FB: GPU present %s\n", fGpuPresent ? "on" : "off");
	uint32_t probe = 0;
	PE_parse_boot_argn("b2l_fb_probe", &probe, sizeof(probe));
	if (probe) probeStart();
	/* 0109 copied on a worker thread and SwapEnd returned before the copy;
	 * backboardd then presented almost nothing and the screen stayed dark.
	 * The thread was not why: the kernel stalled on unaligned writes of the
	 * dirty copy into the panel's memory (docs/build-0113.md). The path stays,
	 * unused, behind fCopyCall; round 144's thread is behindMain. */
	fCopyCall = NULL;
	IOLog("B2L FB: present shadow %s, copy worker %s\n", fShadow ? "on" : "off", fCopyCall ? "on" : "off");
	/* S10 port: display off from iOS (selector 12). b2l_fb_blank=0 disables it. */
	uint32_t blank = 1;
	PE_parse_boot_argn("b2l_fb_blank", &blank, sizeof(blank));
	fBlankCall = blank ? thread_call_allocate(&AppleCLCD::blankWorker, this) : NULL;
	fRestoreCall = fBlankCall ? thread_call_allocate(&AppleCLCD::restoreWorker, this) : NULL;
	fScanCall = fBlankCall ? thread_call_allocate(&AppleCLCD::scanWorker, this) : NULL;
	int scan = 0;
	PE_parse_boot_argn("b2l_fb_scan", &scan, sizeof(scan));
	fScanWanted = scan == 1;
	if (fBlankCall != NULL) gB2LCLCD = this;
	IOLog("B2L FB: display off by blanking %s\n", fBlankCall ? "on" : "off");
	IOMemoryDescriptor *regs = IOMemoryDescriptor::withPhysicalAddress(B2L_DECON_BASE, B2L_DECON_BYTES, kIODirectionInOut);
	fDeconMap = regs ? regs->map(kIOMapInhibitCache) : NULL;
	OSSafeReleaseNULL(regs);
	regs = IOMemoryDescriptor::withPhysicalAddress(B2L_DPU_DMA_BASE, B2L_DPU_DMA_BYTES, kIODirectionInOut);
	fDmaMap = regs ? regs->map(kIOMapInhibitCache) : NULL;
	OSSafeReleaseNULL(regs);
	fDecon = fDeconMap ? (volatile uint32_t *)fDeconMap->getVirtualAddress() : NULL;
	fDma = fDmaMap ? (volatile uint32_t *)fDmaMap->getVirtualAddress() : NULL;
	/* S10: DSIM0 for panel sleep. Only used when it looks like the boot chain
	 * left it: command mode, packet header FIFO empty, no all-ones reads. */
	int panelSleep = 1;
	PE_parse_boot_argn("b2l_fb_panel_sleep", &panelSleep, sizeof(panelSleep));
	regs = panelSleep && fBlankCall != NULL ?
	    IOMemoryDescriptor::withPhysicalAddress(B2L_DSIM_BASE, B2L_DSIM_BYTES, kIODirectionInOut) : NULL;
	fDsimMap = regs ? regs->map(kIOMapInhibitCache) : NULL;
	OSSafeReleaseNULL(regs);
	fDsim = fDsimMap ? (volatile uint32_t *)fDsimMap->getVirtualAddress() : NULL;
	if (fDsim != NULL) {
		uint32_t status1 = fDsim[B2L_DSIM_LINK_STATUS1 / 4], fifo = fDsim[B2L_DSIM_FIFOCTRL / 4];
		fPanelSleep = status1 != UINT32_MAX && fifo != UINT32_MAX && (fifo & B2L_DSIM_FIFO_EMPTY_PH);
		IOLog("B2L FB: DSIM link_status1=0x%x (cmd mode %u) fifoctrl=0x%x: panel sleep %s\n", status1,
		    (status1 >> 26) & 1, fifo, fPanelSleep ? "on" : "off");
	}
	panelWatch("at start");
	regs = IOMemoryDescriptor::withPhysicalAddress(B2L_DECON_BASE + 0x4000, 0x2000, kIODirectionIn);
	fDscMap = regs ? regs->map(kIOMapInhibitCache) : NULL;
	OSSafeReleaseNULL(regs);
	fDsc = fDscMap ? (volatile uint32_t *)fDscMap->getVirtualAddress() : NULL;
	readPps();
	int panelInit = 1;
	PE_parse_boot_argn("b2l_fb_panel_init", &panelInit, sizeof(panelInit));
	fPanelInit = panelInit == 1;
	int hold = 1;
	PE_parse_boot_argn("b2l_fb_hold", &hold, sizeof(hold));
	fHoldFrames = hold == 1 && fDecon != NULL;
	int scanout = 1;
	PE_parse_boot_argn("b2l_scanout", &scanout, sizeof(scanout));
	fScanout = scanout && fDecon != NULL && fDma != NULL;
	IOLog("B2L FB: scanout from surfaces %s\n", fScanout ? "on" : "off");
	ringStart();
	toldStart();
	int dump = 1;
	PE_parse_boot_argn("b2l_decon_dump", &dump, sizeof(dump));
	if (dump) {
		thread_t thread;
		retain();
		if (kernel_thread_start(&AppleCLCD::deconDumpMain, this, &thread) == KERN_SUCCESS) {
			thread_deallocate(thread);
		} else {
			release();
		}
	}
	if (fGpuPresent && fFlip.on) {
		thread_t thread;
		retain();
		if (kernel_thread_start(&AppleCLCD::behindTrial, this, &thread) == KERN_SUCCESS) {
			thread_deallocate(thread);
		} else {
			release();
		}
	}
	fVsync = IOTimerEventSource::timerEventSource(this, &AppleCLCD::vsyncFired);
	if (fVsync == NULL || fWorkLoop->addEventSource(fVsync) != kIOReturnSuccess) {
		IOLog("B2L FB: no vsync timer\n");
		return false;
	}
	IOLockLock(fLock);
	vsyncStart();
	IOLockUnlock(fLock);

	setProperty(kIOUserClientClassKey, "IOMobileFramebufferUserClient");
	setProperty("external", false);
	publishLayerLimits();
	publishRefresh();
	/*
	 * Round 125 (boot 124): no "DisplayPipePlaneBaseAlignment" here. It was a
	 * number (64) since October; iOS wants a dictionary there
	 * ({ PlaneBaseAlignmentLinear = n }, and { StrideLinearHorizontal,
	 * StrideLinearVertical } under "DisplayPipeStrideRequirements"). Core
	 * Animation asks for the type and passed the number by, VideoToolbox does
	 * not: its first video decoder took the number for a dictionary and
	 * mediaplaybackd ended there, at every video (YouTube in Safari played
	 * nothing). Without the property both use what the number said, 64.
	 */
	registerService();
	brightnessStart();
	IOLog("B2L FB: AppleCLCD %ux%u stride %u at 0x%llx, default surface %u\n",
	    fWidth, fHeight, fRowBytes, fPhys, fSurface->id);
	return true;
}

/*
 * Round 136: what this display takes as a layer.
 *
 * QuartzCore's window server reads these keys from the display's service when
 * it starts, and takes a display that says nothing for one of Apple's: several
 * layers in a frame, YCbCr ones among them. It then hands a full-screen Metal
 * layer or a video's '420f' surface to SwapEnd as a layer of its own and
 * composites only the rest. Here a frame of more than one layer leaves the
 * GPU's way (1.6 ms) for the CPU's copy, and a layer that is not BGRA is not
 * drawn at all. Boot 127, with Maps open: some 2000 frames in a row at 10 to
 * 14 ms each. Told the truth, the window server draws everything into one
 * layer on the GPU.
 *
 * The keys and what they mean were found by Scion on the same iOS
 * (docs/ios27/DISPLAY-LAYERS.md; docs/third-party.md); there it gave Maps its
 * map and the camera its viewfinder. b2l_fb_layers=N publishes N layers, 0
 * nothing at all, as before.
 */
void
AppleCLCD::publishLayerLimits(void)
{
	unsigned layers = 1;

	PE_parse_boot_argn("b2l_fb_layers", &layers, sizeof(layers));
	if (layers == 0) {
		b2l_diag_record("B2L FB: layer limits not published (b2l_fb_layers=0): several layers a frame are taken for possible\n");
		return;
	}
	setProperty("IOMFBYUVSupportKey", false);
	setProperty("IOMFBYUVPackedUnSupported", true);
	setProperty("IOMFBYUV420UnSupported", true);
	setProperty("IOMFBRGBMultiPlaneSupportKey", false);
	OSDictionary *limits = OSDictionary::withCapacity(1);
	OSNumber *most = OSNumber::withNumber((unsigned long long)layers, 32);
	if (limits != NULL && most != NULL && limits->setObject("MaxNumLayers", most)) {
		setProperty("IOMFBNumLayers", limits);
	}
	OSSafeReleaseNULL(most);
	OSSafeReleaseNULL(limits);
	b2l_diag_record("B2L FB: published: %u layer%s a frame, BGRA only (b2l_fb_layers)\n", layers, layers == 1 ? "" : "s");
}

/*
 * Round 139: how fast the panel is, where Core Animation looks for it. boot 142: backboardd asks this service for
 * "IOMFBDisplayRefresh" and got nothing; it then takes 60 a second for granted, which is what is said here. The two
 * keys, and what they count in, are Scion's finding (docs/third-party.md); there it changed nothing at 60 Hz.
 * b2l_fb_refresh=0: not said, as before.
 */
void
AppleCLCD::publishRefresh(void)
{
	unsigned hz = 60;
	uint64_t step = 0;

	PE_parse_boot_argn("b2l_fb_refresh", &hz, sizeof(hz));
	if (hz != 60) {
		b2l_diag_record("B2L FB: refresh rate not published (b2l_fb_refresh)\n");
		return;
	}
	nanoseconds_to_absolutetime(NSEC_PER_SEC / hz, &step);
	OSDictionary *refresh = OSDictionary::withCapacity(2);
	OSNumber *interval = OSNumber::withNumber(((1ull << 32) + hz / 2) / hz, 32);    /* seconds, in 2^-32 */
	OSNumber *ticks = OSNumber::withNumber(step, 32);
	if (refresh != NULL && interval != NULL && ticks != NULL &&
	    refresh->setObject("displayMinRefreshInterval", interval) &&
	    refresh->setObject("displayRefreshStepMachTime", ticks)) {
		setProperty("IOMFBDisplayRefresh", refresh);
		b2l_diag_record("B2L FB: published: %u Hz at most, %llu ticks a refresh (b2l_fb_refresh)\n", hz, step);
	}
	OSSafeReleaseNULL(ticks);
	OSSafeReleaseNULL(interval);
	OSSafeReleaseNULL(refresh);
}

/* Under fLock. */
void
AppleCLCD::vsyncStart(void)
{
	if (!fVsyncRuns && fVsync != NULL) {
		fVsyncRuns = true;
		fVsync->setTimeoutUS(B2L_FB_VSYNC_US);
	}
}

/*
 * Round 144: only while somebody waits for it. It ran from the start of the
 * kernel to its end, sixty wake-ups a second with the screen off as well; iOS
 * turns this notification off when it has nothing to draw and on again when
 * it does, and a client that turns it on starts the timer.
 */
void
AppleCLCD::vsyncFired(OSObject *owner, IOTimerEventSource *sender)
{
	AppleCLCD *fb = (AppleCLCD *)owner;
	uint64_t now = mach_continuous_time();  /* round 166: the library makes mach_absolute_time of it (_kern_egest_timestamp) */
	uint64_t count = ++fb->fVsyncCount;
	uint64_t values[6] = {
		(uint32_t)count, (uint32_t)(count >> 32),
		(uint32_t)now, (uint32_t)(now >> 32),
		0, 0,
	};

	if (fb->fProbe != NULL && count % 300 == 0) fb->probeTick();
	IOLockLock(fb->fLock);
	/* (round 136: the B2L FB PERF line of the first ten minutes is gone, B2L FRAMES and the GPU's pass clock say it
	 * for the whole run; its counters are no longer set to zero under the wake's fPerfCopies comparison) */
	bool wanted = fb->fProbe != NULL;
	for (unsigned int i = 0; i < fb->fClients->getCount(); i++) {
		IOMobileFramebufferUserClient *client =
		    (IOMobileFramebufferUserClient *)fb->fClients->getObject(i);
		wanted |= client->wants(B2L_FB_NOTIFY_VSYNC);
		client->notify(B2L_FB_NOTIFY_VSYNC, values, 6);
	}
	fb->fVsyncRuns = wanted;
	if (wanted) {
		sender->setTimeoutUS(B2L_FB_VSYNC_US);
	}
	IOLockUnlock(fb->fLock);
	static unsigned said;
	if (!wanted && said++ < 4) {
		b2l_diag_record("B2L FB: nobody waits for the refresh any more: its timer stops (after %llu)\n", count);
	}
}

void
AppleCLCD::addClient(IOMobileFramebufferUserClient *client)
{
	IOLockLock(fLock);
	fClients->setObject(client);
	IOLockUnlock(fLock);
}

void
AppleCLCD::removeClient(IOMobileFramebufferUserClient *client)
{
	IOLockLock(fLock);
	unsigned int i = fClients->getNextIndexOfObject(client, 0);
	if (i != (unsigned int)-1) {
		fClients->removeObject(i);
	}
	IOLockUnlock(fLock);
}

static uint32_t
get32(const uint8_t *p, uint32_t off)
{
	uint32_t v;
	memcpy(&v, p + off, 4);
	return v;
}

static uint32_t b2l_fb_swaps_logged, b2l_fb_odd_frames;
/* Presentation telemetry for the LIVE reporter: swaps, the longest gap between
 * two swaps since the last snapshot and how many gaps exceeded two seconds. */
static uint64_t b2l_fb_swap_count, b2l_fb_swap_last_abs, b2l_fb_swap_max_gap_abs, b2l_fb_swap_long_gaps;
static uint64_t b2l_fb_copy_count, b2l_fb_copy_total_abs, b2l_fb_copy_max_abs;
/* Round 139 (b2l_pace.h): the gaps since the last line, by class, and the time those of a moving screen took. */
static uint64_t b2l_fb_pace[B2L_PACE_CLASSES], b2l_fb_pace_moving_ns;
extern "C" void
b2l_fb_pace_snapshot(uint64_t out[6])
{
	uint64_t pictures = 0;
	for (unsigned i = 0; i < B2L_PACE_CLASSES; i++) {
		out[i] = __atomic_exchange_n(&b2l_fb_pace[i], 0, __ATOMIC_RELAXED);
		pictures += out[i];
	}
	const uint64_t moving = __atomic_exchange_n(&b2l_fb_pace_moving_ns, 0, __ATOMIC_RELAXED);
	out[B2L_PACE_CLASSES] = moving / NSEC_PER_MSEC;
	out[B2L_PACE_CLASSES + 1] = b2l_pace_rate10(pictures, moving);
}
/*
 * Round 144: what those pictures were late for. B2LMali says when the process that shows the pictures queued a chain
 * and how long each ran (two calls, from its own threads); the swap takes them. Pictures and nanoseconds by cause, all
 * the moving pictures' drawing, GPU time and chains, and the worst late one (b2l_pace_pack).
 */
static int b2l_fb_pace_pid;
static uint64_t b2l_fb_drawing_asked, b2l_fb_drawing_from, b2l_fb_drawing_gpu, b2l_fb_drawing_chains;  /* since the last swap */
static uint64_t b2l_fb_drawing_others;          /* of the GPU's time, what was other programs' (round 159, b2l_first.h) */
static uint64_t b2l_fb_late[2 * B2L_PACE_CAUSES], b2l_fb_drawn[4], b2l_fb_late_worst;
/* Round 148: a picture is on its way with SwapEnd over; the process that shows the pictures may go on meanwhile. */
static bool b2l_fb_drawing_still, b2l_fb_ahead_on;
extern "C" bool
b2l_fb_pace_queued(int pid, uint64_t now_ns)
{
	uint64_t none = 0;
	if (pid == 0 || pid != __atomic_load_n(&b2l_fb_pace_pid, __ATOMIC_RELAXED)) {
		return false;
	}
	(void)__atomic_compare_exchange_n(&b2l_fb_drawing_from, &none, now_ns, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED);
	__atomic_fetch_add(&b2l_fb_drawing_chains, 1, __ATOMIC_RELAXED);
	return true;
}
extern "C" bool
b2l_fb_ahead(int pid)
{
	return pid != 0 && __atomic_load_n(&b2l_fb_ahead_on, __ATOMIC_RELAXED) && pid == __atomic_load_n(&b2l_fb_pace_pid, __ATOMIC_RELAXED);
}
extern "C" void
b2l_fb_pace_ran(int pid, uint64_t ran_ns)
{
	/* another process's chain, while a picture is being drawn, is time that picture waited for the GPU too */
	const bool own = pid == __atomic_load_n(&b2l_fb_pace_pid, __ATOMIC_RELAXED);
	if (own || __atomic_load_n(&b2l_fb_drawing_from, __ATOMIC_RELAXED) != 0 || __atomic_load_n(&b2l_fb_drawing_still, __ATOMIC_RELAXED)) {
		__atomic_fetch_add(&b2l_fb_drawing_gpu, ran_ns, __ATOMIC_RELAXED);
		if (!own) {
			__atomic_fetch_add(&b2l_fb_drawing_others, ran_ns, __ATOMIC_RELAXED);
		}
	}
}
/* SwapWait: the page of the next picture is asked for. The first time since the last swap counts. */
extern "C" void
b2l_fb_pace_asked(int pid, uint64_t now_ns)
{
	uint64_t none = 0;
	if (pid != 0 && pid == __atomic_load_n(&b2l_fb_pace_pid, __ATOMIC_RELAXED)) {
		(void)__atomic_compare_exchange_n(&b2l_fb_drawing_asked, &none, now_ns, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED);
	}
}
/* At SwapEnd: what is counted from here on is of the next picture. */
static b2l_fb_picture
b2l_fb_pace_taken(bool still)
{
	const uint64_t asked = __atomic_exchange_n(&b2l_fb_drawing_asked, 0, __ATOMIC_RELAXED);
	const b2l_fb_picture p = { b2l_pace_began(asked, __atomic_exchange_n(&b2l_fb_drawing_from, 0, __ATOMIC_RELAXED)),
		__atomic_exchange_n(&b2l_fb_drawing_chains, 0, __ATOMIC_RELAXED) };
	__atomic_store_n(&b2l_fb_drawing_still, still, __ATOMIC_RELAXED);
	return p;
}
/* The picture's drawing is over: at SwapEnd, or when the GPU has come to its end (round 148). */
static void
b2l_fb_pace_drawn(uint64_t now_ns, uint64_t gap_ns, unsigned pace, const b2l_fb_picture *p)
{
	const uint64_t from = p->from, chains = p->chains;
	const uint64_t gpu = __atomic_exchange_n(&b2l_fb_drawing_gpu, 0, __ATOMIC_RELAXED),
	    others = __atomic_exchange_n(&b2l_fb_drawing_others, 0, __ATOMIC_RELAXED);
	__atomic_store_n(&b2l_fb_drawing_still, false, __ATOMIC_RELAXED);
	const uint64_t drawing = from != 0 && now_ns > from ? now_ns - from : 0;
	if (pace >= B2L_PACE_CLASSES) {
		return;
	}
	__atomic_fetch_add(&b2l_fb_drawn[0], drawing, __ATOMIC_RELAXED);
	__atomic_fetch_add(&b2l_fb_drawn[1], gpu, __ATOMIC_RELAXED);
	__atomic_fetch_add(&b2l_fb_drawn[2], chains, __ATOMIC_RELAXED);
	__atomic_fetch_add(&b2l_fb_drawn[3], others, __ATOMIC_RELAXED);
	if (pace != B2L_PACE_ON_TIME) {
		const unsigned cause = b2l_pace_cause(gap_ns, drawing, gpu);
		__atomic_fetch_add(&b2l_fb_late[cause], 1, __ATOMIC_RELAXED);
		__atomic_fetch_add(&b2l_fb_late[B2L_PACE_CAUSES + cause], gap_ns, __ATOMIC_RELAXED);
		const uint64_t word = b2l_pace_pack(gap_ns, drawing, gpu, chains);
		uint64_t worst = __atomic_load_n(&b2l_fb_late_worst, __ATOMIC_RELAXED);
		while (cause != B2L_PACE_BEGUN_LATE && word > worst && !__atomic_compare_exchange_n(&b2l_fb_late_worst, &worst, word, 0,
		    __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
	}
}
/* After b2l_fb_pace_snapshot(), with what it said: pictures by cause, milliseconds by cause, tenths of a picture a second
 * without those begun late; a picture's drawing and GPU time in microseconds, its chains in tenths; the worst one; the
 * microseconds of that GPU time that were other programs'. */
extern "C" void
b2l_fb_pace_causes(const uint64_t pace[6], uint64_t out[12])
{
	uint64_t ns[B2L_PACE_CAUSES], pictures = 0;
	for (unsigned i = 0; i < B2L_PACE_CLASSES; i++) {
		pictures += pace[i];
	}
	for (unsigned i = 0; i < B2L_PACE_CAUSES; i++) {
		out[i] = __atomic_exchange_n(&b2l_fb_late[i], 0, __ATOMIC_RELAXED);
		ns[i] = __atomic_exchange_n(&b2l_fb_late[B2L_PACE_CAUSES + i], 0, __ATOMIC_RELAXED);
		out[B2L_PACE_CAUSES + i] = ns[i] / NSEC_PER_MSEC;
	}
	const uint64_t moving = pace[B2L_PACE_CLASSES] * NSEC_PER_MSEC;
	out[6] = pictures > out[0] && moving > ns[0] ? b2l_pace_rate10(pictures - out[0], moving - ns[0]) : 0;
	for (unsigned i = 0; i < 3; i++) {
		const uint64_t all = __atomic_exchange_n(&b2l_fb_drawn[i], 0, __ATOMIC_RELAXED);
		out[7 + i] = pictures == 0 ? 0 : i < 2 ? all / pictures / 1000 : 10 * all / pictures;
	}
	out[10] = __atomic_exchange_n(&b2l_fb_late_worst, 0, __ATOMIC_RELAXED);
	const uint64_t others = __atomic_exchange_n(&b2l_fb_drawn[3], 0, __ATOMIC_RELAXED);
	out[11] = pictures == 0 ? 0 : others / pictures / 1000;
}
extern "C" void
b2l_fb_swap_snapshot(uint64_t out[7])
{
	out[0] = __atomic_load_n(&b2l_fb_swap_count, __ATOMIC_RELAXED);
	out[1] = __atomic_exchange_n(&b2l_fb_swap_max_gap_abs, 0, __ATOMIC_RELAXED);
	out[2] = __atomic_load_n(&b2l_fb_swap_long_gaps, __ATOMIC_RELAXED);
	out[3] = __atomic_load_n(&b2l_fb_swap_last_abs, __ATOMIC_RELAXED);
	out[4] = __atomic_load_n(&b2l_fb_copy_count, __ATOMIC_RELAXED);
	out[5] = __atomic_load_n(&b2l_fb_copy_total_abs, __ATOMIC_RELAXED);
	out[6] = __atomic_exchange_n(&b2l_fb_copy_max_abs, 0, __ATOMIC_RELAXED);
}
static void
b2l_fb_copy_note(uint64_t elapsed)
{
    __atomic_fetch_add(&b2l_fb_copy_count, 1, __ATOMIC_RELAXED);
    __atomic_fetch_add(&b2l_fb_copy_total_abs, elapsed, __ATOMIC_RELAXED);
    uint64_t maximum = __atomic_load_n(&b2l_fb_copy_max_abs, __ATOMIC_RELAXED);
    while (elapsed > maximum && !__atomic_compare_exchange_n(&b2l_fb_copy_max_abs,
        &maximum, elapsed, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
}
/*
 * Round 141 (b2l_answer.h): the second after the last finger left. The touch
 * driver's thread says when, the swaps come on backboardd's; what the processors
 * did is read outside the lock, at the finger and at each picture of that second.
 */
extern "C" void b2l_use_snapshot(struct b2l_use *out);  /* osfmk/arm64/b2l_persistent_log.c */
static struct b2l_answer b2l_fb_answer;
static struct b2l_use b2l_fb_answer_use;
static uint32_t b2l_fb_answer_lines;

static uint64_t
b2l_fb_now_ns(void)
{
	uint64_t ns = 0;
	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	return ns;
}

extern "C" void
b2l_fb_answer_finger(int down)
{
	struct b2l_use use = {};

	if (b2l_fb_answer_lock == NULL) {
		return;
	}
	if (!down) {
		b2l_use_snapshot(&use);
	}
	const uint64_t now = b2l_fb_now_ns();
	IOSimpleLockLock(b2l_fb_answer_lock);
	b2l_answer_finger(&b2l_fb_answer, down, now);
	b2l_fb_answer_use = use;
	IOSimpleLockUnlock(b2l_fb_answer_lock);
}

static void
b2l_fb_answer_picture(void)
{
	if (b2l_fb_answer_lock == NULL || __atomic_load_n(&b2l_fb_answer.from, __ATOMIC_RELAXED) == 0) {
		return;
	}
	struct b2l_use use = {}, before;
	uint64_t at = 0;

	b2l_use_snapshot(&use);
	const uint64_t now = b2l_fb_now_ns();
	IOSimpleLockLock(b2l_fb_answer_lock);
	const uint64_t hole = b2l_answer_picture(&b2l_fb_answer, now, &at);
	before = b2l_fb_answer_use;
	b2l_fb_answer_use = use;
	IOSimpleLockUnlock(b2l_fb_answer_lock);
	if (hole == 0 || __atomic_fetch_add(&b2l_fb_answer_lines, 1, __ATOMIC_RELAXED) >= B2L_ANSWER_LINES) {
		return;
	}
	b2l_diag_record("B2L ANSWER: %llu ms without a picture, %llu ms after the finger left: SpringBoard's main thread %llu ms in the app "
	    "and %llu in the kernel (fast cores %llu, the others %llu), %llu faults, %llu Mach calls, %llu others\n",
	    hole / NSEC_PER_MSEC, at / NSEC_PER_MSEC, b2l_use_ms(before.main_user, use.main_user), b2l_use_ms(before.main_system, use.main_system),
	    b2l_use_ms(before.main_kind[0], use.main_kind[0]), b2l_use_ms(before.main_kind[1], use.main_kind[1]), use.faults - before.faults, use.mach - before.mach, use.bsd - before.bsd);
	b2l_diag_record("B2L ANSWER: meanwhile all of SpringBoard %llu ms, backboardd %llu, everything %llu\n",
	    b2l_use_ms(before.ui, use.ui), b2l_use_ms(before.server, use.server), b2l_use_ms(before.all, use.all));
}

/* For the log's worker: false when no finger left since the last time. */
extern "C" bool
b2l_fb_answer_tell(struct b2l_answer *told)
{
	if (b2l_fb_answer_lock == NULL) {
		return false;
	}
	const uint64_t now = b2l_fb_now_ns();
	IOSimpleLockLock(b2l_fb_answer_lock);
	if (b2l_fb_answer.from != 0 && now - b2l_fb_answer.from > B2L_ANSWER_WINDOW_NS) {
		b2l_answer_close(&b2l_fb_answer);
	}
	b2l_answer_tell(&b2l_fb_answer, told);
	IOSimpleLockUnlock(b2l_fb_answer_lock);
	return told->looked != 0;
}

static void
b2l_fb_swap_note(const b2l_fb_picture *picture)
{
	b2l_fb_answer_picture();
	uint64_t now = mach_absolute_time(), last = __atomic_exchange_n(&b2l_fb_swap_last_abs, now, __ATOMIC_RELAXED);
	__atomic_fetch_add(&b2l_fb_swap_count, 1, __ATOMIC_RELAXED);
	if (last && now > last) {
		uint64_t gap = now - last, two_seconds = 0, max = __atomic_load_n(&b2l_fb_swap_max_gap_abs, __ATOMIC_RELAXED);
		nanoseconds_to_absolutetime(2 * NSEC_PER_SEC, &two_seconds);
		while (gap > max && !__atomic_compare_exchange_n(&b2l_fb_swap_max_gap_abs, &max, gap, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
		if (gap > two_seconds) __atomic_fetch_add(&b2l_fb_swap_long_gaps, 1, __ATOMIC_RELAXED);
		uint64_t gap_ns = 0;
		absolutetime_to_nanoseconds(gap, &gap_ns);
		const unsigned pace = b2l_pace_class(gap_ns);
		b2l_fb_pace_drawn(b2l_fb_now_ns(), gap_ns, pace, picture);
		if (pace < B2L_PACE_CLASSES) {
			__atomic_fetch_add(&b2l_fb_pace[pace], 1, __ATOMIC_RELAXED);
			__atomic_fetch_add(&b2l_fb_pace_moving_ns, gap_ns, __ATOMIC_RELAXED);
		}
	}
}

static uint64_t
b2l_probe_hash(const uint8_t *p, uint32_t n)
{
	uint64_t h = 0xcbf29ce484222325ull, v;
	for (uint32_t i = 0; i + 8 <= n; i += 8) { memcpy(&v, p + i, 8); h = (h ^ v) * 0x100000001b3ull; }
	return h;
}

static uint64_t
b2l_probe_uptime(void)
{
	uint64_t ns; absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	return ns / NSEC_PER_SEC;
}

void
AppleCLCD::probeStart(void)
{
	uint32_t bytes = fRowBytes * fHeight;
	fProbePages = (uint32_t)((bytes + PAGE_SIZE - 1) / PAGE_SIZE);
	fProbe = (uint8_t *)IOMallocData(bytes);
	fProbeHash = (uint64_t *)IOMallocData(fProbePages * sizeof(uint64_t));
	if (fProbe == NULL || fProbeHash == NULL) {
		IOLog("B2L FB PROBE: allocation failed\n");
		fProbe = NULL;
		return;
	}
	IOMemoryDescriptor *md = IOMemoryDescriptor::withAddressRange((mach_vm_address_t)fProbe, bytes,
	    kIODirectionNone, kernel_task);
	if (md != NULL && md->prepare() == kIOReturnSuccess) {
		unsigned runs = 0;
		for (IOByteCount off = 0; off < bytes && runs < 40;) {
			IOByteCount len = 0;
			addr64_t pa = md->getPhysicalSegment(off, &len, kIOMemoryMapperNone);
			if (!pa || !len) break;
			IOLog("B2L FB PROBE: run %u va_off=0x%llx pa=0x%llx len=0x%llx\n", runs++,
			    (uint64_t)off, (uint64_t)pa, (uint64_t)len);
			off += len;
		}
		md->complete();
	}
	OSSafeReleaseNULL(md);
	for (uint32_t i = 0; i < fProbePages; i++) {
		uint32_t n = (i + 1) * PAGE_SIZE <= bytes ? PAGE_SIZE : bytes - i * PAGE_SIZE;
		fProbeHash[i] = b2l_probe_hash(fProbe + (size_t)i * PAGE_SIZE, n);
	}
	IOLog("B2L FB PROBE: %u pages watched from sec=%llu, fill at sec=60\n", fProbePages, b2l_probe_uptime());
}

/* Every 5 s on the vsync work loop: report pages changed by anyone else,
 * then (once, at 60 s) fill the buffer and keep checking the pattern. */
void
AppleCLCD::probeTick(void)
{
	uint32_t bytes = fRowBytes * fHeight, changed = 0, logged = 0;
	uint64_t sec = b2l_probe_uptime();
	for (uint32_t i = 0; i < fProbePages; i++) {
		uint32_t n = (i + 1) * PAGE_SIZE <= bytes ? PAGE_SIZE : bytes - i * PAGE_SIZE;
		uint64_t h = b2l_probe_hash(fProbe + (size_t)i * PAGE_SIZE, n);
		if (h != fProbeHash[i]) {
			changed++;
			if (logged++ < 8) {
				IOMemoryDescriptor *md = IOMemoryDescriptor::withAddressRange(
				    (mach_vm_address_t)(fProbe + (size_t)i * PAGE_SIZE), PAGE_SIZE, kIODirectionNone, kernel_task);
				addr64_t pa = 0;
				if (md != NULL && md->prepare() == kIOReturnSuccess) {
					IOByteCount len = 0;
					pa = md->getPhysicalSegment(0, &len, kIOMemoryMapperNone);
					md->complete();
				}
				OSSafeReleaseNULL(md);
				IOLog("B2L FB PROBE: foreign write page=%u pa=0x%llx sec=%llu\n", i, (uint64_t)pa, sec);
			}
			fProbeHash[i] = h;
		}
	}
	if (fProbeReports++ < 120) {
		IOLog("B2L FB PROBE: sec=%llu filled=%d changed_pages=%u\n", sec, fProbeFilled, changed);
	}
	if (!fProbeFilled && sec >= 60) {
		/* The same kind of write the dirty copy's first fill makes. */
		for (uint32_t y = 0; y < fHeight; y++) {
			uint32_t *row = (uint32_t *)(fProbe + (size_t)y * fRowBytes);
			for (uint32_t x = 0; x < fRowBytes / 4; x++) row[x] = 0xff000000u | (y << 8) | (x & 0xff);
		}
		for (uint32_t i = 0; i < fProbePages; i++) {
			uint32_t n = (i + 1) * PAGE_SIZE <= bytes ? PAGE_SIZE : bytes - i * PAGE_SIZE;
			fProbeHash[i] = b2l_probe_hash(fProbe + (size_t)i * PAGE_SIZE, n);
		}
		fProbeFilled = true;
		IOLog("B2L FB PROBE: filled at sec=%llu\n", b2l_probe_uptime());
	}
}

/* Round 144 (b2l_behind.h): one picture handed over by swap(), or none for now. fLock is held, and let go of while it
 * is drawn. */
void
AppleCLCD::behindRun(void)
{
	while (!fBehindJob) {
		IOLockSleep(fLock, &fBehindJob, THREAD_UNINT);
	}
	fBehindJob = false;
	IOLockUnlock(fLock);
	const uint64_t start = mach_absolute_time();
	fAheadLast = 0;
	runCopy();
	const uint64_t ticks = mach_absolute_time() - start - fAheadLast;       /* round 148: the GPU's own drawing is not of it */
	IOLockLock(fLock);
	fBehindTicks += ticks;
	if (ticks > fBehindMaxTicks) fBehindMaxTicks = ticks;
	if (++fBehindRuns % 1000 == 0) {
		uint64_t each = 0, most = 0, waited = 0;
		absolutetime_to_nanoseconds(fBehindTicks / 1000, &each);
		absolutetime_to_nanoseconds(fBehindMaxTicks, &most);
		absolutetime_to_nanoseconds(fBehindWaitTicks, &waited);
		b2l_diag_record("B2L FB BEHIND: %u pictures drawn onto the panel after SwapEnd had returned; the last 1000 took "
		    "%llu us each, %llu at most, and iOS waited for one %u times, %llu us in all\n", fBehindRuns, each / 1000,
		    most / 1000, fBehindWaits, waited / 1000);
		fBehindTicks = fBehindMaxTicks = fBehindWaitTicks = 0;
		fBehindWaits = 0;
	}
}

void
AppleCLCD::behindMain(void *owner, wait_result_t result __unused)
{
	AppleCLCD *self = (AppleCLCD *)owner;
	IOLockLock(self->fLock);
	self->fBehindOn = true;
	for (;;) {
		self->behindRun();
	}
}

/* Round 151 (b2l_early.h): may what draws faster begin with the first pictures? The first who asks looks it up on the
 * disk, from a thread of its own and with no lock held; whoever comes meanwhile waits for the answer. */
static uint32_t gB2LEarly;

extern "C" bool
b2l_early(void)
{
	uint32_t asked = B2L_EARLY_UNKNOWN;

	if (__atomic_compare_exchange_n(&gB2LEarly, &asked, (uint32_t)B2L_EARLY_ASKING, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
		int wanted = 1;
		PE_parse_boot_argn("b2l_early", &wanted, sizeof(wanted));
		const bool proven = b2l_try_done(B2L_CHAIN_MARK_PATH) && b2l_try_done(B2L_BEHIND_MARK_PATH) &&
		    b2l_try_done(B2L_AHEAD_MARK_PATH);
		const bool yes = wanted && proven && b2l_try_begin(B2L_EARLY_MARK_PATH);
		b2l_diag_record("B2L EARLY: %s\n", yes ? "this build got through its trials before: chains, SwapEnd and the picture ahead "
		    "begin now" : !wanted ? "off (b2l_early=0)" : !proven ? "this build's trials come first; from its next start on they are left out" :
		    "off: TWO TRIES NEVER ENDED (" B2L_EARLY_MARK_PATH "), or no mark can be written; the trials come first");
		__atomic_store_n(&gB2LEarly, (uint32_t)(yes ? B2L_EARLY_YES : B2L_EARLY_NO), __ATOMIC_RELEASE);
	}
	while (__atomic_load_n(&gB2LEarly, __ATOMIC_ACQUIRE) == B2L_EARLY_ASKING) {
		IOSleep(20);
	}
	return __atomic_load_n(&gB2LEarly, __ATOMIC_ACQUIRE) == B2L_EARLY_YES;
}

/* Not while iOS starts (but see above), not without the flipped buffers, and not when a kernel began twice and never got
 * through (bsd/dev/b2l_try.c). b2l_fb_behind=0: SwapEnd draws as it did. */
void
AppleCLCD::behindTrial(void *owner, wait_result_t result __unused)
{
	AppleCLCD *self = (AppleCLCD *)owner;
	int wanted = 1;
	thread_t thread;

	PE_parse_boot_argn("b2l_fb_behind", &wanted, sizeof(wanted));
	while (wanted && self->fGpuFrames < B2L_EARLY_PICTURES) {
		IOSleep(250);
	}
	const bool early = wanted && b2l_early();
	while (wanted && !early && self->fGpuFrames < B2L_BEHIND_AFTER) {
		IOSleep(2000);
	}
	if (!wanted || !self->fFlip.on) {
		b2l_diag_record("B2L FB BEHIND: off (%s): SwapEnd draws the picture itself\n", wanted ? "one buffer" : "b2l_fb_behind=0");
	} else if (!early && !b2l_try_begin(B2L_BEHIND_MARK_PATH)) {
		b2l_diag_record("B2L FB BEHIND: off: TWO TRIES NEVER ENDED (%s); another build tries again\n", B2L_BEHIND_MARK_PATH);
	} else if (kernel_thread_start(&AppleCLCD::behindMain, self, &thread) != KERN_SUCCESS) {
		b2l_diag_record("B2L FB BEHIND: off: no thread\n");
	} else {
		thread_set_thread_name(thread, "b2l display");
		thread_deallocate(thread);
		b2l_diag_record("B2L FB BEHIND: from now on SwapEnd returns and a thread draws the picture\n");
		const unsigned enough = early ? B2L_EARLY_PICTURES : B2L_BEHIND_TRIAL;
		for (unsigned tries = 0; __atomic_load_n(&self->fBehindRuns, __ATOMIC_RELAXED) < enough && tries < 600; tries++) {
			IOSleep(early ? 250 : 1000);
		}
		if (!early) {
			b2l_try_end(B2L_BEHIND_MARK_PATH);
		}
		self->aheadTry(early);
	}
	thread_terminate(current_thread());
}

/* Round 148 (b2l_ahead.h): the picture handed over with its chains still queued. Until its last one is done, no lock
 * held; then it counts as drawn. */
void
AppleCLCD::aheadWait(const Job *job)
{
	const uint64_t start = mach_absolute_time();
	const bool done = b2l_mali_chain_done(job->chain, B2L_AHEAD_WAIT_MS);
	fAheadLast = mach_absolute_time() - start;
	b2l_fb_swap_note(&job->begun);
	fAheadTicks += fAheadLast;
	if (fAheadLast > fAheadMaxTicks) fAheadMaxTicks = fAheadLast;
	if (!done && fAheadLate++ < 8) {
		b2l_diag_record("B2L FB AHEAD: chain %llu not done after %u ms: the picture is shown as it is\n", job->chain, B2L_AHEAD_WAIT_MS);
	}
	if (__atomic_add_fetch(&fAheadRuns, 1, __ATOMIC_RELAXED) % 1000 == 0) {
		uint64_t each = 0, most = 0;
		absolutetime_to_nanoseconds(fAheadTicks / 1000, &each);
		absolutetime_to_nanoseconds(fAheadMaxTicks, &most);
		b2l_diag_record("B2L FB AHEAD: %u pictures handed over while the GPU drew them; the last 1000 needed it for %llu us more "
		    "each, %llu at most, and the processor was free meanwhile; %u not done in time\n", fAheadRuns, each / 1000, most / 1000,
		    fAheadLate);
		fAheadTicks = fAheadMaxTicks = 0;
	}
}

/* Not before pictures are drawn behind SwapEnd, and not when a kernel began twice and never got through. When the
 * process that draws goes away in the middle of the try, the mark stays as if the kernel had fallen, and this one
 * stops. b2l_gpu_ahead=0: commit waits for the GPU as it did. `early`: the mark is the one of all three. */
void
AppleCLCD::aheadTry(bool early)
{
	int wanted = 1;
	const int pid = __atomic_load_n(&b2l_fb_pace_pid, __ATOMIC_RELAXED);
	const unsigned enough = early ? B2L_EARLY_TRIAL : B2L_AHEAD_TRIAL;

	PE_parse_boot_argn("b2l_gpu_ahead", &wanted, sizeof(wanted));
	if (!wanted) {
		b2l_diag_record("B2L FB AHEAD: off (b2l_gpu_ahead=0): each picture is waited for before the next is begun\n");
		return;
	}
	if (!early && !b2l_try_begin(B2L_AHEAD_MARK_PATH)) {
		b2l_diag_record("B2L FB AHEAD: off: TWO TRIES NEVER ENDED (%s); another build tries again\n", B2L_AHEAD_MARK_PATH);
		return;
	}
	b2l_diag_record("B2L FB AHEAD: from now on the next picture is encoded while the GPU draws this one\n");
	__atomic_store_n(&b2l_fb_ahead_on, true, __ATOMIC_RELAXED);
	for (unsigned tries = 0; __atomic_load_n(&fAheadRuns, __ATOMIC_RELAXED) < enough && tries < 600; tries++) {
		IOSleep(1000);
		if (__atomic_load_n(&b2l_fb_pace_pid, __ATOMIC_RELAXED) != pid) {
			__atomic_store_n(&b2l_fb_ahead_on, false, __ATOMIC_RELAXED);
			b2l_diag_record("B2L FB AHEAD: off: THE PROCESS THAT DRAWS (%d) WENT AWAY in the try, after %u pictures\n", pid, fAheadRuns);
			return;
		}
	}
	b2l_try_end(early ? B2L_EARLY_MARK_PATH : B2L_AHEAD_MARK_PATH);
	b2l_diag_record("B2L FB AHEAD: the trial is over, %u pictures\n", fAheadRuns);
}

/* SwapWait: until swap `id` has been drawn; 0, or while SwapEnd still draws by itself: until nothing is. */
void
AppleCLCD::waitSwap(uint32_t id)
{
	IOLockLock(fLock);
	const uint64_t start = mach_absolute_time();
	bool waited = false;
	while (fBusy && !(fBehindOn && b2l_behind_done(fJobSwap, id))) {
		waited = true;
		IOLockSleep(fLock, &fBusy, THREAD_UNINT);
	}
	if (waited) {
		const uint64_t ticks = mach_absolute_time() - start;
		fPerfWaits++;
		fPerfWaitTicks += ticks;
		fBehindWaits++;
		fBehindWaitTicks += ticks;
	}
	IOLockUnlock(fLock);
}

/* Wait until no presentation is queued or being copied. */
void
AppleCLCD::waitIdle(void)
{
	IOLockLock(fLock);
	if (fBusy) {
		uint64_t start = mach_absolute_time();
		while (fBusy) IOLockSleep(fLock, &fBusy, THREAD_UNINT);
		fPerfWaits++;
		fPerfWaitTicks += mach_absolute_time() - start;
	}
	IOLockUnlock(fLock);
}

void
AppleCLCD::copyWorker(thread_call_param_t owner, thread_call_param_t unused __unused)
{
	((AppleCLCD *)owner)->runCopy();
}

/* S10 port: display off/on, see fBlanked. Called from iOS's display power
 * request (selector 12): only records the wish; the panel is rewritten on a
 * thread call. */
/* S10 port: the last display power iOS asked for, for B2LMali's CPU clocks
 * (standby rates while the display is off). */
static int gB2LDisplayOff;

extern "C" int
b2l_fb_display_is_off(void)
{
	return __atomic_load_n(&gB2LDisplayOff, __ATOMIC_ACQUIRE);
}

extern "C" void
b2l_fb_display_power(int on)
{
	AppleCLCD *fb = gB2LCLCD;
	__atomic_store_n(&gB2LDisplayOff, on ? 0 : 1, __ATOMIC_RELEASE);
	if (fb == NULL || fb->fBlankCall == NULL) return;
	__atomic_store_n(&fb->fBlankWanted, on ? 0 : 1, __ATOMIC_RELEASE);
	thread_call_enter(fb->fBlankCall);
	b2l_home_screen_display(!on);
}

extern "C" uint32_t
b2l_fb_panel_rows(void)
{
	return gB2LCLCD != NULL ? gB2LCLCD->fOutHeight : 0;
}

/* The time for a display that is off, or none (rows 0), from the library in SpringBoard. */
extern "C" bool
b2l_fb_always_on(const uint8_t *grey, uint32_t rows, uint32_t top)
{
	AppleCLCD *fb = gB2LCLCD;
	bool shown;

	if (fb == NULL || fb->fPanelLock == NULL) return false;
	IOLockLock(fb->fPanelLock);
	shown = fb->alwaysOnShow(grey, rows, top, b2l_aon_level(fb->fAonLight.nits));
	IOLockUnlock(fb->fPanelLock);
	return shown;
}

/* Round 171: the measure of the dark (B2LBattery.cpp): the panel without power, tried. 1: in force; 0: not to be; -1: not now. */
extern "C" int
b2l_panel_rest_trial(bool first)
{
	AppleCLCD *fb = gB2LCLCD;

	return fb == NULL || fb->fPanelLock == NULL ? 0 : fb->powerTrial(first);
}

/* 2026-11-16: the panel off now, from the power-off path (B2LPower.cpp), which
 * may not sleep: display off and sleep in over DSI, whose waits are IODelay.
 * Returns the DCS writes that went out (6 when all did). */
extern "C" unsigned
b2l_fb_panel_off_now(void)
{
	AppleCLCD *fb = gB2LCLCD;
	/* Already off (a low-battery shutdown in standby): the DSI link may be
	 * idle, so nothing is written to it. */
	if ((__atomic_exchange_n(&gB2LDisplayOff, 1, __ATOMIC_ACQ_REL) && (fb == NULL || !fb->fAonShown)) || fb == NULL) return 0;
	__atomic_store_n(&fb->fBlankWanted, 1, __ATOMIC_RELEASE);
	return fb->panelOff();
}

void
AppleCLCD::blankWorker(thread_call_param_t owner, thread_call_param_t unused __unused)
{
	AppleCLCD *fb = (AppleCLCD *)owner;
	IOLockLock(fb->fPanelLock);     /* a fade's step ends first */
	fb->applyBlank();
	IOLockUnlock(fb->fPanelLock);
}

/* Round 115: backboardd also sets IOMFBBrightnessLevel (nits, 16.16) on the display itself. Round 148: it stays there, for
 * the one that reads it: thermalmonitord, which counts the display's share of the heat, asked every five seconds. */
IOReturn
AppleCLCD::setProperties(OSObject *properties)
{
	static const char key[] = "IOMFBBrightnessLevel";
	OSDictionary *set = OSDynamicCast(OSDictionary, properties);
	OSNumber *level = set != NULL ? OSDynamicCast(OSNumber, set->getObject(key)) : NULL;

	if (level != NULL) {
		setProperty(key, level);
	}
	return kIOReturnSuccess;
}

/*
 * One DCS short write without a parameter (data type 0x05): clear the header
 * FIFO empty flag, queue the header, wait up to 50 ms for the FIFO to drain.
 * As Samsung's dsim_write_data for MIPI_DSI_DCS_SHORT_WRITE.
 */
bool
AppleCLCD::dsimShortWrite(uint8_t command)
{
	if (fDsim == NULL || !fPanelSleep) return false;
	uint32_t fifo = fDsim[B2L_DSIM_FIFOCTRL / 4];
	if (fifo == UINT32_MAX || !(fifo & B2L_DSIM_FIFO_EMPTY_PH)) return false;
	fDsim[B2L_DSIM_INTSRC / 4] = B2L_DSIM_INT_PH_FIFO_EMPTY;
	fDsim[B2L_DSIM_PKTHDR / 4] = 0x05u | ((uint32_t)command << 8);
	__asm__ volatile("dsb sy":::"memory");
	for (unsigned i = 0; i < 500; i++) {
		if (fDsim[B2L_DSIM_FIFOCTRL / 4] & B2L_DSIM_FIFO_EMPTY_PH) return true;
		IODelay(100);
	}
	return false;
}

/*
 * One command packet, as Samsung's dsim_write_data: long ones (DCS long write
 * 0x39, PPS 0x0a) put their bytes in the payload FIFO four at a time, little
 * end first, and give the length in the header; short ones carry up to two
 * bytes in the header. Waits up to 50 ms for the header FIFO to drain.
 */
bool
AppleCLCD::dsimPacket(uint8_t type, const uint8_t *data, uint32_t length)
{
	if (fDsim == NULL || !fPanelSleep) return false;
	uint32_t fifo = fDsim[B2L_DSIM_FIFOCTRL / 4];
	if (fifo == UINT32_MAX || !(fifo & B2L_DSIM_FIFO_EMPTY_PH)) return false;
	fDsim[B2L_DSIM_INTSRC / 4] = B2L_DSIM_INT_PH_FIFO_EMPTY;
	uint32_t header;
	if (type == 0x39 || type == 0x0a) {
		for (uint32_t i = 0; i < length; i += 4) {
			uint32_t word = 0;
			for (uint32_t b = 0; b < 4 && i + b < length; b++) {
				word |= (uint32_t)data[i + b] << (8 * b);
			}
			fDsim[B2L_DSIM_PAYLOAD / 4] = word;
		}
		header = type | (length & 0xffu) << 8 | ((length >> 8) & 0xffu) << 16;
	} else {
		header = type | (uint32_t)(length > 0 ? data[0] : 0) << 8 | (uint32_t)(length > 1 ? data[1] : 0) << 16;
	}
	fDsim[B2L_DSIM_PKTHDR / 4] = header;
	__asm__ volatile("dsb sy":::"memory");
	for (unsigned i = 0; i < 500; i++) {
		if (fDsim[B2L_DSIM_FIFOCTRL / 4] & B2L_DSIM_FIFO_EMPTY_PH) return true;
		IODelay(100);
	}
	return false;
}

/* A DCS write the way Samsung's panel driver sends one: 1 byte short, 2 bytes
 * short with a parameter, longer as a DCS long write. */
bool
AppleCLCD::dcsWrite(const uint8_t *data, uint32_t length)
{
	return dsimPacket(length == 1 ? 0x05 : length == 2 ? 0x15 : 0x39, data, length);
}

/*
 * The S10 panel (S6E3HA9, beyond1_a3_s0 in Samsung's kernel,
 * drivers/video/fbdev/exynos/panel/s6e3ha9/s6e3ha9_beyond1_a3_s0_panel.h).
 * Its init sequence sends the compression setup and the PPS before sleep out
 * and the scaler, address window, area, TE, error flag, FFC and TSP sync
 * after it; display on and off are wrapped in the level-1 key. Build 37 sent
 * bare sleep out + display on, and every wake left stripes: the panel had
 * lost its setup. The values are those for 1440x3040 with the scaler off;
 * brightness and the offset-addressed registers (ISC, STM, gamma mode) are
 * not resent. Returns the number of packets that went out.
 */
static const uint8_t kPanelKey1On[] = { 0x9f, 0xa5, 0xa5 }, kPanelKey1Off[] = { 0x9f, 0x5a, 0x5a };
static const uint8_t kPanelKey3On[] = { 0xfc, 0x5a, 0x5a }, kPanelKey3Off[] = { 0xfc, 0xa5, 0xa5 };
static const uint8_t kPanelDscOn[] = { 0x01 };
static const uint8_t kPanelPps[128] = {          /* 1440x3040, slices 720x40 */
	0x11, 0x00, 0x00, 0x89, 0x30, 0x80, 0x0B, 0xE0, 0x05, 0xA0, 0x00, 0x28, 0x02, 0xD0, 0x02, 0xD0,
	0x02, 0x00, 0x02, 0x68, 0x00, 0x20, 0x04, 0x6C, 0x00, 0x0A, 0x00, 0x0C, 0x02, 0x77, 0x01, 0xE9,
	0x18, 0x00, 0x10, 0xF0, 0x03, 0x0C, 0x20, 0x00, 0x06, 0x0B, 0x0B, 0x33, 0x0E, 0x1C, 0x2A, 0x38,
	0x46, 0x54, 0x62, 0x69, 0x70, 0x77, 0x79, 0x7B, 0x7D, 0x7E, 0x01, 0x02, 0x01, 0x00, 0x09, 0x40,
	0x09, 0xBE, 0x19, 0xFC, 0x19, 0xFA, 0x19, 0xF8, 0x1A, 0x38, 0x1A, 0x78, 0x1A, 0xB6, 0x2A, 0xF6,
	0x2B, 0x34, 0x2B, 0x74, 0x3B, 0x74, 0x6B, 0xF4,
};
static const uint8_t kPanelSleepOut[] = { 0x11 }, kPanelSleepIn[] = { 0x10 };
static const uint8_t kPanelDisplayOn[] = { 0x29 }, kPanelDisplayOff[] = { 0x28 };
static const uint8_t kPanelScaler[] = { 0xba, 0x01, 0x26, 0x08, 0x08, 0xf3 };
/*
 * Boot 41 (build 40): the scanout was right after every wake (0 rows unlike
 * the frame) and the panel reported normal mode, display on, no DSI errors,
 * yet the photos showed the top and bottom bands black or striped, the rest
 * right. Those bands are S-Boot's self mask (s6e3ha9_enable_self_mask): with
 * level 2 open it loads a mask image into the panel's SRAM (memory writes
 * 4C/5C), then switches the mask on with 7A for rows 0-149 and 2890-3039.
 * Sleep in evidently loses the SRAM while the mask stays on, and the bands
 * show whatever the SRAM holds. The image is S-Boot's own
 * data and stays out of this tree: after a wake the mask is switched off
 * (7A 00); the corners then come straight from iOS's frame.
 */
static const uint8_t kPanelMaskOff[] = { 0x7a, 0x00 };
static const uint8_t kPanelCaset[] = { 0x2a, 0x00, 0x00, 0x05, 0x9f };
static const uint8_t kPanelPaset[] = { 0x2b, 0x00, 0x00, 0x0b, 0xdf };
static const uint8_t kPanelSetArea[] = { 0x1a, 0x1f, 0x00, 0x00, 0x00, 0x00 };
static const uint8_t kPanelTeOn[] = { 0x35, 0x00 };
static const uint8_t kPanelErrFg[] = { 0xed, 0x04, 0x4c };
static const uint8_t kPanelFfc[] = { 0xc5, 0x0d, 0x10, 0xb4, 0x3e, 0x01 };
static const uint8_t kPanelTspHsync[] = { 0xb9, 0x01, 0xb0, 0xe1, 0x09, 0x00, 0x00, 0x00, 0x11, 0x03 };

#define B2L_DCS(table) dcsWrite(table, sizeof(table))

/* Boot 39: with Samsung's 1440x3040 table the stripes changed texture but
 * stayed. The encoder's own parameters are what the panel decoder must get. */
void
AppleCLCD::readPps(void)
{
	memcpy(fPps, kPanelPps, sizeof(fPps));
	fPpsFromDecon = false;
	if (fDsc == NULL) {
		b2l_diag_record("B2L PANEL DSC: not mapped, Samsung's PPS\n");
		return;
	}
	uint8_t dsc0[60], dsc1[60];
	for (unsigned w = 0; w < 15; w++) {
		uint32_t a = fDsc[(0x20 + 4 * w) / 4], b = fDsc[(0x1000 + 0x20 + 4 * w) / 4];
		for (unsigned i = 0; i < 4; i++) {
			dsc0[4 * w + i] = (uint8_t)(a >> (24 - 8 * i));
			dsc1[4 * w + i] = (uint8_t)(b >> (24 - 8 * i));
		}
	}
	unsigned differ = 0, between = 0;
	for (unsigned i = 0; i < 60; i++) {
		differ += dsc0[i] != kPanelPps[i];
		between += dsc0[i] != dsc1[i];
	}
	unsigned height = (unsigned)dsc0[6] << 8 | dsc0[7], width = (unsigned)dsc0[8] << 8 | dsc0[9];
	char hex[124];
	for (unsigned i = 0; i < 60; i++) {
		snprintf(hex + 2 * i, 3, "%02x", dsc0[i]);
	}
	b2l_diag_record("B2L PANEL DSC: control0=%08x control3=%08x dsc1 differs in %u bytes, Samsung's table in %u\n",
	    fDsc[0], fDsc[3], between, differ);
	b2l_diag_record("B2L PANEL DSC: pps %s\n", hex);
	/* Version 1.1, the panel's size, two equal encoders: use it. */
	if (dsc0[0] == 0x11 && width == 1440 && height >= 2960 && height <= 3040 && between == 0) {
		memcpy(fPps, dsc0, sizeof(dsc0));
		fPpsFromDecon = true;
	}
	b2l_diag_record("B2L PANEL DSC: %ux%u, panel gets %s PPS\n", width, height,
	    fPpsFromDecon ? "DECON's" : "Samsung's");
}

#define B2L_PANEL_ON_PACKETS 25u
#include "B2LPanelPower.h"
#include "B2LPanelMeter.h"
#include "B2LColours.h"
unsigned
AppleCLCD::panelSetUp(void)
{
	unsigned sent = 0;
	sent += B2L_DCS(kPanelKey1On);
	sent += dsimPacket(0x07, kPanelDscOn, sizeof(kPanelDscOn));     /* compression mode */
	sent += dsimPacket(0x0a, fPps, sizeof(fPps));                   /* picture parameter set */
	sent += B2L_DCS(kPanelKey1Off);
	sent += B2L_DCS(kPanelSleepOut);
	absolutetime_to_nanoseconds(mach_absolute_time(), &fSleepOut);
	if (fSleepOutWait == 0) {
		fSleepOutWait = 10;             /* the stock driver's; it was 120, which is what a sleep needs that follows a waking */
		PE_parse_boot_argn("b2l_panel_wait", &fSleepOutWait, sizeof(fSleepOutWait));
		fSleepOutWait = fSleepOutWait < 5 ? 5 : fSleepOutWait > 200 ? 200 : fSleepOutWait;
	}
	IOSleep(fSleepOutWait);
	sent += B2L_DCS(kPanelKey2On);
	sent += B2L_DCS(kPanelScaler);
	sent += B2L_DCS(kPanelMaskOff);
	sent += B2L_DCS(kPanelKey2Off);
	sent += B2L_DCS(kPanelCaset);
	sent += B2L_DCS(kPanelPaset);
	sent += B2L_DCS(kPanelKey1On);
	sent += B2L_DCS(kPanelSetArea);
	sent += B2L_DCS(kPanelTeOn);
	sent += B2L_DCS(kPanelKey1Off);
	sent += B2L_DCS(kPanelKey2On);
	sent += B2L_DCS(kPanelErrFg);
	sent += B2L_DCS(kPanelKey3On);
	sent += B2L_DCS(kPanelFfc);
	sent += B2L_DCS(kPanelKey3Off);
	sent += B2L_DCS(kPanelTspHsync);
	sent += B2L_DCS(kPanelKey2Off);
	return sent;            /* 22 */
}

/* Round 171: a panel whose power was cut gets it back first, and what the boot loader had set after its setup. One that does not
 * read as it should is cut and given its power once more: a panel in no state one knows is worse than a wake that takes longer. */
unsigned
AppleCLCD::panelOn(void)
{
	unsigned sent = 0;

	for (unsigned attempt = 0; attempt < 2; attempt++) {
		const struct b2l_pp_io io = B2L_PP_IO(this);
		const bool cut = fPower.cut;

		fPower.why = NULL;
		const bool back = !cut || b2l_pp_back(&fPower, &io);
		sent = panelSetUp();
		if (!cut || (powerGiven() && back)) {
			break;
		}
		powerFailed("on");
		if (attempt == 0) {
			(void)b2l_pp_cut(&fPower, &io, false);
			IOSleep(100);
		}
	}
	return sent;            /* 22; its light is panelLit() */
}

unsigned
AppleCLCD::panelLit(void)
{
	unsigned sent = 0;
	sent += B2L_DCS(kPanelKey1On);
	sent += B2L_DCS(kPanelDisplayOn);
	sent += B2L_DCS(kPanelKey1Off);
	return sent;
}

/* Nothing more before so long after it was told to leave its sleep. */
void
AppleCLCD::panelRested(unsigned ms)
{
	uint64_t now = 0;

	absolutetime_to_nanoseconds(mach_absolute_time(), &now);
	const uint64_t past = (now - fSleepOut) / 1000000;
	if (past < ms) {
		IOSleep(ms - (unsigned)past);
	}
}

/* Display off, then sleep in, each inside the level-1 key. */
unsigned
AppleCLCD::panelOff(void)
{
	unsigned sent = 0;
	sent += B2L_DCS(kPanelKey1On);
	sent += B2L_DCS(kPanelDisplayOff);
	sent += B2L_DCS(kPanelKey1Off);
	panelRested(120);
	sent += B2L_DCS(kPanelKey1On);
	sent += B2L_DCS(kPanelSleepIn);
	sent += B2L_DCS(kPanelKey1Off);
	return sent;            /* 6 */
}

#include "B2LAlwaysOn.h"

uint32_t
AppleCLCD::watchRead(unsigned i)
{
	if (i < 64) {
		unsigned off = i * 4;
		return fDsim == NULL || (off >= 0x58 && off <= 0x60) ? 0 : fDsim[i];
	}
	if (fDecon == NULL) {
		return 0;
	}
	return i < 128 ? fDecon[i - 64] : fDecon[0x200 / 4 + (i - 128)];
}

void
AppleCLCD::panelWatch(const char *when)
{
	static const unsigned count = sizeof(fWatch) / sizeof(fWatch[0]);
	if (!fWatchReady) {
		for (unsigned i = 0; i < count; i++) {
			fWatch[i] = watchRead(i);
		}
		fWatchReady = true;
		b2l_diag_record("B2L PANEL %s: dsim status1=%08x intsrc=%08x decon global=%08x pend=%08x %08x\n", when,
		    fWatch[0x0c / 4], fWatch[0x50 / 4], fWatch[64], fWatch[64 + 0x4c / 4], fWatch[64 + 0x50 / 4]);
		return;
	}
	if (fWatchEvents++ > 400) {
		return;
	}
	char line[200];
	int n = 0, shown = 0;
	for (unsigned i = 0; i < count && shown < 40; i++) {
		uint32_t now = watchRead(i);
		if (now == fWatch[i]) {
			continue;
		}
		unsigned off = i < 64 ? i * 4 : i < 128 ? (i - 64) * 4 : 0x200 + (i - 128) * 4;
		n += snprintf(line + n, sizeof(line) - n, " %s+%03x %x>%x", i < 64 ? "dsim" : "decon", off, fWatch[i], now);
		shown++;
		if (n > 150) {
			b2l_diag_record("B2L PANEL %s:%s\n", when, line);
			n = 0;
		}
	}
	b2l_diag_record("B2L PANEL %s:%s%s\n", when, n ? line : "", shown ? "" : " as at boot");
}

/*
 * S10: Samsung's driver stops DECON's frame triggers and waits for it to go
 * idle before it talks to the panel; boots 33-37 sent DCS commands whenever,
 * in the middle of a frame transfer as often as not (the register watch saw
 * DECON busy at random points), and every wake from then on left stripes.
 * Holding masks the TE trigger and waits up to 50 ms for the frame in flight
 * to end; releasing unmasks it. Returns whether DECON was idle.
 */
bool
AppleCLCD::holdFrames(bool hold)
{
	if (!fHoldFrames) {
		return false;
	}
	IOLockLock(fRingLock);
	fHeldForPanel = hold;
	if (hold) {
		triggerApply();
	} else {
		stillTouch();
	}
	IOLockUnlock(fRingLock);
	if (!hold) {
		return true;
	}
	for (unsigned i = 0; i < 100; i++) {
		if (fDecon[0] & B2L_DECON_GLOBAL_IDLE) {
			return true;
		}
		IODelay(500);
	}
	return false;
}

/*
 * Round 151. The controller fetched the whole picture from the memory at every one of the panel's refreshes, sixty times a
 * second, 1 GB of it, changed or not: "1321 pictures shown, 1800 refreshes" is a line of a phone in use, and one that lies
 * there with a page to read has none of the first. The panel has a memory of its own and shows what it was sent last by
 * itself; Samsung's driver lets the controller send one frame for each picture and shuts the trigger behind it
 * (decon_reg_wait_update_done_and_mask). Here: when nothing new was asked for in B2L_STILL_AFTER_MS, by which time the last
 * picture was sent several times, the trigger is shut; the next request opens it again, and the refresh after it takes the
 * picture as before. Whatever else has to reach the panel goes through pointAtPanel() or holdFrames(), which open it too.
 * b2l_still=0: as before.
 */
#define B2L_STILL_AFTER_MS            100

/* The trigger as the two who may shut it want it. fRingLock is held. */
void
AppleCLCD::triggerApply(void)
{
	const uint32_t is = fDecon[B2L_DECON_TRIG_CONTROL / 4];
	const uint32_t want = fHeldForPanel || fStill ? is | B2L_DECON_TRIG_MASK : is & ~B2L_DECON_TRIG_MASK;

	if (want != is) {
		fDecon[B2L_DECON_TRIG_CONTROL / 4] = want;
		__asm__ volatile("dsb sy":::"memory");
	}
}

/* Something for the panel to see: the frames go, and stop again a while after the last. fRingLock is held. */
void
AppleCLCD::stillTouch(void)
{
	const uint64_t now = mach_absolute_time();
	uint64_t after = 0;

	if (fStill) {
		__atomic_store_n(&fStill, false, __ATOMIC_RELAXED);
		fStillTicks += now - fStillBegan;
	}
	triggerApply();
	fStillSince = now;
	if (fStillWanted && fFlip.on && !fStillSet) {
		fStillSet = true;
		clock_interval_to_absolutetime_interval(B2L_STILL_AFTER_MS, NSEC_PER_MSEC, &after);
		thread_call_enter_delayed(fStillCall, now + after);
	}
}

void
AppleCLCD::stillLook(void)
{
	uint64_t after = 0;

	clock_interval_to_absolutetime_interval(B2L_STILL_AFTER_MS, NSEC_PER_MSEC, &after);
	IOLockLock(fRingLock);
	const uint64_t now = mach_absolute_time();
	fStillSet = false;
	/* (held for the panel's commands, or asleep: the frames' release looks again) */
	if (fStillWanted && fFlip.on && !fStill && !fHeldForPanel && !fPanelAsleep) {
		const uint64_t due = fStillSince + after;
		if (now < due || !ringTaken() || fFlip.next >= 0) {
			fStillSet = true;
			thread_call_enter_delayed(fStillCall, now < due ? due : now + after);
		} else {
			fStillBegan = now;
			fStillTimes++;
			__atomic_store_n(&fStill, true, __ATOMIC_RELAXED);
			triggerApply();
		}
	}
	IOLockUnlock(fRingLock);
}

void
AppleCLCD::stillWorker(thread_call_param_t owner, thread_call_param_t unused __unused)
{
	((AppleCLCD *)owner)->stillLook();
}

/* Round 171: what was wrong between the memory and the panel since the last call, taken back by it. 1: the link had nothing to send in
 * time (DSIM 0x50 bit 19); 2 and 4: the controller's resources and its time (DECON 0x50, bits 8 and 4). */
extern "C" uint32_t
b2l_fb_link_errors(void)
{
	AppleCLCD *fb = gB2LCLCD;
	uint32_t what = 0;

	if (fb == NULL || fb->fDsim == NULL || fb->fDecon == NULL) {
		return 0;
	}
	if (fb->fDsim[0x50 / 4] & 1u << 19) {
		fb->fDsim[0x50 / 4] = 1u << 19;
		what |= 1;
	}
	const uint32_t extra = fb->fDecon[0x50 / 4] & 0x110u;
	if (extra != 0) {
		fb->fDecon[0x50 / 4] = extra;
		what |= (extra & 0x100u ? 2 : 0) | (extra & 0x10u ? 4 : 0);
	}
	return what;
}

/* For the memory's clock (B2LMali.cpp): for how many ms nothing was sent to the panel; 0 while something is. */
extern "C" uint32_t
b2l_fb_still_ms(void)
{
	AppleCLCD *fb = gB2LCLCD;
	uint64_t ns = 0;

	if (fb == NULL || !__atomic_load_n(&fb->fStill, __ATOMIC_RELAXED)) {
		return 0;
	}
	const uint64_t began = __atomic_load_n(&fb->fStillBegan, __ATOMIC_RELAXED), now = mach_absolute_time();
	absolutetime_to_nanoseconds(now > began ? now - began : 0, &ns);
	return (uint32_t)(ns / NSEC_PER_MSEC) + 1;
}

/* Since the last time: how often the frames stood still, and for how many ms in all. */
extern "C" void
b2l_fb_still_snapshot(uint64_t out[2])
{
	static uint64_t times, ticks;
	AppleCLCD *fb = gB2LCLCD;
	uint64_t ns = 0;

	out[0] = out[1] = 0;
	if (fb == NULL || fb->fRingLock == NULL) {
		return;
	}
	IOLockLock(fb->fRingLock);
	const uint64_t all = fb->fStillTicks + (fb->fStill ? mach_absolute_time() - fb->fStillBegan : 0);
	out[0] = fb->fStillTimes - times;
	absolutetime_to_nanoseconds(all - ticks, &ns);
	times = fb->fStillTimes;
	ticks = all;
	IOLockUnlock(fb->fRingLock);
	out[1] = ns / NSEC_PER_MSEC;
}

void
AppleCLCD::applyBlank(void)
{
	bool off = __atomic_load_n(&fBlankWanted, __ATOMIC_ACQUIRE) == 1;
	/*
	 * S10: display off = DCS display off, so the panel goes dark at once; the
	 * panel memory is then painted black while dark, three frames let the black
	 * reach the panel, and DCS sleep in puts it to sleep; frames wait in the
	 * shadow. Display on = sleep out, a picture, display on: the panel holds black
	 * until iOS's next frame, so the frame from before off never shows.
	 * Without DSIM this is plain blanking, as before.
	 *
	 * The memory clock changes only while the panel sleeps or its picture
	 * stands still (round 151): raised here before anything reaches the panel
	 * again, lowered once it has gone to sleep. (Boots 33 to 35 blamed a change
	 * under a running panel for the striped bars after a wake; they were
	 * S-Boot's self mask losing its memory in the panel's sleep.)
	 */
	panelWatch(off ? "before off" : "before on");
	if (!off) b2l_mif_for_display(1);
	b2l_shub_screen(!off);
	/* Build 37: the black goes out with the frames still running; then the
	 * frames are held and the panel gets display off + sleep in. On wake it
	 * gets sleep out + display on, still held, and only then frames resume. */
	bool sleepPanel = off && fPanelSleep && !fPanelAsleep;
	auto light = [this]() {
		const bool awake = alwaysOnWake();              /* round 167 */
		if (!fPanelAsleep && !awake) return;
		bool done = awake, dark = false;
		if (awake) {
			b2l_diag_record("B2L FB: the panel out of its low power mode (%u pictures of the time in all)\n", fAonPictures);
		} else if (fPanelInit) {
			for (unsigned attempt = 0; attempt < 2 && !done; attempt++) {
				done = panelOn() == B2L_PANEL_ON_PACKETS - 3;
				if (!done) IOSleep(20);
			}
			dark = true;
		} else {
			for (unsigned attempt = 0; attempt < 3 && !done; attempt++) {
				bool out = dsimShortWrite(0x11);        /* sleep out (harmless if awake) */
				IOSleep(120);
				done = dsimShortWrite(0x29) && out;     /* display on */
				if (!done) IOSleep(20);
			}
		}
		fPanelAsleep = false;
		if (fAorWanted != 0) {
			tellPanelWarmth();
			tellPanelCount();
			const bool level = aorPackets(fAorWanted);      /* frames are still held */
			const bool limit = !fPanelLimit || currentLimit(false);
			b2l_diag_record("B2L BACKLIGHT: AOR %04x sent again after the wake%s%s\n", fAorWanted, level ? "" : ": FAILED",
			    limit ? "" : ", the current limit FAILED");
		}
		IOLockLock(fRingLock);
		(void)coloursApply();           /* round 171: what was asked for meanwhile; and if the controller had lost it */
		IOLockUnlock(fRingLock);
		if (dark) {
			done = firstLight() && done;
		}
		panelRead("lit", false);
		bool held = holdFrames(false);
		b2l_diag_record("B2L FB: DCS sleep out + display on %s, frames %s\n", done ? "sent" : "FAILED",
		    held ? "released" : "never held");
		panelWatch("lit");
	};

	IOLockLock(fLock);
	while (fBusy) IOLockSleep(fLock, &fBusy, THREAD_UNINT);
	if (off == fBlanked) {
		IOLockUnlock(fLock);
		if (!off) light();
		return;
	}
	fBlanked = off;
	if (!off) {             /* round 171: whoever sleeps with the radio's chip and with the Bluetooth one looks again (B2LWakePins.h) */
		b2l_wake_pin_kick(7);
		b2l_wake_pin_kick(19);
	}
	fBusy = true;           /* no copy runs while the panel is rewritten */
	IOLockUnlock(fLock);

	if (!off) pointAtPanel();       /* a flipped channel would keep showing its surface */
	IOLockLock(fLock);
	bool shadowValid = fShadowValid;
	IOLockUnlock(fLock);
	if (off) {
		if (fScanCall != NULL) thread_call_cancel(fScanCall);
		if (fScans == 0 && fScanWanted) stripeScan("before the first off", true);
	}
	uint64_t start = mach_absolute_time();
	if (off) {
		/* Whole rows, so every write is 64-byte aligned like all other panel writes. */
		for (uint32_t y = 0; y < fOutHeight; y++) {
			volatile uint64_t *row = (volatile uint64_t *)(fPixels + (uintptr_t)y * fRowBytes);
			for (uint32_t x = 0; x < fRowBytes / 8; x++) row[x] = ((uint64_t)B2L_FB_SLEEP_PAINT << 32) | B2L_FB_SLEEP_PAINT;
		}
	}
	__asm__ volatile("dsb sy":::"memory");
	if (off) pointAtPanel();        /* round 139: once it is black, not before */
	if (sleepPanel) {
		IOSleep(50);                                    /* the black frame reaches the panel */
		bool idle = holdFrames(true);
		panelRead("before off", false);
		bool dark, slept;
		if (fPanelInit) {
			unsigned sent = panelOff();
			dark = sent >= 3;
			slept = sent == 6;
		} else {
			dark = dsimShortWrite(0x28);            /* display off */
			slept = dark && dsimShortWrite(0x10);   /* sleep in */
		}
		IOSleep(120);
		fPanelAsleep = dark;
		if (!dark) {
			holdFrames(false);
		}
		b2l_diag_record("B2L FB: DCS display off %s, sleep in %s, DECON %s\n", dark ? "sent" : "FAILED",
		    slept ? "sent" : "FAILED", !fHoldFrames ? "not held" : idle ? "held idle" : "held, still busy after 50 ms");
		panelWatch("asleep");
		if (slept) {
			powerCut();             /* round 171 */
			b2l_mif_for_display(0);
		}
	}
	uint64_t ns = 0;
	absolutetime_to_nanoseconds(mach_absolute_time() - start, &ns);

	IOLockLock(fLock);
	if (!off) {
		/* Stay black for iOS's next frame, which then fills the whole panel. */
		fWakeRestore = fShadow != NULL && shadowValid;
		fWakeCopies = fPerfCopies;
		fShadowValid = false;
	}
	fBusy = false;
	IOLockWakeup(fLock, &fBusy, false);
	IOLockUnlock(fLock);
	if (!off) light();
	if (!off && fRestoreCall != NULL) {
		uint64_t deadline;
		clock_interval_to_deadline(1000, NSEC_PER_MSEC, &deadline);
		thread_call_enter_delayed(fRestoreCall, deadline);
	}
	if (!off && fScanCall != NULL && fScanWanted) {
		uint64_t deadline;
		fScanStep = 0;
		clock_interval_to_deadline(1500, NSEC_PER_MSEC, &deadline);
		thread_call_enter_delayed(fScanCall, deadline);
	}
	b2l_diag_record("B2L FB: display %s, panel %s in %llu us\n", off ? "off" : "on",
	    off ? (fPanelAsleep ? "blanked and asleep" : "blanked") : "black until the next frame", ns / 1000);
}

/*
 * One DCS read (Samsung's dsim_read_data): the largest reply allowed, the
 * read request with a bus turnaround, then the reply from the RX FIFO.
 * Short replies carry 1-2 bytes in the header, long ones a length and payload
 * words; an acknowledge-and-error report (0x02) is returned in *report. Only
 * with DECON held, so nothing else is on the link. Up to 20 ms. Round 171: up to
 * 160 bytes (eight before).
 */
#define B2L_DSIM_READ_MOST      160u    /* bytes: the longest register of b2l_panel_power.h, and a little */
#define B2L_DSIM_READ_WORDS     64u     /* what the FIFO holds */
bool
AppleCLCD::dsimRead(uint8_t reg, uint8_t *buf, unsigned want, unsigned *got, uint32_t *intsrc, uint32_t *report)
{
	*got = 0;
	*intsrc = 0;
	*report = 0;
	if (fDsim == NULL || !fPanelSleep || want == 0 || want > B2L_DSIM_READ_MOST) return false;
	for (unsigned i = 0; i < 32 && !(fDsim[B2L_DSIM_FIFOCTRL / 4] & B2L_DSIM_FIFO_EMPTY_RX); i++) {
		(void)fDsim[B2L_DSIM_RXFIFO / 4];
	}
	fDsim[B2L_DSIM_INTSRC / 4] = B2L_DSIM_INT_RX_DATA_DONE | B2L_DSIM_INT_BTA_TOUT | B2L_DSIM_INT_LPRX_TOUT;
	const uint8_t size[2] = { (uint8_t)want, 0 };
	if (!dsimPacket(0x37, size, 2)) return false;           /* set maximum return packet size */
	if (!(fDsim[B2L_DSIM_FIFOCTRL / 4] & B2L_DSIM_FIFO_EMPTY_PH)) return false;
	fDsim[B2L_DSIM_INTSRC / 4] = B2L_DSIM_INT_PH_FIFO_EMPTY;
	fDsim[B2L_DSIM_PKTHDR / 4] = (1u << 24) | 0x06u | (uint32_t)reg << 8;   /* DCS read + bus turnaround */
	__asm__ volatile("dsb sy":::"memory");
	uint32_t status = 0;
	for (unsigned i = 0; i < 200; i++) {
		status = fDsim[B2L_DSIM_INTSRC / 4];
		if (status & (B2L_DSIM_INT_RX_DATA_DONE | B2L_DSIM_INT_BTA_TOUT | B2L_DSIM_INT_LPRX_TOUT)) break;
		IODelay(100);
	}
	*intsrc = status;
	if (!(status & B2L_DSIM_INT_RX_DATA_DONE)) return false;
	unsigned n = 0;
	for (unsigned w = 0; w < B2L_DSIM_READ_WORDS && !(fDsim[B2L_DSIM_FIFOCTRL / 4] & B2L_DSIM_FIFO_EMPTY_RX); w++) {
		uint32_t v = fDsim[B2L_DSIM_RXFIFO / 4];
		uint8_t type = (uint8_t)v;
		if (type == 0x21 || type == 0x11 || type == 0x22 || type == 0x12) {
			unsigned bytes = (type == 0x22 || type == 0x12) ? 2 : 1;
			for (unsigned b = 0; b < bytes && n < want; b++) buf[n++] = (uint8_t)(v >> (8 + 8 * b));
		} else if (type == 0x1c || type == 0x1a) {
			unsigned length = (v >> 8) & 0xffff;
			for (unsigned i = 0; i < length && w < B2L_DSIM_READ_WORDS; i += 4) {
				if (fDsim[B2L_DSIM_FIFOCTRL / 4] & B2L_DSIM_FIFO_EMPTY_RX) break;
				uint32_t word = fDsim[B2L_DSIM_RXFIFO / 4];
				w++;
				for (unsigned b = 0; b < 4 && i + b < length && n < want; b++) buf[n++] = (uint8_t)(word >> (8 * b));
			}
		} else if (type == 0x02) {
			*report = (v >> 8) & 0xffff;
		}
	}
	fDsim[B2L_DSIM_INTSRC / 4] = B2L_DSIM_INT_RX_DATA_DONE;
	*got = n;
	return n > 0;
}

/* RDDPM 0x0a, RDDSM 0x0e, DSI error count 0x05, ERR_FG 0xee, ERR 0xea: what
 * Samsung's driver dumps when the panel misbehaves. */
void
AppleCLCD::panelRead(const char *when, bool hold)
{
	static const struct { uint8_t reg, length; } regs[] = {
		{ 0x0a, 1 }, { 0x0e, 1 }, { 0x0f, 1 }, { 0x05, 1 }, { 0xee, 1 }, { 0xea, 3 }, { 0x7a, 4 },
	};
	if (fDsim == NULL || !fPanelSleep || fPanelAsleep || fPanelReads >= 40) return;
	fPanelReads++;
	bool held = hold && holdFrames(true);
	dcsWrite(kPanelKey2On, sizeof(kPanelKey2On));          /* 0x7a sits behind level 2 */
	char line[200];
	int n = 0;
	for (unsigned r = 0; r < sizeof(regs) / sizeof(regs[0]) && n < (int)sizeof(line) - 24; r++) {
		uint8_t b[8];
		unsigned got = 0;
		uint32_t intsrc = 0, report = 0;
		bool ok = dsimRead(regs[r].reg, b, regs[r].length, &got, &intsrc, &report);
		n += snprintf(line + n, sizeof(line) - n, " %02x=", regs[r].reg);
		if (ok) {
			for (unsigned i = 0; i < got; i++) n += snprintf(line + n, sizeof(line) - n, "%02x", b[i]);
		} else {
			n += snprintf(line + n, sizeof(line) - n, "?(int %08x)", intsrc);
		}
		if (report) n += snprintf(line + n, sizeof(line) - n, "!%04x", report);
	}
	dcsWrite(kPanelKey2Off, sizeof(kPanelKey2Off));
	if (held) holdFrames(false);
	uint32_t intsrc = fDsim[B2L_DSIM_INTSRC / 4];
	b2l_diag_record("B2L PANEL READ %s:%s dsim intsrc=%08x%s\n", when, line, intsrc,
	    (intsrc & B2L_DSIM_INT_UNDER_RUN) ? " UNDERRUN" : "");
	/* Round 171: whether the link's clock generator may sleep between two pictures as in the stock kernel (DSIM 0x4c bit 29, DECON
	 * 0x90 bit 0) and its clock lane be let go (0x20 bit 25); and the panel's own word that its supply is there (gpg2-2). Only read. */
	static volatile uint32_t *pin;
	if (pin == NULL) {
		pin = panelPowerPlace(0x104300c4ull);
	}
	b2l_diag_record("B2L PANEL LINK %s: dsim 4c=%08x 20=%08x decon 90=%08x, the panel's supply %s\n", when, fDsim[0x4c / 4],
	    fDsim[0x20 / 4], fDecon != NULL ? fDecon[0x90 / 4] : 0, pin == NULL ? "unknown" : *pin >> 2 & 1u ? "there" : "GONE");
}

/* The scanout pixel within the 3x3 source texels around (sx, sy), per colour
 * channel, give or take 12: what a bilinear GPU upscale can produce. */
static bool
b2l_near_source(uint32_t v, const uint8_t *src, uint32_t bpr, uint32_t w, uint32_t h, uint32_t sx, uint32_t sy)
{
	int lo[3] = { 255, 255, 255 }, hi[3] = { 0, 0, 0 };
	for (int dy = -1; dy <= 1; dy++) {
		int y = (int)sy + dy;
		if (y < 0 || y >= (int)h) continue;
		const uint32_t *row = (const uint32_t *)(src + (uint64_t)y * bpr);
		for (int dx = -1; dx <= 1; dx++) {
			int x = (int)sx + dx;
			if (x < 0 || x >= (int)w) continue;
			uint32_t t = row[x];
			for (int c = 0; c < 3; c++) {
				int k = (int)((t >> (8 * c)) & 0xff);
				if (k < lo[c]) lo[c] = k;
				if (k > hi[c]) hi[c] = k;
			}
		}
	}
	for (int c = 0; c < 3; c++) {
		int k = (int)((v >> (8 * c)) & 0xff);
		if (k < lo[c] - 12 || k > hi[c] + 12) return false;
	}
	return true;
}

/*
 * Every row of the scanout, every 8th pixel: rows still holding the sleep
 * paint, and rows unlike the surface the GPU last presented (when nothing
 * was drawn since). Runs of such rows are listed as first+count. With locked,
 * the caller holds fBusy already.
 */
void
AppleCLCD::stripeScan(const char *when, bool locked)
{
	if (fPixels == 0 || !fScaled || fScans >= 24) return;
	if (!locked) {
		IOLockLock(fLock);
		while (fBusy) IOLockSleep(fLock, &fBusy, THREAD_UNINT);
		if (fBlanked) {
			IOLockUnlock(fLock);
			return;
		}
		fBusy = true;
		IOLockUnlock(fLock);
		panelRead(when, true);
	}
	fScans++;
	IOLockLock(fLock);
	B2LSurface *src = fLastSource;
	bool current = src != NULL && fLastGpuFrame != 0 && fLastGpuFrame == fGpuFrames;
	uint32_t seed = fLastSeed;
	if (src != NULL) src->retain();
	IOLockUnlock(fLock);
	const uint8_t *sp = NULL;
	uint32_t sw = 0, sh = 0, sbpr = 0;
	if (current && b2l_surface_current_seed(src) == seed && src->kernelAddress() != 0 &&
	    src->width == fWidth && src->height == fHeight && src->bytesPerElement == 4 && src->bytesPerRow >= fWidth * 4) {
		b2l_surface_cpu_access(src);    /* read with the CPU below: drop lines the GPU made stale */
		sp = (const uint8_t *)src->kernelAddress() + src->offset;
		sw = src->width;
		sh = src->height;
		sbpr = src->bytesPerRow;
	}
	uint64_t start = mach_absolute_time();
	unsigned paintRows = 0, badRows = 0, runs = 0, samples = 0;
	char list[120];
	int n = 0;
	list[0] = 0;
	bool inRun = false;
	uint32_t runStart = 0, firstX = 0, firstY = UINT32_MAX, firstPanel = 0, firstFrame = 0;
	for (uint32_t y = 0; y <= fOutHeight; y++) {
		bool stripe = false;
		if (y < fOutHeight) {
			const volatile uint32_t *row = (const volatile uint32_t *)(fPixels + (uintptr_t)y * fRowBytes);
			uint32_t sy = sp ? (uint32_t)(((uint64_t)y * 2 + 1) * sh / (2ull * fOutHeight)) : 0;
			unsigned paint = 0, bad = 0, count = 0;
			for (uint32_t x = 4; x < fOutWidth; x += 8) {
				uint32_t v = row[x];
				count++;
				if (v == B2L_FB_SLEEP_PAINT) paint++;
				if (sp) {
					uint32_t sx = (uint32_t)(((uint64_t)x * 2 + 1) * sw / (2ull * fOutWidth));
					if (!b2l_near_source(v, sp, sbpr, sw, sh, sx, sy)) {
						if (bad++ == 0 && firstY == UINT32_MAX) {
							firstX = x;
							firstY = y;
							firstPanel = v & 0xffffff;
							firstFrame = ((const uint32_t *)(sp + (uint64_t)sy * sbpr))[sx] & 0xffffff;
						}
					}
				}
			}
			samples += count;
			bool painted = paint * 2 > count;
			bool unlike = bad * 8 > count;
			paintRows += painted;
			badRows += unlike;
			stripe = painted || unlike;
		}
		if (stripe && !inRun) {
			inRun = true;
			runStart = y;
		} else if (!stripe && inRun) {
			inRun = false;
			if (runs++ < 8 && n < (int)sizeof(list) - 16) {
				n += snprintf(list + n, sizeof(list) - n, " %u+%u", runStart, y - runStart);
			}
		}
	}
	uint32_t intsrc = fDsim != NULL ? fDsim[B2L_DSIM_INTSRC / 4] : 0;
	if (!locked) {
		IOLockLock(fLock);
		fBusy = false;
		IOLockWakeup(fLock, &fBusy, false);
		IOLockUnlock(fLock);
	}
	if (src != NULL) src->release();
	uint64_t ns = 0;
	absolutetime_to_nanoseconds(mach_absolute_time() - start, &ns);
	if (!sp) {
		b2l_diag_record("B2L STRIPES %s: %u rows sleep-painted, %u runs%s; no frame to compare (%s), %u samples in %llu us\n",
		    when, paintRows, runs, list, src == NULL ? "no GPU frame yet" : current ? "redrawn since" : "CPU copy since",
		    samples, ns / 1000);
		return;
	}
	b2l_diag_record("B2L STRIPES %s: %u rows unlike the frame, %u sleep-painted, %u runs%s; first (%u,%u) panel %06x frame %06x; "
	    "dsim intsrc=%08x; %u samples in %llu us\n", when, badRows, paintRows, runs, list, firstX,
	    firstY == UINT32_MAX ? 0 : firstY, firstPanel, firstFrame, intsrc, samples, ns / 1000);
}

/* 1.5 and 20 s after the display came on (boot 41 found the scanout right). */
void
AppleCLCD::scanWorker(thread_call_param_t owner, thread_call_param_t unused __unused)
{
	static const unsigned at_ms[] = { 1500, 20000 };
	AppleCLCD *fb = (AppleCLCD *)owner;
	unsigned step = fb->fScanStep;
	if (step >= sizeof(at_ms) / sizeof(at_ms[0])) return;
	char when[40];
	snprintf(when, sizeof(when), "%u.%u s after on", at_ms[step] / 1000, at_ms[step] % 1000 / 100);
	fb->stripeScan(when, false);
	if (step + 1 < sizeof(at_ms) / sizeof(at_ms[0]) && __atomic_load_n(&fb->fBlankWanted, __ATOMIC_ACQUIRE) == 0) {
		uint64_t deadline;
		fb->fScanStep = step + 1;
		clock_interval_to_deadline(at_ms[step + 1] - at_ms[step], NSEC_PER_MSEC, &deadline);
		thread_call_enter_delayed(fb->fScanCall, deadline);
	}
}

void
AppleCLCD::restoreWorker(thread_call_param_t owner, thread_call_param_t unused __unused)
{
	((AppleCLCD *)owner)->restoreAfterWake();
}

/* A second after the display came on: if iOS sent no frame, show the shadow. */
void
AppleCLCD::restoreAfterWake(void)
{
	panelWatch("1 s after on");
	IOLockLock(fLock);
	while (fBusy) IOLockSleep(fLock, &fBusy, THREAD_UNINT);
	if (fBlanked || !fWakeRestore || fPerfCopies != fWakeCopies || fShadow == NULL) {
		bool copied = fPerfCopies != fWakeCopies;
		fWakeRestore = false;
		IOLockUnlock(fLock);
		b2l_diag_record("B2L FB: display on, %s\n", copied ? "new frame shown" : "nothing to restore");
		return;
	}
	fWakeRestore = false;
	fBusy = true;
	IOLockUnlock(fLock);
	const uint64_t panelBytes = (uint64_t)fRowBytes * fHeight;
	bool restored = true;
	if (fScaled) {
		presentAll();
	} else {
		restored = b2l_blit((void *)fPixels, panelBytes, fWidth, fHeight, fRowBytes,
		    fShadow, panelBytes, fWidth, fHeight, fRowBytes, 0, 0, 0, 0, 0,
		    (int32_t)fWidth, (int32_t)fHeight) != 0;
	}
	__asm__ volatile("dsb sy":::"memory");
	pointAtPanel();
	IOLockLock(fLock);
	if (restored) fShadowValid = true;
	fBusy = false;
	IOLockWakeup(fLock, &fBusy, false);
	IOLockUnlock(fLock);
	b2l_diag_record("B2L FB: display on, no frame in 1 s, shadow %s\n", restored ? "restored" : "not restored");
}

/* S10 port: geometry for rendering renderWidth wide. The height keeps the
 * panel's aspect and is a whole number of points at 3x, unless the boot
 * argument b2l_fb_render_height names one: boot 17 at 1125x2376 (375x792
 * points, no real iPhone) got UIKit's red "rdar:45025538" fallback status
 * bar, so the loader asks for a real iPhone geometry instead. */
bool
AppleCLCD::scaledSetup(uint32_t renderWidth)
{
	uint32_t renderHeight = (uint32_t)(((uint64_t)fOutHeight * renderWidth + fOutWidth / 2) / fOutWidth);
	renderHeight += (3 - renderHeight % 3) % 3;
	uint32_t requestedHeight = 0;
	if (PE_parse_boot_argn("b2l_fb_render_height", &requestedHeight, sizeof(requestedHeight)) &&
	    requestedHeight >= 480) {
		renderHeight = requestedHeight;
	}
	if (renderHeight == 0 || renderHeight >= fOutHeight || fOutWidth > 65535 || fOutHeight > 65535) {
		return false;
	}
	uint16_t *xmap = (uint16_t *)IOMallocData(fOutWidth * sizeof(uint16_t));
	uint16_t *yfirst = (uint16_t *)IOMallocData(renderHeight * sizeof(uint16_t));
	uint8_t *ycount = (uint8_t *)IOMallocData(renderHeight);
	if (xmap == NULL || yfirst == NULL || ycount == NULL) {
		if (xmap) IOFreeData(xmap, fOutWidth * sizeof(uint16_t));
		if (yfirst) IOFreeData(yfirst, renderHeight * sizeof(uint16_t));
		if (ycount) IOFreeData(ycount, renderHeight);
		return false;
	}
	for (uint32_t x = 0; x < fOutWidth; x++) {
		xmap[x] = (uint16_t)((uint64_t)x * renderWidth / fOutWidth);
	}
	memset(ycount, 0, renderHeight);
	for (uint32_t y = 0; y < fOutHeight; y++) {
		uint32_t sy = (uint32_t)((uint64_t)y * renderHeight / fOutHeight);
		if (ycount[sy] == 0) yfirst[sy] = (uint16_t)y;
		ycount[sy]++;
	}
	uint32_t *expand = (uint32_t *)IOMallocData(fOutWidth * sizeof(uint32_t));
	if (expand == NULL) {
		IOFreeData(xmap, fOutWidth * sizeof(uint16_t));
		IOFreeData(yfirst, renderHeight * sizeof(uint16_t));
		IOFreeData(ycount, renderHeight);
		return false;
	}
	fExpand = expand;
	fXMap = xmap;
	fYFirst = yfirst;
	fYCount = ycount;
	fWidth = renderWidth;
	fHeight = renderHeight;
	fShadowStride = (renderWidth * 4 + 63) & ~63u;
	fDotPitch = (uint32_t)((uint64_t)B2L_FB_DOT_PITCH * renderWidth / fOutWidth);
	fScaled = true;
	return true;
}

/* Shadow row sy, columns [sx0, sx1), to the panel rows it covers. Panel spans
 * are widened to 64-byte boundaries like every other panel write. */
void
AppleCLCD::presentSpan(uint32_t sy, uint32_t sx0, uint32_t sx1)
{
	const uint32_t *row = (const uint32_t *)(fShadow + (size_t)sy * fShadowStride);
	uint32_t dx0 = (uint32_t)(((uint64_t)sx0 * fOutWidth + fWidth - 1) / fWidth);
	uint32_t dx1 = (uint32_t)(((uint64_t)sx1 * fOutWidth + fWidth - 1) / fWidth);
	dx0 &= ~15u;
	dx1 = (dx1 + 15) & ~15u;
	if (dx1 > fOutWidth) dx1 = fOutWidth;
	if (dx1 <= dx0) return;
	/* Scale the span once into cacheable memory, then 64-bit stores per panel
	 * row it covers (one or two). Boot 19: memcpy into the write-combined
	 * panel doubled the copy time (4.9 to 10.7 ms), so plain paired stores, as
	 * in boot 18, write it. dx0 is even (16-aligned). */
	for (uint32_t dx = dx0; dx < dx1; dx++) fExpand[dx] = row[fXMap[dx]];
	const uint64_t *pairs = (const uint64_t *)(fExpand + dx0);
	uint32_t count = (dx1 - dx0) / 2;
	for (uint32_t k = 0; k < fYCount[sy]; k++) {
		uintptr_t base = fPixels + (uintptr_t)(fYFirst[sy] + k) * fRowBytes;
		volatile uint64_t *out = (volatile uint64_t *)(base + (uintptr_t)dx0 * 4);
		for (uint32_t i = 0; i < count; i++) out[i] = pairs[i];
		if ((dx1 - dx0) & 1) ((volatile uint32_t *)base)[dx1 - 1] = fExpand[dx1 - 1];
	}
}

void
AppleCLCD::presentAll(void)
{
	for (uint32_t sy = 0; sy < fHeight; sy++) presentSpan(sy, 0, fWidth);
}

/* One layer into the shadow; every changed row span is presented scaled.
 * Returns 1 when the layer was shown. */
int
AppleCLCD::copyScaled(B2LSurface *s, const Layer *l, bool shadowValid, uint64_t *written,
    uint64_t *pixels, bool *covered)
{
	uintptr_t src = s->kernelAddress();
	if (!src || !s->memory || s->bytesPerElement != 4 || s->elementWidth != 1 || s->elementHeight != 1 ||
	    s->pixelFormat != B2L_FB_FORMAT_BGRA || fShadow == NULL) {
		return 0;
	}
	b2l_surface_cpu_access(s);      /* copied with the CPU: drop lines the GPU made stale */
	int32_t w = l->w, h = l->h;
	if (w <= 0 || h <= 0) { w = (int32_t)s->width; h = (int32_t)s->height; }
	const uint64_t shadowBytes = (uint64_t)fShadowStride * fHeight;
	struct b2l_blit_rect r;
	if (!b2l_blit_clip(shadowBytes, fWidth, fHeight, fShadowStride, s->memory->getLength(),
	    s->width, s->height, s->bytesPerRow, s->offset, l->sx, l->sy, l->dx, l->dy, w, h, &r)) {
		return 0;
	}
	uint32_t dy = (uint32_t)(r.dst / fShadowStride), dx = (uint32_t)((r.dst % fShadowStride) / 4);
	for (uint32_t y = 0; y < r.h; y++) {
		const uint32_t *in = (const uint32_t *)(src + r.src + (uint64_t)y * s->bytesPerRow);
		uint32_t *shadow = (uint32_t *)(fShadow + (uint64_t)(dy + y) * fShadowStride + (uint64_t)dx * 4);
		uint32_t first = 0, last = r.w;
		if (shadowValid) {
			/* Most rows of most frames are unchanged: one memcmp settles them. */
			if (memcmp(in, shadow, (size_t)r.w * 4) == 0) continue;
			while (first < r.w && in[first] == shadow[first]) first++;
			while (last > first && in[last - 1] == shadow[last - 1]) last--;
		}
		memcpy(shadow + first, in + first, (size_t)(last - first) * 4);
		presentSpan(dy + y, dx + first, dx + last);
		*written += (uint64_t)(last - first) * 4 * fYCount[dy + y];
	}
	*pixels += (uint64_t)r.w * r.h;
	*covered = r.w == fWidth && r.h == fHeight;
	return 1;
}

void
AppleCLCD::deconDumpMain(void *owner, wait_result_t result __unused)
{
	AppleCLCD *self = (AppleCLCD *)owner;

	IOSleep(45000);         /* after the GPU stage, before the CPU boost */
	self->deconDump();
	self->release();
	thread_terminate(current_thread());
}

/* See b2l_decon_dump.h. Nothing is written. */
void
AppleCLCD::deconDump(void)
{
	volatile uint32_t *decon = fDecon, *dma = fDma;

	if (decon == NULL || dma == NULL) {
		b2l_diag_record("B2L DECON: not mapped\n");
		return;
	}
	b2l_diag_record("B2L DECON: reading global\n");
	IOSleep(1500);
	b2l_diag_record("B2L DECON: global=%08x shadow_req=%08x trig=%08x path0=%08x path2=%08x panel_pa=%llx\n",
	    decon[0x0 / 4], decon[0x60 / 4], decon[0x70 / 4], decon[0x214 / 4], decon[0x230 / 4], (uint64_t)fPhys);
	IOSleep(1500);
	for (unsigned w = 0; w < B2L_DECON_WINDOWS; w++) {
		unsigned at = (0x1000 + w * 0x30) / 4;
		b2l_diag_record("B2L DECON: win%u control=%08x %08x start=%08x end=%08x\n", w, decon[at], decon[at + 1],
		    decon[at + 2], decon[at + 3]);
	}
	IOSleep(1500);
	for (unsigned c = 0; c < B2L_DPU_DMA_CHANNELS; c++) {
		unsigned at = (0x1000 + c * 0x1000) / 4;
		b2l_diag_record("B2L DECON: dma%u enable=%08x in_con=%08x src=%08x offset=%08x img=%08x base=%08x\n", c,
		    dma[at], dma[at + 0x8 / 4], dma[at + 0x10 / 4], dma[at + 0x14 / 4], dma[at + 0x18 / 4], dma[at + 0x40 / 4]);
	}
	b2l_diag_record("B2L DECON: dump done\n");
}

/*
 * Point DMA channel 0 and window 5 at a frame. SRC_SIZE is the whole frame in
 * pixels, IMG_SIZE the part shown, both height in the high half; the window's
 * start and end are panel coordinates. SHADOW_REG_UPDATE_REQ for window 5 makes
 * the hardware take all of it at the next frame trigger, as Samsung's driver does.
 */
void
AppleCLCD::programChannel(uint32_t base, uint32_t stride_px, uint32_t w, uint32_t h, uint32_t top)
{
	volatile uint32_t *dma = fDma + 0x1000 / 4, *win = fDecon + 0x1000 / 4 + 5 * 0x30 / 4;

	dma[0x14 / 4] = 0;
	dma[0x10 / 4] = (h << 16) | stride_px;
	dma[0x18 / 4] = (h << 16) | w;
	dma[0x40 / 4] = base;
	win[0x8 / 4] = top << 16;
	win[0xc / 4] = ((top + h - 1) << 16) | (w - 1);
	__asm__ volatile("dsb sy":::"memory");
	fDecon[0x60 / 4] = 1u << 5;
	__asm__ volatile("dsb sy":::"memory");
}

void
AppleCLCD::pointAtPanel(void)
{
	IOLockLock(fRingLock);
	if (fFlip.on && !b2l_flip_shows(&fFlip, 0)) {
		ringAsk((unsigned)b2l_flip_now(&fFlip, 0, ringTaken()));
	} else {
		stillTouch();           /* what the CPU is about to draw there has to be seen */
	}
	IOLockUnlock(fRingLock);
	if (!fFlipped) {
		return;
	}
	programChannel((uint32_t)fPhys, fRowBytes / 4, fOutWidth, fOutHeight + fTopInset, 0);
	fFlipped = false;
	fShadowValid = false;   /* the panel memory is stale: the next copy fills it */
	fPerfFallbacks++;
}

static unsigned gB2LFlipWanted = B2L_FLIP_QUEUE;       /* b2l_fb_flip, then the console's `flip` */

static const char *
b2l_flip_name(const struct b2l_flip *f)
{
	return !f->on ? "a picture is drawn where it is read" : f->queue ? "a picture is shown whole, one that comes early queues" :
	    "a picture is shown whole, the newest one";
}

/*
 * Rounds 139 and 140: three more buffers for the panel, drawn into by the GPU alone. Contiguous and under 4 GB, as the base
 * register wants them; the CPU's lines are dropped once here and no CPU touches the pixels again. Nothing is started
 * unless the controller reads the boot loader's buffer at its physical address, laid out as it was handed over.
 * b2l_fb_flip: 0 one buffer, as before; 1 the newest picture; 2, without it, the queue. The console's `flip` changes it.
 */

void
AppleCLCD::ringStart(void)
{
	unsigned want = B2L_FLIP_QUEUE, buffers = 1;
	const uint32_t bytes = fRowBytes * fOutHeight, whole = fOutHeight << 16 | fRowBytes / 4;
	const char *why = NULL;

	b2l_flip_start(&fFlip, 1, B2L_FLIP_ONE);
	fRingCall = thread_call_allocate_with_priority(&AppleCLCD::ringWorker, this, THREAD_CALL_PRIORITY_KERNEL_HIGH);
	fRing[0] = fSurface;
	fRingBase[0] = (uint32_t)fPhys;
	int still = 1;
	PE_parse_boot_argn("b2l_still", &still, sizeof(still));
	fStillCall = thread_call_allocate(&AppleCLCD::stillWorker, this);
	fStillWanted = still == 1 && fHoldFrames && fStillCall != NULL;
	int colours = 1;
	PE_parse_boot_argn("b2l_colours", &colours, sizeof(colours));
	fColoursOff = colours == 0;
	PE_parse_boot_argn("b2l_fb_flip", &want, sizeof(want));
	if (want >= B2L_FLIP_MODES) {
		want = B2L_FLIP_QUEUE;
	}
	if (!fGpuPresent || fDecon == NULL || fDma == NULL) {
		why = "the GPU does not draw the panel's pictures";
	} else if (fScanWanted || fScanout) {
		why = "b2l_fb_scan or b2l_scanout";
	} else if (fPhys + bytes > 0x100000000ull || fDma[B2L_DMA0_BASE / 4] != (uint32_t)fPhys ||
	    fDma[B2L_DMA0_SRC_SIZE / 4] != whole || fDma[B2L_DMA0_SRC_OFFSET / 4] != 0 || fDecon[B2L_DECON_UPDATE / 4] != 0) {
		why = "the controller is not as expected";
	}
	for (unsigned i = 1; i < B2L_FLIP_BUFFERS && why == NULL; i++) {
		IOBufferMemoryDescriptor *memory = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
		    kIODirectionInOut | kIOMemoryPhysicallyContiguous, round_page(bytes), 0xfffff000ull);
		IOByteCount length = 0;
		const uint64_t pa = memory != NULL ? memory->getPhysicalSegment(0, &length, kIOMemoryMapperNone) : 0;
		if (pa == 0 || length < bytes || pa + bytes > 0x100000000ull || (pa & 63)) {
			why = "no contiguous memory";
			OSSafeReleaseNULL(memory);
			break;
		}
		bzero(memory->getBytesNoCopy(), round_page(bytes));
		flush_dcache64((addr64_t)memory->getBytesNoCopy(), (unsigned)round_page(bytes), FALSE);
		fRing[i] = b2l_surface_create_physical(pa, fOutWidth, fOutHeight, fRowBytes, B2L_FB_FORMAT_BGRA);
		fRingBase[i] = (uint32_t)pa;    /* the memory is never given back: the panel reads it */
		if (fRing[i] == NULL) {
			why = "no surface";
			break;
		}
		buffers++;
	}
	if (buffers < 3) {
		want = B2L_FLIP_ONE;
	}
	__atomic_store_n(&gB2LFlipWanted, want, __ATOMIC_RELAXED);
	b2l_flip_start(&fFlip, buffers, want);
	b2l_diag_record("B2L FB: %u buffer%s for the panel%s%s%s (b2l_fb_flip): %s\n", buffers, buffers == 1 ? "" : "s",
	    why == NULL ? "" : " (", why == NULL ? "" : why, why == NULL ? "" : ")", b2l_flip_name(&fFlip));
}

bool
AppleCLCD::ringTaken(void)
{
	return fDecon[B2L_DECON_UPDATE / 4] == 0;
}

/* The controller is asked for a buffer: one register, so a refresh in between takes the old address or the new one,
 * never half of each. fRingLock is held. */
void
AppleCLCD::ringAsk(unsigned buffer)
{
	if (ringTaken() || fFlipBeside) {
		const uint64_t before = fFlipAsked;
		fFlipBeside = false;
		fFlipAsked = mach_absolute_time();      /* else: since the first of those that still wait */
		/* round 151 (b2l_pace.h): how many refreshes showed the picture before this one */
		const uint32_t frames = fDecon[B2L_DECON_FRAMES / 4];
		uint64_t since = 0;
		absolutetime_to_nanoseconds(fFlipAsked - before, &since);
		b2l_pace_shown(&fSeen, frames - fSeenFrame, since);
		fSeenFrame = frames;
	}
	const bool told = __atomic_load_n(&fToldOn, __ATOMIC_ACQUIRE);
	if (told) {
		toldBefore(buffer);
	}
	fDma[B2L_DMA0_BASE / 4] = fRingBase[buffer];
	__asm__ volatile("dsb sy":::"memory");
	fDecon[B2L_DECON_UPDATE / 4] = B2L_DECON_UPDATE_ALL;
	__asm__ volatile("dsb sy":::"memory");
	if (told) {
		toldAfter();
	}
	stillTouch();           /* after the request: the first refresh let through finds it */
}

/* The controller has something else to take at its next refresh, no picture (the colours). Its register then reads as if a picture
 * still waited, so the one that was there until now is counted first. fRingLock is held. (Build 160, boot 184: while True Tone faded in
 * at the start, a request a refresh, eight pictures in a row looked as if they were never taken, and the driver went back to one buffer
 * for the rest of that start: drawn into while the panel reads it.) */
void
AppleCLCD::ringBeside(void)
{
	if (ringTaken()) {
		b2l_flip_settle(&fFlip, true);
		fFlipBeside = true;
	}
	__asm__ volatile("dsb sy":::"memory");
	fDecon[B2L_DECON_UPDATE / 4] = B2L_DECON_UPDATE_ALL;
	__asm__ volatile("dsb sy":::"memory");
	stillTouch();
}

/* Where the next picture goes. The frames of a panel that is asleep or gets commands are held: a request then waits
 * for as long as that lasts, and is not late. */
B2LSurface *
AppleCLCD::ringTarget(unsigned *buffer)
{
	bool stuck = false, changed = false;
	uint32_t update = 0;

	IOLockLock(fRingLock);
	const unsigned want = __atomic_load_n(&gB2LFlipWanted, __ATOMIC_RELAXED);
	if (fFlip.on) {
		uint64_t late = 0;
		clock_interval_to_absolutetime_interval(34, NSEC_PER_MSEC, &late);
		const bool held = fPanelAsleep || (fDecon[B2L_DECON_TRIG_CONTROL / 4] & B2L_DECON_TRIG_MASK);
		if (!b2l_flip_look(&fFlip, ringTaken(), !held && mach_absolute_time() - fFlipAsked > late)) {
			update = fDecon[B2L_DECON_UPDATE / 4];
			ringAsk((unsigned)b2l_flip_now(&fFlip, 0, false));
			__atomic_store_n(&gB2LFlipWanted, (unsigned)B2L_FLIP_ONE, __ATOMIC_RELAXED);
			b2l_flip_start(&fFlip, 1, B2L_FLIP_ONE);        /* and `flip` does not bring it back */
			stuck = true;
		} else if (want == B2L_FLIP_ONE && fFlip.waiting < 0 && fFlip.next < 0 && fFlip.shown == 0) {
			b2l_flip_start(&fFlip, fFlip.buffers, B2L_FLIP_ONE);
			changed = true;
		} else if (fFlip.queue != (want == B2L_FLIP_QUEUE && fFlip.buffers >= 4)) {
			fFlip.queue = !fFlip.queue;
			changed = want != B2L_FLIP_ONE;
		}
	} else if (want != B2L_FLIP_ONE && fFlip.buffers >= 3) {
		b2l_flip_start(&fFlip, fFlip.buffers, want);    /* the controller reads buffer 0 */
		changed = true;
	}
	*buffer = b2l_flip_free(&fFlip);
	/* on the way back to one buffer: the boot loader's, as soon as nothing shows it any more */
	if (fFlip.on && want == B2L_FLIP_ONE && !b2l_flip_shows(&fFlip, 0) && fFlip.shown != 0 && fFlip.waiting != 0) {
		*buffer = 0;
	}
	B2LSurface *surface = fRing[*buffer];
	IOLockUnlock(fRingLock);
	if (stuck) {
		b2l_diag_record("B2L FB: the controller does not take the pictures asked for (update %08x irq %08x base %08x): "
		    "one buffer from now on\n", update, fDma[B2L_DMA0_IRQ / 4], fDma[B2L_DMA0_BASE / 4]);
	} else if (changed) {
		b2l_diag_record("B2L FB: from now on %s\n", b2l_flip_name(&fFlip));
	}
	return surface;
}

/* The picture in this buffer is ready: shown from the next refresh on, or after the one that waits for it. */
void
AppleCLCD::ringShow(unsigned buffer)
{
	IOLockLock(fRingLock);
	const int ask = b2l_flip_ready(&fFlip, buffer, ringTaken());
	if (ask >= 0) {
		ringAsk((unsigned)ask);
	}
	if (fFlip.next >= 0) {
		ringPumpLater();
	}
	const uint64_t shows = fFlip.shows;
	IOLockUnlock(fRingLock);
	if (shows > 4 || fPanelAsleep) {
		return;
	}
	/* the first ones: watched until they are taken */
	unsigned us = 0;
	while (!ringTaken() && us < 50000) {
		IODelay(100);
		us += 100;
	}
	b2l_diag_record("B2L FB: picture %llu, buffer %u at %08x: %s after %u us, irq %08x, refresh %u\n", shows, buffer,
	    fRingBase[buffer], ringTaken() ? "taken" : "NOT taken", us, fDma[B2L_DMA0_IRQ / 4], fDecon[B2L_DECON_FRAMES / 4]);
}

/*
 * The next look at whether the controller took the last request: a millisecond from now, or just before the next
 * refresh when the last one's time is known. Only while a picture queues. fRingLock is held.
 */
void
AppleCLCD::ringPumpLater(void)
{
	uint64_t step = 0, period = 0;

	clock_interval_to_absolutetime_interval(1000, NSEC_PER_USEC, &step);
	clock_interval_to_absolutetime_interval(15200, NSEC_PER_USEC, &period);
	uint64_t deadline = mach_absolute_time() + step;
	if (fRefreshSeen + period > deadline) {
		deadline = fRefreshSeen + period;
	}
	thread_call_enter_delayed_with_leeway(fRingCall, NULL, deadline, 0, THREAD_CALL_DELAY_SYS_CRITICAL | THREAD_CALL_DELAY_LEEWAY);
}

void
AppleCLCD::ringPump(void)
{
	uint64_t longest = 0, close = 0;

	clock_interval_to_absolutetime_interval(40, NSEC_PER_MSEC, &longest);
	clock_interval_to_absolutetime_interval(2, NSEC_PER_MSEC, &close);
	IOLockLock(fRingLock);
	const bool taken = ringTaken();
	const uint64_t now = mach_absolute_time();
	if (!taken) {
		fRingLooked = now;
	} else if (now - fRingLooked < close) {
		fRefreshSeen = now;     /* between that look and this one */
	}
	if (fFlip.on) {
		const int ask = b2l_flip_pump(&fFlip, taken, now - fFlipAsked > longest);
		if (ask >= 0) {
			ringAsk((unsigned)ask);
			fRingLooked = now;
		}
		if (fFlip.next >= 0) {
			ringPumpLater();
		}
	}
	IOLockUnlock(fRingLock);
}

void
AppleCLCD::ringWorker(thread_call_param_t owner, thread_call_param_t unused __unused)
{
	((AppleCLCD *)owner)->ringPump();
}

/*
 * Round 166 (b2l_told.h): iOS is told when each picture came to the panel.
 *
 * A try the first time a build does it, as with the thread that draws the picture: the display server that hears of its
 * pictures goes ways it never went here. If it ends before B2L_TOLD_TRIAL of them, the next one is told there is nothing
 * to hear, as every one was until now; if the phone ends twice, so is every one of this build. b2l_fb_told=0: the same.
 */
#define B2L_TOLD_MARK_PATH      "/usr/local/lib/.b2l-fb-told"
#define B2L_TOLD_TRIAL          1000u
#define B2L_TOLD_SPIN_US        60u
enum { B2L_TOLD_UNASKED, B2L_TOLD_ASKING, B2L_TOLD_NO, B2L_TOLD_TRYING, B2L_TOLD_PROVEN };

void
AppleCLCD::toldStart(void)
{
	b2l_told_start(&fTold);
	/* 59.90 refreshes a second (docs/frame-time.md) */
	clock_interval_to_absolutetime_interval(16694, NSEC_PER_USEC, &fToldClock.refresh);
	clock_interval_to_absolutetime_interval(200, NSEC_PER_USEC, &fToldClock.slack);
	clock_interval_to_absolutetime_interval(100, NSEC_PER_MSEC, &fToldClock.spell);
	fToldLock = IOSimpleLockAlloc();
	fToldCall = thread_call_allocate_with_priority(&AppleCLCD::toldWorker, this, THREAD_CALL_PRIORITY_KERNEL_HIGH);
}

/* A thread of its own, for the mark on the disk; it stays until the try is over. */
void
AppleCLCD::toldDecide(void *owner, wait_result_t result __unused)
{
	AppleCLCD *self = (AppleCLCD *)owner;
	const char *why = NULL;
	bool proven = false;
	int wanted = 1;

	PE_parse_boot_argn("b2l_fb_told", &wanted, sizeof(wanted));
	if (!wanted) {
		why = "b2l_fb_told=0";
	} else if (!self->fFlip.on || self->fToldLock == NULL || self->fToldCall == NULL) {
		why = "one buffer";
	} else if (!(proven = b2l_try_done(B2L_TOLD_MARK_PATH)) && !b2l_try_begin(B2L_TOLD_MARK_PATH)) {
		why = "TWO TRIES NEVER ENDED (" B2L_TOLD_MARK_PATH "), or no mark can be written";
	} else {
		self->fDecon[B2L_DECON_INT_PENDING / 4] = B2L_DECON_INT_START;
		if (b2l_spi_attach(B2L_DECON_START_INTID, &AppleCLCD::toldInterrupt, self) != KERN_SUCCESS) {
			why = "no interrupt";
			b2l_try_end(B2L_TOLD_MARK_PATH);
		}
	}
	b2l_diag_record("B2L FB TOLD: %s%s\n", why == NULL ? "iOS hears when its pictures come to the panel" : "off: ",
	    why != NULL ? why : proven ? "" : " (a try)");
	__atomic_store_n(&self->fToldAnswer, why != NULL ? B2L_TOLD_NO : proven ? B2L_TOLD_PROVEN : B2L_TOLD_TRYING, __ATOMIC_RELEASE);
	while (__atomic_load_n(&self->fToldAnswer, __ATOMIC_ACQUIRE) == B2L_TOLD_TRYING) {
		if (__atomic_load_n(&self->fToldCount, __ATOMIC_RELAXED) >= B2L_TOLD_TRIAL) {
			b2l_try_end(B2L_TOLD_MARK_PATH);
			__atomic_store_n(&self->fToldAnswer, B2L_TOLD_PROVEN, __ATOMIC_RELEASE);
			b2l_diag_record("B2L FB TOLD: the try is over\n");
			break;
		}
		IOSleep(2000);
	}
	thread_terminate(current_thread());
}

/* Is there anything to tell of a picture? A client's question; no lock held. */
bool
AppleCLCD::toldAsk(void)
{
	uint32_t was = B2L_TOLD_UNASKED;

	if (__atomic_compare_exchange_n(&fToldAnswer, &was, B2L_TOLD_ASKING, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
		thread_t thread;
		if (kernel_thread_start(&AppleCLCD::toldDecide, this, &thread) == KERN_SUCCESS) {
			thread_deallocate(thread);
		} else {
			__atomic_store_n(&fToldAnswer, B2L_TOLD_NO, __ATOMIC_RELEASE);
		}
	}
	while ((was = __atomic_load_n(&fToldAnswer, __ATOMIC_ACQUIRE)) == B2L_TOLD_ASKING) {
		IOSleep(2);
	}
	return was == B2L_TOLD_TRYING || was == B2L_TOLD_PROVEN;
}

/* fLock held, after a client said what it wants to hear, or went. */
void
AppleCLCD::toldListen(void)
{
	bool on = false;

	for (unsigned int i = 0; i < fClients->getCount(); i++) {
		IOMobileFramebufferUserClient *client = (IOMobileFramebufferUserClient *)fClients->getObject(i);
		on |= client->fToldMask != 0 && client->wants(B2L_FB_NOTIFY_FRAME_INFO);
	}
	__atomic_store_n(&fToldOn, on, __ATOMIC_RELEASE);
}

/* Around the request for `buffer`, so that a refresh that begins meanwhile is not taken for the one that took it: what
 * began before is cleared first, and what comes is heard once the request is made. */
void
AppleCLCD::toldBefore(unsigned buffer)
{
	const IOInterruptState state = IOSimpleLockLockDisableInterrupt(fToldLock);
	fToldState = state;
	fToldMore = b2l_told_ask(&fTold, buffer, ringTaken(), mach_absolute_time(), &fToldClock);
	fDecon[B2L_DECON_INT_PENDING / 4] = B2L_DECON_INT_START;
}

void
AppleCLCD::toldAfter(void)
{
	const IOInterruptState state = fToldState;
	const bool more = fToldMore;
	fDecon[B2L_DECON_INT_ENABLE / 4] = fDecon[B2L_DECON_INT_ENABLE / 4] | B2L_DECON_INT_START | B2L_DECON_INT_ALL;
	IOSimpleLockUnlockEnableInterrupt(fToldLock, state);
	if (more) {
		thread_call_enter(fToldCall);
	}
}

/* A picture no refresh was watched for. */
void
AppleCLCD::toldNow(const Job *job)
{
	if (job->count == 0 || !__atomic_load_n(&fToldOn, __ATOMIC_ACQUIRE)) {
		return;
	}
	const IOInterruptState state = IOSimpleLockLockDisableInterrupt(fToldLock);
	const bool tell = b2l_told_now(&fTold, job->told, mach_absolute_time(), &fToldClock);
	IOSimpleLockUnlockEnableInterrupt(fToldLock, state);
	if (tell) {
		thread_call_enter(fToldCall);
	}
}

/* Interrupt context: a refresh has begun. */
int
AppleCLCD::toldInterrupt(void *owner, unsigned intid __unused)
{
	AppleCLCD *self = (AppleCLCD *)owner;
	const uint64_t now = mach_absolute_time();
	bool tell = false;

	IOSimpleLockLock(self->fToldLock);
	const uint32_t began = self->fDecon[B2L_DECON_INT_PENDING / 4] & B2L_DECON_INT_START;
	if (began) {
		self->fDecon[B2L_DECON_INT_PENDING / 4] = B2L_DECON_INT_START;
		if (self->fTold.asked >= 0) {
			/* it is being taken: the register may be a moment behind. (Only a refresh that began in the instant between
			 * toldBefore()'s clearing and the request has not taken it; then the next one does.) */
			for (unsigned us = 0; !self->ringTaken() && us < B2L_TOLD_SPIN_US; us++) {
				IODelay(1);
			}
			tell = b2l_told_refresh(&self->fTold, now, self->ringTaken(), &self->fToldClock);
		}
	}
	if (self->fTold.asked < 0) {
		self->fDecon[B2L_DECON_INT_ENABLE / 4] = self->fDecon[B2L_DECON_INT_ENABLE / 4] & ~B2L_DECON_INT_START;
	}
	IOSimpleLockUnlock(self->fToldLock);
	if (tell) {
		thread_call_enter(self->fToldCall);
	}
	return began != 0;
}

void
AppleCLCD::toldTell(void)
{
	struct b2l_told_one one;

	for (;;) {
		const uint64_t ahead = mach_continuous_time() - mach_absolute_time();
		IOInterruptState state = IOSimpleLockLockDisableInterrupt(fToldLock);
		const bool any = b2l_told_take(&fTold, &one);
		if (any) {
			b2l_told_count(&fTold, &one, ahead, &fToldClock);
		}
		const struct b2l_told t = fTold;
		IOSimpleLockUnlockEnableInterrupt(fToldLock, state);
		if (!any) {
			return;
		}
		IOLockLock(fLock);
		for (unsigned int i = 0; i < fClients->getCount(); i++) {
			IOMobileFramebufferUserClient *client = (IOMobileFramebufferUserClient *)fClients->getObject(i);
			if (client->fToldMask != 0) {
				uint64_t values[B2L_TOLD_VALUES];
				const uint32_t n = b2l_told_pack(values, &one, ahead, client->fToldMask);
				client->notify(B2L_FB_NOTIFY_FRAME_INFO, values, n);
			}
		}
		IOLockUnlock(fLock);
		const uint32_t told = __atomic_add_fetch(&fToldCount, 1, __ATOMIC_RELAXED);
		if (told == 100 || told % 3600 == 0) {
			b2l_diag_record("B2L FB TOLD: %u pictures so far: %llu at the refresh iOS had asked for, %llu one after it, %llu "
			    "later; %llu interrupts came late, %llu pictures had no room\n", told, t.due, t.one, t.more, t.late, t.lost);
		}
	}
}

void
AppleCLCD::toldWorker(thread_call_param_t owner, thread_call_param_t unused __unused)
{
	((AppleCLCD *)owner)->toldTell();
}

/* Rounds 139 and 140 (b2l_flip.h): pictures ready, those never seen because newer ones took their place, those that
 * queued behind another, the panel's refreshes, and (round 151) while something moved the pictures it was asked to show, the
 * refreshes that showed one again and the tenths of a picture a second that makes, all since the last line; false when the panel has one buffer. */
extern "C" bool
b2l_fb_flip_snapshot(uint64_t out[7])
{
	static uint64_t before[6];
	AppleCLCD *fb = gB2LCLCD;
	if (fb == NULL || !fb->fFlip.on || fb->fDecon == NULL) {
		return false;
	}
	const uint64_t now[6] = { __atomic_load_n(&fb->fFlip.shows, __ATOMIC_RELAXED),
		__atomic_load_n(&fb->fFlip.unseen, __ATOMIC_RELAXED), __atomic_load_n(&fb->fFlip.queued, __ATOMIC_RELAXED),
		fb->fDecon[B2L_DECON_FRAMES / 4], __atomic_load_n(&fb->fSeen.fresh, __ATOMIC_RELAXED),
		__atomic_load_n(&fb->fSeen.again, __ATOMIC_RELAXED) };
	out[4] = now[4] - before[4];
	out[5] = now[5] - before[5];
	out[6] = b2l_pace_seen10(out[4], out[5]);
	for (unsigned i = 0; i < 3; i++) {
		out[i] = now[i] >= before[i] ? now[i] - before[i] : now[i];     /* `flip` starts them from nothing */
	}
	out[3] = (uint32_t)(now[3] - before[3]);
	memcpy(before, now, sizeof(before));
	return true;
}

/* The console's `flip`: 0 one buffer, 1 the newest picture, 2 the queue, from the next picture on; -1 asks. */
extern "C" const char *
b2l_fb_flip_set(int mode)
{
	AppleCLCD *fb = gB2LCLCD;
	if (fb == NULL || fb->fFlip.buffers < 3) {
		return "one buffer only";
	}
	if (mode >= 0 && mode < B2L_FLIP_MODES) {
		__atomic_store_n(&gB2LFlipWanted, (unsigned)mode, __ATOMIC_RELAXED);
	}
	static const char *const names[B2L_FLIP_MODES] = { "one buffer", "the newest picture", "the queue" };
	return names[__atomic_load_n(&gB2LFlipWanted, __ATOMIC_RELAXED)];
}

/* Round 158: what iOS shows, in its own pixels, for the USB console (bsd/dev/b2l_usb_remote.h). */
extern "C" void
b2l_fb_shown_size(uint32_t *width, uint32_t *height)
{
	AppleCLCD *fb = gB2LCLCD;
	*width = fb != NULL ? fb->fWidth : 0;
	*height = fb != NULL ? fb->fHeight : 0;
}

/*
 * The last picture, R G B, one pixel for a square of `by`: the surface the GPU last put on the panel, or the shadow when
 * the CPU did. 0; 1 when it was drawn into meanwhile, and may be of two pictures; ENXIO with the display off; ENODATA with
 * no picture; EINVAL when it does not fit. The surface is held, so nothing waits for this; only reads.
 */
extern "C" int
b2l_fb_grab(unsigned by, uint8_t *out, uint32_t room)
{
	AppleCLCD *fb = gB2LCLCD;
	if (fb == NULL || fb->fLock == NULL) {
		return ENODATA;
	}
	const uint32_t w = fb->fWidth, h = fb->fHeight;
	if (by == 0 || by > 8 || (uint64_t)(w / by) * (h / by) * 3 > room) {
		return EINVAL;
	}
	IOLockLock(fb->fLock);
	if (fb->fBlanked) {
		const bool time = fb->fAonShown;        /* round 167: what the panel has then, nearest pixel, all of it grey */
		IOLockUnlock(fb->fLock);
		if (!time) {
			return ENXIO;
		}
		for (uint32_t y = 0; y < h / by; y++) {
			const volatile uint32_t *row = (const volatile uint32_t *)(fb->fPixels +
			    (uintptr_t)((uint64_t)y * by * fb->fOutHeight / h) * fb->fRowBytes);
			for (uint32_t x = 0; x < w / by; x++, out += 3) {
				out[0] = out[1] = out[2] = (uint8_t)row[(uint64_t)x * by * fb->fOutWidth / w];
			}
		}
		return 0;
	}
	B2LSurface *s = fb->fLastGpuFrame != 0 && fb->fLastGpuFrame == fb->fGpuFrames ? fb->fLastSource : NULL;
	const uint8_t *shadow = s == NULL && fb->fShadowValid ? fb->fShadow : NULL;
	const uint32_t seed = fb->fLastSeed;
	if (s != NULL) {
		s->retain();
	}
	IOLockUnlock(fb->fLock);
	if (s == NULL) {
		if (shadow == NULL) {
			return ENODATA;
		}
		b2l_shrink(shadow, fb->fShadowStride, w, h, by, out);   /* made once, never given back */
		return 1;
	}
	int answer = ENODATA;
	const uintptr_t at = s->kernelAddress();
	if (at != 0 && s->memory != NULL && s->width == w && s->height == h && s->bytesPerElement == 4 &&
	    s->pixelFormat == B2L_FB_FORMAT_BGRA && s->bytesPerRow >= w * 4 &&
	    s->offset + (uint64_t)s->bytesPerRow * h <= s->memory->getLength()) {
		b2l_surface_cpu_access(s);      /* drop lines the GPU made stale */
		b2l_shrink((const uint8_t *)at + s->offset, s->bytesPerRow, w, h, by, out);
		answer = b2l_surface_current_seed(s) == seed ? 0 : 1;
	}
	s->release();
	return answer;
}

/* The end of a panic that stays on the screen (arm64/b2l_early.c): its text is in the boot loader's buffer. No lock. */
extern "C" void
b2l_fb_panic_show(void)
{
	AppleCLCD *fb = gB2LCLCD;
	if (fb != NULL && fb->fFlip.on) {
		fb->fDma[B2L_DMA0_BASE / 4] = fb->fRingBase[0];
		__asm__ volatile("dsb sy":::"memory");
		fb->fDecon[B2L_DECON_UPDATE / 4] = B2L_DECON_UPDATE_ALL;
		if (fb->fStill) {
			fb->fDecon[B2L_DECON_TRIG_CONTROL / 4] &= ~B2L_DECON_TRIG_MASK;
		}
	}
}

/*
 * Show a surface without copying it. It must be the whole panel area in BGRA
 * with 4-byte pixels, in contiguous memory under 4 GB (the base register is 32
 * bits). Its cache lines are cleaned first: the CPU drew into cached memory and
 * the controller reads DRAM. The surface stays referenced until two flips later.
 */
bool
AppleCLCD::flipTo(B2LSurface *s, const Layer *l)
{
	if (!fScanout || s->memory == NULL || s->pixelFormat != B2L_FB_FORMAT_BGRA || s->bytesPerElement != 4 ||
	    s->elementWidth != 1 || s->elementHeight != 1 || l->dx != 0 || l->dy != 0 || l->sx != 0 || l->sy != 0 ||
	    (l->w > 0 && l->w != (int32_t)fWidth) || (l->h > 0 && l->h != (int32_t)fHeight) ||
	    s->width != fWidth || s->height != fHeight || (s->bytesPerRow & 3) || s->bytesPerRow / 4 > 0xffff ||
	    s->kernelAddress() == 0) {
		return false;
	}
	IOByteCount length = 0;
	uint64_t bytes = (uint64_t)s->bytesPerRow * s->height;
	addr64_t pa = s->memory->getPhysicalSegment(s->offset, &length, kIOMemoryMapperNone);
	if (pa == 0 || length < bytes || pa + bytes > 0x100000000ull || (pa & 63)) {
		return false;
	}
	uint64_t start = mach_absolute_time();
	flush_dcache64((addr64_t)s->kernelAddress() + s->offset, (unsigned)bytes, FALSE);
	uint64_t cleaned = mach_absolute_time();
	programChannel((uint32_t)pa, s->bytesPerRow / 4, s->width, s->height, fTopInset);
	fFlipped = true;
	s->retain();
	if (fShown[1] != NULL) {
		fShown[1]->release();
	}
	fShown[1] = fShown[0];
	fShown[0] = s;
	fPerfFlips++;
	fPerfCleanTicks += cleaned - start;
	fPerfFlipTicks += mach_absolute_time() - start;
	return true;
}

/* Copy the queued layers into the panel, then release them and go idle. */
void
AppleCLCD::runCopy(void)
{
	Job job;
	IOLockLock(fLock);
	job = fJob;
	fJob.count = 0;
	bool shadowValid = fShadowValid;
	bool blanked = fBlanked;
	IOLockUnlock(fLock);

	if (job.chain != 0) {
		aheadWait(&job);
	}
	if (blanked) {
		if (job.chain != 0) b2l_mali_picture_due(job.chain, false);     /* the GPU has nothing more to do for it */
		/* S10 port, display off: keep the shadow current, leave the panel black. */
		const uint64_t shadowBytes = (uint64_t)fShadowStride * fHeight;
		bool full = false;
		for (uint32_t i = 0; i < job.count; i++) {
			Layer *l = &job.layer[i];
			B2LSurface *s = l->s;
			uintptr_t src = s->kernelAddress();
			if (fShadow != NULL && src && s->memory && s->bytesPerElement == 4 && s->elementWidth == 1 &&
			    s->elementHeight == 1 && s->pixelFormat == B2L_FB_FORMAT_BGRA) {
				b2l_surface_cpu_access(s);      /* copied with the CPU */
				int32_t w = l->w, h = l->h;
				if (w <= 0 || h <= 0) { w = (int32_t)s->width; h = (int32_t)s->height; }
				struct b2l_blit_rect r;
				if (b2l_blit_clip(shadowBytes, fWidth, fHeight, fShadowStride, s->memory->getLength(),
				    s->width, s->height, s->bytesPerRow, s->offset, l->sx, l->sy, l->dx, l->dy, w, h, &r) &&
				    b2l_blit(fShadow, shadowBytes, fWidth, fHeight, fShadowStride,
				    (const void *)src, s->memory->getLength(), s->width, s->height, s->bytesPerRow, s->offset,
				    l->sx, l->sy, l->dx, l->dy, w, h) &&
				    r.w == fWidth && r.h == fHeight) {
					full = true;
				}
			}
			s->release();
		}
		toldNow(&job);
		IOLockLock(fLock);
		if (full) fShadowValid = true;
		fBusy = false;
		IOLockWakeup(fLock, &fBusy, false);
		IOLockUnlock(fLock);
		return;
	}

	/* Stop console drawing before the first copy, so nothing can draw on
	 * the panel between the copy and the shadow becoming valid. */
	if (job.count && !fConsolePaused) {
		b2l_early_gui_present();
		fConsolePaused = true;
		/* Clear boot-console text from the camera band once; whole rows,
		 * so every write is 64-byte aligned like all other panel writes. */
		for (uint32_t y = 0; y < fTopInset; y++) {
			volatile uint64_t *row = (volatile uint64_t *)(fPanelPixels + (uintptr_t)y * fRowBytes);
			for (uint32_t x = 0; x < fRowBytes / 8; x++) row[x] = 0xff000000ff000000ull;
		}
		IOLog("B2L FB: first IOSurface frame copied to physical scanout\n");
	}
	if (fScaled && fGpuPresent && job.count == 1) {
		Layer *l = &job.layer[0];
		B2LSurface *s = l->s;
		int32_t w = l->w, h = l->h;
		if (w <= 0 || h <= 0) { w = (int32_t)s->width; h = (int32_t)s->height; }
		if (l->sx == 0 && l->sy == 0 && l->dx == 0 && l->dy == 0 && (uint32_t)w == fWidth && (uint32_t)h == fHeight &&
		    s->width == fWidth && s->height == fHeight && s->pixelFormat == B2L_FB_FORMAT_BGRA && fSurface != NULL) {
			unsigned buffer = 0;
			B2LSurface *panel = ringTarget(&buffer);
			uint64_t gpuStart = mach_absolute_time(), gpuNS = 0;
			const bool there = b2l_mali_present_scaled(s->id, panel->id, fOutWidth, fOutHeight, &gpuNS);
			if (job.chain != 0) b2l_mali_picture_due(job.chain, false);
			if (there) {
				if (fFlip.on) {
					fTold.in[buffer] = job.told;    /* nobody else looks at it before ringShow() */
					ringShow(buffer);
				} else {
					toldNow(&job);
				}
				uint64_t ticks = mach_absolute_time() - gpuStart;
				b2l_fb_copy_note(ticks);
				if (fGpuLogs < 12) {
					uint64_t ns = 0;
					absolutetime_to_nanoseconds(ticks, &ns);
					fGpuLogs++;
					b2l_diag_record("B2L FB: GPU present %ux%u -> %ux%u in %llu us (GPU %llu us)\n", fWidth, fHeight,
					    fOutWidth, fOutHeight, ns / 1000, gpuNS / 1000);
				}
				uint32_t seed = b2l_surface_current_seed(s);
				IOLockLock(fLock);
				B2LSurface *drop = fLastSource;
				fLastSource = s;        /* keeps the job's reference */
				fLastSeed = seed;
				fGpuFrames++;
				fLastGpuFrame = fGpuFrames;
				fShadowValid = false;
				fPerfCopies++;
				fPerfFull++;
				fPerfPixels += (uint64_t)fWidth * fHeight;
				fPerfTicks += ticks;
				if (ticks > fPerfMaxTicks) fPerfMaxTicks = ticks;
				fBusy = false;
				IOLockWakeup(fLock, &fBusy, false);
				IOLockUnlock(fLock);
				if (drop != NULL) drop->release();
				return;
			}
			if (fGpuFallbacks++ < 8) {
				b2l_diag_record("B2L FB: GPU present unavailable, CPU copy (frame %llu)\n", fGpuFrames);
			}
			shadowValid = false;    /* GPU frames left the shadow behind */
		}
	}
	if (job.chain != 0) b2l_mali_picture_due(job.chain, false);
	if (fScaled) {
		uint64_t scaledStart = mach_absolute_time(), scaledWritten = 0, scaledPixels = 0;
		uint32_t scaledCopies = 0, scaledFull = 0;
		bool valid = shadowValid, coveredAll = false;
		for (uint32_t i = 0; i < job.count; i++) {
			uint64_t n = 0, px = 0;
			bool cov = false;
			if (copyScaled(job.layer[i].s, &job.layer[i], valid, &n, &px, &cov)) {
				scaledCopies++;
				scaledWritten += n;
				scaledPixels += px;
				if (cov) { scaledFull++; valid = true; coveredAll = true; }
			}
			job.layer[i].s->release();
		}
		__asm__ volatile("dsb sy":::"memory");
		pointAtPanel();         /* round 139: the CPU draws into the boot loader's buffer */
		toldNow(&job);
		uint64_t scaledTicks = mach_absolute_time() - scaledStart;
		if (scaledCopies) b2l_fb_copy_note(scaledTicks);
		IOLockLock(fLock);
		if (coveredAll) fShadowValid = true;
		if (scaledCopies) fLastGpuFrame = 0;    /* the CPU wrote the panel since */
		fPerfCopies += scaledCopies;
		fPerfFull += scaledFull;
		fPerfPixels += scaledPixels;
		fPerfWritten += scaledWritten;
		if (scaledCopies) {
			fPerfTicks += scaledTicks;
			if (scaledTicks > fPerfMaxTicks) fPerfMaxTicks = scaledTicks;
		}
		fBusy = false;
		IOLockWakeup(fLock, &fBusy, false);
		IOLockUnlock(fLock);
		return;
	}
	toldNow(&job);
	if (job.count == 1 && flipTo(job.layer[0].s, &job.layer[0])) {
		job.layer[0].s->release();
		IOLockLock(fLock);
		fBusy = false;
		IOLockWakeup(fLock, &fBusy, false);
		IOLockUnlock(fLock);
		return;
	}
	pointAtPanel();         /* a frame the controller cannot take directly: copy it as before */
	uint64_t start = mach_absolute_time(), written = 0, pixels = 0;
	uint32_t copies = 0, full = 0;
	bool covered = false;
	const uint64_t panelBytes = (uint64_t)fRowBytes * fHeight;
	for (uint32_t i = 0; i < job.count; i++) {
		Layer *l = &job.layer[i];
		B2LSurface *s = l->s;
		uintptr_t src = s->kernelAddress();
		if (src && s->memory && s->bytesPerElement == 4 && s->elementWidth == 1 && s->elementHeight == 1 &&
		    s->pixelFormat == B2L_FB_FORMAT_BGRA) {
			b2l_surface_cpu_access(s);      /* copied with the CPU */
			int32_t w = l->w, h = l->h;
			if (w <= 0 || h <= 0) { w = (int32_t)s->width; h = (int32_t)s->height; }
			struct b2l_blit_rect r;
			/* First 64 copies: begin/end lines bracket the copy, and a sampled
			 * 8x8 grid of source pixels shows whether the frame is black. */
			bool trace = fCopyLogs < 64;
			uint64_t traceStart = 0, traceWritten = written;
			const char *path = (fShadow != NULL && shadowValid) ? "dirty" : (fShadow != NULL ? "fill" : "full");
			if (trace) {
				fCopyLogs++;
				uint64_t ns; absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
				b2l_diag_record("B2L FB COPY n=%u begin path=%s surface=%ux%u rect=%d,%d %dx%d sec=%llu\n",
				    fCopyLogs, path, s->width, s->height, l->dx, l->dy, w, h, ns / NSEC_PER_SEC);
				traceStart = mach_absolute_time();
			}
			int shown = b2l_blit_clip(panelBytes, fWidth, fHeight, fRowBytes, s->memory->getLength(),
			    s->width, s->height, s->bytesPerRow, s->offset, l->sx, l->sy, l->dx, l->dy, w, h, &r);
			if (shown && fShadow != NULL && shadowValid) {
				uint64_t n = 0;
				b2l_blit_dirty((void *)fPixels, fShadow, panelBytes, fWidth, fHeight, fRowBytes,
				    (const void *)src, s->memory->getLength(), s->width, s->height, s->bytesPerRow, s->offset,
				    l->sx, l->sy, l->dx, l->dy, w, h, &n);
				written += n;
			} else if (shown) {
				b2l_blit((void *)fPixels, panelBytes, fWidth, fHeight, fRowBytes,
				    (const void *)src, s->memory->getLength(), s->width, s->height, s->bytesPerRow, s->offset,
				    l->sx, l->sy, l->dx, l->dy, w, h);
				if (fShadow != NULL) {
					b2l_blit(fShadow, panelBytes, fWidth, fHeight, fRowBytes,
					    (const void *)src, s->memory->getLength(), s->width, s->height, s->bytesPerRow, s->offset,
					    l->sx, l->sy, l->dx, l->dy, w, h);
				}
				written += (uint64_t)r.w * 4 * r.h;
			}
			if (trace) {
				unsigned nonblack = 0;
				for (unsigned gy = 0; gy < 8 && s->height && s->width; gy++) {
					for (unsigned gx = 0; gx < 8; gx++) {
						uint64_t at = (uint64_t)s->offset + (uint64_t)(gy * s->height / 8) * s->bytesPerRow +
						    (uint64_t)(gx * s->width / 8) * 4;
						if (at + 4 <= s->memory->getLength()) {
							uint32_t px; memcpy(&px, (const uint8_t *)src + at, 4);
							if (px & 0x00FFFFFFu) nonblack++;
						}
					}
				}
				uint64_t ns; absolutetime_to_nanoseconds(mach_absolute_time() - traceStart, &ns);
				b2l_diag_record("B2L FB COPY n=%u end shown=%d written=%llu us=%llu nonblack=%u/64\n",
				    fCopyLogs, shown, written - traceWritten, ns / 1000, nonblack);
			}
			if (shown) {
				copies++;
				pixels += (uint64_t)r.w * r.h;
				if (r.w == fWidth && r.h == fHeight) { full++; covered = true; }
			}
		}
		s->release();
	}
	__asm__ volatile("dsb sy":::"memory");
	uint64_t ticks = mach_absolute_time() - start;
	if (copies) b2l_fb_copy_note(ticks);   /* S10 port: keep B2L FRAMES copy statistics */

	IOLockLock(fLock);
	if (covered && fShadow != NULL) fShadowValid = true;
	fPerfCopies += copies;
	fPerfFull += full;
	fPerfPixels += pixels;
	fPerfWritten += written;
	if (copies) {
		fPerfTicks += ticks;
		if (ticks > fPerfMaxTicks) fPerfMaxTicks = ticks;
	}
	fBusy = false;
	IOLockWakeup(fLock, &fBusy, false);
	IOLockUnlock(fLock);
}

/* Queue each enabled layer's surface for copying into the panel memory. */
void
AppleCLCD::swap(const uint8_t *rec)
{
	/* kern_SwapSetLayer stores client+0x164/+0x168; kern_SwapEnd sends
	 * client+0x18. client+0x194 (wire+0x17c) is unrelated and cleared by
	 * SwapBegin. Reading it silently discarded every native CPU frame. */
	uint32_t mask = get32(rec, 0x14c);
	uint32_t disabled = get32(rec, 0x150);
	Job job;
	job.count = 0;
	job.chain = b2l_mali_drawn_chain();
	job.begun = b2l_fb_pace_taken(job.chain != 0);
	job.told.swap = get32(rec, 0x98);
	job.told.requested = get32(rec, 0) | (uint64_t)get32(rec, 4) << 32;     /* b2l_told.h */
	for (uint32_t layer = 0; layer < B2L_FB_LAYERS; layer++) {
		uint32_t id = get32(rec, 0x9c + 4 * layer);
		const uint8_t *a = rec + 0xac + 16 * layer;
		const uint8_t *b = rec + 0x10c + 16 * layer;
		int32_t sx = (int32_t)get32(a, 0), sy = (int32_t)get32(a, 4);
		int32_t dx = (int32_t)get32(b, 0), dy = (int32_t)get32(b, 4);
		int32_t w = (int32_t)get32(b, 8), h = (int32_t)get32(b, 12);

		if (!(mask & (1u << layer)) || (disabled & (1u << layer)) || id == 0) {
			continue;
		}
		B2LSurface *s = b2l_surface_copy(id);
		if (b2l_fb_swaps_logged < 16) {
			b2l_fb_swaps_logged++;
			IOLog("B2L FB: swap %u layer %u surface %u %ux%u fmt 0x%x bpr %u a %d,%d %ux%u b %d,%d %dx%d\n",
			    get32(rec, 0x98), layer, id, s ? s->width : 0, s ? s->height : 0,
			    s ? s->pixelFormat : 0, s ? s->bytesPerRow : 0, sx, sy, get32(a, 8),
			    get32(a, 12), dx, dy, w, h);
		}
		if (s == NULL || s == fSurface) {
			OSSafeReleaseNULL(s);
			continue;
		}
		Layer *l = &job.layer[job.count++];
		l->s = s;     /* reference released by runCopy */
		l->sx = sx; l->sy = sy; l->dx = dx; l->dy = dy; l->w = w; l->h = h;
	}

	if (job.chain == 0 || job.count == 0) {
		b2l_fb_swap_note(&job.begun);           /* else when the GPU has drawn it: aheadWait */
	}

	/* Round 136: frames the GPU's way does not take: more than one layer, or one that is not BGRA (the first, then
	 * every 256th). None is expected now that the limits are published. */
	if (job.count > 1 || (job.count == 1 && job.layer[0].s->pixelFormat != B2L_FB_FORMAT_BGRA)) {
		const uint32_t n = ++b2l_fb_odd_frames;
		if (n <= 4 || n % 256 == 0) {
			const Layer *l = &job.layer[job.count - 1];
			b2l_diag_record("B2L FB: frame of %u layers (%u so far); the last one: %ux%u fmt 0x%x at %d,%d %dx%d\n", job.count, n,
			    l->s->width, l->s->height, l->s->pixelFormat, l->dx, l->dy, l->w, l->h);
		}
	}

	/* The previous presentation's buffers stay readable until it is copied;
	 * waiting and queueing under one lock hold keeps clients from interleaving. */
	IOLockLock(fLock);
	fPerfSwaps++;
	if (fBusy) {
		uint64_t start = mach_absolute_time();
		while (fBusy) IOLockSleep(fLock, &fBusy, THREAD_UNINT);
		fPerfWaits++;
		fPerfWaitTicks += mach_absolute_time() - start;
		fBehindWaits++;
		fBehindWaitTicks += mach_absolute_time() - start;
	}
	if (job.count == 0) {
		IOLockUnlock(fLock);
		return;
	}
	fJob = job;
	fBusy = true;
	fJobSwap = get32(rec, 0x98);
	const bool behind = b2l_behind_may(fBehindOn, fBlanked, job.count, fGpuFrames, fLastGpuFrame);
	if (behind) {
		if (job.chain != 0) b2l_mali_picture_due(job.chain, true);
		fBehindJob = true;
		IOLockWakeup(fLock, &fBehindJob, true);
	}
	IOLockUnlock(fLock);
	if (behind) {
		return;                 /* round 144 (b2l_behind.h): behindRun() draws it */
	}
	if (fCopyCall != NULL) {
		thread_call_enter(fCopyCall);
	} else {
		runCopy();      /* no worker: copy in SwapEnd, as before */
	}
}

bool
IOMobileFramebufferUserClient::initWithTask(task_t owningTask, void *securityID, UInt32 type)
{
    b2l_diag_record("B2L FB OPEN: pid=%d type=%u\n",proc_selfpid(),type);
	if (!IOUserClient::initWithTask(owningTask, securityID, type)) {
		return false;
	}
	setProperty(kIOUserClientDefaultLockingKey,kOSBooleanTrue);
	fTask = owningTask;
	return true;
}

bool
IOMobileFramebufferUserClient::start(IOService *provider)
{
	fFB = OSDynamicCast(AppleCLCD, provider);
	if (fFB == NULL || !IOUserClient::start(provider)) {
		return false;
	}
	fFB->addClient(this);
	return true;
}

IOReturn
IOMobileFramebufferUserClient::clientClose(void)
{
	if (fFB != NULL) {
		fFB->removeClient(this);
		mach_port_t old[B2L_FB_NOTIFY_TYPES];
		IOLockLock(fFB->fLock);
		memcpy(old, fPort, sizeof(old));
		bzero(fPort, sizeof(fPort));
		const bool heard = fToldMask != 0;
		fToldMask = 0;
		fFB->toldListen();
		IOLockUnlock(fFB->fLock);
		for (unsigned i = 0; i < B2L_FB_NOTIFY_TYPES; i++) {
			if (old[i] != MACH_PORT_NULL) {
				releaseNotificationPort(old[i]);
			}
		}
		/* Round 166: who heard of its pictures is gone before the try was over: the next one does as it always did. */
		uint32_t trying = B2L_TOLD_TRYING;
		if (heard && __atomic_compare_exchange_n(&fFB->fToldAnswer, &trying, B2L_TOLD_NO, false, __ATOMIC_ACQ_REL,
		    __ATOMIC_RELAXED)) {
			b2l_diag_record("B2L FB TOLD: off until the next start: the display server ended after %u pictures\n",
			    __atomic_load_n(&fFB->fToldCount, __ATOMIC_RELAXED));
		}
	}
	terminate();
	return kIOReturnSuccess;
}

IOReturn
IOMobileFramebufferUserClient::registerNotificationPort(mach_port_t port, UInt32 type,
    __unused io_user_reference_t refCon)
{
	mach_port_t old;
	const uint32_t slot = type < B2L_FB_NOTIFY_TYPES ? type : B2L_FB_NOTIFY_TYPES - 1;
	IOLockLock(fFB->fLock);
	old = fPort[slot];
	fPort[slot] = port;
	fPortLast = slot;
	fFB->toldListen();
	if (wants(B2L_FB_NOTIFY_VSYNC)) {
		fFB->vsyncStart();
	}
	IOLockUnlock(fFB->fLock);
	if (old != MACH_PORT_NULL) {
		releaseNotificationPort(old);
	}
	return kIOReturnSuccess;
}

/* Called with the framebuffer lock held. */
void
IOMobileFramebufferUserClient::notify(uint32_t type, const uint64_t *values, uint32_t count)
{
	OSAsyncReference64 ref;

	if (!wants(type)) {
		return;
	}
	bzero(ref, sizeof(ref));
	setAsyncReference64(ref, port(type), (mach_vm_address_t)fFunc[type], fRefcon[type], fTask);
	sendAsyncResult64WithOptions(ref, kIOReturnSuccess, (io_user_reference_t *)values, count,
	    kIOUserNotifyOptionCanDrop);
}

static uint64_t b2l_fb_logged[2];        /* selectors already logged, a bit each */

IOReturn
IOMobileFramebufferUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments *args,
    __unused IOExternalMethodDispatch *dispatch, __unused OSObject *target,
    __unused void *reference)
{
    if (args == NULL) return kIOReturnBadArgument;

	IOReturn ret = kIOReturnSuccess;
	uint64_t out[2] = { 0, 0 };
	uint32_t outCount = 0;

	/* (round 136: the B2L FB CALL, FB DETAIL and FB RECORD samples of the first calls are gone; a selector
	 * that is not answered still says so below, twice) */
	switch (selector) {
	/* Native wrappers: 0x2294bf384 (74), 0x2294c00d4 (84),
	 * 0x2294c1adc (88), pristine iOS 26.6.2 cache, unslid addresses. */
	case kB2LFBFrameInfoDescriptor: {
		if (args->scalarInputCount != 1 || args->scalarInput == NULL ||
		    args->structureInputSize != 0 || args->structureInputDescriptor != NULL) {
			return kIOReturnBadArgument;
		}
		/* Round 166 (b2l_told.h): the names of what is told of a picture, one a call. With none, native enumeration
		 * (_InfoKeyInitialize) stops at the count of zero and iOS asks for no message. */
		const uint32_t names = fFB->toldAsk() ? B2L_TOLD_NAMES : 0;
		if (args->scalarInput[0] != 0 && args->scalarInput[0] >= names) return kIOReturnBadArgument;
		if (args->structureOutputDescriptor != NULL) return kIOReturnUnsupported;
		if (args->scalarOutputCount != 2 || args->scalarOutput == NULL ||
		    args->structureOutputSize != 64 || args->structureOutput == NULL) {
			return kIOReturnNoSpace;
		}
		bzero(args->structureOutput, B2L_TOLD_NAME_BYTES);
		if (names != 0) {
			strlcpy((char *)args->structureOutput, b2l_told_name[args->scalarInput[0]], B2L_TOLD_NAME_BYTES);
		}
		args->structureOutputSize = 64;
		out[0] = names;
		outCount = 2; /* the second: 0, a message on the port of type 3 (1 would be a queue in shared memory) */
		break;
	}
	case kB2LFBFrameInfoSelect:     /* {3, the names wanted, a bit each} */
		if (args->scalarInputCount != 2 || args->scalarInput == NULL || args->scalarInput[0] != B2L_FB_NOTIFY_FRAME_INFO ||
		    (args->scalarInput[1] & ~(uint64_t)B2L_TOLD_ALL)) {
			return kIOReturnBadArgument;
		}
		IOLockLock(fFB->fLock);
		fToldMask = (uint32_t)args->scalarInput[1];
		fFB->toldListen();
		IOLockUnlock(fFB->fLock);
		break;
	case kB2LFBSetContrast: {
		uint32_t contrastBits;
		if (args->scalarInputCount != 0 || args->structureInputDescriptor != NULL ||
		    args->structureInput == NULL || args->structureInputSize != sizeof(contrastBits) ||
		    args->scalarOutputCount != 0 || args->structureOutputSize != 0 ||
		    args->structureOutputDescriptor != NULL) {
			return kIOReturnBadArgument;
		}
		memcpy(&contrastBits, args->structureInput, sizeof(contrastBits));
		/* Identity contrast needs no pixel transform; other values are unsupported. */
		if (contrastBits != 0x3f800000U) ret = kIOReturnUnsupported;
		break;
	}
	case kB2LFBSetMatrix: {
		int64_t m[9];
		if (args->scalarInputCount != 1 || args->scalarInput == NULL || args->structureInputDescriptor != NULL ||
		    args->structureInput == NULL || args->structureInputSize != sizeof(m) || args->scalarOutputCount != 0 ||
		    args->structureOutputSize != 0 || args->structureOutputDescriptor != NULL) {
			return kIOReturnBadArgument;
		}
		memcpy(m, args->structureInput, sizeof(m));
		ret = args->scalarInput[0] == B2L_COLOUR_WHERE ? fFB->coloursSet(false, m) : kIOReturnUnsupported;
		break;
	}
	case kB2LFBSwapSetColorMatrix: {
		uint8_t record[B2L_COLOUR_SWAP_BYTES];
		int64_t m[9];
		if (args->scalarInputCount != 0 || args->structureInputDescriptor != NULL || args->structureInput == NULL ||
		    args->structureInputSize != sizeof(record) || args->scalarOutputCount != 0 || args->structureOutputSize != 0 ||
		    args->structureOutputDescriptor != NULL) {
			return kIOReturnBadArgument;
		}
		memcpy(record, args->structureInput, sizeof(record));
		ret = b2l_colour_swap(record, m) ? fFB->coloursSet(true, m) : kIOReturnUnsupported;
		break;
	}
	case kB2LFBSelectDisplay:
		if (args->scalarInputCount != 1 || args->scalarInput == NULL ||
		    args->structureInputSize != 0 || args->structureInputDescriptor != NULL ||
		    args->scalarOutputCount != 0 || args->structureOutputSize != 0 ||
		    args->structureOutputDescriptor != NULL) {
			return kIOReturnBadArgument;
		}
		/* This service exposes only logical display type 0 (primary). */
		if (args->scalarInput[0] != 0) ret = kIOReturnUnsupported;
		break;
	case kB2LFBGetLayerDefaultSurface:
		out[0] = b2l_surface_port_in_task(fFB->fSurface, fTask);
		outCount = 1;
		break;
	case kB2LFBSwapBegin:
		IOLockLock(fFB->fLock);
		out[0] = ++fFB->fSwapID;
		IOLockUnlock(fFB->fLock);
		__atomic_store_n(&b2l_fb_pace_pid, proc_selfpid(), __ATOMIC_RELAXED);   /* whose chains the pace counts */
		outCount = 1;
		break;
	case kB2LFBSwapEnd: {
		uint8_t rec[B2L_FB_SWAP_REC_SIZE];
		if (args->structureInputDescriptor != NULL ||
		    args->structureInput == NULL || (args->structureInputSize != B2L_FB_SWAP_REC_SIZE &&
		    args->structureInputSize != B2L_FB_SWAP_REC_SIZE_27)) {
			ret = kIOReturnBadArgument;
			break;
		}
		memcpy(rec, args->structureInput, sizeof(rec));
		fFB->swap(rec);
		break;
	}
	case kB2LFBGetID:
		out[0] = 0;
		outCount = 1;
		break;
	case kB2LFBGetDisplaySize:
		out[0] = fFB->fWidth;
		out[1] = fFB->fHeight;
		outCount = 2;
		break;
	case kB2LFBIsMainDisplay:
		out[0] = 1;
		outCount = 1;
		break;
	case kB2LFBGetDotPitch:
		out[0] = fFB->fDotPitch;
		outCount = 1;
		break;
	case kB2LFBNotifications:
		if (args->scalarInputCount >= 3 && args->scalarInput && args->scalarInput[2] < B2L_FB_NOTIFY_TYPES) {
			uint32_t type = (uint32_t)args->scalarInput[2];
			IOLockLock(fFB->fLock);
			fFunc[type] = args->scalarInput[0];
			fRefcon[type] = args->scalarInput[1];
			if (wants(B2L_FB_NOTIFY_VSYNC)) {
				fFB->vsyncStart();
			}
			fFB->toldListen();
			IOLockUnlock(fFB->fLock);
			char name[32];
			proc_selfname(name, sizeof(name));
			IOLog("B2L FB: %s notifications type %u %s\n", name, type,
			    args->scalarInput[0] ? "on" : "off");
		}
		break;
	case kB2LFBSwapWait:            /* the swap's ID, flags, 0 (24B156's kern_SwapWait) */
		b2l_fb_pace_asked(proc_selfpid(), b2l_fb_now_ns());
		fFB->waitSwap(args->scalarInputCount >= 1 && args->scalarInput != NULL ? (uint32_t)args->scalarInput[0] : 0);
		break;
	case B2L_FB_SEL_DISPLAY_POWER:
		/* S10 port: iOS's display power request. Boot 16: backboardd sends
		 * selector 25 then 12 with 0 when the display goes off (power key,
		 * auto-lock) and 1 when it comes on. Still answered Unsupported, as
		 * before, so iOS behaves as it did; the panel now follows it. */
		if (args->scalarInputCount == 1 && args->scalarInput != NULL) {
			b2l_fb_display_power(args->scalarInput[0] != 0);
		}
		ret = kIOReturnUnsupported;
		break;
    default:
		ret = kIOReturnUnsupported;
		/* S10 port: the first two calls of each unsupported scalar-only selector,
		 * with their values and time (24 of each until round 136: they found
		 * iOS's display power request in boot 16). */
		if (selector < 128 && args->structureInputSize == 0 && args->structureOutputSize == 0 &&
		    args->structureInputDescriptor == NULL && args->structureOutputDescriptor == NULL) {
			static uint32_t powerSamples[128];
			if (__atomic_load_n(&powerSamples[selector], __ATOMIC_RELAXED) < 2 &&
			    __atomic_fetch_add(&powerSamples[selector], 1, __ATOMIC_RELAXED) < 2) {
				uint64_t v[2] = { 0, 0 }, ns = 0;
				for (unsigned i = 0; args->scalarInput != NULL && i < args->scalarInputCount && i < 2; ++i)
					v[i] = args->scalarInput[i];
				absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
				b2l_diag_record("B2L FB SEL: pid=%d selector=%u n=%u values=0x%llx,0x%llx ms=%llu\n",
				    proc_selfpid(), selector, args->scalarInputCount, v[0], v[1], ns / 1000000);
			}
		}
		break;
	}

    if(outCount && (args->scalarOutputCount<outCount || !args->scalarOutput))return kIOReturnNoSpace;
    for(uint32_t i=0;i<outCount;++i)args->scalarOutput[i]=out[i];
    args->scalarOutputCount=outCount;

	if (args->structureOutputDescriptor == NULL && args->structureOutput != NULL && selector != kB2LFBFrameInfoDescriptor) {
		bzero(args->structureOutput, args->structureOutputSize);
	}
	/* Round 171: once each, the ones from 64 up too: a colour filter comes with every picture. With what was asked, for the ones that
	 * are refused and nobody has read yet. */
	if (selector < 128 && !(b2l_fb_logged[selector / 64] & (1ULL << selector % 64))) {
		b2l_fb_logged[selector / 64] |= 1ULL << selector % 64;
		char name[32];
		uint32_t word = 0;
		proc_selfname(name, sizeof(name));
		if (args->structureInput != NULL && args->structureInputSize >= sizeof(word)) {
			memcpy(&word, args->structureInput, sizeof(word));
		}
		IOLog("B2L FB: %s sel %u in %u/%u out %u/%u -> 0x%x (0x%llx 0x%llx, 0x%x)\n", name, selector,
		    args->scalarInputCount, args->structureInputSize,
		    args->scalarOutputCount, args->structureOutputSize, ret, args->scalarInputCount > 0 ? args->scalarInput[0] : 0,
		    args->scalarInputCount > 1 ? args->scalarInput[1] : 0, word);
	}
	return ret;
}
#endif /* B2L */

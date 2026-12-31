/* SPDX-License-Identifier: BSD-2-Clause
 * AppleCLCD's part of iOS's pictures shown without a copy (b2l_pages.h, b2l_scaler.h, round 176). Included by B2LFramebuffer.cpp.
 *
 * b2l_pages: 0 never, and iOS's surfaces are made as before; 1 (and without it) they lie in one piece of memory, as the controller needs
 * them, and the console's `pages on' begins; 2 from the start on. Off for good, until the next start, at the first word of the hardware
 * that something is wrong: every picture is then copied by the GPU as always.
 */
#define B2L_DPP1_BASE           0x19026000ull
#define B2L_CM1_BASE            0x191C6000ull
#define B2L_DMA1                0x6000          /* channel 1 in B2L_DPU_DMA_BASE's window */
#define B2L_DMA0                0x1000
#define B2L_DECON_WIN_MAP       0x218
#define B2L_PANEL_WINDOW        5

static int gB2LPages = -1;      /* b2l_pages, then the console's `pages': 0 never, 1 not now, 2 yes */

static int
b2l_pages_wanted(void)
{
	int now = __atomic_load_n(&gB2LPages, __ATOMIC_RELAXED);

	if (now < 0) {
		now = 1;
		PE_parse_boot_argn("b2l_pages", &now, sizeof(now));
		now = now < 0 || now > 2 ? 1 : now;
		__atomic_store_n(&gB2LPages, now, __ATOMIC_RELAXED);
	}
	return now;
}

/* B2LSurface.cpp: is this one of the window server's pages? Then its memory should be in one piece. */
extern "C" bool
b2l_fb_page_size(uint32_t width, uint32_t height)
{
	const AppleCLCD *fb = gB2LCLCD;
	return fb != NULL && fb->fScaled && b2l_pages_wanted() != 0 && width == fb->fWidth && height == fb->fHeight;
}

/*
 * Round 177: the memory of the three pages. iOS makes its second and third a minute or more after the start, and by then twelve megabytes
 * in one piece are not always left (boots 191 and 192: most pictures were copied for that alone). So three pieces are put by while the
 * kernel starts, with the panel's own buffers, and the window server's pages get them (B2LSurface.cpp). It is the memory these pages
 * would take anyway, also when nothing is shown from it. One reference is this list's: a piece that has no other is free again, after
 * backboardd too has been started anew. What iOS has not asked for after B2L_PAGES_UNCLAIMED pictures goes back to the kernel.
 */
#define B2L_PAGES_KEPT          3
#define B2L_PAGES_UNCLAIMED     10000           /* pictures: some minutes of use; a clock would run while nothing is drawn */

static IOBufferMemoryDescriptor *gB2LPageMemory[B2L_PAGES_KEPT];
static bool gB2LPageGiven[B2L_PAGES_KEPT];
static IOLock *gB2LPageLock;

static void
b2l_pages_reserve(uint32_t width, uint32_t height)
{
	/* a row as B2LSurface.cpp lays it out: sixteen pixels to 64 bytes, and iOS asks for 64 pixels */
	const uint32_t bytes = (uint32_t)round_page((uint64_t)((width + 63) & ~63u) * 4 * height);
	unsigned had = 0;

	if (gB2LPageLock != NULL || b2l_pages_wanted() == 0 || (gB2LPageLock = IOLockAlloc()) == NULL) {
		return;
	}
	const uint64_t asked = mach_absolute_time();
	for (unsigned i = 0; i < B2L_PAGES_KEPT; i++) {
		IOBufferMemoryDescriptor *memory = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
		    kIODirectionInOut | kIOMemoryKernelUserShared | kIOMemoryPhysicallyContiguous, bytes, 0xfffff000ull);
		if (memory == NULL) {
			break;
		}
		gB2LPageMemory[had++] = memory;
	}
	uint64_t ns = 0;
	absolutetime_to_nanoseconds(mach_absolute_time() - asked, &ns);
	b2l_diag_record("B2L PAGES: %u of %u pieces of %u KB put by for iOS's pages in %llu us\n", had, B2L_PAGES_KEPT, bytes >> 10, ns / 1000);
}

/* A piece for one of the window server's pages, zeroed, with a reference for the caller; NULL: none is free, or it is too small. */
extern "C" IOBufferMemoryDescriptor *
b2l_fb_page_memory(uint32_t bytes)
{
	IOBufferMemoryDescriptor *memory = NULL;

	if (gB2LPageLock == NULL) {
		return NULL;
	}
	IOLockLock(gB2LPageLock);
	for (unsigned i = 0; i < B2L_PAGES_KEPT && memory == NULL; i++) {
		/* nobody else holds it: neither a surface nor the GPU nor a process's mapping */
		if (gB2LPageMemory[i] != NULL && gB2LPageMemory[i]->getRetainCount() == 1 && gB2LPageMemory[i]->getLength() >= bytes) {
			memory = gB2LPageMemory[i];
			memory->retain();
			gB2LPageGiven[i] = true;
		}
	}
	IOLockUnlock(gB2LPageLock);
	if (memory != NULL) {
		bzero(memory->getBytesNoCopy(), memory->getLength());
		flush_dcache64((addr64_t)memory->getBytesNoCopy(), (unsigned)memory->getLength(), FALSE);
	}
	return memory;
}

/* What was never asked for goes back. */
static void
b2l_pages_unclaimed(void)
{
	IOBufferMemoryDescriptor *drop[B2L_PAGES_KEPT] = { };
	unsigned kept = 0, dropped = 0;

	if (gB2LPageLock == NULL) {
		return;
	}
	IOLockLock(gB2LPageLock);
	for (unsigned i = 0; i < B2L_PAGES_KEPT; i++) {
		if (gB2LPageMemory[i] != NULL && !gB2LPageGiven[i]) {
			drop[dropped++] = gB2LPageMemory[i];
			gB2LPageMemory[i] = NULL;
		}
		kept += gB2LPageMemory[i] != NULL;
	}
	IOLockUnlock(gB2LPageLock);
	for (unsigned i = 0; i < dropped; i++) {
		drop[i]->release();
	}
	b2l_diag_record("B2L PAGES: iOS has taken %u of the pieces put by, %u given back\n", kept, dropped);
}

static uint32_t
pagesGet(void *owner, unsigned block, uint32_t at)
{
	AppleCLCD *const fb = (AppleCLCD *)owner;
	return block == B2L_SCALER_DMA ? fb->fDma[(B2L_DMA1 + at) / 4] : fb->fPageDpp[at / 4];
}

static void
pagesPut(void *owner, unsigned block, uint32_t at, uint32_t value)
{
	AppleCLCD *const fb = (AppleCLCD *)owner;
	if (block == B2L_SCALER_DMA) {
		fb->fDma[(B2L_DMA1 + at) / 4] = value;
	} else {
		fb->fPageDpp[at / 4] = value;
	}
}

static void
pagesPause(void *owner __unused)
{
	IODelay(10);
}

static uint32_t
pageColoursGet(void *owner, bool channel, uint32_t at)
{
	AppleCLCD *const fb = (AppleCLCD *)owner;
	return (channel ? fb->fPageDpp : fb->fPageCm)[at / 4];
}

static void
pageColoursPut(void *owner, bool channel, uint32_t at, uint32_t value)
{
	AppleCLCD *const fb = (AppleCLCD *)owner;
	(channel ? fb->fPageDpp : fb->fPageCm)[at / 4] = value;
}

/* Under fRingLock. The colours of the other channel, for the pictures that go this way. 1: the controller has something to take. */
int
AppleCLCD::pagesColours(void)
{
	if (fPageState != B2L_PAGES_READY) {
		return 0;
	}
	const struct b2l_cm_io io = { this, pageColoursGet, pageColoursPut };
	const int put = b2l_colours_put(&fColours, &io);
	if (put < 0) {
		pagesOff("its block for the colours does not take them", 0);
	}
	return put > 0;
}

void
AppleCLCD::pagesOff(const char *why, uint32_t what)
{
	if (fPageState == B2L_PAGES_WRONG) {
		return;
	}
	fPageState = B2L_PAGES_WRONG;
	b2l_diag_record("B2L PAGES: off until the next start: %s (%08x; reader %08x, wrong %03x, enlarger %08x, wrong %02x, line %u, windows "
	    "%08x) after %llu pictures: the GPU copies them all\n", why, what, fDma[(B2L_DMA1 + B2L_SC_IRQ) / 4],
	    fDma[(B2L_DMA1 + B2L_SC_DMA_ERROR) / 4], fPageDpp != NULL ? fPageDpp[B2L_SC_IRQ / 4] : 0,
	    fPageDpp != NULL ? fPageDpp[B2L_SC_DPP_ERROR / 4] : 0, fPageDpp != NULL ? fPageDpp[B2L_SC_DPP_LINE / 4] & 0x1fff : 0,
	    fDecon[B2L_DECON_WIN_MAP / 4], fPages.shown);
}

/* The other channel as iOS's pictures need it. Under fRingLock, with no page in use. False: it cannot be had. */
bool
AppleCLCD::pagesReady(uint32_t stride)
{
	const struct b2l_scaler_io io = { this, pagesGet, pagesPut, pagesPause };

	if (fPageState == B2L_PAGES_WRONG) {
		return false;
	}
	if (fPageState == B2L_PAGES_UNTRIED) {
		const uint32_t map = fDecon[B2L_DECON_WIN_MAP / 4], in = fDma[(B2L_DMA0 + B2L_SC_IN) / 4];
		uint32_t format = 0;
		if ((map >> (4 * B2L_PANEL_WINDOW) & 7) != 0 || !b2l_scaler_format(in, &format)) {
			pagesOff("the controller is not as expected", in);
			return false;
		}
		static const uint64_t at[2] = { B2L_DPP1_BASE, B2L_CM1_BASE };
		volatile uint32_t *seen[2] = { NULL, NULL };
		for (unsigned i = 0; i < 2; i++) {
			IOMemoryDescriptor *regs = IOMemoryDescriptor::withPhysicalAddress(at[i], 0x1000, kIODirectionInOut);
			IOMemoryMap *const mapped = regs != NULL ? regs->map(kIOMapInhibitCache) : NULL;   /* (kept) */
			OSSafeReleaseNULL(regs);
			seen[i] = mapped != NULL ? (volatile uint32_t *)mapped->getVirtualAddress() : NULL;
		}
		if (seen[0] == NULL || seen[1] == NULL) {
			pagesOff("no way to its registers", 0);
			return false;
		}
		fPageDpp = seen[0];
		fPageCm = seen[1];
		fPageMap[0] = map;
		fPageMap[1] = b2l_scaler_map(map, B2L_PANEL_WINDOW, 1);
		fScaler.in_w = fWidth;
		fScaler.in_h = fHeight;
		fScaler.stride = stride;
		fScaler.out_w = fOutWidth;
		fScaler.out_h = fOutHeight;
		fScaler.format = format;
		if (!b2l_scaler_can(&fScaler)) {
			pagesOff("not a size it can do", stride);
			return false;
		}
		if (!b2l_scaler_reset(&io)) {
			pagesOff("it does not come out of its reset", 0);
			return false;
		}
		fPageState = B2L_PAGES_READY;
	}
	if (stride != fScaler.stride) {
		return false;
	}
	if (!b2l_scaler_there(&fScaler, &io)) {
		b2l_scaler_put(&fScaler, &io);
		if (!b2l_scaler_there(&fScaler, &io)) {
			pagesOff("it does not take its settings", 0);
			return false;
		}
		if (!fColours.has_light && !fColours.has_need) {
			fPageCm[B2L_CM_ON / 4] = 0;
			fPageCm[B2L_CM_BRIGHTER / 4] = B2L_CM_BRIGHTER_NOT;
		}
	}
	(void)pagesColours();
	return fPageState == B2L_PAGES_READY;
}

/* fRingLock is held. Which channel the panel's window shows: one word, so a refresh in between sees the one or the other, each whole. */
void
AppleCLCD::pagesChannel(unsigned channel)
{
	if (fPageState == B2L_PAGES_UNTRIED || fPageMap[1] == 0) {
		return;
	}
	if (fDecon[B2L_DECON_WIN_MAP / 4] != fPageMap[channel]) {
		__asm__ volatile("dsb sy":::"memory");
		fDecon[B2L_DECON_WIN_MAP / 4] = fPageMap[channel];
	}
}

/*
 * The picture of swap `swap', drawn: may the controller read it where it is? Then its number is in *buffer, for ringShow(). Else the
 * GPU copies it, as always. After ringTarget(), by whoever has fBusy.
 */
bool
AppleCLCD::pageTake(B2LSurface *s, uint32_t swap, unsigned *buffer)
{
	B2LSurface *drop = NULL;
	bool taken = false;

	if (b2l_pages_wanted() != 2 || fPageState == B2L_PAGES_WRONG || s->memory == NULL || (s->bytesPerRow & 3) || fRingLock == NULL ||
	    __atomic_load_n(&gB2LFlipWanted, __ATOMIC_RELAXED) == B2L_FLIP_ONE) {
		return false;
	}
	IOByteCount length = 0;
	const uint64_t bytes = (uint64_t)s->bytesPerRow * s->height, pa = s->memory->getPhysicalSegment(s->offset, &length, kIOMemoryMapperNone);
	const bool whole = pa != 0 && length >= bytes && pa + bytes <= 0x100000000ull && (pa & 63) == 0;
	IOLockLock(fRingLock);
	if (!whole) {
		fPages.broken++;
	} else if (!b2l_pages_may(&fFlip)) {
		fPages.copied++;
	} else if (!fPanelAsleep) {
		bool ready = fPageState == B2L_PAGES_READY && b2l_pages_any(&fFlip) && s->bytesPerRow / 4 == fScaler.stride;
		if (ready) {            /* in use: is it well? */
			const struct b2l_scaler_io io = { this, pagesGet, pagesPut, pagesPause };
			const uint32_t wrong = b2l_scaler_wrong(&io);
			if (wrong != 0) {
				pagesOff("the hardware says so", wrong);
				ready = false;
			} else if (!b2l_scaler_there(&fScaler, &io)) {
				pagesOff("its settings are gone", 0);
				ready = false;
			}
		} else {
			ready = pagesReady(s->bytesPerRow / 4);
		}
		if (ready) {
			const unsigned at = b2l_pages_place(&fPages, &fFlip, s);
			struct b2l_page *const page = &fPages.of[at];
			if (page->surface != s) {
				drop = (B2LSurface *)page->surface;
				s->retain();
				page->surface = s;
			}
			page->base = (uint32_t)pa;
			page->swap = swap;
			*buffer = B2L_FLIP_BUFFERS + at;
			fPages.shown++;
			taken = true;
		}
	}
	IOLockUnlock(fRingLock);
	OSSafeReleaseNULL(drop);
	return taken;
}

/* After ringShow(): what no one shows any more is let go of; and the first ones are looked at. */
void
AppleCLCD::pagesAfter(unsigned buffer)
{
	B2LSurface *drop[B2L_PAGES] = { };

	IOLockLock(fRingLock);
	for (unsigned i = 0; i < B2L_PAGES; i++) {
		if (fPages.of[i].surface != NULL && !b2l_pages_used(&fFlip, i)) {
			drop[i] = (B2LSurface *)fPages.of[i].surface;
			fPages.of[i].surface = NULL;
		}
	}
	const uint64_t shown = fPages.shown;
	IOLockUnlock(fRingLock);
	for (unsigned i = 0; i < B2L_PAGES; i++) {
		OSSafeReleaseNULL(drop[i]);
	}
	if (buffer < B2L_FLIP_BUFFERS || shown > 3) {
		return;
	}
	unsigned us = 0;
	while (!ringTaken() && us < 50000) {
		IODelay(100);
		us += 100;
	}
	IOSleep(20);            /* it is read once, whole */
	b2l_diag_record("B2L PAGES: picture %llu, iOS's own memory at %08x, %s after %u us; reader %08x, wrong %03x; enlarger %08x, wrong %02x; "
	    "windows %08x, refresh %u\n", shown, fDma[(B2L_DMA1 + B2L_SC_DMA_BASE) / 4], ringTaken() ? "taken" : "NOT taken", us,
	    fDma[(B2L_DMA1 + B2L_SC_IRQ) / 4], fDma[(B2L_DMA1 + B2L_SC_DMA_ERROR) / 4], fPageDpp[B2L_SC_IRQ / 4],
	    fPageDpp[B2L_SC_DPP_ERROR / 4], fDecon[B2L_DECON_WIN_MAP / 4], fDecon[B2L_DECON_FRAMES / 4]);
}

/* SwapWait's second half: iOS wants to draw into a page again (b2l_pages.h). `flags' bit 31: it does not want to wait; until the next
 * refresh all the same, as b2l_pages_patience() says. Without it a tenth of a second at most. */
IOReturn
AppleCLCD::pageWait(uint32_t swap, uint32_t flags)
{
	const bool brief = (flags & 0x80000000u) != 0;

	if (fRingLock == NULL || fPageState == B2L_PAGES_UNTRIED) {
		return kIOReturnSuccess;
	}
	const uint64_t asked = mach_absolute_time();
	unsigned most = 100;
	for (bool first = true;; first = false) {
		uint64_t waited = 0;
		absolutetime_to_nanoseconds(mach_absolute_time() - asked, &waited);     /* (a sleep of one millisecond takes up to two) */
		IOLockLock(fRingLock);
		b2l_flip_settle(&fFlip, ringTaken());
		if (first && brief) {
			most = b2l_pages_patience(&fPages, &fFlip);
		}
		const bool older = !fPanelAsleep && b2l_pages_older(&fPages, &fFlip, swap);
		const bool last = waited >= most * NSEC_PER_MSEC;
		bool stuck = false;
		if (!older) {
			fPages.refused = 0;
		} else if (last) {
			(*(brief ? &fPages.busy : &fPages.late))++;
			stuck = ++fPages.refused >= B2L_PAGES_STUCK;
			if (stuck) {            /* iOS is not kept for good: from now on copies, which need no answer */
				fPages.refused = 0;
				pagesOff("the controller has taken no picture for seconds", swap);
			}
		}
		IOLockUnlock(fRingLock);
		if (!older) {
			return kIOReturnSuccess;
		}
		if (last) {
			return brief && !stuck ? kIOReturnBusy : kIOReturnSuccess;
		}
		IOSleep(1);
	}
}

/* The console's `pages': on 1, off 0, anything else only asks. out: pictures shown so, copied because two waited, copied because their
 * memory is in pieces, "busy", waited for in vain. 0 off, 1 on, -1 off until the next start, -2 never in this one. */
extern "C" int
b2l_fb_pages_set(int on, uint64_t out[5])
{
	AppleCLCD *const fb = gB2LCLCD;
	const int now = b2l_pages_wanted();

	bzero(out, 5 * sizeof(out[0]));
	if (fb == NULL || fb->fRingLock == NULL || now == 0) {
		return -2;
	}
	if (on == 0 || on == 1) {
		__atomic_store_n(&gB2LPages, on + 1, __ATOMIC_RELAXED);
	}
	IOLockLock(fb->fRingLock);
	out[0] = fb->fPages.shown;
	out[1] = fb->fPages.copied;
	out[2] = fb->fPages.broken;
	out[3] = fb->fPages.busy;
	out[4] = fb->fPages.late;
	const int state = fb->fPageState;
	IOLockUnlock(fb->fRingLock);
	return state == AppleCLCD::B2L_PAGES_WRONG ? -1 : b2l_pages_wanted() == 2;
}

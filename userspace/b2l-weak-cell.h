// SPDX-License-Identifier: BSD-2-Clause
/*
 * Round 175: a notice when the processors are slowed because the battery's voltage falls too low.
 *
 * A thread in SpringBoard waits in the kernel (kern.b2l_weak_cell, bsd/dev/b2l_home_screen.c, where the when is decided) and costs
 * nothing while it does. The notice is SpringBoard's own plain kind, a title, a text and a button that closes it
 * (SBDismissOnlyAlertItem), so it looks as iOS's do and waits for its turn as they do. If this iOS has it no more, nothing is shown.
 * b2l_weak_notice=0 in the boot arguments: no notice; the processors are slowed all the same.
 */
#ifndef B2L_WEAK_CELL_H
#define B2L_WEAK_CELL_H
#include <errno.h>

#define WEAK_NAME       "kern.b2l_weak_cell"

typedef id (*weak_words_fn)(id, SEL, CFStringRef, CFStringRef);
typedef void (*weak_show_fn)(id, SEL, id);

/* The phone's first language is Italian? */
static bool
weak_italian(void)
{
	const CFArrayRef languages = CFLocaleCopyPreferredLanguages();
	bool is = false;

	if (languages != NULL) {
		if (CFArrayGetCount(languages) > 0) {
			is = CFStringHasPrefix((CFStringRef)CFArrayGetValueAtIndex(languages, 0), CFSTR("it"));
		}
		CFRelease(languages);
	}
	return is;
}

/* On the main thread. */
static void
weak_show(void *unused)
{
	const Class plain = objc_lookUpClass("SBDismissOnlyAlertItem"), all = objc_lookUpClass("SBAlertItemsController");
	const SEL words = sel_registerName("initWithTitle:body:"), shared = sel_registerName("sharedInstance");
	const SEL show = sel_registerName("activateAlertItem:");

	(void)unused;
	if (plain == Nil || all == Nil || class_getInstanceMethod(plain, words) == NULL || class_getInstanceMethod(all, show) == NULL ||
	    class_getClassMethod(all, shared) == NULL) {
		os_log(log_handle, "weak cell: SpringBoard's notices are not as known: none shown");
		return;
	}
	const bool it = weak_italian();
	const id board = TAPS_ASK(taps_id_fn, (id)all, "sharedInstance")((id)all, shared);
	const id room = board != NULL ? class_createInstance(plain, 0) : NULL;
	const id notice = room == NULL ? NULL : TAPS_ASK(weak_words_fn, room, "initWithTitle:body:")(room, words,
	    it ? CFSTR("Prestazioni ridotte") : CFSTR("Performance Reduced"),
	    it ? CFSTR("La tensione della batteria è troppo bassa. I processori rallentano per evitare che il telefono si spenga, "
	    "e torneranno veloci da soli quando la tensione risale. Se puoi, collega il caricabatterie.") :
	    CFSTR("The battery's voltage is too low. The processors run slower so that the phone does not turn off, and will be "
	    "fast again by themselves when the voltage recovers. Connect a charger if you can."));
	if (notice != NULL) {
		TAPS_ASK(weak_show_fn, board, "activateAlertItem:")(board, show, notice);
		CFRelease((CFTypeRef)notice);
	}
}

static void *
weak_main(void *unused)
{
	(void)unused;
	pthread_setname_np("b2l weak cell");
	for (;;) {
		int level = 0;
		size_t size = sizeof(level);

		if (sysctlbyname(WEAK_NAME, &level, &size, NULL, 0) != 0) {
			if (errno == EINTR) {
				continue;
			}
			os_log(log_handle, "weak cell: the kernel does not say: %{public}d", errno);
			return NULL;
		}
		dispatch_async_f(dispatch_get_main_queue(), NULL, weak_show);
	}
}

static void
weak_install(const char *args)
{
	pthread_t thread;

	if (strcmp(getprogname(), "SpringBoard") == 0 && boot_number(args, "b2l_weak_notice", 1) == 1 &&
	    pthread_create(&thread, NULL, weak_main, NULL) == 0) {
		pthread_detach(thread);
	}
}
#endif

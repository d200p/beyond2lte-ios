// SPDX-License-Identifier: BSD-2-Clause
/*
 * Round 178: a SpringBoard that fell over as soon as it had started starts again without what is ours.
 *
 * launchd restarts the whole phone when SpringBoard has fallen three times, and a mistake of this library's that every start meets
 * is then a phone that starts for ever (boot 194: a preference was written before Foundation was ready). Each SpringBoard says that it
 * starts (kern.b2l_home_start, bsd/dev/b2l_home_screen.c), and half a minute later, on its main thread, that it went well. One that
 * finds a start before it that never went well leaves out what moves iOS's own shapes about, the island's place (round 180: that was
 * the one that fell in boot 198, and everything else went with it, the Home Screen's 60 pictures a second too); one that finds two
 * touches nothing: the phone is iOS's alone until SpringBoard starts the next time.
 *
 * b2l_sb_safe=0 in the boot arguments: ours is always there.
 */
#ifndef B2L_SAFE_START_H
#define B2L_SAFE_START_H
#define SAFE_NAME       "kern.b2l_home_start"
#define SAFE_WELL_NS    30000000000ll

static void
safe_went_well(void *unused)
{
	int well = 0;

	(void)unused;
	(void)sysctlbyname(SAFE_NAME, NULL, NULL, &well, sizeof(well));
}

/* What this SpringBoard must do without: 0 nothing, 1 the island's place, 2 all that is ours. */
static int
safe_start(const char *args)
{
	int before = 0, starts = 1;
	size_t size = sizeof(before);
	char line[160];

	if (strcmp(getprogname(), "SpringBoard") != 0 || boot_number(args, "b2l_sb_safe", 1) == 0 ||
	    sysctlbyname(SAFE_NAME, &before, &size, &starts, sizeof(starts)) != 0) {
		return 0;
	}
	dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW, SAFE_WELL_NS), dispatch_get_main_queue(), NULL, safe_went_well);
	if (before <= 0) {
		return 0;
	}
	snprintf(line, sizeof(line), "B2L SB SAFE: SpringBoard fell %d times as it started: it starts without %s\n", before,
	    before == 1 ? "the island's place" : "what is ours");
	console_line(line);
	return before == 1 ? 1 : 2;
}
#endif

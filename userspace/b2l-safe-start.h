// SPDX-License-Identifier: BSD-2-Clause
/*
 * Round 178: a SpringBoard that fell over as soon as it had started starts again without what is ours.
 *
 * launchd restarts the whole phone when SpringBoard has fallen three times, and a mistake of this library's that every start meets
 * is then a phone that starts for ever (boot 194: a preference was written before Foundation was ready). Each SpringBoard says that it
 * starts (kern.b2l_home_start, bsd/dev/b2l_home_screen.c), and half a minute later, on its main thread, that it went well. One that
 * finds a start before it that never went well touches nothing: the phone is iOS's alone until SpringBoard starts the next time.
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

/* Is this a SpringBoard that must do without? */
static bool
safe_start(const char *args)
{
	int before = 0, starts = 1;
	size_t size = sizeof(before);
	char line[120];

	if (strcmp(getprogname(), "SpringBoard") != 0 || boot_number(args, "b2l_sb_safe", 1) == 0 ||
	    sysctlbyname(SAFE_NAME, &before, &size, &starts, sizeof(starts)) != 0) {
		return false;
	}
	dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW, SAFE_WELL_NS), dispatch_get_main_queue(), NULL, safe_went_well);
	if (before <= 0) {
		return false;
	}
	snprintf(line, sizeof(line), "B2L SB SAFE: SpringBoard fell %d times as it started: it starts without what is ours\n", before);
	console_line(line);
	return true;
}
#endif

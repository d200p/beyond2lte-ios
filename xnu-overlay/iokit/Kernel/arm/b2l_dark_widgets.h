/* SPDX-License-Identifier: BSD-2-Clause
 * Drawing in the dark that no screen waits for (round 170).
 *
 * With the phone's display off, something drawn means a car's screen, and the radios stay awake for five minutes after it
 * (b2l_dark_drew_lately: its next touch must not wait for the network's beacon). But iOS also draws widgets in the dark, each
 * hour and whenever one has news, and icons: pictures kept for later. Each of them cost the radios five minutes of rest. A
 * car's screen changes only when backboardd draws it, so what these programs draw says nothing about it; everybody else still counts.
 */
#ifndef B2L_DARK_WIDGETS_H
#define B2L_DARK_WIDGETS_H
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* By the program's name, as much of it as the kernel keeps. */
static inline bool
b2l_dark_for_later(const char *name)
{
	return strncmp(name, "WidgetRenderer", 14) == 0 || strcmp(name, "chronod") == 0 || strncmp(name, "iconservicesagen", 16) == 0;
}

/* The last few that were asked about: a name is looked for once in the life of a program. */
struct b2l_dark_known {
	struct { int32_t pid; bool later; } who[4];
	uint32_t next;
};

static inline bool
b2l_dark_pid_for_later(struct b2l_dark_known *k, int32_t pid, void (*name_of)(int pid, char *name, int size))
{
	char name[33] = { 0 };

	for (unsigned i = 0; i < 4; i++) {
		if (k->who[i].pid == pid && pid != 0) {
			return k->who[i].later;
		}
	}
	name_of(pid, name, (int)sizeof(name) - 1);
	const bool later = b2l_dark_for_later(name);
	k->who[k->next % 4].pid = pid;
	k->who[k->next++ % 4].later = later;
	return later;
}
#endif /* B2L_DARK_WIDGETS_H */

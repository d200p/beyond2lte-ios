/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * S10 port, round 122: an app that ends badly gets the Metal device when it is
 * opened again.
 *
 * Only a few programs see B2LMali's Metal device (userspace/b2l-metal.c). On an
 * iPhone there is always one, so an app that finds none often ends on a null
 * pointer or on its own assertion (boot 121: Fitness, Freeform, Games, Measure,
 * Apple Vision Pro). The kernel cannot tell why an app ended, but giving the
 * device to one that does not work anyway costs nothing: its name goes into the
 * list the USB console's "metal" command writes too (patch 0077), until the next
 * boot. SpringBoard is never added.
 */
#ifndef B2L_METAL_LEARN_H
#define B2L_METAL_LEARN_H
#include "b2l_kbd_paths.h"

/* Adds the program at `path` to `list`, names with commas between them in
 * `size` bytes. 1 when it was added; 0 when it is no app, is there already, or
 * does not fit. */
static inline int
b2l_metal_learn(char *list, size_t size, const char *path)
{
	if (!b2l_kbd_app_path(path) || !strcmp(path, "/System/Library/CoreServices/SpringBoard.app/SpringBoard")) return 0;
	const char *name = path;
	size_t n = 0, used = 0;
	for (const char *p = path; *p; p++) {
		if (*p == '/') name = p + 1;
	}
	for (; name[n]; n++) {
		char c = name[n];
		/* a space would end the list in kern.bootargs, a comma the name */
		if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' ||
		    c == '-')) return 0;
	}
	for (const char *p = list; *p;) {
		size_t k = 0;
		while (p[k] && p[k] != ',') k++;
		if ((k == n && !strncmp(p, name, n)) || (k == 3 && !strncmp(p, "all", 3))) return 0;
		p += k;
		if (*p == ',') p++;
	}
	while (used < size && list[used]) used++;
	if (used + (used != 0) + n + 1 > size) return 0;
	if (used) list[used++] = ',';
	list[used + n] = 0;
	memcpy(list + used, name, n);
	return 1;
}
#endif

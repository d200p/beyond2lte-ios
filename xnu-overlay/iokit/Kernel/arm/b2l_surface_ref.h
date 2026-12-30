/* SPDX-License-Identifier: MIT-0 */
/*
 * How a process lets a surface go: its count of clients of one mapping. After Scion-Project/scion-kernel's
 * hakios.sweetsurf_ref.h (MIT-0); the fault was found by danstronics/ios27-s9plus-exynos on an S9+.
 *
 * IOSurfaceClientRelease of iOS 27.2 (read in 24B156 too) lets go in two steps: trap 4 under the framework's lock, as the
 * client leaves the framework's table; trap 5 with the lock let go, as the client itself goes. This kernel took one count at
 * each. Whoever looked the same surface up in between was given a new mapping, and the old client's trap 5 took it away
 * from under them. So trap 4 only marks a count as going: no lookup finds it, its mapping stays; trap 5 takes a going one
 * first, and one that was not marked only when none is (a client the framework could not make sends trap 5 alone).
 */
#ifndef B2L_SURFACE_REF_H
#define B2L_SURFACE_REF_H

#include <stdint.h>

struct b2l_surface_clients {
	uint32_t count;         /* the clients there are, going ones too */
	uint32_t going;         /* of them, those that sent trap 4 and not yet trap 5 */
};

/* a lookup, a use count or trap 4 may have it */
static inline int
b2l_surface_clients_live(const struct b2l_surface_clients *c)
{
	return c->count > c->going;
}

/* trap 5: of a process's mappings of the surface the one with the most is taken; 0: not this one */
static inline int
b2l_surface_clients_ends(const struct b2l_surface_clients *c)
{
	return c->going != 0 ? 2 : c->count != 0 ? 1 : 0;
}

/* trap 5, on that one; not 0: it was the last, the mapping goes */
static inline int
b2l_surface_clients_end(struct b2l_surface_clients *c)
{
	if (c->going != 0) {
		c->going--;
	}
	return --c->count == 0;
}

#endif /* B2L_SURFACE_REF_H */

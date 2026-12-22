// SPDX-License-Identifier: MIT
/*
 * S10 port, round 136: a texture over a surface that Metal asks for turned.
 *
 * With the interface on its side Core Animation does not turn its own
 * drawing: for each swap surface of the display it asks for a texture of the
 * turned size whose descriptor has a rotation (a private property,
 * MTLTextureRotation: quarter turns, 3 on a phone held in landscape), and
 * draws the interface into it the way it reads. The panel's rows do not
 * move, so the GPU has to store the picture turned. Refused, as it was until
 * now (rows of 1440 pixels for a texture 3040 wide), nothing is drawn and the
 * panel keeps its last upright picture.
 *
 * Seen and answered this way first by Scion-Project on a Galaxy S9
 * (scion-kernel, docs/ios27/METAL-ROTATION.md and
 * tools/ios27/metal2/TurnShaders.metal, MIT-0): the caller draws into a
 * texture of the asked shape in memory of its own, and one more pass at the
 * end of the command buffer writes it, turned, into the surface.
 *
 * Which way 1 and 3 turn is Core Animation's, not Scion's, whose shaders have
 * the two the other way round. For a texture with rotation 3 it projects the
 * panel's point (x, y) to the picture's column "height - y" and row "x"
 * (MetalContext::update_projection_matrix of iOS 27.2.1, the case of a turned
 * destination; tests/test_turn.py has the numbers). Read the other way, as in
 * rounds 136 to 138, every landscape picture is upside down whichever way the
 * phone is held, and the touches do not match it (boot 142, seen by the user).
 *
 * Here: which pixel of the picture goes to a pixel of the surface, without
 * Mesa, so that tests/test_turn.py can run it.
 */
#ifndef B2L_TURN_H
#define B2L_TURN_H

#include <stdbool.h>
#include <stdint.h>

/* The surface's part a picture of width x height covers; false for no turn or one that is not a quarter turn. */
static inline bool
b2l_turn_surface(uint32_t turn, uint32_t width, uint32_t height, uint32_t *across, uint32_t *down)
{
	if (turn < 1 || turn > 3 || width == 0 || height == 0 || width > 16384 || height > 16384) {
		return false;
	}
	*across = turn == 2 ? width : height;
	*down = turn == 2 ? height : width;
	return true;
}

/* The picture's column is x[0] * sx + x[1] * sy + x[2] for the surface's pixel (sx, sy), its row the same with y. */
struct b2l_turn_map {
	int32_t x[3], y[3];
};

/* For a surface's part of across x down pixels. */
static inline bool
b2l_turn_map(uint32_t turn, uint32_t across, uint32_t down, struct b2l_turn_map *m)
{
	const int32_t right = (int32_t)across - 1, bottom = (int32_t)down - 1;
	switch (turn) {
	case 1:
		*m = (struct b2l_turn_map){ { 0, 1, 0 }, { -1, 0, right } };
		return true;
	case 2:
		*m = (struct b2l_turn_map){ { -1, 0, right }, { 0, -1, bottom } };
		return true;
	case 3:
		*m = (struct b2l_turn_map){ { 0, -1, bottom }, { 1, 0, 0 } };
		return true;
	default:
		return false;
	}
}

#endif

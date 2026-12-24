/* SPDX-License-Identifier: MIT-0 */
/* S10 port, round 148: the ultra-wide and the telephoto as cameras of their own (camera_lenses.c) */
#ifndef CAMERA_LENSES_H
#define CAMERA_LENSES_H

#include <stdbool.h>
#include <stdint.h>

/* is iOS given this lens of the back as a camera of its own? Answered once a process, the same to all who ask */
bool hakios_camera_lens(uint32_t sensor);
/* a stream of it begins (true), or has given pictures or ended in good order (false) */
void hakios_camera_lens_try(uint32_t sensor, bool begins);

#endif /* CAMERA_LENSES_H */

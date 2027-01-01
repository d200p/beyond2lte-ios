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

/* Round 177: the same for what is no lens. How many tries ended cameracaptured; one begins, or has gone well. */
#define HAKIOS_CAMERA_TRY_LIVE  5       /* Live Photos (camera_live.c) */
#define HAKIOS_CAMERA_TRY_RAW   6       /* RAW photographs (camera_raw.h) */
#define HAKIOS_CAMERA_TRY_SIXTY 7       /* films of sixty frames a second (camera_sixty.h) */
#define HAKIOS_CAMERA_TRY_HDR   8       /* films in HDR (camera_films.h) */
#define HAKIOS_CAMERA_TRY_UHD   9       /* films of 3840x2160 (camera_uhd.h) */
#define HAKIOS_CAMERA_TRIES     2       /* so many, and it is not offered any more */
unsigned hakios_camera_tries(uint32_t which);
void hakios_camera_try(uint32_t which, bool begins);
/* it goes, but not well enough: not offered any more by this kernel, from cameracaptured's next start on */
void hakios_camera_refused(uint32_t which);

/* CoreVideo's name for a sensor's RAW and its size; 0: none is offered (camera_device.c, camera_raw.h) */
uint32_t hakios_camera_raw(uint32_t sensor, int size[2]);
/* the sensors iOS may ask for sixty frames a second, a bit each (camera_device.c, camera_sixty.h) */
uint32_t hakios_camera_sixty(void);
/* and those it may ask for a film in HDR (camera_device.c, camera_films.h) */
uint32_t hakios_camera_hdr(void);

#endif /* CAMERA_LENSES_H */

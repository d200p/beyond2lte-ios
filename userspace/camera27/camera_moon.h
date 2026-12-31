/* SPDX-License-Identifier: BSD-2-Clause */
/* S10 port, round 177: iOS's side of photographs at night (camera_moon.c); what is reckoned is camera_night.h's */
#ifndef CAMERA_MOON_H
#define CAMERA_MOON_H

#include <objc/runtime.h>
#include <stdbool.h>

/* cam_night: 1 as iOS asks for it (the default), 2 also every photograph where the moon would be lit, 0 never and iOS is not told of it */
long hakios_camera_night(void);
/* what a scene is (0 no, 1 it could be one for it, 2 it should) and the seconds a photograph takes then, at the least and at the most */
void hakios_camera_night_says(int says, double least, double most);
/* how the photograph that is due is wanted: 0 as ever, 1 with the least time, 2 with the most */
int hakios_camera_night_asked(void);

/* the methods, for camera27.c's table */
extern IMP moon_original_wish, moon_original_moment, moon_original_ready, moon_original_status, moon_original_times, moon_original_monitor,
    moon_original_post, moon_original_ranges, moon_original_stream;
int moon_wish(id self, SEL selector);
int moon_moment(id self, SEL selector);
bool moon_ready(id self, SEL selector);
int moon_status(id self, SEL selector);
id moon_times(id self, SEL selector);
int moon_monitor(id self, SEL selector, int flash, int hdr, int quality, int night);
void moon_post(id self, SEL selector, id name, id payload);
id moon_ranges(id self, SEL selector);
void moon_stream(id self, SEL selector, int night);
#endif

/* SPDX-License-Identifier: BSD-2-Clause */
/* S10 port, round 177: iOS's side of Live Photos (camera_live.c); what is reckoned is camera_live.h's */
#ifndef CAMERA_LIVE_IOS_H
#define CAMERA_LIVE_IOS_H

#include <CoreMedia/CoreMedia.h>
#include <objc/runtime.h>
#include <stdbool.h>

#define LIVE_NOTICE     "org.hakios.camera.live"        /* its state is 1 where Live Photos are offered (userspace/b2l-camera-app.h) */

/* whether they are, by what is known of a film's sound (film_sound.h's letter); then the same answer to all who ask */
void hakios_camera_live_decide(char sound);
bool hakios_camera_live(void);
/* a session with the film is about to be built */
void hakios_camera_live_asked(void);
/* frames are being put aside for one */
bool hakios_camera_live_runs(void);

/* the methods, for camera27.c's table */
extern IMP live_original_squeeze, live_original_open;
CMSampleBufferRef live_squeeze(id self, SEL selector, CMSampleBufferRef frame);
CMSampleBufferRef live_open(id self, SEL selector, CMSampleBufferRef frame);
#endif

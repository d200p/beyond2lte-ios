/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * How the Galaxy S10's four image sensors see colour, as Samsung publishes it for the app that develops their raw files:
 * the COLOR_MATRIX and FORWARD_MATRIX tables of ExynosCameraSizeTable2L4_WQHD.h, 3J1.h, 3P9.h and 3M3.h in
 * android_hardware_samsung_slsi-linaro_camera (Copyright 2017, The Android Open Source Project, under the Apache License,
 * Version 2.0; docs/third-party.md). Changed: only the numbers, in one table.
 *
 * As DNG has them: what the sensor gives for a colour of CIE XYZ, and the XYZ (under D50) of what it gives once white is
 * white, each under daylight (D65) and under a filament lamp (standard A); all in 1/1024ths, by rows.
 */
#ifndef CAMERA_SENSORS_H
#define CAMERA_SENSORS_H

#include <stdint.h>

struct sensor_colour {
	uint32_t        sensor;                 /* hakios.camera.h's number */
	int16_t         from_xyz[2][9], to_xyz[2][9];
};

static const struct sensor_colour sensor_colours[] = {
	{ 1,    /* the wide camera's S5K2L4 */
	  { { 661, -62, -110, -564, 1477, 77, -184, 445, 495 }, { 1207, -455, -172, -488, 1522, 107, -82, 314, 713 } },
	  { { 759, 5, 223, 292, 732, 0, 13, -494, 1325 }, { 655, 68, 265, 186, 810, 28, -34, -821, 1700 } } },
	{ 2,    /* the front one's S5K3J1 */
	  { { 624, -65, -109, -559, 1457, 91, -153, 393, 520 }, { 1327, -530, -291, -611, 1691, 12, -98, 305, 727 } },
	  { { 748, 23, 217, 290, 749, -15, 0, -418, 1263 }, { 622, 63, 302, 208, 720, 95, -15, -683, 1543 } } },
	{ 3,    /* the ultra-wide one's S5K3P9 */
	  { { 661, -62, -110, -564, 1477, 77, -184, 445, 495 }, { 1207, -455, -172, -488, 1522, 107, -82, 314, 713 } },
	  { { 759, 5, 223, 292, 732, 0, 13, -494, 1325 }, { 655, 68, 265, 186, 810, 28, -34, -821, 1700 } } },
	{ 4,    /* the telephoto's S5K3M3 */
	  { { 593, 78, -118, -491, 1412, 72, -137, 417, 428 }, { 1032, -174, -276, -442, 1495, 39, -76, 333, 614 } },
	  { { 893, -200, 294, 317, 697, 10, -16, -557, 1418 }, { 750, -150, 387, 186, 748, 90, -55, -987, 1887 } } },
};

#endif

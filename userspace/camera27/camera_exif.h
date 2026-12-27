/* SPDX-License-Identifier: BSD-2-Clause
 * What a photograph's file says of how it was taken (round 167). iOS writes ISO, aperture and focal length from four values
 * of the frame's metadata that nobody gave, so that the photographs had none and "iPhone 16 Pro Max back camera" went without
 * its lens; and the stops asked for as they are, where they came with 256 for none: "256 EV" in every file.
 *
 * The lenses are the S10's own, as Samsung's camera writes them. The sensors' ISO without any gain is 50, as there.
 * Nothing but C's own types: tests/test_camera_exif.py compiles this file as it is.
 */
#ifndef CAMERA_EXIF_H
#define CAMERA_EXIF_H
#include <math.h>
#include <stdint.h>

#define EXIF_ISO_OF_NO_GAIN     50.0

struct exif_lens {
	double millimetres, f_number;
	int on_35mm;            /* the lens that sees as much on 35 mm film */
};

/* by the sensor the frame came from: 1 wide, 2 front, 4 telephoto, any other the ultra-wide */
static inline struct exif_lens
exif_lens(uint32_t sensor, uint32_t aperture_tenths)
{
	static const struct exif_lens wide = { 4.32, 1.5, 26 }, front = { 3.32, 1.9, 26 }, tele = { 6.0, 2.4, 52 }, ultra = { 1.8, 2.2, 13 };
	struct exif_lens l = sensor == 1 ? wide : sensor == 2 ? front : sensor == 4 ? tele : ultra;

	if (sensor == 1 && aperture_tenths == 24) {
		l.f_number = 2.4;       /* the two blades are closed */
	}
	return l;
}

static inline double
exif_iso(double gain)
{
	return EXIF_ISO_OF_NO_GAIN * (gain < 1 ? 1 : gain);
}

/* APEX: how bright the scene is, from what it took. */
static inline double
exif_brightness(double seconds, double f_number, double iso)
{
	return seconds > 0 && iso > 0 && f_number > 0 ? log2(f_number * f_number / seconds) - log2(iso / 3.125) : 0;
}

/* The stops asked for: 256 times two to them. */
static inline double
exif_stops(int bias)
{
	return bias > 0 ? log2(bias / 256.0) : 0;
}
#endif

/*
 * /dev/hakios-camera: the phone's wide camera for Darwin (boot-arg cam=5; the kernel's drivers/camera/hakios.camera.c,
 * whose bsd/sys/hakios.camera.h this is a copy of).
 *
 *   open()   the first one powers the sensor up and starts its frames (the sensor's mode: boot-arg
 *            cam_mode, else the module file's 4000x3000 one); the last close puts everything down
 *            again, and so does a second without a read.
 *   read()   waits (at most a second) for the newest frame not read yet: a struct
 *            hakios_camera_frame, then as many of the frame's bytes as the buffer has room for.
 *            A buffer of the header's size learns the frame's size and nothing else is copied.
 *            EIO when the camera has had a fault: it stays off for the rest of the run. (On the S10
 *            EAGAIN comes first, after a wait: not now, or that try failed and there is another.)
 *   write()  commands: a struct hakios_camera_command, then what it says follows.
 */
#ifndef _SYS_HAKIOS_CAMERA_H_
#define _SYS_HAKIOS_CAMERA_H_

#include <stdint.h>

#define HAKIOS_CAMERA_DEVICE           "/dev/hakios-camera"
#define HAKIOS_CAMERA_MAGIC            "RWFRAME1"

struct hakios_camera_frame {
	char            magic[8];       /* HAKIOS_CAMERA_MAGIC */
	uint32_t        header_bytes;   /* this structure's size: the frame's bytes follow */
	uint32_t        width, height;  /* pixels */
	uint32_t        stride;         /* bytes from one line to the next */
	uint32_t        format;         /* 1: MIPI RAW10, four pixels in five bytes */
	uint32_t        bayer;          /* the order of a 2x2 cell: 0 RGGB, 1 GRBG, 2 GBRG, 3 BGGR */
	uint32_t        black;          /* the black level, in 10-bit steps */
	uint64_t        sequence;       /* the frame's number since the sensor started, from 1 */
	uint64_t        time;           /* when the frame was done, in mach_absolute_time()'s units */
	uint32_t        exposure_lines; /* the exposure it was taken with, in lines ... */
	uint32_t        line_ns;        /* ... of this many nanoseconds */
	uint32_t        gain;           /* the sensor's analog gain register ... */
	uint32_t        gain_unity;     /* ... which is this for 1x */
	uint32_t        gain_max;       /* the most it may be given */
	uint32_t        frame_lines;    /* the frame's length in lines (frames a second: 1e9 / (frame_lines * line_ns)) */
	uint32_t        frame_lines_min; /* the mode's own length: the shortest frame */
	uint32_t        frame_lines_max; /* the longest frame it may be given */
	uint32_t        margin;         /* exposure_lines is at most frame_lines - margin */
	uint32_t        sensor;         /* which: 0 the macro, 1 the wide, 2 the front, 3 the ultra-wide, 4 the telephoto camera
	                                 * (HAKIOS_CAMERA_SENSOR_TELE: Star2's S5K3M3) */
	uint32_t        focus;          /* the lens's position, 0 (the furthest) to 1023: HAKIOS_CAMERA_NO_FOCUS where it has no motor
	                                 * (or it does not answer). S10 port, round 170: where it stood as the middle of this frame was
	                                 * exposed, and HAKIOS_CAMERA_FOCUS_MOVED with it if it did not stand still for that */
	uint32_t        lenses;         /* S10 port, round 144: the sensors that can be asked for now, bit n for sensor n; 0: not said */
	uint32_t        aperture;       /* S10 port, round 152: the iris it was taken with, in tenths (15: f/1.5; 24: f/2.4); 0: there is one
	                                 * aperture; HAKIOS_CAMERA_APERTURE_MOVES: neither, or not yet the exposure that goes with it */
	uint32_t        focus_far;      /* S10 port, round 152: where the lens stands for what is far, and for the nearest it can be */
	uint32_t        focus_near;     /* focused on, by its maker's measurement (both 0: not known) */
	uint32_t        whole;          /* S10 port, round 153: 2: this frame has every pixel of the sensor, where the others have one for four;
	                                 * 1: such frames can be asked for (HAKIOS_CAMERA_SENSOR, b 1); 0: they cannot */
	uint32_t        module_red;     /* S10 port, round 158: what this very module gives for its maker's white lamp, */
	uint32_t        module_blue;    /* in 1/4096ths of its green (both 0: not known) */
};

#define HAKIOS_CAMERA_NO_FOCUS 0xffffffffu
#define HAKIOS_CAMERA_FOCUS_MOVED 0x10000u
#define HAKIOS_CAMERA_APERTURE_MOVES 0xffffu
#define HAKIOS_CAMERA_SENSOR_ULTRA 3u   /* the ultra-wide's (S10 port) */
#define HAKIOS_CAMERA_SENSOR_TELE 4u    /* the telephoto camera's number in `sensor' and HAKIOS_CAMERA_SENSOR */

enum {
	HAKIOS_CAMERA_EXPOSURE = 1,    /* a: lines, b: gain, c: frame lines (0: the shortest that holds the exposure) */
	HAKIOS_CAMERA_KEEP = 2,        /* a picture for the host: a width, b height, c stride, d format (1 the frame's RAW10, 2 NV12,
	                                 * 3 BGRA); bytes follow */
	HAKIOS_CAMERA_SENSOR = 3,      /* another sensor: a which (as in the frames' header), b its mode (~0: the usual one; S10 port,
	                                 * round 153: 1 every pixel -- of the sensor that is on already, that is a tenth of a second);
	                                 * the frames stop, everything goes down, and the next read starts the other one */
	HAKIOS_CAMERA_FOCUS = 4,       /* the lens to a: 0 (the furthest) to 1023, from the next frame or so. The Galaxy S9's
	                                 * front camera (boot-arg cam_af=4, hakios.ak737x.c) also takes a =
	                                 * HAKIOS_CAMERA_NO_FOCUS: the kernel's own search by contrast, at once, on a window:
	                                 * with b not 0 its middle is c across and d down, in 1024ths of the picture as read
	                                 * (a tap); with b 0, the picture's middle */
	HAKIOS_CAMERA_APERTURE = 5,    /* S10 port: the iris to a (15, 24), and the exposure that goes with it: b lines, c gain (0: as it is) */
	HAKIOS_CAMERA_RATE = 6,        /* S10 port, round 177: a: 60 frames a second in the viewfinder's mode, or 30, as it begins */
};

struct hakios_camera_command {
	uint32_t        command;
	uint32_t        bytes;          /* of what follows this structure */
	uint32_t        a, b, c, d;
};

#endif /* _SYS_HAKIOS_CAMERA_H_ */

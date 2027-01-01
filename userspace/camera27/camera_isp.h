/*
 * What the phone's ISP would do with the cameras' RAW10 frames, done by the processor instead
 * (src/camera_isp.c): the levels of a frame, the exposure for the next ones (AE), the white balance
 * (AWB), and a picture: each 2x2 Bayer cell one pixel of colour, scaled to the size asked for, or
 * every pixel (bilinear demosaic) at the sensor's own size; lens shading (a grid of gains per
 * colour), the white balance's and AE's gains, a colour matrix, a gamma; as 8-bit YCbCr 4:2:0 (NV12,
 * full range: CoreVideo's 420f, or video range: 420v) or BGRA.
 */
#ifndef CAMERA_ISP_H
#define CAMERA_ISP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "camera_white.h"
#include "hakios.camera.h"

/*
 * Lens shading: a gain for each colour at each point of a grid laid over the sensor (corners on its
 * corners), between the points bilinear. Off until it is given one (isp_lsc_from_flat(), isp_tune()).
 */
#define LSC_W           17
#define LSC_H           13
struct isp_lsc {
	bool            on;
	float           gain[3][LSC_H][LSC_W];
};

struct isp_stats {
	double          mean[3];        /* R, G, B above black, in 10-bit steps */
	double          bright;         /* the level of green that 1 % of the cells are above */
	uint32_t        hist[64];       /* green above black, 16 steps a bin */
	uint32_t        cells;
	/*
	 * Red over green and blue over green, lens-shaded, each cell's counted once however bright it is:
	 * the mean of the cells none of whose colours is near white or near black, and of those of them
	 * that are grey or nearly with the white balance as it is.
	 */
	double          grey[2], neutral[2];
	uint32_t        grey_cells, neutral_cells;
	/*
	 * With the sensor's own colours known (isp_own_tuning()), the nearly grey ones are those that would be grey under some
	 * light, and here by which: their weight (a bright one's up to four times a dark one's), and red's and blue's over green.
	 */
#define GREY_PLACES     34              /* three to a step of the reference lights */
	float           at[GREY_PLACES], at_grey[GREY_PLACES][2];
	double          spot;           /* green's mean in AE's window (isp->ae_window), when it is a small one */
	uint32_t        spot_cells;     /* (0: it is not) */
	/*
	 * For the tone (isp_tone(), round 152), green as the picture has it, the lens's shading put right, 1 being white: the mean of
	 * its logarithm, the middle counting for more; that of AE's window; around each point of the shading's grid; and the
	 * level that one cell in 150 is darker than.
	 */
	float           key, spot_key, around[LSC_H][LSC_W], low;
};

/*
 * A camera's colour tuning, as tools/camtuning.py makes it out of the camera's tuning file of Android's
 * camera stack: colour matrices and lens shading grids, each per range of the scene's light (a lux
 * index, Qualcomm's measure: higher is darker) and within that per range of the light's colour
 * temperature.
 */
#define TUNE_LIGHTS     6
#define TUNE_CCTS       6
struct isp_tune_set {
	uint32_t        lights;
	struct {
		float           lux_from, lux_to;
		uint32_t        ccts;
		float           cct_from[TUNE_CCTS], cct_to[TUNE_CCTS];
		const float     *v[TUNE_CCTS];  /* a matrix by rows (9), or R, Gr, Gb and B grids (4 x 13 x 17) */
	} light[TUNE_LIGHTS];
};
struct isp_tuning {
	struct isp_tune_set ccm, lsc;
	/*
	 * The white balance's reference lights, from the bluest to the reddest: each as the sensor sees a
	 * grey under it (red over green, blue over green), and the colour temperature its tables are
	 * picked by (tools/camtuning.py). Between them, the line the white balance keeps to.
	 */
	uint32_t        refs;
	float           ref[16][3];
	void            *file;
	/*
	 * Or made here, from how the sensor sees colour (isp_own_tuning(), S10 port, round 149): no tables then, but the matrix to
	 * linear sRGB under daylight and under a filament lamp; and for each step of 1/32 of red over green and of blue over
	 * green, where on the line of the lights such a cell would be a grey (GREY_PLACES: nowhere near it).
	 */
	bool            own;
	float           to_srgb[2][9];
	uint8_t         place[64][64];
};

/*
 * Several frames made one (isp_merge(), camera_merge.h): the sites' levels above black, and for every 8 of them each way the square
 * of the noise that is left, over what one frame is reckoned to have.
 */
#define ISP_MERGE_MOST  6
struct isp_merged {
	int             width, height, tiles_w, tiles_h;
	float           *mosaic, *less;
	float           mean, noise;    /* less's mean; the noise measured, over the reckoned (its square) */
	float           per, reading;   /* one frame's, measured: its square for each step of the level, and what is there at none */
	unsigned        frames;
	float           times;          /* how many times the sensor's white it goes up to (1: no darker frame is in it) */
	int             moved;          /* sites, the furthest of the picture's middle */
	/*
	 * The frames it is made of, the one it looks like first, as they are (until the photograph is made nobody may free their bytes), and
	 * where each tile of 32 sites of the first is on them, to a part of a site: camera_super.h (parts 0: there is nothing for it).
	 */
	struct isp_part {
		const struct hakios_camera_frame *f;
		const uint8_t   *raw;
		float           times;          /* what makes it as bright as the first */
		const float     *moved;         /* across and down, for each tile (NULL: nowhere) */
	} part[ISP_MERGE_MOST];
	unsigned        parts;
	int             parts_w, parts_h;       /* how many tiles */
	uint32_t        *tally;         /* of blocks: with something in them; changed; and of frames that had no say in such a one */
};

struct isp_look;
struct isp {
	const struct isp_look *look;    /* a photograph's own black, contrast and sharpness: isp_look() (NULL: none, as before round 170) */
	const struct isp_merged *merged;        /* the photograph is made of this and not of the frame's own bytes (NULL: it is) */
	float           wb[3];          /* the white balance's gains, green 1 */
	float           range;          /* a photograph: its white is so many times the sensor's (0 as 1): isp_range() */
	float           digital;        /* more gain, for what AE cannot reach with the sensor's */
	float           zoom;           /* the picture is the middle 1/zoom of the sensor each way (1: the whole of it) */
	float           cut;            /* a moving picture held steady (camera_steady.h): it shows so many times less each way (0 as 1) ... */
	float           aside[2];       /* ... from so many cells to the right and down of the middle; a photograph has neither */
	float           lens_zoom;      /* the lens's own over the camera's (the telephoto for the back camera: 2; 0 as 1) */
	bool            turned;         /* the picture turned half round (a sensor mounted the other way up) */
	float           ccm[3][3];      /* the colour matrix, camera RGB (white balanced) to linear sRGB; rows sum to 1 */
	struct isp_lsc  lsc;
	uint8_t         gamma[4096];    /* linear (959 above black is 3836) to 8 bits, sRGB's curve (isp_tone()'s) */
	float           srgb[4096];     /* that curve alone, 0 to 255 */
	float           detail;         /* how much of what only single pixels show the preview gets (isp_init(): 1.2; 0: none) */
	/* the tone (isp_tone()): the curve, 0 to 255 with what is after the point; what it was made of; the darker places' own gain */
	float           curve[4097], logs[1024];
	float           cct;            /* of its white, once its tuning is not with it any more (a photograph's) */
	struct isp_toned {
		float           power;          /* the levels to this power: 1 none, 0.5 the most */
		float           most;           /* and no level by more than this */
		float           black;          /* what is black */
	} tone, toned;                          /* now, and in the table as it is (power 0: isp_init()'s) */
	float           local[LSC_H][LSC_W];
	float           corner[2];      /* the lens's shading: 1 + [0] r^2 + [1] r^4, r 1 in the corner */
	/* and by its maker's measurement, where that is to be had (camera_shade.h; NULL: the estimate above): for the larger aperture, for the smaller */
	const struct isp_shade {
		unsigned        tables;
		struct {
			float           gain[3][LSC_H][LSC_W];
			float           corner[2];      /* (the nearest to it that is written so) */
		} table[2];
	} *shade;
	bool            iris;           /* it is the lens with two apertures ... */
	uint32_t        aperture;       /* ... and this one is in force, in tenths (0: not known) */
	uint32_t        iris_rest;      /* frames until it may be moved again */
	uint32_t        asked_lines, asked_gain, asked_frame_lines;     /* what AE asked for last */
	bool            asked;
	uint32_t        unseen;         /* frames since then that did not have it */
	double          beat_ns;                /* a lamp on the mains: 10 ms at 50 Hz, 8.33 at 60; 0: not minded */
	uint32_t        max_frame_lines;        /* the longest frame AE may ask for (0: twice the shortest) */
	uint32_t        least_lines, least_ns;  /* the shortest frame that the exposure was shared out for, and its lines' length */
	/* what the camera app wants of AE */
	float           bias;           /* the pictures so many times as bright as AE would have them (0: as 1) */
	float           ae_window[4];   /* what is to be well lit, in fractions of the frame (x0, y0, x1, y1; all 0: all of it) */
	bool            ae_locked;      /* the exposure stays; only the bias still changes it */
	/* what is told of it */
	bool            ae_stable;      /* the last frame is as bright as it should be, or as it can be */
	bool            ae_at_limit;    /* it should be brighter or darker than the sensor can */
	/* AE's own */
	float           bias_had;       /* the bias in what was asked for last */
	double          asked_total;    /* that exposure, all of its gains with it */
	double          held;           /* held back so much for what is bright in the picture, at no bias */
	double          lacks;          /* the last picture should have been so many times as bright (0: not known) */
	struct isp_tuning *tuning;              /* isp_load_tuning()'s or isp_own_tuning()'s, or none */
	float           module[2];      /* red and blue over green that this very module gives for its maker's lamp (0: not known): for isp_own_tuning() */
	bool            white;          /* the white balance has been set by a frame (until then: the first one's whole) */
	struct white_rest settled;      /* camera_white.h (round 167) */
	bool            guessed;        /* no frame had light enough to say it whole yet: some of what they say */
	float           light;          /* the light another lens has just seen, in mired (0: none): isp_light() */
	float           light_room;     /* and how far from it this one may go, more with every frame */
	float           daylight;       /* 0 to 1: how sure it is, by the light there is, that it is daylight (the white balance's) */
};

void isp_init(struct isp *isp);
/* the tone for the frame's levels, its gain over the least and its lux index (higher: darker): each frame, after isp_ae() */
void isp_tone(struct isp *isp, const struct isp_stats *s, float gain, float lux);
/*
 * A colour matrix and a lens shading for a sensor without tables of its own: the matrix is the sensor's (isp_own_tuning()) for the
 * light the white balance is at, or what is typical of a phone's; gain: the frame's over the least.
 */
void isp_general(struct isp *isp, float gain);
/* the lens's shading that is made up for now, as 1 + [0] r^2 + [1] r^4 */
void isp_corner(const struct isp *isp, float corner[2]);
/*
 * How sharp the picture is in a part of the frame (fractions of it, x0 < x1, y0 < y1): the squares of
 * green's steps between neighbouring blocks of 4x4 cells, over green's level squared -- higher is sharper,
 * the same scene at any exposure the same; and green's mean level there (level, may be NULL).
 */
float isp_sharpness(const struct hakios_camera_frame *f, const uint8_t *raw, float x0, float y0, float x1, float y1, uint32_t block, float *level);
/* the levels, from every 4th cell of every 4th pair of lines (with the processor's lens shading and white balance, if isp) */
void isp_measure(const struct isp *isp, const struct hakios_camera_frame *f, const uint8_t *raw, struct isp_stats *s);
/*
 * The exposure for the frames to come: true, and the command filled in, when it should change. By the mean of the picture,
 * held back where something in it is bright; by a small window's more than by the rest (a tap), and then not held back. A
 * change of the bias goes in at once and whole, also with AE locked: how much more light it is, is known without looking.
 */
bool isp_ae(struct isp *isp, const struct hakios_camera_frame *f, const struct isp_stats *s, struct hakios_camera_command *c);
/*
 * The iris (S10 port, round 152), after isp_ae(): true when it is to be moved, `c' the command for it and the exposure that keeps the
 * picture as bright.
 */
bool isp_iris(struct isp *isp, const struct hakios_camera_frame *f, struct hakios_camera_command *c);
/*
 * The white balance: grey world -- of the nearly grey, when enough is -- kept to the line of the
 * tuning's reference lights when there is one, a little of the way at a time.
 */
void isp_awb(struct isp *isp, const struct isp_stats *s);
/*
 * The lens starts (S10 port, round 153): under the light, a colour temperature, that another lens on the same side has just seen, or
 * this one itself, and no further from it than `room' mired to begin with.
 */
void isp_light(struct isp *isp, float cct, float room);
/*
 * A picture of the frame, width x height, of the sensor's middle part with the picture's proportions
 * (rows from first_row to end_row only, for doing it in pieces). NV12: y and uv planes, full range (420f) or video
 * range (420v); BGRA: y only.
 */
void isp_render_nv12(const struct isp *isp, const struct hakios_camera_frame *f, const uint8_t *raw, uint8_t *y, size_t y_stride,
    uint8_t *uv, size_t uv_stride, uint32_t width, uint32_t height, uint32_t first_row, uint32_t end_row, bool video_range);
/*
 * Round 179: a moving picture for a film in HDR, of ten bits a sample (P010: 'x420', or 'xf20' without `video_range'), HLG, in BT.2020's
 * primaries and matrix, or in P3's primaries and BT.709's matrix. isp_hlg_make(), before each picture: the matrix, and the curve when the
 * tone has changed (true). isp_render_hlg(): strides in bytes; false when there was no memory for it.
 */
struct isp_hlg {
	bool            made, p3, video_range;
	struct isp_toned toned;         /* the tone it is made of */
	float           m[3][3];        /* the colour matrix, camera RGB to the film's, linear */
	int32_t         y[3], cb[3], cr[3], zero;
	uint16_t        code[4096];     /* a level of isp->gamma's scale as HLG, 0 to 4095 */
	uint16_t        steep[4096];
};
bool isp_hlg_make(const struct isp *isp, bool p3, bool video_range, struct isp_hlg *h);
bool isp_render_hlg(const struct isp *isp, const struct isp_hlg *hlg, const struct hakios_camera_frame *f, const uint8_t *raw, uint8_t *y, size_t y_stride,
    uint8_t *uv, size_t uv_stride, uint32_t width, uint32_t height, uint32_t first_row, uint32_t end_row);
/* a camera closes: the memory isp_render_nv12() keeps from one picture to the next, given back; the next picture makes it again */
void isp_rest(void);
void isp_render_bgra(const struct isp *isp, const struct hakios_camera_frame *f, const uint8_t *raw, uint8_t *out, size_t stride,
    uint32_t width, uint32_t height, uint32_t first_row, uint32_t end_row);
/*
 * A photograph, width x height: every pixel of the sensor's part the picture shows (the zoom's, turned as the
 * moving pictures are), its noise lessened, sharpened, and scaled to the picture (camera_still.h); rows from first_row to
 * end_row (even), NV12.
 */
void isp_render_still_nv12(const struct isp *isp, const struct hakios_camera_frame *f, const uint8_t *raw, uint8_t *y,
    size_t y_stride, uint8_t *uv, size_t uv_stride, uint32_t width, uint32_t height, uint32_t first_row, uint32_t end_row,
    bool video_range);
/* RUN(n, context, work) does work(context, i) for all i below n, in any order, at once if it can */
typedef void isp_apply(size_t n, void *context, void (*work)(void *context, size_t i));
/* the whole of it: the same bytes, by as many at once as `run' has, each going on where it is (round 158) */
void isp_render_still(const struct isp *isp, const struct hakios_camera_frame *f, const uint8_t *raw, uint8_t *y, size_t y_stride,
    uint8_t *uv, size_t uv_stride, uint32_t width, uint32_t height, bool video_range, isp_apply *run);
/*
 * Frames of one sensor, the newest first, made one: NULL when there are not two that go together, or no memory. `*first' is
 * which of them it looks like: that one's header goes to isp_render_still_nv12() with it. isp_merged_free() when the photograph is made.
 *
 * `dark', `dark_raw' (or NULL): one more frame of the same scene with a shorter exposure, for what is white in the others.
 */
struct isp_merged *isp_merge(const struct hakios_camera_frame *const *f, const uint8_t *const *raw, unsigned frames,
    const struct hakios_camera_frame *dark, const uint8_t *dark_raw, isp_apply *run, unsigned *first);
/*
 * How many times as much light the frame `f' has as `d', by what is in the two (round 170); 0: there is nothing in them to tell it by.
 * Two of the same sensor, size and mode. `sure': it can be reckoned with; else it is about that.
 */
float isp_lighter(const struct hakios_camera_frame *f, const uint8_t *raw, const struct hakios_camera_frame *d, const uint8_t *dark_raw, bool *sure);
/* how many times the sensor's white a photograph of `merged' needs, 1 to 8; and the tone curve for that many (isp->range too) */
float isp_range(const struct isp *isp, const struct isp_merged *merged);
void isp_tone_range(struct isp *isp, float range);
/* is a darker frame worth taking for a photograph now, after a frame like this one: `c' the exposure for it */
bool isp_dark(const struct isp *isp, const struct hakios_camera_frame *f, const struct isp_stats *s, struct hakios_camera_command *c);
void isp_merged_free(struct isp_merged *merged);
/*
 * What a photograph of this frame (of isp->merged, where there is one) needs to look like one (camera_look.h), after isp_tone_range():
 * the curve gets its black, and what is given back goes into isp->look until the photograph is made. NULL: no memory, or too small.
 * `blur', `black' (or NULL): what was found, in hundredths of a site and in thousandths of the sensor's white.
 */
struct isp_look *isp_look(struct isp *isp, const struct hakios_camera_frame *f, const uint8_t *raw, int *blur, int *black);
void isp_look_free(struct isp_look *look);
/*
 * Lens shading measured from a frame of a flat field (a white sheet held over the lens, evenly lit):
 * each colour's level at each grid point (a block's mean) over the brightest of its own; false if
 * the frame is too dark or clipped for it. min_ratio: the darkest point's level over the brightest's.
 */
bool isp_lsc_from_flat(struct isp *isp, const struct hakios_camera_frame *f, const uint8_t *raw, float *min_ratio);
void isp_set_ccm(struct isp *isp, const float m[9]);
/* the tuning in PATH (tools/camtuning.py's) in place of the one there was: false, and none, if it is not one */
bool isp_load_tuning(struct isp *isp, const char *path);
/*
 * The tuning made from what the sensor's maker publishes of its colours (camera_sensors.h), in place of the one there was: false,
 * and none, for a sensor that is not there. The white balance is brought to the new sensor's at the light it was at.
 */
bool isp_own_tuning(struct isp *isp, uint32_t sensor);
/* the colour matrix and lens shading for a scene of this lux index and colour temperature, from the tuning's tables */
void isp_tune(struct isp *isp, float lux_index, float cct);
/* the colour temperature the white balance is at, by the tuning's reference lights (0: there are none) */
float isp_cct(const struct isp *isp);

#endif

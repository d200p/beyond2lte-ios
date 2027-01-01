#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""What the Camera app is told about the phone's cameras (userspace/b2l-camera-app.h): the answers for every set of lenses,
the variables' types respected, and the count of starts that ended early. With the real Objective-C runtime it is tried in
tests/test_kbd_library.py, on a Mac."""
from pathlib import Path
import re, subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
C = r'''
#define B2L_CAMERA_APP_HOST
#include "@ROOT@/userspace/b2l-camera-app.h"
#undef assert
#define assert(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); return 1; } } while (0)
static union { unsigned char b; double d; int64_t q; uint8_t bytes[16]; } at;
static const struct camera_app_field *field(const char *name) {
	for (unsigned i = 0; i < CAMERA_APP_FIELDS; i++) if (!strcmp(camera_app_fields[i].name, name)) return &camera_app_fields[i];
	return NULL;
}
static int told(const char *name, unsigned lenses) {
	const struct camera_app_field *f = field(name);
	const char type[2] = { f->type, 0 };
	memset(&at, 0xa5, sizeof(at));
	return camera_app_write(f, lenses, type, &at);
}
int main(void) {
	const unsigned all = CAMERA_WIDE | CAMERA_FRONT | CAMERA_ULTRA | CAMERA_TELE;
	assert(CAMERA_APP_FIELDS < 32);
	/* four cameras */
	assert(told("_backCameraSupported", all) && at.b == 1 && at.bytes[1] == 0xa5);
	assert(told("_backTelephotoSupported", all) && at.b == 1);
	assert(told("_superWideDisplayZoomFactor", all) && at.d == 0.5 && at.bytes[8] == 0xa5);
	assert(told("__backTripleCameraPhotoModeMaximumZoomFactor", all) && at.d == 20);
	assert(told("_backTelephotoFocalLengthDisplayValue", all) && at.q == 52 && at.bytes[8] == 0xa5);
	/* the two of before: neither buttons nor lenses that are not there */
	assert(told("_backCameraSupported", 6) && told("_frontCameraSupported", 6) && told("__backPhotoModeMaximumZoomFactor", 6) && at.d == 5);
	assert(!told("_backSuperWideSupported", 6) && at.b == 0xa5 && !told("_zoomPlatterSupported", 6) && !told("_backTelephotoSupported", 6));
	/* one of the two gone: its own answers only */
	assert(!told("_backTelephotoSupported", 0xe) && told("_backSuperWideSupported", 0xe) && !told("__backTripleCameraPhotoModeMaximumZoomFactor", 0xe));
	assert(!told("_backSuperWideSupported", 0x16) && told("__backDualPhotoModeMaximumZoomFactor", 0x16) && at.d == 10);
	/* no wide one: no longer or shorter one either, they are reached from it */
	assert(!told("_backTelephotoSupported", CAMERA_TELE | CAMERA_FRONT) && told("_frontCameraSupported", CAMERA_FRONT));
	/* holding the shutter: only taken away, and only where nothing is recorded */
	assert(!told("_longPressVideoCaptureFromPhotoModeSupported", all) && told("_longPressVideoCaptureFromPhotoModeSupported", all | CAMERA_STILLS) && at.b == 0);
	/* night: only where its photographs are made, and the outer two lenses together */
	assert(!told("_backNightModeSupported", all) && !told("_frontNightModeSupported", all) && !told("__backSuperWideTeleNightModeSupported", all));
	assert(told("_backNightModeSupported", all | CAMERA_NIGHT) && at.b == 1 && told("_frontNightModeSupported", all | CAMERA_NIGHT) && told("__backSuperWideTeleNightModeSupported", all | CAMERA_NIGHT));
	assert(!told("__backSuperWideTeleNightModeSupported", 6 | CAMERA_NIGHT) && !told("_frontNightModeSupported", CAMERA_WIDE | CAMERA_NIGHT));
	/* Live Photos: only where cameracaptured said so, and not for a camera that is not there */
	assert(!told("_backLivePhotoSupported", all) && !told("_frontLivePhotoSupported", all | CAMERA_NIGHT));
	assert(told("_backLivePhotoSupported", all | CAMERA_LIVE) && at.b == 1 && told("_frontLivePhotoSupported", all | CAMERA_LIVE) && !told("_frontLivePhotoSupported", CAMERA_WIDE | CAMERA_LIVE));
	/* films of sixty: only what cameracaptured said, and for each of the app's cameras by itself (3 is the telephoto, 4, 6 and 7 are of more lenses) */
	assert(!told("_back1080pMaxFPS", all | CAMERA_LIVE) && told("_back1080pMaxFPS", all | CAMERA_SIXTY) && at.q == 60);
	for (long d = -1; d < 16; d++) {
		assert(camera_app_sixty(CAMERA_WIDE | CAMERA_ULTRA, d) == (d == 0 || d == 2 || d == 5));
		assert(camera_app_sixty(CAMERA_WIDE, d) == (d == 0 || d == 2) && !camera_app_sixty(0, d) && !camera_app_sixty(CAMERA_TELE | CAMERA_FRONT, d));
	}
	/* films in HDR: of every camera there is, and never for who has not chosen them unless that is asked for */
	assert(!told("_HDR10BitVideoSupported", all | CAMERA_SIXTY) && told("_HDR10BitVideoSupported", all | CAMERA_HDR) && at.b == 1 && at.bytes[1] == 0xa5);
	assert(camera_app_hdr(all, 0x1e) && camera_app_hdr(6, 0x1e | CAMERA_FILMS_UNASKED) && !camera_app_hdr(all, 0xe) && !camera_app_hdr(all, 0) && !camera_app_hdr(CAMERA_FRONT, 0x1e) && !camera_app_hdr(0, 0));
	assert(!camera_app_hdr_next(all, 0, 0x1e, 1) && camera_app_hdr_next(all, 1, 0x1e, 1) && !camera_app_hdr_next(all, 1, 0x1e, 0) && camera_app_hdr_next(all, 0, 0x1e | CAMERA_FILMS_UNASKED, 1) && !camera_app_hdr_next(all, 0, 0x1e | CAMERA_FILMS_UNASKED, 0));
	/* taken back while the app is open: no more of them, whatever was chosen */
	assert(!camera_app_hdr_next(all, 1, 0, 1) && !camera_app_hdr_next(all, 1, CAMERA_FILMS_UNASKED, 1) && !camera_app_hdr_next(all | CAMERA_HDR, 1, 0, 1));
	/* the lenses say the same thing twice: what the buttons show is what the switch-over is */
	assert(field("_telephotoDisplayZoomFactor")->value == field("__backDualCameraSwitchOverZoomFactor")->value);
	assert(field("__backWideDualCameraSwitchOverZoomFactor")->value * field("_superWideDisplayZoomFactor")->value == 1);
	/* another type than was read: nothing is written */
	for (unsigned i = 0; i < CAMERA_APP_FIELDS; i++) {
		static const char *const others[] = { "f", "i", "", "BB", "{CGSize=dd}" };
		memset(&at, 0xa5, sizeof(at));
		for (unsigned t = 0; t < 5; t++) assert(!camera_app_write(&camera_app_fields[i], ~0u, others[t], &at));
		assert(!camera_app_write(&camera_app_fields[i], ~0u, NULL, &at));
		for (unsigned b = 0; b < 16; b++) assert(at.bytes[b] == 0xa5);
	}
	/* the marks */
	assert(camera_app_tries("ABCD 2\n", "ABCD") == 2 && camera_app_tries("ABCD 0", "ABCD") == 0 && camera_app_tries("ABCD 9\n", "ABCD") == 9);
	assert(camera_app_tries("ABCE 2\n", "ABCD") == 0 && camera_app_tries("ABCD2", "ABCD") == 0 && camera_app_tries("ABCD x", "ABCD") == 0);
	assert(camera_app_tries("", "ABCD") == 0 && camera_app_tries("ABCD", "ABCD") == 0 && camera_app_tries(" 3", "") == 0);
	puts("the Camera app is told the lenses that are there, each answer in a variable of its own type, no more than three early ends");
	return 0;
}
'''
sensors = (ROOT / 'userspace/camera27/hakios.camera.h').read_text(encoding='utf-8')
header = (ROOT / 'userspace/b2l-camera-app.h').read_text(encoding='utf-8')
# the wide one is 1 and the front one 2 there too (camera_device.c's table); the other two have names
for ours in ('ULTRA', 'TELE'):
    n = re.search(rf'#define HAKIOS_CAMERA_SENSOR_{ours} (\d+)u', sensors)
    assert n and re.search(rf'#define CAMERA_{ours}\s+\(1u << {n.group(1)}\)', header), f'CAMERA_{ours} is not its sensor'
films = (ROOT / 'userspace/camera27/camera_films.h').read_text(encoding='utf-8')
assert '#define FILMS_NOTICE    "org.hakios.camera.films"' in films and '#define CAMERA_FILMS_NOTICE "org.hakios.camera.films"' in header
assert '#define FILMS_UNASKED   (1u << 16)' in films and '#define CAMERA_FILMS_UNASKED (1u << 16)' in header
with tempfile.TemporaryDirectory() as tmp:
    source, exe = Path(tmp) / 'test_camera_app.c', Path(tmp) / 'test_camera_app'
    source.write_text(C.replace('@ROOT@', ROOT.as_posix()), encoding='utf-8')
    subprocess.run(["cc", "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", str(source), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)

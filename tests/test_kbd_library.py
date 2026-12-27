#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Load the library that goes into every app (userspace/b2l-kbd.c) into real programs, on a Mac.

Build 115 compiled without a warning and ended every app at its start: one of its
callbacks used the Objective-C runtime while the runtime was locked, which only a
real runtime shows. So here it is inserted as the kernel does it, into a program
that has none of the classes it looks for and loads frameworks later, and into
one that has them all.
"""
from pathlib import Path
import os, subprocess, sys, tempfile
ROOT = Path(__file__).resolve().parents[1]
if sys.platform != 'darwin':
    print('keyboard library: skipped, not on a Mac')
    sys.exit(0)

# An app without the classes: frameworks with thousands of them come after the start.
PLAIN = r'''
#import <Foundation/Foundation.h>
#include <dlfcn.h>
int main(void) {
	@autoreleasepool {
		if (!dlopen("/System/Library/Frameworks/AppKit.framework/AppKit", RTLD_NOW)) return 2;
		if (!dlopen("/System/Library/Frameworks/WebKit.framework/WebKit", RTLD_NOW)) return 3;
		[[NSRunLoop mainRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.5]];
		puts("plain ok");
	}
	return 0;
}
'''

# SpringBoard, as far as the library knows it.
CLASSES = r'''
#import <Foundation/Foundation.h>
#undef assert
#define assert(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
typedef struct { double top, left, bottom, right; } Insets;
#define PROVIDER(name, base, r) \
@interface name : base @end \
@implementation name - (Insets)additionalEdgeInsetAdjustments { return (Insets){1, 2, 3, r}; } @end
PROVIDER(STUIStatusBarVisualProvider_DynamicSplit, NSObject, 4)
PROVIDER(STUIStatusBarVisualProvider_DynamicSplitSmallIsland, STUIStatusBarVisualProvider_DynamicSplit, 5)
@interface STUIStatusBarVisualProvider_DynamicSplitMediumSmallIsland : STUIStatusBarVisualProvider_DynamicSplit @end
@implementation STUIStatusBarVisualProvider_DynamicSplitMediumSmallIsland @end

static int calls, p3_calls;
@interface CUICatalog : NSObject @end
@implementation CUICatalog
- (id)_resolvedRenditionKeyFromThemeRef:(const void *)theme withBaseKey:(id)base scaleFactor:(double)scale
    deviceIdiom:(long)idiom deviceSubtype:(unsigned long)subtype displayGamut:(long)gamut layoutDirection:(long)direction
    sizeClassHorizontal:(long)h sizeClassVertical:(long)v memoryClass:(unsigned long)memory graphicsClass:(unsigned long)graphics
    graphicsFallBackOrder:(id)go deviceSubtypeFallBackOrder:(id)so locale:(id)locale adjustRenditionKeyWithBlock:(id)block {
	calls++;
	assert(theme == (void *)0x11 && scale == 3.0 && idiom == 12 && subtype == 13 && direction == 14 && h == 15 && v == 16);
	assert(memory == 17 && graphics == 18 && [go isEqual:@"go"] && [so isEqual:@"so"] && [locale isEqual:@"it"] && [block isEqual:@"b"]);
	if ([base isEqual:@"both"]) return gamut ? @"P3" : @"sRGB";
	if ([base isEqual:@"wide"]) { p3_calls += gamut == 1; return gamut == 1 ? @"P3" : nil; }
	return nil;
}
@end
static id find(id base, long gamut) {
	calls = 0;
	return [[CUICatalog new] _resolvedRenditionKeyFromThemeRef:(void *)0x11 withBaseKey:base scaleFactor:3.0 deviceIdiom:12
	    deviceSubtype:13 displayGamut:gamut layoutDirection:14 sizeClassHorizontal:15 sizeClassVertical:16 memoryClass:17
	    graphicsClass:18 graphicsFallBackOrder:@"go" deviceSubtypeFallBackOrder:@"so" locale:@"it" adjustRenditionKeyWithBlock:@"b"];
}
int main(void) {
	@autoreleasepool {
		[[NSRunLoop mainRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.2]];
		/* what is found stays, what is not is looked for once more in P3 */
		assert([find(@"both", 0) isEqual:@"sRGB"] && calls == 1);
		assert([find(@"both", 1) isEqual:@"P3"] && calls == 1);
		assert([find(@"wide", 0) isEqual:@"P3"] && calls == 2 && p3_calls == 1);
		assert(find(@"none", 0) == nil && calls == 2);
		assert(find(@"none", 1) == nil && calls == 1);
		assert(find(nil, 0) == nil && calls == 1);
		Insets a = [[STUIStatusBarVisualProvider_DynamicSplit new] additionalEdgeInsetAdjustments];
		Insets b = [[STUIStatusBarVisualProvider_DynamicSplitSmallIsland new] additionalEdgeInsetAdjustments];
		Insets c = [[STUIStatusBarVisualProvider_DynamicSplitMediumSmallIsland new] additionalEdgeInsetAdjustments];
		assert(a.top == 1 && a.left == 2 && a.bottom == 3 && a.right == 48 && b.right == 49 && c.right == 48);
		puts("classes ok");
	}
	return 0;
}
'''
# SpringBoard by name, with the five methods that take a frame rate (round 139); one has other arguments than known.
# A Mac has CADisplayLink and CAAnimation of its own in every program: the two have other names here, in the library too.
RATES = r'''
#import <Foundation/Foundation.h>
#undef assert
#define assert(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
typedef struct CAFrameRateRange { float minimum, maximum, preferred; } CAFrameRateRange;
static CAFrameRateRange got; static long got_fps; static unsigned got_reason;
@interface B2LDisplayLink : NSObject @end
@implementation B2LDisplayLink
- (void)setPreferredFrameRateRange:(CAFrameRateRange)r { got = r; }
- (void)setPreferredFramesPerSecond:(NSInteger)fps { got_fps = fps; }
@end
@interface B2LAnimation : NSObject @end
@implementation B2LAnimation - (void)setPreferredFrameRateRange:(CAFrameRateRange)r { got = r; } @end
@interface SBFFluidBehaviorSettings : NSObject @end
@implementation SBFFluidBehaviorSettings
- (void)setFrameRateRange:(CAFrameRateRange)r highFrameRateReason:(unsigned)why { got = r; got_reason = why; }
@end
@interface SBFAnimationSettings : NSObject @end
@implementation SBFAnimationSettings
- (void)setFrameRateRange:(CAFrameRateRange)r highFrameRateReason:(short)why { got = r; got_reason = (unsigned)why; }
@end
static bool is(float a, float b, float c) { return got.minimum == a && got.maximum == b && got.preferred == c; }
int main(void) {
	@autoreleasepool {
		const float top = RAISED ? 60 : 30, link = RAISED ? 60 : 15;
		B2LDisplayLink *l = [B2LDisplayLink new];
		[l setPreferredFrameRateRange:(CAFrameRateRange){15, 120, 15}]; assert(is(15, 120, link));
		[l setPreferredFrameRateRange:(CAFrameRateRange){10, 30, 0}]; assert(is(10, top, RAISED ? 60 : 0));
		[l setPreferredFrameRateRange:(CAFrameRateRange){80, 120, 120}]; assert(is(80, 120, 120));
		[l setPreferredFrameRateRange:(CAFrameRateRange){0, 0, 0}]; assert(is(0, 0, 0));
		[l setPreferredFramesPerSecond:30]; assert(got_fps == (long)top);
		[l setPreferredFramesPerSecond:0]; assert(got_fps == 0);
		[l setPreferredFramesPerSecond:120]; assert(got_fps == 120);
		[[B2LAnimation new] setPreferredFrameRateRange:(CAFrameRateRange){30, 30, 30}]; assert(is(30, top, top));
		[[SBFFluidBehaviorSettings new] setFrameRateRange:(CAFrameRateRange){15, 30, 30} highFrameRateReason:7];
		assert(is(15, top, top) && got_reason == 7);
		/* a method with other arguments keeps its own code */
		[[SBFAnimationSettings new] setFrameRateRange:(CAFrameRateRange){15, 30, 30} highFrameRateReason:9];
		assert(is(15, 30, 30) && got_reason == 9);
		puts("rates ok");
	}
	return 0;
}
'''
# The Camera app (round 148): the class as CameraUI has it, less what is not touched; a phone without the telephoto. One
# variable has another type here than on the phone, and is to be left alone.
CAMERA = r'''
#import <Foundation/Foundation.h>
#undef assert
#define assert(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
@interface CAMCaptureCapabilities : NSObject {
@public
	bool _backCameraSupported, _frontCameraSupported, _backSuperWideSupported, _backTelephotoSupported, _zoomPlatterSupported;
	bool _longPressVideoCaptureFromPhotoModeSupported, _backFlashSupported;
	double _superWideDisplayZoomFactor, _wideDisplayZoomFactor, _telephotoDisplayZoomFactor, __backPhotoModeMaximumZoomFactor;
	double __backWideDualCameraSwitchOverZoomFactor, __backTripleCameraPhotoModeMaximumZoomFactor;
	int __backWideDualPhotoModeMaximumZoomFactor;
	long long _backWideFocalLengthDisplayValue, _backTelephotoFocalLengthDisplayValue;
	long made_for;
}
- (instancetype)initWithHostProcess:(NSInteger)host;
- (BOOL)isSupportedMode:(NSInteger)mode withDevice:(NSInteger)device;
- (BOOL)zoomControlSupported;
@end
@implementation CAMCaptureCapabilities
- (instancetype)initWithHostProcess:(NSInteger)host {
	if (host < 0) return nil;
	if ((self = [super init])) {
		_telephotoDisplayZoomFactor = 1; __backPhotoModeMaximumZoomFactor = 1; __backTripleCameraPhotoModeMaximumZoomFactor = 1;
		_longPressVideoCaptureFromPhotoModeSupported = true; __backWideDualPhotoModeMaximumZoomFactor = 7; made_for = host;
	}
	return self;
}
- (BOOL)isSupportedMode:(NSInteger)mode withDevice:(NSInteger)device { return mode < 5 && (device == 2 ? _backCameraSupported : _backTelephotoSupported); }
- (BOOL)zoomControlSupported { return NO; }
@end
int main(void) {
	@autoreleasepool {
		CAMCaptureCapabilities *c = [[CAMCaptureCapabilities alloc] initWithHostProcess:3];
		assert([[CAMCaptureCapabilities alloc] initWithHostProcess:-1] == nil);
		assert(c != nil && c->made_for == 3 && !c->_backTelephotoSupported && !c->_backFlashSupported);
		assert(c->_telephotoDisplayZoomFactor == 1 && c->_backTelephotoFocalLengthDisplayValue == 0);
		assert(c->__backTripleCameraPhotoModeMaximumZoomFactor == 1 && c->__backWideDualPhotoModeMaximumZoomFactor == 7);
		assert(c->_backCameraSupported == TOLD && c->_frontCameraSupported == TOLD && c->_backSuperWideSupported == TOLD);
		assert(c->_zoomPlatterSupported == TOLD && c->_longPressVideoCaptureFromPhotoModeSupported);   /* Video is there (round 149): left as Apple has it */
		assert(c->_superWideDisplayZoomFactor == (TOLD ? 0.5 : 0) && c->_wideDisplayZoomFactor == (TOLD ? 1 : 0));
		assert(c->__backWideDualCameraSwitchOverZoomFactor == (TOLD ? 2 : 0) && c->__backPhotoModeMaximumZoomFactor == (TOLD ? 5 : 1));
		assert(c->_backWideFocalLengthDisplayValue == (TOLD ? 26 : 0) && [c zoomControlSupported] == (TOLD ? YES : NO));
		assert([c isSupportedMode:0 withDevice:2] == (TOLD ? YES : NO) && ![c isSupportedMode:0 withDevice:3]);
		assert([c isSupportedMode:1 withDevice:2] == (TOLD ? YES : NO) && [c isSupportedMode:4 withDevice:2] == (TOLD ? YES : NO));
		puts("camera ok");
	}
	return 0;
}
'''
# The time on a display that is off (round 167): the library's own drawing, with the Mac's CoreText.
CLOCK = r'''
#include "b2l-kbd.c"
int main(void)
{
	enum { W = 1440 };
	static uint8_t picture[W * AON_ROWS], moved[W * AON_ROWS];
	struct aon_ask ask = { 1, W, 0, 0 };
	int first[2] = { AON_ROWS, AON_ROWS }, last[2] = { -1, -1 }, left = W, right = -1, brightest = 0;

	if (!aon_find() || !aon_draw(picture, &ask)) return 2;
	for (int y = 0; y < AON_ROWS; y++) for (int x = 0; x < W; x++) if (picture[y * W + x] > 60) {
		const int line = y >= 125;      /* the date above, the time below */
		if (y < first[line]) first[line] = y;
		if (y > last[line]) last[line] = y;
		if (x < left) left = x;
		if (x > right) right = x;
		if (picture[y * W + x] > brightest) brightest = picture[y * W + x];
	}
	printf("date %d..%d, time %d..%d, columns %d..%d, brightest %d\n", first[0], last[0], first[1], last[1], left, right, brightest);
	if (first[0] < 5 || last[0] - first[0] < 40 || last[0] > 122 || first[1] < 126 || last[1] - first[1] < 180 || last[1] > AON_ROWS - 40) return 3;
	if (left < 60 || right > W - 60 || left + right < W - 60 || left + right > W + 60 || brightest < 180 || brightest > 235) return 4;
	ask.move_x = 24;
	if (!aon_draw(moved, &ask)) return 5;
	for (int y = 0; y < AON_ROWS; y++) if (memcmp(picture + y * W, moved + y * W + 24, W - 24) != 0) return 6;
	puts("clock ok");
	return 0;
}
'''
with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    (tmp / 'clock.c').write_text(CLOCK)
    subprocess.run(['clang', '-O2', '-Wall', '-fblocks', '-I', str(ROOT / 'userspace'), '-framework', 'CoreFoundation', '-framework', 'CoreText',
                    '-framework', 'CoreGraphics', '-lobjc', '-DB2L_KBD_BOOT_ARGS="b2l_kbd=1"', str(tmp / 'clock.c'), '-o', str(tmp / 'clock')], check=True)
    # (the minute may change between its two pictures: once more, then)
    for _ in range(2):
        seen = subprocess.run([str(tmp / 'clock')], capture_output=True, text=True, timeout=60)
        if seen.returncode != 6:
            break
    assert seen.returncode == 0 and seen.stdout.strip().endswith('clock ok'), f'clock: {seen.returncode} {seen.stdout} {seen.stderr[-600:]}'
    print(seen.stdout.strip())
    library = tmp / 'b2l-kbd.dylib'
    warn = ['-O2', '-Wall', '-Wextra', '-Werror']
    subprocess.run(['clang', *warn, '-dynamiclib', '-fblocks', '-framework', 'CoreFoundation', '-lobjc',
                    '-DB2L_KBD_BOOT_ARGS="b2l_fb_top_inset=0"', '-install_name', str(library),
                    str(ROOT / 'userspace/b2l-kbd.c'), '-o', str(library)], check=True)
    for name, source in (('plain', PLAIN), ('classes', CLASSES)):
        (tmp / f'{name}.m').write_text(source)
        subprocess.run(['clang', '-Wall', '-fobjc-arc', '-framework', 'Foundation', str(tmp / f'{name}.m'),
                        '-o', str(tmp / name)], check=True)
        seen = subprocess.run([str(tmp / name)], capture_output=True, text=True, timeout=60,
                              env={**os.environ, 'DYLD_INSERT_LIBRARIES': str(library), 'DYLD_PRINT_LIBRARIES': '1'})
        assert 'b2l-kbd.dylib' in seen.stderr, 'the library was not inserted: ' + seen.stderr[-400:]
        assert seen.returncode == 0 and seen.stdout.strip() == f'{name} ok', \
            f'{name}: {seen.returncode} {seen.stdout} {seen.stderr[-600:]}'
    # SpringBoard's rates are raised; not in another program, and not with b2l_sb_fps=0
    source = (ROOT / 'userspace/b2l-kbd.c').read_text()
    for theirs, ours in (('"CADisplayLink"', '"B2LDisplayLink"'), ('"CAAnimation"', '"B2LAnimation"')):
        assert theirs in source
        source = source.replace(theirs, ours)
    (tmp / 'rates.c').write_text(source)
    raises, asked = tmp / 'raises.dylib', tmp / 'asked.dylib'
    for out, arg in ((raises, 'b2l_fb_top_inset=0'), (asked, 'b2l_sb_fps=0')):
        subprocess.run(['clang', *warn, '-dynamiclib', '-fblocks', '-framework', 'CoreFoundation', '-lobjc',
                        '-I', str(ROOT / 'userspace'), f'-DB2L_KBD_BOOT_ARGS="{arg}"', '-install_name', str(out),
                        str(tmp / 'rates.c'), '-o', str(out)], check=True)
    (tmp / 'rates.m').write_text(RATES)
    for name, insert, raised in (('SpringBoard', raises, 1), ('Preferences', raises, 0), ('asked/SpringBoard', asked, 0)):
        program = tmp / 'rates' / str(raised) / name
        program.parent.mkdir(parents=True, exist_ok=True)
        subprocess.run(['clang', '-Wall', '-fobjc-arc', f'-DRAISED={raised}', '-framework', 'Foundation',
                        str(tmp / 'rates.m'), '-o', str(program)], check=True)
        seen = subprocess.run([str(program)], capture_output=True, text=True, timeout=60,
                              env={**os.environ, 'DYLD_INSERT_LIBRARIES': str(insert)})
        assert seen.returncode == 0 and seen.stdout.strip() == 'rates ok', \
            f'rates, {name}: {seen.returncode} {seen.stdout} {seen.stderr[-600:]}'
    # the cameras: told to the Camera app, not to SpringBoard, not with b2l_camera_app=0, and not after three early ends
    for name, arg, told in (('Camera', 'b2l_kbd=1', 1), ('SpringBoard', 'b2l_kbd=1', 0), ('asked/Camera', 'b2l_camera_app=0', 0)):
        out = tmp / 'camera' / name
        out.parent.mkdir(parents=True, exist_ok=True)
        camera_library = out.with_suffix('.dylib')
        subprocess.run(['clang', *warn, '-dynamiclib', '-fblocks', '-framework', 'CoreFoundation', '-lobjc',
                        f'-DB2L_KBD_BOOT_ARGS="{arg}"', '-DB2L_CAMERA_APP_LENSES=0xe', '-install_name', str(camera_library),
                        str(ROOT / 'userspace/b2l-kbd.c'), '-o', str(camera_library)], check=True)
        (tmp / 'camera.m').write_text(CAMERA)
        subprocess.run(['clang', '-Wall', '-fobjc-arc', '-Wno-objc-ivar-visibility', f'-DTOLD={told}', '-framework', 'Foundation',
                        str(tmp / 'camera.m'), '-o', str(out)], check=True)
        # it lives a moment only, so each start leaves its mark: the first three are told, the fourth is not
        for start in range(4 if name == 'Camera' else 1):
            seen = subprocess.run([str(out)], capture_output=True, text=True, timeout=60,
                                  env={**os.environ, 'DYLD_INSERT_LIBRARIES': str(camera_library)})
            good = seen.returncode == 0 and seen.stdout.strip() == 'camera ok'
            assert good if start < 3 else seen.returncode == 1 and '== TOLD' in seen.stdout, \
                f'camera, {name}, start {start}: {seen.returncode} {seen.stdout} {seen.stderr[-600:]}'
    subprocess.run('rm -f "$(getconf DARWIN_USER_TEMP_DIR)/b2l-camera"', shell=True, check=True)
print('keyboard library: inserted into a plain program and into one with every class; frame rates raised in SpringBoard alone; the cameras told to the Camera app alone PASS')

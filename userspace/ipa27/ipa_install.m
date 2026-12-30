// SPDX-License-Identifier: BSD-2-Clause
/*
 * The installer of .ipa files that the owner of the phone uses on the phone (S10 port, round 153).
 *
 * An .ipa that comes into Files' "On My iPhone" or its Downloads -- from Safari, or moved there -- is looked at, and SpringBoard asks
 * whether to install it: its name, version and identifier. After "Installa" it is unpacked, signed (ipa_macho.h) and handed to iOS's own
 * installation (IXAppInstallCoordinator, as mobile_installation_proxy does for the Finder), so that it has its containers, its icon and
 * is deleted as any other app. Nothing is installed without that tap, and nothing happens while no file changes.
 *
 * Round 172: or it comes from the owner's PC over the cable (scripts/usb-install.ps1; bsd/dev/b2l_usb_send.c writes it into SENT). There
 * the owner's key was the answer: nothing is asked and no window is shown, the PC reads how it went. A file that is no app is put
 * in Files' Downloads.
 *
 * Any app, of anybody, whatever signature it has or has not. Two kinds are refused, and the reason is said: programs that FairPlay
 * encrypts, whose keys only Apple gives; and the App Store's with that protection taken away.
 *
 * The library is in two programs. In SpringBoard (b2l-kbd.c loads it) it is all of the above. In installd (the kernel adds it, b2l_exec_devices.h)
 * it answers one question of installd's own: is the enforcement of signatures off? On this kernel it is (cs_enforcement_disable=1),
 * but installd believes that only of Apple's internal builds; without it nothing but Apple's signatures is installed.
 * b2l_ipa=0 publishes no library.
 *
 * What an app may do: this kernel keeps no app in a sandbox (bsd/kern/b2l_sandbox.c). The question says so. The entitlements an
 * .ipa asks for go through a list (entitlements_kept()): none of Apple's private ones, which this kernel would honour.
 */
#import <Foundation/Foundation.h>
#import <CommonCrypto/CommonDigest.h>
#import <objc/message.h>
#import <objc/runtime.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <os/log.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>
#include "ipa_macho.h"
#include "ipa_zip.h"

#define GROUPS          @"/private/var/mobile/Containers/Shared/AppGroup"
#define STORAGE         @"File Provider Storage"        /* in a group: what Files shows of it */
#ifndef WORK                                    /* (tests/test_ipa_install.py has its own) */
#define WORK            @"/private/var/mobile/Library/Caches/dev.b2l.ipa"
#endif
#ifndef SENDER
#define SENDER          0                       /* root (the test's files are not) */
#endif
#ifndef SENT
#define SENT            @"/private/var/mobile/Library/Caches/dev.b2l.send"      /* (b2l_usb_send.c has it too) */
#endif
#define ASKED           @"/private/var/mobile/Library/Caches/dev.b2l.ipa-asked.plist"
#define STARTS         "/private/var/mobile/Library/Caches/dev.b2l.ipa-starts"
#define HELD            [WORK stringByAppendingPathComponent:@"from-pc"]        /* the PC's file, while it is at hand */
#define NO_TEAM         @"B2LINSTALL"           /* ten characters, as a team's */
#define MOST_UNPACKED   (8ull << 30)

static os_log_t log_handle;
static dispatch_queue_t work_queue;
static NSMutableArray *places;                  /* the folders of Files that are watched */
static NSMutableArray *asked;                   /* of files: this one, of this name, size and time, has been asked about (renamed, it is again) */
static dispatch_source_t groups;                /* where they are made */
static NSMutableArray *sources;                 /* what watches them */
static bool looking, sought;
static bool from_pc;                            /* the file at hand; set before anything is done with it, until next_file() */

/*
 * iOS's log, and the console, which the kernel keeps in its own and sends over USB (round 155: the first two builds with an installer
 * that asked nothing could not say so before the phone was read from TWRP). No names of files or apps.
 */
static void __attribute__((format(printf, 1, 2)))
say(const char *format, ...)
{
	char line[300];
	va_list ap;

	va_start(ap, format);
	int n = vsnprintf(line, sizeof(line) - 1, format, ap);
	va_end(ap);
	os_log(log_handle, "%{public}s", line);
	n = n < 0 ? 0 : n > (int)sizeof(line) - 2 ? (int)sizeof(line) - 2 : n;
	line[n++] = '\n';

	const int console = open("/dev/console", O_WRONLY | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);

	if (console >= 0) {
		(void)write(console, line, (size_t)n);
		close(console);
	}
}

void
ipa_sha256(const void *data, size_t length, uint8_t out[32])
{
	CC_SHA256_CTX c;

	CC_SHA256_Init(&c);
	for (size_t at = 0; at < length; at += 1u << 30) {
		CC_SHA256_Update(&c, (const uint8_t *)data + at, (CC_LONG)(length - at < 1u << 30 ? length - at : 1u << 30));
	}
	CC_SHA256_Final(out, &c);
}

bool
ipa_inflate(const uint8_t *in, size_t in_size, uint8_t *out, size_t out_size)
{
	z_stream z = { 0 };
	int error = inflateInit2(&z, -15);
	size_t read = 0, made = 0;
	uint8_t none;

	if (error != Z_OK) {
		return false;
	}
	while (error == Z_OK) {
		const uInt give = (uInt)(in_size - read < 1u << 30 ? in_size - read : 1u << 30);
		const uInt room = (uInt)(out_size - made < 1u << 30 ? out_size - made : 1u << 30);

		z.next_in = (Bytef *)(uintptr_t)(in + read);
		z.avail_in = give;
		z.next_out = room != 0 ? out + made : &none;
		z.avail_out = room != 0 ? room : 1;             /* (a byte more than it said: it is found out) */
		error = inflate(&z, Z_NO_FLUSH);
		read += give - z.avail_in;
		made += (room != 0 ? room : 1) - z.avail_out;
		if (made > out_size || (error == Z_OK && z.avail_in == give && z.avail_out == (room != 0 ? room : 1))) {
			error = Z_DATA_ERROR;
		}
	}
	inflateEnd(&z);
	return error == Z_STREAM_END && made == out_size;
}

/* (said, not made: so that the compiler counts what an init takes and gives) */
@interface NSObject (IpaInits)
- (instancetype)initWithWindowScene:(id)scene;
- (instancetype)initWithLegacyOptionsDictionary:(NSDictionary *)options;
@end

/* ---- the window ------------------------------------------------------------------------------------------------------------ */

static id
send0(id object, const char *name)
{
	const SEL s = sel_registerName(name);

	return object != nil && [object respondsToSelector:s] ? ((id (*)(id, SEL))objc_msgSend)(object, s) : nil;
}

/* on the main thread */
static id shown;                                /* the window that is there now, held here alone */

static void
away(id window)
{
	if (window != nil) {
		((void (*)(id, SEL, BOOL))objc_msgSend)(window, sel_registerName("setHidden:"), YES);
	}
}

static bool
locked(void)
{
	const id manager = send0(objc_getClass("SBLockScreenManager"), "sharedInstance");
	const SEL s = sel_registerName("isUILocked");

	return manager != nil && [manager respondsToSelector:s] && ((BOOL (*)(id, SEL))objc_msgSend)(manager, s);
}

/* An alert in a window of its own above the rest, on the main thread; the window, nil when there is no scene. A tap on one of
 * the buttons (go may be NULL) takes the window away and calls answered. */
static id
alert_window(NSString *title, NSString *text, NSString *stay, NSString *go, void (^answered)(bool yes))
{
	/* (the phone's own screen: a car's has a scene here as well) */
	const id scene = send0(send0(send0(objc_getClass("UIApplication"), "sharedApplication"), "windowSceneManager"), "embeddedDisplayWindowScene");

	if (scene == nil) {
		say("ipa: no scene to show anything in");
		return nil;
	}
	const id window = [[objc_getClass("UIWindow") alloc] initWithWindowScene:scene];
	const id root = [[objc_getClass("UIViewController") alloc] init];
	const id alert = ((id (*)(id, SEL, id, id, long))objc_msgSend)(objc_getClass("UIAlertController"),
	    sel_registerName("alertControllerWithTitle:message:preferredStyle:"), title, text, 1);
	const __weak id its = window;           /* (the window holds the alert, and the alert its buttons) */
	void (^add)(NSString *, long, bool) = ^(NSString *name, long style, bool yes) {
		void (^tapped)(id) = ^(id action) {
			(void)action;
			away(its);
			answered(yes);
		};
		const id action = ((id (*)(id, SEL, id, long, id))objc_msgSend)(objc_getClass("UIAlertAction"),
		    sel_registerName("actionWithTitle:style:handler:"), name, style, tapped);

		((void (*)(id, SEL, id))objc_msgSend)(alert, sel_registerName("addAction:"), action);
	};
	add(stay, go != nil ? 1 : 0, false);
	if (go != nil) {
		add(go, 0, true);
	}
	((void (*)(id, SEL, double))objc_msgSend)(window, sel_registerName("setWindowLevel:"), 2000);
	((void (*)(id, SEL, id))objc_msgSend)(window, sel_registerName("setRootViewController:"), root);
	((void (*)(id, SEL, BOOL))objc_msgSend)(window, sel_registerName("setHidden:"), NO);
	((void (*)(id, SEL, id, BOOL, id))objc_msgSend)(root, sel_registerName("presentViewController:animated:completion:"), alert, YES, nil);
	return window;
}

/* A question (go: its button) or a word to say (go NULL); done(yes) on the work's queue. */
static void
show(NSString *title, NSString *text, NSString *go, void (^done)(bool yes))
{
	if (from_pc) {
		dispatch_async(work_queue, ^{ done(true); });
		return;
	}
	dispatch_async(dispatch_get_main_queue(), ^{
		if (locked()) {
			/* (not over the lock screen: when it is open. Only while there is something to say) */
			dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 3 * NSEC_PER_SEC), dispatch_get_main_queue(), ^{
				show(title, text, go, done);
			});
			return;
		}
		away(shown);
		shown = alert_window(title, text, go != nil ? @"Annulla" : @"OK", go, ^(bool yes) {
			shown = nil;
			dispatch_async(work_queue, ^{ done(yes); });
		});
		if (shown == nil) {
			dispatch_async(work_queue, ^{ done(false); });
		}
	});
}

/* While the app is being prepared, until the next word; "Nascondi" takes it away and the work goes on. */
static void
show_work(NSString *name)
{
	if (from_pc) {
		return;
	}
	dispatch_async(dispatch_get_main_queue(), ^{
		away(shown);
		shown = alert_window([NSString stringWithFormat:@"Installo «%@»…", name], @"Un'app grande può richiedere qualche minuto.", @"Nascondi", nil,
		    ^(bool yes) {
			(void)yes;
			shown = nil;
		});
	});
}

/* ---- entitlements ---------------------------------------------------------------------------------------------------------- */

static void
der_put(NSMutableData *to, uint8_t kind, NSData *what)
{
	uint8_t head[6] = { kind };
	const size_t n = what.length;
	int used = 1;

	if (n < 128) {
		head[used++] = (uint8_t)n;
	} else {
		const int bytes = n < 1 << 8 ? 1 : n < 1 << 16 ? 2 : 3;

		head[used++] = (uint8_t)(0x80 | bytes);
		for (int i = bytes - 1; i >= 0; i--) {
			head[used++] = (uint8_t)(n >> 8 * i);
		}
	}
	[to appendBytes:head length:(NSUInteger)used];
	[to appendData:what];
}

/* the entitlements' values as codesign writes them: strings, booleans, arrays, dictionaries by the order of their keys' bytes */
static void
der_value(NSMutableData *to, id value)
{
	if ([value isKindOfClass:NSString.class]) {
		der_put(to, 0x0c, [value dataUsingEncoding:NSUTF8StringEncoding]);
	} else if ([value isKindOfClass:NSNumber.class]) {
		const uint8_t yes = [value boolValue] ? 0xff : 0;

		der_put(to, 0x01, [NSData dataWithBytes:&yes length:1]);
	} else if ([value isKindOfClass:NSArray.class]) {
		NSMutableData *all = [NSMutableData data];

		for (id one in value) {
			der_value(all, one);
		}
		der_put(to, 0x30, all);
	} else if ([value isKindOfClass:NSDictionary.class]) {
		NSMutableData *all = [NSMutableData data];

		for (NSString *key in [[value allKeys] sortedArrayUsingComparator:^NSComparisonResult(NSString *a, NSString *b) {
			const int order = strcmp(a.UTF8String, b.UTF8String);
			return order < 0 ? NSOrderedAscending : order > 0 ? NSOrderedDescending : NSOrderedSame;
		}]) {
			NSMutableData *pair = [NSMutableData data];

			der_value(pair, key);
			der_value(pair, [value objectForKey:key]);
			der_put(all, 0x30, pair);
		}
		der_put(to, 0xb0, all);
	}
}

static NSData *
der_of(NSDictionary *entitlements)
{
	const uint8_t version[3] = { 2, 1, 1 };
	NSMutableData *in = [NSMutableData dataWithBytes:version length:3], *out = [NSMutableData data];

	der_value(in, entitlements);
	der_put(out, 0x70, in);
	return out;
}

/* what the program's old signature asked for, or none */
static NSDictionary *
entitlements_had(const struct ipa_program *p)
{
	const uint8_t *s = p->at + p->signature_at;

	if (p->signature_command == 0 || p->signature_size < 12 || ipa_be32(s) != 0xfade0cc0) {
		return nil;
	}
	const uint32_t count = ipa_be32(s + 8);

	for (uint32_t i = 0; i < count && i < 64 && 20 + i * 8 <= p->signature_size; i++) {
		const uint32_t at = ipa_be32(s + 16 + i * 8);

		if (at <= p->signature_size - 8 && ipa_be32(s + at) == 0xfade7171) {
			const uint32_t size = ipa_be32(s + at + 4);

			if (size > 8 && size <= p->signature_size - at) {
				const id d = [NSPropertyListSerialization propertyListWithData:[NSData dataWithBytes:s + at + 8 length:size - 8] options:0
				    format:NULL error:NULL];

				return [d isKindOfClass:NSDictionary.class] ? d : nil;
			}
		}
	}
	return nil;
}

static NSArray *
strings_only(id value)
{
	NSMutableArray *out = [NSMutableArray array];

	for (id one in [value isKindOfClass:NSArray.class] ? value : @[]) {
		if ([one isKindOfClass:NSString.class] && [one length] < 256 && ![one hasPrefix:@"com.apple."] && ![one hasPrefix:@"group.com.apple."] &&
		    ![one isEqual:@"apple"] && ![one containsString:@"*"]) {
			[out addObject:one];
		}
	}
	return out;
}

/* its own name and what is shared among an app's own parts; nothing that only Apple gives */
static NSDictionary *
entitlements_kept(NSDictionary *had, NSString *identifier)
{
	NSMutableDictionary *kept = [NSMutableDictionary dictionary];
	NSString *team = had[@"com.apple.developer.team-identifier"];

	if (![team isKindOfClass:NSString.class] || team.length != 10 ||
	    [team rangeOfCharacterFromSet:NSCharacterSet.alphanumericCharacterSet.invertedSet].location != NSNotFound) {
		team = NO_TEAM;
	}
	NSString *own = [NSString stringWithFormat:@"%@.%@", team, identifier];
	NSArray *keychain = strings_only(had[@"keychain-access-groups"]), *groups = strings_only(had[@"com.apple.security.application-groups"]);

	kept[@"application-identifier"] = own;
	kept[@"com.apple.developer.team-identifier"] = team;
	kept[@"keychain-access-groups"] = [keychain containsObject:own] ? keychain : [keychain arrayByAddingObject:own];
	if (groups.count != 0) {
		kept[@"com.apple.security.application-groups"] = groups;
	}
	for (NSString *name in @[@"com.apple.developer.kernel.increased-memory-limit", @"com.apple.developer.kernel.extended-virtual-addressing"]) {
		if ([had[name] isKindOfClass:NSNumber.class] && [had[name] boolValue]) {
			kept[name] = @YES;
		}
	}
	return kept;
}

/* ---- the signature of a bundle --------------------------------------------------------------------------------------------- */

struct mapped { const uint8_t *at; size_t size; };

static struct mapped
map_file(const char *path)
{
	struct mapped m = { NULL, 0 };
	struct stat s;
	const int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);

	if (fd >= 0) {
		if (fstat(fd, &s) == 0 && S_ISREG(s.st_mode) && s.st_size > 0) {
			void *p = mmap(NULL, (size_t)s.st_size, PROT_READ, MAP_PRIVATE, fd, 0);

			if (p != MAP_FAILED) {
				m = (struct mapped){ p, (size_t)s.st_size };
			}
		}
		close(fd);
	}
	return m;
}

static void
unmap(struct mapped m)
{
	if (m.at != NULL) {
		munmap((void *)(uintptr_t)m.at, m.size);
	}
}

static NSString *
why_not(enum ipa_verdict v, NSString *name)
{
	switch (v) {
	case IPA_ENCRYPTED:     return @"È un'app dell'App Store, cifrata da Apple: le chiavi per aprirla le riceve solo un iPhone attivato, e questo telefono non lo è.";
	case IPA_TOO_OLD:       return @"È fatta solo per i vecchi iPhone a 32 bit.";
	case IPA_OTHER_SYSTEM:  return @"Non è fatta per iPhone (è per Mac, per il simulatore o per un altro dispositivo).";
	case IPA_NO_MEMORY:     return @"Memoria insufficiente.";
	case IPA_NO_ROOM:       return [NSString stringWithFormat:@"«%@» non ha spazio per una firma.", name];
	default:                return [NSString stringWithFormat:@"«%@» è danneggiato.", name];
	}
}

/* Where ipa_sign() writes: a new file, mapped, so that a program of hundreds of megabytes is the disk's and not SpringBoard's
 * memory (iOS allows it 550 MB). On work_queue alone. */
static NSString *room_file;
static size_t room_size;

void *
ipa_room(size_t size)
{
	const int fd = open(room_file.fileSystemRepresentation, O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0755);
	void *at = MAP_FAILED;

	if (fd >= 0) {
		if (ftruncate(fd, (off_t)size) == 0) {
			at = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
		}
		close(fd);
	}
	room_size = size;
	return at != MAP_FAILED ? at : NULL;
}

/* one program of the bundle, signed; a new file in the old one's place: the kernel keeps what it knows of a file by the file */
static NSString *
sign_program(NSString *path, NSString *identifier, NSData *info, NSData *resources, NSDictionary *entitlements)
{
	const struct mapped m = map_file(path.fileSystemRepresentation);
	struct ipa_program p;
	enum ipa_verdict v = m.at != NULL ? ipa_look(m.at, m.size, &p) : IPA_NOT_A_PROGRAM;
	uint8_t *out = NULL;
	size_t size = 0;

	if (v == IPA_OK) {
		NSData *xml = entitlements == nil ? nil : [NSPropertyListSerialization dataWithPropertyList:entitlements format:NSPropertyListXMLFormat_v1_0
		    options:0 error:NULL];
		NSData *der = entitlements == nil ? nil : der_of(entitlements);
		const struct ipa_facts f = { .identifier = identifier.UTF8String, .info = info.bytes, .info_size = info.length, .resources = resources.bytes,
		    .resources_size = resources.length, .entitlements = xml.bytes, .entitlements_size = xml.length, .der = der.bytes, .der_size = der.length };

		room_file = [path stringByAppendingString:@".b2l"];
		out = ipa_sign(&p, &f, &size, &v);
	}
	unmap(m);
	if (out != NULL) {
		const bool kept = msync(out, room_size, MS_SYNC) == 0;

		munmap(out, room_size);
		if (!kept || rename(room_file.fileSystemRepresentation, path.fileSystemRepresentation) != 0) {
			return @"Lo spazio sul telefono non basta.";
		}
	}
	if (v == IPA_NO_MEMORY) {
		return @"Lo spazio sul telefono non basta.";
	}
	return v == IPA_OK ? nil : why_not(v, path.lastPathComponent);
}

static bool
is_bundle(NSString *name)
{
	return [@[@"framework", @"appex", @"app", @"xpc"] containsObject:name.pathExtension.lowercaseString];
}

/* a program to sign: not one of another system that the app carries as a file among its files */
static bool
is_program(NSString *path)
{
	uint8_t head[32];
	const int fd = open(path.fileSystemRepresentation, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	const ssize_t n = fd < 0 ? -1 : read(fd, head, sizeof(head));

	if (fd >= 0) {
		close(fd);
	}
	if (n != (ssize_t)sizeof(head) || !ipa_is_macho(head, sizeof(head))) {
		return false;
	}
	const struct mapped m = map_file(path.fileSystemRepresentation);
	struct ipa_program p;
	const enum ipa_verdict v = m.at != NULL ? ipa_look(m.at, m.size, &p) : IPA_NOT_A_PROGRAM;

	unmap(m);
	return v == IPA_OK || v == IPA_ENCRYPTED;
}

/* _CodeSignature/CodeResources: every file of the bundle but its program, as codesign lists them for an iPhone's app */
static NSData *
resources_of(NSString *bundle, NSString *program)
{
	NSMutableDictionary *files = [NSMutableDictionary dictionary], *files2 = [NSMutableDictionary dictionary];
	NSDirectoryEnumerator *walk = [NSFileManager.defaultManager enumeratorAtPath:bundle];

	for (NSString *name in walk) {
		@autoreleasepool {
			NSString *path = [bundle stringByAppendingPathComponent:name];
			struct stat s;

			if (lstat(path.fileSystemRepresentation, &s) != 0) {
				return nil;
			}
			if (S_ISDIR(s.st_mode) || [name isEqual:program] || [name hasPrefix:@"_CodeSignature/"] || [name.lastPathComponent isEqual:@".DS_Store"]) {
				continue;
			}
			if (S_ISLNK(s.st_mode)) {
				files2[name] = @{ @"symlink": [NSFileManager.defaultManager destinationOfSymbolicLinkAtPath:path error:NULL] ?: @"" };
				continue;
			}
			const struct mapped m = map_file(path.fileSystemRepresentation);
			uint8_t one[CC_SHA1_DIGEST_LENGTH], two[32];
			CC_SHA1_CTX c;

			if (m.at == NULL && s.st_size != 0) {
				return nil;
			}
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
			CC_SHA1_Init(&c);
			for (size_t at = 0; at < m.size; at += 1u << 30) {
				CC_SHA1_Update(&c, m.at + at, (CC_LONG)(m.size - at < 1u << 30 ? m.size - at : 1u << 30));
			}
			CC_SHA1_Final(one, &c);
#pragma clang diagnostic pop
			ipa_sha256(m.at, m.size, two);
			unmap(m);

			NSData *hash = [NSData dataWithBytes:one length:sizeof(one)], *hash2 = [NSData dataWithBytes:two length:sizeof(two)];
			const bool spoken = [name containsString:@".lproj/"] && ![name hasPrefix:@"Base.lproj/"];

			if (spoken && [name.lastPathComponent isEqual:@"locversion.plist"]) {
				continue;
			}
			files[name] = spoken ? (id)@{ @"hash": hash, @"optional": @YES } : (id)hash;
			if (![name isEqual:@"Info.plist"] && ![name isEqual:@"PkgInfo"]) {
				files2[name] = spoken ? @{ @"hash": hash, @"hash2": hash2, @"optional": @YES } : @{ @"hash": hash, @"hash2": hash2 };
			}
		}
	}
	NSDictionary *rules = @{ @"^.*": @YES, @"^.*\\.lproj/": @{ @"optional": @YES, @"weight": @1000.0 },
	    @"^.*\\.lproj/locversion.plist$": @{ @"omit": @YES, @"weight": @1100.0 }, @"^Base\\.lproj/": @{ @"weight": @1010.0 }, @"^version.plist$": @YES };
	NSDictionary *rules2 = @{ @"^.*": @YES, @".*\\.dSYM($|/)": @{ @"weight": @11.0 }, @"^(.*/)?\\.DS_Store$": @{ @"omit": @YES, @"weight": @2000.0 },
	    @"^.*\\.lproj/": @{ @"optional": @YES, @"weight": @1000.0 }, @"^.*\\.lproj/locversion.plist$": @{ @"omit": @YES, @"weight": @1100.0 },
	    @"^Base\\.lproj/": @{ @"weight": @1010.0 }, @"^Info\\.plist$": @{ @"omit": @YES, @"weight": @20.0 }, @"^PkgInfo$": @{ @"omit": @YES, @"weight": @20.0 },
	    @"^embedded\\.provisionprofile$": @{ @"weight": @20.0 }, @"^version\\.plist$": @{ @"weight": @20.0 } };

	return [NSPropertyListSerialization dataWithPropertyList:@{ @"files": files, @"files2": files2, @"rules": rules, @"rules2": rules2 }
	    format:NSPropertyListXMLFormat_v1_0 options:0 error:NULL];
}

/* the bundle, what is inside it first; nil, or why not */
static NSString *
sign_bundle(NSString *bundle, int depth)
{
	NSFileManager *fm = NSFileManager.defaultManager;
	NSString *info_path = [bundle stringByAppendingPathComponent:@"Info.plist"], *why;
	NSData *info = [NSData dataWithContentsOfFile:info_path];
	const id facts = info == nil ? nil : [NSPropertyListSerialization propertyListWithData:info options:0 format:NULL error:NULL];
	NSString *program = [facts isKindOfClass:NSDictionary.class] ? facts[@"CFBundleExecutable"] : nil;
	NSString *identifier = [facts isKindOfClass:NSDictionary.class] ? facts[@"CFBundleIdentifier"] : nil;

	if (depth > 0 && (![program isKindOfClass:NSString.class] || ![identifier isKindOfClass:NSString.class] ||
	    ![fm fileExistsAtPath:[bundle stringByAppendingPathComponent:program]])) {
		return nil;                             /* (a folder of pictures that is called a framework: nothing to sign) */
	}
	if (depth > 6 || ![program isKindOfClass:NSString.class] || ![identifier isKindOfClass:NSString.class] || [program containsString:@"/"]) {
		return [NSString stringWithFormat:@"«%@» non è completo.", bundle.lastPathComponent];
	}
	for (NSString *name in @[@"_CodeSignature", @"SC_Info", @"embedded.mobileprovision", @"Watch", @"com.apple.WatchPlaceholder", @"AppClips"]) {
		[fm removeItemAtPath:[bundle stringByAppendingPathComponent:name] error:NULL];
	}
	NSDirectoryEnumerator *walk = [fm enumeratorAtPath:bundle];
	NSMutableArray *bundles = [NSMutableArray array], *programs = [NSMutableArray array];

	for (NSString *name in walk) {          /* (looked at first, changed after: a folder is not walked while files are replaced in it) */
		NSString *path = [bundle stringByAppendingPathComponent:name];
		struct stat s;

		if (lstat(path.fileSystemRepresentation, &s) != 0) {
			return @"Il file è danneggiato.";
		}
		if (S_ISDIR(s.st_mode) && is_bundle(name) && [fm fileExistsAtPath:[path stringByAppendingPathComponent:@"Info.plist"]]) {
			[walk skipDescendants];
			[bundles addObject:path];
		} else if (S_ISREG(s.st_mode) && ![name isEqual:program] && is_program(path)) {
			[programs addObject:path];
		}
	}
	for (NSString *path in bundles) {
		if ((why = sign_bundle(path, depth + 1)) != nil) {
			return why;
		}
	}
	for (NSString *path in programs) {
		if ((why = sign_program(path, path.lastPathComponent.stringByDeletingPathExtension, nil, nil, nil)) != nil) {
			return why;
		}
	}
	NSString *path = [bundle stringByAppendingPathComponent:program];
	const struct mapped m = map_file(path.fileSystemRepresentation);
	struct ipa_program p;
	const enum ipa_verdict v = m.at != NULL ? ipa_look(m.at, m.size, &p) : IPA_NOT_A_PROGRAM;
	NSDictionary *had = v == IPA_OK ? entitlements_had(&p) : nil;
	const bool runs = v == IPA_OK && p.type == 2;

	unmap(m);
	if (v != IPA_OK) {
		return why_not(v, program);
	}
	NSData *resources = resources_of(bundle, program);
	NSString *signature = [bundle stringByAppendingPathComponent:@"_CodeSignature"];

	if (resources == nil || ![fm createDirectoryAtPath:signature withIntermediateDirectories:YES attributes:nil error:NULL] ||
	    ![resources writeToFile:[signature stringByAppendingPathComponent:@"CodeResources"] atomically:YES]) {
		return @"Lo spazio sul telefono non basta.";
	}
	return sign_program(path, identifier, info, resources, runs ? entitlements_kept(had, identifier) : nil);
}

/* ---- the archive ----------------------------------------------------------------------------------------------------------- */

struct found {
	bool            broken, store;          /* store: it came from the App Store */
	uint64_t        unpacked;
	enum ipa_verdict verdict;               /* of the app's own program */
};

static bool
unpack_to(const struct ipa_entry *e, const char *path, mode_t mode)
{
	const int fd = open(path, O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, mode);
	bool good = fd >= 0;

	if (good && e->size != 0) {
		uint8_t *out;

		good = ftruncate(fd, (off_t)e->size) == 0 && (out = mmap(NULL, (size_t)e->size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0)) != MAP_FAILED;
		if (good) {
			good = ipa_unpack(e, out);
			munmap(out, (size_t)e->size);
		}
	}
	if (fd >= 0) {
		close(fd);
	}
	return good;
}

/* "Payload/Name.app/": how long that is, 0 when the entry is not in the app */
static size_t
app_part(const struct ipa_entry *e)
{
	const char *n = (const char *)e->name, *end;

	if (e->name_size < 13 || memcmp(n, "Payload/", 8) != 0 || (end = memchr(n + 8, '/', e->name_size - 8u)) == NULL || end - n < 13 ||
	    memcmp(end - 4, ".app", 4) != 0) {
		return 0;
	}
	return (size_t)(end - n) + 1;
}

static NSString *
rest_of(const struct ipa_entry *e, size_t from)
{
	return [[NSString alloc] initWithBytes:e->name + from length:e->name_size - from encoding:NSUTF8StringEncoding];
}

/* Info.plist, and what there is to know before anybody is asked */
static NSDictionary *
look_at(const struct mapped m, struct found *f)
{
	struct ipa_zip z;
	struct ipa_entry e;
	NSDictionary *info = nil;
	int r;

	memset(f, 0, sizeof(*f));
	f->broken = !ipa_zip_open(&z, m.at, m.size);
	while (!f->broken && (r = ipa_zip_next(&z, &e)) != 0) {
		if (r < 0 || z.unpacked > MOST_UNPACKED) {
			f->broken = true;
			break;
		}
		const size_t part = app_part(&e);

		if (e.name_size == 20 && memcmp(e.name, "iTunesMetadata.plist", 20) == 0) {
			f->store = true;
		}
		if (part != 0 && e.name_size > part + 8 && memcmp(e.name + part, "SC_Info/", 8) == 0) {
			f->store = true;
		}
		if (part != 0 && e.name_size == part + 10 && memcmp(e.name + part, "Info.plist", 10) == 0 && e.size < 4u << 20) {
			NSMutableData *d = [NSMutableData dataWithLength:(NSUInteger)e.size];

			if (ipa_unpack(&e, d.mutableBytes)) {
				const id read = [NSPropertyListSerialization propertyListWithData:d options:0 format:NULL error:NULL];

				info = [read isKindOfClass:NSDictionary.class] ? read : nil;
			}
		}
	}
	f->unpacked = z.unpacked;
	return f->broken ? nil : info;
}

/* the app's own program, taken out by itself: is it one that can run here */
static void
look_at_program(const struct mapped m, NSString *program, struct found *f)
{
	NSString *path = [WORK stringByAppendingPathComponent:NSUUID.UUID.UUIDString];
	struct ipa_zip z;
	struct ipa_entry e;

	f->verdict = IPA_NOT_A_PROGRAM;
	(void)ipa_zip_open(&z, m.at, m.size);
	while (ipa_zip_next(&z, &e) > 0) {
		const size_t part = app_part(&e);

		if (part == 0 || e.folder || e.link || ![rest_of(&e, part) isEqual:program]) {
			continue;
		}
		if (unpack_to(&e, path.fileSystemRepresentation, 0600)) {
			const struct mapped one = map_file(path.fileSystemRepresentation);
			struct ipa_program p;

			f->verdict = one.at != NULL ? ipa_look(one.at, one.size, &p) : IPA_NOT_A_PROGRAM;
			f->store = f->store || (f->verdict == IPA_OK && ipa_store_signed(&p));
			unmap(one);
		}
		(void)unlink(path.fileSystemRepresentation);
		break;
	}
}

/*
 * Round 174: is what there is of `path' already in `into' for real? A link is judged by its words (ipa_link_stays()), and one that goes
 * through another says less than it does: "su" -> "../.." in the app's second folder is the app, "su/.." what is above it. Asked before
 * anything is made there: a folder of the archive was made wherever such links led.
 */
static bool
leads_inside(NSString *path, NSString *into)
{
	char is[PATH_MAX], root[PATH_MAX];

	while (![path isEqual:into] && realpath(path.fileSystemRepresentation, is) == NULL) {
		path = path.stringByDeletingLastPathComponent;
	}
	if ([path isEqual:into]) {
		return true;                    /* nothing of it yet */
	}
	return realpath(into.fileSystemRepresentation, root) != NULL && strncmp(is, root, strlen(root)) == 0 && is[strlen(root)] == '/';
}

static NSString *
unpack_app(const struct mapped m, NSString *into, NSString **app)
{
	NSFileManager *fm = NSFileManager.defaultManager;
	struct ipa_zip z;
	struct ipa_entry e;
	NSString *name = nil;
	int r;

	(void)ipa_zip_open(&z, m.at, m.size);
	while ((r = ipa_zip_next(&z, &e)) > 0) {
		@autoreleasepool {
			const size_t part = app_part(&e);

			if (part == 0) {
				continue;                       /* (Symbols, SwiftSupport and such: not the app) */
			}
			NSString *whole = rest_of(&e, 8), *own = [[NSString alloc] initWithBytes:e.name + 8 length:part - 9 encoding:NSUTF8StringEncoding];

			if (whole == nil || own == nil || !ipa_name_stays(e.name, e.name_size) || (name != nil && ![own isEqual:name])) {
				return @"L'archivio contiene nomi di file non ammessi.";
			}
			name = own;
			NSString *path = [into stringByAppendingPathComponent:whole], *above = path.stringByDeletingLastPathComponent;

			/* (nothing is made or written outside through the links that the archive itself put there) */
			if (!leads_inside(e.folder ? path : above, into)) {
				return @"L'archivio contiene collegamenti non ammessi.";
			}
			if (![fm createDirectoryAtPath:e.folder ? path : above withIntermediateDirectories:YES attributes:nil error:NULL]) {
				return @"Lo spazio sul telefono non basta.";
			}
			if (e.folder) {
				continue;
			}
			if (e.link) {
				uint8_t to[1024] = { 0 };
				int depth = 0;

				for (size_t i = part; i < e.name_size; i++) {
					depth += e.name[i] == '/';
				}
				if (e.size >= sizeof(to) || !ipa_unpack(&e, to) || !ipa_link_stays(to, (size_t)e.size, depth) ||
				    symlink((const char *)to, path.fileSystemRepresentation) != 0) {
					return @"L'archivio contiene collegamenti non ammessi.";
				}
				continue;
			}
			if (!unpack_to(&e, path.fileSystemRepresentation, (e.mode & 0111) != 0 ? 0755 : 0644)) {
				return @"Un file dell'archivio è danneggiato, oppure lo spazio non basta.";
			}
		}
	}
	*app = name == nil ? nil : [into stringByAppendingPathComponent:name];
	return r < 0 || name == nil ? @"L'archivio è danneggiato." : nil;
}

/* ---- iOS's own installation ------------------------------------------------------------------------------------------------ */

/* the app, in the folder `into', which goes afterwards; done once its owner has read how it went */
static void
hand_over(NSString *app, NSString *name, NSString *into, void (^done)(bool yes))
{
	(void)dlopen("/System/Library/PrivateFrameworks/InstallCoordination.framework/InstallCoordination", RTLD_NOW);
	(void)dlopen("/System/Library/PrivateFrameworks/MobileInstallation.framework/MobileInstallation", RTLD_NOW);

	const Class coordinator = objc_getClass("IXAppInstallCoordinator"), options_class = objc_getClass("MIInstallOptions");
	const SEL install = sel_registerName("installApplication:consumeSource:options:completion:");

	if (coordinator == Nil || ![coordinator respondsToSelector:install] || ![options_class instancesRespondToSelector:@selector(initWithLegacyOptionsDictionary:)]) {
		(void)[NSFileManager.defaultManager removeItemAtPath:into error:NULL];
		show(@"Installazione non riuscita", @"Il servizio di installazione di iOS non risponde.", nil, done);
		return;
	}
	const id options = [[options_class alloc] initWithLegacyOptionsDictionary:@{ @"IsUserInitiated": @YES, @"SkipWatchAppInstall": @YES }];
	void (^completion)(NSString *, NSError *) = ^(NSString *identifier, NSError *error) {
		(void)identifier;
		dispatch_async(work_queue, ^{
			NSError *inside = error;

			/* (codes alone: the words of an error have the app's name in them) */
			say("ipa: iOS's installation: %s", error == nil ? "done" : "refused");
			for (int i = 0; i < 8 && [inside.userInfo[NSUnderlyingErrorKey] isKindOfClass:NSError.class]; i++) {
				say("ipa: ... %s %ld, because of", inside.domain.UTF8String, (long)inside.code);
				inside = inside.userInfo[NSUnderlyingErrorKey];
			}
			if (inside != nil) {
				say("ipa: ... %s %ld", inside.domain.UTF8String, (long)inside.code);
			}
			(void)[NSFileManager.defaultManager removeItemAtPath:into error:NULL];
			show(error == nil ? @"App installata" : @"Installazione non riuscita", error == nil ?
			    [NSString stringWithFormat:@"«%@» è nella schermata Home o nella Libreria app. Per toglierla, tieni premuta l'icona.", name] :
			    [NSString stringWithFormat:@"iOS ha rifiutato «%@».\n%@ (%@ %ld)", name, inside.localizedDescription, inside.domain, (long)inside.code],
			    nil, done);
		});
	};

	((void (*)(id, SEL, id, BOOL, id, id))objc_msgSend)(coordinator, install, [NSURL fileURLWithPath:app isDirectory:YES], YES, options, completion);
}

static bool
sound_identifier(NSString *identifier)
{
	NSMutableCharacterSet *known = [NSCharacterSet.alphanumericCharacterSet mutableCopy];

	[known addCharactersInString:@".-_"];
	return identifier.length > 2 && identifier.length < 156 && [identifier canBeConvertedToEncoding:NSASCIIStringEncoding] &&
	    [identifier rangeOfCharacterFromSet:known.invertedSet].location == NSNotFound && ![identifier.lowercaseString hasPrefix:@"com.apple."];
}

static void look_around(void);

static void
next_file(void)
{
	if (from_pc) {
		say("ipa: the one from the PC: over");
		from_pc = false;
		(void)[NSFileManager.defaultManager removeItemAtPath:HELD error:NULL];
	}
	looking = false;
	look_around();
}

static void
refuse(NSString *file, NSString *why)
{
	say("ipa: refused: %s", why.UTF8String);
	show([NSString stringWithFormat:@"«%@» non si può installare", file], why, nil, ^(bool yes) {
		(void)yes;
		next_file();
	});
}

static void
offer(NSString *path)
{
	const struct mapped m = map_file(path.fileSystemRepresentation);
	NSString *file = path.lastPathComponent;
	struct found f = { .broken = true };
	struct statfs room;

	(void)[NSFileManager.defaultManager createDirectoryAtPath:WORK withIntermediateDirectories:YES attributes:nil error:NULL];
	NSDictionary *info = m.at != NULL ? look_at(m, &f) : nil;
	NSString *program = info[@"CFBundleExecutable"], *identifier = info[@"CFBundleIdentifier"], *version = info[@"CFBundleShortVersionString"];
	NSString *name = info[@"CFBundleDisplayName"] ?: info[@"CFBundleName"] ?: program;

	if (f.broken && m.at != NULL && ipa_zip_is_cut(m.at, m.size)) {
		NSString *why = [NSString stringWithFormat:@"Il file è incompleto: qui sono arrivati %.1f MB e gli manca la fine. Scaricalo di nuovo.", (double)m.size / 1e6];

		unmap(m);
		refuse(file, why);
		return;
	}
	if (![program isKindOfClass:NSString.class] || ![identifier isKindOfClass:NSString.class] || ![name isKindOfClass:NSString.class]) {
		unmap(m);
		refuse(file, f.broken ? @"È danneggiato, o non è un archivio .ipa." : @"Non contiene un'app per iPhone.");
		return;
	}
	look_at_program(m, program, &f);
	unmap(m);
	if (f.verdict != IPA_OK) {
		refuse(file, why_not(f.verdict, program));
		return;
	}
	if (f.store) {
		refuse(file, @"È un'app dell'App Store a cui è stata tolta la protezione: questo installatore non la accetta.");
		return;
	}
	if (!sound_identifier(identifier)) {
		refuse(file, @"Il suo identificatore non è valido, o è di un'app di Apple.");
		return;
	}
	if (statfs(WORK.fileSystemRepresentation, &room) != 0 || (uint64_t)room.f_bavail * room.f_bsize < f.unpacked * 2 + (1ull << 30)) {
		refuse(file, @"Lo spazio sul telefono non basta.");
		return;
	}
	NSString *text = [NSString stringWithFormat:@"Versione %@\n%@\n%.0f MB\n\nNon viene dall'App Store. Non potrà aprire i file delle altre app, "
	    "le foto e i messaggi, ma installala solo se ti fidi di chi l'ha fatta.",
	    [version isKindOfClass:NSString.class] ? version : @"—", identifier, (double)f.unpacked / 1e6];

	show([NSString stringWithFormat:@"Vuoi installare «%@»?", name], text, @"Installa", ^(bool yes) {
		if (!yes) {
			next_file();
			return;
		}
		show_work(name);
		NSString *into = [WORK stringByAppendingPathComponent:NSUUID.UUID.UUIDString], *app = nil, *why = nil;
		const struct mapped again = map_file(path.fileSystemRepresentation);

		if (again.at == NULL || ![NSFileManager.defaultManager createDirectoryAtPath:into withIntermediateDirectories:YES attributes:nil error:NULL]) {
			why = @"Il file non c'è più.";
		} else {
			struct found now;

			/* (the file may have changed while the question stood there) */
			why = look_at(again, &now) == nil || now.unpacked != f.unpacked || now.store ? @"Il file è cambiato: riprova." : unpack_app(again, into, &app);
		}
		unmap(again);
		why = why ?: sign_bundle(app, 0);
		if (why != nil) {
			(void)[NSFileManager.defaultManager removeItemAtPath:into error:NULL];
			refuse(file, why);
			return;
		}
		hand_over(app, name, into, ^(bool ok) {
			(void)ok;
			next_file();
		});
	});
}

/* ---- the folder ------------------------------------------------------------------------------------------------------------- */

/* a file of Files: its Downloads, under a name that is free */
static void
keep_in_files(NSString *from, NSString *name)
{
	NSFileManager *fm = NSFileManager.defaultManager;
	NSError *error = nil;

	for (NSString *place in places) {
		if (![place.lastPathComponent isEqual:@"Downloads"]) {
			continue;
		}
		NSString *to = [place stringByAppendingPathComponent:name];

		for (int i = 2; i < 1000 && [fm fileExistsAtPath:to]; i++) {
			NSString *other = [NSString stringWithFormat:@"%@ %d", name.stringByDeletingPathExtension, i];

			to = [place stringByAppendingPathComponent:name.pathExtension.length != 0 ? [other stringByAppendingPathExtension:name.pathExtension] : other];
		}
		/* (a copy: it is of whoever makes it, and the PC's was root's) */
		if ([fm copyItemAtPath:from toPath:to error:&error]) {
			say("ipa: not an app: it is in Downloads now");
			return;
		}
	}
	say("ipa: refused: %s (%ld)", error == nil ? "Downloads non c'è ancora: apri l'app File una volta" : "Non si può copiare in Downloads", (long)error.code);
}

/* a file whose bytes only the kernel can have put there: root's, and one */
static bool
is_roots(NSString *path, struct stat *s)
{
	return lstat(path.fileSystemRepresentation, s) == 0 && S_ISREG(s->st_mode) && s->st_uid == SENDER && s->st_nlink == 1;
}

/* What the kernel put in SENT for the PC: "file", and "ready" with its name once it is whole. false: nothing there. */
static bool
look_sent(void)
{
	NSFileManager *fm = NSFileManager.defaultManager;
	NSString *file = [SENT stringByAppendingPathComponent:@"file"], *ready = [SENT stringByAppendingPathComponent:@"ready"];
	struct stat s, r;

	if (!is_roots(ready, &r) || !is_roots(file, &s)) {
		return false;
	}
	NSData *said = [NSData dataWithContentsOfFile:ready];
	NSString *name = said.length < 2 ? nil : [[NSString alloc] initWithData:[said subdataWithRange:NSMakeRange(0, said.length - 1)] encoding:NSUTF8StringEncoding];

	if (said.length == 0 || ((const char *)said.bytes)[said.length - 1] != '\n') {
		/* (it is being written) */
		dispatch_after(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC), work_queue, ^{ look_around(); });
		return false;
	}
	looking = from_pc = true;
	say("ipa: one from the PC, %lld bytes", (long long)s.st_size);
	/* out of there before anything else: the next one may be sent, and nothing meets this one twice */
	(void)[fm removeItemAtPath:HELD error:NULL];
	NSString *held = [HELD stringByAppendingPathComponent:name ?: @"?"];
	const bool good = name != nil && ipa_name_stays(said.bytes, said.length - 1) && ![name containsString:@"/"] &&
	    [fm createDirectoryAtPath:HELD withIntermediateDirectories:YES attributes:nil error:NULL] &&
	    rename(file.fileSystemRepresentation, held.fileSystemRepresentation) == 0;

	(void)unlink(ready.fileSystemRepresentation);
	if (!good) {
		(void)unlink(file.fileSystemRepresentation);
		say("ipa: refused: Il suo nome non va bene, o non c'è spazio");
		next_file();
	} else if ([@[@"ipa", @"tipa"] containsObject:name.pathExtension.lowercaseString]) {
		offer(held);
	} else {
		keep_in_files(held, name);
		next_file();
	}
	return true;
}

/* on work_queue: the first .ipa nobody was asked about; one that still grows is looked at again two seconds later */
static void
look_around(void)
{
	if (looking || look_sent()) {
		return;
	}
	bool grows = false;

	for (NSString *place in places) {
		for (NSString *name in [NSFileManager.defaultManager contentsOfDirectoryAtPath:place error:NULL]) {
			NSString *path = [place stringByAppendingPathComponent:name];
			struct stat s;

			if (![name.pathExtension.lowercaseString isEqual:@"ipa"] || [name hasPrefix:@"."] || lstat(path.fileSystemRepresentation, &s) != 0 || !S_ISREG(s.st_mode)) {
				continue;
			}
			NSString *key = [NSString stringWithFormat:@"%llu %lld %ld %@", (unsigned long long)s.st_ino, (long long)s.st_size, (long)s.st_mtimespec.tv_sec, name];

			if ([asked containsObject:key]) {
				continue;
			}
			const long age = (long)(time(NULL) - s.st_mtimespec.tv_sec);    /* (less than 0: the clock was put back) */

			if (s.st_size == 0 || (age >= 0 && age < 2)) {
				grows = true;
				continue;
			}
			[asked addObject:key];
			if (asked.count > 200) {
				[asked removeObjectAtIndex:0];
			}
			/* (kept before anything is done with it: whatever happens, SpringBoard does not meet it again when it starts) */
			if (![asked writeToURL:[NSURL fileURLWithPath:ASKED] error:NULL]) {
				say("ipa: what was asked about cannot be kept: nothing is");
				return;
			}
			looking = true;
			say("ipa: a file to look at, %lld bytes", (long long)s.st_size);
			offer(path);
			return;
		}
	}
	if (grows) {
		dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 2 * NSEC_PER_SEC), work_queue, ^{ look_around(); });
	}
}

/* what changes in it is told to `changed', on the work's queue; nil: it cannot be watched */
static dispatch_source_t
watch(NSString *place, void (^changed)(void))
{
	const int fd = open(place.fileSystemRepresentation, O_EVTONLY | O_CLOEXEC);

	if (fd < 0) {
		say("ipa: a folder cannot be watched: %s", strerror(errno));
		return nil;
	}
	const dispatch_source_t source = dispatch_source_create(DISPATCH_SOURCE_TYPE_VNODE, (uintptr_t)fd, DISPATCH_VNODE_WRITE, work_queue);

	dispatch_source_set_event_handler(source, changed);
	dispatch_source_set_cancel_handler(source, ^{ close(fd); });
	dispatch_resume(source);
	return source;
}

/*
 * Files' folders: "On My iPhone" is the "File Provider Storage" of a group of iOS's own, and it has a Downloads. (Round 155: that
 * group was looked for by its name, which a file of iOS's in each group says, and SpringBoard never found it: in builds 147 and 148
 * nobody was asked anything. Every group with such a folder is watched now; there are three.) None yet: Files makes it when it is
 * opened for the first time.
 */
static void
seek_folders(void)
{
	NSFileManager *fm = NSFileManager.defaultManager;
	NSError *error = nil;
	NSArray *all = [fm contentsOfDirectoryAtPath:GROUPS error:&error];
	const NSUInteger had = places.count;

	for (NSString *one in all) {
		NSString *storage = [[GROUPS stringByAppendingPathComponent:one] stringByAppendingPathComponent:STORAGE];

		for (NSString *place in @[storage, [storage stringByAppendingPathComponent:@"Downloads"]]) {
			BOOL is_folder = NO;

			if (places.count < 24 && ![places containsObject:place] && [fm fileExistsAtPath:place isDirectory:&is_folder] && is_folder) {
				const dispatch_source_t source = watch(place, ^{
					seek_folders();         /* (Downloads may be made later) */
					look_around();
				});

				if (source != nil) {
					[places addObject:place];
					[sources addObject:source];
				}
			}
		}
	}
	if (places.count != had || !sought) {
		say("ipa: %lu groups, %lu folders of Files watched; the groups' folder: error %ld", (unsigned long)all.count, (unsigned long)places.count,
		    (long)error.code);
	}
	sought = true;
	if (groups == nil) {
		/* (who makes a group goes on writing in it for a moment) */
		groups = watch(GROUPS, ^{
			dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 3 * NSEC_PER_SEC), work_queue, ^{ seek_folders(); look_around(); });
		});
	}
	if (places.count == 0) {
		/* (its folder is made in a group that is there: nothing above it says so) */
		dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 30 * NSEC_PER_SEC), work_queue, ^{ seek_folders(); look_around(); });
	}
}

static void
begin(void)
{
	NSFileManager *fm = NSFileManager.defaultManager;
	const int mark = open(STARTS, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);

	if (mark < 0 && errno == EEXIST) {
		/* SpringBoard ended in here the last time: once without it, so that it cannot end again and again */
		(void)unlink(STARTS);
		say("ipa: SpringBoard ended here at its last start: nothing until it starts again");
		return;
	}
	if (mark >= 0) {
		close(mark);
	}

	[asked addObjectsFromArray:strings_only([NSArray arrayWithContentsOfURL:[NSURL fileURLWithPath:ASKED] error:NULL])];
	/* what an installation cut short left behind */
	(void)[fm removeItemAtPath:WORK error:NULL];
	(void)unlink(STARTS);
	/* (from here on the kernel takes a file from the PC: until this folder is there it says that nobody would) */
	if ([fm createDirectoryAtPath:SENT withIntermediateDirectories:YES attributes:nil error:NULL]) {
		const dispatch_source_t sent = watch(SENT, ^{ look_around(); });

		if (sent != nil) {
			[sources addObject:sent];
		}
	}
	seek_folders();
	look_around();
}

/* ---- installd -------------------------------------------------------------------------------------------------------------- */

static BOOL
enforcement_is_off(id self, SEL s)
{
	(void)self;
	(void)s;
	return YES;
}

__attribute__((constructor)) static void
start(void)
{
	log_handle = os_log_create("dev.b2l.ipa", "installer");
	if (strcmp(getprogname(), "installd") == 0) {
		const Method m = class_getInstanceMethod(objc_getClass("MIDaemonConfiguration"), sel_registerName("codeSigningEnforcementIsDisabled"));

		if (m != NULL) {
			method_setImplementation(m, (IMP)enforcement_is_off);
		}
		say("ipa: installd %s that signatures are not enforced here", m != NULL ? "knows" : "CANNOT BE TOLD");
		return;
	}
	if (strcmp(getprogname(), "SpringBoard") != 0) {
		return;
	}
	work_queue = dispatch_queue_create("dev.b2l.ipa", dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL_WITH_AUTORELEASE_POOL, QOS_CLASS_USER_INITIATED, 0));
	asked = [NSMutableArray array];
	places = [NSMutableArray array];
	sources = [NSMutableArray array];
	dispatch_async(work_queue, ^{ (void)[NSFileManager.defaultManager removeItemAtPath:SENT error:NULL]; });      /* of the last start */
	/* (after the Home screen's first minute: the start is not made longer, and Files' folder is there by then) */
	dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 60 * NSEC_PER_SEC), work_queue, ^{ begin(); });
}

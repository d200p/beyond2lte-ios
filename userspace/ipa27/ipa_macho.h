/*
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * The phone's own installer of .ipa files (S10 port, round 153): one program of an app, looked at and signed in place.
 *
 * iOS starts nothing without a signature's facts: which app it is (the identifier), what it may do (the entitlements) and the hash of
 * each page. This kernel checks no signature, but installd reads those facts and so do the kernel's own answers about a process. So a
 * program gets a signature of its own, an "ad hoc" one: true hashes, and nobody's name on it.
 *
 * A program whose pages are encrypted (LC_ENCRYPTION_INFO_64 with a cryptid) is FairPlay's: its keys are Apple's to give, and it
 * is refused, not opened.
 *
 * Pure C and one buffer at a time, for tests/test_ipa_sign.py. Whoever includes it gives ipa_sha256(data, length, out[32])
 * and ipa_room(size), where a signed program is written.
 */
#ifndef IPA_MACHO_H
#define IPA_MACHO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

void ipa_sha256(const void *data, size_t length, uint8_t out[32]);
void *ipa_room(size_t size);                    /* zeroes; NULL: there is none */

enum ipa_verdict {
	IPA_OK = 0,
	IPA_NOT_A_PROGRAM,              /* no Mach-O, or a broken one */
	IPA_ENCRYPTED,                  /* FairPlay */
	IPA_TOO_OLD,                    /* only 32-bit code */
	IPA_OTHER_SYSTEM,               /* made for a Mac, a simulator, a watch */
	IPA_NO_ROOM,                    /* no signature and no room for the command that says where one is */
	IPA_NO_MEMORY,
};

struct ipa_program {
	const uint8_t   *at;            /* the slice this phone runs, in the file */
	size_t          size;
	uint32_t        type;           /* 2 a program, 6 a library, 8 a bundle */
	uint32_t        platform, min_os;       /* 2 iOS; 0x000f0000 is 15.0 */
	uint32_t        commands_end;   /* after the load commands */
	uint32_t        room_end;       /* where the first section begins */
	uint32_t        linkedit;       /* __LINKEDIT's command, from the slice's beginning */
	uint32_t        signature_command, signature_at, signature_size;        /* 0: there is none */
	uint64_t        text_at, text_size;
	bool            arm64e;
};

static inline uint32_t ipa_le32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static inline uint64_t ipa_le64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static inline uint32_t ipa_be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static inline void ipa_put32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static inline void ipa_put64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }
static inline void ipa_be_put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static inline void ipa_be_put64(uint8_t *p, uint64_t v) { ipa_be_put32(p, (uint32_t)(v >> 32)); ipa_be_put32(p + 4, (uint32_t)v); }

#define IPA_CPU_ARM64   0x0100000cu
#define IPA_MACHO64     0xfeedfacfu

/* is it a Mach-O of any kind (its first four bytes) */
static inline bool
ipa_is_macho(const uint8_t *d, size_t size)
{
	if (size < 32) {
		return false;
	}
	const uint32_t magic = ipa_le32(d), swapped = ipa_be32(d);

	/* (a Java class begins as a fat file does: its "count" is a version, 45 or more) */
	return magic == IPA_MACHO64 || magic == 0xfeedfaceu || ((swapped == 0xcafebabeu || swapped == 0xcafebabfu) && ipa_be32(d + 4) < 30);
}

/* the slice for this phone: arm64, or arm64e when there is nothing else */
static inline enum ipa_verdict
ipa_slice(const uint8_t *d, size_t size, const uint8_t **slice, size_t *slice_size)
{
	bool old = false, found = false, other = false;

	if (!ipa_is_macho(d, size)) {
		return IPA_NOT_A_PROGRAM;
	}
	if (ipa_le32(d) == 0xfeedfaceu) {
		return IPA_TOO_OLD;
	}
	if (ipa_le32(d) == IPA_MACHO64) {
		*slice = d;
		*slice_size = size;
		return ipa_le32(d + 4) == IPA_CPU_ARM64 ? IPA_OK : IPA_OTHER_SYSTEM;
	}
	const bool wide = ipa_be32(d) == 0xcafebabfu;
	const uint32_t count = ipa_be32(d + 4), each = wide ? 32 : 20;

	if (8 + (uint64_t)count * each > size) {
		return IPA_NOT_A_PROGRAM;
	}
	for (uint32_t i = 0; i < count; i++) {
		const uint8_t *a = d + 8 + i * each;
		const uint32_t cpu = ipa_be32(a), sub = ipa_be32(a + 4) & 0xffffff;
		const uint64_t at = wide ? (uint64_t)ipa_be32(a + 8) << 32 | ipa_be32(a + 12) : ipa_be32(a + 8);
		const uint64_t bytes = wide ? (uint64_t)ipa_be32(a + 16) << 32 | ipa_be32(a + 20) : ipa_be32(a + 12);

		old |= cpu == 12;
		other |= cpu != 12 && cpu != IPA_CPU_ARM64;
		if (cpu != IPA_CPU_ARM64 || (found && sub == 2)) {
			continue;
		}
		if (at > size || bytes > size - at || bytes < 32 || ipa_le32(d + at) != IPA_MACHO64) {
			return IPA_NOT_A_PROGRAM;
		}
		*slice = d + at;
		*slice_size = (size_t)bytes;
		found = true;
	}
	return found ? IPA_OK : old ? IPA_TOO_OLD : other ? IPA_OTHER_SYSTEM : IPA_NOT_A_PROGRAM;
}

/* what it is; every offset checked against the slice's size */
static inline enum ipa_verdict
ipa_look(const uint8_t *d, size_t size, struct ipa_program *p)
{
	enum ipa_verdict v;

	memset(p, 0, sizeof(*p));
	if ((v = ipa_slice(d, size, &p->at, &p->size)) != IPA_OK) {
		return v;
	}
	d = p->at;
	const uint32_t count = ipa_le32(d + 16), bytes = ipa_le32(d + 20);
	uint32_t at = 32;

	p->type = ipa_le32(d + 12);
	p->arm64e = (ipa_le32(d + 8) & 0xffffff) == 2;
	if (bytes > p->size - 32) {
		return IPA_NOT_A_PROGRAM;
	}
	p->commands_end = 32 + bytes;
	p->room_end = p->size > UINT32_MAX ? UINT32_MAX : (uint32_t)p->size;
	for (uint32_t i = 0; i < count; i++) {
		if (p->commands_end - at < 8) {
			return IPA_NOT_A_PROGRAM;
		}
		const uint8_t *c = d + at;
		const uint32_t what = ipa_le32(c), length = ipa_le32(c + 4);

		if (length < 8 || length > p->commands_end - at) {
			return IPA_NOT_A_PROGRAM;
		}
		if (what == 0x19 && length >= 72) {                     /* LC_SEGMENT_64 */
			const uint64_t file_at = ipa_le64(c + 40), file_size = ipa_le64(c + 48);
			const uint32_t sections = ipa_le32(c + 64);

			if (file_at > p->size || file_size > p->size - file_at || sections > (length - 72) / 80) {
				return IPA_NOT_A_PROGRAM;
			}
			if (memcmp(c + 8, "__LINKEDIT\0\0\0\0\0", 16) == 0) {
				p->linkedit = at;
			} else if (memcmp(c + 8, "__TEXT\0\0\0\0\0\0\0\0\0", 16) == 0) {
				p->text_at = file_at;
				p->text_size = file_size;
			}
			for (uint32_t s = 0; s < sections; s++) {
				const uint8_t *q = c + 72 + s * 80;
				const uint32_t from = ipa_le32(q + 48);

				if (ipa_le64(q + 40) != 0 && from != 0 && from < p->room_end) {
					p->room_end = from;
				}
			}
		} else if (what == 0x1d && length >= 16) {              /* LC_CODE_SIGNATURE */
			p->signature_command = at;
			p->signature_at = ipa_le32(c + 8);
			p->signature_size = ipa_le32(c + 12);
			if (p->signature_at > p->size || p->signature_size > p->size - p->signature_at) {
				return IPA_NOT_A_PROGRAM;
			}
		} else if ((what == 0x2c || what == 0x21) && length >= 20) {    /* LC_ENCRYPTION_INFO_64, and the old one */
			if (ipa_le32(c + 16) != 0) {
				v = IPA_ENCRYPTED;
			}
		} else if (what == 0x32 && length >= 24) {              /* LC_BUILD_VERSION */
			p->platform = ipa_le32(c + 8);
			p->min_os = ipa_le32(c + 12);
		} else if (what == 0x25 && length >= 16) {              /* LC_VERSION_MIN_IPHONEOS */
			p->platform = 2;
			p->min_os = ipa_le32(c + 8);
		} else if (what == 0x24 || what == 0x2f || what == 0x30) {      /* a Mac's, a television's, a watch's */
			p->platform = what;
		}
		at += length;
	}
	if (p->linkedit == 0) {
		return IPA_NOT_A_PROGRAM;
	}
	if (v == IPA_OK && p->platform != 0 && p->platform != 2) {
		v = IPA_OTHER_SYSTEM;
	}
	return v;
}

/* what goes into a signature beside the program itself (NULL: not there) */
struct ipa_facts {
	const char      *identifier;
	const void      *info;          size_t info_size;               /* Info.plist, as it is on the disk */
	const void      *resources;     size_t resources_size;          /* _CodeSignature/CodeResources */
	const void      *entitlements;  size_t entitlements_size;       /* XML */
	const void      *der;           size_t der_size;                /* the same, in DER */
};

#define IPA_PAGE        4096u
#define IPA_CD_HEAD     88u                     /* a CodeDirectory of version 0x20400 */

static inline size_t ipa_up(size_t n, size_t to) { return (n + to - 1) / to * to; }

/*
 * The slice with a signature made of `facts' in place of the one it had: in ipa_room(), NULL and why not in *verdict. Everything the
 * program had after its old signature's beginning goes: nothing else is ever there.
 */
static inline uint8_t *
ipa_sign(const struct ipa_program *p, const struct ipa_facts *facts, size_t *out_size, enum ipa_verdict *verdict)
{
	const uint32_t code = (uint32_t)(p->signature_command != 0 && p->signature_at != 0 ? p->signature_at : ipa_up(p->size, 16));
	const uint32_t pages = (code + IPA_PAGE - 1) / IPA_PAGE;
	const bool entitled = facts->entitlements != NULL, der = facts->der != NULL;
	const uint32_t special = der ? 7 : entitled ? 5 : 3;
	const size_t name = strlen(facts->identifier) + 1;
	const uint32_t hashes = (uint32_t)(IPA_CD_HEAD + name + special * 32);
	const uint32_t directory = hashes + pages * 32, blobs = 3 + (entitled ? 1 : 0) + (der ? 1 : 0);
	const uint32_t entitlements_blob = entitled ? (uint32_t)facts->entitlements_size + 8 : 0, der_blob = der ? (uint32_t)facts->der_size + 8 : 0;
	const uint32_t head = 12 + blobs * 8, length = head + directory + 12 + entitlements_blob + der_blob + 8;
	const size_t total = code + ipa_up(length, 16);
	uint8_t *out;

	*verdict = IPA_OK;
	if (p->size > 0x7fffffffu || total > 0x7fffffffu || name > 1024 || p->signature_at > p->size ||
	    (p->signature_command != 0 && p->signature_at != 0 && p->signature_at < p->commands_end)) {
		*verdict = IPA_NOT_A_PROGRAM;
		return NULL;
	}
	if (p->signature_command == 0 && (p->room_end < p->commands_end || p->room_end - p->commands_end < 16)) {
		*verdict = IPA_NO_ROOM;
		return NULL;
	}
	if ((out = ipa_room(total)) == NULL) {
		*verdict = IPA_NO_MEMORY;
		return NULL;
	}
	memcpy(out, p->at, code < p->size ? code : p->size);

	/* the load commands: where the signature is, and __LINKEDIT up to its end */
	uint32_t command = p->signature_command;

	if (command == 0) {
		command = p->commands_end;
		ipa_put32(out + command, 0x1d);
		ipa_put32(out + command + 4, 16);
		ipa_put32(out + 16, ipa_le32(out + 16) + 1);
		ipa_put32(out + 20, ipa_le32(out + 20) + 16);
	}
	ipa_put32(out + command + 8, code);
	ipa_put32(out + command + 12, (uint32_t)(total - code));
	const uint64_t linkedit = total - ipa_le64(out + p->linkedit + 40);

	ipa_put64(out + p->linkedit + 48, linkedit);
	if (ipa_le64(out + p->linkedit + 32) < linkedit) {
		ipa_put64(out + p->linkedit + 32, ipa_up((size_t)linkedit, 0x4000));
	}

	/* the blobs, one after the other; the directory's own hashes last */
	uint8_t *s = out + code, *cd = s + head, *requirements = cd + directory, *next = requirements + 12;
	uint32_t slot = 0;
	const uint32_t kinds[5] = { 0, 2, 5, 7, 0x10000 };

	ipa_be_put32(s, 0xfade0cc0);
	ipa_be_put32(s + 4, length);
	ipa_be_put32(s + 8, blobs);
	ipa_be_put32(requirements, 0xfade0c01);
	ipa_be_put32(requirements + 4, 12);
	for (uint32_t k = 0; k < 5; k++) {
		const uint8_t *blob = k == 0 ? cd : k == 1 ? requirements : next;

		if ((k == 2 && !entitled) || (k == 3 && !der)) {
			continue;
		}
		ipa_be_put32(s + 12 + slot * 8, kinds[k]);
		ipa_be_put32(s + 16 + slot * 8, (uint32_t)(blob - s));
		slot++;
		if (k < 2) {
			continue;
		}
		const uint32_t bytes = k == 2 ? entitlements_blob : k == 3 ? der_blob : 8;

		ipa_be_put32(next, k == 2 ? 0xfade7171 : k == 3 ? 0xfade7172 : 0xfade0b01);
		ipa_be_put32(next + 4, bytes);
		if (k < 4) {
			memcpy(next + 8, k == 2 ? facts->entitlements : facts->der, bytes - 8);
			ipa_sha256(next, bytes, cd + hashes - (k == 2 ? 5 : 7) * 32);
		}
		next += bytes;
	}
	ipa_be_put32(cd, 0xfade0c02);
	ipa_be_put32(cd + 4, directory);
	ipa_be_put32(cd + 8, 0x20400);
	ipa_be_put32(cd + 12, 2);                               /* ad hoc: signed by nobody */
	ipa_be_put32(cd + 16, hashes);
	ipa_be_put32(cd + 20, IPA_CD_HEAD);
	ipa_be_put32(cd + 24, special);
	ipa_be_put32(cd + 28, pages);
	ipa_be_put32(cd + 32, code);
	cd[36] = 32;                                            /* a hash's bytes, SHA-256, no platform, pages of 2^12 */
	cd[37] = 2;
	cd[39] = 12;
	ipa_be_put64(cd + 64, p->text_at);
	ipa_be_put64(cd + 72, p->text_size);
	ipa_be_put64(cd + 80, p->type == 2 ? 1 : 0);            /* a main program */
	memcpy(cd + IPA_CD_HEAD, facts->identifier, name);
	if (facts->info != NULL) {
		ipa_sha256(facts->info, facts->info_size, cd + hashes - 32);
	}
	ipa_sha256(requirements, 12, cd + hashes - 2 * 32);
	if (facts->resources != NULL) {
		ipa_sha256(facts->resources, facts->resources_size, cd + hashes - 3 * 32);
	}
	for (uint32_t i = 0; i < pages; i++) {
		const uint32_t from = i * IPA_PAGE;

		ipa_sha256(out + from, code - from < IPA_PAGE ? code - from : IPA_PAGE, cd + hashes + i * 32);
	}
	*out_size = total;
	return out;
}

/*
 * Does the signature it came with name one of the App Store's own certificates: with no encryption left, a copy whose protection was
 * taken away. The names are in the CMS blob as they are.
 */
static inline bool
ipa_store_signed(const struct ipa_program *p)
{
	static const char name[] = "Apple iPhone OS Application Signing";
	const uint8_t *s = p->at + p->signature_at;

	for (uint32_t i = 0; p->signature_size >= sizeof(name) - 1 && i <= p->signature_size - (sizeof(name) - 1); i++) {
		if (s[i] == 'A' && memcmp(s + i, name, sizeof(name) - 1) == 0) {
			return true;
		}
	}
	return false;
}

#endif

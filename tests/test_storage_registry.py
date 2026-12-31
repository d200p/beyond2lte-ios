#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Round 177: the flash in the registry (xnu-overlay/iokit/Kernel/arm/B2LStorage.cpp, whole, on a made-up IOKit), asked as iOS 27 asks:
MobileGestalt for disk0's Size, spaceattributiond from the system volume up to the device and down to its first disk, launchd for the one
property; and what nobody may find there. Each rule is then broken once: the test has to notice."""
from pathlib import Path
import subprocess, sys, tempfile
ROOT = Path(__file__).resolve().parents[1]
SOURCE = (ROOT / "xnu-overlay/iokit/Kernel/arm/B2LStorage.cpp").read_text(encoding="utf-8")
CODE = "\n".join(l for l in SOURCE.splitlines() if not l.startswith("#include"))
MODEL = r"""
#include <cassert>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
typedef char io_name_t[128];
static int alive;
struct OSObject { int refs = 1; OSObject() { alive++; } static void *operator new(size_t n) { return calloc(1, n); } static void operator delete(void *p) { ::free(p); }
	virtual ~OSObject() { alive--; } void retain() { refs++; } void release() { assert(refs > 0); if (--refs == 0) delete this; } virtual bool init() { return true; } };
struct OSNumber : OSObject { unsigned long long v = 0; static OSNumber *withNumber(unsigned long long v, unsigned bits) { OSNumber *n = new OSNumber; n->v = bits == 64 ? v : v & ((1ull << bits) - 1); return n; } };
struct OSString : OSObject { const char *s = ""; static OSString *withCString(const char *s) { OSString *o = new OSString; o->s = s; return o; } };
struct OSArray : OSObject { const OSObject *at[4]; unsigned count = 0; static OSArray *withObjects(const OSObject *o[], unsigned n) { OSArray *a = new OSArray; for (a->count = 0; a->count < n; a->count++) { a->at[a->count] = o[a->count]; const_cast<OSObject *>(o[a->count])->retain(); } return a; }
	~OSArray() { while (count) const_cast<OSObject *>(at[--count])->release(); } };
struct OSDictionary : OSObject { static OSDictionary *withCapacity(unsigned) { return new OSDictionary; } OSObject *held = nullptr; const char *key = ""; bool setObject(const char *k, OSObject *o) { key = k; held = o; o->retain(); return true; } ~OSDictionary() { if (held) held->release(); } };
#define OSSafeReleaseNULL(x) do { if (x) (x)->release(); (x) = nullptr; } while (0)
#define OSDeclareDefaultStructors(c) public: virtual bool is(const char *n) const override { return !strcmp(n, #c) || super_is(n); } bool super_is(const char *n) const
#define OSDefineMetaClassAndStructors(c, base) bool c::super_is(const char *n) const { return base::is(n); }
#define OSTypeAlloc(c) (made_so_far++ == fail_at ? nullptr : new c())
static int made_so_far, fail_at = -1;
static OSObject *truth(bool v) { static OSObject *of[2]; if (of[v] == nullptr) of[v] = new OSObject; return of[v]; }
struct IOService : OSObject {
	IOService *parent = nullptr, *child[4]; int children = 0; bool registered = false; const char *name = "";
	struct { const char *key; OSObject *value; const char *text; } p[20]; int props = 0;
	virtual bool is(const char *n) const { return !strcmp(n, "IOService"); }
	~IOService() { while (props) if (p[--props].value) p[props].value->release(); }
	static IOService *getPlatform() { static IOService *s; if (s == nullptr) s = new IOService; return s; }
	bool attach(IOService *to) { parent = to; to->child[to->children++] = this; retain(); return true; }
	void detach(IOService *from) { assert(from->child[from->children - 1] == this); from->children--; parent = nullptr; release(); }
	virtual bool start(IOService *) { return true; }
	void setName(const char *n) { name = n; }
	void registerService() { registered = true; }
	void setProperty(const char *k, OSObject *o) { p[props].key = k; p[props].value = o; p[props++].text = nullptr; o->retain(); }
	void setProperty(const char *k, bool v) { setProperty(k, truth(v)); }
	void setProperty(const char *k, const char *v) { p[props].key = k; p[props].value = nullptr; p[props++].text = v; }
	OSObject *get(const char *k) { for (int i = 0; i < props; i++) if (!strcmp(p[i].key, k)) return p[i].value; return nullptr; }
	const char *text(const char *k) { for (int i = 0; i < props; i++) if (!strcmp(p[i].key, k)) return p[i].text; return nullptr; }
};
static char said[1024];
static void IOLog(const char *f, ...) { va_list a; va_start(a, f); const size_t n = strlen(said); vsnprintf(said + n, sizeof(said) - n, f, a); va_end(a); }
static int arg_disk0 = -1, arg_sizes = -1;
static bool PE_parse_boot_argn(const char *n, void *to, int) { const int v = !strcmp(n, "b2l_disk0") ? arg_disk0 : !strcmp(n, "b2l_app_sizes") ? arg_sizes : -1; if (v >= 0) memcpy(to, &v, 4); return v >= 0; }
"""
USE = r"""
/* the registry as a program sees it */
static IOService *by_name(IOService *at, const char *bsd) { const char *n = at->text("BSD Name"); if (n && !strcmp(n, bsd) && at->registered) return at; for (int i = 0; i < at->children; i++) if (IOService *s = by_name(at->child[i], bsd)) return s; return nullptr; }
static IOService *first(IOService *at, const char *cls) { for (int i = 0; i < at->children; i++) { if (at->child[i]->is(cls)) return at->child[i]; if (IOService *s = first(at->child[i], cls)) return s; } return nullptr; }
static unsigned long long number(IOService *s, const char *k) { OSObject *o = s ? s->get(k) : nullptr; return o ? static_cast<OSNumber *>(o)->v : 0; }
/* spaceattributiond's way to the capacity: 0 when it does not get there */
static unsigned long long capacity(IOService *all)
{
	IOService *volume = first(all, "AppleAPFSVolume"), *up;
	if (volume == nullptr || volume->get("Role") == nullptr) return 0;
	OSArray *roles = static_cast<OSArray *>(volume->get("Role"));
	if (roles->count != 1 || strcmp(static_cast<const OSString *>(roles->at[0])->s, "System")) return 0;
	if (!volume->parent->is("AppleAPFSContainer")) return 0;
	up = volume->parent->parent;
	const char *disk = up->text("BSD Name");
	if (disk == nullptr || (up = by_name(all, disk)) == nullptr) return 0;
	while (up != nullptr && !up->is("IOBlockStorageDevice")) up = up->parent;
	return up == nullptr ? 0 : number(first(up, "IOMedia"), "Size");
}
static IOService *fresh(void)
{
	IOService *all = IOService::getPlatform();
	all->children = 0; gB2LAppSizes = false; said[0] = 0; made_so_far = 0;
	return all;
}
int main(void)
{
	const unsigned long long flash = 31236096ull * 4096;
	OSObject *const yes = truth(true), *const no = truth(false);
	IOService *all = fresh();
	assert(!B2LStorageAnswers("filesystems:e-apfs"));                       /* (asked before there is anything) */
	B2LStoragePublish(flash, 4096, 4, 0, 1, 1);
	IOService *disk = by_name(all, "disk0");
	assert(disk != nullptr && disk->is("IOMedia") && number(disk, "Size") == flash && number(disk, "Preferred Block Size") == 4096 && number(disk, "BSD Major") == 4);
	assert(capacity(all) == flash);
	/* nothing that DiskArbitration would probe, or could take out */
	assert(disk->get("Whole") == yes && disk->get("Leaf") == no && disk->get("Removable") == no && disk->get("Ejectable") == no && disk->get("Writable") == no);
	assert(!strcmp(disk->text("Content"), "GUID_partition_scheme") && first(disk, "IOMedia") == nullptr);
	/* nothing by which APFS's tools find the volumes */
	assert(by_name(all, "disk1s1") == nullptr && by_name(all, "disk1s2") == nullptr && first(all, "AppleAPFSVolume")->get("RoleValue") == nullptr);
	/* launchd's one question */
	assert(B2LStorageAnswers("filesystems:e-apfs"));
	assert(!B2LStorageAnswers("filesystems") && !B2LStorageAnswers("filesystems:apfs") && !B2LStorageAnswers("filesystems:e-apfs2") && !B2LStorageAnswers("") && !B2LStorageAnswers("chosen:e-apfs"));
	assert(strstr(said, "disk0 of 127943 MB") && strstr(said, "are measured"));

	/* no APFS under iOS's data, or none under the system: the disk is there, the measurer stays away */
	all = fresh(); B2LStoragePublish(flash, 4096, 4, 0, 1, 0); assert(capacity(all) == flash && !B2LStorageAnswers("filesystems:e-apfs"));
	all = fresh(); B2LStoragePublish(flash, 4096, 4, 0, 0, 1); assert(by_name(all, "disk0") && capacity(all) == 0 && !B2LStorageAnswers("filesystems:e-apfs"));
	/* the boot arguments */
	all = fresh(); arg_sizes = 0; B2LStoragePublish(flash, 4096, 4, 0, 1, 1); assert(by_name(all, "disk0") && !B2LStorageAnswers("filesystems:e-apfs")); arg_sizes = -1;
	all = fresh(); arg_disk0 = 0; B2LStoragePublish(flash, 4096, 4, 0, 1, 1); assert(all->children == 0 && !B2LStorageAnswers("filesystems:e-apfs")); arg_disk0 = -1;
	/* no memory for any one of them: what is there is whole, nothing is lost, and the measurer is not started without its disk */
	for (fail_at = 0; fail_at < 5; fail_at++) {
		all = fresh();
		const int before = alive;
		B2LStoragePublish(flash, 4096, 4, 0, 1, 1);
		assert(!B2LStorageAnswers("filesystems:e-apfs") && (by_name(all, "disk0") != nullptr) == (fail_at >= 2) && capacity(all) == 0);
		if (fail_at == 0) assert(alive == before);
	}
	return 0;
}
"""
BROKEN = {
    "any property of filesystems": ("sizeof(io_name_t)) == 0", "11) == 0"),
    "a size of 32 bits": ('"Size", bytes, 64', '"Size", bytes, 32'),
    "a volume with a name": ('volume->setProperty("Role", roles);', 'volume->setProperty("Role", roles); volume->setProperty("BSD Name", "disk1s1");'),
    "started without its disk": ("sizes != 0 && dataVolume && volume != NULL", "sizes != 0 && dataVolume"),
    "a leaf": ('"Leaf", false', '"Leaf", true'),
    "a disk without a name above the volume": ('volumes->setProperty("BSD Name", "disk1");', ""),
}


def run(code, folder):
    source, program = Path(folder, "storage.cpp"), Path(folder, "storage")
    source.write_text(MODEL + code + USE, encoding="utf-8")
    subprocess.run(["c++", "-std=gnu++20", "-O1", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-invalid-offsetof", str(source), "-o", str(program)], check=True)
    return subprocess.run([str(program)], capture_output=True, text=True)


with tempfile.TemporaryDirectory() as folder:
    r = run(CODE, folder)
    assert r.returncode == 0, (r.stdout, r.stderr)
    for name, (what, instead) in BROKEN.items():
        assert CODE.count(what) == 1, name
        assert run(CODE.replace(what, instead), folder).returncode != 0, "not noticed: " + name
patch = (ROOT / "patches/0116-b2l-ripetuti.patch").read_text(encoding="utf-8")
assert "+iokit/Kernel/arm/B2LStorage.cpp optional iokitcpp b2l" in patch and patch.index("kIOReturnNotPrivileged") < patch.index("+	if (B2LStorageAnswers(name)) {")
print("the flash in the registry: disk0, the measurer's way to it, launchd's question, %d faults noticed PASS" % len(BROKEN))

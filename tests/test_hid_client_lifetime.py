#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""hid/B2LHID.cpp: an event client that ends while an event is on its way to it is still there when it arrives.

dispatchEvent calls the clients from a snapshot of the list, without the lock. The snapshot kept the records alive and
not the user clients they point to. The class and the functions are taken from the file; what is under them is a small
OSObject that counts, and that remembers who was called after its end.
"""
import os, pathlib, shutil, subprocess, tempfile

root = pathlib.Path(__file__).resolve().parents[1]
source = (root / 'xnu-overlay/iokit/Kernel/arm/hid/B2LHID.cpp').read_text(encoding='utf-8')


def part(start, end):
    a = source.index(start)
    return source[a:source.index(end, a)]


code = part('class IOHIDEventServiceClient : public OSObject {', '#define super IOService')
code += '#define super IOService\n'
code += part('bool\nIOHIDEventService::open(', 'IOHIDEvent *\nIOHIDEventService::copyEvent(')
body = r'''
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <vector>
#define APPLE_KEXT_OVERRIDE override
#ifndef __unused          /* macOS has it */
#define __unused __attribute__((unused))
#endif
#define IOLog(...) ((void)0)
#define OSDeclareDefaultStructors(c)
#define OSDefineMetaClassAndStructors(c, p)
#define OSTypeAlloc(T) (new T())
#define OSDynamicCast(T, o) (dynamic_cast<T *>(o))
#define OSSafeReleaseNULL(o) do { if (o) { (o)->release(); (o) = NULL; } } while (0)
typedef uint32_t IOOptionBits;
static int alive;
class OSObject {
public:
    OSObject() : count(1) { alive++; }
    void retain() const { assert(count > 0); count++; }
    void release() const { assert(count > 0); if (--count == 0) const_cast<OSObject *>(this)->free(); }
    mutable int count;
protected:
    virtual ~OSObject() {}
    virtual bool init() { return true; }
    virtual void free() { alive--; }        /* the memory stays, for the test to look at */
};
class OSArray : public OSObject {
public:
    static OSArray *withCapacity(unsigned) { return new OSArray(); }
    static OSArray *withArray(const OSArray *a, unsigned) { OSArray *c = new OSArray(); for (OSObject *o : a->all) c->setObject(o); return c; }
    bool setObject(OSObject *o) { o->retain(); all.push_back(o); return true; }
    unsigned getCount() const { return (unsigned)all.size(); }
    OSObject *getObject(unsigned i) const { return i < all.size() ? all[i] : NULL; }
    std::vector<OSObject *> all;
protected:
    void free() override { for (OSObject *o : all) o->release(); all.clear(); OSObject::free(); }
};
struct IOLock { bool held; };
static void IOLockLock(IOLock *l) { assert(!l->held); l->held = true; }
static void IOLockUnlock(IOLock *l) { assert(l->held); l->held = false; }
class IOHIDEvent : public OSObject { public: void setSenderID(uint64_t) {} };
class IOService : public OSObject {
public:
    const char *getName() const { return "test"; }
    uint64_t getRegistryEntryID() const { return 1; }
    virtual bool open(IOService *c, IOOptionBits o, void *a) { return handleOpen(c, o, a); }
    virtual void close(IOService *c, IOOptionBits o) { handleClose(c, o); }
    virtual bool handleOpen(IOService *, IOOptionBits, void *) { return false; }
    virtual void handleClose(IOService *, IOOptionBits) {}
    virtual bool handleIsOpen(const IOService *) const { return false; }
};
class IOHIDEventService : public IOService {
public:
    typedef void (*Action)(OSObject *, IOHIDEventService *, void *, IOHIDEvent *, IOOptionBits);
    using IOService::open;
    bool open(IOService *client, IOOptionBits options, void *context, Action action);
    void close(IOService *forClient, IOOptionBits options) override;
    bool handleOpen(IOService *client, IOOptionBits options, void *argument) override;
    void handleClose(IOService *client, IOOptionBits options) override;
    bool handleIsOpen(const IOService *client) const override;
    bool handleIsOpenLocked(const IOService *client) const;
    void dispatchEvent(IOHIDEvent *event, IOOptionBits options = 0);
    IOLock *_clientLock = new IOLock();
    OSArray *_clients = OSArray::withCapacity(2);
};
@CODE@
class Client : public IOService {
public:
    unsigned seen = 0;
    bool ended = false;
protected:
    void free() override { ended = true; IOService::free(); }
};
static Client *leaving;
static unsigned after_the_end;
static void action(OSObject *target, IOHIDEventService *service, void *, IOHIDEvent *, IOOptionBits)
{
    Client *me = static_cast<Client *>(target);
    after_the_end += me->ended;
    me->seen++;
    assert(!service->_clientLock->held);
    if (leaving) {                          /* backboardd ends now: its other client closes and goes */
        Client *c = leaving;
        leaving = NULL;
        service->close(c, 0);
        c->release();
    }
}
int main(void)
{
    IOHIDEventService *s = new IOHIDEventService;
    IOHIDEvent *e = new IOHIDEvent;
    Client *a = new Client, *b = new Client;
    const int before = alive;
    assert(s->open(a, 0, NULL, action) && s->open(b, 0, NULL, action) && !s->open(a, 0, NULL, action));
    assert(s->handleIsOpen(a) && s->handleIsOpen(b) && s->handleIsOpen(NULL));
    s->dispatchEvent(e);
    assert(a->seen == 1 && b->seen == 1 && !after_the_end);
    leaving = b;                            /* while the event is with a, b ends */
    s->dispatchEvent(e);
    assert(a->seen == 2 && b->seen == 2);
    assert(!after_the_end);                 /* a client was called after it was freed */
    assert(b->ended && !s->handleIsOpen(b));        /* and nothing keeps it afterwards */
    s->close(a, 0);
    assert(!a->ended && a->count == 1 && !s->handleIsOpen(NULL));
    a->release();
    assert(a->ended && alive == before - 2);        /* the records are gone too */
    return 0;
}
'''.replace('@CODE@', code)
with tempfile.TemporaryDirectory(prefix='b2l-hid-client-') as td:
    p = pathlib.Path(td)
    (p / 't.cpp').write_text(body)
    cc = os.environ.get('CXX') or shutil.which('clang++') or 'clang++'
    subprocess.run([*cc.split(), '-std=gnu++17', '-Wall', '-Wextra', '-Werror', str(p / 't.cpp'), '-o', str(p / 't')], check=True)
    subprocess.run([str(p / 't')], check=True)
print('a HID client that ends while an event is on its way PASS')

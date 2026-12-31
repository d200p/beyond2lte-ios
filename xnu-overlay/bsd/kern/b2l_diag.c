/* SPDX-License-Identifier: BSD-2-Clause
 * What the port writes in its log (b2l_diag_record), what iOS asks that this kernel has not got (b2l_miss), and the clocks iOS reads by sysctl.
 */
#ifndef B2L_DIAG_HOST_TEST
#include <sys/proc_internal.h>
#include <sys/systm.h>
#include <sys/sysctl.h>
#include <sys/errno.h>
#include <sys/time.h>
#include <IOKit/IOBSD.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include <arm64/b2l_diag.h>
#include <arm64/b2l_persistent_log.h>
#include "../../osfmk/arm64/b2l_clock24.h"

/*
 * Round 170: over the cable only. For a second every read of the counter that does not go through iOS's function is written down:
 * who still counts at 26 MHz (b2l_clock24.c). The first line is that function itself, and how often it is asked.
 */
static int
b2l_sysctl_clock SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    static struct b2l_clock_reader readers[32];
    static char text[2048];
    uint64_t not_known = 0;
    if (current_proc() != kernproc) return EPERM;
    if (req->oldptr == USER_ADDR_NULL) return SYSCTL_OUT(req, NULL, sizeof(text));
    b2l_clock_watch_begin();
    struct timespec second = { 1, 0 };
    (void)msleep(&readers, NULL, PZERO, "b2l_clock", &second);
    b2l_clock_watch_end();
    const unsigned n = b2l_clock_readers(readers, 32, &not_known);
    int used = snprintf(text, sizeof(text), "%u a second; reads made here since the start: %llu; the counter's readers in one second:\n",
        b2l_clock24 ? B2L_CLOCK_HZ : B2L_CLOCK_COUNTER_HZ, not_known);
    for (unsigned i = 0; i < n && used < (int)sizeof(text) - 80; i++)
        used += snprintf(text + used, sizeof(text) - (size_t)used, "%u at 0x%llx, %s\n", readers[i].times, readers[i].pc, readers[i].name);
    return SYSCTL_OUT(req, text, (size_t)used + 1);
}
SYSCTL_PROC(_kern, OID_AUTO, b2l_clock, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0,
    b2l_sysctl_clock, "A", "the clock's rate, and who reads the counter itself");

/* Round 122: see b2l_monotonic_seconds in B2LPlatformExpert.cpp. */
extern uint32_t b2l_monotonic_seconds(void);
extern uint64_t b2l_monotonic_usecs(uint64_t continuous);
static int
b2l_sysctl_monotonicclock SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    uint32_t seconds = b2l_monotonic_seconds();
    return SYSCTL_OUT(req, &seconds, sizeof(seconds));
}
SYSCTL_PROC(_kern, OID_AUTO, monotonicclock, CTLTYPE_INT | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0,
    b2l_sysctl_monotonicclock, "I", "seconds of a clock that is never set");

/*
 * Round 143: the same clock in microseconds, with mach_absolute_time() at that
 * moment for who gives room for it. PowerlogCore asked 171 times in boot 146
 * and dated its records without; timed asks too.
 *
 * Since round 149 it goes on from the PMIC's counter, as the seconds above do and an iPhone's does: timed keeps the last
 * (this clock, date) pair on the disk, and a clock that starts again with the phone is a time nobody is sure of until
 * there is a network (b2l_timed_pair.h; the files with pairs of the old count are emptied there).
 *
 * Not for the kernel itself: osfmk/kern/clock.c, which asks once at the start,
 * would take the time asleep from it instead of from the calendar.
 */
static int
b2l_sysctl_monotonicclock_usecs SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    uint64_t reply[2];
    if (current_proc() == kernproc) return ENOENT;
    reply[1] = mach_absolute_time();
    reply[0] = b2l_monotonic_usecs(mach_continuous_time());
    return SYSCTL_OUT(req, reply, req->oldptr != USER_ADDR_NULL && req->oldlen < sizeof(reply) ? sizeof(reply[0]) : sizeof(reply));
}
SYSCTL_PROC(_kern, OID_AUTO, monotonicclock_usecs, CTLTYPE_OPAQUE | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0,
    b2l_sysctl_monotonicclock_usecs, "S,monotonic_time", "microseconds of that clock, and mach_absolute_time() then");
static const uint64_t b2l_monotonicclock_rate = 1;
SYSCTL_QUAD(_kern, OID_AUTO, monotonicclock_rate_usecs, CTLFLAG_RD | CTLFLAG_LOCKED,
    __DECONST(uint64_t *, &b2l_monotonicclock_rate), "its step, in microseconds");

/*
 * Round 144: what CoreTime adds to that clock to have the date, in microseconds: timed puts it here once it knows the
 * time. Since the clock itself is there (round 143) CoreTime takes the phone for one with a power chip that keeps
 * both, and stopped working the number out by itself: "Could not get/set kern.monotoniclock_offset_usecs". The name is
 * Apple's, without the second c. Until timed has spoken this is worked out from
 * the date the PMIC gave (round 145; 0, "not known", when it gave none). Set by who may set the time.
 */
extern int64_t b2l_clock_offset_usecs(void);            /* B2LPlatformExpert.cpp */
static int
b2l_sysctl_monotonicclock_offset SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    static int64_t offset;
    int64_t value = __atomic_load_n(&offset, __ATOMIC_RELAXED);
    if (value == 0) value = b2l_clock_offset_usecs();
    int error = SYSCTL_OUT(req, &value, sizeof(value));
    if (error || req->newptr == USER_ADDR_NULL) return error;
    if (!IOCurrentTaskHasEntitlement(SETTIME_ENTITLEMENT)) return EPERM;
    if (req->newlen != sizeof(value)) return EINVAL;
    error = SYSCTL_IN(req, &value, sizeof(value));
    if (!error) __atomic_store_n(&offset, value, __ATOMIC_RELAXED);
    return error;
}
SYSCTL_PROC(_kern, OID_AUTO, monotoniclock_offset_usecs, CTLTYPE_QUAD | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED, NULL, 0,
    b2l_sysctl_monotonicclock_offset, "Q", "microseconds from that clock to the date");
#endif
#include "b2l_miss.h"

void b2l_diag_record(const char *fmt,...)
{
    char text[640];va_list ap;va_start(ap,fmt);
    int n=vsnprintf(text,sizeof(text),fmt,ap);va_end(ap);
    if(n<=0)return;
    size_t used=(size_t)n<sizeof(text)?(size_t)n:sizeof(text)-1;
    if((size_t)n>=sizeof(text))text[used-1]='\n';
    b2l_log_append_bytes(text,used);
}
/* Round 126: what iOS asks and this kernel does not have (b2l_miss.h says what
 * is counted and when a line is written). Boot argument b2l_miss=0: nothing. */
void b2l_miss(const char *kind,const char *what,const char *detail,uint64_t a,uint64_t b)
{
#ifndef B2L_DIAG_HOST_TEST
    static int on=-1;
    int v=__atomic_load_n(&on,__ATOMIC_RELAXED);
    if(v<0){
        int requested=1;PE_parse_boot_argn("b2l_miss",&requested,sizeof(requested));
        v=requested!=0;__atomic_store_n(&on,v,__ATOMIC_RELAXED);
    }
    if(!v)return;
#endif
    uint32_t count=0;bool dropped=false;
    if(!b2l_miss_note(kind,what,detail,a,&count,&dropped)){
        if(dropped)b2l_diag_record("B2L MISS: no room left for another %s: the list is not complete\n",
            b2l_miss_is_property(kind)?"property":"request");
        return;
    }
    char who[33];who[0]=0;proc_selfname(who,sizeof(who));
    b2l_diag_record("B2L MISS: %s %.96s%s%.64s 0x%llx 0x%llx by %s[%d], %u so far\n",kind?kind:"?",what?what:"-",
        detail?" ":"",detail?detail:"",a,b,who,proc_selfpid(),count);
}

/* SPDX-License-Identifier: BSD-2-Clause
 * Pins and HSI2C transfer sequence from the user's UEFI_beyond2lte sources.
 * GPIO is read-only. Touch does not update firmware or voltages; in the dark it goes without power (b2l_touch_power.h).
 * Implements touch-branch reset-before-transfer / clear / functions / sense-on.
 */
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOInterruptEventSource.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/clock.h>
#include <arm64/b2l_early.h>
#include <arm64/b2l_diag.h>
#include <pexpert/pexpert.h>
#include <pexpert/device_tree.h>
extern "C" {
#include "B2LSecTsParser.h"
#include "b2l_touch_bus.h"
#include "b2l_bus_free.h"
#include "b2l_touch_pace.h"
#include "b2l_touch_kinds.h"
#include "b2l_touch_power.h"
#include "b2l_touch_tap.h"
#include "b2l_input_rest.h"
}
extern "C" int b2l_pmic_rw(uint32_t type,uint32_t reg,uint32_t func,uint8_t *v);    /* B2LMali.cpp: 0 done; func 0 read, 1 write */
extern "C" void b2l_hid_key(int,int);
extern "C" void b2l_touch_side_key(void);
extern "C" void b2l_jack_line(int low);     /* B2LJack.h: the codec's line, gpa2-2, beside the side button's */
extern "C" void b2l_power_request_recovery(void);
extern "C" void b2l_power_save_now(void);              /* B2LPower.cpp: the side key and volume down, held */
extern "C" void b2l_hid_touch(int,int,int,int);
extern "C" void b2l_native_cache_input_activity(void);
extern "C" int b2l_fb_display_is_off(void);
extern "C" uint32_t b2l_report_apart(uint32_t seconds);  /* osfmk/arm64/b2l_persistent_log.c: rarer in a long dark */
extern "C" void b2l_fb_answer_finger(int);       /* B2LFramebuffer.cpp: how the screen answers */
extern "C" void b2l_cpu_touch_boost(void);      /* B2LMali.cpp: the CPUs up at once */
extern "C" uint32_t b2l_pins_watch(uint32_t pins,void (*tell)(void *),void *who);       /* B2LWakePins.h, and the three below */
extern "C" uint32_t b2l_pins_levels(void);
extern "C" void b2l_pins_open(uint32_t pins);
extern "C" uint32_t b2l_pins_shut(void);
/* Boot 62: with the display off the touch reads went on, 50 a second at about
 * 2 ms of polled bus each (9 % of a core), through 4.4 h of standby that cost 52 %
 * of the battery. Display off: no touch reads, the keys alone. */
/* Display on: b2l_touch_bus.h, 8 ms while a finger moves and 16 ms at rest. */
/* Round 142: every 100 ms and two looks to believe a key, a press shorter than 100 to 200 ms was no press: the power
 * key had to be pressed twice to light the screen. Now every 30 ms, and again 8 ms after a look that found a change;
 * four registers read, no bus: 33 times a second instead of 10. Round 177: and once nothing goes on, asleep until one of the pins
 * says so (b2l_input_rest.h; boot argument b2l_input_irq=0: every 30 ms, all night). */
#define B2L_INPUT_STANDBY_MS   30
#define B2L_INPUT_SETTLE_MS    8
/* Round 140, b2l_touch_pace.h: how many times a second iOS is told where a moving finger is, 0 for each report as it
 * comes. Boot argument b2l_touch_hz, then the console's `touch`; a change waits until no finger is down. */
static unsigned gB2LTouchHz=B2L_TOUCH_HZ;
extern "C" unsigned b2l_touch_hz_set(int hz){
    if(hz==0||(hz>=60&&hz<=1000))__atomic_store_n(&gB2LTouchHz,(unsigned)hz,__ATOMIC_RELAXED);
    return __atomic_load_n(&gB2LTouchHz,__ATOMIC_RELAXED);
}
class B2LInput : public IOService {
    OSDeclareDefaultStructors(B2LInput);
    IOMemoryDescriptor *gpioDesc,*i2cDesc;
    IOMemoryMap *gpioMap,*i2cMap;
    IOWorkLoop *loop;
    IOTimerEventSource *timer;
    IOInterruptEventSource *told_by;    /* a pin that moved, or somebody who wants a look now */
    struct b2l_input_rest rest;
    volatile uint32_t called;           /* since the last look */
    volatile uint8_t *gpio,*i2c;
    bool cutSaved;      /* side key and volume down: this hold was seen to */
    bool stable[4],candidate[4],touch,touchResting,told;
    /* Round 164, b2l_touch_power.h: the chip without power in the dark. */
    struct b2l_touch_power power;
    uint64_t lastKeyUS;
    uint32_t slowestStart;
    bool asking;        /* it has just got its power: that it does not answer yet is no failure */
    static bool powerRead(void*,uint8_t reg,uint8_t *v);
    static bool powerWrite(void*,uint8_t reg,uint8_t v);
    void touchPower(uint64_t now,bool dark,bool may);
    struct b2l_touch_tap tap;      /* round 167: two taps in the dark */
    uint64_t darkUS;               /* since when the display is off */
    void touchTap(uint64_t now,bool dark,bool wanted);
    unsigned debounce[4],failures,keyLogs,transferLogs,timeoutUS;
    unsigned initAttempts,inits;
    bool initPending,worked;
    uint64_t nextInitUS;
    uint64_t pollCount,eventCount,updateCount,bulkCount,transferFailures;
    uint64_t lastPollStart,lastDiagnostic,lastDiagnosticUpdates,maxPollGapUS,maxPollWorkUS,chordStart,cutStart;
    unsigned maxPending;
    uint64_t transferTimeUS,maxTransferUS;
    /* Round 124: the bus at 400 kHz; slowBus goes back to the timing found at boot. */
    uint32_t bootTiming[3],fastTiming[3];
    bool slowBus;
    uint64_t lastEventUS;
    struct b2l_touch_line line;
    struct b2l_touch_pace pace;
    struct b2l_touch_kinds kinds;
    uint64_t lastKeysUS,firstFailUS;
    static uint64_t uptimeUS(){uint64_t ns=0;absolutetime_to_nanoseconds(mach_absolute_time(),&ns);return ns/1000;}
    uint8_t lastCommand;
    B2L_SEC_TS_TOUCHES touches;   /* round 136: every finger the panel tells of, not the first only */
    static void poll(OSObject*,IOTimerEventSource*);
    static void pinMoved(void *self);
    static void pinCalled(OSObject*,IOInterruptEventSource*,int);
    void sleepUntil(IOTimerEventSource *sender,uint64_t now,bool dark,bool busy,unsigned ms);
    void initializeTouch();
    void freeBus();
    /* Round 171: what the chip said of itself in this look (b2l_touch_kinds.h); its power taken and given while it is wanted. */
    unsigned says[4];
    bool chipSays(const uint8_t *event);
    void answerChip(uint64_t now);
    bool cyclePower();
    const char *setUpTouch(uint8_t *boot,uint8_t *integrity,uint8_t device[5]);
    /* No finger is left down: each that iOS knows of is lifted, and the first one always. */
    void liftAll(){
        for(unsigned f=0;f<B2L_SEC_TS_FINGERS;++f){
            B2L_SEC_TS_POINTER &p=touches.Finger[f];
            if(!b2l_touch_pace_off(&pace,f,b2l_hid_touch)&&f==0)b2l_hid_touch(0,0,p.X,p.Y);
            p.Active=0;
        }
    }
    uint32_t r(unsigned off){uint32_t v=*(volatile uint32_t*)(i2c+off);__asm__ volatile("dmb oshld":::"memory");return v;}
    void w(unsigned off,uint32_t v){*(volatile uint32_t*)(i2c+off)=v;__asm__ volatile("dsb oshst":::"memory");}
    void quiesce(){w(0x20,0);w(0x24,r(0x24));w(0x44,r(0x44)&~(1u<<31));w(0,r(0)&~0xc0u);}
    void busTiming(){const uint32_t *t=slowBus?bootTiming:fastTiming;if(bootTiming[0]&&bootTiming[1]){w(0x60,t[0]);w(0x64,t[1]);w(0x68,t[2]);}}
    void resetController(){w(0,r(0)|(1u<<31));w(0,r(0)&~(1u<<31));busTiming();w(0,8);w(8,0x00ffffff);w(0x40,r(0x40)|(1u<<31));}
    void transferFailure(bool read,unsigned n,unsigned at,unsigned budgetUS,uint64_t elapsedUS){
        if(!asking&&transferLogs++<12)b2l_diag_record("B2L TOUCH: cmd=0x%x read=%d bytes=%u done=%u timeout_us=%u elapsed_us=%llu ctrl=0x%x int=0x%x err=0x%x trans=0x%x fifo=0x%x addr=0x%x fs1=0x%x fs2=0x%x\n",
            lastCommand,read,n,at,budgetUS,elapsedUS,r(0),r(0x24),r(0x2c),r(0x50),r(0x30),r(0x70),r(0x60),r(0x64));
    }
    void noteTransfer(uint64_t begin){
        uint64_t elapsed=uptimeUS()-begin;
        transferTimeUS+=elapsed;
        if(elapsed>maxTransferUS)maxTransferUS=elapsed;
    }
    bool message(uint8_t *buf,unsigned n,bool read){
        if(!buf||!n||n>256)return false;
        /* A loop count is not a time limit: MMIO, interrupts and scheduling
         * also consume time. b2l_touch_budget_us says how long. Once it is over
         * there is one more look: the time may have gone to another thread, with
         * the whole answer waiting in the FIFO (round 141). */
        const unsigned budgetUS=b2l_touch_budget_us(timeoutUS,slowBus,n);
        const uint64_t begin=uptimeUS();
        w(0x48,r(0x48)&~(1u<<31));
        unsigned level=n<8?n:8;
        w(4,3u|(level<<4)|(level<<16));
        w(0,(r(0)&~0xc0u)|8u|(read?0x40u:0x80u));
        w(0x40,r(0x40)|(1u<<31));
        w(0x70,(r(0x70)&~0xff0fffffu)|(0x48u<<10));
        w(0x24,r(0x24));w(0x20,0x80);
        w(0x44,(r(0x44)&~0x8003ffffu)|0x80020000u|(read?0x10000u:0)|n);
        unsigned at=0;
        for(bool last=false;;){
            unsigned before=at;
            last=uptimeUS()-begin>=budgetUS;
            while(at<n){
                uint32_t fifo=r(0x30);
                if(read){
                    if(fifo&(1u<<24))break;
                    buf[at++]=(uint8_t)r(0x38);
                }else{
                    if((fifo&0x7f)>=16)break;
                    w(0x34,buf[at++]);
                }
            }
            if(at==n && (r(0x24)&0x80) && (read||(r(0x30)&0x100))){
                quiesce();noteTransfer(begin);return true;
            }
            if(last)break;
            /* Do not stall between bytes already available in the FIFO. */
            if(at==before || at==n)IODelay(1);
        }
        noteTransfer(begin);
        transferFailure(read,n,at,budgetUS,uptimeUS()-begin);
        resetController();quiesce();return false;
    }
    bool writeCommand(uint8_t *data,unsigned n){lastCommand=data[0];resetController();return message(data,n,false);}
    bool command(uint8_t cmd,uint8_t *data,unsigned n){lastCommand=cmd;resetController();return message(&cmd,1,false)&&message(data,n,true);}
public:
    void lookNow();
    bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
    void stop(IOService *provider) APPLE_KEXT_OVERRIDE;
    void free() APPLE_KEXT_OVERRIDE;
};
OSDefineMetaClassAndStructors(B2LInput,IOService);
/* From an interrupt or a thread: a look at once. (`called' first: two who come together may count as one there.) */
void B2LInput::lookNow(){
    __atomic_store_n(&called,1,__ATOMIC_SEQ_CST);
    if(told_by)told_by->interruptOccurred(NULL,NULL,0);
}
void B2LInput::pinMoved(void *self){((B2LInput*)self)->lookNow();}
void B2LInput::pinCalled(OSObject *owner,IOInterruptEventSource*,int){poll(owner,((B2LInput*)owner)->timer);}
static B2LInput *gB2LInput;
/* The display comes on without a key, or somebody waits for this driver's answer: it may be asleep for two seconds. */
extern "C" void b2l_input_kick(void){B2LInput *s=__atomic_load_n(&gB2LInput,__ATOMIC_ACQUIRE);if(s)s->lookNow();}
/* A look's end: the pins opened and a long sleep, if all is still, or the `ms' it would have been. */
void B2LInput::sleepUntil(IOTimerEventSource *sender,uint64_t now,bool dark,bool busy,unsigned ms){
    uint32_t longer=0;
    const bool listens=tap.where==B2L_TT_LISTENING;
    const uint32_t open=b2l_ir_rest(&rest,now,dark,busy||(listens&&!(rest.levels&B2L_IR_TOUCH)),listens,&longer);
    if(open){
        b2l_pins_open(open);
        if(!b2l_ir_stays(&rest,now,b2l_pins_levels()))longer=0;
    }
    if(longer&&rest.rests==1)b2l_diag_record("B2L INPUT: nothing goes on in the dark: asleep until a key, the jack or the touch chip says so (a look every %u s)\n",longer/1000);
    sender->setTimeoutMS(longer&&!__atomic_load_n(&called,__ATOMIC_SEQ_CST)?longer:ms);
}
void B2LInput::initializeTouch(){
        ++initAttempts;
        if(initAttempts>=3)slowBus=true;
        if(initAttempts%2==0)(void)cyclePower();       /* it did not answer as it is */
        timeoutUS=B2L_TOUCH_SETUP_US;
        uint8_t boot=0,integrity=0,device[5]={0};
        /* The timing is Android's 400 kHz, and from the third attempt on the one the firmware left. */
        const char *stage=setUpTouch(&boot,&integrity,device);
        timeoutUS=slowBus?20000:B2L_TOUCH_SHORT_US;   /* eight bytes take 0.3 ms at 400 kHz */
        worked=worked||touch;
        /* one that worked is asked for as long as it takes (since round 170 this is a way back from every dark) */
        initPending=!touch && (initAttempts<4 || worked) && r(0x60) && r(0x64);
        nextInitUS=uptimeUS()+(initAttempts<4?1000000:5000000);
        if(initAttempts<=8 && inits++<40)b2l_diag_record("B2L TOUCH INIT: stage=%s ready=%d boot=0x%x integrity=0x%x id=%02x%02x%02x%02x%02x attempt=%u retry_pending=%d\n",
            stage,touch,boot,integrity,device[0],device[1],device[2],device[3],device[4],initAttempts,initPending);
        if(initAttempts<=1 && inits<=1)b2l_diag_record("B2L TOUCH BUS: %s, fs1=0x%x fs2=0x%x fs3=0x%x, interrupt pin con=0x%x level=%u\n",
            slowBus?"the firmware's timing":"400 kHz",r(0x60),r(0x64),r(0x68),*(volatile uint32_t*)(gpio+0x20)&15u,
            *(volatile uint32_t*)(gpio+0x24)&1u);
        quiesce();
}
/* From a chip that has started to one that tells of fingers; how far it came. */
const char *B2LInput::setUpTouch(uint8_t *boot,uint8_t *integrity,uint8_t device[5]){
    uint8_t clear=0x62,functions[3]={0x30,0x61,0x00},sense=0x10;
    if(!r(0x60)||!r(0x64))return "timing";
    if(!command(0x22,device,5))return "device-id";
    if(!command(0x21,integrity,1))return "integrity";
    if(!command(0x55,boot,1)||*boot!=0x20||!(*integrity&0x80))return "boot-status";
    if(!writeCommand(&clear,1))return "clear-events";
    if(!writeCommand(functions,3))return "touch-functions";
    if(!writeCommand(&sense,1))return "sense-on";
    touch=true;
    return "ready";
}
bool B2LInput::start(IOService *provider){
    if(!IOService::start(provider))return false;
    gpioDesc=IOMemoryDescriptor::withPhysicalAddress(0x15850000,4096,kIODirectionInOut);
    if(gpioDesc)gpioMap=gpioDesc->map(kIOMapInhibitCache);
    if(!gpioMap)return false;
    gpio=(volatile uint8_t*)gpioMap->getVirtualAddress();
    const unsigned masks[4]={1u<<4,1u<<3,1u<<4,1u<<6};
    for(unsigned k=0;k<4;++k){unsigned off=k?4:0x44;bool down=!( *(volatile uint32_t*)(gpio+off)&masks[k]);stable[k]=candidate[k]=down;}
    i2cDesc=IOMemoryDescriptor::withPhysicalAddress(0x104b0000,4096,kIODirectionInOut);
    if(i2cDesc)i2cMap=i2cDesc->map(kIOMapInhibitCache);
    if(i2cMap){
        i2c=(volatile uint8_t*)i2cMap->getVirtualAddress();
        timeoutUS=B2L_TOUCH_SETUP_US; /* same bounded probe budget as the touch branch */
        bootTiming[0]=r(0x60);bootTiming[1]=r(0x64);bootTiming[2]=r(0x68);
        b2l_touch_fast_timing(bootTiming,fastTiming);
        int fastBus=1;PE_parse_boot_argn("b2l_touch_fast",&fastBus,sizeof(fastBus));
        slowBus=fastBus==0;
        const void *property=NULL;unsigned propertySize=0;DTEntry chosen;
        uint64_t handoff[24]={0};
        if(SecureDTLookupEntry(NULL,"/chosen",&chosen)==kSuccess &&
           SecureDTGetProperty(chosen,"b2l,touch-status",&property,&propertySize)==kSuccess &&
           propertySize==sizeof(handoff))memcpy(handoff,property,sizeof(handoff));
        b2l_diag_record("B2L TOUCH EFI: version=%llu locate=0x%llx init=0x%llx probe=0x%llx reset=0x%llx functions=0x%llx pointer=0x%llx dvdd=0x%llx avdd=0x%llx boot=0x%llx usi=0x%llx transfers=%llu failed=%llu\n",
            handoff[0],handoff[1],handoff[2],handoff[3],handoff[4],handoff[5],handoff[6],handoff[7],handoff[8],handoff[9],handoff[14],handoff[20],handoff[21]);
        b2l_diag_record("B2L TOUCH HANDOFF: fs1=0x%x fs2=0x%x fs3=0x%x sla=0x%x ctrl=0x%x int=0x%llx err=0x%llx trans=0x%llx fifo=0x%llx\n",
            r(0x60),r(0x64),r(0x68),r(0x6c),r(0),handoff[16],handoff[17],handoff[18],handoff[19]);
        /* A preempted early probe must not disable touch for the entire
         * boot. Retry on this driver's workloop, at most four attempts total. */
        initializeTouch();
    }
    loop=IOWorkLoop::workLoop();if(!loop)return false;
    timer=IOTimerEventSource::timerEventSource(this,&B2LInput::poll);
    if(!timer||loop->addEventSource(timer)!=kIOReturnSuccess)return false;
    int hz=B2L_TOUCH_HZ;PE_parse_boot_argn("b2l_touch_hz",&hz,sizeof(hz));(void)b2l_touch_hz_set(hz);
    int pins=1;PE_parse_boot_argn("b2l_input_irq",&pins,sizeof(pins));
    if(pins){
        told_by=IOInterruptEventSource::interruptEventSource(this,&B2LInput::pinCalled);
        if(told_by&&loop->addEventSource(told_by)!=kIOReturnSuccess)OSSafeReleaseNULL(told_by);
        rest.on=told_by&&b2l_pins_watch(B2L_IR_PINS,&B2LInput::pinMoved,this)==B2L_IR_PINS;
        rest.levels=b2l_pins_levels();
        __atomic_store_n(&gB2LInput,this,__ATOMIC_RELEASE);
    }
    b2l_diag_record("B2L INPUT: the pins' interrupts: %s\n",rest.on?"believed in the dark once the side key's has come":pins?"NOT to be had: looked at every 30 ms in the dark":"left alone (b2l_input_irq=0)");
    timer->setTimeoutMS(20);registerService();
    IOLog("B2L INPUT: GPIO GPA0.3/4/6 GPA2.4; active-low; Bixby=Action; sec_ts=%s\n",touch?"ready":"unavailable");
    return true;
}
/* Round 171: its bus, when transfers failed in a row: gpp1-4 the clock, gpp1-5 the data (b2l_bus_free.h). */
extern "C" vm_offset_t ml_io_map(vm_offset_t phys,vm_size_t size);
static void busWait(unsigned us){IODelay(us);}
void B2LInput::freeBus(){
    static vm_offset_t pins;static unsigned said;
    if(!pins)pins=ml_io_map(0x10430000,0x1000);
    if(!pins)return;
    volatile uint32_t *const con=(volatile uint32_t*)(pins+0x20);
    const struct b2l_bus bus={{con,con+1,4},{con,con+1,5},busWait,NULL};
    const int how=b2l_bus_free(&bus);
    if(said++<20)b2l_diag_record("B2L TOUCH: its bus after those failures: %s (%d clocks)\n",b2l_bus_words(how),how);
}
/* Its two supplies off and on in the stock driver's order and times. Not while the rest in the dark has them. */
bool B2LInput::cyclePower(){
    const struct b2l_tp_io io={NULL,powerRead,powerWrite};
    if(power.where!=B2L_TP_POWERED||!b2l_tp_find(&power,&io)||!b2l_tp_fit(&power))return false;
    bool off=powerWrite(NULL,B2L_TP_ANALOG,power.analog&B2L_TP_VOLTS);
    IOSleep(4);
    off=powerWrite(NULL,B2L_TP_IO,power.io&B2L_TP_VOLTS)&&off;
    IOSleep(30);
    bool on=false;
    for(unsigned i=0;i<20&&!on;++i){                       /* given back whatever happened to the taking */
        on=powerWrite(NULL,B2L_TP_IO,power.io);
        IOSleep(2);
        on=powerWrite(NULL,B2L_TP_ANALOG,power.analog)&&on;
    }
    IOSleep(100);
    b2l_diag_record("B2L TOUCH: its power taken and given: %s, %s\n",off?"off":"IT DID NOT GO OFF",on?"on again":"NOT ON AGAIN");
    return on;
}
/* False: nothing of the fingers known until here holds. */
bool B2LInput::chipSays(const uint8_t *event){
    const enum b2l_touch_says what=b2l_touch_says(event);
    if(what==B2L_TOUCH_SAYS_NOTHING)return true;
    ++says[0];++says[what];
    liftAll();
    return false;
}
/* After the look in which it said so. */
void B2LInput::answerChip(uint64_t now){
    static unsigned lines;
    if(!says[0])return;
    if(lines++<20)b2l_diag_record("B2L TOUCH: it says: started again %u, events lost %u, a shock %u: no finger is down%s\n",says[B2L_TOUCH_SAYS_RESTARTED],
        says[B2L_TOUCH_SAYS_LOST],says[B2L_TOUCH_SAYS_SHOCK],says[B2L_TOUCH_SAYS_RESTARTED]||says[B2L_TOUCH_SAYS_SHOCK]?"; set up again":"");
    if(says[B2L_TOUCH_SAYS_SHOCK])(void)cyclePower();
    if(says[B2L_TOUCH_SAYS_RESTARTED]||says[B2L_TOUCH_SAYS_SHOCK]){
        touch=false;failures=0;initAttempts=0;initPending=true;nextInitUS=now;initializeTouch();
    }
    for(unsigned i=0;i<4;++i)says[i]=0;
}
/* Round 164: the trial B2LBattery.cpp asks for in the dark, and its answer. */
static volatile uint32_t gB2LTouchRestAsked,gB2LTouchRestAnswer,gB2LTouchRestTook,gB2LTouchListens;
bool B2LInput::powerRead(void*,uint8_t reg,uint8_t *v){return b2l_pmic_rw(1,reg,0,v)==0;}
bool B2LInput::powerWrite(void*,uint8_t reg,uint8_t v){return b2l_pmic_rw(1,reg,1,&v)==0;}
void B2LInput::touchPower(uint64_t now,bool dark,bool may){
    const struct b2l_tp_io io={NULL,powerRead,powerWrite};
    if(power.answer==B2L_TP_NOT_ASKED&&gB2LTouchRestAsked)power.answer=B2L_TP_ASKED;
    const enum b2l_tp_do what=b2l_tp_step(&power,&io,now,dark,may&&gB2LTouchRestAsked!=0,touch&&!initPending);
    if(what==B2L_TP_FORGET||what==B2L_TP_QUIET){
        uint8_t off=0x11;       /* "sense off"; one that did not hear it is set up again all the same */
        if(what==B2L_TP_QUIET&&!writeCommand(&off,1))++transferFailures;
        touch=false;liftAll();
    }else if(what==B2L_TP_SET_UP){
        uint8_t boot=0,integrity=0,device[5]={0};
        asking=true;timeoutUS=B2L_TOUCH_SETUP_US;      /* a question that is cut off is one more thing it has to get over */
        setUpTouch(&boot,&integrity,device);
        asking=false;timeoutUS=slowBus?20000:B2L_TOUCH_SHORT_US;quiesce();
        b2l_tp_set_up(&power,uptimeUS(),touch);
        if(touch){
            failures=0;
            if(power.took>slowestStart&&(slowestStart==0||power.took>=slowestStart+5000)){
                slowestStart=power.took;
                b2l_diag_record("B2L TOUCH: after the dark (night %u) set up again in %u ms; the slowest so far\n",power.nights,power.took/1000);
            }
        }
    }else if(what==B2L_TP_LEAVE){
        b2l_diag_record("B2L TOUCH: it did not come back (%u questions in the last try, its line %s): it keeps its power from now on, and is set up the slow way\n",
            power.questions,*(volatile uint32_t*)(gpio+0x24)&1u?"quiet":"asks for the driver");
        initAttempts=0;initPending=true;nextInitUS=now+100000;
    }
    if(power.power_took!=gB2LTouchRestTook)__atomic_store_n(&gB2LTouchRestTook,power.power_took,__ATOMIC_RELEASE);
    __atomic_store_n(&gB2LTouchRestAnswer,(uint32_t)power.answer,__ATOMIC_RELEASE);
}
/* Round 167: SpringBoard has the side button pressed when an empty place is tapped twice (userspace/b2l-two-taps.h). */
static volatile uint32_t gB2LSideKey;
extern "C" void b2l_touch_side_key(void){__atomic_store_n(&gB2LSideKey,1,__ATOMIC_RELEASE);}
/* Two taps on the dark glass are the power key. b2l_tap_wake=0 leaves it out. */
void B2LInput::touchTap(uint64_t now,bool dark,bool wanted){
    uint8_t wantedOnes[4]={0x91,0,0,B2L_TT_WANTED},look=0x93,mode[2]={0xe4,1},clear=0x62,is=0xff;
    const char *stage="not set up";
    /* It holds the clock while it changes over: a question that is cut off has to be got over as well (as in touchPower). */
    const unsigned usual=timeoutUS;timeoutUS=B2L_TOUCH_SETUP_US;
    enum b2l_tt_do what=b2l_tt_step(&tap,now,dark,wanted,touch&&!initPending);
    if(what==B2L_TT_GONE&&b2l_tt_told(&tap,now,command(0xe4,&is,1)&&is==1&&writeCommand(&clear,1),false))what=B2L_TT_GO;
    if(what==B2L_TT_BACK){
        if(tap.held){tap.held=false;b2l_hid_key(0,0);}         /* it may take its time, and a key held that long is Siri's */
        const bool heard=command(0xe4,&is,1);
        if(heard&&is==0){
            uint8_t boot=0,integrity=0,device[5]={0};
            asking=true;stage=setUpTouch(&boot,&integrity,device);asking=false;quiesce();
        }
        const bool again=b2l_tt_told(&tap,uptimeUS(),touch,heard&&is==1);
        if(touch)failures=0;
        if(tap.nights<=4)b2l_diag_record("B2L TOUCH: back from the dark (%u): %u ms after the order it %s, mode %x: %s%s\n",tap.nights,
            (uint32_t)((uptimeUS()-tap.since)/1000),heard?"answers":"does not answer",is,stage,again?"; told again":"");
        if(again)what=B2L_TT_COME;
    }
    if(what==B2L_TT_GO){
        if(touch){touch=false;liftAll();}
        if(!writeCommand(wantedOnes,4)||!writeCommand(&look,1)||!writeCommand(mode,2))++transferFailures;
        tap.since=uptimeUS();
        if(tap.nights==1&&tap.tries==1)b2l_diag_record("B2L TOUCH: in the dark it listens for two taps, in its low power mode\n");
    }else if(what==B2L_TT_COME){
        mode[1]=0;
        if(!writeCommand(mode,2))++transferFailures;
        tap.asked=uptimeUS();
    }else if(what==B2L_TT_LEAVE){
        if(tap.nights<=4)b2l_diag_record("B2L TOUCH: it did not come back from its low power mode: set up the slow way\n");
        initAttempts=0;initPending=true;nextInitUS=now+100000;
    }
    if(tap.where==B2L_TT_LISTENING&&!(*(volatile uint32_t*)(gpio+0x24)&1u)){
        uint8_t event[8]={0};
        const bool read=command(0x60,event,8);
        if(b2l_tt_event(&tap,read,event)&&!tap.held&&!stable[0]){
            tap.held=true;tap.key=lastKeyUS=now;
            b2l_cpu_touch_boost();b2l_hid_key(0,1);
            if(tap.wakes<=8)b2l_diag_record("B2L TOUCH: two taps in the dark (%u so far; %u other events): the display is asked for\n",tap.wakes,tap.others);
        }
    }
    timeoutUS=usual;
    if(__atomic_exchange_n(&gB2LSideKey,0,__ATOMIC_ACQ_REL)&&!dark&&!tap.held&&!stable[0]){
        tap.held=true;tap.key=lastKeyUS=now;b2l_hid_key(0,1);
    }
    if(tap.held&&now-tap.key>=80000){tap.held=false;b2l_hid_key(0,0);}
    __atomic_store_n(&gB2LTouchListens,tap.where==B2L_TT_LISTENING?1u:0u,__ATOMIC_RELEASE);
}
/* In the dark: off and on once, and if that is not to be, told to look for no finger, once. Whether one of the two is in force from
 * now on; not asked any more when the display was on all along. */
extern "C" bool b2l_touch_rest_trial(void);
extern "C" bool b2l_touch_rest_trial(void){
    if(__atomic_load_n(&gB2LTouchListens,__ATOMIC_ACQUIRE)){
        __atomic_store_n(&gB2LTouchRestAsked,1,__ATOMIC_RELEASE);      /* (for a chip that is not sent there again) */
        b2l_diag_record("B2L TOUCH: its rest in the dark: it listens for two taps, and keeps its power for that\n");
        return true;
    }
    uint32_t answer=B2L_TP_ASKED;
    __atomic_store_n(&gB2LTouchRestAsked,1,__ATOMIC_RELEASE);
    b2l_input_kick();
    for(unsigned i=0;i<300&&answer!=B2L_TP_GOOD&&answer!=B2L_TP_BAD&&answer!=B2L_TP_HUSH;++i){
        IOSleep(100);
        answer=__atomic_load_n(&gB2LTouchRestAnswer,__ATOMIC_ACQUIRE);
    }
    const bool good=answer==B2L_TP_GOOD||answer==B2L_TP_HUSH;
    if(!good)__atomic_store_n(&gB2LTouchRestAsked,0,__ATOMIC_RELEASE);
    b2l_diag_record("B2L TOUCH: its rest in the dark, tried: %s; %u ms from its power to its answer (0: none)\n",
        answer==B2L_TP_GOOD?"it goes without its power":answer==B2L_TP_HUSH?"it keeps its power and looks for no finger":
        answer==B2L_TP_BAD?"NEITHER WAY BRINGS IT BACK: it stays awake":"no dark to try it in",gB2LTouchRestTook/1000);
    return good;
}
extern "C" bool b2l_battery_temperature_centi(int *centi);
void B2LInput::poll(OSObject *owner,IOTimerEventSource *sender){
    B2LInput *s=(B2LInput*)owner;
    uint64_t begin=uptimeUS();
    if(s->lastPollStart && begin-s->lastPollStart>s->maxPollGapUS)
        s->maxPollGapUS=begin-s->lastPollStart;
    s->lastPollStart=begin;++s->pollCount;
    if(s->rest.on){
        __atomic_store_n(&s->called,0,__ATOMIC_SEQ_CST);
        const bool off=b2l_fb_display_is_off()!=0;
        const uint32_t levels=off||!s->rest.proven||s->rest.open?b2l_pins_levels():s->rest.levels;     /* (nothing is read for it with the display on) */
        if(b2l_ir_look(&s->rest,begin,levels,s->rest.open?b2l_pins_shut():0,off))
            b2l_diag_record(s->rest.over?"B2L INPUT: a pin moved three times and its interrupt did not come: looked at every 30 ms in the dark\n":
                "B2L INPUT: the side key's interrupt gets here: the dark is for sleeping\n");
    }
    const unsigned masks[4]={1u<<4,1u<<3,1u<<4,1u<<6};
    /* a key holds for two looks 8 ms apart or more, however often the finger is looked at */
    const bool keys=begin-s->lastKeysUS>=7000||!s->lastKeysUS;
    if(keys)s->lastKeysUS=begin;
    if(keys)b2l_jack_line(!( *(volatile uint32_t*)(s->gpio+0x44)&4u));
    for(unsigned k=0;keys&&k<4;++k){
        unsigned off=k?4:0x44;
        bool down=!( *(volatile uint32_t*)(s->gpio+off)&masks[k]);
        if(down!=s->candidate[k]){s->candidate[k]=down;s->debounce[k]=1;}
        else if(s->debounce[k]<2)++s->debounce[k];
        if(s->debounce[k]==2&&down!=s->stable[k]){
            s->stable[k]=down;s->lastKeyUS=begin;if(down)b2l_cpu_touch_boost();b2l_hid_key((int)k,down);
            if(s->keyLogs++<32)IOLog("B2L INPUT: key=%u down=%d\n",k,down);
        }
    }
    /* Both volume keys for 3 s: sync and restart into recovery (B2LPower.cpp, fork). */
    if(s->stable[1]&&s->stable[2]){
        if(!s->chordStart)s->chordStart=begin;
        else if(begin-s->chordStart>=3000000)b2l_power_request_recovery();
    }else s->chordStart=0;
    /* Side key and volume down for 1 s: the power chip will cut the phone off, the disks are brought up to date before. */
    if(s->stable[0]&&s->stable[2]&&!s->stable[1]){
        if(!s->cutStart)s->cutStart=begin;
        else if(!s->cutSaved&&begin-s->cutStart>=1000000){s->cutSaved=true;b2l_power_save_now();}
    }else{s->cutStart=0;s->cutSaved=false;}
    if(s->initPending && begin>=s->nextInitUS)s->initializeTouch();
    bool displayOff=b2l_fb_display_is_off()!=0;
    if(displayOff && !s->touchResting){
        s->touchResting=true;s->darkUS=begin;
        /* no finger left down while the reads stop */
        s->liftAll();
    }else if(!displayOff && s->touchResting){
        s->touchResting=false;
        /* What touched the dark screen waits in the controller, up to 32 events: it was meant for nobody. */
        uint8_t clear=0x62;
        if(s->touch && !s->writeCommand(&clear,1))++s->transferFailures;
        /* Round 171: and how warm it is, which the stock driver tells it whenever the display comes on: it matters in the cold. */
        int centi=0;
        if(s->touch&&b2l_battery_temperature_centi(&centi)&&centi>-3000&&centi<8000){
            uint8_t warmth[2]={0xbe,(uint8_t)(int8_t)(centi/100)};
            if(!s->writeCommand(warmth,2))++s->transferFailures;
        }
    }
    const bool dark=displayOff&&(s->lastKeyUS==0||begin-s->lastKeyUS>=3000000);
    static int tapWake=-1;
    if(tapWake<0){tapWake=1;PE_parse_boot_argn("b2l_tap_wake",&tapWake,sizeof(tapWake));}
    /* A key in the dark has the glass ready before the picture; the key that turned the display off is no such key. */
    const bool listen=displayOff&&!(s->lastKeyUS>s->darkUS&&begin-s->lastKeyUS<2000000);
    s->touchTap(begin,listen,tapWake!=0&&s->power.where==B2L_TP_POWERED);
    s->touchPower(begin,dark,!b2l_tt_mine(&s->tap,tapWake!=0));
    const bool pending=!(*(volatile uint32_t*)(s->gpio+0x24)&1u);
    if(!b2l_touch_pace_any(&s->pace)&&s->pace.hz!=b2l_touch_hz_set(-1)){
        s->pace.hz=b2l_touch_hz_set(-1);
        b2l_diag_record(s->pace.hz?"B2L TOUCH: a moving finger is told %u times a second, where it was 5 ms before\n":
            "B2L TOUCH: a moving finger is told as the panel's reports come (%u)\n",s->pace.hz);
    }
    if(s->touch && !displayOff && b2l_touch_line_read(&s->line,pending,s->pace.hz!=0,begin)){
        /* Same bounded READ_ONE / READ_ALL sequence as B2LTouchDxe. Read
         * up to 32 FIFO records per tick instead of four individual commands.
         * Deliver the first event before the bulk read so a failed bulk read
         * cannot silently swallow a valid press/release already consumed. */
        uint8_t events[32][B2L_SEC_TS_EVENT_SIZE]={{0}};
        bool ok=s->command(0x60,events[0],B2L_SEC_TS_EVENT_SIZE);
        if(ok && pending && !events[0][0])b2l_touch_line_nothing(&s->line);
        if(ok && events[0][0]){
            ++s->eventCount;s->lastEventUS=begin;
            b2l_touch_line_event(&s->line,pending);
            b2l_touch_kinds_add(&s->kinds,events[0]);
            (void)s->chipSays(events[0]);
            unsigned finger=0;
            if(B2LSecTsParseTouch(events[0],&s->touches,&finger)==B2LSecTsUpdated){
                const B2L_SEC_TS_POINTER &p=s->touches.Finger[finger];
                b2l_cpu_touch_boost();
                ++s->updateCount;
                b2l_native_cache_input_activity();
                b2l_touch_pace_report(&s->pace,finger,p.Active,p.X,p.Y,begin,b2l_hid_touch);
            }
            unsigned remaining=B2LSecTsRemainingEvents(events[0]);
            if(remaining>s->maxPending)s->maxPending=remaining;
            unsigned count=remaining<31?remaining:31;
            if(count){
                ++s->bulkCount;
                ok=s->command(0x61,&events[1][0],count*B2L_SEC_TS_EVENT_SIZE);
                struct b2l_touch_kinds burst={};
                if(ok)for(unsigned i=1;i<=count;++i){
                    ++s->eventCount;
                    b2l_touch_kinds_add(&s->kinds,events[i]);b2l_touch_kinds_add(&burst,events[i]);
                    (void)s->chipSays(events[i]);
                    if(B2LSecTsParseTouch(events[i],&s->touches,&finger)==B2LSecTsUpdated){
                        const B2L_SEC_TS_POINTER &p=s->touches.Finger[finger];
                        ++s->updateCount;
                        b2l_native_cache_input_activity();
                        b2l_touch_pace_report(&s->pace,finger,p.Active,p.X,p.Y,begin,b2l_hid_touch);
                    }
                }
                /* Boot 143: 27 events behind one, at every touch, and nobody knows what they are. */
                if(ok&&count>=8&&s->kinds.bursts++<16)
                    b2l_diag_record("B2L TOUCH BURST: %u behind a %s: %u presses %u moves %u releases %u without an action %u status %u gesture %u other %u empty; the first that is no touch %02x\n",
                        count,b2l_touch_kind_name(events[0]),burst.n[B2L_TOUCH_KIND_PRESS],burst.n[B2L_TOUCH_KIND_MOVE],burst.n[B2L_TOUCH_KIND_RELEASE],
                        burst.n[B2L_TOUCH_KIND_NONE],burst.n[B2L_TOUCH_KIND_STATUS],burst.n[B2L_TOUCH_KIND_GESTURE],burst.n[B2L_TOUCH_KIND_OTHER],burst.n[B2L_TOUCH_KIND_EMPTY],burst.odd);
            }
        }
        if(!ok)++s->transferFailures;
        s->answerChip(begin);
        if(ok)s->failures=0;
        else if(!s->failures++)s->firstFailUS=begin;
        if(!ok && b2l_touch_give_up(s->failures,s->firstFailUS,uptimeUS())){
            /* Started again a second later, at the firmware's timing: before
             * round 124 the touch stayed off until the next boot. */
            s->touch=false;s->quiesce();
            s->liftAll();
            b2l_diag_record("B2L INPUT: %u touch transfers failed in a row at %s: set up again in a second\n",
                s->failures,s->slowBus?"the firmware's timing":"400 kHz");
            s->freeBus();
            s->slowBus=true;s->failures=0;s->initAttempts=0;s->initPending=true;s->nextInitUS=begin+1000000;
        }
    }
    if(!displayOff)b2l_touch_pace_step(&s->pace,uptimeUS(),b2l_hid_touch);
    const bool down=b2l_touch_pace_any(&s->pace);
    if(down!=s->told){s->told=down;b2l_fb_answer_finger(down);}
    uint64_t end=uptimeUS(),work=end-begin;
    if(work>s->maxPollWorkUS)s->maxPollWorkUS=work;
    /* Boot 92: every 10 s while touched, every 2 minutes at rest (12 % of a
     * 9-hour log was this line with nothing changed). */
    if(end-s->lastDiagnostic>=(s->updateCount!=s->lastDiagnosticUpdates?10000000ULL:b2l_report_apart(120)*1000000ULL)){
        s->lastDiagnostic=end;s->lastDiagnosticUpdates=s->updateCount;
        b2l_diag_record("B2L INPUT PERF: sec=%llu polls=%llu wire=%llu updates=%llu bulk=%llu max_pending=%u transfer_failures=%llu max_gap_us=%llu max_work_us=%llu max_transfer_us=%llu bus_us=%llu enabled=%d init_attempts=%u init_pending=%d slow_bus=%d line low=%u high=%u empty=%u skipped=%llu\n",
            end/1000000,s->pollCount,s->eventCount,s->updateCount,s->bulkCount,
            s->maxPending,s->transferFailures,s->maxPollGapUS,s->maxPollWorkUS,
            s->maxTransferUS,s->transferTimeUS,s->touch,s->initAttempts,s->initPending,s->slowBus,
            s->line.low,s->line.high,s->line.empty,s->line.skipped);
        if(s->pace.told){
        b2l_diag_record("B2L INPUT PERF: iOS told %llu times (%u a second at most); of the panel's events %u presses %u moves %u releases %u without an action %u status %u gesture %u other %u empty\n",
            s->pace.told,s->pace.hz,s->kinds.n[B2L_TOUCH_KIND_PRESS],s->kinds.n[B2L_TOUCH_KIND_MOVE],s->kinds.n[B2L_TOUCH_KIND_RELEASE],
            s->kinds.n[B2L_TOUCH_KIND_NONE],s->kinds.n[B2L_TOUCH_KIND_STATUS],s->kinds.n[B2L_TOUCH_KIND_GESTURE],s->kinds.n[B2L_TOUCH_KIND_OTHER],s->kinds.n[B2L_TOUCH_KIND_EMPTY]);
        const uint32_t *l=s->kinds.sides[0],*w=s->kinds.sides[1];
        b2l_diag_record("B2L TOUCH: a finger's sides by fives: long %u %u %u %u %u %u, short %u %u %u %u %u %u\n",
            l[0],l[1],l[2],l[3],l[4],l[5],w[0],w[1],w[2],w[3],w[4],w[5]);
        }
        s->maxPending=0;s->maxPollGapUS=0;s->maxPollWorkUS=0;s->maxTransferUS=0;
    }
    bool settling=false;
    for(unsigned k=0;k<4;++k)settling=settling||s->candidate[k]!=s->stable[k];
    if(!displayOff&&s->touch&&s->pace.hz&&b2l_touch_pace_any(&s->pace))sender->setTimeoutUS(b2l_touch_pace_wait(&s->pace,end));
    else if(b2l_tt_soon_ms(&s->tap)!=0||s->tap.held)sender->setTimeoutMS(10);
    else if(b2l_tp_soon_ms(&s->power,dark)!=0)sender->setTimeoutMS(b2l_tp_soon_ms(&s->power,dark));
    else{
        /* What is on its way to somewhere is seen to at the old pace: a key that is held, the chip not yet where the dark has it. */
        const bool busy=settling||s->stable[0]||s->stable[1]||s->stable[2]||s->stable[3]||s->initPending||
            (s->tap.where!=B2L_TT_LISTENING&&b2l_tt_mine(&s->tap,tapWake!=0))||(s->power.where==B2L_TP_POWERED&&gB2LTouchRestAsked&&!b2l_tt_mine(&s->tap,tapWake!=0)&&s->power.answer!=B2L_TP_BAD);
        s->sleepUntil(sender,end,displayOff,busy,displayOff?(settling?B2L_INPUT_SETTLE_MS:B2L_INPUT_STANDBY_MS):b2l_touch_poll_ms(&s->line,B2LSecTsTouchesDown(&s->touches)!=0,s->lastEventUS,begin));
    }
}
void B2LInput::stop(IOService *p){__atomic_store_n(&gB2LInput,(B2LInput*)NULL,__ATOMIC_RELEASE);(void)b2l_pins_shut();if(timer)timer->cancelTimeout();if(i2c)quiesce();IOService::stop(p);}
void B2LInput::free(){
    if(told_by&&loop)loop->removeEventSource(told_by);OSSafeReleaseNULL(told_by);
    if(timer&&loop)loop->removeEventSource(timer);OSSafeReleaseNULL(timer);OSSafeReleaseNULL(loop);
    OSSafeReleaseNULL(gpioMap);OSSafeReleaseNULL(i2cMap);OSSafeReleaseNULL(gpioDesc);OSSafeReleaseNULL(i2cDesc);IOService::free();
}

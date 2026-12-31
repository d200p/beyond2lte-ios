#!/usr/bin/env python3
"""Run the actual B2LInput::poll body with a scripted sec_ts bus and real parser."""
from pathlib import Path
import os,shlex,subprocess,tempfile
root=Path(__file__).resolve().parents[1];arm=root/'xnu-overlay/iokit/Kernel/arm'
s=(arm/'B2LInput.cpp').read_text(encoding='utf-8');body=s[s.index('void B2LInput::poll('):s.index('void B2LInput::stop(')]
lift=s[s.index('    void liftAll(){'):s.index('    uint32_t r(')]
body+=s[s.index('/* False: nothing of the fingers'):s.index('/* Round 164: the trial B2LBattery.cpp asks')]
body+=s[s.index('/* From an interrupt or a thread: a look at once.'):s.index('void B2LInput::initializeTouch()')]
pre=r'''
#include <cassert>
#include <cstdint>
#include <cstring>
#include <vector>
#include <array>
#include <tuple>
#include <algorithm>
#include <cstdarg>
extern "C" {
#include "B2LSecTsParser.h"
#include "b2l_touch_bus.h"
#include "b2l_touch_pace.h"
#include "b2l_touch_kinds.h"
#include "b2l_touch_power.h"
#include "b2l_touch_tap.h"
#include "b2l_input_rest.h"
}
struct OSObject{};
struct IOTimerEventSource{unsigned ms=0,us=0;void setTimeoutMS(unsigned n){ms=n;us=0;}void setTimeoutUS(unsigned n){us=n;ms=0;}};
static unsigned hz;
extern "C" unsigned b2l_touch_hz_set(int){return hz;}
static uint64_t tick=1;
static std::vector<std::tuple<int,int,int,int>> delivered;
static unsigned activity_hints;
void b2l_native_cache_input_activity(){activity_hints++;}
static std::vector<int> keys;
void b2l_hid_key(int k,int d){keys.push_back(k*2+d);}
static unsigned jack_looks;static int jack_low;   /* round 151: the codec's line, on the same pins */
extern "C" void b2l_jack_line(int low){jack_looks++;jack_low=low;}
static unsigned boosts;
void b2l_cpu_touch_boost(){boosts++;}
static unsigned recovery_requests;
void b2l_power_request_recovery(){recovery_requests++;}
static unsigned saves;
void b2l_power_save_now(){saves++;}
extern "C" void b2l_hid_touch(int f,int d,int x,int y){delivered.emplace_back(f,d,x,y);}
static bool is(size_t i,int f,int d,int x,int y){
 return i<delivered.size()&&std::get<0>(delivered[i])==f&&std::get<1>(delivered[i])==d&&std::get<2>(delivered[i])==x&&std::get<3>(delivered[i])==y;
}
static std::vector<int> fingers;
extern "C" void b2l_fb_answer_finger(int down){fingers.push_back(down);}
static int display_off;static int battery_centi=2140,battery_known=1;
extern "C" bool b2l_battery_temperature_centi(int *centi){*centi=battery_centi;return battery_known!=0;}
int b2l_fb_display_is_off(){return display_off;}
uint32_t b2l_report_apart(uint32_t seconds){return seconds;}
static int tap_wake=1;
static bool PE_parse_boot_argn(const char*n,void*p,unsigned s){assert(!strcmp(n,"b2l_tap_wake")&&s==4);memcpy(p,&tap_wake,4);return true;}
#define B2L_INPUT_STANDBY_MS 30
#define B2L_INPUT_SETTLE_MS 8
void IOLog(const char*,...){}
void b2l_diag_record(const char*,...){}
class B2LInput;struct IOInterruptEventSource{unsigned count=0;void interruptOccurred(void*,void*,int){++count;}};
/* round 177: the pins' block, over the same registers as the driver's looks (tests/test_wake_pins.py has the real one) */
static uint8_t *wires;static uint32_t pins_open,pins_came,pins_at;static bool pins_dead;static unsigned pins_opened;static void (*pins_between)();
extern "C" uint32_t b2l_pins_levels(){uint32_t v=0;for(unsigned b=0;b<4;++b)v|=(uint32_t)wires[b*0x20+4]<<8*b;return v;}
extern "C" void b2l_pins_open(uint32_t p){if(pins_between)pins_between();++pins_opened;pins_open=p;pins_came=0;pins_at=b2l_pins_levels();}
extern "C" uint32_t b2l_pins_shut(){pins_open=0;const uint32_t c=pins_came;pins_came=0;return c;}
static uint32_t gB2LTouchRestAsked;
using Event=std::array<uint8_t,8>;
struct Read{uint8_t cmd;std::vector<uint8_t> bytes;bool ok;};
static Event touch(unsigned id,unsigned action,unsigned x,unsigned y,unsigned remaining){
 assert(remaining<32);
 Event e={};e[0]=(action<<6)|(id<<2);e[1]=x>>4;e[2]=y>>4;e[3]=((x&15)<<4)|(y&15);e[6]=1;e[7]=remaining;return e;
}
static Event event(unsigned action,unsigned x,unsigned y,unsigned remaining){return touch(1,action,x,y,remaining);}
class B2LInput:public OSObject{
public:
 alignas(uint32_t) uint8_t backing[128]={};uint8_t*gpio=backing;
 bool stable[4]={},candidate[4]={},touch=true,touchResting=false,told=false;
 unsigned debounce[4]={},failures=0,keyLogs=0;
 B2L_SEC_TS_TOUCHES touches={};
 uint64_t pollCount=0,eventCount=0,updateCount=0,bulkCount=0,transferFailures=0;
 uint64_t lastPollStart=0,lastDiagnostic=0,lastDiagnosticUpdates=0,maxPollGapUS=0,maxPollWorkUS=0,chordStart=0,cutStart=0;bool cutSaved=false;
 unsigned maxPending=0,quiesced=0;
 unsigned initAttempts=0,initCalls=0;bool initPending=false;uint64_t nextInitUS=0;
 uint64_t transferTimeUS=0,maxTransferUS=0,firstFailUS=0;unsigned clears=0;
 bool slowBus=false;uint64_t lastEventUS=0;struct b2l_touch_line line={};
 struct b2l_touch_pace pace={};struct b2l_touch_kinds kinds={};uint64_t lastKeysUS=0;
LIFTALL
 void pin(bool high){if(high)gpio[0x24]|=1;else gpio[0x24]&=~1;}
 std::vector<Read> script;size_t next=0;
 B2LInput(){memset(backing,0xff,sizeof(backing));}
 static uint64_t uptimeUS(){return tick++;}
 void quiesce(){quiesced++;}
 unsigned freed=0,cycles=0;void freeBus(){++freed;}bool cyclePower(){++cycles;return true;}
 unsigned says[4]={};bool chipSays(const uint8_t *event);void answerChip(uint64_t now);
 struct b2l_touch_power power={};uint64_t lastKeyUS=0;unsigned powerLooks=0;bool powerDark=false,powerMay=false;
 void touchPower(uint64_t now,bool dark,bool may){assert(now==lastPollStart&&tapLooks==powerLooks+1);++powerLooks;powerDark=dark;powerMay=may;}   /* tests/test_touch_power.py */
 struct b2l_touch_tap tap={};uint64_t darkUS=0;unsigned tapLooks=0;bool tapDark=false,tapWanted=false;
 void touchTap(uint64_t now,bool dark,bool wanted){assert(now==lastPollStart);++tapLooks;tapDark=dark;tapWanted=wanted;}   /* tests/test_touch_tap.py: before its power is thought of */
 bool command(uint8_t cmd,uint8_t*out,unsigned n){
  assert(n&&n<=256&&next<script.size());const auto&r=script[next++];assert(r.cmd==cmd&&r.bytes.size()==n);
  if(r.ok)memcpy(out,r.bytes.data(),n);return r.ok;
 }
 bool writeCommand(uint8_t*data,unsigned n){assert((n==1&&data[0]==0x62)||(n==2&&data[0]==0xbe&&clears));if(n==1)++clears;else warmth=(int8_t)data[1];return true;}int warmth=99;
 void add(uint8_t cmd,const std::vector<Event>&events,bool ok=true){
  Read r={cmd,{},ok};for(auto&e:events)r.bytes.insert(r.bytes.end(),e.begin(),e.end());script.push_back(r);
 }
 void initializeTouch(){assert(initPending&&uptimeUS()>=nextInitUS);++initCalls;++initAttempts;initPending=false;touch=true;}
 static void poll(OSObject*,IOTimerEventSource*);
 IOTimerEventSource*timer=nullptr;IOInterruptEventSource pinSource;IOInterruptEventSource*told_by=&pinSource;struct b2l_input_rest rest={};volatile uint32_t called=0;
 static void pinMoved(void*);static void pinCalled(OSObject*,IOInterruptEventSource*,int);void lookNow();
 void sleepUntil(IOTimerEventSource*,uint64_t,bool,bool,unsigned);
};
'''
post=r'''
int main(){
 {
  B2LInput s;IOTimerEventSource t;display_off=1;tick=9000000;B2LInput::poll(&s,&t);assert(jack_looks==1&&!jack_low);
  *(uint32_t*)(s.backing+0x44)&=~4u;tick+=8000;B2LInput::poll(&s,&t);assert(jack_looks==2&&jack_low);
  tick+=1000;B2LInput::poll(&s,&t);assert(jack_looks==2);   /* with the keys, not with every look at the finger */
  assert(s.powerLooks==3&&s.powerDark&&t.ms==30);
  /* round 167: in the dark it listens for two taps, with its power there; the key that lights the display ends that before the picture */
  assert(s.tapLooks==3&&s.tapDark&&s.tapWanted==(s.power.where==B2L_TP_POWERED)&&s.powerMay==!b2l_tt_mine(&s.tap,true));
  /* round 164: a key pressed in the dark counts as the display for three seconds; while the chip gets its power back it is looked at sooner */
  *(uint32_t*)(s.backing+0x44)&=~(1u<<4);
  for(unsigned i=0;i<4;++i){tick+=8000;B2LInput::poll(&s,&t);}
  assert(keys.size()==1&&!s.powerDark&&!s.tapDark);tick+=2900000;B2LInput::poll(&s,&t);assert(!s.powerDark);
  assert(s.tapDark);tick+=200000;B2LInput::poll(&s,&t);assert(s.powerDark);
  s.power.where=B2L_TP_STARTING;tick+=30000;B2LInput::poll(&s,&t);assert(t.ms==10);
  s.power.where=B2L_TP_DARK;tick+=30000;B2LInput::poll(&s,&t);assert(t.ms==30);
  display_off=0;tick+=30000;s.touch=false;B2LInput::poll(&s,&t);assert(!s.powerDark&&!s.tapDark&&t.ms==4);
 }
 /* round 171: side key and volume down for a second: the disks brought up to date once a hold; not with volume up, not for a short press */
 {B2LInput s;IOTimerEventSource t;s.touch=false;tick=20000000;saves=recovery_requests=0;
  auto look=[&](unsigned n){while(n--){tick+=8000;B2LInput::poll(&s,&t);}};
  auto side=[&](bool d){if(d)*(uint32_t*)(s.backing+0x44)&=~(1u<<4);else *(uint32_t*)(s.backing+0x44)|=1u<<4;};
  auto down=[&](bool d){if(d)*(uint32_t*)(s.backing+4)&=~(1u<<4);else *(uint32_t*)(s.backing+4)|=1u<<4;};
  auto up=[&](bool d){if(d)*(uint32_t*)(s.backing+4)&=~(1u<<3);else *(uint32_t*)(s.backing+4)|=1u<<3;};
  look(4);side(true);look(300);assert(!saves);down(true);look(110);assert(!saves);look(30);assert(saves==1);look(400);assert(saves==1);
  down(false);look(4);down(true);look(140);assert(saves==2);down(false);look(4);up(true);look(300);assert(saves==2&&!recovery_requests);
  up(false);look(4);down(true);look(60);down(false);look(4);assert(saves==2);}
 delivered.clear();keys.clear();fingers.clear();activity_hints=boosts=recovery_requests=0;tick=1;
 IOTimerEventSource timer;
 {B2LInput s;unsigned before=activity_hints;s.add(0x60,{Event{}});B2LInput::poll(&s,&timer);assert(s.next==1&&!s.eventCount&&timer.ms==16&&activity_hints==before);}
 // Deferred retry runs after its deadline and preserves the GPIO/poll cadence.
 {B2LInput s;s.touch=false;s.initPending=true;s.nextInitUS=tick+1000000;
  B2LInput::poll(&s,&timer);assert(!s.initCalls&&s.initPending&&timer.ms==16);
  tick=s.nextInitUS;s.add(0x60,{Event{}});B2LInput::poll(&s,&timer);
  assert(s.initCalls==1&&s.touch&&!s.initPending&&s.next==1&&timer.ms==16);
 }
 // Preserve a press, 30 moves and release in chronological order using 2 bus commands.
 {B2LInput s;delivered.clear();std::vector<Event> bulk;unsigned before=activity_hints;
  s.add(0x60,{event(1,100,200,31)});
  for(unsigned i=0;i<30;i++)bulk.push_back(event(2,101+i,201+i,30-i));
  bulk.push_back(event(3,140,240,0));s.add(0x61,bulk);
  B2LInput::poll(&s,&timer);assert(s.next==2&&s.eventCount==32&&s.updateCount==32&&s.bulkCount==1);
  assert(delivered.size()==32&&std::get<1>(delivered.front())==1&&std::get<1>(delivered.back())==0);
  assert(activity_hints==before+32);
  assert(std::get<2>(delivered[1])==101&&std::get<2>(delivered[30])==130&&!s.touches.Finger[0].Active);
 }
 // 31 behind one is all a read can say: bounded 248-byte bulk, no clear/reset/drop.
 {B2LInput s;delivered.clear();std::vector<Event> bulk(31,event(2,150,250,31));
  s.add(0x60,{event(1,100,200,31)});s.add(0x61,bulk);
  B2LInput::poll(&s,&timer);assert(s.eventCount==32&&s.maxPending==31&&s.touch&&!s.failures);
  s.add(0x60,{event(3,150,250,0)});B2LInput::poll(&s,&timer);assert(!s.touches.Finger[0].Active&&s.eventCount==33);
 }
 // Round 141: the strongest touch's flag, and the two low bits of the type, are not part of the count: one
 // command and no empty places. A finger taken for a palm (5) or a wet one (6) is a finger; type 2 is not.
 {B2LInput s;delivered.clear();Event e=event(1,100,200,0);e[7]|=0x20;s.add(0x60,{e});
  B2LInput::poll(&s,&timer);assert(s.next==1&&!s.bulkCount&&!s.maxPending&&s.eventCount==1&&is(0,0,1,100,200));
  e=event(3,100,200,1);e[7]|=0x20;s.add(0x60,{e});e=touch(2,1,300,400,0);e[6]|=0x40;e[7]|=0x40;s.add(0x61,{e});
  B2LInput::poll(&s,&timer);assert(s.next==3&&s.maxPending==1&&delivered.size()==3&&is(2,1,1,300,400));
  e=touch(3,1,500,600,0);e[6]|=0x40;e[7]|=0x80;s.add(0x60,{e});B2LInput::poll(&s,&timer);assert(is(3,2,1,500,600));
  e=touch(4,1,700,800,0);e[7]|=0x80;s.add(0x60,{e});B2LInput::poll(&s,&timer);assert(delivered.size()==4);
 }
 // First event survives a failed bulk read. No uninitialized bulk bytes dispatched.
 {B2LInput s;delivered.clear();s.add(0x60,{event(1,10,20,1)});s.add(0x61,{event(3,10,20,0)},false);
  B2LInput::poll(&s,&timer);assert(delivered.size()==1&&s.touches.Finger[0].Active&&s.failures==1&&s.transferFailures==1);
  s.add(0x60,{event(3,10,20,0)});B2LInput::poll(&s,&timer);assert(delivered.size()==2&&!s.touches.Finger[0].Active&&!s.failures);
 }
 // Three failures in a row release the contact once, leave GPIO alive and set up again at the old timing.
 {B2LInput s;delivered.clear();s.add(0x60,{event(1,10,20,0)});B2LInput::poll(&s,&timer);
  for(unsigned i=0;i<3;i++){s.add(0x60,{Event{}},false);B2LInput::poll(&s,&timer);tick+=30000;}
  assert(!s.touch&&s.transferFailures==3&&s.quiesced==1&&delivered.size()==2&&std::get<1>(delivered.back())==0);
  assert(s.slowBus&&s.initPending&&!s.initAttempts&&!s.failures);
  B2LInput::poll(&s,&timer);assert(s.next==4&&!s.initCalls);
  tick=s.nextInitUS+5000000;s.add(0x60,{Event{}});B2LInput::poll(&s,&timer);
  assert(s.initCalls==1&&s.touch&&s.next==5&&timer.ms==16);
 }
 // Failures are short now: a controller that is busy for some looks is asked again, not set up again; the finger stays.
 {B2LInput s;delivered.clear();s.add(0x60,{event(1,10,20,0)});B2LInput::poll(&s,&timer);
  for(unsigned i=0;i<8;i++){s.add(0x60,{Event{}},false);tick+=4000;B2LInput::poll(&s,&timer);}
  assert(s.touch&&s.failures==8&&!s.quiesced&&delivered.size()==1);
  s.add(0x60,{event(3,10,20,0)});B2LInput::poll(&s,&timer);assert(!s.failures&&delivered.size()==2);
  for(unsigned i=0;i<2;i++){s.add(0x60,{Event{}},false);tick+=90000;B2LInput::poll(&s,&timer);}
  assert(s.touch&&s.failures==2);
 }
 // Diagnostics expose scheduling gaps without changing GPIO debounce cadence.
 {B2LInput s;s.add(0x60,{Event{}});B2LInput::poll(&s,&timer);tick+=75000;
  s.add(0x60,{Event{}});B2LInput::poll(&s,&timer);assert(s.maxPollGapUS>=75000&&s.maxPollWorkUS&&timer.ms==16);}
 // Display off: no touch reads, the keys every 30 ms, one release so no finger stays down;
 // back on, reads and the 20 ms cadence return.
 {B2LInput s;delivered.clear();display_off=1;B2LInput::poll(&s,&timer);
  assert(s.next==0&&timer.ms==30&&delivered.size()==1&&std::get<1>(delivered[0])==0&&s.touchResting);
  B2LInput::poll(&s,&timer);assert(s.next==0&&delivered.size()==1&&timer.ms==30);
  display_off=0;s.add(0x60,{Event{}});B2LInput::poll(&s,&timer);assert(s.next==1&&timer.ms==16&&!s.touchResting);
  // what touched the dark screen is thrown away, once
  assert(s.clears==1);s.add(0x60,{Event{}});B2LInput::poll(&s,&timer);assert(s.clears==1);}
 // Round 142, the screen dark: a press of the power key of 50 ms, whenever it falls between two looks, is one press and
 // one release (at 100 ms a look most were none, and the key had to be pressed twice); a spike of 5 ms is none.
 for(unsigned phase=0;phase<60000;phase+=1000){
  B2LInput s;display_off=1;tick=50000000;keys.clear();B2LInput::poll(&s,&timer);assert(timer.ms==30);
  uint32_t*pin=(uint32_t*)(s.backing+0x44);const uint64_t from=tick+100000+phase;unsigned looks=0;
  while(tick<from+300000){tick+=timer.ms*1000;++looks;
   const bool down=(tick>=from&&tick<from+50000)||(tick>=from+200000&&tick<from+205000);
   if(down)*pin&=~(1u<<4);else *pin|=1u<<4;
   B2LInput::poll(&s,&timer);}
  assert(keys.size()==2&&keys[0]==1&&keys[1]==0&&!s.next&&looks<22);
  display_off=0;
 }
 /* Round 177: asleep in the dark until a pin moves. `watch' has time pass until the timer or a pin's interrupt brings the next look. */
 {auto pin=[&](B2LInput&s,unsigned bit,bool down){uint32_t*r=(uint32_t*)(s.backing+bit/8*0x20+4);if(down)*r&=~(1u<<bit%8);else *r|=1u<<bit%8;
   const uint32_t moved=(b2l_pins_levels()^pins_at)&pins_open;if(moved&&!pins_dead){pins_open&=~moved;pins_came|=moved;pins_at^=moved;B2LInput::pinMoved(&s);}};
  struct Event{uint64_t at;unsigned bit;bool down;};
  unsigned looks=0;
  auto watch=[&](B2LInput&s,uint64_t for_us,std::vector<Event> events){const uint64_t end=tick+for_us;uint64_t next=tick+timer.ms*1000;size_t e=0;looks=0;
   for(auto&x:events)x.at+=end-for_us;
   while(tick<end){tick=e<events.size()&&events[e].at<next?events[e].at:next;if(tick>end){tick=end;break;}
    const unsigned had=s.pinSource.count;
    if(e<events.size()&&events[e].at==tick){pin(s,events[e].bit,events[e].down);++e;}
    if(s.pinSource.count!=had){++looks;B2LInput::pinCalled(&s,s.told_by,1);next=tick+timer.ms*1000;}
    else if(tick>=next){++looks;B2LInput::poll(&s,&timer);next=tick+timer.ms*1000;}}};
  const unsigned side=20,up=3,down=4,bixby=6,jack=18,glass=8;
  auto begins=[&](B2LInput&s,bool proven){s.timer=&timer;wires=s.backing;gB2LInput=&s;pins_open=pins_came=0;pins_dead=false;pins_between=nullptr;pins_at=b2l_pins_levels();keys.clear();
   s.rest.on=true;s.rest.proven=proven;s.rest.levels=b2l_pins_levels();s.touch=false;s.tap.never=true;tick=100000000;s.rest.moved_us=tick;display_off=1;s.pinSource.count=0;B2LInput::poll(&s,&timer);};
  /* until the side key's interrupt has come once, every 30 ms as ever; then a press in the dark, and it is believed */
  {B2LInput s;begins(s,false);watch(s,20000000,{});assert(timer.ms==30&&looks>600&&!s.rest.rests);
   watch(s,1000000,{{5000,side,true},{105000,side,false}});assert(s.rest.proven&&keys.size()==2);watch(s,5000000,{});assert(timer.ms==2000&&s.rest.rests==1);
   watch(s,60000000,{});assert(looks<=31&&keys.size()==2);}
  /* with the display on it is proven by the press that turns it off; a line never seen to tell leaves all as it was */
  {B2LInput s;begins(s,false);display_off=0;watch(s,1000000,{{5000,side,true},{105000,side,false}});assert(s.rest.proven&&keys.size()==2);
   const unsigned opened=pins_opened;watch(s,1000000,{});assert(pins_opened==opened&&!pins_open);display_off=1;watch(s,10000000,{});assert(timer.ms==2000);
   /* the display on without a key: at once */
   display_off=0;const unsigned c=s.pinSource.count;b2l_input_kick();assert(s.pinSource.count==c+1);B2LInput::pinCalled(&s,s.told_by,1);assert(timer.ms<=16&&!s.touchResting&&!pins_open);
   B2LInput t;begins(t,false);pins_dead=true;display_off=0;watch(t,3000000,{{5000,side,true},{105000,side,false},{1005000,side,true},{1105000,side,false}});
   assert(!t.rest.proven&&t.rest.over&&keys.size()==4);display_off=1;watch(t,9000000,{});assert(timer.ms==30&&!pins_open);}
  /* every key, 50 ms, whenever it falls in the sleep: one press, one release, told within some 10 ms; spikes are none; the jack's line is heard */
  for(unsigned k:{side,up,down,bixby})for(unsigned phase=0;phase<2100000;phase+=70000){
   B2LInput s;begins(s,true);watch(s,6000000,{});assert(timer.ms==2000);
   const unsigned heard=jack_looks;
   watch(s,3000000,{{phase,k,true},{phase+50000,k,false},{phase+200000,k,true},{phase+203000,k,false},{phase+400000,jack,true},{phase+500000,jack,false}});
   const int n=k==side?0:k==up?1:k==down?2:3;assert(keys.size()==2&&keys[0]==2*n+1&&keys[1]==2*n&&looks<110&&jack_looks>heard+3);
   assert(s.rest.calls==1);watch(s,5000000,{});assert(timer.ms==2000);}
  /* a key held down keeps the looks as they were: the disks and the recovery are still three seconds of two keys */
  {B2LInput s;begins(s,true);watch(s,6000000,{});recovery_requests=0;watch(s,4000000,{{500000,up,true},{600000,down,true}});assert(recovery_requests&&timer.ms==30);recovery_requests=0;}
  /* moved between the look and the opening: nobody tells of that, and it is seen all the same */
  {B2LInput s;begins(s,true);static B2LInput*one;one=&s;watch(s,3990000,{});pins_between=[]{*(uint32_t*)(one->backing+0x44)&=~(1u<<4);pins_between=nullptr;};
   watch(s,100000,{});assert(!pins_between&&keys.size()==1&&!s.rest.misses);}
  /* an interrupt that is lost: seen by the clock, and after three the sleeps are over until the next start */
  {B2LInput s;begins(s,true);pins_dead=true;for(unsigned i=0;i<3;++i){watch(s,6000000,{});assert(timer.ms==2000&&!s.rest.over);watch(s,6000000,{{100000,side,true},{4100000,side,false}});}
   assert(s.rest.over&&keys.size()==6);watch(s,9000000,{});assert(timer.ms==30);}
  /* two taps: the chip's line ends the sleep only while it listens; a chip on its way, or a line that stays down, is looked at as before */
  {B2LInput s;begins(s,true);s.tap.never=false;s.tap.where=B2L_TT_LISTENING;watch(s,6000000,{});assert(timer.ms==2000&&(pins_open>>glass&1));
   watch(s,50000,{{10000,glass,true}});assert(looks==2&&timer.ms==30);watch(s,9000000,{});assert(timer.ms==30);pin(s,glass,false);watch(s,9000000,{});assert(timer.ms==2000);
   s.tap.where=B2L_TT_COMING;s.tap.never=false;watch(s,2100000,{});assert(timer.ms==10);
   s.tap.where=B2L_TT_AWAKE;s.tap.never=true;watch(s,6000000,{});assert(timer.ms==2000&&!(pins_open>>glass&1));pin(s,glass,true);watch(s,6000000,{});assert(timer.ms==2000&&!s.rest.misses);}
  /* a trial that is asked for, a chip to be set up: at the old pace until it is done */
  {B2LInput s;begins(s,true);s.touch=true;gB2LTouchRestAsked=1;watch(s,9000000,{});assert(timer.ms==30);s.power.where=B2L_TP_DARK;watch(s,5000000,{});assert(timer.ms==2000);
   gB2LTouchRestAsked=0;s.power.where=B2L_TP_POWERED;s.touch=false;s.initPending=true;s.nextInitUS=tick+30000000;watch(s,9000000,{});assert(timer.ms==30);}
  /* left alone, or a pin that is not to be had */
  {B2LInput s;begins(s,true);s.rest.on=false;const unsigned opened=pins_opened;watch(s,9000000,{});assert(timer.ms==30&&pins_opened==opened);}
  display_off=0;gB2LInput=nullptr;}
 // A moving finger: 8 ms, and the CPUs told at each event; 16 ms a second after the last one.
 {B2LInput s;unsigned before=boosts;s.add(0x60,{event(1,10,20,0)});B2LInput::poll(&s,&timer);assert(timer.ms==8&&boosts==before+1);
  s.add(0x60,{event(3,10,20,0)});B2LInput::poll(&s,&timer);assert(timer.ms==8&&boosts==before+2);
  tick+=1100000;s.add(0x60,{Event{}});B2LInput::poll(&s,&timer);assert(timer.ms==16&&boosts==before+2);}
 // The interrupt line is believed after 16 events read with it low: then no read while it is high,
 // but one every quarter of a second; a line that never goes low is never believed.
 {B2LInput s;s.pin(false);
  for(unsigned i=0;i<16;i++){s.add(0x60,{event(2,10+i,20,0)});B2LInput::poll(&s,&timer);}
  assert(b2l_touch_line_believed(&s.line)&&timer.ms==4);s.pin(true);const size_t reads=s.next;
  for(unsigned i=0;i<10;i++)B2LInput::poll(&s,&timer);
  assert(s.next==reads&&s.line.skipped==10);
  s.pin(false);s.add(0x60,{event(3,10,20,0)});B2LInput::poll(&s,&timer);assert(s.next==reads+1&&!s.touches.Finger[0].Active);
  s.pin(true);tick+=300000;s.add(0x60,{Event{}});B2LInput::poll(&s,&timer);assert(s.next==reads+2);
  tick+=1000000;s.add(0x60,{Event{}});B2LInput::poll(&s,&timer);assert(timer.ms==8);
  B2LInput t;for(unsigned i=0;i<40;i++){t.add(0x60,{event(2,10+i,20,0)});B2LInput::poll(&t,&timer);}
  assert(!b2l_touch_line_believed(&t.line)&&!t.line.skipped);}
 // Round 136, two fingers (the pinch): each touch number is a finger of its own, a second press is no
 // longer dropped, each moves and lifts by itself, and a number past the tenth is left alone.
 {B2LInput s;delivered.clear();
  s.add(0x60,{touch(1,1,100,200,3)});s.add(0x61,{touch(2,1,900,1000,2),touch(1,2,110,210,1),touch(2,2,890,990,0)});
  B2LInput::poll(&s,&timer);
  assert(delivered.size()==4&&s.updateCount==4&&B2LSecTsTouchesDown(&s.touches)==2&&timer.ms==8);
  assert(is(0,0,1,100,200)&&is(1,1,1,900,1000));
  assert(fingers.back()==1);const size_t changes=fingers.size();
  assert(is(2,0,1,110,210)&&is(3,1,1,890,990));
  s.add(0x60,{touch(1,3,110,210,1)});s.add(0x61,{touch(11,1,5,5,0)});B2LInput::poll(&s,&timer);
  assert(delivered.size()==5&&is(4,0,0,110,210));
  assert(!s.touches.Finger[0].Active&&s.touches.Finger[1].Active&&B2LSecTsTouchesDown(&s.touches)==1);
  // a lift of a touch that never pressed changes nothing; the second finger lifts last
  s.add(0x60,{touch(3,3,7,7,1)});s.add(0x61,{touch(2,3,880,980,0)});B2LInput::poll(&s,&timer);
  assert(delivered.size()==6&&is(5,1,0,880,980)&&B2LSecTsTouchesDown(&s.touches)==0);
  // the screen's answer is looked at from the moment the last finger was told gone, and once
  assert(fingers.size()==changes+1&&fingers.back()==0);
 }
 // Round 171: how warm it is, told when the display comes on, below zero too, and not when nobody knows.
 for(int k=0;k<3;++k){B2LInput s;battery_centi=k?-700:2140;battery_known=k<2;display_off=1;B2LInput::poll(&s,&timer);display_off=0;
  s.add(0x60,{Event{}});B2LInput::poll(&s,&timer);assert(s.clears==1&&s.warmth==(k==0?21:k==1?-7:99));}
 // Round 171: a move without its press is a finger; the chip's own words. Its queue was full: every finger is lifted, and the one
 // that still moves is taken again. It started again, in the middle of a swipe: lifted, set up at once, in the same look.
 {B2LInput s;delivered.clear();
  s.add(0x60,{touch(3,2,70,80,1)});s.add(0x61,{touch(3,3,71,81,0)});B2LInput::poll(&s,&timer);
  assert(delivered.size()==2&&is(0,2,1,70,80)&&is(1,2,0,71,81));delivered.clear();
  s.add(0x60,{touch(1,1,10,20,3)});s.add(0x61,{touch(2,1,30,40,2),Event{5,1,0,0,0,0,0,1},touch(2,2,31,41,0)});B2LInput::poll(&s,&timer);
  assert(delivered.size()==5&&is(2,0,0,10,20)&&is(3,1,0,30,40)&&is(4,1,1,31,41)&&!s.initCalls&&!s.cycles&&s.touch);
  delivered.clear();s.add(0x60,{Event{9,0,0x20,0,0,0,0,0}});B2LInput::poll(&s,&timer);
  assert(delivered.size()==2&&s.initCalls==1&&!s.cycles&&s.touch&&B2LSecTsTouchesDown(&s.touches)==0&&!s.says[0]);
  s.add(0x60,{Event{5,2,0,0,0,0,0,0}});B2LInput::poll(&s,&timer);assert(s.cycles==1&&s.initCalls==2);
  // the others of its words are none of these: water, a change of mode, two taps
  s.add(0x60,{Event{9,1,1,0,0,0,0,2}});s.add(0x61,{Event{0x1d,0x61,2,2,0,0,0,1},Event{9,0,0x10,0,0,0,0,0}});B2LInput::poll(&s,&timer);
  assert(s.initCalls==2&&s.cycles==1&&!s.says[0]);
 }
 // The tenth finger is the last one taken; the screen going off lifts every finger that is down.
 {B2LInput s;delivered.clear();
  s.add(0x60,{touch(10,1,40,50,1)});s.add(0x61,{touch(4,1,60,70,0)});B2LInput::poll(&s,&timer);
  assert(delivered.size()==2&&is(0,9,1,40,50)&&is(1,3,1,60,70));
  display_off=1;B2LInput::poll(&s,&timer);display_off=0;
  assert(delivered.size()==5&&B2LSecTsTouchesDown(&s.touches)==0);
  assert(is(2,0,0,0,0)&&is(3,3,0,60,70)&&is(4,9,0,40,50));
 }
 // Three failed reads lift two fingers, each once.
 {B2LInput s;delivered.clear();s.add(0x60,{touch(2,1,10,20,1)});s.add(0x61,{touch(5,1,30,40,0)});B2LInput::poll(&s,&timer);
  for(unsigned i=0;i<3;i++){s.add(0x60,{Event{}},false);tick+=30000;B2LInput::poll(&s,&timer);}
  assert(!s.touch&&delivered.size()==5&&B2LSecTsTouchesDown(&s.touches)==0&&s.freed==1);
  assert(is(2,0,0,0,0)&&is(3,1,0,10,20)&&is(4,4,0,30,40));
 }
 // Round 140, a finger told at even steps: the press at once, then looks at the line every millisecond and no read
 // while it is high; the moves come 5 ms behind at 240 a second, the release after the last of them, all in order;
 // the keys still hold for two looks 8 ms apart, and a line that is not believed is asked no more often than before.
 {hz=240;tick=10000000;B2LInput s;delivered.clear();s.line.low=100;s.pin(false);
  s.add(0x60,{event(1,1000,2000,0)});B2LInput::poll(&s,&timer);
  assert(s.pace.hz==240&&delivered.size()==1&&is(0,0,1,1000,2000)&&!timer.ms&&timer.us>=200&&timer.us<=1000);
  const uint64_t from=tick;unsigned moves=0,polls=0;
  while(moves<8){tick+=timer.us;++polls;
   const bool due=tick>=from+(moves+1)*8333;s.pin(!due);
   if(due){++moves;s.add(0x60,{event(2,1000,2000+80*moves,0)});}
   B2LInput::poll(&s,&timer);assert(s.next==1+moves&&timer.us>=200&&timer.us<=1000);}
  assert(polls>60&&delivered.size()>=13&&delivered.size()<=17);
  for(size_t i=1;i<delivered.size();i++)assert(std::get<1>(delivered[i])==1&&std::get<3>(delivered[i])>std::get<3>(delivered[i-1])&&std::get<3>(delivered[i])-std::get<3>(delivered[i-1])<=62);
  for(unsigned i=0;i<14;i++){tick+=timer.us;s.pin(true);B2LInput::poll(&s,&timer);}
  s.pin(false);s.add(0x60,{event(3,1000,2640,0)});B2LInput::poll(&s,&timer);
  assert(std::get<1>(delivered.back())==0&&timer.ms==4&&!b2l_touch_pace_any(&s.pace)&&s.kinds.n[B2L_TOUCH_KIND_MOVE]==8&&s.kinds.n[B2L_TOUCH_KIND_PRESS]==1&&s.kinds.n[B2L_TOUCH_KIND_RELEASE]==1);
  // the power key while a finger is down: not before 7 ms
  tick+=4000;
  s.add(0x60,{event(1,5,5,0)});B2LInput::poll(&s,&timer);s.pin(true);*(uint32_t*)(s.gpio+0x44)&=~(1u<<4);
  unsigned looks=0;while(!s.stable[0]){tick+=1000;B2LInput::poll(&s,&timer);assert(++looks<40);}
  assert(looks>=7);
  // the display goes off: the finger is lifted once
  delivered.clear();display_off=1;B2LInput::poll(&s,&timer);assert(delivered.size()==1&&is(0,0,0,5,5)&&timer.ms==30);display_off=0;
  // back to the reports as they come, once no finger is down
  hz=0;s.pin(false);s.add(0x60,{event(1,7,7,0)});B2LInput::poll(&s,&timer);assert(s.pace.hz==0);
  s.add(0x60,{event(2,9,9,0)});B2LInput::poll(&s,&timer);assert(is(delivered.size()-1,0,1,9,9)&&timer.ms==4);
  hz=240;s.add(0x60,{event(2,11,11,0)});B2LInput::poll(&s,&timer);assert(s.pace.hz==0&&is(delivered.size()-1,0,1,11,11));
  s.add(0x60,{event(3,11,11,0)});B2LInput::poll(&s,&timer);s.pin(true);B2LInput::poll(&s,&timer);assert(s.pace.hz==240);
  // the line is high and not believed: it has 12 ms to drop; one that was high at 16 events, 7
  B2LInput t;t.add(0x60,{event(1,50,50,0)});B2LInput::poll(&t,&timer);
  for(unsigned i=0;i<11;i++){tick+=1000;B2LInput::poll(&t,&timer);}assert(t.next==1);
  tick+=1000;t.add(0x60,{event(2,60,60,0)});B2LInput::poll(&t,&timer);assert(t.next==2);
  t.line.high=16;for(unsigned i=0;i<6;i++){tick+=1000;B2LInput::poll(&t,&timer);}assert(t.next==2);
  tick+=1000;t.add(0x60,{event(2,60,60,0)});B2LInput::poll(&t,&timer);assert(t.next==3);
  hz=0;}
 // Round 141, a panel that looks every 8.33 ms by its own clock, has the event 1.5 ms before its line drops and lets
 // it rise when it was read. A line that works is believed within the first touch, and then no event is read with it
 // high; a dead one leaves a read every 7 ms, a stuck one no more than that; no event waits long, none is lost.
 for(int kind=0;kind<3;kind++){hz=240;tick=50000000;delivered.clear();B2LInput s;
  const uint64_t from=tick;unsigned made=0,seen=0,high=0,empties=0;uint64_t worst=0,waited=0;std::vector<uint64_t> born;
  while(tick<from+3000000){
   while(from+made*8333<=tick&&made<360){born.push_back(from+made*8333);++made;}
   const bool has=seen<made,low=kind==2||(kind==0&&has&&tick>=born[seen]+1500);
   s.pin(!low);const size_t before=s.next;const unsigned n=made-seen;
   if(has)s.add(0x60,{event(seen?2:1,1000,100+seen,n-1)});else s.add(0x60,{Event{}});
   if(n>1){std::vector<Event> more;for(unsigned i=1;i<n;i++)more.push_back(event(2,1000,100+seen+i,n-1-i));s.add(0x61,more);}
   const uint64_t now=tick;B2LInput::poll(&s,&timer);
   if(s.next==before){while(s.script.size()>before)s.script.pop_back();}
   else if(has){waited+=now-born[seen];if(now-born[seen]>worst)worst=now-born[seen];if(!low&&seen>40)++high;seen=made;}
   else ++empties;
   tick+=timer.us?timer.us:1000*timer.ms;
  }
  assert(seen==360&&!s.failures);
  if(kind==0)assert(b2l_touch_line_believed(&s.line)&&!high&&worst<13000&&waited/360<3000&&empties<8);
  if(kind==1)assert(b2l_touch_line_deaf(&s.line)&&worst<14000&&s.next<500);
  if(kind==2)assert(s.next<800&&worst<10000);
  hz=0;}
 // The timing registers: 52 kHz as found, 400 kHz as set, the other fields kept.
 {const uint32_t found[3]={0x0180ff00,0x030003f8,0x00ff0000};uint32_t fast[3];b2l_touch_fast_timing(found,fast);
  assert(fast[0]==0x01f0ff00&&fast[1]==0x030003e0&&fast[2]==0x00210000);}
}
'''
rest=(arm/'b2l_input_rest.h').read_text(encoding='utf-8')
whole=(pre.replace('LIFTALL',lift)+body+post).replace('#include "b2l_input_rest.h"',rest)
# round 177: each of these must be noticed
broken=[('if(!b2l_ir_stays(&rest,now,b2l_pins_levels()))longer=0;',''),
 ('	r->levels = levels;\n	r->moved_us = now;\n	return false;','	r->moved_us = now;\n	return false;'),
 ('++r->misses >= B2L_IR_MISSES','false'),('	if (!r->proven) {\n		r->open = B2L_IR_SIDE;\n	} else if','	if'),
 ('(came & B2L_IR_SIDE) != 0 && !r->proven','!r->proven'),(' | (listens ? B2L_IR_TOUCH : 0)',''),
 ('busy||(listens&&!(rest.levels&B2L_IR_TOUCH))','busy'),('dark && !busy &&','dark &&'),
 ('if(told_by)told_by->interruptOccurred(NULL,NULL,0);',''),('B2L_IR_KEYS             (B2L_IR_SIDE | 1u << 3 |','B2L_IR_KEYS             (B2L_IR_SIDE |')]
def build(td,name,text):
 p=Path(td);(p/(name+'.cpp')).write_text(text,encoding='utf-8')
 subprocess.run(shlex.split(os.environ.get('CXX','clang++'))+['-std=c++17','-Wall','-Wextra','-Werror','-Wno-unused-variable','-Wno-unused-parameter',*(['-Wno-unused-function'] if name!='test' else []),'-fsanitize=address,undefined','-I',str(arm),str(p/(name+'.cpp')),str(p/'parser.o'),'-o',str(p/name)],check=True)
 try: return subprocess.run([str(p/name)],capture_output=name!='test',timeout=60).returncode
 except subprocess.TimeoutExpired: return -1
with tempfile.TemporaryDirectory(prefix='b2l-input-poll-') as td:
 p=Path(td)
 subprocess.run(shlex.split(os.environ.get('CC','clang'))+['-std=c11','-Wall','-Wextra','-Werror','-fsanitize=address,undefined','-I',str(arm),'-c',str(arm/'B2LSecTsParser.c'),'-o',str(p/'parser.o')],check=True)
 assert build(td,'test',whole)==0
 for k,(old,new) in enumerate(broken):
  assert whole.count(old)==1,old
  assert build(td,'broken%d'%k,whole.replace(old,new))!=0,(old,new)
print('actual poll + real parser: asleep until a pin moves (%d broken variants noticed), FIFO ordering, 32-record bound, 31 backlog, partial failure, cutoff, timing, display-off, finger cadence, interrupt line, 400 kHz, ten fingers PASS'%len(broken))

#!/usr/bin/env python3
"""Run the actual B2LInput::poll body with a scripted sec_ts bus and real parser."""
from pathlib import Path
import os,shlex,subprocess,tempfile
root=Path(__file__).resolve().parents[1];arm=root/'xnu-overlay/iokit/Kernel/arm'
s=(arm/'B2LInput.cpp').read_text();body=s[s.index('void B2LInput::poll('):s.index('void B2LInput::stop(')]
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
}
struct OSObject{};
struct IOTimerEventSource{unsigned ms=0;void setTimeoutMS(unsigned n){ms=n;}};
static uint64_t tick=1;
static std::vector<std::tuple<int,int,int,int>> delivered;
static unsigned activity_hints;
void b2l_native_cache_input_activity(){activity_hints++;}
void b2l_hid_key(int,int){}
static unsigned boosts;
void b2l_cpu_touch_boost(){boosts++;}
static unsigned recovery_requests;
void b2l_power_request_recovery(){recovery_requests++;}
void b2l_hid_touch(int f,int d,int x,int y){delivered.emplace_back(f,d,x,y);}
static int display_off;
int b2l_fb_display_is_off(){return display_off;}
#define B2L_INPUT_STANDBY_MS 100
void IOLog(const char*,...){}
void b2l_diag_record(const char*,...){}
using Event=std::array<uint8_t,8>;
struct Read{uint8_t cmd;std::vector<uint8_t> bytes;bool ok;};
static Event event(unsigned action,unsigned x,unsigned y,unsigned remaining){
 Event e={};e[0]=(action<<6)|4;e[1]=x>>4;e[2]=y>>4;e[3]=((x&15)<<4)|(y&15);e[6]=1;e[7]=remaining;return e;
}
class B2LInput:public OSObject{
public:
 alignas(uint32_t) uint8_t backing[128]={};uint8_t*gpio=backing;
 bool stable[4]={},candidate[4]={},touch=true,touchResting=false;
 unsigned debounce[4]={},failures=0,keyLogs=0;
 B2L_SEC_TS_POINTER pointer={};
 uint64_t pollCount=0,eventCount=0,updateCount=0,bulkCount=0,transferFailures=0;
 uint64_t lastPollStart=0,lastDiagnostic=0,lastDiagnosticUpdates=0,maxPollGapUS=0,maxPollWorkUS=0,chordStart=0;
 unsigned maxPending=0,quiesced=0;
 unsigned initAttempts=0,initCalls=0;bool initPending=false;uint64_t nextInitUS=0;
 uint64_t transferTimeUS=0,maxTransferUS=0;
 bool slowBus=false;uint64_t lastEventUS=0;struct b2l_touch_line line={};
 void pin(bool high){if(high)gpio[0x24]|=1;else gpio[0x24]&=~1;}
 std::vector<Read> script;size_t next=0;
 B2LInput(){memset(backing,0xff,sizeof(backing));}
 static uint64_t uptimeUS(){return tick++;}
 void quiesce(){quiesced++;}
 bool command(uint8_t cmd,uint8_t*out,unsigned n){
  assert(n&&n<=256&&next<script.size());const auto&r=script[next++];assert(r.cmd==cmd&&r.bytes.size()==n);
  if(r.ok)memcpy(out,r.bytes.data(),n);return r.ok;
 }
 void add(uint8_t cmd,const std::vector<Event>&events,bool ok=true){
  Read r={cmd,{},ok};for(auto&e:events)r.bytes.insert(r.bytes.end(),e.begin(),e.end());script.push_back(r);
 }
 void initializeTouch(){assert(initPending&&uptimeUS()>=nextInitUS);++initCalls;++initAttempts;initPending=false;touch=true;}
 static void poll(OSObject*,IOTimerEventSource*);
};
'''
post=r'''
int main(){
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
  assert(std::get<2>(delivered[1])==101&&std::get<2>(delivered[30])==130&&!s.pointer.Active);
 }
 // 63 remaining is legitimate backlog: bounded 248-byte bulk, no clear/reset/drop.
 {B2LInput s;delivered.clear();std::vector<Event> bulk(31,event(2,150,250,32));
  s.add(0x60,{event(1,100,200,63)});s.add(0x61,bulk);
  B2LInput::poll(&s,&timer);assert(s.eventCount==32&&s.maxPending==63&&s.touch&&!s.failures);
  s.add(0x60,{event(3,150,250,0)});B2LInput::poll(&s,&timer);assert(!s.pointer.Active&&s.eventCount==33);
 }
 // First event survives a failed bulk read. No uninitialized bulk bytes dispatched.
 {B2LInput s;delivered.clear();s.add(0x60,{event(1,10,20,1)});s.add(0x61,{event(3,10,20,0)},false);
  B2LInput::poll(&s,&timer);assert(delivered.size()==1&&s.pointer.Active&&s.failures==1&&s.transferFailures==1);
  s.add(0x60,{event(3,10,20,0)});B2LInput::poll(&s,&timer);assert(delivered.size()==2&&!s.pointer.Active&&!s.failures);
 }
 // Three failures in a row release the contact once, leave GPIO alive and set up again at the old timing.
 {B2LInput s;delivered.clear();s.add(0x60,{event(1,10,20,0)});B2LInput::poll(&s,&timer);
  for(unsigned i=0;i<3;i++){s.add(0x60,{Event{}},false);B2LInput::poll(&s,&timer);}
  assert(!s.touch&&s.transferFailures==3&&s.quiesced==1&&delivered.size()==2&&std::get<1>(delivered.back())==0);
  assert(s.slowBus&&s.initPending&&!s.initAttempts&&!s.failures);
  B2LInput::poll(&s,&timer);assert(s.next==4&&!s.initCalls);
  tick=s.nextInitUS+5000000;s.add(0x60,{Event{}});B2LInput::poll(&s,&timer);
  assert(s.initCalls==1&&s.touch&&s.next==5&&timer.ms==16);
 }
 // Diagnostics expose scheduling gaps without changing GPIO debounce cadence.
 {B2LInput s;s.add(0x60,{Event{}});B2LInput::poll(&s,&timer);tick+=75000;
  s.add(0x60,{Event{}});B2LInput::poll(&s,&timer);assert(s.maxPollGapUS>=75000&&s.maxPollWorkUS&&timer.ms==16);}
 // Display off: no touch reads, the keys every 100 ms, one release so no finger stays down;
 // back on, reads and the 20 ms cadence return.
 {B2LInput s;delivered.clear();display_off=1;B2LInput::poll(&s,&timer);
  assert(s.next==0&&timer.ms==100&&delivered.size()==1&&std::get<1>(delivered[0])==0&&s.touchResting);
  B2LInput::poll(&s,&timer);assert(s.next==0&&delivered.size()==1&&timer.ms==100);
  display_off=0;s.add(0x60,{Event{}});B2LInput::poll(&s,&timer);assert(s.next==1&&timer.ms==16&&!s.touchResting);}
 // A moving finger: 8 ms, and the CPUs told at each event; 16 ms a second after the last one.
 {B2LInput s;unsigned before=boosts;s.add(0x60,{event(1,10,20,0)});B2LInput::poll(&s,&timer);assert(timer.ms==8&&boosts==before+1);
  s.add(0x60,{event(3,10,20,0)});B2LInput::poll(&s,&timer);assert(timer.ms==8&&boosts==before+2);
  tick+=1100000;s.add(0x60,{Event{}});B2LInput::poll(&s,&timer);assert(timer.ms==16&&boosts==before+2);}
 // The interrupt line is believed after 16 events read with it low: then no read while it is high,
 // but one every quarter of a second; a line that never goes low is never believed.
 {B2LInput s;s.pin(false);
  for(unsigned i=0;i<16;i++){s.add(0x60,{event(2,10+i,20,0)});B2LInput::poll(&s,&timer);}
  assert(b2l_touch_line_believed(&s.line));s.pin(true);const size_t reads=s.next;
  for(unsigned i=0;i<10;i++)B2LInput::poll(&s,&timer);
  assert(s.next==reads&&s.line.skipped==10);
  s.pin(false);s.add(0x60,{event(3,10,20,0)});B2LInput::poll(&s,&timer);assert(s.next==reads+1&&!s.pointer.Active);
  s.pin(true);tick+=300000;s.add(0x60,{Event{}});B2LInput::poll(&s,&timer);assert(s.next==reads+2);
  B2LInput t;for(unsigned i=0;i<40;i++){t.add(0x60,{event(2,10+i,20,0)});B2LInput::poll(&t,&timer);}
  assert(!b2l_touch_line_believed(&t.line)&&!t.line.skipped);}
 // The timing registers: 52 kHz as found, 400 kHz as set, the other fields kept.
 {const uint32_t found[3]={0x0180ff00,0x030003f8,0x00ff0000};uint32_t fast[3];b2l_touch_fast_timing(found,fast);
  assert(fast[0]==0x01f0ff00&&fast[1]==0x030003e0&&fast[2]==0x00210000);}
}
'''
with tempfile.TemporaryDirectory(prefix='b2l-input-poll-') as td:
 p=Path(td);(p/'test.cpp').write_text(pre+body+post)
 subprocess.run(shlex.split(os.environ.get('CC','clang'))+['-std=c11','-Wall','-Wextra','-Werror','-fsanitize=address,undefined','-I',str(arm),'-c',str(arm/'B2LSecTsParser.c'),'-o',str(p/'parser.o')],check=True)
 subprocess.run(shlex.split(os.environ.get('CXX','clang++'))+['-std=c++17','-Wall','-Wextra','-Werror','-fsanitize=address,undefined','-I',str(arm),str(p/'test.cpp'),str(p/'parser.o'),'-o',str(p/'test')],check=True)
 subprocess.run([str(p/'test')],check=True)
print('actual poll + real parser: FIFO ordering, 32-record bound, 63 backlog, partial failure, cutoff, timing, display-off, finger cadence, interrupt line, 400 kHz PASS')

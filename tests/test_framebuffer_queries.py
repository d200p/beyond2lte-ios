#!/usr/bin/env python3
"""Execute framebuffer ABI dispatch cases under ASan/UBSan; no hardware claim."""
from pathlib import Path
import subprocess, tempfile
root=Path(__file__).resolve().parents[1]
s=(root/'xnu-overlay/iokit/Kernel/arm/B2LFramebuffer.cpp').read_text()
enums=s[s.index('enum {'):s.index('};',s.index('enum {'))+2]
cases=s[s.index('\tcase kB2LFBFrameInfoDescriptor: {'):s.index('\tcase kB2LFBGetLayerDefaultSurface:',s.index('\tcase kB2LFBFrameInfoDescriptor: {'))]
tail=s[s.index('    if(outCount &&'):s.index('\t/* Round 171: once each, the ones from 64')]
code=r'''#include <cassert>
#include <cstdint>
#include <cstring>
#define bzero(p,n) memset((p),0,(n))
#include <cstddef>
#include <initializer_list>
using IOReturn=int;
enum { kIOReturnSuccess=0,kIOReturnBadArgument=1,kIOReturnUnsupported=2,kIOReturnNoSpace=3 };
struct Args {
 uint32_t scalarInputCount,scalarOutputCount;
 const uint64_t *scalarInput;uint64_t *scalarOutput;
 size_t structureInputSize,structureOutputSize;
 const void *structureInput;void *structureOutput;
 void *structureInputDescriptor,*structureOutputDescriptor;
};
''' + enums + r'''
#include "b2l_told.h"
#include "b2l_colours.h"
#define B2L_FB_NOTIFY_FRAME_INFO 3
static size_t strlcpy_(char *to,const char *from,size_t n){size_t l=strlen(from);if(n){size_t c=l<n-1?l:n-1;memcpy(to,from,c);to[c]=0;}return l;}
#define strlcpy strlcpy_
static int locked;static void IOLockLock(int*){assert(!locked);locked=1;}static void IOLockUnlock(int*){assert(locked);locked=0;}
static struct Display {bool tells;int lock,*fLock=&lock;unsigned listened;bool toldAsk(){assert(!locked);return tells;}void toldListen(){assert(locked);listened++;}
 int64_t given[9];int swaps,sets;IOReturn coloursSet(bool swap,const int64_t m[9]){memcpy(given,m,sizeof(given));swap?swaps++:sets++;return 0;}
 uint64_t part[2];int parts;IOReturn coloursPart(bool need,uint64_t p){part[need]=p;parts++;return p>65536?kIOReturnUnsupported:0;}} display,*fFB=&display;
static uint32_t fToldMask;
static IOReturn call(unsigned selector,Args *args) {
 if (args == NULL) return kIOReturnBadArgument;
 IOReturn ret=kIOReturnSuccess;uint64_t out[2]={0,0};uint32_t outCount=0;
 switch(selector) {
''' + cases + r'''
 default:ret=kIOReturnUnsupported;break;
 }
''' + tail + r'''
 return ret;
}
int main() {
 uint64_t in=0,out[3]={9,9,9};uint8_t buf[66];memset(buf,0xa5,sizeof(buf));
 Args a{1,2,&in,out,0,64,nullptr,buf+1,nullptr,nullptr};
 assert(call(74,&a)==0&&out[0]==0&&out[1]==0&&out[2]==9&&a.structureOutputSize==64);
 assert(buf[0]==0xa5&&buf[65]==0xa5);for(unsigned i=1;i<65;++i)assert(buf[i]==0);
 // Invalid ABI requests must not touch any caller output or length.
 for(unsigned i=0;i<12;++i) {
  Args b{1,2,&in,out,0,64,nullptr,buf+1,nullptr,nullptr};in=0;out[0]=out[1]=9;
  memset(buf,0xa5,sizeof(buf));
  if(i==0)b.scalarInputCount=0;if(i==1)b.scalarInput=nullptr;
  if(i==2)b.structureInputSize=1;if(i==3)b.structureInputDescriptor=(void*)1;
  if(i==4)in=1;if(i==5)b.structureOutputDescriptor=(void*)1;
  if(i==6)b.scalarOutputCount=1;if(i==7)b.scalarOutput=nullptr;
  if(i==8)b.structureOutputSize=63;if(i==9)b.structureOutput=nullptr;
  if(i==10)b.structureOutputSize=65;if(i==11)b.scalarOutputCount=3;
  size_t before=b.structureOutputSize;assert(call(74,&b)!=0);
  assert(out[0]==9&&out[1]==9&&b.structureOutputSize==before);
  for(uint8_t v:buf)assert(v==0xa5);
 }
 /* round 166: the names of what is told of a picture, one a call, as _InfoKeyInitialize asks for them: the count from the first,
  * and none past it; then the mask of those wanted */
 Args mask{};uint64_t want[2]={3,3};mask.scalarInputCount=2;mask.scalarInput=want;
 display.tells=true;
 for(in=0;in<4;++in) {
  memset(buf,0xa5,sizeof(buf));out[0]=out[1]=out[2]=9;Args b{1,2,&in,out,0,64,nullptr,buf+1,nullptr,nullptr};
  if(in>=B2L_TOLD_NAMES){assert(call(74,&b)==kIOReturnBadArgument&&out[0]==9&&buf[1]==0xa5);continue;}
  assert(call(74,&b)==0&&out[0]==B2L_TOLD_NAMES&&out[1]==0&&out[2]==9&&buf[0]==0xa5&&buf[65]==0xa5);
  assert(!strcmp((char*)buf+1,in==0?"Presentation_time":"Requested_presentation"));
  for(size_t i=1+strlen((char*)buf+1);i<65;++i)assert(buf[i]==0);
 }
 display.tells=false;in=0;
 assert(call(73,&mask)==0&&fToldMask==3&&display.listened==1);want[1]=0;assert(call(73,&mask)==0&&fToldMask==0);
 want[1]=4;assert(call(73,&mask)==kIOReturnBadArgument);want[1]=1;want[0]=5;assert(call(73,&mask)==kIOReturnBadArgument);
 want[0]=3;mask.scalarInputCount=1;assert(call(73,&mask)==kIOReturnBadArgument&&fToldMask==0&&!locked);
 uint32_t neutral=0x3f800000;Args contrast{};contrast.structureInput=&neutral;contrast.structureInputSize=4;
 assert(call(84,&contrast)==0);
 for(uint32_t v:{0U,0x3f000000U,0x7fc00000U,0x7f800000U}) {neutral=v;assert(call(84,&contrast)==kIOReturnUnsupported);}
 neutral=0x3f800000;contrast.structureInputSize=3;assert(call(84,&contrast)==kIOReturnBadArgument);
 contrast.structureInputSize=4;contrast.structureInputDescriptor=(void*)1;assert(call(84,&contrast)==kIOReturnBadArgument);
 /* round 171: the two colour matrices, 72 bytes for the whole display and 136 with a picture */
 int64_t m[9]={1,2,3,4,5,6,7,8,9};uint64_t where=9;Args colour{};colour.scalarInputCount=1;colour.scalarInput=&where;colour.structureInput=m;colour.structureInputSize=72;
 assert(call(55,&colour)==0&&display.sets==1&&!memcmp(display.given,m,72));where=8;assert(call(55,&colour)==kIOReturnUnsupported&&display.sets==1);where=9;
 colour.structureInputSize=71;assert(call(55,&colour)==kIOReturnBadArgument);colour.structureInputSize=72;colour.scalarInputCount=0;assert(call(55,&colour)==kIOReturnBadArgument);
 uint8_t record[136]={0};memcpy(record+0x20,m,72);record[0x80]=2;Args with{};with.structureInput=record;with.structureInputSize=136;
 assert(call(69,&with)==0&&display.swaps==1&&!memcmp(display.given,m,72));with.structureInputSize=135;assert(call(69,&with)==kIOReturnBadArgument);
 with.structureInputSize=136;with.scalarInputCount=1;with.scalarInput=&where;assert(call(69,&with)==kIOReturnBadArgument&&display.swaps==1&&display.sets==1);
 /* round 179: how much of the light is shown: method 50 for the whole display, method 68's third setting for "Reduce White Point" */
 uint64_t part[2]={65536,0};Args light{};light.scalarInputCount=2;light.scalarInput=part;assert(call(50,&light)==0&&display.parts==1&&display.part[0]==65536);
 part[0]=70000;assert(call(50,&light)==kIOReturnUnsupported&&display.parts==2);part[0]=40000;part[1]=1;assert(call(50,&light)==kIOReturnUnsupported&&display.parts==2);
 light.scalarInputCount=1;assert(call(50,&light)==kIOReturnBadArgument);light.scalarInputCount=2;light.structureInputSize=8;assert(call(50,&light)==kIOReturnBadArgument&&display.parts==2);
 uint64_t which=3,number=34406;Args setting{};setting.scalarInputCount=1;setting.scalarInput=&which;setting.structureInput=&number;setting.structureInputSize=8;
 assert(call(68,&setting)==0&&display.parts==3&&display.part[1]==34406&&display.part[0]==70000);
 for(uint64_t w:{0u,1u,2u,4u,6u,8u}){which=w;assert(call(68,&setting)==kIOReturnUnsupported);}which=3;
 setting.structureInputSize=4;assert(call(68,&setting)==kIOReturnBadArgument);setting.structureInputSize=16;assert(call(68,&setting)==kIOReturnBadArgument);
 setting.structureInputSize=8;setting.structureInput=nullptr;assert(call(68,&setting)==kIOReturnBadArgument&&display.parts==3);
 Args select{};in=0;select.scalarInputCount=1;select.scalarInput=&in;
 assert(call(88,&select)==0);in=1;assert(call(88,&select)==kIOReturnUnsupported);
 in=0;select.scalarOutputCount=1;assert(call(88,&select)==kIOReturnBadArgument);
 select.scalarOutputCount=0;select.scalarInput=nullptr;assert(call(88,&select)==kIOReturnBadArgument);
 assert(call(74,nullptr)==kIOReturnBadArgument);
 Args unknown{};assert(call(68,&unknown)==kIOReturnUnsupported&&call(79,&unknown)==kIOReturnUnsupported);
}
'''
with tempfile.TemporaryDirectory(prefix='b2l-fb-query-') as tmp:
 tmp=Path(tmp);src=tmp/'check.cpp';src.write_text(code);binary=tmp/'check'
 subprocess.run(['clang++','-I',str(root/'xnu-overlay/iokit/Kernel/arm'),'-std=c++17','-g','-O1','-fsanitize=address,undefined','-fno-omit-frame-pointer',str(src),'-o',str(binary)],check=True)
 subprocess.run([str(binary)],check=True)
print('PASS: actual framebuffer descriptor, identity contrast and main display ABI dispatch (ASan/UBSan)')

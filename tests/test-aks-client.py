#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Compile complete production C++ class implementation with a kernel API mock."""
from pathlib import Path
import tempfile,subprocess
r=Path(__file__).resolve().parents[1];arm=r/'xnu-overlay/iokit/Kernel/arm'
pre=r'''
#include <cassert>
#include <cstdint>
#include <cstring>
#include <climits>
#include <cstdio>
#include <cstdlib>
void*operator new(size_t n){return calloc(1,n);}
void operator delete(void*p)noexcept{free(p);}
void operator delete(void*p,size_t)noexcept{free(p);}
#define B2L_AKS_HOST_TEST 1
#define APPLE_KEXT_OVERRIDE override
#define OSDeclareDefaultStructors(T)
#define OSDefineMetaClassAndStructors(T,B)
#define OSDynamicCast(T,p) dynamic_cast<T*>(p)
#ifndef __unused
#define __unused __attribute__((unused))
#endif
#define os_atomic_load(p,order) (*(p))
#define os_atomic_cmpxchgv(p,o,n,out,order) ((*(p)==(o))?(*(p)=(n),true):(*(out)=*(p),false))
enum {kIODirectionIn=1,kIODirectionOut=2};
using IOReturn=int;using IOByteCount=size_t;using UInt32=uint32_t;using task_t=void*;
enum {kIOReturnSuccess=0,kIOReturnUnsupported=1,kIOReturnBadArgument=2,kIOReturnNotOpen=3,kIOReturnNotFound=4,kIOReturnNoSpace=5,kIOReturnError=6,kIOReturnNotPermitted=7,kIOReturnNoMemory=8,kIOReturnIOError=9};
#define NSEC_PER_SEC 1000000000ull
#define NSEC_PER_MSEC 1000000ull
#define PAGE_SIZE 16384u
using vm_offset_t=uintptr_t;using user_addr_t=uint64_t;using u_int=unsigned;struct ucred;
static uint64_t clock_ns=1;static uint32_t chip_block[4]={0xe9820000,0x1234,0x5678,0};static bool chip_there=true,fenced=false;
static const char*boot_argument="";static int boot_value=0;
static uint64_t mach_continuous_time(){return clock_ns;}static uint64_t mach_absolute_time(){return clock_ns;}
static void absolutetime_to_nanoseconds(uint64_t t,uint64_t*ns){*ns=t;}
static void read_random(void*p,u_int n){static uint8_t x=1;for(u_int i=0;i<n;i++)((uint8_t*)p)[i]=(uint8_t)(x=(uint8_t)(x*5+1)),x=(uint8_t)(x^(i>>3));}
static vm_offset_t ml_io_map(vm_offset_t,size_t){return chip_there?(vm_offset_t)chip_block:0;}
static int copyin(user_addr_t from,void*to,size_t n){if(from<4096)return 14;memcpy(to,(const void*)(uintptr_t)from,n);return 0;}
static ucred*kauth_cred_get(){return nullptr;}static uint8_t b2l_amfi_cred_fence(ucred*){return fenced;}
#undef memset_s
#define memset_s(p,n,v,m) memset(p,v,m)
static bool PE_parse_boot_argn(const char*name,void*v,size_t){if(strcmp(name,boot_argument))return false;*(int*)v=boot_value;return true;}
static uint8_t file[2][4096];static bool file_there=false;
static int b2l_code_file(unsigned place,uint8_t*bytes,bool write){if(!write&&!file_there)return 2;file_there=true;
 memcpy(write?file[place]:bytes,write?bytes:file[place],4096);return 0;}
/* the data volume's side (round 179): its key is asked for when it is told that the phone is open */
#ifndef EPERM
#define EPERM 1
#endif
#ifndef EINVAL
#define EINVAL 22
#endif
#ifndef ENOTSUP
#define ENOTSUP 45
#endif
#ifndef ESTALE
#define ESTALE 70
#endif
extern "C" int b2l_code_vault(bool wrap,uint8_t key[32],uint8_t item[52]);
extern "C" bool b2l_code_there(void);
extern "C" bool apfs_rw_early;bool apfs_rw_early=false;
static unsigned vault_told=0;static int vault_opens=-1;static uint8_t vault_item[52],vault_key[32];static unsigned first_then=0;
extern "C" void apfs_rw_vault_unlock(void);
static unsigned out_there=0;
static void*IOMallocData(size_t n){out_there++;return malloc(n);}
static void*IOMallocZeroData(size_t n){out_there++;return calloc(1,n);}
static void IOFreeData(void*p,size_t){out_there--;free(p);}
#define os_atomic_inc(p,order) (++*(p))
#define OSTypeAlloc(T) (new T)
using thread_t=void*;using wait_result_t=int;enum{KERN_SUCCESS=0};
#define os_atomic_store(p,v,order) (*(p)=(v))
static bool no_thread=false;static void(*later)(void*,wait_result_t)=nullptr;
static int kernel_thread_start(void(*f)(void*,wait_result_t),void*,thread_t*t){if(no_thread)return 5;later=f;*t=nullptr;return 0;}
static void thread_deallocate(thread_t){}static thread_t current_thread(){return nullptr;}static void thread_terminate(thread_t){}
static bool compat=true,enforcement=false,baseInit=true,allocFailure=false;
static unsigned held=0,allocated=0,freed=0;
bool b2l_arm64e_compat_enabled(){return compat;}
bool cs_process_global_enforcement(){return enforcement;}
static unsigned logged=0;void IOLog(const char*,...){logged++;}
struct IOLock{};
IOLock*IOLockAlloc(){if(allocFailure)return nullptr;allocated++;return new IOLock;}
void IOLockFree(IOLock*p){freed++;delete p;}
void IOLockLock(IOLock*p){assert(p);held++;}
void IOLockUnlock(IOLock*){assert(held);held--;}
struct Descriptor{ int prepare(int){return 0;} int complete(int){return 0;}uint8_t data[4096]={};size_t length=0;size_t getLength(){return length;}
 size_t readBytes(size_t,void*p,size_t n){memcpy(p,data,n);return n;}
 size_t writeBytes(size_t,const void*p,size_t n){memcpy(data,p,n);return n;}};
struct IOExternalMethodArguments{
 uint32_t asyncWakePort=0,asyncReferenceCount=0;void*structureVariableOutputData=nullptr;
 const uint64_t*scalarInput=nullptr;uint32_t scalarInputCount=0;
 uint64_t*scalarOutput=nullptr;uint32_t scalarOutputCount=0;
 const void*structureInput=nullptr;uint32_t structureInputSize=0;
 void*structureOutput=nullptr;uint32_t structureOutputSize=0;
 Descriptor*structureInputDescriptor=nullptr,*structureOutputDescriptor=nullptr;
 uint32_t structureOutputDescriptorSize=0;
};
struct OSObject{virtual ~OSObject()=default;void release(){released++;}static inline unsigned released=0;};struct OSDictionary:OSObject{};struct IOExternalMethodDispatch{};
static const char*kIOUserClientClassKey="IOUserClientClass";
class IOService:public OSObject{public:
 virtual bool start(IOService*){return true;}virtual void stop(IOService*){}
 void setName(const char*){}bool setProperty(const char*,const char*){return true;}
 bool setProperty(const char*,bool){return true;}void registerService(){registered++;}bool init(){return true;}bool attach(IOService*){return true;}
 int messageClients(unsigned what){(what==0xe3ffd00f?told_first:told)++;return 0;}
 static inline unsigned registered=0,told=0,told_first=0;
};
extern "C" void apfs_rw_vault_unlock(void){vault_told++;apfs_rw_early=false;first_then=IOService::told_first;memset(vault_key,0,32);vault_opens=b2l_code_vault(false,vault_key,vault_item);}
class IOUserClient:public IOService{public:
 virtual bool initWithTask(task_t,void*,UInt32,OSDictionary*){return baseInit;}
 virtual void free(){}virtual IOReturn clientClose(){return 0;}
 virtual IOReturn externalMethod(uint32_t,IOExternalMethodArguments*,IOExternalMethodDispatch*,OSObject*,void*){return 0;}
 void terminate(){}
};
'''
post=r'''
int main(){
 AppleKeyStore service;IOService provider;
 compat=false;assert(!service.start(&provider));compat=true;enforcement=true;assert(!service.start(&provider));enforcement=false;assert(service.start(&provider));
 assert(IOService::registered==2&&allocated==3);allocated=0;     /* the key store and the contexts; their three locks */
 AppleKeyStoreUserClient bad;
 assert(!bad.initWithTask(nullptr,nullptr,1,nullptr));bad.free();assert(!allocated);
 compat=false;assert(!bad.initWithTask(nullptr,nullptr,0,nullptr));bad.free();compat=true;
 enforcement=true;assert(!bad.initWithTask(nullptr,nullptr,0,nullptr));bad.free();enforcement=false;
 baseInit=false;assert(!bad.initWithTask(nullptr,nullptr,0,nullptr));bad.free();baseInit=true;
 allocFailure=true;assert(!bad.initWithTask(nullptr,nullptr,0,nullptr));bad.free();allocFailure=false;
 AppleKeyStoreUserClient uc;assert(uc.initWithTask(nullptr,nullptr,0,nullptr));
 assert(!uc.start(&provider));assert(uc.start(&service));
 IOExternalMethodArguments a;assert(uc.externalMethod(0,&a,nullptr,nullptr,nullptr)==0);
 uint64_t out=0xbad;a.scalarOutput=&out;a.scalarOutputCount=1;
 assert(uc.externalMethod(14,&a,nullptr,nullptr,nullptr)==0&&out==0);
 enforcement=true;a.scalarOutputCount=1;a.structureOutputSize=1;a.structureOutputDescriptorSize=1;
 assert(uc.externalMethod(14,&a,nullptr,nullptr,nullptr)==kIOReturnNotOpen&&!a.scalarOutputCount&&!a.structureOutputSize&&!a.structureOutputDescriptorSize);
 enforcement=false;assert(uc.clientClose()==0);a={};assert(uc.externalMethod(0,&a,nullptr,nullptr,nullptr)==kIOReturnNotOpen);
 uc.free();assert(allocated==1&&freed==1&&!held);allocated=freed=0;
 /* the whole of it: a code through the door, on a file, with the chip's number, and what is told to whom listens */
 b2l_code_before_init();assert(!file_there);
 assert(vault_told==1&&!apfs_rw_early&&vault_opens==EINVAL&&!b2l_code_there());uint8_t number[32];for(int i=0;i<32;i++)number[i]=(uint8_t)(i*7+1);
 assert(b2l_code_vault(true,number,vault_item)==EPERM);           /* no record yet: nothing to wrap it with */
 AppleKeyStoreUserClient door;assert(door.initWithTask(nullptr,nullptr,0,nullptr)&&door.start(&service));
 a={};assert(door.externalMethod(0,&a,nullptr,nullptr,nullptr)==0);
 const char code[]="13579",other[]="1357";uint64_t in[12]={0,4,0,0,0,(uint64_t)(uintptr_t)code,5};
 auto call=[&](uint32_t sel,uint32_t n,uint32_t outs){a={};a.scalarInput=in;a.scalarInputCount=n;a.scalarOutput=&out;a.scalarOutputCount=outs;return door.externalMethod(sel,&a,nullptr,nullptr,nullptr);};
 fenced=true;assert(call(15,12,1)==kIOReturnNotPermitted);fenced=false;
 assert(call(15,12,1)==0&&a.scalarOutputCount==1&&out>1&&!file_there);
 in[0]=out;assert(call(5,5,0)==0&&file_there&&IOService::told==1);in[0]=0;
 assert(call(7,1,1)==0&&out==4&&!b2l_aks_code_locked());
 assert(b2l_code_there()&&b2l_code_vault(true,number,vault_item)==0&&b2l_code_vault(false,vault_key,vault_item)==0&&!memcmp(vault_key,number,32));
 assert(call(32,1,0)==0&&IOService::told==2&&b2l_aks_code_locked());assert(call(7,1,1)==0&&out==5);
 b2l_code_before_init();assert(call(7,1,1)==0&&out==1);        /* a new start */
 assert(vault_told==1&&apfs_rw_early&&b2l_code_vault(false,vault_key,vault_item)==EPERM);      /* shut, and who asks is noted */
 in[1]=(uint64_t)(uintptr_t)other;in[2]=4;in[3]=0;
 for(int i=0;i<5;i++)assert(call(9,4,0)==kIOReturnNotPermitted);
 assert(call(9,4,0)==(IOReturn)0xe007c008);clock_ns+=60*NSEC_PER_SEC;
 in[1]=(uint64_t)(uintptr_t)code;in[2]=5;
 assert(call(9,4,0)==0&&IOService::told_first==1);
 assert(vault_told==2&&!apfs_rw_early&&first_then==0&&vault_opens==0&&!memcmp(vault_key,number,32));      /* open, before anybody is told */
 assert(call(7,1,1)==0&&out==4&&!held&&!out_there);
 /* over the cable: on a thread of its own, one at a time */
 assert(!b2l_code_asked_for()&&call(32,1,0)==0&&b2l_code_asked_for());
 assert(!b2l_code_by_cable("",0)&&b2l_code_by_cable("1357",4)&&b2l_code_cable_answer()==-1&&!b2l_code_by_cable("13579",5));
 later(nullptr,0);assert(b2l_code_cable_answer()==1&&b2l_code_asked_for());
 no_thread=true;assert(b2l_code_by_cable("13579",5)&&b2l_code_cable_answer()==3&&b2l_code_asked_for());no_thread=false;
 assert(b2l_code_by_cable("13579",5));later(nullptr,0);assert(b2l_code_cable_answer()==0&&!b2l_code_asked_for());
 boot_argument="b2l_code_forget";boot_value=1;b2l_code_before_init();boot_argument="";
 assert(call(7,1,1)==0&&out==4);assert(call(32,1,0)==kIOReturnUnsupported);
 assert(vault_told==3&&!b2l_code_there()&&vault_opens==ESTALE);            /* the code forgotten: only the number on paper is left */
 /* the contexts' door */
 AppleCredentialManager contexts;AppleCredentialManagerUserClient one;
 assert(!one.initWithTask(nullptr,nullptr,1,nullptr)&&one.initWithTask(nullptr,nullptr,0,nullptr));
 assert(!one.start(&service)&&one.start(&contexts));
 uint8_t cmd[24]={'D','R','C','S',0x24,0,0,2},ans[64];
 a={};a.structureInput=cmd;a.structureInputSize=8;a.structureOutput=ans;a.structureOutputSize=sizeof ans;
 assert(one.externalMethod(0,&a,nullptr,nullptr,nullptr)==0&&a.structureOutputSize==21&&out_there==1);
 memcpy(cmd+8,ans,16);cmd[4]=0x13;Descriptor wire;wire.length=24;memcpy(wire.data,cmd,24);
 a={};a.structureInputDescriptor=&wire;a.structureInput=ans;assert(one.externalMethod(0,&a,nullptr,nullptr,nullptr)==0);
 cmd[4]=0x77;const unsigned before=logged;
 for(int i=0;i<100;i++){a={};a.structureInput=cmd;a.structureInputSize=24;assert(one.externalMethod(0,&a,nullptr,nullptr,nullptr)==-14);}
 assert(logged==before+24);
 a={};a.structureInput=cmd;a.structureInputSize=7;assert(one.externalMethod(0,&a,nullptr,nullptr,nullptr)==-3);
 a={};a.scalarOutput=&out;a.scalarOutputCount=1;out=9;assert(one.externalMethod(2,&a,nullptr,nullptr,nullptr)==0&&out==0);
 one.clientClose();one.free();cmd[4]=0x13;
 AppleCredentialManagerUserClient two;assert(two.initWithTask(nullptr,nullptr,0,nullptr));
 a={};a.structureInput=cmd;a.structureInputSize=24;assert(two.externalMethod(0,&a,nullptr,nullptr,nullptr)==-8);     /* gone with its last */
 door.free();
 /* left out */
 boot_argument="b2l_acm";boot_value=0;const unsigned were=IOService::registered;AppleKeyStore again;assert(again.start(&provider)&&IOService::registered==were+1);
 boot_argument="b2l_code";assert(again.start(&provider)&&IOService::registered==were+2);
 puts("complete actual IOService/client gate, type, failure, lifecycle: PASS");
}
'''
with tempfile.TemporaryDirectory() as td:
 t=Path(td);(t/'test.cpp').write_text(pre+'\n#include "'+str(arm/'B2LKeyStore.cpp')+'"\n'+post)
 subprocess.run(['clang','-std=c11','-Wall','-Wextra','-Werror','-Wno-unused-function','-DB2L_CODE_KIB=64','-DB2L_CODE_PASSES=1','-fsanitize=address,undefined','-I'+str(arm),'-c',str(arm/'b2l_aks_core.c'),'-o',str(t/'core.o')],check=True)
 subprocess.run(['clang++','-std=c++17','-Wall','-Wextra','-Werror','-fsanitize=address,undefined','-I'+str(arm),str(t/'test.cpp'),str(t/'core.o'),'-o',str(t/'test')],check=True)
 subprocess.run([str(t/'test')],check=True)

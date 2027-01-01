/* SPDX-License-Identifier: BSD-2-Clause
 * Bounded IOUserClient adapter for the B2L volatile no-passcode development ABI.
 * Round 115: the keychain's key wrap (selectors 10, 11) is answered with a
 * reversible stand-in that protects nothing, so that iOS keeps Wi-Fi passwords
 * (b2l_aks_core.c); boot argument b2l_aks_wrap=0 refuses it as before.
 * Round 177: the owner may set an unlock code in Settings (docs/passcode.md). What it is made of is b2l_code.h, how iOS
 * asks for it b2l_code_aks.h; here are the disk, the clock, the locks and the chip for them, and AppleCredentialManager,
 * which Settings hands the code over with. Until one is set nothing is written and what was answered is answered as before.
 * Boot arguments: b2l_code=0 leaves all of it out, b2l_code_forget=1 is the way out for who is locked out, b2l_code_chip=0
 * sets a code that is not bound to the chip, b2l_acm=0 leaves AppleCredentialManager out (then Settings cannot set one).
 */
#ifndef B2L_AKS_HOST_TEST
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <arm64/b2l_arm64e_compat.h>
#include <sys/codesign.h>
#include <sys/errno.h>
#include <os/atomic_private.h>
#include <pexpert/pexpert.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <mach/mach_time.h>
#include <sys/kauth.h>
#include <sys/random.h>
#include <libkern/copyio.h>
extern "C" vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern "C" uint8_t b2l_amfi_cred_fence(struct ucred *);         /* bsd/kern/b2l_amfi.c: 0, one of iOS's own */
extern "C" void b2l_code_before_init(void);
extern "C" int b2l_code_file(unsigned place, uint8_t *bytes, bool write);       /* bsd/kern/b2l_code_file.h */
extern "C" void apfs_rw_vault_unlock(void);     /* bsd/miscfs/apfs/apfs_rw.c, docs/vault.md: the files sealed under the code */
extern "C" bool apfs_rw_early;
#endif
#include "B2LMemoryIO.h"
extern "C" {
#include "b2l_aks_core.h"
}
static bool b2l_aks_enabled(void)
{return b2l_arm64e_compat_enabled()&&!cs_process_global_enforcement();}
/* Globally saturating, concurrency-safe diagnostic budget; never log payloads. */
static void b2l_aks_log(uint32_t selector,IOReturn result)
{
    /* Round 115: refusals have a budget of their own, so the selectors still
     * missing show up after the first 24 answers too. Round 136: only the
     * refusals are said. */
    static uint32_t counts[2];
    const unsigned refused=result!=kIOReturnSuccess;
    uint32_t *count=&counts[refused];
    uint32_t n=os_atomic_load(count,relaxed);
    while(n<(refused?64u:0u)){
        if(os_atomic_cmpxchgv(count,n,n+1,&n,relaxed)){
            IOLog("B2L AKS: selector=%u result=0x%x\n",selector,(unsigned)result);break;
        }
    }
}
static bool b2l_aks_wrap_enabled(void)
{
    int on=1;PE_parse_boot_argn("b2l_aks_wrap",&on,sizeof(on));return on!=0;
}
class AppleKeyStore : public IOService {
    OSDeclareDefaultStructors(AppleKeyStore);
public:
    bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
};
OSDefineMetaClassAndStructors(AppleKeyStore,IOService);

/* ---- what the unlock code needs of the kernel ---- */

static AppleKeyStore *code_service;             /* whose clients are told */
static IOLock *code_short, *code_long, *acm_lock;

static int code_read(void *,unsigned place,uint8_t *bytes){return b2l_code_file(place,bytes,false);}
static int code_write(void *,unsigned place,const uint8_t *bytes){return b2l_code_file(place,const_cast<uint8_t *>(bytes),true);}
static uint64_t code_seconds(void *)
{
    uint64_t ns=0;absolutetime_to_nanoseconds(mach_continuous_time(),&ns);return ns/NSEC_PER_SEC;
}
static void code_random(void *,void *bytes,size_t n){read_random(bytes,(u_int)n);}
/* The chip's own number, in its CHIPID block (a public fact of the Exynos 98xx: the product's number at 0, this one at 4 and
 * 8). Never logged, never shown. */
static bool code_chip(void *,uint8_t id[16])
{
    static volatile uint32_t *block;
    int on=1;PE_parse_boot_argn("b2l_code_chip",&on,sizeof(on));
    if(on==0)return false;
    if(!block)block=reinterpret_cast<volatile uint32_t *>(ml_io_map(0x10000000,PAGE_SIZE));
    if(!block)return false;
    const uint32_t part[4]={block[0],block[1],block[2],0};
    if((part[0]>>12)!=0xe9820||(part[1]==0&&part[2]==0)||(part[1]==0xffffffffu&&part[2]==0xffffffffu))return false;
    memcpy(id,part,sizeof(part));
    return true;
}
/* 32 MB for the time of one code: only data, and gone again. How long the first took is said. */
static uint64_t code_since;
static void *code_take(void *,size_t n){code_since=mach_absolute_time();return IOMallocData(n);}
static void code_give(void *,void *p,size_t n)
{
    static bool said;
    uint64_t ns;
    IOFreeData(p,n);
    if(said)return;
    said=true;
    absolutetime_to_nanoseconds(mach_absolute_time()-code_since,&ns);
    IOLog("B2L CODE: a code takes %u ms to look at, with %u KiB\n",(unsigned)(ns/NSEC_PER_MSEC),(unsigned)(n/1024));
}
static void acm_give(void *,void *p,size_t n){IOFreeData(p,n);}
static void *acm_take(void *,size_t n){return IOMallocZeroData(n);}
static void code_in(void *){IOLockLock(code_short);}
static void code_out(void *){IOLockUnlock(code_short);}
static void code_turn(void *){IOLockLock(code_long);}
static void code_turn_over(void *){IOLockUnlock(code_long);}
static void acm_in(void *){IOLockLock(acm_lock);}
static void acm_out(void *){IOLockUnlock(acm_lock);}
/* what keybagd and SpringBoard listen for: the state is another one; the first unlock since the start */
static void code_tell(void *,bool first)
{
    if(first)apfs_rw_vault_unlock();    /* (before anybody who then reads those files hears of it) */
    if(code_service)code_service->messageClients(first?0xe3ffd00fu:0xe3ffd00du);
}
static void code_say(void *,const char *what,uint32_t a,uint32_t b)
{IOLog("B2L CODE: %s: %u, %u\n",what,a,b);}
static const struct b2l_code_board code_board={
    nullptr,code_read,code_write,code_seconds,code_random,code_chip,code_take,code_give,
    code_in,code_out,code_turn,code_turn_over,code_tell,code_say
};
static const struct b2l_acm_board acm_board={nullptr,code_random,code_seconds,acm_take,acm_give,acm_in,acm_out};

static bool b2l_code_wanted(void)
{
    int on=1;PE_parse_boot_argn("b2l_code",&on,sizeof(on));return on!=0;
}
/* Before launchd, once /private/var is there (bsd/kern/b2l_persona_seed.c): is there a code? */
extern "C" void b2l_code_before_init(void)
{
    int forget=0;
    if(!b2l_aks_enabled())return;
    if(!b2l_code_wanted()||!code_short||!code_long){
        IOLog("B2L CODE: left out (%s): none is asked for, and none can be set\n",b2l_code_wanted()?"no locks":"b2l_code=0");
        return;
    }
    PE_parse_boot_argn("b2l_code_forget",&forget,sizeof(forget));
    b2l_aks_code_start(&code_board,forget==1);
    /* Round 179: with no code to ask for, sealed files are opened now; with one, who wants a protected file before it is entered is noted */
    if(b2l_aks_code_locked())apfs_rw_early=true;
    else apfs_rw_vault_unlock();
}
/* For apfs_rw.c (b2l_vault.h says what it answers) */
extern "C" bool b2l_code_there(void);
extern "C" int b2l_code_vault(bool wrap,uint8_t key[32],uint8_t item[52]);
extern "C" bool b2l_code_there(void){return b2l_aks_code_set();}
extern "C" int b2l_code_vault(bool wrap,uint8_t key[32],uint8_t item[52])
{
    switch(b2l_aks_code_vault(wrap,key,item)){
    case B2L_AKS_SUCCESS:return 0;
    case B2L_AKS_NOT_PERMITTED:return EPERM;
    case B2L_AKS_LOST:return ESTALE;
    case B2L_AKS_UNSUPPORTED:return ENOTSUP;
    default:return EINVAL;
    }
}

/* ---- the cable (bsd/dev/b2l_usb_gadget.c) ---- */

extern "C" bool b2l_code_asked_for(void);
extern "C" bool b2l_code_by_cable(const char *code,size_t n);
extern "C" int b2l_code_cable_answer(void);
static struct{char code[128];size_t n;int answer;uint32_t busy;} cable;

extern "C" bool b2l_code_asked_for(void){return b2l_aks_code_locked();}
static void b2l_code_cable_thread(void *,wait_result_t)
{
    const enum b2l_aks_result r=b2l_aks_code_enter(cable.code,cable.n);
    memset_s(cable.code,sizeof(cable.code),0,sizeof(cable.code));
    cable.answer=r==B2L_AKS_SUCCESS?0:r==B2L_AKS_NOT_PERMITTED?1:r==B2L_AKS_WAIT?2:3;
    os_atomic_store(&cable.busy,0,release);
    thread_terminate(current_thread());
}
/* One at a time, from the cable's own thread, which has the controller to look after meanwhile. */
extern "C" bool b2l_code_by_cable(const char *code,size_t n)
{
    thread_t thread;
    if(n==0||n>sizeof(cable.code)||os_atomic_load(&cable.busy,acquire))return false;
    memcpy(cable.code,code,n);cable.n=n;cable.answer=3;
    os_atomic_store(&cable.busy,1,release);
    if(kernel_thread_start(b2l_code_cable_thread,nullptr,&thread)!=KERN_SUCCESS){
        memset_s(cable.code,sizeof(cable.code),0,sizeof(cable.code));
        os_atomic_store(&cable.busy,0,release);
    }else thread_deallocate(thread);
    return true;
}
extern "C" int b2l_code_cable_answer(void){return os_atomic_load(&cable.busy,acquire)?-1:cable.answer;}

/* ---- AppleCredentialManager: b2l_acm.h ---- */

class AppleCredentialManager : public IOService {
    OSDeclareDefaultStructors(AppleCredentialManager);
};
OSDefineMetaClassAndStructors(AppleCredentialManager,IOService);

static void b2l_acm_publish(IOService *owner)
{
    int on=1;PE_parse_boot_argn("b2l_acm",&on,sizeof(on));
    if(on==0||!b2l_code_wanted()||!acm_lock)return;
    AppleCredentialManager *service=OSTypeAlloc(AppleCredentialManager);
    if(!service)return;
    b2l_aks_acm_start(&acm_board);
    if(service->init()&&service->setProperty(kIOUserClientClassKey,"AppleCredentialManagerUserClient")&&service->attach(owner)){
        service->registerService();
        IOLog("B2L ACM: AppleCredentialManager: contexts for a code, in memory alone; no face, no finger, no watch\n");
    }
    service->release();
}
bool AppleKeyStore::start(IOService*provider)
{
    if(!b2l_aks_enabled()||!IOService::start(provider))return false;
    setName("AppleKeyStore");
    if(!setProperty(kIOUserClientClassKey,"AppleKeyStoreUserClient")){
        IOService::stop(provider);return false;
    }
    code_short=IOLockAlloc();code_long=IOLockAlloc();acm_lock=IOLockAlloc();
    code_service=this;
    registerService();
    b2l_acm_publish(this);
    IOLog("B2L AKS: service registered; no SEP; without an unlock code keychain keys are kept in a reversible form %s\n",
        b2l_aks_wrap_enabled()?"(no protection)":"refused (b2l_aks_wrap=0)");
    return true;
}
class AppleKeyStoreUserClient : public IOUserClient {
    OSDeclareDefaultStructors(AppleKeyStoreUserClient);
    IOLock *stateLock;
    struct b2l_aks_client state;
public:
    bool initWithTask(task_t task,void *token,UInt32 type,OSDictionary *properties) APPLE_KEXT_OVERRIDE;
    bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
    void free(void) APPLE_KEXT_OVERRIDE;
    IOReturn clientClose(void) APPLE_KEXT_OVERRIDE;
    IOReturn externalMethod(uint32_t selector,IOExternalMethodArguments *arguments,
        IOExternalMethodDispatch *dispatch,OSObject *target,void *reference) APPLE_KEXT_OVERRIDE;
};
OSDefineMetaClassAndStructors(AppleKeyStoreUserClient,IOUserClient);
bool AppleKeyStoreUserClient::initWithTask(task_t task,void*token,UInt32 type,OSDictionary*properties)
{
    stateLock=nullptr;b2l_aks_client_init(&state);
    if(type!=0||!b2l_aks_enabled()||!IOUserClient::initWithTask(task,token,type,properties))return false;
    stateLock=IOLockAlloc();return stateLock!=nullptr;
}
bool AppleKeyStoreUserClient::start(IOService*provider)
{return OSDynamicCast(AppleKeyStore,provider)&&b2l_aks_enabled()&&IOUserClient::start(provider);}
void AppleKeyStoreUserClient::free(void)
{if(stateLock){IOLockFree(stateLock);stateLock=nullptr;}IOUserClient::free();}
IOReturn AppleKeyStoreUserClient::clientClose(void)
{
    if(stateLock){IOLockLock(stateLock);b2l_aks_client_close(&state);IOLockUnlock(stateLock);}
    terminate();return kIOReturnSuccess;
}
static IOReturn result_code(enum b2l_aks_result result)
{
    switch(result){
    case B2L_AKS_SUCCESS:return kIOReturnSuccess;
    case B2L_AKS_UNSUPPORTED:return kIOReturnUnsupported;
    case B2L_AKS_BAD_ARGUMENT:return kIOReturnBadArgument;
    case B2L_AKS_NOT_OPEN:return kIOReturnNotOpen;
    case B2L_AKS_NOT_FOUND:return kIOReturnNotFound;
    case B2L_AKS_NO_SPACE:return kIOReturnNoSpace;
    case B2L_AKS_NOT_PERMITTED:return kIOReturnNotPermitted;    /* not the code, or it is asked for first */
    case B2L_AKS_WAIT:return (IOReturn)0xe007c008;              /* AppleKeyStore's own: too many wrong ones, wait */
    case B2L_AKS_NO_MEMORY:return kIOReturnNoMemory;
    case B2L_AKS_DISK:return kIOReturnIOError;
    case B2L_AKS_LOST:break;                                    /* securityd deletes an item for this one, and only for it */
    }
    return kIOReturnError;
}
/* What is longer than a few KB comes in a descriptor, and XNU then leaves the pointer to the short form there as well: the
 * descriptor is meant (round 177; both together were refused, which is why selectors 31 and 135 never got an answer). */
static IOReturn b2l_aks_external(struct b2l_aks_client*state,const struct b2l_aks_caller*who,uint32_t selector,IOExternalMethodArguments*a)
{
    if(!state||!a)return kIOReturnBadArgument;
    const uint32_t outScalars=a->scalarOutputCount;
    uint64_t inSize=a->structureInputSize,outSize=a->structureOutputSize;
    if(a->structureInputDescriptor)inSize=a->structureInputDescriptor->getLength();
    if(a->structureOutputDescriptor)outSize=a->structureOutputDescriptor->getLength();
    a->scalarOutputCount=0;a->structureOutputSize=0;a->structureOutputDescriptorSize=0;
    if(a->asyncWakePort||a->asyncReferenceCount||a->structureVariableOutputData||
       a->scalarInputCount>B2L_AKS_MAX_SCALARS||outScalars>B2L_AKS_MAX_SCALARS||
       (a->scalarInputCount&&!a->scalarInput)||(outScalars&&!a->scalarOutput)||
       inSize>B2L_AKS_MAX_STRUCTURE||outSize>UINT32_MAX)return kIOReturnBadArgument;
    uint8_t input[B2L_AKS_MAX_STRUCTURE];
    const void*inputPointer=a->structureInput;
    if(inSize){
        if(a->structureInputDescriptor){
            if(b2l_descriptor_read(a->structureInputDescriptor, 0,input,(IOByteCount)inSize)!=inSize)return kIOReturnBadArgument;
            inputPointer=input;
        }else if(!inputPointer)return kIOReturnBadArgument;
    }
    struct b2l_aks_call call={selector,a->scalarInput,a->scalarInputCount,inputPointer,(size_t)inSize,outScalars,(size_t)outSize};
    struct b2l_aks_reply reply;
    struct b2l_aks_client candidate=*state;
    IOReturn result=result_code(b2l_aks_call(&candidate,who,&call,&reply));
    memset_s(input,sizeof(input),0,sizeof(input));
    if(result!=kIOReturnSuccess)return result;
    if(reply.scalar_count>outScalars||reply.structure_size>outSize)return kIOReturnNoSpace;
    if(reply.structure_size){
        if(a->structureOutputDescriptor){
            if(b2l_descriptor_write(a->structureOutputDescriptor, 0,reply.structure,reply.structure_size)!=reply.structure_size)return kIOReturnNoSpace;
            a->structureOutputDescriptorSize=(uint32_t)reply.structure_size;
        }else{
            if(!a->structureOutput)return kIOReturnBadArgument;
            memcpy(a->structureOutput,reply.structure,reply.structure_size);
            a->structureOutputSize=(uint32_t)reply.structure_size;
        }
    }
    for(size_t i=0;i<reply.scalar_count;i++)a->scalarOutput[i]=reply.scalars[i];
    a->scalarOutputCount=(uint32_t)reply.scalar_count;
    *state=candidate;
    return kIOReturnSuccess;
}
static bool b2l_aks_fetch(void *,uint64_t address,void *to,size_t n)
{return copyin((user_addr_t)address,to,n)==0;}
IOReturn AppleKeyStoreUserClient::externalMethod(uint32_t selector,IOExternalMethodArguments*a,
    IOExternalMethodDispatch*dispatch __unused,OSObject*target __unused,void*reference __unused)
{
    if(!stateLock||!b2l_aks_enabled()){
        if(a){a->scalarOutputCount=0;a->structureOutputSize=0;a->structureOutputDescriptorSize=0;}
        return kIOReturnNotOpen;
    }
    if((selector==10||selector==11)&&!b2l_aks_wrap_enabled()){
        if(a){a->scalarOutputCount=0;a->structureOutputSize=0;a->structureOutputDescriptorSize=0;}
        b2l_aks_log(selector,kIOReturnUnsupported);
        return kIOReturnUnsupported;
    }
    /* A code takes a while to look at, and the same program asks for the state on this same door meanwhile: the lock is not
     * held over the call. All that one changes here is whether the door is open. */
    const struct b2l_aks_caller who={nullptr,b2l_aks_fetch,b2l_amfi_cred_fence(kauth_cred_get())==0};
    IOLockLock(stateLock);
    struct b2l_aks_client now=state;
    IOLockUnlock(stateLock);
    IOReturn result=b2l_aks_external(&now,&who,selector,a);
    if(selector==0&&result==kIOReturnSuccess){
        IOLockLock(stateLock);
        if(!state.closed)state=now;
        IOLockUnlock(stateLock);
    }
    if(result!=kIOReturnNotPermitted&&result!=(IOReturn)0xe007c008)b2l_aks_log(selector,result);   /* those are no faults */
    return result;
}

class AppleCredentialManagerUserClient : public IOUserClient {
    OSDeclareDefaultStructors(AppleCredentialManagerUserClient);
    uint64_t number;                    /* this program's, among those that have a context open */
public:
    bool initWithTask(task_t task,void *token,UInt32 type,OSDictionary *properties) APPLE_KEXT_OVERRIDE;
    bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
    void free(void) APPLE_KEXT_OVERRIDE;
    IOReturn clientClose(void) APPLE_KEXT_OVERRIDE;
    IOReturn externalMethod(uint32_t selector,IOExternalMethodArguments *arguments,
        IOExternalMethodDispatch *dispatch,OSObject *target,void *reference) APPLE_KEXT_OVERRIDE;
};
OSDefineMetaClassAndStructors(AppleCredentialManagerUserClient,IOUserClient);
bool AppleCredentialManagerUserClient::initWithTask(task_t task,void*token,UInt32 type,OSDictionary*properties)
{
    static uint64_t last;
    number=0;
    if(type!=0||!b2l_aks_enabled()||!IOUserClient::initWithTask(task,token,type,properties))return false;
    number=os_atomic_inc(&last,relaxed);
    return true;
}
bool AppleCredentialManagerUserClient::start(IOService*provider)
{return OSDynamicCast(AppleCredentialManager,provider)&&IOUserClient::start(provider);}
/* Not in clientClose: a call that is still under way could make a context after it. Here there is none any more. */
void AppleCredentialManagerUserClient::free(void)
{if(number)b2l_aks_acm_left(number);IOUserClient::free();}
IOReturn AppleCredentialManagerUserClient::clientClose(void)
{terminate();return kIOReturnSuccess;}
static IOReturn b2l_acm_external(uint64_t number,uint32_t selector,IOExternalMethodArguments*a)
{
    const uint32_t outScalars=a->scalarOutputCount;
    uint64_t inSize=a->structureInputSize,outSize=a->structureOutputSize;
    if(a->structureInputDescriptor)inSize=a->structureInputDescriptor->getLength();
    if(a->structureOutputDescriptor)outSize=a->structureOutputDescriptor->getLength();
    a->scalarOutputCount=0;a->structureOutputSize=0;a->structureOutputDescriptorSize=0;
    if(a->asyncWakePort||a->asyncReferenceCount||a->structureVariableOutputData)return kIOReturnBadArgument;
    if(selector==1||selector==2){       /* has the side button been pressed twice (that is for paying), and how much to log */
        if(outScalars!=1||!a->scalarOutput)return kIOReturnBadArgument;
        a->scalarOutput[0]=0;a->scalarOutputCount=1;
        return kIOReturnSuccess;
    }
    if(selector!=0)return kIOReturnUnsupported;
    if(inSize<8||inSize>B2L_ACM_ROOM)return B2L_ACM_BAD;
    const size_t room=outSize<B2L_ACM_ROOM?(size_t)outSize:B2L_ACM_ROOM;
    uint8_t *both=(uint8_t *)IOMallocData(2*B2L_ACM_ROOM);
    size_t made=0;
    IOReturn result=kIOReturnNoMemory;
    if(!both)return result;
    uint8_t *in=both,*out=both+B2L_ACM_ROOM;
    if(a->structureInputDescriptor)result=b2l_descriptor_read(a->structureInputDescriptor,0,in,inSize)==inSize?kIOReturnSuccess:kIOReturnBadArgument;
    else if(a->structureInput){memcpy(in,a->structureInput,(size_t)inSize);result=kIOReturnSuccess;}
    else result=kIOReturnBadArgument;
    /* what the command says is what the call returns: ACM's own numbers, small and below 0 */
    if(result==kIOReturnSuccess)result=b2l_aks_acm_command(number,in,(size_t)inSize,out,room,&made);
    if(result==kIOReturnSuccess&&made){
        if(a->structureOutputDescriptor){
            if(b2l_descriptor_write(a->structureOutputDescriptor,0,out,made)==made)a->structureOutputDescriptorSize=(uint32_t)made;
            else result=kIOReturnNoSpace;
        }else if(a->structureOutput){memcpy(a->structureOutput,out,made);a->structureOutputSize=(uint32_t)made;}
        else result=kIOReturnBadArgument;
    }
    memset_s(both,2*B2L_ACM_ROOM,0,2*B2L_ACM_ROOM);
    IOFreeData(both,2*B2L_ACM_ROOM);
    return result;
}
IOReturn AppleCredentialManagerUserClient::externalMethod(uint32_t selector,IOExternalMethodArguments*a,
    IOExternalMethodDispatch*dispatch __unused,OSObject*target __unused,void*reference __unused)
{
    if(!a||!number)return kIOReturnNotOpen;
    /* the first commands that this does not know, by their number: what is still missing */
    static uint32_t said;
    const uint8_t command=a->structureInput&&a->structureInputSize>=8?static_cast<const uint8_t *>(a->structureInput)[4]:0;
    IOReturn result=b2l_acm_external(number,selector,a);
    if(result==B2L_ACM_UNKNOWN&&os_atomic_load(&said,relaxed)<24&&os_atomic_inc(&said,relaxed)<=24)
        IOLog("B2L ACM: command 0x%x is not supported\n",command);
    return result;
}

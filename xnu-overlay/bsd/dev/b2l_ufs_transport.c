/* SPDX-License-Identifier: BSD-2-Clause */
/* Native Exynos 9820 UFS transport. Inherit a live calibrated link; never
 * invoke firmware callbacks or reset HCE/PHY. The BSD adapter limits storage
 * writes to its validated SYSTEM extent; this interface is kernel-internal. */
#if defined(ARM64_BOARD_CONFIG_B2L)
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/errno.h>
#include <kern/locks.h>
#include <kern/clock.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include <kern/thread_call.h>
#include <pexpert/pexpert.h>
#include <vm/pmap.h>
#include <vm/vm_kern.h>
#include <vm/vm_kern_xnu.h>
#include <arm/caches_internal.h>
#include <pexpert/device_tree.h>
#include <pexpert/arm64/b2l_ram.h>
#include <libkern/libkern.h>
#include "b2l_ufs_protocol.h"
#include "b2l_build_profile.h"

extern vm_offset_t ml_io_map(vm_offset_t,vm_size_t);
extern ppnum_t pmap_find_phys(pmap_t,addr64_t);
extern kern_return_t b2l_spi_attach(unsigned intid,int (*handler)(void *context,unsigned intid),void *context);
static LCK_GRP_DECLARE(b2l_ufs_group,"b2l_ufs_transport");
static LCK_MTX_DECLARE(b2l_ufs_mutex,&b2l_ufs_group);
static struct {
    vm_offset_t hci,vs,dma,phy;
    uint64_t dma_pa;
    struct b2l_ufs_io io;
    struct b2l_ufs_geometry geometry;
    int initialized,error,poisoned,write_reported;
    uint32_t slot,tag; /* the polled path's: 0 and 0, or the panic's */
} host;
/* Round 114. in_use: a thread holds the mutex and uses the one DMA buffer; with the queue, threads about to ring a
 * doorbell. panicked: the first panic owns the transport (b2l_ufs_transport_panic_write below); every other thread
 * that comes for it waits here for good. */
static uint32_t host_in_use,host_panicked;
static void host_lock(void)
{
    lck_mtx_lock(&b2l_ufs_mutex);
    __atomic_store_n(&host_in_use,1,__ATOMIC_SEQ_CST);
    if(__atomic_load_n(&host_panicked,__ATOMIC_SEQ_CST)) {
        __atomic_store_n(&host_in_use,0,__ATOMIC_SEQ_CST);
        for(;;)delay(1000);
    }
}
static void host_unlock(void)
{
    __atomic_store_n(&host_in_use,0,__ATOMIC_SEQ_CST);
    lck_mtx_unlock(&b2l_ufs_mutex);
}

static uint32_t native_read(void *unused,uint32_t offset)
{ (void)unused; return *(volatile uint32_t *)(host.hci+offset); }
static void native_write(void *unused,uint32_t offset,uint32_t value)
{ (void)unused; *(volatile uint32_t *)(host.hci+offset)=value; __builtin_arm_dsb(0xf); }
static uint32_t vs_read(uint32_t offset)
{ return *(volatile uint32_t *)(host.vs+offset); }
static void vs_write(uint32_t offset,uint32_t value)
{ *(volatile uint32_t *)(host.vs+offset)=value; __builtin_arm_dsb(0xf); }
static uint32_t phy_read(uint32_t offset)
{ return *(volatile uint32_t *)(host.phy+offset); }
static void phy_write(uint32_t offset,uint32_t value)
{ *(volatile uint32_t *)(host.phy+offset)=value; __builtin_arm_dsb(0xf); }
static uint64_t native_clock(void *unused)
{ (void)unused;return mach_absolute_time(); }
static void native_pause(void *unused)
{ (void)unused;delay(1); }
static vm_offset_t polled_utrd(void)
{ return host.dma+B2L_UFS_UTRL_OFFSET+host.tag*sizeof(struct b2l_ufs_utrd); }
static vm_offset_t polled_ucd(void)
{ return host.dma+B2L_UFS_UCD_OFFSET+host.slot*B2L_UFS_UCD_STRIDE; }
static vm_offset_t polled_data(void)
{ return host.dma+B2L_UFS_DATA_OFFSET+host.slot*B2L_UFS_SLOT_BYTES; }
static void native_sync(void *unused,int completed)
{
    (void)unused;
    /* No dirty CPU accesses to these lines between the two synchronizations.
     * The polled path's slot only: its place in the list, command and data. */
    const vm_offset_t tr=polled_utrd(),ucd=polled_ucd(),data=polled_data();
    const uint32_t bytes=host.slot==B2L_UFS_PANIC_SLOT?B2L_UFS_PANIC_BYTES:B2L_UFS_SLOT_BYTES;
    if(completed) {
        FlushPoC_DcacheRegion(tr,sizeof(struct b2l_ufs_utrd));
        FlushPoC_DcacheRegion(ucd,B2L_UFS_UCD_STRIDE);
        FlushPoC_DcacheRegion(data,bytes);
    } else {
        CleanPoC_DcacheRegion(tr,sizeof(struct b2l_ufs_utrd));
        CleanPoC_DcacheRegion(ucd,B2L_UFS_UCD_STRIDE);
        CleanPoC_DcacheRegion(data,bytes);
    }
    __builtin_arm_dsb(0xf);
}
static int to_errno(int error)
{
    switch(error) {
    case B2L_UFS_OK:return 0;
    case B2L_UFS_BAD_ARGUMENT:return EINVAL;
    case B2L_UFS_BUSY:return EBUSY;
    case B2L_UFS_TIMEOUT:return ETIMEDOUT;
    default:return EIO;
    }
}
/* One command, polled: the start of the driver, everything when the queue is
 * off, and in a slot of its own a panic. */
static int command(const uint8_t cdb[16],uint32_t bytes,const void *data_out)
{
    struct b2l_ufs_utrd *tr=(void *)polled_utrd();
    struct b2l_ufs_ucd *ucd=(void *)polled_ucd();
    int error;
    if(host.poisoned)return B2L_UFS_IO_ERROR;
    if(host.slot==B2L_UFS_PANIC_SLOT && bytes>B2L_UFS_PANIC_BYTES)return B2L_UFS_BAD_ARGUMENT;
    error=b2l_ufs_build_command(tr,ucd,host.dma_pa+(polled_ucd()-host.dma),
        host.dma_pa+(polled_data()-host.dma),(uint8_t)host.geometry.lun,(uint8_t)host.tag,cdb,bytes,data_out!=NULL);
    if(error)return error;
    if(data_out)memcpy((void *)polled_data(),data_out,bytes);
    else b2l_ufs_zero((void *)polled_data(),bytes);
    vs_write(0x40,0xffffffffU); /* SCSI nexus, preserving existing vendor format. */
    error=b2l_ufs_execute(&host.io,tr,ucd,(uint8_t)host.geometry.lun,(uint8_t)host.tag);
    if(error) {
        uint32_t status=native_read(NULL,0x20);
        /* An unfinished transaction may still DMA. Keep its permanent memory
         * pinned and prohibit all later commands instead of reusing it. */
        if(native_read(NULL,0x58)!=0 || (status&B2L_UFS_FATAL))host.poisoned=1;
        if(!__atomic_load_n(&host_panicked,__ATOMIC_RELAXED))printf("B2L UFS: command 0x%x failed error=%d OCS=0x%x response=0x%x status=0x%x\n",
            cdb[0],error,tr->dword[2],ucd->response[6],ucd->response[7]);
    }
    return error;
}
static int geometry(void)
{
    uint8_t cdb[16]={0};
    uint8_t *data=(void *)(host.dma+B2L_UFS_DATA_OFFSET);
    int error;
    /* A previous boot environment can leave a single UNIT ATTENTION pending.
     * Clear it with REQUEST SENSE; don't silently accept any failed command. */
    for(unsigned retry=0;retry<3;retry++) {
        bzero(cdb,sizeof(cdb));error=command(cdb,0,NULL);
        if(!error)break;
        if(error!=B2L_UFS_SCSI_ERROR || retry==2)return to_errno(error);
        cdb[0]=3;cdb[4]=18;
        error=command(cdb,18,NULL);if(error)return to_errno(error);
    }
    bzero(cdb,sizeof(cdb));cdb[0]=0x25;
    error=command(cdb,8,NULL);if(error)return to_errno(error);
    uint64_t last=b2l_ufs_be32(data);
    uint32_t size=b2l_ufs_be32(data+4);
    if(last==UINT32_MAX) {
        bzero(cdb,sizeof(cdb));cdb[0]=0x9e;cdb[1]=0x10;cdb[13]=32;
        error=command(cdb,32,NULL);if(error)return to_errno(error);
        last=b2l_ufs_be64(data);size=b2l_ufs_be32(data+8);
    }
    if(last==UINT64_MAX || !last || size<512 || size>4096 || (size&(size-1)) ||
        last+1>UINT64_MAX/size)return EIO;
    host.geometry.block_count=last+1;host.geometry.block_size=size;
    return 0;
}
static int wait_run_bit(uint32_t offset,uint32_t expected)
{
    uint64_t start=mach_absolute_time();
    while((native_read(NULL,offset)&1)!=expected) {
        if(mach_absolute_time()-start>=host.io.timeout_ticks)return ETIMEDOUT;
        delay(1);
    }
    return 0;
}
static int takeover(void)
{
    uint32_t cap=native_read(NULL,0),hce=native_read(NULL,0x34),hcs=native_read(NULL,0x30);
    uint64_t list=host.dma_pa+B2L_UFS_UTRL_OFFSET;
    uint64_t task=host.dma_pa+B2L_UFS_UTMR_OFFSET;
    if(!(cap&(1U<<24)) || !(hce&1) || (hcs&7)!=7) {
        printf("B2L UFS: inherited host unavailable CAP=0x%x HCE=0x%x HCS=0x%x\n",cap,hce,hcs);
        return ENXIO;
    }
    if(native_read(NULL,0x58) || native_read(NULL,0x78))return EBUSY;
    /* These public vendor settings were established by the working EFI UFS
     * driver. Refuse a different descriptor contract instead of guessing. */
    if((vs_read(0)&0x7fffffffU)!=12 || vs_read(4)!=12 || vs_read(0x60)!=0xA)return ENOTSUP;
    /* Round 171: the way data goes over the bus, as the stock driver has it after every reset: bursts of 3 both ways with the last
     * one whole (0x6c), and the tables of pieces fetched ahead (bit 31 of 0). Nothing is under way here. b2l_ufs_burst=0: as found. */
    {
        int burst=1;
        const uint32_t ahead=vs_read(0),bursts=vs_read(0x6c);
        PE_parse_boot_argn("b2l_ufs_burst",&burst,sizeof(burst));
        if(burst) {
            vs_write(0,0x80000000U|12);
            vs_write(0x6c,bursts|1U<<31|3U<<27|3U);
        }
        printf("B2L UFS: tables ahead 0x%x to 0x%x, bursts 0x%x to 0x%x\n",ahead,vs_read(0),bursts,vs_read(0x6c));
        if((vs_read(0)&0x7fffffffU)!=12)return EIO;
    }
    native_write(NULL,0x24,0); /* Disable controller interrupts, poll completion. */
    native_write(NULL,0x60,0);native_write(NULL,0x80,0);
    if(wait_run_bit(0x60,0) || wait_run_bit(0x80,0))return ETIMEDOUT;
    bzero((void *)host.dma,B2L_UFS_DMA_SIZE);
    CleanPoC_DcacheRegion(host.dma,B2L_UFS_DMA_SIZE);__builtin_arm_dsb(0xf);
    native_write(NULL,0x50,(uint32_t)list);native_write(NULL,0x54,(uint32_t)(list>>32));
    native_write(NULL,0x70,(uint32_t)task);native_write(NULL,0x74,(uint32_t)(task>>32));
    native_write(NULL,0x60,1); /* Task management remains stopped; never used. */
    if(wait_run_bit(0x60,1))return ETIMEDOUT;
    if(native_read(NULL,0x50)!=(uint32_t)list || native_read(NULL,0x54)!=(uint32_t)(list>>32) ||
        !(native_read(NULL,0x60)&1) || native_read(NULL,0x70)!=(uint32_t)task ||
        native_read(NULL,0x74)!=(uint32_t)(task>>32))return EIO;
    return 0;
}
#include "b2l_ufs_queue.h"
int b2l_ufs_transport_queued(void)
{ return (int)__atomic_load_n(&queue.on,__ATOMIC_ACQUIRE); }
int b2l_ufs_transport_init(struct b2l_ufs_geometry *out)
{
    DTEntry chosen;
    const uint32_t *lun;
    const void *property;
    unsigned size;
    int error=0;
    if(!out)return EINVAL;
    lck_mtx_lock(&b2l_ufs_mutex);
    if(host.initialized) { error=host.error;goto done; }
    host.initialized=1;
    if(SecureDTLookupEntry(NULL,"/chosen",&chosen)!=kSuccess ||
        SecureDTGetProperty(chosen,"b2l,boot-ufs-lun",&property,&size)!=kSuccess || size!=4) {
        error=ENXIO;goto done;
    }
    lun=property;
    if(*lun>7) { error=ENXIO;goto done; }
    host.geometry.lun=*lun;
    host.hci=ml_io_map(0x13d60000,4096);host.vs=ml_io_map(0x13d61000,4096);
    if(!host.hci || !host.vs) { error=ENOMEM;goto done; }
    host.phy=ml_io_map(0x13d64000,4096); /* the link's analogue part: b2l_ufs_link.h */
    host.vs+=0x100; /* Exact public vendor register window starts at0x13d61100. */
    if(kmem_alloc_contig(kernel_map,&host.dma,B2L_UFS_DMA_SIZE,PAGE_MASK,0,0,
        KMA_DATA|KMA_ZERO|KMA_PERMANENT,VM_KERN_MEMORY_IOKIT)!=KERN_SUCCESS) {
        error=ENOMEM;goto done;
    }
    ppnum_t page=pmap_find_phys(kernel_pmap,(addr64_t)host.dma);
    if(!page) { error=ENOMEM;goto done; }
    host.dma_pa=ptoa_64(page);
    /* The allocator may use any loader-owned bank, including RAM below the
     * primary bootstrap arena. Never admit a physical hole or reserved bank. */
    if((host.dma_pa&4095) || !b2l_ram_contains_range(b2l_owned_ram,
        b2l_owned_ram_count,host.dma_pa,B2L_UFS_DMA_SIZE)) {
        printf("B2L UFS: DMA extent outside owned RAM pa=0x%llx bytes=%u\n",
            host.dma_pa,B2L_UFS_DMA_SIZE);
        error=EFAULT;goto done;
    }
    for(uint32_t off=0;off<B2L_UFS_DMA_SIZE;off+=PAGE_SIZE) {
        if(ptoa_64(pmap_find_phys(kernel_pmap,(addr64_t)host.dma+off))!=host.dma_pa+off) {
            error=EFAULT;goto done;
        }
    }
    printf("B2L UFS: owned contiguous DMA pa=0x%llx bytes=%u verified\n",
        host.dma_pa,B2L_UFS_DMA_SIZE);
    host.io=(struct b2l_ufs_io){NULL,native_read,native_write,native_clock,native_pause,native_sync,0};
    /* Ten seconds, as Samsung's kernel gives a read or a write (round 171; five until then): a flash that tidies up is slow
     * now and then, and a command given up is the disk given up. */
    nanoseconds_to_absolutetime(10ULL*NSEC_PER_SEC,&host.io.timeout_ticks);
    if(!host.io.timeout_ticks) { error=EIO;goto done; }
    error=takeover();if(!error)error=geometry();
    if(!error)printf("B2L UFS: native LUN %u block=%u capacity=%llu blocks; writes restricted by SYSTEM adapter\n",
        host.geometry.lun,host.geometry.block_size,host.geometry.block_count);
    if(!error)queue_start();
done:
    host.error=error;
    if(!error)*out=host.geometry;
    lck_mtx_unlock(&b2l_ufs_mutex);
    return error;
}
/* The old path's piece of a request: what one command carries. */
static uint32_t piece(uint32_t blocks)
{
    const uint32_t most=B2L_UFS_SLOT_BYTES/host.geometry.block_size;
    return blocks<most?blocks:most;
}
int b2l_ufs_transport_read(uint64_t lba,uint32_t blocks,void *out)
{
    uint8_t cdb[16]={0};
    uint8_t *to=out;
    int error;
    if(b2l_ufs_transport_queued()) {
        if(host.poisoned)return ENXIO;
        if(b2l_ufs_transfer_bounds(&host.geometry,lba,blocks,out))return EINVAL;
        return queue_transfer(lba,blocks,out,NULL);
    }
    host_lock();
    if(!host.initialized || host.error || host.poisoned) { error=ENXIO;goto done; }
    if(b2l_ufs_transfer_bounds(&host.geometry,lba,blocks,out)) {
        error=EINVAL;goto done;
    }
    error=0;
    while(blocks && !error) {
        const uint32_t n=piece(blocks),bytes=n*host.geometry.block_size;
        error=to_errno(b2l_ufs_rw_cdb(cdb,lba,n,0));if(error)break;
        error=to_errno(command(cdb,bytes,NULL));if(error)break;
        memcpy(to,(void *)(host.dma+B2L_UFS_DATA_OFFSET),bytes);
        lba+=n;blocks-=n;to+=bytes;
    }
done:
    host_unlock();return error;
}
static int sync_locked(void)
{
    /* No IMMED bit: completion must mean the device finished flushing its
     * volatile cache. LBA0/count0 flushes the LU, without writing block data. */
    const uint8_t cdb[16]={0x35};
    return to_errno(command(cdb,0,NULL));
}
int b2l_ufs_transport_write(uint64_t lba,uint32_t blocks,const void *in)
{
#if B2L_DIAGNOSTIC_READ_ONLY
    (void)lba; (void)blocks; (void)in;
    return EROFS;
#else
    uint8_t cdb[16];
    const uint8_t *from=in;
    int error;
    if(b2l_ufs_transport_queued()) {
        if(host.poisoned)return ENXIO;
        if(b2l_ufs_transfer_bounds(&host.geometry,lba,blocks,in))return EINVAL;
        return queue_transfer(lba,blocks,NULL,in);
    }
    host_lock();
    if(!host.initialized || host.error || host.poisoned) { error=ENXIO;goto done; }
    if(b2l_ufs_transfer_bounds(&host.geometry,lba,blocks,in)) { error=EINVAL;goto done; }
    if(!blocks) { error=0;goto done; }
    error=0;
    while(blocks && !error) {
        const uint32_t n=piece(blocks),bytes=n*host.geometry.block_size;
        error=to_errno(b2l_ufs_rw_cdb(cdb,lba,n,1));if(error)break;
        error=to_errno(command(cdb,bytes,from));
        lba+=n;blocks-=n;from+=bytes;
    }
    /* DPOFUA has not been probed. Without the queue there is an actual flush
     * after every write, as there always was. */
    if(!error)error=sync_locked();
    if(!error && !host.write_reported) {
        host.write_reported=1;
        printf("B2L UFS: first native write and cache flush completed\n");
    }
done:
    host_unlock();return error;
#endif
}
int b2l_ufs_transport_sync(void)
{
    int error;
    if(b2l_ufs_transport_queued())return host.poisoned?ENXIO:queue_flush();
    host_lock();
    if(!host.initialized || host.error || host.poisoned)error=ENXIO;
    else error=sync_locked();
    host_unlock();return error;
}
/*
 * Round 114: from a panic (arm64/b2l_early.c), with interrupts off and the other CPUs perhaps still running. No lock
 * is taken and nothing is printed. A transfer under way on another CPU is given a second to end; a thread that was
 * stopped with the mutex held never will, and then only an idle controller is used. Polled. With the queue, commands
 * given before the panic are the controller's to end: they are waited for (one of them may be the log's own, writing
 * the block that is about to be written again), its interrupt is shut, and this uses a slot nobody else ever has.
 * The caller writes whole blocks of the log's own region and nothing else (b2l_ufs_disk.c).
 */
int b2l_ufs_transport_panic_write(uint64_t lba,uint32_t blocks,const void *in)
{
#if B2L_DIAGNOSTIC_READ_ONLY
    (void)lba; (void)blocks; (void)in;
    return EROFS;
#else
    uint8_t cdb[16];
    int error;
    __atomic_store_n(&host_panicked,1,__ATOMIC_SEQ_CST);
    if(!host.initialized || host.error || host.poisoned)return ENXIO;
    for(unsigned ms=0;ms<1000 && __atomic_load_n(&host_in_use,__ATOMIC_SEQ_CST);ms++)delay(1000);
    if(b2l_ufs_transport_queued()) {
        native_write(NULL,0x24,0);
        host.slot=B2L_UFS_PANIC_SLOT;host.tag=B2L_UFS_PANIC_TAG;
        for(unsigned ms=0;ms<1000 && native_read(NULL,0x58)!=0;ms++)delay(1000);
    }
    if(native_read(NULL,0x58)!=0)return EBUSY;
    rest_panic();
    if(!blocks || b2l_ufs_transfer_bounds(&host.geometry,lba,blocks,in))return EINVAL;
    error=to_errno(b2l_ufs_rw_cdb(cdb,lba,blocks,1));if(error)return error;
    return to_errno(command(cdb,blocks*host.geometry.block_size,in));
#endif
}
/* After the panic's writes: the device's cache to its flash. */
int b2l_ufs_transport_panic_sync(void)
{
    if(!__atomic_load_n(&host_panicked,__ATOMIC_SEQ_CST) || !host.initialized || host.error || host.poisoned)return ENXIO;
    return sync_locked();
}
#endif

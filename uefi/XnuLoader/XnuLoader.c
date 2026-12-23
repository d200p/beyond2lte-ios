/* SPDX-License-Identifier: BSD-2-Clause
 * Eight-CPU A55/A75/M4, non-SPTM XNU ARM64 handoff for the existing beyond2lte UEFI.
 * No partition writes, persistent variables, synthetic entropy, or PAC emulation.
 */
#include <Uefi.h>
#include <Protocol/LoadedImage.h>
#include <Protocol/SimpleFileSystem.h>
#include <Protocol/GraphicsOutput.h>
#include <Protocol/Rng.h>
#include <Guid/FileInfo.h>
#include <Library/ArmLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include "MachO.h"
#include "DeviceTree.h"
#include "BootPayload.h"
#include "Progress.h"
#include "Arena.h"
#include "BuildProfile.h"
#include "b2l_secondary.h"
extern const UINT8 B2LSecondaryTemplate[], B2LSecondaryTemplateEnd[];
#include "b2l_cache_core.h"
UINTN B2lStageNativeCache(VOID*,UINTN);
VOID B2lTouchHandoff(UINT64[24]);
STATIC_ASSERT(B2L_SEED_BYTES == B2L_BOOT_SEED_SIZE, "BOOT payload and XNU seed sizes must match");

#define B2L_DT_SPACE (64 * 1024)
#define B2L_MAP_SPACE (1024 * 1024)
#define B2L_MAX_KERNEL (128 * 1024 * 1024)

VOID EFIAPI B2LXnuHandoff(UINT64 EntryPhysical, UINT64 BootArgsPhysical,
                          const struct b2l_handoff_info *Info);

static EFI_STATUS ReadFile(EFI_FILE_PROTOCOL *Root, CHAR16 *Path,
                           UINTN Maximum, VOID **Data, UINTN *Length)
{
    EFI_FILE_PROTOCOL *File = NULL;
    EFI_FILE_INFO *Info = NULL;
    EFI_STATUS Status;
    UINTN InfoSize = 0, ReadSize;
    VOID *Buffer = NULL;
    *Data = NULL; *Length = 0;
    Status = Root->Open(Root, &File, Path, EFI_FILE_MODE_READ, 0);
    if (EFI_ERROR(Status)) return Status;
    Status = File->GetInfo(File, &gEfiFileInfoGuid, &InfoSize, NULL);
    if (Status != EFI_BUFFER_TOO_SMALL || InfoSize < SIZE_OF_EFI_FILE_INFO || InfoSize > 65536) {
        if (!EFI_ERROR(Status)) Status = EFI_BAD_BUFFER_SIZE;
        goto Done;
    }
    Info = AllocatePool(InfoSize);
    if (Info == NULL) { Status = EFI_OUT_OF_RESOURCES; goto Done; }
    Status = File->GetInfo(File, &gEfiFileInfoGuid, &InfoSize, Info);
    if (EFI_ERROR(Status)) goto Done;
    if ((Info->Attribute & EFI_FILE_DIRECTORY) || Info->FileSize == 0 ||
        Info->FileSize > Maximum) { Status = EFI_BAD_BUFFER_SIZE; goto Done; }
    ReadSize = (UINTN)Info->FileSize;
    Buffer = AllocatePool(ReadSize);
    if (!Buffer) { Status = EFI_OUT_OF_RESOURCES; goto Done; }
    Status = File->Read(File, &ReadSize, Buffer);
    if (EFI_ERROR(Status)) goto Done;
    if (ReadSize != Info->FileSize) { Status = EFI_DEVICE_ERROR; goto Done; }
    *Data = Buffer; *Length = ReadSize; Buffer = NULL;
Done:
    if (Buffer) FreePool(Buffer);
    if (Info) FreePool(Info);
    File->Close(File);
    return Status;
}

static EFI_STATUS OpenRoot(EFI_HANDLE ImageHandle, EFI_FILE_PROTOCOL **Root)
{
    EFI_LOADED_IMAGE_PROTOCOL *Image;
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *Fs;
    EFI_STATUS Status;
    Status = gBS->HandleProtocol(ImageHandle, &gEfiLoadedImageProtocolGuid, (VOID **)&Image);
    if (EFI_ERROR(Status)) return Status;
    Status = gBS->HandleProtocol(Image->DeviceHandle, &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Fs);
    if (EFI_ERROR(Status)) return Status;
    return Fs->OpenVolume(Fs, Root);
}

static EFI_STATUS GetSeed(EFI_FILE_PROTOCOL *Root, BOOLEAN HavePayloadSeed, UINT8 Seed[B2L_SEED_BYTES])
{
    EFI_RNG_PROTOCOL *Rng;
    EFI_STATUS Status;
    UINT8 RngSeed[B2L_SEED_BYTES];
    VOID *SeedFile;
    UINTN SeedSize;
    Status = gBS->LocateProtocol(&gEfiRngProtocolGuid, NULL, (VOID **)&Rng);
    if (!EFI_ERROR(Status)) {
        Status = Rng->GetRNG(Rng, NULL, sizeof(RngSeed), RngSeed);
        if (!EFI_ERROR(Status)) {
            CopyMem(Seed, RngSeed, sizeof(RngSeed)); ZeroMem(RngSeed, sizeof(RngSeed));
            return EFI_SUCCESS;
        }
        ZeroMem(RngSeed, sizeof(RngSeed));
    }
    if (HavePayloadSeed) return EFI_SUCCESS;
    if (!Root) return EFI_NOT_FOUND;
    Status = ReadFile(Root, L"\\EFI\\B2L\\seed.bin", B2L_SEED_BYTES, &SeedFile, &SeedSize);
    if (EFI_ERROR(Status)) return Status;
    if (SeedSize != B2L_SEED_BYTES) { ZeroMem(SeedFile, SeedSize); FreePool(SeedFile); return EFI_BAD_BUFFER_SIZE; }
    CopyMem(Seed, SeedFile, B2L_SEED_BYTES);
    ZeroMem(SeedFile, SeedSize); FreePool(SeedFile);
    return EFI_SUCCESS;
}

static UINT64 ReadCurrentEl(VOID)
{ UINT64 V; __asm__ volatile("mrs %0, CurrentEL" : "=r"(V)); return V >> 2; }
static UINT64 ReadMpidr(VOID)
{ UINT64 V; __asm__ volatile("mrs %0, mpidr_el1" : "=r"(V)); return V; }
static UINT32 ReadCounterFrequency(VOID)
{ UINT64 V; __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(V)); return (UINT32)V; }
static UINT64 ReadSctlr(VOID)
{ UINT64 V; __asm__ volatile("mrs %0, sctlr_el1" : "=r"(V)); return V; }

/* The MMU-off trampoline must execute at its physical address, including its
 * return path and stack. Firmware on this board uses a flat address map; reject
 * firmware that violates that prerequisite instead of jumping through it. */
static BOOLEAN IdentityAddress(UINT64 Address)
{
    UINT64 Par;
    if (!(ReadSctlr() & 1)) return TRUE;
    __asm__ volatile("at s1e1r, %1\n\tisb\n\tmrs %0, par_el1"
                     : "=r"(Par) : "r"(Address) : "memory");
    if (Par & 1) return FALSE;
    return (Par & 0x0000fffffffff000ULL) == (Address & 0x0000fffffffff000ULL);
}
static BOOLEAN IdentityRange(UINT64 Address, UINT64 Length)
{
    UINT64 End;
    if (Length == 0 || Address > MAX_UINT64 - (Length - 1)) return FALSE;
    End = Address + Length - 1;
    if (!IdentityAddress(Address) || !IdentityAddress(End)) return FALSE;
    for (Address = (Address & ~4095ULL); Address < End;) {
        if (!IdentityAddress(Address)) return FALSE;
        if (End - Address < 4096) break;
        Address += 4096;
    }
    return TRUE;
}

static EFI_STATUS GetVideo(struct b2l_boot_video *Video)
{
    EFI_GRAPHICS_OUTPUT_PROTOCOL *Gop;
    EFI_STATUS Status = gBS->LocateProtocol(&gEfiGraphicsOutputProtocolGuid, NULL, (VOID **)&Gop);
    UINT64 Required;
    if (EFI_ERROR(Status)) return Status;
    if (!Gop->Mode || !Gop->Mode->Info) return EFI_UNSUPPORTED;
    /* XNU's early console assumes little endian B,G,R,X storage. */
    if (Gop->Mode->Info->PixelFormat != PixelBlueGreenRedReserved8BitPerColor)
        return EFI_UNSUPPORTED;
    Video->base = Gop->Mode->FrameBufferBase;
    Video->display = 0;
    Video->width = Gop->Mode->Info->HorizontalResolution;
    Video->height = Gop->Mode->Info->VerticalResolution;
    Video->row_bytes = (UINT64)Gop->Mode->Info->PixelsPerScanLine * 4;
    Video->depth = 32;
    if (!Video->height || Video->row_bytes > MAX_UINT64 / Video->height)
        return EFI_BAD_BUFFER_SIZE;
    Required = Video->row_bytes * Video->height;
    if (Video->base > MAX_UINT64 - Required) return EFI_BAD_BUFFER_SIZE;
    if (!Video->base || (Video->base & 3) || Video->width < 1184 || Video->height < 864 ||
        Gop->Mode->Info->PixelsPerScanLine < Video->width ||
        Required > Gop->Mode->FrameBufferSize) return EFI_BAD_BUFFER_SIZE;
    return EFI_SUCCESS;
}

/* Select only EFI conventional memory; never widen the firmware memory map.
 * Exact-address allocation avoids an arbitrary fixed-size request and keeps
 * descriptor boundaries, framebuffer, firmware and DMA reservations intact. */
static EFI_STATUS AllocateArena(VOID *Map, EFI_PHYSICAL_ADDRESS *Base,
                                UINT64 *Size, UINTN *Pages)
{
    EFI_STATUS Status = EFI_OUT_OF_RESOURCES;
    UINTN MapSize, Key, DescSize;
    UINT32 Version;
    for (UINTN Retry=0; Retry<4; ++Retry) {
        UINT64 BestStart=0, BestSize=0;
        MapSize=B2L_MAP_SPACE;
        Status=gBS->GetMemoryMap(&MapSize, Map, &Key, &DescSize, &Version);
        if (EFI_ERROR(Status)) return Status;
        STATIC_ASSERT(OFFSET_OF(EFI_MEMORY_DESCRIPTOR,PhysicalStart)==8,"EFI descriptor ABI");
        STATIC_ASSERT(OFFSET_OF(EFI_MEMORY_DESCRIPTOR,NumberOfPages)==24,"EFI descriptor ABI");
        STATIC_ASSERT(EfiConventionalMemory==7,"EFI descriptor type ABI");
        int Choice=b2l_choose_arena(Map,MapSize,DescSize,&BestStart,&BestSize);
        if(Choice==-1) return EFI_COMPROMISED_DATA;
        if(Choice) return EFI_OUT_OF_RESOURCES;
        EFI_PHYSICAL_ADDRESS Candidate=BestStart;
        UINTN CandidatePages=EFI_SIZE_TO_PAGES(BestSize);
        Status=gBS->AllocatePages(AllocateAddress,EfiLoaderData,CandidatePages,&Candidate);
        if(!EFI_ERROR(Status)){
            if(Candidate!=BestStart) {
                gBS->FreePages(Candidate,CandidatePages); return EFI_COMPROMISED_DATA;
            }
            MapSize=B2L_MAP_SPACE;
            Status=gBS->GetMemoryMap(&MapSize,Map,&Key,&DescSize,&Version);
            if(EFI_ERROR(Status) || b2l_validate_arena(Map,MapSize,DescSize,Candidate,BestSize,2)) {
                gBS->FreePages(Candidate,CandidatePages); return EFI_COMPROMISED_DATA;
            }
            *Base=Candidate; *Pages=CandidatePages; *Size=BestSize; return EFI_SUCCESS;
        }
    }
    return Status;
}

/* The kernel remains in its existing high arena. Only this firmware-owned
 * executable page is below4GiB. No fixed reserved-memory address is reused. */
static EFI_STATUS AllocateSecondary(VOID *Map, EFI_PHYSICAL_ADDRESS *Page)
{
    for (UINTN Retry=0;Retry<4;++Retry) {
        UINTN Size=B2L_MAP_SPACE,Key,Stride;UINT32 Version;UINT64 Candidate=0;
        EFI_STATUS Status=gBS->GetMemoryMap(&Size,Map,&Key,&Stride,&Version);
        if(EFI_ERROR(Status))return Status;
        int Choice=b2l_choose_secondary(Map,Size,Stride,&Candidate);
        if(Choice)return Choice==-2?EFI_OUT_OF_RESOURCES:EFI_COMPROMISED_DATA;
        EFI_PHYSICAL_ADDRESS Actual=Candidate;
        Status=gBS->AllocatePages(AllocateAddress,EfiLoaderCode,4,&Actual);
        if(EFI_ERROR(Status))continue;
        if(Actual!=Candidate){gBS->FreePages(Actual,4);return EFI_COMPROMISED_DATA;}
        Size=B2L_MAP_SPACE;Status=gBS->GetMemoryMap(&Size,Map,&Key,&Stride,&Version);
        if(EFI_ERROR(Status) || b2l_validate_secondary(Map,Size,Stride,Actual,EfiLoaderCode)){
            gBS->FreePages(Actual,4);return EFI_COMPROMISED_DATA;
        }
        if((UINTN)B2LSecondaryTemplateEnd-(UINTN)B2LSecondaryTemplate!=B2L_SECONDARY_TEMPLATE_BYTES ||
            !IdentityRange(Actual,B2L_SECONDARY_BYTES)){
            gBS->FreePages(Actual,4);return EFI_UNSUPPORTED;
        }
        ZeroMem((VOID*)(UINTN)Actual,B2L_SECONDARY_BYTES);
        CopyMem((VOID*)(UINTN)Actual,B2LSecondaryTemplate,B2L_SECONDARY_TEMPLATE_BYTES);
        if(!b2l_secondary_template((const volatile unsigned long long*)(UINTN)Actual)){
            gBS->FreePages(Actual,4);return EFI_COMPROMISED_DATA;
        }
        /* No global set/way cache operations or EL2 writes. */
        UINT64 Ctr;__asm__ volatile("mrs %0, ctr_el0":"=r"(Ctr));
        UINT64 DLine=4ULL<<((Ctr>>16)&15),ILine=4ULL<<(Ctr&15);
        for(UINT64 At=Actual;At<Actual+B2L_SECONDARY_BYTES;At+=DLine)
            __asm__ volatile("dc civac, %0"::"r"(At):"memory");
        __asm__ volatile("dsb sy":::"memory");
        for(UINT64 At=Actual;At<Actual+B2L_SECONDARY_BYTES;At+=ILine)
            __asm__ volatile("ic ivau, %0"::"r"(At):"memory");
        __asm__ volatile("dsb sy; isb":::"memory");
        *Page=Actual;return EFI_SUCCESS;
    }
    return EFI_OUT_OF_RESOURCES;
}

/* Claim only actual conventional pages, outside the primary arena and the
 * retained EFI headroom. No boot/runtime/reserved descriptor is reclaimed. */
static EFI_STATUS ClaimExtraRam(VOID *Map,struct b2l_dt_config *Dt)
{
 UINTN bytes=B2L_MAP_SPACE,key,stride;UINT32 version;unsigned count=0;
 struct b2l_ram_range extra[B2L_RAM_MAX_RANGES];
 EFI_STATUS status=gBS->GetMemoryMap(&bytes,Map,&key,&stride,&version);
 if(EFI_ERROR(status))return status;
 if(b2l_collect_extra_ram(Map,bytes,stride,Dt->memory_base,Dt->memory_size,extra,&count))return EFI_COMPROMISED_DATA;
 Dt->ram_count=1;Dt->ram[0]=(struct b2l_ram_range){Dt->memory_base,Dt->memory_size};
 for(unsigned i=0;i<count;i++){
  EFI_PHYSICAL_ADDRESS pa=extra[i].base;
  status=gBS->AllocatePages(AllocateAddress,EfiLoaderData,EFI_SIZE_TO_PAGES(extra[i].size),&pa);
  if(EFI_ERROR(status))return status;
  Dt->ram[Dt->ram_count++]=(struct b2l_ram_range){pa,extra[i].size};
  if(pa!=extra[i].base)return EFI_COMPROMISED_DATA;
 }
 for(unsigned i=1;i<Dt->ram_count;i++){struct b2l_ram_range v=Dt->ram[i];unsigned j=i;while(j&&Dt->ram[j-1].base>v.base){Dt->ram[j]=Dt->ram[j-1];j--;}Dt->ram[j]=v;}
 return b2l_ram_validate(Dt->ram,Dt->ram_count,Dt->memory_base,Dt->memory_size)?EFI_COMPROMISED_DATA:EFI_SUCCESS;
}

EFI_STATUS EFIAPI UefiMain(EFI_HANDLE ImageHandle, EFI_SYSTEM_TABLE *SystemTable)
{
    EFI_STATUS Status;
    EFI_FILE_PROTOCOL *Root = NULL;
    EFI_LOADED_IMAGE_PROTOCOL *Image;
    VOID *Kernel = NULL, *MemoryMap = NULL, *WifiFirmware = NULL;
    UINTN WifiFirmwareSize = 0;
    UINTN KernelSize = 0, Pages = 0, DtSize, MapSize, MapKey, DescSize, Attempt;
    UINT32 DescVersion;
    EFI_PHYSICAL_ADDRESS Allocation = 0, SecondaryAllocation = 0;
    UINT64 Base, ArenaSize=0, DtPhysical, ArgsPhysical, Used, Entry, Stack;
    struct b2l_handoff_info Handoff;
    BOOLEAN PayloadSeed = FALSE;
    struct b2l_macho Mach;
    struct b2l_dt_config Dt;
    struct b2l_boot_args *Args;
    int ParseResult;
    (VOID)SystemTable;
    ZeroMem(&Dt, sizeof(Dt));
    Print(L"beyond2lte XNU ARM64 loader (eight CPU, M4 trial)\r\n");
    if (ReadCurrentEl() != 1) {
        Print(L"Unsupported CurrentEL: EL1 is required.\r\n");
        return EFI_UNSUPPORTED;
    }
    Status = B2lLoadBootPayload(&Kernel, &KernelSize, Dt.random_seed, Dt.wifi_mac, &WifiFirmware, &WifiFirmwareSize);
    if (!EFI_ERROR(Status)) {
        PayloadSeed = TRUE;
        Dt.has_wifi_mac = b2l_wifi_mac_valid(Dt.wifi_mac);
        if (Dt.has_wifi_mac) Print(L"B2L: private WiFi address metadata supplied to /chosen\r\n");
        if (!EFI_ERROR(B2lGetBootUfsLun(&Dt.boot_ufs_lun))) Dt.has_boot_ufs_lun = 1;
        else Print(L"B2L: BOOT UFS device path unrecognized; native storage will remain unavailable.\r\n");
    }
    else if (Status == EFI_NOT_FOUND || Status == EFI_UNSUPPORTED) {
        Status = OpenRoot(ImageHandle, &Root);
        if (!EFI_ERROR(Status))
            Status = ReadFile(Root, L"\\EFI\\B2L\\kernel", B2L_MAX_KERNEL, &Kernel, &KernelSize);
    }
    if (EFI_ERROR(Status)) { Print(L"Cannot read XNU payload: %r\r\n", Status); goto Fail; }
    ParseResult = b2l_parse_macho(Kernel, KernelSize, &Mach);
    if (ParseResult != 0) {
        Print(L"Refusing Mach-O: parser error %d\r\n", ParseResult);
        Status = EFI_LOAD_ERROR; goto Fail;
    }
    Used = Mach.virtual_end - Mach.virtual_base;
    if (Used > B2L_MIN_ARENA - B2L_DT_SPACE - sizeof(*Args) - 8192) {
        Status = EFI_BAD_BUFFER_SIZE; goto Fail;
    }
    Status = GetSeed(Root, PayloadSeed, Dt.random_seed);
    if (EFI_ERROR(Status)) {
        Print(L"No genuine entropy: EFI RNG or a fresh 256-byte host seed is required.\r\n");
        goto Fail;
    }
    Status = GetVideo(&Dt.video);
    if (EFI_ERROR(Status)) {
        Print(L"Unsupported GOP framebuffer: %r\r\n", Status); goto Fail;
    }
    Dt.counter_frequency = ReadCounterFrequency(); Dt.mpidr = ReadMpidr();
    if (!Dt.counter_frequency) { Status = EFI_UNSUPPORTED; goto Fail; }
    MemoryMap = AllocatePool(B2L_MAP_SPACE);
    if (!MemoryMap) { Status=EFI_OUT_OF_RESOURCES; goto Fail; }
    Status=AllocateSecondary(MemoryMap,&SecondaryAllocation);
    if(EFI_ERROR(Status)){Print(L"No safe low secondary page: %r\r\n",Status);goto Fail;}
    Dt.secondary_base=SecondaryAllocation;Dt.secondary_size=B2L_SECONDARY_BYTES;
    Print(L"B2L: firmware-owned secondary page PA 0x%lx (16 KiB)\r\n",SecondaryAllocation);
    Status = AllocateArena(MemoryMap, &Allocation, &ArenaSize, &Pages);
    if (EFI_ERROR(Status)) { Print(L"No contiguous EFI conventional-memory arena of at least 1 GiB: %r\r\n",Status); goto Fail; }
    Base = Allocation;
    /* Only this reserved EFI allocation is advertised as normal RAM to XNU.
     * Firmware, framebuffer and UFS/MMIO ranges are never added as free RAM. */
    Dt.memory_base = Base; Dt.memory_size = ArenaSize;
    for (UINTN I = 0; I < Mach.segment_count; ++I) {
        struct b2l_segment *S = &Mach.segments[I];
        VOID *Dest = (VOID *)(UINTN)(Base + S->va - Mach.virtual_base);
        ZeroMem(Dest, (UINTN)S->size);
        CopyMem(Dest, (UINT8 *)Kernel + S->file_offset, (UINTN)S->file_size);
    }
    FreePool(Kernel); Kernel=NULL;
    if(Root){Root->Close(Root);Root=NULL;}
    /* Staging stays inside the already reserved conventional-memory arena.
     * top_of_kernel_data keeps the snapshot out of the free-page allocator. */
    UINT64 CachePhysical=ALIGN_VALUE(Base+Used,4096);
    UINTN CacheSize=0;
    if(CachePhysical>=Base && CachePhysical-Base<=ArenaSize &&
       B2L_NC_HEADER+B2L_DT_SPACE+sizeof(*Args)+8192<=ArenaSize-(CachePhysical-Base))
        CacheSize=B2lStageNativeCache((VOID*)(UINTN)CachePhysical,B2L_NC_HEADER);
    if(CacheSize){Dt.native_cache_base=CachePhysical;Dt.native_cache_size=CacheSize;}
    UINT64 WifiPhysical=ALIGN_VALUE(CachePhysical+CacheSize,4096);
    if(WifiFirmwareSize){
        if(!b2l_wifi_attachment_valid(WifiFirmwareSize)||WifiPhysical<Base||
           WifiPhysical-Base>ArenaSize||WifiFirmwareSize+B2L_DT_SPACE+sizeof(*Args)+8192>ArenaSize-(WifiPhysical-Base)){
            Status=EFI_BAD_BUFFER_SIZE;goto Fail;
        }
        CopyMem((VOID*)(UINTN)WifiPhysical,WifiFirmware,WifiFirmwareSize);
        Dt.wifi_firmware_base=WifiPhysical;Dt.wifi_firmware_size=WifiFirmwareSize;
        FreePool(WifiFirmware);WifiFirmware=NULL;
        Print(L"B2L: staged private WiFi firmware attachment, %u bytes\r\n",(UINT32)WifiFirmwareSize);
    }
    DtPhysical = ALIGN_VALUE(WifiPhysical+WifiFirmwareSize, 4096);
    B2lTouchHandoff(Dt.touch_status);
    Status=ClaimExtraRam(MemoryMap,&Dt);
    if(EFI_ERROR(Status)){Print(L"Cannot reserve additional RAM: %r\r\n",Status);goto Fail;}
    Print(L"B2L: total owned RAM %lu MiB in %u ranges\r\n",b2l_ram_bytes(Dt.ram,Dt.ram_count)>>20,Dt.ram_count);
    Status = b2l_build_device_tree((VOID *)(UINTN)DtPhysical, B2L_DT_SPACE, &Dt, &DtSize) == 0
             ? EFI_SUCCESS : EFI_BAD_BUFFER_SIZE;
    ZeroMem(Dt.random_seed, sizeof(Dt.random_seed));
    if (EFI_ERROR(Status)) goto Fail;
    ArgsPhysical = ALIGN_VALUE(DtPhysical + DtSize, 4096);
    Args = (VOID *)(UINTN)ArgsPhysical;
    ZeroMem(Args, sizeof(*Args));
    Args->revision = 2; Args->version = 2;
    Args->virtual_base = Mach.virtual_base; Args->physical_base = Base;
    Args->memory_size = ArenaSize; Args->actual_memory_size = b2l_ram_bytes(Dt.ram,Dt.ram_count);
    Args->top_of_kernel_data = ALIGN_VALUE(ArgsPhysical + sizeof(*Args), 4096);
    Args->device_tree = Mach.virtual_base + DtPhysical - Base;
    Args->device_tree_length = (UINT32)DtSize;
    CopyMem(&Args->video, &Dt.video, sizeof(Dt.video));
    /* Bit zero requests a physical framebuffer mapping even after VM init. */
    Args->video.base |= 1;
    AsciiStrCpyS(Args->command_line, sizeof(Args->command_line),
                "-v debug=0x14e serial=3 cpus=8 keepsyms=1 -enable_kprintf_spam "
#if B2L_USERSPACE_BOOT
                "rd=b2l-userdata b2l_root_rw=1 b2l_unsealed_root=1 "
                "b2l_arm64e_compat=1 b2l_pacga_mask=1 b2l_pacga_pair=1 "
                "cs_enforcement_disable=1 launchd_unsecure_cache=1 "
                "b2l_system_log=1 b2l_native_cache=1 b2l_precompiled=1 "
                "b2l_rtc_wait=0 b2l_boot_timing=1 b2l_console_quiet=1 "
                /* b2l_dvfs=1: tables and measured clocks only, no mailbox: the
                 * Mali driver (B2LMali) owns the ACPM mailbox for GPU, memory
                 * and CPU clocks; two clients would race. Mode 1 logs the
                 * FVMAP tables, memory (MIF) included, for standby clocks. */
                /* b2l_ax_seed=0: clear the seeded managed accessibility file,
                 * so Reduce Motion/Transparency and cross-fades follow Settings. */
                "b2l_cache_interactive=1 b2l_ax_seed=0 b2l_dvfs=1 "
                /* S10: the development kernel's interrupt-masked and
                 * preemption-disabled measurements are off, as in release
                 * kernels; boot 30 showed them on every context switch. */
                "interrupt-masked-debug-mode=0 sched_preemption_disable_debug_mode=0 "
                /* Round 141: and the checks Apple's own switch takes out of a
                 * development kernel (docs/kernel-checks.md): a page's whole list
                 * of mappings walked at every unmap, half of the pages an app
                 * frees zeroed, a backtrace for every hold of a process, the
                 * compressor's checksums, the log of device accesses, and the
                 * assertions. 0x31564 keeps the assertions, for a build that
                 * brings up something new. */
                "validation_disables=0x31d64 "
                /* Rebuild MobileGestalt's cache once (the old one is kept), so
                 * what the device tree now says (round 127: the Bluetooth
                 * address, the flash, the cameras) is read. */
                "b2l_mg_refresh=1 "
                /* The GPU translation library is back in backboardd: boot 21,
                 * without it, showed the same glass-bar stripes. The GPU runs
                 * at its 702 MHz top when busy (fork default 433); B2LMali
                 * still drops it above 85 C on the g3d sensor. */
                "b2l_gpu_khz=702000 "
                /* Fork build 0148 scanout from surfaces is untested: copy path. */
                "b2l_scanout=0 "
                /* The fork keeps 136 black rows for the S10+ camera pill; the
                 * S10 hole is small, so iOS keeps the whole panel. */
                "b2l_fb_top_inset=0 "
                /* iOS draws 1179x2556, the iPhone 15/16 geometry (393x852
                 * points at 3x, 31% fewer pixels than the panel); the
                 * framebuffer copy scales it up. UIKit only accepts real iPhone
                 * geometries: 375x792 and 400x844 points (boot 22) got its red
                 * fallback status bar. 1200 wide removed the App Library
                 * stripes but not those in Settings and Maps. */
                "b2l_fb_render_width=1179 b2l_fb_render_height=2556 "
                /* Wi-Fi mode 10 (S10+ branch, 2026-11-10): the halted R4 gets the
                 * private firmware attachment copied to its TCM and read back. A
                 * BOOT without the attachment (every CI image) skips all Wi-Fi
                 * MMIO; scripts/attach-wifi-firmware.py makes the private one.
                 * S10 port, mode 11 (docs/wifi-bringup.md): 360 s after start,
                 * the same download, then the firmware booted with the board
                 * NVRAM from the attachment (B2LFW002) for about 3 s, its shared
                 * area and console read, and the R4 halted again. Mode 12 (boot
                 * 70 booted it in mode 11): also the ring layout it set up for
                 * the host, read only, 2 s more and its console again. Mode 13
                 * (boots 72 and 73 ran mode 12): also the host side of those
                 * rings in phone memory, bus mastering, the hostready and
                 * control doorbells with six posted buffers, 2 s of polling.
                 * Mode 14 (boot 74: the firmware took all six): also one
                 * ioctl, WLC_GET_MAGIC, and 2 s for its answer. Mode 15
                 * (boot 75: it answered 0x14e46c77): also the "ver" and
                 * "cur_etheraddr" iovars, the MAC only compared. Mode 16
                 * (boot 76: the chip's address is not the NVRAM's): also
                 * the attachment's MAC set on the chip and read back.
                 * Mode 17 (boot 77: the chip's MAC already was it): also
                 * WLC_UP, "isup" and the first events; no scan or join.
                 * Mode 18 (boot 78: WLC_UP answered 0, the interface event
                 * came): also one passive scan (listening only, nothing
                 * transmitted), logged as counts, channels and levels.
                 * Mode 19 (boots 79-81: the escan was refused, the firmware
                 * had only "Generic.Min" CLM data and the country "#n"):
                 * first the board's CLM blob from the attachment (B2LFW003)
                 * with "clmload", as DHD loads it, and the country XZ/11.
                 * Mode 20 (boots 82-83: the CLM loaded; with GB 2 networks
                 * at -67/-74 dBm, with IT 2 at -91/-93): the country IT,
                 * the channels the firmware allows, and a second pass.
                 * Mode 21 (boot 84: 37 channels allowed, the same 2
                 * networks in both passes): the firmware's capabilities and
                 * supplicant, then one active scan, the first transmission.
                 * Mode 22 (boots 90-91: 4 networks, no supplicant in the
                 * firmware): the association events on, wsec and wpa_auth
                 * read, and the receive path's buffers posted, nothing sent.
                 * Mode 23: the join of the network the private record names
                 * (B2LFW004), the 4-way handshake on the host, a DHCP probe.
                 * Mode 25 (round 110): the link kept and served as en0.
                 * Mode 26 (round 111): the radio given to iOS's Wi-Fi
                 * (wifid, Settings), the private record's network first. */
                "b2l_wifi_diag=26 "
                /* Round 103: the record's network on 5 GHz (wl0 of the RSDB
                 * chip) rather than 2.4 GHz (wl1), where boots 97-102 got
                 * message 1 counted undecryptable. */
                "b2l_wifi_band=5 "
                /* Round 103 (the user's request): the Wi-Fi run a minute after
                 * start instead of 360 s. Round 128 (again the user's): 30 s,
                 * the least the kernel takes. The wait was for a test window
                 * that is gone; what is left to keep clear of is the memory
                 * clock, set at seconds 20 to 28 (a change of it while the
                 * chip writes into memory was boot 112's suspect), and the
                 * run begins at second 48. Bluetooth follows Wi-Fi. */
                "b2l_wifi_defer=30 "
                /* The rear flashlight (S2MPB02, the S9's chip): boot 100 lit it
                 * (b2l_torch=2); from round 101 the bus and the chip are only
                 * read, so the LED does not light at every boot (B2LTorch.cpp).
                 * Round 126: 3, the chip set up as Android does and left dark,
                 * for Control Center's flashlight (/dev/hakios-torch). */
                "b2l_torch=3 "
                /* Round 136: once a boot, 200 s after the window server
                 * starts, a few seconds of passes over a panel-size target
                 * that say what a layer costs (userspace/b2l-mtltest.c,
                 * "bench:"). 0 or absent: not run. */
                "b2l_gpu_bench=1 "
                /* Round 115: the USB port in iOS as a serial port with the
                 * log and a small console (bsd/dev/b2l_usb_gadget.c); 0 off. */
                "b2l_usb=5 "
                /* S10 port: no b2l_recovery_after any more (boot 85, the
                 * user's request): the phone stays in iOS; both volume keys
                 * held for 3 s sync the log and restart into TWRP
                 * (B2LInput.cpp, B2LPower.cpp). */
                /* Metal M1 (docs/metal-on-panfrost.md): B2LMali publishes an
                 * IOAcceleratorES naming the B2LMetal plug-in, and backboardd's
                 * library asks Metal for its device in a child process 60 s
                 * after start ("mtl M1:"). Level 1 shows the device to that
                 * child only: Core Animation stays on OpenGL ES. The M0 sweep
                 * (b2l_mtl_sweep=1) is done and off. M3 (boot 81: Core
                 * Animation's CARenderer drew its layers on Metal): level 2
                 * also shows it to backboardd, so the lock screen and home
                 * screen are drawn by Metal; a backboardd started again in the
                 * same boot is not shown it and draws with OpenGL ES. */
                "b2l_metal=2 "
                /* Round 104's test (b2l_nodemote=uber_fragment: RenderBox's
                 * shader translated without its discards) is over, round 129:
                 * the discards were not why the widgets stayed empty (their
                 * jobs failed: boots 121, 127 and 129), and a widget drawn
                 * without them has no shapes. The argument still works. */
                /* Round 136: the PC sampler and the stack sampler (boot 91) are
                 * off; they are asked for with "b2l_pcs=1 b2l_stack=1
                 * b2l_pcs_app=backboardd b2l_stack_thread=coreanimation.display"
                 * (b2l_persistent_log.c). The stack sampler stopped the window
                 * server's drawing thread fifty times a second. */
                /* S10: the per-syscall/IPC boundary diagnostics are off in
                 * the working system. With b2l_diag=1 every system call of
                 * backboardd, SpringBoard and Settings went through them, and
                 * those three ran with CG_CONTEXT_SHOW_BACKTRACE=1. */
                "b2l_diag=0 "
#else
                "rd=b2l-diagnostic b2l_root_rw=0 b2l_system_log=0 b2l_native_cache=0 "
                "b2l_diag=1 "
#endif
                "b2l_userspace_bootstrap=0 exception_log_max_pid=4096");
    Entry = Base + Mach.entry - Mach.virtual_base;
    if(Kernel){FreePool(Kernel); Kernel = NULL;}
    if (Root) { Root->Close(Root); Root = NULL; }
    Status = gBS->HandleProtocol(ImageHandle, &gEfiLoadedImageProtocolGuid, (VOID **)&Image);
    if (EFI_ERROR(Status)) goto Fail;
    __asm__ volatile("mov %0, sp" : "=r"(Stack));
    if (!IdentityRange((UINTN)Image->ImageBase, Image->ImageSize) ||
        !IdentityRange(Stack & ~4095ULL, 4096) ||
        !IdentityRange(Base, Args->top_of_kernel_data - Base)) {
        Print(L"Refusing non-identity firmware mapping before MMU-off handoff.\r\n");
        Status = EFI_UNSUPPORTED; goto Fail;
    }
    Status = gBS->SetWatchdogTimer(0, 0, 0, NULL);
    if (EFI_ERROR(Status)) goto Fail;
    Print(L"XNU entry PA 0x%lx, boot_args PA 0x%lx, RAM 0x%lx + %lu MiB\r\n", Entry, ArgsPhysical, Base, ArenaSize/(1024*1024));
    Print(L"GOP %lux%lu, CNTFRQ %u Hz; exiting EFI Boot Services.\r\n",
          Dt.video.width, Dt.video.height, Dt.counter_frequency);
    ZeroMem(&Handoff,sizeof(Handoff));
    Handoff.kernel_start=Base; Handoff.kernel_end=Args->top_of_kernel_data;
    Handoff.image_start=(UINTN)Image->ImageBase; Handoff.image_end=Handoff.image_start+Image->ImageSize;
    Handoff.stack_start=Stack-16384; Handoff.stack_end=Stack+4096;
    if(!IdentityRange(Handoff.stack_start,Handoff.stack_end-Handoff.stack_start)) {
        Status=EFI_UNSUPPORTED; goto Fail;
    }
    B2lProgressPrepare(Dt.video.base,Dt.video.row_bytes,Dt.video.width,Dt.video.height,&Handoff);
    /* No console, allocation, protocol or other boot-service calls after the
     * first ExitBootServices attempt. Firmware may invalidate the map key. */
    for (Attempt = 0; Attempt < 8; ++Attempt) {
        MapSize = B2L_MAP_SPACE;
        Status = gBS->GetMemoryMap(&MapSize, MemoryMap, &MapKey, &DescSize, &DescVersion);
        if (EFI_ERROR(Status)) { B2lProgressSet(&Handoff,0,0x00ff0000); CpuDeadLoop(); }
        if(b2l_validate_owned_ram(MemoryMap,MapSize,DescSize,Dt.ram,Dt.ram_count) ||
            b2l_validate_arena(MemoryMap,MapSize,DescSize,Base,ArenaSize,2) ||
            b2l_validate_secondary(MemoryMap,MapSize,DescSize,SecondaryAllocation,EfiLoaderCode)) {
            B2lProgressSet(&Handoff,0,0x00ff0000); CpuDeadLoop();
        }
        B2lProgressSet(&Handoff,0,0x0000ff00);
        B2lProgressSet(&Handoff,1,0x00ffff00);
        Status = gBS->ExitBootServices(ImageHandle, MapKey);
        if (!EFI_ERROR(Status)) {
            B2lProgressSet(&Handoff,1,0x0000ff00);
            B2LXnuHandoff(Entry, ArgsPhysical, &Handoff);
            CpuDeadLoop();
        }
        B2lProgressSet(&Handoff,1,0x00ff0000);
        if (Status != EFI_INVALID_PARAMETER) CpuDeadLoop();
    }
    CpuDeadLoop();
    return EFI_ABORTED;
Fail:
    ZeroMem(Dt.random_seed, sizeof(Dt.random_seed));
    if (Root) Root->Close(Root);
    if (Kernel) FreePool(Kernel);
    if (WifiFirmware) FreePool(WifiFirmware);
    if (MemoryMap) FreePool(MemoryMap);
    for(unsigned i=0;i<Dt.ram_count;i++)if(Dt.ram[i].base!=Allocation)gBS->FreePages(Dt.ram[i].base,EFI_SIZE_TO_PAGES(Dt.ram[i].size));
    if (Allocation) gBS->FreePages(Allocation, Pages);
    if (SecondaryAllocation) gBS->FreePages(SecondaryAllocation, 4);
    return Status;
}

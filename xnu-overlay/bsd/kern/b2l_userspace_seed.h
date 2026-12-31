/* SPDX-License-Identifier: BSD-2-Clause
 * Opt-in publication of the owned native migration launcher. Existing files
 * must match exactly; a synced executable is published before its launch job.
 */
#include <pexpert/pexpert.h>
#include "b2l_userspace_payload.h"
/* S10 port: Metal M1, read by B2LMali for its IOAcceleratorES (NULL: no plug-in). */
const char *b2l_metal_plugin_name(void);
/* Round 177: where the two headers below put what they carry, so that it can be given back (b2l_payload_give_back). In
 * __DATA only because __TEXT is mapped in pieces that cannot be written through. */
#define B2L_PAYLOAD __attribute__((section("__DATA,__b2l_payload")))
/* Written by prepare-xnu.sh: the library from build-gpu-library.py, or a stub
 * defining B2L_HAS_GPU_UI_PAYLOAD 0. */
#include "b2l_gpu_payload.h"
#ifndef B2L_HAS_GPU_UI_PAYLOAD
#define B2L_HAS_GPU_UI_PAYLOAD 1
#endif
#if defined(B2L_HAS_USERSPACE_PAYLOAD) && !B2L_HAS_USERSPACE_PAYLOAD
#define B2L_SEED_APPS 0
/* Kernel/console trials contain no iOS cache or migration executable. */
int b2l_apps_cache_is_ready(void) { return 0; }
#else
#define B2L_SEED_APPS 1
#endif
#if B2L_SEED_APPS || B2L_HAS_GPU_UI_PAYLOAD
#include "b2l_apps_payload_compare.h"
#if B2L_SEED_APPS
static int b2l_apps_cache_ready;
int b2l_apps_cache_is_ready(void){return b2l_apps_cache_ready;}
#else
/* S10 kernel-only build with the GPU library: no owned executable exists, so
 * the native-rewrite comparison below never applies. */
static const unsigned char b2l_apps_executable[1];
#endif
static int b2l_apps_directory(const char *path,vfs_context_t ctx)
{
    struct nameidata nd;struct vnode_attr va;vnode_t vp=NULL;
    NDINIT(&nd,CREATE,OP_MKDIR,LOCKPARENT,UIO_SYSSPACE,CAST_USER_ADDR_T(path),ctx);
    nd.ni_flag|=NAMEI_NOFOLLOW_ANY;nd.ni_cnd.cn_flags|=WILLBEDIR;
    int error=namei(&nd);if(error)return error;
    if(!root_type(nd.ni_dvp,VDIR)){error=EXDEV;goto out;}
    if(nd.ni_vp){
        VATTR_INIT(&va);VATTR_WANTED(&va,va_uid);VATTR_WANTED(&va,va_mode);
        error=root_type(nd.ni_vp,VDIR)?vnode_getattr(nd.ni_vp,&va,ctx):ENOTDIR;
        if(!error&&(!VATTR_IS_SUPPORTED(&va,va_uid)||!VATTR_IS_SUPPORTED(&va,va_mode)||va.va_uid||(va.va_mode&0022)))error=EPERM;
        goto out;
    }
    VATTR_INIT(&va);VATTR_SET(&va,va_type,VDIR);VATTR_SET(&va,va_mode,0755);
    VATTR_SET(&va,va_uid,0);VATTR_SET(&va,va_gid,0);
    error=vn_mkdir(nd.ni_dvp,&vp,&nd,&va,ctx);
    if(!error){
        vnode_update_identity(vp,nd.ni_dvp,nd.ni_cnd.cn_nameptr,nd.ni_cnd.cn_namelen,nd.ni_cnd.cn_hash,VNODE_UPDATE_NAME|VNODE_UPDATE_PARENT);
        error=VNOP_FSYNC(vp,MNT_WAIT,ctx);if(!error)error=VNOP_FSYNC(nd.ni_dvp,MNT_WAIT,ctx);
    }
    if(vp)vnode_put(vp);
out:lookup_done(&nd);return error;
}
static int b2l_apps_sync_payload(vnode_t vp,const unsigned char *data,size_t bytes,
    unsigned mode,bool writing,vfs_context_t ctx)
{
    if(!bytes||bytes>4*1024*1024||!root_type(vp,VREG))return EINVAL;
    struct vnode_attr va;VATTR_INIT(&va);
    VATTR_WANTED(&va,va_uid);VATTR_WANTED(&va,va_mode);VATTR_WANTED(&va,va_nlink);VATTR_WANTED(&va,va_data_size);
    int error=vnode_getattr(vp,&va,ctx);if(error)return error;
    if(!VATTR_IS_SUPPORTED(&va,va_uid)||!VATTR_IS_SUPPORTED(&va,va_mode)||!VATTR_IS_SUPPORTED(&va,va_nlink)||!VATTR_IS_SUPPORTED(&va,va_data_size)||
       va.va_uid||(va.va_mode&0777)!=mode||va.va_nlink<1||va.va_nlink>(writing?1:2)||va.va_data_size<0||
       (uint64_t)va.va_data_size>bytes||(!writing&&(uint64_t)va.va_data_size!=bytes))return EINVAL;
    unsigned char check[256];size_t size=(size_t)va.va_data_size;
    for(size_t offset=0;offset<size;){
        size_t n=size-offset;if(n>sizeof(check))n=sizeof(check);int resid=0;
        error=vn_rdwr(UIO_READ,vp,(caddr_t)check,(int)n,(off_t)offset,UIO_SYSSPACE,0,kauth_cred_get(),&resid,current_proc());
        if(error||resid||!b2l_apps_payload_equal(data,bytes,offset,check,n,
            !writing&&mode==0755&&data==b2l_apps_executable))return error?error:EIO;
        offset+=n;
    }
    if(!writing)return 0;
    for(size_t offset=size;offset<bytes;){
        size_t n=bytes-offset;if(n>4096)n=4096;int resid=0;
        error=vn_rdwr(UIO_WRITE,vp,(caddr_t)data+offset,(int)n,(off_t)offset,UIO_SYSSPACE,IO_SYNC,kauth_cred_get(),&resid,current_proc());
        if(error||resid)return error?error:EIO;offset+=n;
    }
    error=VNOP_FSYNC(vp,MNT_WAIT,ctx);if(error)return error;
    return b2l_apps_sync_payload(vp,data,bytes,mode,false,ctx);
}
static int b2l_apps_publish(const char *final,const char *staging,const unsigned char *data,size_t bytes,unsigned mode,vfs_context_t ctx)
{
    vnode_t vp=NULL;int error=vnode_lookup(final,VNODE_LOOKUP_NOFOLLOW_ANY,&vp,ctx);
    if(!error){error=b2l_apps_sync_payload(vp,data,bytes,mode,false,ctx);vnode_put(vp);return error;}
    if(error!=ENOENT)return error;
    error=vnode_open(staging,FREAD|FWRITE|O_CREAT,mode,VNODE_LOOKUP_NOFOLLOW_ANY,&vp,ctx);
    if(error)return error;
    error=b2l_apps_sync_payload(vp,data,bytes,mode,true,ctx);
    if(!error){
        struct nameidata nd;NDINIT(&nd,CREATE,OP_LINK,LOCKPARENT,UIO_SYSSPACE,CAST_USER_ADDR_T(final),ctx);nd.ni_flag|=NAMEI_NOFOLLOW_ANY;
        error=namei(&nd);
        if(!error){
            if(nd.ni_vp)error=EEXIST;
            else if(!root_type(nd.ni_dvp,VDIR))error=EXDEV;
            else {error=VNOP_LINK(vp,nd.ni_dvp,&nd.ni_cnd,ctx);if(!error)error=VNOP_FSYNC(nd.ni_dvp,MNT_WAIT,ctx);}
            lookup_done(&nd);
        }
    }
    int close_error=vnode_close(vp,FREAD|FWRITE,ctx);return error?error:close_error;
}
#endif /* B2L_SEED_APPS || B2L_HAS_GPU_UI_PAYLOAD */
#if B2L_HAS_GPU_UI_PAYLOAD
/* GPU translation layer: its name carries its hash, so a new build is a new
 * file and the existing-files-must-match rule above still holds. A failure
 * here leaves backboardd unchanged and nothing else affected.
 * S10: published on its own, not only after the userspace bootstrap. */
static int b2l_gpu_ui_ready;
int b2l_gpu_ui_is_ready(void){return b2l_gpu_ui_ready;}
const char b2l_gpu_ui_setting[]="DYLD_INSERT_LIBRARIES=" B2L_GPU_UI_LIBRARY;
/* S10 port: the keyboard relief library for every app (userspace/b2l-kbd.c),
 * published in /usr/lib with the GPU library; b2l_kbd=0 leaves it out. */
static int b2l_kbd_ready,b2l_kbd_published;
int b2l_kbd_is_ready(void){return b2l_kbd_ready;}
/* Round 123: the library goes into every app, so a mistake in it ends every app
 * (build 115), and they start again without an end. Two ways out that need no new
 * BOOT image: it is left out by itself when one app starts again and again, and the USB
 * console's "library on|off". Both until the next boot. */
#include "b2l_kbd_guard.h"
void b2l_kbd_set(int on){b2l_kbd_ready=on&&b2l_kbd_published;}
int b2l_kbd_may_start(const char *path)
{
    struct timeval now;microuptime(&now);
    if(!b2l_kbd_burst(path,(uint64_t)now.tv_sec*1000+(uint64_t)now.tv_usec/1000))return 1;
    if(b2l_kbd_ready)printf("B2L KBD: %.90s started %d times in %d s: the library is left out until the next boot\n",
        path,B2L_KBD_BURST,B2L_KBD_BURST_MS/1000);
    b2l_kbd_ready=0;return 0;
}
#ifdef B2L_HAS_KBD_PAYLOAD
const char b2l_kbd_setting[]="DYLD_INSERT_LIBRARIES=" B2L_KBD_LIBRARY;
#else
const char b2l_kbd_setting[]="";
#endif
/* Round 126: the libraries of the phone's devices, each for the system programs
 * b2l_device_paths.h names and given to them by b2l_exec_devices.h.
 * - Bluetooth (userspace/b2l-bluetool.c): bluetoothd and BlueTool; b2l_bt_ios=0
 *   leaves it out, and bluetoothd is then as it was (it ends without a platform).
 * - the camera and the flashlight (userspace/camera27): cameracaptured;
 *   b2l_cam_ios=0 leaves it out.
 * - round 130, the software HEVC encoder (userspace/b2l-vtenc.c): videocodecd;
 *   b2l_vtenc=0 leaves it out, and no 'hvc1' encoder exists then, as before.
 *   Round 146: airplayd too, where it is the encoder of CarPlay's picture.
 * - round 144, the stand-in for gpsd (userspace/gnss27): /usr/libexec/gpsd;
 *   b2l_gnss_ios=0 leaves it out, and Apple's then runs, without a receiver.
 * - round 153, the installer of .ipa files (userspace/ipa27): installd, and
 *   SpringBoard, whose library of the apps loads it; b2l_ipa=0 leaves it out.
 * - round 177, the reader of NFC tags (userspace/nfc27): nfcd, but with
 *   b2l_nfc=0 to 2, and only with the chip's device there (bsd/dev/b2l_nfc.c).
 * And the devices those and the audio plug-in talk to (b2l_hakios_dev.h).
 * Like the others, a file whose name carries its hash. */
static int b2l_bt_tool_ready,b2l_cam_ready,b2l_vtenc_ready,b2l_gnss_ready,b2l_ipa_ready,b2l_nfc_ready;
int b2l_bt_tool_is_ready(void){return b2l_bt_tool_ready;}
int b2l_cam_is_ready(void){return b2l_cam_ready;}
int b2l_vtenc_is_ready(void){return b2l_vtenc_ready;}
int b2l_gnss_is_ready(void){return b2l_gnss_ready;}
int b2l_ipa_is_ready(void){return b2l_ipa_ready;}
int b2l_nfc_is_ready(void){return b2l_nfc_ready;}
extern int b2l_nfc_reads(void);
#ifdef B2L_HAS_NFC_PAYLOAD
const char b2l_nfc_setting[]="DYLD_INSERT_LIBRARIES=" B2L_NFC_LIBRARY;
#else
const char b2l_nfc_setting[]="";
#endif
#ifdef B2L_HAS_IPA_PAYLOAD
const char b2l_ipa_setting[]="DYLD_INSERT_LIBRARIES=" B2L_IPA_LIBRARY;
#else
const char b2l_ipa_setting[]="";
#endif
#ifdef B2L_HAS_GNSS_PAYLOAD
const char b2l_gnss_setting[]="DYLD_INSERT_LIBRARIES=" B2L_GNSS_LIBRARY;
#else
const char b2l_gnss_setting[]="";
#endif
#ifdef B2L_HAS_VTENC_PAYLOAD
const char b2l_vtenc_setting[]="DYLD_INSERT_LIBRARIES=" B2L_VTENC_LIBRARY;
#else
const char b2l_vtenc_setting[]="";
#endif
#ifdef B2L_HAS_BT_PAYLOAD
const char b2l_bt_tool_setting[]="DYLD_INSERT_LIBRARIES=" B2L_BT_TOOL_LIBRARY;
#else
const char b2l_bt_tool_setting[]="";
#endif
#ifdef B2L_HAS_CAM_PAYLOAD
const char b2l_cam_setting[]="DYLD_INSERT_LIBRARIES=" B2L_CAM_LIBRARY;
#else
const char b2l_cam_setting[]="";
#endif
#include "b2l_hakios_dev.h"
#include "b2l_mic_dev.h"
static void b2l_devices_publish(vfs_context_t ctx)
{
    b2l_hakios_seed(ctx);   /* /dev/hakios-audio, -torch, -camera and the audio plug-in */
#ifdef B2L_HAS_BT_PAYLOAD
    int bt=1;PE_parse_boot_argn("b2l_bt_ios",&bt,sizeof(bt));
    if(bt==1&&!b2l_bt_tool_ready){
        int error=b2l_apps_directory("/usr/local",ctx);
        if(!error)error=b2l_apps_directory("/usr/local/lib",ctx);
        if(!error)error=b2l_apps_publish(B2L_BT_TOOL_LIBRARY,B2L_BT_TOOL_STAGING,b2l_bt_tool_library,sizeof(b2l_bt_tool_library),0755,ctx);
        if(!error)error=VFS_SYNC(vnode_mount(rootvnode),MNT_WAIT,ctx);
        if(!error)b2l_bt_tool_ready=1;
        printf("B2L BLUETOOTH SEED: %s publication error=%d bytes=%lu\n",B2L_BT_TOOL_LIBRARY,error,(unsigned long)sizeof(b2l_bt_tool_library));
    }
#endif
#ifdef B2L_HAS_CAM_PAYLOAD
    int cam=1;PE_parse_boot_argn("b2l_cam_ios",&cam,sizeof(cam));
    if(cam==1&&!b2l_cam_ready){
        int error=b2l_apps_directory("/usr/local",ctx);
        if(!error)error=b2l_apps_directory("/usr/local/lib",ctx);
        if(!error)error=b2l_apps_publish(B2L_CAM_LIBRARY,B2L_CAM_STAGING,b2l_cam_library,sizeof(b2l_cam_library),0755,ctx);
        if(!error)error=VFS_SYNC(vnode_mount(rootvnode),MNT_WAIT,ctx);
        if(!error)b2l_cam_ready=1;
        printf("B2L CAMERA SEED: %s publication error=%d bytes=%lu\n",B2L_CAM_LIBRARY,error,(unsigned long)sizeof(b2l_cam_library));
    }
#endif
#ifdef B2L_HAS_VTENC_PAYLOAD
    int vtenc=1;PE_parse_boot_argn("b2l_vtenc",&vtenc,sizeof(vtenc));
    if(vtenc==1&&!b2l_vtenc_ready){
        int error=b2l_apps_directory("/usr/local",ctx);
        if(!error)error=b2l_apps_directory("/usr/local/lib",ctx);
        if(!error)error=b2l_apps_publish(B2L_VTENC_LIBRARY,B2L_VTENC_STAGING,b2l_vtenc_library,sizeof(b2l_vtenc_library),0755,ctx);
        if(!error)error=VFS_SYNC(vnode_mount(rootvnode),MNT_WAIT,ctx);
        if(!error)b2l_vtenc_ready=1;
        printf("B2L VTENC SEED: %s publication error=%d bytes=%lu\n",B2L_VTENC_LIBRARY,error,(unsigned long)sizeof(b2l_vtenc_library));
    }
#endif
#ifdef B2L_HAS_GNSS_PAYLOAD
    int gnss=1;PE_parse_boot_argn("b2l_gnss_ios",&gnss,sizeof(gnss));
    if(gnss==1&&!b2l_gnss_ready){
        int error=b2l_apps_directory("/usr/local",ctx);
        if(!error)error=b2l_apps_directory("/usr/local/lib",ctx);
        if(!error)error=b2l_apps_publish(B2L_GNSS_LIBRARY,B2L_GNSS_STAGING,b2l_gnss_library,sizeof(b2l_gnss_library),0755,ctx);
        if(!error)error=VFS_SYNC(vnode_mount(rootvnode),MNT_WAIT,ctx);
        if(!error)b2l_gnss_ready=1;
        printf("B2L LOCATION SEED: %s publication error=%d bytes=%lu\n",B2L_GNSS_LIBRARY,error,(unsigned long)sizeof(b2l_gnss_library));
    }
#endif
#ifdef B2L_HAS_IPA_PAYLOAD
    int ipa=1;PE_parse_boot_argn("b2l_ipa",&ipa,sizeof(ipa));
    if(ipa==1&&!b2l_ipa_ready){
        int error=b2l_apps_directory("/usr/local",ctx);
        if(!error)error=b2l_apps_directory("/usr/local/lib",ctx);
        if(!error)error=b2l_apps_publish(B2L_IPA_LIBRARY,B2L_IPA_STAGING,b2l_ipa_library,sizeof(b2l_ipa_library),0755,ctx);
        if(!error)error=VFS_SYNC(vnode_mount(rootvnode),MNT_WAIT,ctx);
        if(!error)b2l_ipa_ready=1;
        printf("B2L IPA SEED: %s publication error=%d bytes=%lu\n",B2L_IPA_LIBRARY,error,(unsigned long)sizeof(b2l_ipa_library));
    }
#endif
#ifdef B2L_HAS_NFC_PAYLOAD
    if(b2l_nfc_reads()&&!b2l_nfc_ready){
        int error=b2l_apps_directory("/usr/local",ctx);
        if(!error)error=b2l_apps_directory("/usr/local/lib",ctx);
        if(!error)error=b2l_apps_publish(B2L_NFC_LIBRARY,B2L_NFC_STAGING,b2l_nfc_library,sizeof(b2l_nfc_library),0755,ctx);
        if(!error)error=VFS_SYNC(vnode_mount(rootvnode),MNT_WAIT,ctx);
        if(!error)b2l_nfc_ready=1;
        printf("B2L NFC SEED: %s publication error=%d bytes=%lu\n",B2L_NFC_LIBRARY,error,(unsigned long)sizeof(b2l_nfc_library));
    }
#endif
}
static void b2l_gpu_ui_publish(vfs_context_t ctx)
{
    int enabled=1;PE_parse_boot_argn("b2l_gpu_ui",&enabled,sizeof(enabled));
    if(enabled!=1||b2l_gpu_ui_ready)return;
    if(!b2l_amfi_active()||!rootvnode||vfs_isrdonly(vnode_mount(rootvnode))||
       !b2l_root_fs(vnode_mount(rootvnode))){
        printf("B2L GPU UI: library not published, root not a writable volume of ours\n");
        return;
    }
    int error=b2l_apps_directory("/usr/local",ctx);
    if(!error)error=b2l_apps_directory("/usr/local/lib",ctx);
    if(!error)error=b2l_apps_publish(B2L_GPU_UI_LIBRARY,B2L_GPU_UI_STAGING,b2l_gpu_library,sizeof(b2l_gpu_library),0755,ctx);
    if(!error)error=VFS_SYNC(vnode_mount(rootvnode),MNT_WAIT,ctx);
    if(!error)b2l_gpu_ui_ready=1;
    printf("B2L GPU UI: library publication error=%d bytes=%lu\n",error,(unsigned long)sizeof(b2l_gpu_library));
    b2l_devices_publish(ctx);   /* round 126: on the same writable HFS root, whatever became of the library above */
#ifdef B2L_HAS_KBD_PAYLOAD
    int kbd=1;PE_parse_boot_argn("b2l_kbd",&kbd,sizeof(kbd));
    if(!error&&kbd==1){
        error=b2l_apps_publish(B2L_KBD_LIBRARY,B2L_KBD_STAGING,b2l_kbd_library,sizeof(b2l_kbd_library),0755,ctx);
        if(!error)error=VFS_SYNC(vnode_mount(rootvnode),MNT_WAIT,ctx);
        if(!error)b2l_kbd_ready=b2l_kbd_published=1;
        printf("B2L KBD: %s publication error=%d bytes=%lu\n",B2L_KBD_LIBRARY,error,(unsigned long)sizeof(b2l_kbd_library));
    }
#endif
#ifdef B2L_HAS_METAL_PAYLOAD
    /* S10 port: Metal M1 (docs/metal-on-panfrost.md). The plug-in Metal loads
     * when B2LMali's IOAcceleratorES names it (boot argument b2l_metal >= 1):
     * a bundle whose name carries its hash, so the existing-files-must-match
     * rule holds from one build to the next. */
    int metal=0;PE_parse_boot_argn("b2l_metal",&metal,sizeof(metal));
    if(metal>=1){
        int merror=b2l_apps_directory("/System/Library/Extensions",ctx);
        if(!merror)merror=b2l_apps_directory(B2L_METAL_BUNDLE_DIR,ctx);
        if(!merror)merror=b2l_apps_publish(B2L_METAL_BUNDLE_DIR "/Info.plist",B2L_METAL_BUNDLE_DIR "/.Info.plist",
            b2l_metal_plist,sizeof(b2l_metal_plist),0644,ctx);
        if(!merror)merror=b2l_apps_publish(B2L_METAL_BUNDLE_DIR "/B2LMetal",B2L_METAL_BUNDLE_DIR "/.B2LMetal",
            b2l_metal_executable,sizeof(b2l_metal_executable),0755,ctx);
        if(!merror)merror=VFS_SYNC(vnode_mount(rootvnode),MNT_WAIT,ctx);
        printf("B2L METAL: %s publication error=%d bytes=%lu\n",B2L_METAL_BUNDLE_DIR,merror,
            (unsigned long)sizeof(b2l_metal_executable));
    }
#endif
}
#ifdef B2L_HAS_METAL_PAYLOAD
const char *b2l_metal_plugin_name(void){return B2L_METAL_PLUGIN_NAME;}
#else
const char *b2l_metal_plugin_name(void){return NULL;}
#endif
#else
int b2l_gpu_ui_is_ready(void){return 0;}
const char b2l_gpu_ui_setting[]="";
int b2l_kbd_is_ready(void){return 0;}
const char b2l_kbd_setting[]="";
const char *b2l_metal_plugin_name(void){return NULL;}
int b2l_bt_tool_is_ready(void){return 0;}
const char b2l_bt_tool_setting[]="";
int b2l_cam_is_ready(void){return 0;}
const char b2l_cam_setting[]="";
int b2l_vtenc_is_ready(void){return 0;}
const char b2l_vtenc_setting[]="";
int b2l_gnss_is_ready(void){return 0;}
const char b2l_gnss_setting[]="";
int b2l_ipa_is_ready(void){return 0;}
int b2l_nfc_is_ready(void){return 0;}
const char b2l_nfc_setting[]="";
const char b2l_ipa_setting[]="";
#endif /* B2L_HAS_GPU_UI_PAYLOAD */
/* S10 port: Mesa for iOS beside the GPU library (b2l_mesa_seed.h). */
#if B2L_SEED_APPS || B2L_HAS_GPU_UI_PAYLOAD
#include "b2l_mesa_seed.h"
#else
#define B2L_HAS_MESA_PAYLOAD 0
#endif
/* Round 154: before launchd, and so before any key, numbers from the chip's own generator (b2l_random_seed.h). */
static uint64_t b2l_trng_call(uint64_t what,uint32_t halves[2])
{
    register uint64_t x0 __asm__("x0")=0x82001012;
    register uint64_t x1 __asm__("x1")=what;
    register uint64_t x2 __asm__("x2")=0;
    register uint64_t x3 __asm__("x3")=0;
    __asm__ volatile("smc #0":"+r"(x0),"+r"(x1),"+r"(x2),"+r"(x3)::
        "x4","x5","x6","x7","x8","x9","x10","x11","x12","x13","x14","x15","x16","x17","memory");
    halves[0]=(uint32_t)x2;halves[1]=(uint32_t)x3;
    /* its answer has 32 bits: "no such call" is -1 in either width */
    return (uint32_t)x0;
}
#define B2L_TRNG_CALL(what,halves) b2l_trng_call(what,halves)
#define B2L_TRNG_REST(us) delay(us)
#define B2L_TRNG_COUNTER() mach_absolute_time()
#include "b2l_random_seed.h"
static bool b2l_trng_wanted(void)
{uint32_t asked=1;PE_parse_boot_argn("b2l_trng",&asked,sizeof(asked));return asked!=0;}
#if !B2L_SEED_APPS
static void b2l_userspace_before_init(void)
{
    b2l_random_seed(b2l_trng_wanted());
#if B2L_HAS_GPU_UI_PAYLOAD
    b2l_gpu_ui_publish(vfs_context_current());
#endif
#if B2L_HAS_MESA_PAYLOAD
    b2l_mesa_publish(vfs_context_current());
#endif
    printf("B2L: kernel-only build; userspace bootstrap unavailable\n");
}
#else
#include "b2l_profile_cache.h"
static void b2l_userspace_before_init(void)
{
    b2l_random_seed(b2l_trng_wanted());
#if B2L_HAS_GPU_UI_PAYLOAD
    b2l_gpu_ui_publish(vfs_context_current());
#endif
#if B2L_HAS_MESA_PAYLOAD
    b2l_mesa_publish(vfs_context_current());
#endif
    int requested=0;PE_parse_boot_argn("b2l_userspace_bootstrap",&requested,sizeof(requested));
    if(requested!=1||!b2l_amfi_active()||!rootvnode||vfs_isrdonly(vnode_mount(rootvnode))||!b2l_root_fs(vnode_mount(rootvnode)))return;
    vfs_context_t ctx=vfs_context_current();int error=b2l_profile_cache_refresh(ctx);
    printf("B2L PROFILE: MobileGestalt refresh error=%d\n",error);
    error=0;
    static const char *const dirs[]={"/usr/local","/usr/local/libexec","/System/Library/LaunchDaemons","/private/var/db"};
    for(unsigned i=0;i<sizeof(dirs)/sizeof(dirs[0]);i++)if((error=b2l_apps_directory(dirs[i],ctx)))goto out;
    error=b2l_apps_publish("/usr/local/libexec/b2l-system-app-bootstrap-v2","/usr/local/libexec/.b2l-system-app-bootstrap-v2",b2l_apps_executable,sizeof(b2l_apps_executable),0755,ctx);
    if(error)goto out;
    error=b2l_apps_publish("/System/Library/LaunchDaemons/dev.b2l.system-app-bootstrap-v2.plist","/System/Library/LaunchDaemons/.b2l-system-app-bootstrap-v2.plist",b2l_apps_job,sizeof(b2l_apps_job),0644,ctx);
    if(error)goto out;
    error=b2l_apps_publish("/private/var/db/b2l-launchd-bootstrap-v3.plist","/private/var/db/.b2l-launchd-bootstrap-v3",b2l_apps_launch_cache,sizeof(b2l_apps_launch_cache),0644,ctx);
    if(!error)error=VFS_SYNC(vnode_mount(rootvnode),MNT_WAIT,ctx);
    if(!error)b2l_apps_cache_ready=1;
out:printf("B2L APPS: native migration bootstrap publication error=%d\n",error);
}
#endif
/* Round 177: the libraries are on the disk by now, and nobody reads the kernel's copy again: 5.5 MB for the programs, for as long
 * as the phone is on (osfmk/arm64/machine_routines.c, patch 0115; b2l_static_free=0 leaves it). */
static void b2l_payload_give_back(void)
{
#if B2L_HAS_GPU_UI_PAYLOAD || B2L_HAS_MESA_PAYLOAD
    extern const unsigned char first[] __asm("section$start$__DATA$__b2l_payload");
    extern const unsigned char last[] __asm("section$end$__DATA$__b2l_payload");
    extern void b2l_static_mfree(vm_offset_t,vm_size_t,const char *);
    b2l_static_mfree((vm_offset_t)first,(vm_size_t)((vm_offset_t)last-(vm_offset_t)first),"copies of the libraries");
#endif
}
#if B2L_HAS_GPU_UI_PAYLOAD && B2L_HAS_MESA_PAYLOAD
/* Round 177: the libraries of the builds before the last one, taken away some at a time (b2l_old_copies.h). */
#include "b2l_old_copies.h"
static void b2l_old_copies_start(void)
{
    static const char *mine[B2L_OLD_KINDS];     /* in the order of b2l_old_kinds */
    static const char *const paths[]={B2L_MESA_LIBRARY,B2L_GPU_UI_LIBRARY,B2L_BT_TOOL_LIBRARY,B2L_CAM_LIBRARY,B2L_VTENC_LIBRARY,B2L_IPA_LIBRARY,B2L_GNSS_LIBRARY,B2L_NFC_LIBRARY};
    _Static_assert(sizeof(paths)/sizeof(paths[0])==B2L_OLD_KINDS,"one for each kind");
    for(unsigned k=0;k<B2L_OLD_KINDS;k++)mine[k]=b2l_old_tag_of(paths[k]);
    b2l_old_start(mine);
}
#else
static void b2l_old_copies_start(void){}
#endif

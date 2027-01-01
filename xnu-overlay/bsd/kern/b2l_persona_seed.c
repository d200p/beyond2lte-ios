/* SPDX-License-Identifier: BSD-2-Clause
 * Seed the missing iOS persona manifest through mounted HFS VFS after replay.
 * This is a plain metadata plist, not a serialized keybag or fabricated key.
 * Existing manifests are never overwritten. Publish a fully synced staging
 * inode using an exclusive hard link; interrupted staging is prefix-resumable.
 */
#ifndef B2L_PERSONA_HOST_TEST
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/fcntl.h>
#include <sys/errno.h>
#include <sys/mount.h>
#include <sys/namei.h>
#include <sys/vnode.h>
#include <sys/vnode_internal.h>
#include <sys/vnode_if.h>
#include <sys/uio.h>
#include <sys/kauth.h>
#include <sys/proc.h>
#include <sys/random.h>
#include "b2l_amfi.h"
#include "b2l_data_volume.h"
#include "b2l_root_fs.h"
extern vnode_t rootvnode;
#endif
static const char manifest_path[]="/private/var/keybags/persona.kb";
static const char staging_path[]="/private/var/keybags/.b2l-persona-initial-v1";
static const char initial_manifest[]=
    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
    "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
    "<plist version=\"1.0\"><dict>"
    "<key>UsePersonaManifestVersion</key><integer>1</integer>"
    "<key>UsePersonaGenerationID</key><integer>1</integer>"
    "<key>UserPersonaDictionary</key><dict/>"
    "</dict></plist>\n";
static bool root_type(vnode_t vp,enum vtype type)
{return vp&&vnode_vtype(vp)==type&&b2l_on_system_volumes(vp);}
static void lookup_done(struct nameidata *nd)
{
    nameidone(nd);
    if(nd->ni_vp)vnode_put(nd->ni_vp);
    if(nd->ni_dvp)vnode_put(nd->ni_dvp);
}
static int ensure_keybags(vfs_context_t ctx)
{
    struct nameidata nd;struct vnode_attr va;vnode_t vp=NULL;
    NDINIT(&nd,CREATE,OP_MKDIR,LOCKPARENT,UIO_SYSSPACE,
        CAST_USER_ADDR_T("/private/var/keybags"),ctx);
    nd.ni_cnd.cn_flags|=WILLBEDIR;
    int error=namei(&nd);if(error)return error;
    if(!root_type(nd.ni_dvp,VDIR)){error=EXDEV;goto out;}
    if(nd.ni_vp){error=root_type(nd.ni_vp,VDIR)?0:ENOTDIR;goto out;}
    VATTR_INIT(&va);VATTR_SET(&va,va_type,VDIR);VATTR_SET(&va,va_mode,0700);
    VATTR_SET(&va,va_uid,0);VATTR_SET(&va,va_gid,0);
    error=vn_mkdir(nd.ni_dvp,&vp,&nd,&va,ctx);
    if(!error){
        vnode_update_identity(vp,nd.ni_dvp,nd.ni_cnd.cn_nameptr,
            nd.ni_cnd.cn_namelen,nd.ni_cnd.cn_hash,VNODE_UPDATE_NAME|VNODE_UPDATE_PARENT);
        error=VNOP_FSYNC(vp,MNT_WAIT,ctx);
        if(!error)error=VNOP_FSYNC(nd.ni_dvp,MNT_WAIT,ctx);
    }
    if(vp)vnode_put(vp);
out:lookup_done(&nd);return error;
}
static int sync_seed(vnode_t vp,vfs_context_t ctx)
{
    struct vnode_attr va;char verify[sizeof(initial_manifest)];int resid=0;
    if(!root_type(vp,VREG))return EINVAL;
    VATTR_INIT(&va);VATTR_WANTED(&va,va_data_size);VATTR_WANTED(&va,va_uid);VATTR_WANTED(&va,va_nlink);
    int error=vnode_getattr(vp,&va,ctx);if(error)return error;
    if(!VATTR_IS_SUPPORTED(&va,va_data_size)||!VATTR_IS_SUPPORTED(&va,va_uid)||
       !VATTR_IS_SUPPORTED(&va,va_nlink)||va.va_uid||va.va_nlink!=1||
       va.va_data_size<0||(uint64_t)va.va_data_size>sizeof(initial_manifest)-1)return EINVAL;
    size_t size=(size_t)va.va_data_size;
    if(size){
        error=vn_rdwr(UIO_READ,vp,verify,(int)size,0,UIO_SYSSPACE,0,kauth_cred_get(),&resid,current_proc());
        if(error||resid||memcmp(verify,initial_manifest,size))return error?error:EIO;
    }
    if(size<sizeof(initial_manifest)-1){
        error=vn_rdwr(UIO_WRITE,vp,(caddr_t)initial_manifest+size,
            (int)(sizeof(initial_manifest)-1-size),(off_t)size,UIO_SYSSPACE,IO_SYNC,
            kauth_cred_get(),&resid,current_proc());
        if(error||resid)return error?error:EIO;
    }
    error=VNOP_FSYNC(vp,MNT_WAIT,ctx);if(error)return error;
    error=vn_rdwr(UIO_READ,vp,verify,sizeof(initial_manifest)-1,0,UIO_SYSSPACE,0,kauth_cred_get(),&resid,current_proc());
    return error?error:(resid||memcmp(verify,initial_manifest,sizeof(initial_manifest)-1)?EIO:0);
}
static int publish_seed(vnode_t vp,vfs_context_t ctx)
{
    struct nameidata nd;
    NDINIT(&nd,CREATE,OP_LINK,LOCKPARENT,UIO_SYSSPACE,CAST_USER_ADDR_T(manifest_path),ctx);
    int error=namei(&nd);if(error)return error;
    if(nd.ni_vp){error=EEXIST;goto out;}
    if(!root_type(nd.ni_dvp,VDIR)){error=EXDEV;goto out;}
    error=VNOP_LINK(vp,nd.ni_dvp,&nd.ni_cnd,ctx);
    if(!error)error=VNOP_FSYNC(nd.ni_dvp,MNT_WAIT,ctx);
out:lookup_done(&nd);return error;
}
#ifndef B2L_PERSONA_HOST_TEST
#include "b2l_userspace_seed.h"
#include "b2l_code_file.h"
#include <pexpert/pexpert.h>
/* Accessibility defaults for CPU-only composition. Blur, glass and slide
 * transitions are the most expensive software-rendered effects on this board
 * and the render server has aborted inside them. Seeded with b2l_ax_seed=1
 * into the managed layer (forced values cfprefsd overlays on every domain)
 * and, only when absent, into the user's own domain file. Existing files with
 * other content are never modified; an interrupted seed resumes by prefix. */
static const char ax_managed_dir[]="/private/var/Managed Preferences";
static const char ax_managed_user_dir[]="/private/var/Managed Preferences/mobile";
static const char ax_managed_path[]="/private/var/Managed Preferences/mobile/com.apple.Accessibility.plist";
static const char ax_user_path[]="/private/var/mobile/Library/Preferences/com.apple.Accessibility.plist";
static const char ax_plist[]=
    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
    "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
    "<plist version=\"1.0\"><dict>"
    "<key>ReduceMotionEnabled</key><true/>"
    "<key>EnhancedBackgroundContrastEnabled</key><true/>"
    "<key>ReduceMotionReduceSlideTransitionsPreference</key><true/>"
    "<key>AutoplayAnimatedImagesEnabled</key><false/>"
    "<key>ReduceMotionAutoplayMessagesEffectsEnabled</key><false/>"
    "</dict></plist>\n";
static int ax_directory(const char *path,uid_t uid,gid_t gid,mode_t mode,vfs_context_t ctx)
{
    struct nameidata nd;struct vnode_attr va;vnode_t vp=NULL;
    /* Same lookup form as ensure_keybags: a CREATE namei with NAMEI_NOFOLLOW_ANY
     * and vnode_open with O_NOFOLLOW plus NOFOLLOW_ANY both fail with EINVAL
     * on this kernel (observed 2026-11-09: AXSEED managed=22 user=22). */
    NDINIT(&nd,CREATE,OP_MKDIR,LOCKPARENT,UIO_SYSSPACE,CAST_USER_ADDR_T(path),ctx);
    nd.ni_cnd.cn_flags|=WILLBEDIR;
    int error=namei(&nd);if(error)return error;
    if(!root_type(nd.ni_dvp,VDIR)){error=EXDEV;goto out;}
    if(nd.ni_vp){error=root_type(nd.ni_vp,VDIR)?0:ENOTDIR;goto out;}
    VATTR_INIT(&va);VATTR_SET(&va,va_type,VDIR);VATTR_SET(&va,va_mode,mode);
    VATTR_SET(&va,va_uid,uid);VATTR_SET(&va,va_gid,gid);
    error=vn_mkdir(nd.ni_dvp,&vp,&nd,&va,ctx);
    if(!error){
        vnode_update_identity(vp,nd.ni_dvp,nd.ni_cnd.cn_nameptr,
            nd.ni_cnd.cn_namelen,nd.ni_cnd.cn_hash,VNODE_UPDATE_NAME|VNODE_UPDATE_PARENT);
        error=VNOP_FSYNC(vp,MNT_WAIT,ctx);
        if(!error)error=VNOP_FSYNC(nd.ni_dvp,MNT_WAIT,ctx);
    }
    if(vp)vnode_put(vp);
out:lookup_done(&nd);return error;
}
/* Returns 0 when the file now holds exactly ax_plist, EEXIST when a different
 * file is preserved, or an I/O error. Only a missing file or an identical
 * prefix (interrupted earlier seed) is written. */
static int ax_file(const char *path,uid_t uid,gid_t gid,vfs_context_t ctx)
{
    const size_t n=sizeof(ax_plist)-1;static char verify[sizeof(ax_plist)];
    struct vnode_attr va;vnode_t vp=NULL;int resid=0;
    int error=vnode_open(path,FREAD|FWRITE|O_CREAT,0644,VNODE_LOOKUP_NOFOLLOW_ANY,&vp,ctx);
    if(error)return error;
    if(!root_type(vp,VREG)){error=EINVAL;goto close;}
    VATTR_INIT(&va);VATTR_WANTED(&va,va_data_size);VATTR_WANTED(&va,va_nlink);
    error=vnode_getattr(vp,&va,ctx);if(error)goto close;
    if(!VATTR_IS_SUPPORTED(&va,va_data_size)||!VATTR_IS_SUPPORTED(&va,va_nlink)||
       va.va_nlink!=1||va.va_data_size<0||(uint64_t)va.va_data_size>n){error=EEXIST;goto close;}
    size_t size=(size_t)va.va_data_size;
    if(size){
        error=vn_rdwr(UIO_READ,vp,verify,(int)size,0,UIO_SYSSPACE,0,kauth_cred_get(),&resid,current_proc());
        if(error)goto close;
        if(resid||memcmp(verify,ax_plist,size)){error=EEXIST;goto close;}
    }
    if(size<n){
        error=vn_rdwr(UIO_WRITE,vp,(caddr_t)ax_plist+size,(int)(n-size),(off_t)size,UIO_SYSSPACE,IO_SYNC,
            kauth_cred_get(),&resid,current_proc());
        if(!error&&resid)error=EIO;
        if(error)goto close;
    }
    VATTR_INIT(&va);VATTR_SET(&va,va_uid,uid);VATTR_SET(&va,va_gid,gid);VATTR_SET(&va,va_mode,0644);
    error=vnode_setattr(vp,&va,ctx);if(error)goto close;
    error=VNOP_FSYNC(vp,MNT_WAIT,ctx);if(error)goto close;
    error=vn_rdwr(UIO_READ,vp,verify,(int)n,0,UIO_SYSSPACE,0,kauth_cred_get(),&resid,current_proc());
    if(!error&&(resid||memcmp(verify,ax_plist,n)))error=EIO;
close:
    {int close_error=vnode_close(vp,FREAD|FWRITE,ctx);if(!error)error=close_error;}
    return error;
}
/* S10 port, b2l_ax_seed=0: the managed layer forces its values over Settings,
 * so Reduce Motion, Reduce Transparency and cross-fade transitions could not be
 * turned off. When the managed file is exactly the seeded one, it is rewritten
 * as an empty dictionary: nothing forced, Settings decides. Any other content
 * is left alone. Returns 0 cleared, ENOENT absent, EEXIST not ours, or an error. */
static const char ax_empty_plist[]=
    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
    "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
    "<plist version=\"1.0\"><dict/></plist>\n";
static int ax_unseed(const char *path,vfs_context_t ctx)
{
    const size_t n=sizeof(ax_plist)-1,e=sizeof(ax_empty_plist)-1;static char verify[sizeof(ax_plist)];
    struct vnode_attr va;vnode_t vp=NULL;int resid=0;
    int error=vnode_open(path,FREAD|FWRITE,0,VNODE_LOOKUP_NOFOLLOW_ANY,&vp,ctx);
    if(error)return error;
    if(!root_type(vp,VREG)){error=EINVAL;goto close;}
    VATTR_INIT(&va);VATTR_WANTED(&va,va_data_size);VATTR_WANTED(&va,va_nlink);
    error=vnode_getattr(vp,&va,ctx);if(error)goto close;
    if(!VATTR_IS_SUPPORTED(&va,va_data_size)||!VATTR_IS_SUPPORTED(&va,va_nlink)||
       va.va_nlink!=1||va.va_data_size!=(off_t)n){error=EEXIST;goto close;}
    error=vn_rdwr(UIO_READ,vp,verify,(int)n,0,UIO_SYSSPACE,0,kauth_cred_get(),&resid,current_proc());
    if(error)goto close;
    if(resid||memcmp(verify,ax_plist,n)){error=EEXIST;goto close;}
    VATTR_INIT(&va);VATTR_SET(&va,va_data_size,0);
    error=vnode_setattr(vp,&va,ctx);if(error)goto close;
    error=vn_rdwr(UIO_WRITE,vp,(caddr_t)ax_empty_plist,(int)e,0,UIO_SYSSPACE,IO_SYNC,
        kauth_cred_get(),&resid,current_proc());
    if(!error&&resid)error=EIO;
    if(error)goto close;
    error=VNOP_FSYNC(vp,MNT_WAIT,ctx);if(error)goto close;
    error=vn_rdwr(UIO_READ,vp,verify,(int)e,0,UIO_SYSSPACE,0,kauth_cred_get(),&resid,current_proc());
    if(!error&&(resid||memcmp(verify,ax_empty_plist,e)))error=EIO;
close:
    {int close_error=vnode_close(vp,FREAD|FWRITE,ctx);if(!error)error=close_error;}
    return error;
}
static void b2l_accessibility_before_init(vfs_context_t ctx)
{
    int seed=0;
    bool given=PE_parse_boot_argn("b2l_ax_seed",&seed,sizeof(seed));
    if(given&&seed==0){
        int cleared=ax_unseed(ax_managed_path,ctx);
        int error=cleared?0:VFS_SYNC(vnode_mount(rootvnode),MNT_WAIT,ctx);
        printf("B2L AXSEED: managed accessibility defaults cleared=%d sync=%d (0 cleared, %d absent, %d not ours); Settings decides\n",
            cleared,error,ENOENT,EEXIST);
        return;
    }
    if(!given||seed!=1){
        printf("B2L AXSEED: disabled; accessibility defaults untouched\n");return;
    }
    int managed=ax_directory(ax_managed_dir,0,0,0755,ctx);
    if(!managed)managed=ax_directory(ax_managed_user_dir,0,0,0755,ctx);
    if(!managed)managed=ax_file(ax_managed_path,0,0,ctx);
    int user=ax_file(ax_user_path,501,501,ctx);
    int error=VFS_SYNC(vnode_mount(rootvnode),MNT_WAIT,ctx);
    printf("B2L AXSEED: reduce motion/transparency defaults managed=%d user=%d sync=%d (0 seeded, %d preserved different file)\n",
        managed,user,error,EEXIST);
}
/* S10 port, b2l_mg_refresh=1: MobileGestalt keeps what it computed once, so a
 * new device-tree value is only read after its cache is rebuilt. The cache is
 * renamed once in the same folder; MobileGestalt then recreates it natively.
 * The backup's name changes with every set of new values: .b2l-before-corner-v2
 * was for display-corner-radius, .b2l-before-radios-v3 for round 127's
 * Bluetooth address, flash and cameras, .b2l-before-ble-v4 is for round 128's
 * bluetooth-le and CarPlay's four (car-integration and the others),
 * .b2l-before-haptics-v5 for round 137: /product/haptics came in round 136 with
 * no new name here, so iOS went on reading "no motor" (boot 140: "Haptics:
 * unsupported"; nothing ever asked the motor to move),
 * .b2l-before-model-v6 for round 139: the root's first name is D94AP
 * (HWModelStr), not Samsung's (B2LPlatformExpert.cpp),
 * .b2l-before-software-v7 for round 144: /product/maps, picture in picture,
 * reachability (uefi/XnuLoader/DeviceTree.c),
 * .b2l-before-oled-v8 was for round 148: oled-display and
 * supports-burnin-mitigation,
 * .b2l-before-front-camera-v9 was for round 151: front-cam-offset-from-center,
 * .b2l-before-buttons-v11 was for round 152: where the buttons are,
 * .b2l-before-limit-v13 was for round 171: supports-lotx, the camera's auto-focus, arm-io's accel and gyro,
 * .b2l-before-maps-v14 was for round 176: maps' adaptive-ui,
 * .b2l-before-island-v15 was for round 177: the Dynamic Island, the Action button,
 * .b2l-before-island-v16 was for round 178, the same again: the first start with v15 fell before MobileGestalt had made its cache
 * anew, and build 165, put back, made it without them (boots 194 to 197),
 * .b2l-before-gps-v17 for round 179: gps-capable. Whoever adds a fact to the device tree gives
 * this a new name (tests/test_mg_refresh.py). Once the backup exists nothing
 * more happens. Returns 0 renamed, EEXIST already done. */
static const char mg_cache_path[]="/private/var/containers/Shared/SystemGroup/systemgroup.com.apple.mobilegestaltcache/Library/Caches/com.apple.MobileGestalt.plist";
static const char mg_cache_backup[]="/private/var/containers/Shared/SystemGroup/systemgroup.com.apple.mobilegestaltcache/Library/Caches/com.apple.MobileGestalt.b2l-before-gps-v17.plist";
static int b2l_move_aside(const char *path,const char *backup,enum vtype type,vfs_context_t ctx)
{
    vnode_t saved=NULLVP;
    int error=vnode_lookup(backup,0,&saved,ctx);
    if(!error){vnode_put(saved);return EEXIST;}
    if(error!=ENOENT)return error;
    struct nameidata from,to;bool have_to=false;
    NDINIT(&from,DELETE,OP_UNLINK,WANTPARENT,UIO_SYSSPACE,CAST_USER_ADDR_T(path),ctx);
    error=namei(&from);if(error)return error;
    if(!root_type(from.ni_vp,type)||!root_type(from.ni_dvp,VDIR)){error=EINVAL;goto done;}
    NDINIT(&to,RENAME,OP_RENAME,WANTPARENT,UIO_SYSSPACE,CAST_USER_ADDR_T(backup),ctx);
    error=namei(&to);if(error)goto done;have_to=true;
    if(to.ni_vp){error=EEXIST;goto done;}
    if(to.ni_dvp!=from.ni_dvp){error=EXDEV;goto done;}
    error=vn_rename(from.ni_dvp,&from.ni_vp,&from.ni_cnd,NULL,to.ni_dvp,&to.ni_vp,&to.ni_cnd,NULL,VFS_RENAME_EXCL,ctx);
    if(!error)error=VNOP_FSYNC(from.ni_dvp,MNT_WAIT,ctx);
done:
    if(have_to)lookup_done(&to);
    lookup_done(&from);
    return error;
}
static void b2l_mg_before_init(vfs_context_t ctx)
{
    int refresh=0;
    if(!PE_parse_boot_argn("b2l_mg_refresh",&refresh,sizeof(refresh))||refresh!=1)return;
    int error=b2l_move_aside(mg_cache_path,mg_cache_backup,VREG,ctx);
    int sync=error?0:VFS_SYNC(vnode_mount(rootvnode),MNT_WAIT,ctx);
    printf("B2L MG: MobileGestalt cache refresh error=%d sync=%d (0 moved aside, %d already done, %d no cache)\n",
        error,sync,EEXIST,ENOENT);
}
/*
 * Round 167: the icons iOS has drawn. Four rows of Settings (Bluetooth, Battery, Passcode, Emergency SOS) share one empty
 * picture of 20 December, made before the function that draws them was translated; those drawn since are whole, and iOS never
 * draws again what it finds here. It is a cache: moved aside once, it is made anew, by the same service that made it on a new
 * installation. A later set of pictures to be thrown away wants a new name.
 * v2, round 169 (boot 179): the ones made by that were the first the GPU drew, and a function of theirs was not translated:
 * the glass was missing in Photos, Health, Settings, and what came out empty was given the empty grid.
 * v3, round 170: the four rows of Settings were still empty, for another reason: CoreImage had no way to draw a small symbol
 * (scripts/fix-coreimage.py, a word of iOS's own code, written on the phone before this kernel).
 */
static const char icon_cache_path[]="/private/var/containers/Shared/SystemGroup/systemgroup.com.apple.lsd.iconscache/Library/Caches/com.apple.IconsCache";
static const char icon_cache_backup[]="/private/var/containers/Shared/SystemGroup/systemgroup.com.apple.lsd.iconscache/Library/Caches/com.apple.IconsCache.b2l-before-v3";
static void b2l_icons_before_init(vfs_context_t ctx)
{
    int error=b2l_move_aside(icon_cache_path,icon_cache_backup,VDIR,ctx);
    int sync=error?0:VFS_SYNC(vnode_mount(rootvnode),MNT_WAIT,ctx);
    printf("B2L ICONS: the icons iOS had drawn, error=%d sync=%d (0 moved aside, %d already done, %d none)\n",error,sync,EEXIST,ENOENT);
}
/*
 * S10: TextInput's key image cache (TIImageCache) lives in
 * ~mobile/Library/Caches/com.apple.keyboards/images/, which this root never
 * had. Without it every key image is drawn again on every press: in boot 30
 * Notes kept a whole core busy in TIImageCacheClient and UIKit image lookups
 * while typing 3 or 4 letters a minute. Created once, mobile-owned; an
 * existing directory is left alone.
 */
static void b2l_keyboard_cache_before_init(vfs_context_t ctx)
{
    static const char base[]="/private/var/mobile/Library/Caches/com.apple.keyboards";
    static const char images[]="/private/var/mobile/Library/Caches/com.apple.keyboards/images";
    int error=ax_directory(base,501,501,0755,ctx);
    if(!error)error=ax_directory(images,501,501,0755,ctx);
    printf("B2L KEYBOARD: key image cache directory error=%d\n",error);
}
/*
 * Round 152: vmd opens ~mobile/Library/Voicemail/voicemail.db, creating the
 * file but not the directory. Without it it answers "no messages, no error"
 * and MobilePhone stops (twice in boot 162: neither a result nor an error).
 */
static void b2l_voicemail_before_init(vfs_context_t ctx)
{
    int error=ax_directory("/private/var/mobile/Library/Voicemail",501,501,0755,ctx);
    printf("B2L PHONE: voicemail directory error=%d\n",error);
}
#endif
#ifndef B2L_PERSONA_HOST_TEST
extern void b2l_acpm_dvfs_start(void);
extern void b2l_wifi_diag_start(void);
extern void b2l_power_schedule_recovery(void);   /* S10 port: B2LPower.cpp */
extern void b2l_code_before_init(void);          /* B2LKeyStore.cpp: is there an unlock code? */
#endif
static void b2l_persona_manifest(void);
void b2l_persona_before_init(void)
{
#ifndef B2L_PERSONA_HOST_TEST
    b2l_userspace_before_init();
    b2l_payload_give_back();
    b2l_old_copies_start();
    b2l_acpm_dvfs_start();
    b2l_wifi_diag_start();
    b2l_power_schedule_recovery();
    if(rootvnode&&!vfs_isrdonly(vnode_mount(rootvnode))&&
       b2l_root_fs(vnode_mount(rootvnode))){
        b2l_accessibility_before_init(vfs_context_current());
        b2l_mg_before_init(vfs_context_current());
        b2l_icons_before_init(vfs_context_current());
        b2l_keyboard_cache_before_init(vfs_context_current());
        b2l_voicemail_before_init(vfs_context_current());
    }
#endif
    b2l_persona_manifest();                       /* (makes /private/var/keybags) */
#ifndef B2L_PERSONA_HOST_TEST
    b2l_code_before_init();
#endif
}
static void b2l_persona_manifest(void)
{
    if(!b2l_amfi_active()||!rootvnode||vfs_isrdonly(vnode_mount(rootvnode))||
       !b2l_root_fs(vnode_mount(rootvnode)))return;
    vfs_context_t ctx=vfs_context_current();vnode_t vp=NULL;
    int error=vnode_lookup(manifest_path,VNODE_LOOKUP_NOFOLLOW_ANY,&vp,ctx);
    if(!error){
        printf("B2L PERSONA: existing manifest preserved (regular=%d)\n",root_type(vp,VREG));
        vnode_put(vp);return;
    }
    if(error!=ENOENT)goto out;
    error=ensure_keybags(ctx);if(error)goto out;
    error=vnode_open(staging_path,FREAD|FWRITE|O_CREAT|O_NOFOLLOW,0600,
        VNODE_LOOKUP_NOFOLLOW_ANY,&vp,ctx);
    if(error)goto out;
    error=sync_seed(vp,ctx);
    if(!error)error=publish_seed(vp,ctx);
    int close_error=vnode_close(vp,FREAD|FWRITE,ctx);vp=NULL;
    if(!error)error=close_error;
    if(!error)error=VFS_SYNC(vnode_mount(rootvnode),MNT_WAIT,ctx);
    if(!error)printf("B2L PERSONA: initial v1 manifest published after journal replay\n");
out:
    if(error)printf("B2L PERSONA: initialization error=%d; existing data preserved\n",error);
}

#!/usr/bin/env python3
from pathlib import Path
import subprocess,tempfile
root=Path(__file__).resolve().parents[1];s=(root/'xnu-overlay/bsd/kern/b2l_amfi.c').read_text()
def function(name):
 p=s.index(name+'(');start=s.rfind('\n',0,p)+1;a=s.index('{',p);level=1;q=a+1
 while level:
  if s[q]=='{':level+=1
  elif s[q]=='}':level-=1
  q+=1
 return s[start:q]
header=r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>
#include <stdarg.h>
#ifdef _WIN32
typedef long long off_t;
#else
#include <sys/types.h>
#endif
#define strnstr(s,n,l) strstr(s,n)
#include "FENCE_RULES"
#ifndef __unused
#define __unused __attribute__((unused))
#define ucred cred
#endif
#define CS_PLATFORM_BINARY 4u
#define MNT_ROOTFS 1
#define VREG 1
struct label {void*value;};
struct cred {struct label label;unsigned refs;};
struct proc {struct cred*cred;unsigned flags;};
struct mount {int flags;};
struct vnode {int kind;struct mount*mount;};
typedef struct cred*kauth_cred_t;
typedef struct proc*proc_t;
typedef struct mount*mount_t;
static void label_destroy(struct label*);
static int b2l_amfi_slot=0;
static bool b2l_amfi_registered,enabled=true,enforced=false;
static unsigned ent_live,register_calls,earlylogs,tcc_logs;
static int diag_requested;static const char*fixture_id="example.fixture";
static int PE_parse_boot_argn(const char*n,void*p,int len){assert(!strcmp(n,"b2l_diag")&&len==sizeof(int));memcpy(p,&diag_requested,len);return 1;}
struct ent {unsigned refs;bool platform;uint8_t fence;};
static void*ent_new(bool platform){struct ent*e=calloc(1,sizeof(*e));assert(e);e->refs=1;e->platform=platform;++ent_live;return e;}
static bool no_memory;static void*b2l_ent_create(const void*x,size_t n,bool platform){assert(!x&&!n);return no_memory?NULL:ent_new(platform);}
static void b2l_ent_set_fence(void*p,uint8_t fence){if(p)((struct ent*)p)->fence=fence;}
static uint8_t b2l_ent_fence(const void*p){return p?((const struct ent*)p)->fence:0;}
static void b2l_ent_retain(void*p){if(p)++((struct ent*)p)->refs;}
static void b2l_ent_release(void*p){if(p){struct ent*e=p;assert(e->refs);if(!--e->refs){--ent_live;free(e);}}}
static bool b2l_ent_platform(const void*p){return p&&((const struct ent*)p)->platform;}
static bool b2l_arm64e_compat_enabled(void){return enabled;}
static bool cs_process_global_enforcement(void){return enforced;}
static int vnode_vtype(struct vnode*v){return v->kind;}
static mount_t vnode_mount(struct vnode*v){return v->mount;}
static int vfs_flags(mount_t m){return m->flags;}
/* The volume mounted over /private/var (b2l_data_volume.c). */
static mount_t data_mount;
static bool b2l_on_system_volumes(struct vnode*v){return data_mount&&vnode_mount(v)==data_mount;}
#define MAXPATHLEN 1024
#define Z_WAITOK 0
#define Z_ZERO 0
static const char*exe_path="/private/var/staged_system_apps/Files.app/Files";
static int vn_getpath(struct vnode*v,char*p,int*n){(void)v;if(!exe_path||(int)strlen(exe_path)>=*n)return ENOENT;strcpy(p,exe_path);return 0;}
static void*kalloc_data(size_t n,int f){(void)f;return calloc(1,n);}
static unsigned proc_getcsflags(proc_t p){return p->flags;}
static intptr_t mac_label_get(struct label*l,int slot){assert(slot==0);return (intptr_t)l->value;}
static void mac_label_set(struct label*l,int slot,intptr_t v){assert(slot==0);l->value=(void*)v;}
static struct label*mac_cred_label(kauth_cred_t c){return &c->label;}
static struct cred*swap_cred;
static void cred_drop(struct cred*c){assert(c&&c->refs);if(!--c->refs){label_destroy(&c->label);free(c);}}
static kauth_cred_t kauth_cred_proc_ref(proc_t p){struct cred*c=p->cred;++c->refs;if(swap_cred){p->cred=swap_cred;swap_cred=NULL;cred_drop(c);}return c;}
static void kauth_cred_unref(kauth_cred_t*c){cred_drop(*c);*c=NULL;}
static struct cred*cred_new(void*owned){struct cred*c=calloc(1,sizeof(*c));assert(c);c->refs=1;c->label.value=owned;return c;}
static void*next_ent;
static void*vnode_copy_ent(struct vnode*v,off_t o){(void)v;(void)o;void*e=next_ent;next_ent=NULL;return e;}
static bool b2l_ent_copy_xml(const void*e,void**out,size_t*n){if(out)*out=NULL;if(n)*n=0;if(!e||!out||!n)return false;*out=malloc(4);memcpy(*out,"XML",4);*n=4;return true;}
static bool b2l_ent_copy_der(const void*e,void**out,size_t*n){return b2l_ent_copy_xml(e,out,n);}
static int b2l_ent_copy_identity(const void*e,void**out,size_t*n){if(out)*out=NULL;if(n)*n=0;if(!out||!n)return EINVAL;if(!e)return ENOENT;size_t len=strlen(fixture_id)+1;*out=malloc(len);memcpy(*out,fixture_id,len);*n=len;return 0;}
typedef struct{int identifier;}amfi_t;
static const amfi_t b2l_amfi={1},other_amfi={2};
static const amfi_t*amfi;
static void amfi_interface_register(const amfi_t*t){assert(!amfi);amfi=t;++register_calls;}
static void b2l_early_trace(const char*s,...){assert(s);++earlylogs;if(strstr(s,"B2L TCCMETA:"))++tcc_logs;}
static bool b2l_ent_string(const void*e,const char*n,const char*v){assert(e&&!strcmp(n,"com.apple.private.tcc.allow")&&!strcmp(v,"kTCCServicePhotos"));return true;}
static bool b2l_ent_bool(const void*e,const char*n){(void)e;(void)n;return false;}
static int b2l_ent_copy_cdhash(const void*e,uint8_t h[20],uint8_t*t){(void)e;(void)h;(void)t;return ENOENT;}
static void kfree_data(void*p,size_t n){assert(n);free(p);}
static void*b2l_ent_copy_dict(const void*e){if(e)b2l_ent_retain((void*)e);return (void*)e;}
'''
header=header.replace('"FENCE_RULES"','"'+(root/'xnu-overlay/bsd/kern/b2l_fence_rules.h').as_posix()+'"')
names=['b2l_amfi_requested','b2l_amfi_active','b2l_amfi_whose_is','b2l_amfi_vnode_is_platform','label_ent','b2l_amfi_cred_fence','b2l_amfi_fence_for','label_replace','label_init','label_destroy','label_associate','proc_copy_ent','b2l_amfi_is_platform','b2l_amfi_proc_copy_xml','b2l_amfi_proc_copy_der','b2l_amfi_proc_copy_identity','b2l_amfi_proc_copy_dict','b2l_amfi_proc_copy_ent','label_exec','register_interface']
main=r'''
int main(void){
 amfi=&other_amfi;register_interface();assert(!register_calls&&!b2l_amfi_registered);
 amfi=NULL;enabled=false;register_interface();assert(!register_calls);
 enabled=true;enforced=true;register_interface();assert(!register_calls);
 enforced=false;register_interface();assert(register_calls==1&&earlylogs==1&&amfi==&b2l_amfi&&b2l_amfi_active());
 struct mount m={MNT_ROOTFS};struct vnode v={VREG,&m};
 assert(b2l_amfi_vnode_is_platform(&v));v.kind=2;assert(!b2l_amfi_vnode_is_platform(&v));v.kind=VREG;m.flags=0;assert(!b2l_amfi_vnode_is_platform(&v));data_mount=&m;assert(b2l_amfi_vnode_is_platform(&v));
 /* Round 153: what the owner installed is not the system's; what lies where apps write is nobody's; Apple's own on the same
  * volume is the system's; on the root's volume no path is asked. */
 {static const struct{const char*path;enum b2l_amfi_whose whose;}where[]={{"/private/var/containers/Bundle/Application/1/A.app/A",B2L_AMFI_OWNERS},
   {"/var/containers/Bundle/Application/1/A.app/A",B2L_AMFI_OWNERS},{"/private/var/containers/Bundle/Application/1/A.app/PlugIns/B.appex/B",B2L_AMFI_OWNERS},
   {"/private/var/containers/Bundle/Applications/A",B2L_AMFI_NOBODYS},{"/private/var/mobile/Containers/Data/Application/1/Documents/x",B2L_AMFI_NOBODYS},
   {"/private/var/tmp/x",B2L_AMFI_NOBODYS},{"/private/var/staged_system_apps/Books.app/Books",B2L_AMFI_SYSTEMS},{"/private/var/mobilex/x",B2L_AMFI_SYSTEMS},
   {"/private/var/MobileAsset/x",B2L_AMFI_SYSTEMS},{NULL,B2L_AMFI_NOBODYS}};
  for(unsigned i=0;i<sizeof(where)/sizeof(where[0]);i++){exe_path=where[i].path;assert(b2l_amfi_whose_is(&v)==where[i].whose&&b2l_amfi_vnode_is_platform(&v)==(where[i].whose==B2L_AMFI_SYSTEMS));}
  m.flags=MNT_ROOTFS;assert(b2l_amfi_vnode_is_platform(&v));exe_path="/private/var/staged_system_apps/Files.app/Files";}
 data_mount=NULL;m.flags=MNT_ROOTFS;
 struct cred*a=cred_new(ent_new(true)),*b=cred_new(NULL);label_init(&b->label);label_associate(a,b);assert(((struct ent*)a->label.value)->refs==2);cred_drop(a);assert(((struct ent*)b->label.value)->refs==1);
 struct proc p={b,CS_PLATFORM_BINARY};void*copied_dict=NULL;assert(!b2l_amfi_proc_copy_dict(&p,&copied_dict)&&copied_dict==b->label.value);b2l_ent_release(copied_dict);
 /* The entitlement object itself (for b2l_ent_* queries), retained once. */
 {void*copied_ent=NULL;unsigned before=((struct ent*)b->label.value)->refs;assert(!b2l_amfi_proc_copy_ent(&p,&copied_ent)&&copied_ent==b->label.value&&((struct ent*)copied_ent)->refs==before+1);b2l_ent_release(copied_ent);assert(((struct ent*)b->label.value)->refs==before&&b2l_amfi_proc_copy_ent(&p,NULL)==EINVAL);}
 assert(b2l_amfi_is_platform(&p));p.flags=0;assert(!b2l_amfi_is_platform(&p));p.flags=CS_PLATFORM_BINARY;
 void*out=(void*)1;size_t n=9;assert(!b2l_amfi_proc_copy_xml(&p,&out,&n)&&n==4);free(out);
 out=(void*)1;n=9;assert(!b2l_amfi_proc_copy_der(&p,&out,&n)&&n==4);free(out);
 /* No DER metadata: success with an empty blob (native zero header), never ENOENT. */
 {struct proc bare={cred_new(NULL),0};out=(void*)1;n=9;assert(!b2l_amfi_proc_copy_der(&bare,&out,&n)&&out==NULL&&n==0);cred_drop(bare.cred);}
 out=(void*)1;n=9;assert(!b2l_amfi_proc_copy_identity(&p,&out,&n)&&n==sizeof("example.fixture"));free(out);
 struct cred*replacement=cred_new(ent_new(false));swap_cred=replacement;void*held=proc_copy_ent(&p);assert(b2l_ent_platform(held)&&p.cred==replacement&&((struct ent*)held)->refs==1);b2l_ent_release(held);assert(!b2l_amfi_is_platform(&p));
 struct cred*c=cred_new(NULL);label_associate(p.cred,c);next_ent=ent_new(true);unsigned flags=0x100;int disjoint=1;
 assert(!label_exec(p.cred,c,&p,&v,0,NULL,NULL,NULL,NULL,&flags,NULL,0,&disjoint));assert(disjoint==1&&flags==(0x100|CS_PLATFORM_BINARY));
 /* Failed outer exec releases only its new model; old published cred survives. */
 cred_drop(c);assert(!b2l_ent_platform(p.cred->label.value));
 c=cred_new(NULL);label_associate(p.cred,c);flags=0x100|CS_PLATFORM_BINARY;next_ent=NULL;assert(label_exec(p.cred,c,&p,&v,0,NULL,NULL,NULL,NULL,&flags,NULL,0,&disjoint)==ENOMEM);assert(flags==0x100&&!c->label.value&&disjoint==1);cred_drop(c);
 c=cred_new(NULL);label_associate(p.cred,c);m.flags=0;next_ent=NULL;flags=CS_PLATFORM_BINARY;assert(!label_exec(p.cred,c,&p,&v,0,NULL,NULL,NULL,NULL,&flags,NULL,0,&disjoint));assert(!flags&&!c->label.value);cred_drop(c);m.flags=MNT_ROOTFS;
 /* A fresh rootfs exec can classify again after CLEARPLATFORM. */
 c=cred_new(NULL);next_ent=ent_new(true);flags=0;assert(!label_exec(p.cred,c,&p,&v,0,NULL,NULL,NULL,NULL,&flags,NULL,0,&disjoint));cred_drop(p.cred);p.cred=c;p.flags=flags;assert(b2l_amfi_is_platform(&p));
 /* TCC metadata observation is gated and does not change exec flags/labels. */
 fixture_id="com.apple.assetsd";c=cred_new(NULL);next_ent=ent_new(true);flags=0;
 assert(!label_exec(p.cred,c,&p,&v,0,NULL,NULL,NULL,NULL,&flags,NULL,0,&disjoint)&&!tcc_logs);cred_drop(c);
 diag_requested=1;c=cred_new(NULL);next_ent=ent_new(true);flags=0;
 assert(!label_exec(p.cred,c,&p,&v,0,NULL,NULL,NULL,NULL,&flags,NULL,0,&disjoint)&&tcc_logs==1&&flags==CS_PLATFORM_BINARY&&disjoint==1);cred_drop(c);
 fixture_id="com.apple.tccd";c=cred_new(NULL);next_ent=ent_new(true);
 assert(!label_exec(p.cred,c,&p,&v,0,NULL,NULL,NULL,NULL,&flags,NULL,0,&disjoint)&&tcc_logs==2);cred_drop(c);
 fixture_id="com.apple.tccd.other";c=cred_new(NULL);next_ent=ent_new(true);
 assert(!label_exec(p.cred,c,&p,&v,0,NULL,NULL,NULL,NULL,&flags,NULL,0,&disjoint)&&tcc_logs==2);cred_drop(c);
 /* Round 154: who is inside the fence. What the owner installed, with its entitlements; what an app wrote itself, though it has none;
  * a child of either. WebKit's pages are watched, whoever says so among the owner's apps is inside all the same. */
 {static const struct{const char*path,*id;bool ent;unsigned fence;}who[]={
   {"/private/var/containers/Bundle/Application/1/A.app/A","dev.a",true,B2L_FENCE_APP},{"/private/var/containers/Bundle/Application/1/A.app/A","com.apple.WebKit.WebContent",true,B2L_FENCE_APP},
   {"/private/var/mobile/Containers/Data/Application/1/Documents/x","x",false,B2L_FENCE_APP},{"/private/var/staged_system_apps/Books.app/Books","com.apple.iBooks",true,B2L_FENCE_NONE},
   {"/private/var/staged_system_apps/x","com.apple.WebKit.WebContent.CaptivePortal",true,B2L_FENCE_WATCHED},{"/private/var/staged_system_apps/x","com.apple.WebKit.GPU",true,B2L_FENCE_NONE}};
  m.flags=0;data_mount=&m;
  for(unsigned i=0;i<sizeof(who)/sizeof(who[0]);i++){exe_path=who[i].path;fixture_id=who[i].id;c=cred_new(NULL);next_ent=who[i].ent?ent_new(who[i].fence!=B2L_FENCE_APP):NULL;
   assert(!label_exec(p.cred,c,&p,&v,0,NULL,NULL,NULL,NULL,&flags,NULL,0,&disjoint)&&b2l_amfi_cred_fence(c)==who[i].fence);
   struct cred*child=cred_new(NULL);label_associate(c,child);assert(b2l_amfi_cred_fence(child)==who[i].fence);cred_drop(child);cred_drop(c);}
  exe_path=who[2].path;c=cred_new(NULL);next_ent=NULL;no_memory=true;assert(label_exec(p.cred,c,&p,&v,0,NULL,NULL,NULL,NULL,&flags,NULL,0,&disjoint)==ENOMEM);no_memory=false;cred_drop(c);
  assert(!b2l_amfi_cred_fence(NULL));m.flags=MNT_ROOTFS;data_mount=NULL;}
 enforced=true;assert(!b2l_amfi_is_platform(&p));enforced=false;cred_drop(p.cred);assert(ent_live==0);
 puts("Actual C metadata policy: registration gating, cred refs/fork/exec/exit, replacement, clear/reexec, OOM and disjoint PASS");return 0;}
'''
with tempfile.TemporaryDirectory(prefix='b2l-amfi-') as d:
 d=Path(d);(d/'test.c').write_text(header+s[s.index('enum b2l_amfi_whose {'):s.index(';',s.index('enum b2l_amfi_whose {'))+1]+'\n'+'\n'.join(function(n) for n in names)+main)
 subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=address,undefined',str(d/'test.c'),'-o',str(d/'test')],check=True)
 subprocess.run([str(d/'test')],check=True)

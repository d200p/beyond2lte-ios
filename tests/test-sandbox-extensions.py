#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Compile and exercise the actual elastic B2L extension registry under ASan/UBSan."""
import pathlib, tempfile, subprocess, shutil, os
root=pathlib.Path(__file__).resolve().parents[1]
header=root/'xnu-overlay/bsd/kern/b2l_sandbox_extensions.h'
body=r'''
#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <limits.h>
#include <stdatomic.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdlib.h>
#define ENOPOLICY 103
#define LCK_GRP_DECLARE(a,b) int a __attribute__((unused))
#define LCK_SPIN_DECLARE(a,b) pthread_mutex_t a = PTHREAD_MUTEX_INITIALIZER
static _Thread_local unsigned lock_depth;
static void lck_spin_lock(pthread_mutex_t*p){assert(!lock_depth);assert(!pthread_mutex_lock(p));lock_depth++;}
static void lck_spin_unlock(pthread_mutex_t*p){assert(lock_depth==1);lock_depth--;assert(!pthread_mutex_unlock(p));}
typedef uint64_t user_addr_t;
struct proc {uint64_t unique;int pid;unsigned version;bool is64;};
typedef struct proc *proc_t;
static struct proc processes[12];
static proc_t proc_find(int pid){assert(!lock_depth);for(unsigned i=0;i<12;i++)if(processes[i].pid==pid)return &processes[i];return NULL;}
static void proc_rele(proc_t p){assert(!lock_depth&&p);}
static int proc_pid(proc_t p){assert(!lock_depth&&p);return p->pid;}
static char diag_output[32768];static size_t diag_used;
static pthread_mutex_t diag_mutex=PTHREAD_MUTEX_INITIALIZER;
static void b2l_diag_record(const char*format,...){assert(!lock_depth);pthread_mutex_lock(&diag_mutex);va_list ap;va_start(ap,format);int n=vsnprintf(diag_output+diag_used,sizeof(diag_output)-diag_used,format,ap);va_end(ap);assert(n>0&&(size_t)n<sizeof(diag_output)-diag_used);diag_used+=(size_t)n;pthread_mutex_unlock(&diag_mutex);}
static uint64_t proc_uniqueid(proc_t p){assert(!lock_depth&&p);return p->unique;}
static unsigned proc_pidversion(proc_t p){assert(!lock_depth&&p);return p->version;}
static bool proc_is64bit(proc_t p){return p->is64;}
static bool active=true;
static bool b2l_sandbox_development_enabled(void){return active;}
static _Thread_local unsigned char memory[0x10000];
static _Thread_local bool fail_write;
static _Thread_local void (*on_copyout)(void);
static int copyin(user_addr_t a,void*p,size_t n){assert(!lock_depth);if(a>sizeof(memory)||n>sizeof(memory)-a)return EFAULT;memcpy(p,memory+a,n);return 0;}
static int copyout(const void*p,user_addr_t a,size_t n){assert(!lock_depth);if(on_copyout){void(*fn)(void)=on_copyout;on_copyout=NULL;fn();}if(fail_write||a>sizeof(memory)||n>sizeof(memory)-a)return EFAULT;memcpy(memory+a,p,n);return 0;}
static int copyinstr(user_addr_t a,void*p,size_t n,size_t*done){assert(!lock_depth);for(size_t i=0;i<n;i++){if(a+i>=sizeof(memory))return EFAULT;((char*)p)[i]=memory[a+i];if(!memory[a+i]){*done=i+1;return 0;}}return ENAMETOOLONG;}
static atomic_uint_fast64_t random_serial=1;
static void read_random(void*p,size_t n){assert(!lock_depth);uint64_t x=atomic_fetch_add(&random_serial,1);for(size_t i=0;i<n;i++)((uint8_t*)p)[i]=(uint8_t)((x>>((i%8)*8))^(i*37));}
static bool allocation_fail;
#define Z_WAITOK 1
#define Z_ZERO 2
static void *kalloc_data(size_t n,int flags){assert(!lock_depth&&flags==3);return allocation_fail?NULL:calloc(1,n);}
static void kfree_data(void*p,size_t n){assert(!lock_depth&&n);free(p);}
/* round 154, b2l_sandbox_fence.h: which process may not hand on what it names */
static proc_t fenced;static bool may_issue(proc_t p,const char*path,bool write){return p!=fenced||(!write&&strncmp(path,"/private/var/own",16)==0);}
#define B2L_EXT_MAY_ISSUE(p,path,write) may_issue(p,path,write)
'''+f'\n#include "{header.parent}/b2l_fence_rules.h"\n#include "{header}"\n'+r'''
static struct b2l_ext_issue_args issueargs;
static void putargs(const void*a,size_t n){memcpy(memory+0x1000,a,n);}
static void setup(void){memset(memory,0,sizeof(memory));fail_write=false;strcpy((char*)memory+0x2000,"com.apple.app-sandbox.read-write");strcpy((char*)memory+0x3000,"/private/var/mobile/Library/Test");issueargs=(struct b2l_ext_issue_args){0x2000,0,0x3000,0,0x4000,0,0};}
static int issue(proc_t p){putargs(&issueargs,sizeof(issueargs));return b2l_extension_syscall(p,5,0x1000);}
static int consume(proc_t p,uint64_t*out){struct b2l_ext_consume_args a={0x4000,73,0x5000};putargs(&a,sizeof(a));int e=b2l_extension_syscall(p,6,0x1000);if(!e)memcpy(out,memory+0x5000,8);return e;}
static int release(proc_t p,uint64_t handle){struct b2l_ext_release_args a={handle,0,0};putargs(&a,sizeof(a));return b2l_extension_syscall(p,7,0x1000);}
static void reset_registry(void){for(unsigned i=0;i<B2L_EXT_TOKENS;i++)memset(&B2L_EXT_TOKEN_AT(i),0,sizeof(B2L_EXT_TOKEN_AT(i)));for(unsigned i=0;i<B2L_EXT_HANDLES;i++)memset(&B2L_EXT_HANDLE_AT(i),0,sizeof(B2L_EXT_HANDLE_AT(i)));b2l_ext_spent=b2l_ext_free_from=b2l_ext_spent_from=0;}
/* the tokens somebody holds, or is about to: not the spent ones */
static unsigned token_count(void){unsigned n=0;for(unsigned i=0;i<B2L_EXT_TOKENS;i++)n+=B2L_EXT_TOKEN_AT(i).used&&!B2L_EXT_TOKEN_AT(i).spent;return n;}
static unsigned handle_count(void){unsigned n=0;for(unsigned i=0;i<B2L_EXT_HANDLES;i++)n+=B2L_EXT_HANDLE_AT(i).used;return n;}
static void test_basic(void){
 reset_registry();setup();assert(!issue(&processes[0]));assert(token_count()==1);assert(!memcmp(memory+0x4000,"b2l-dev-",8));uint64_t h,h2;
 assert(!consume(&processes[1],&h)&&h>0&&h<=INT64_MAX);assert(!consume(&processes[1],&h2)&&h2!=h);assert(handle_count()==2);
 assert(release(&processes[2],h)==ENOENT&&handle_count()==2);assert(!release(&processes[1],h));assert(release(&processes[1],h)==ENOENT);
 assert(!release(&processes[1],h2));assert(!token_count()&&!handle_count());
}
/* Round 143: a token is good until the restart, whoever released it or ended. */
static void test_spent_tokens(void){
 reset_registry();setup();assert(!issue(&processes[0]));uint64_t h,h2;
 assert(!consume(&processes[1],&h)&&!release(&processes[1],h)&&b2l_ext_spent==1);
 assert(!consume(&processes[2],&h)&&token_count()==1&&!b2l_ext_spent);   /* again, by another */
 b2l_extension_process_exit(&processes[0]);assert(token_count()==1);      /* the issuer goes, it is held */
 assert(!consume(&processes[1],&h2)&&!release(&processes[2],h)&&token_count()==1&&!release(&processes[1],h2)&&b2l_ext_spent==1);
 fail_write=true;assert(consume(&processes[1],&h)==EFAULT);fail_write=false;assert(b2l_ext_spent==1&&!handle_count());
 assert(!consume(&processes[1],&h)&&!release(&processes[1],h));
 setup();assert(!issue(&processes[0])&&token_count()==1);b2l_extension_process_exit(&processes[0]);assert(b2l_ext_spent==2);
 assert(!consume(&processes[3],&h)&&token_count()==1);                    /* its issuer ended before anyone took it */
 b2l_extension_process_exit(&processes[3]);assert(b2l_ext_spent==2);
 /* one meant for a process goes with it */
 setup();issueargs.flags=0x30000;issueargs.target_pid=processes[1].pid;issueargs.target_version=processes[1].version;
 assert(!issue(&processes[0])&&!consume(&processes[1],&h)&&!release(&processes[1],h)&&!consume(&processes[1],&h)&&!release(&processes[1],h)&&b2l_ext_spent==3);
 b2l_extension_process_exit(&processes[1]);assert(b2l_ext_spent==2&&consume(&processes[1],&h)==ENOENT);
 /* never more than the limit of them, the first spent going first, and never one that is held */
 reset_registry();setup();assert(!issue(&processes[0])&&!consume(&processes[2],&h));char held[73],first[73],other[73];memcpy(held,memory+0x4000,73);
 for(unsigned i=0;i<B2L_EXT_SPENT+500;i++){
  setup();assert(!issue(&processes[0]));if(i==0)memcpy(first,memory+0x4000,73);if(i==600)memcpy(other,memory+0x4000,73);
  assert(!consume(&processes[1],&h2)&&!release(&processes[1],h2)&&b2l_ext_spent<=B2L_EXT_SPENT+B2L_EXT_TOKEN_CHUNK);
 }
 assert(B2L_EXT_TOKENS<=B2L_EXT_SPENT+2*B2L_EXT_TOKEN_CHUNK&&token_count()==1);
 memcpy(memory+0x4000,first,73);assert(consume(&processes[1],&h2)==ENOENT);
 memcpy(memory+0x4000,other,73);assert(!consume(&processes[1],&h2)&&!release(&processes[1],h2));
 memcpy(memory+0x4000,held,73);assert(!consume(&processes[1],&h2)&&!release(&processes[1],h2)&&!release(&processes[2],h));
 /* with no memory for more, one spent is enough */
 reset_registry();setup();while(token_count()<B2L_EXT_TOKENS-1)assert(!issue(&processes[0]));
 assert(!issue(&processes[0])&&!consume(&processes[1],&h2)&&!release(&processes[1],h2)&&b2l_ext_spent==1);
 allocation_fail=true;setup();assert(!issue(&processes[0])&&!b2l_ext_spent&&!consume(&processes[1],&h2));assert(issue(&processes[0])!=0);allocation_fail=false;
}
/* Round 154: what an extension reaches for the fence, and that an app hands on only its own. */
static void test_reaches(void){
 uint64_t h;reset_registry();setup();strcpy((char*)memory+0x3000,"/var/mobile/Media/DCIM/");
 assert(!issue(&processes[0])&&!b2l_ext_reaches(processes[1].unique,"/private/var/mobile/Media/DCIM/a",false));   /* issued, not held */
 assert(!consume(&processes[1],&h));
 assert(b2l_ext_reaches(processes[1].unique,"/private/var/mobile/Media/DCIM/a",true)&&b2l_ext_reaches(processes[1].unique,"/private/var/mobile/Media/DCIM",false));
 assert(!b2l_ext_reaches(processes[2].unique,"/private/var/mobile/Media/DCIM/a",false)&&!b2l_ext_reaches(processes[1].unique,"/private/var/mobile/Media/DCIMx",false));
 assert(!release(&processes[1],h)&&!b2l_ext_reaches(processes[1].unique,"/private/var/mobile/Media/DCIM/a",false));
 /* one that says read lets read; one for a service, or for "/", opens no file */
 const char*readers[]={"com.apple.app-sandbox.read","com.apple.quicklook.readonly","com.apple.assets.read"};
 for(unsigned i=0;i<3;i++){reset_registry();setup();strcpy((char*)memory+0x2000,readers[i]);strcpy((char*)memory+0x3000,"/private/var/x");
  assert(!issue(&processes[0])&&!consume(&processes[1],&h)&&b2l_ext_reaches(processes[1].unique,"/private/var/x/y",false)&&!b2l_ext_reaches(processes[1].unique,"/private/var/x/y",true));}
 reset_registry();setup();strcpy((char*)memory+0x2000,"com.apple.tcc.kTCCServicePhotos");strcpy((char*)memory+0x3000,"/");
 assert(!issue(&processes[0])&&!consume(&processes[1],&h)&&!b2l_ext_reaches(processes[1].unique,"/private/var/mobile/Media/a",false));
 reset_registry();setup();fenced=&processes[4];strcpy((char*)memory+0x3000,"/private/var/mobile/Media");assert(issue(fenced)==EPERM&&!token_count());
 setup();strcpy((char*)memory+0x3000,"/private/var/own/a");assert(issue(fenced)==EPERM);
 setup();strcpy((char*)memory+0x2000,"com.apple.app-sandbox.read");strcpy((char*)memory+0x3000,"/private/var/own/a");assert(!issue(fenced));
 fenced=NULL;reset_registry();
}
static void test_native_container_classes(void){
 const char*names[]={"com.apple.sandbox.container","com.apple.sandbox.application-group","com.apple.sandbox.system-container","com.apple.sandbox.system-group"};
 for(unsigned i=0;i<4;i++){
  reset_registry();setup();strcpy((char*)memory+0x2000,names[i]);
  strcpy((char*)memory+0x3000,"/private/var/mobile/Containers/Shared/AppGroup/FIXTURE");
  issueargs.flags=0x30000;issueargs.target_pid=processes[1].pid;issueargs.target_version=processes[1].version;
  assert(!issue(&processes[0]));assert(token_count()==1);
  assert(B2L_EXT_TOKEN_AT(0).class_id==i+3&&B2L_EXT_TOKEN_AT(0).writable);
  uint64_t handle;assert(consume(&processes[2],&handle)==EPERM);
  assert(!consume(&processes[1],&handle));assert(!release(&processes[1],handle));
  assert(!token_count()&&!handle_count());
 }
 /* Any other well-formed name is issued as such; a malformed one is refused. */
 const char*others[]={"com.apple.sandbox.application-group.extra","com.apple.logd.read-only","com.apple.assets.read"};
 for(unsigned i=0;i<3;i++){reset_registry();setup();strcpy((char*)memory+0x2000,others[i]);assert(!issue(&processes[0])&&B2L_EXT_TOKEN_AT(0).class_id==B2L_EXT_OTHER_CLASS);}
 const char*malformed[]={"","with space","new\nline","caf\xc3\xa9"};
 for(unsigned i=0;i<4;i++){reset_registry();setup();strcpy((char*)memory+0x2000,malformed[i]);assert(issue(&processes[0])==EINVAL&&!token_count());}
 setup();strcpy((char*)memory+0x2000,"com.apple.app-sandbox.read");assert(!issue(&processes[0]));assert(B2L_EXT_TOKEN_AT(0).class_id==1&&!B2L_EXT_TOKEN_AT(0).writable);
 b2l_extension_process_exit(&processes[0]);
}
static void test_tcc_native_file_class(void){
 const char*classes[]={"com.apple.tcc.kTCCServiceAddressBook","com.apple.tcc.kTCCServicePhotos"};
 for(unsigned i=0;i<2;i++){
 reset_registry();setup();strcpy((char*)memory+0x2000,classes[i]);strcpy((char*)memory+0x3000,"/");
 assert(!issue(&processes[0]));assert(B2L_EXT_TOKEN_AT(0).class_id==i+B2L_EXT_ADDRESSBOOK_CLASS);
 assert(!strcmp(B2L_EXT_TOKEN_AT(0).path,"/"));uint64_t h;assert(!consume(&processes[1],&h));assert(!release(&processes[1],h));assert(!token_count());
 assert(!issue(&processes[0]));assert(!consume(&processes[1],&h));
 struct b2l_ext_release_args a={0,0,0x3000};putargs(&a,sizeof(a));assert(b2l_extension_syscall(&processes[2],7,0x1000)==ENOENT);
 putargs(&a,sizeof(a));assert(!b2l_extension_syscall(&processes[1],7,0x1000));assert(!token_count()&&!handle_count());
 }
 struct b2l_ext_release_args a={0,0,0x3000};uint64_t h;
 const char*more[]={"com.apple.tcc.kTCCServiceMediaLibrary","com.apple.tcc.kTCCServicePhotosAdd","com.apple.tcc.kTCCServiceCalendar"};
 for(unsigned i=0;i<3;i++){reset_registry();setup();strcpy((char*)memory+0x2000,more[i]);strcpy((char*)memory+0x3000,"/");assert(!issue(&processes[0])&&B2L_EXT_TOKEN_AT(0).class_id==B2L_EXT_TCC_CLASS);
  assert(!consume(&processes[1],&h));putargs(&a,sizeof(a));assert(!b2l_extension_syscall(&processes[1],7,0x1000)&&!token_count()&&!handle_count());}
 const char*bad[]={"com.apple.tcc.","com.apple.tcc.kTCCService","com.apple.assets.read"};
 for(unsigned i=0;i<3;i++){setup();strcpy((char*)memory+0x2000,bad[i]);strcpy((char*)memory+0x3000,"/");assert(issue(&processes[0])==EINVAL&&!token_count());}
 setup();strcpy((char*)memory+0x2000,"com.apple.tcc.kTCCServiceAddressBook");strcpy((char*)memory+0x3000,"/../");assert(issue(&processes[0])==EINVAL);
 setup();strcpy((char*)memory+0x3000,"/");assert(issue(&processes[0])==EINVAL);
 /* Root path release cannot retire a different class, even for its owner. */
 setup();assert(!issue(&processes[0]));assert(!consume(&processes[1],&h));strcpy((char*)memory+0x3000,"/");putargs(&a,sizeof(a));assert(b2l_extension_syscall(&processes[1],7,0x1000)==ENOENT);assert(handle_count()==1);assert(!release(&processes[1],h));
}
/* The kinds libsystem_sandbox asks for: 1 a service, 2 a driver class, 3 no resource. */
static void test_resource_kinds(void){
 reset_registry();uint64_t h;
 setup();strcpy((char*)memory+0x2000,"com.apple.tcc.kTCCServiceMediaLibrary");issueargs.type=B2L_EXT_GENERIC;issueargs.resource=0;
 assert(!issue(&processes[0])&&!B2L_EXT_TOKEN_AT(0).path[0]);assert(!consume(&processes[1],&h)&&!release(&processes[1],h)&&!token_count());
 for(unsigned type=B2L_EXT_MACH;type<=B2L_EXT_IOKIT_CLASS;type++){
  reset_registry();setup();strcpy((char*)memory+0x2000,"com.apple.app-sandbox.mach");strcpy((char*)memory+0x3000,"com.apple.Sharing.AirDrop");issueargs.type=type;
  issueargs.flags=0x30000;issueargs.target_pid=processes[1].pid;issueargs.target_version=processes[1].version;
  assert(!issue(&processes[0])&&B2L_EXT_TOKEN_AT(0).type==type);assert(consume(&processes[2],&h)==EPERM);assert(!consume(&processes[1],&h));
  /* a release by path retires files only */
  struct b2l_ext_release_args a={0,0,0x3000};strcpy((char*)memory+0x3000,"/private/var");putargs(&a,sizeof(a));assert(b2l_extension_syscall(&processes[1],7,0x1000)==ENOENT);
  assert(!release(&processes[1],h)&&!token_count()&&!handle_count());
  setup();issueargs.type=type;issueargs.resource=0;assert(issue(&processes[0])==EINVAL);
  setup();issueargs.type=type;strcpy((char*)memory+0x3000,"");assert(issue(&processes[0])==EINVAL);
  setup();issueargs.type=type;strcpy((char*)memory+0x3000,"a\nb");assert(issue(&processes[0])==EINVAL&&!token_count());
 }
 setup();issueargs.type=B2L_EXT_TYPES;assert(issue(&processes[0])==ENOTSUP);setup();issueargs.type=UINT64_MAX;assert(issue(&processes[0])==ENOTSUP);
 const char*paths[][2]={{"/private//var","/private/var"},{"/private/var/","/private/var"},{"//private///var//","/private/var"}};
 for(unsigned i=0;i<3;i++){reset_registry();setup();strcpy((char*)memory+0x3000,paths[i][0]);assert(!issue(&processes[0])&&!strcmp(B2L_EXT_TOKEN_AT(0).path,paths[i][1]));}
 reset_registry();
}
static unsigned occurrences(const char*text,const char*needle){unsigned n=0;while((text=strstr(text,needle))){n++;text+=strlen(needle);}return n;}
static void test_issue_trace_budgets(void){
 for(unsigned i=0;i<100;i++)b2l_ext_issue_trace(&processes[0],"com.apple.tcc.kTCCServiceAddressBook",0,0,EINVAL);
 assert(occurrences(diag_output,"class=com.apple.tcc.kTCCServiceAddressBook ")==4);
 b2l_ext_issue_trace(&processes[0],"com.apple.tcc.kTCCServicePhotos",0,0,ENOTSUP);
 assert(strstr(diag_output,"class=com.apple.tcc.kTCCServicePhotos type=0 flags=0x0 error="));
 size_t before=diag_used;
 for(unsigned i=0;i<100;i++)b2l_ext_issue_trace(&processes[0],"forged.class",0,0,ENOTSUP);
 assert(occurrences(diag_output,"class=forged.class ")==4&&diag_used-before<640);
 b2l_ext_issue_trace(&processes[0],NULL,3,0,ENOTSUP);assert(strstr(diag_output,"class=- type=3"));
}
static void test_copy_rollback(void){
 reset_registry();setup();fail_write=true;assert(issue(&processes[0])==EFAULT&&!token_count());fail_write=false;assert(!issue(&processes[0]));
 uint64_t h;fail_write=true;assert(consume(&processes[1],&h)==EFAULT&&token_count()==1&&!handle_count());fail_write=false;
 assert(!consume(&processes[1],&h));assert(!release(&processes[1],h));
 setup();issueargs.token=UINT64_MAX;assert(issue(&processes[0])==EFAULT&&!token_count());
 assert(b2l_extension_syscall(&processes[0],5,UINT64_MAX)==EFAULT);
}
static void test_bindings_and_exit(void){
 reset_registry();setup();issueargs.flags=0x30000;issueargs.target_pid=processes[1].pid;issueargs.target_version=processes[1].version+1;assert(issue(&processes[0])==ESRCH);
 issueargs.target_version--;assert(!issue(&processes[0]));uint64_t h;assert(consume(&processes[2],&h)==EPERM);assert(!consume(&processes[1],&h));
 b2l_extension_process_exit(&processes[1]);assert(!token_count()&&!handle_count());assert(release(&processes[1],h)==ENOENT);
 setup();assert(!issue(&processes[0]));b2l_extension_process_exit(&processes[0]);assert(!token_count());
 setup();assert(!issue(&processes[0]));assert(!consume(&processes[1],&h));b2l_extension_process_exit(&processes[0]);assert(token_count()==1);b2l_extension_process_exit(&processes[1]);assert(!token_count()&&!handle_count());
 setup();issueargs.flags=0x10000;issueargs.target_pid=processes[1].pid;assert(!issue(&processes[0]));processes[1].unique++;
 assert(consume(&processes[1],&h)==EPERM);processes[1].unique--;b2l_extension_process_exit(&processes[1]);
}
static uint64_t release_during_copy_handle;
static void release_during_copy(void){assert(!release(&processes[1],release_during_copy_handle));}
static void exit_target_during_copy(void){b2l_extension_process_exit(&processes[1]);}
static void test_publication_races(void){
 reset_registry();setup();assert(!issue(&processes[0]));uint64_t h;
 assert(!consume(&processes[1],&release_during_copy_handle));
 on_copyout=release_during_copy;fail_write=true;
 assert(consume(&processes[1],&h)==EFAULT);fail_write=false;
 assert(!token_count()&&!handle_count());
 setup();issueargs.flags=0x30000;issueargs.target_pid=processes[1].pid;issueargs.target_version=processes[1].version;
 on_copyout=exit_target_during_copy;assert(issue(&processes[0])==ESRCH);
 assert(!token_count()&&!handle_count());
}
static void test_validation(void){
 reset_registry();const char*bad[]={"","relative","/","//","/private/./var","/private/../var","/private/var/..","/private/var\n"};
 for(unsigned i=0;i<sizeof(bad)/sizeof(bad[0]);i++){setup();strcpy((char*)memory+0x3000,bad[i]);assert(issue(&processes[0])==EINVAL);}
 setup();issueargs.flags=0x20000;assert(issue(&processes[0])==EINVAL);setup();issueargs.flags=0x40000;assert(issue(&processes[0])==EINVAL);
 setup();memset(memory+0x3000,'x',1024);assert(issue(&processes[0])==ENAMETOOLONG);
 setup();assert(!issue(&processes[0]));uint64_t h;memory[0x4009]='X';assert(consume(&processes[1],&h)==EINVAL);
 memory[0x4009]='a';assert(consume(&processes[1],&h)==ENOENT);struct b2l_ext_consume_args a={0x4000,UINT64_MAX,0x5000};putargs(&a,sizeof(a));assert(b2l_extension_syscall(&processes[1],6,0x1000)==EINVAL);
 reset_registry();setup();active=false;assert(issue(&processes[0])==ENOPOLICY);active=true;processes[0].is64=false;assert(issue(&processes[0])==ENOPOLICY);processes[0].is64=true;
 assert(b2l_extension_syscall(NULL,5,0x1000)==ENOPOLICY);assert(b2l_extension_syscall(&processes[0],99,0)==ENOTSUP);
}
static void test_capacity_and_path_release(void){
 reset_registry();setup();for(unsigned i=0;i<1024;i++)assert(!issue(&processes[0]));
 assert(token_count()==1024&&B2L_EXT_TOKENS>=1024);
 strcpy((char*)memory+0x2000,"com.apple.tcc.kTCCServicePhotos");strcpy((char*)memory+0x3000,"/");assert(!issue(&processes[0]));
 uint64_t photos;assert(!consume(&processes[1],&photos));assert(!release(&processes[1],photos));
 reset_registry();setup();unsigned target=B2L_EXT_TOKENS;while(token_count()<target)assert(!issue(&processes[0]));
 allocation_fail=true;assert(issue(&processes[0])==ENOMEM);allocation_fail=false;
 assert(!issue(&processes[0]));b2l_extension_process_exit(&processes[0]);assert(!token_count());
 setup();assert(!issue(&processes[0]));uint64_t h;for(unsigned i=0;i<2048;i++)assert(!consume(&processes[1],&h));unsigned target_handles=B2L_EXT_HANDLES;while(handle_count()<target_handles)assert(!consume(&processes[1],&h));allocation_fail=true;assert(consume(&processes[1],&h)==ENOMEM);allocation_fail=false;assert(!consume(&processes[1],&h));
 struct b2l_ext_release_args a={0,0,0x3000};putargs(&a,sizeof(a));assert(!b2l_extension_syscall(&processes[1],7,0x1000));assert(!handle_count()&&!token_count());
 struct b2l_ext_last_args last={1,0,0,0x6000};putargs(&last,sizeof(last));assert(b2l_extension_syscall(&processes[1],0x50,0x1000)==ENOTSUP);
}
static void *worker(void*arg){unsigned i=(unsigned)(uintptr_t)arg;for(unsigned n=0;n<300;n++){setup();struct b2l_ext_issue_args a=issueargs;putargs(&a,sizeof(a));assert(!b2l_extension_syscall(&processes[i],5,0x1000));uint64_t h;assert(!consume(&processes[i],&h));assert(!release(&processes[i],h));}return NULL;}
static void test_concurrency(void){reset_registry();pthread_t ts[8];for(unsigned i=0;i<8;i++)assert(!pthread_create(&ts[i],NULL,worker,(void*)(uintptr_t)i));for(unsigned i=0;i<8;i++)assert(!pthread_join(ts[i],NULL));assert(!token_count()&&!handle_count());}
int main(void){for(unsigned i=0;i<12;i++)processes[i]=(struct proc){10000+i,100+(int)i,20+i,true};test_issue_trace_budgets();test_native_container_classes();test_tcc_native_file_class();test_resource_kinds();test_reaches();test_basic();test_spent_tokens();test_copy_rollback();test_bindings_and_exit();test_publication_races();test_validation();test_capacity_and_path_release();test_concurrency();assert(!strstr(diag_output,"b2l-dev-"));assert(diag_used<16384);puts("B2L extension actual registry: native container and TCC file classes, service, driver and generic kinds, bounded per-class diagnostics, malformed-name rejection, ABI, transfer/owner/refcount, copies/rollback, forged/stale/bound tokens, malformed input, tokens good after a release and an exit, their limit, growth beyond old limits, Photos after 1024 issues, ENOMEM rollback, exit cleanup and 8-thread concurrency passed");}
'''
with tempfile.TemporaryDirectory(prefix='b2l-ext-test-') as td:
    d=pathlib.Path(td);(d/'test.c').write_text(body)
    compiler=os.getenv('CLANG') or shutil.which('clang');assert compiler
    subprocess.run([compiler,'-std=c11','-Wall','-Wextra','-Werror','-g','-pthread','-fsanitize=address,undefined','-fno-omit-frame-pointer',str(d/'test.c'),'-o',str(d/'test')],check=True)
    subprocess.run([str(d/'test')],check=True)

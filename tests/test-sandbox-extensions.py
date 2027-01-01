#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""The sandbox extensions as they are in the kernel (b2l_sandbox_extensions.h), under ASan/UBSan where there is one: a token says by itself
what it is for and is none of ours when a single character of it is another; none is kept, so there is no number of them that is too many
(boot 198: Spotlight's index asked for 16384 and the camera got no more); what a program holds goes with its release or its end, and every
byte with it. SHA-256 is the test's own, checked with FIPS 180-4's example, and the digest with RFC 4231's. Then the file broken in each
way that matters."""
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
static atomic_long live;
static void *kalloc_data(size_t n,int flags){assert(!lock_depth&&flags==3);if(allocation_fail)return NULL;atomic_fetch_add(&live,1);return calloc(1,n);}
static void kfree_data(void*p,size_t n){assert(!lock_depth&&n);(void)n;atomic_fetch_sub(&live,1);free(p);}
#define kalloc_type(t,n,f) ((t*)grown((n)*sizeof(t),f))
#define kfree_type(t,n,p) free(p)
static void *grown(size_t n,int flags){assert(!lock_depth&&flags==3);return allocation_fail?NULL:calloc(1,n);}
/* libkern/crypto/sha2.h: FIPS 180-4 */
#define SHA256_DIGEST_LENGTH 32
#define SHA256_BLOCK_LENGTH 64
typedef struct{uint32_t h[8];uint8_t b[64];uint64_t n;}SHA256_CTX;
static uint32_t ror(uint32_t x,int n){return x>>n|x<<(32-n);}
static void sha_block(SHA256_CTX*c){static const uint32_t k[64]={0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2};
 uint32_t w[64],v[8];for(int i=0;i<16;i++)w[i]=(uint32_t)c->b[4*i]<<24|(uint32_t)c->b[4*i+1]<<16|(uint32_t)c->b[4*i+2]<<8|c->b[4*i+3];
 for(int i=16;i<64;i++)w[i]=w[i-16]+(ror(w[i-15],7)^ror(w[i-15],18)^w[i-15]>>3)+w[i-7]+(ror(w[i-2],17)^ror(w[i-2],19)^w[i-2]>>10);
 memcpy(v,c->h,32);for(int i=0;i<64;i++){uint32_t x=v[7]+(ror(v[4],6)^ror(v[4],11)^ror(v[4],25))+((v[4]&v[5])^(~v[4]&v[6]))+k[i]+w[i],y=(ror(v[0],2)^ror(v[0],13)^ror(v[0],22))+((v[0]&v[1])^(v[0]&v[2])^(v[1]&v[2]));memmove(v+1,v,28);v[4]+=x;v[0]=x+y;}
 for(int i=0;i<8;i++)c->h[i]+=v[i];}
static void SHA256_Init(SHA256_CTX*c){static const uint32_t h[8]={0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19};memcpy(c->h,h,32);c->n=0;}
static void SHA256_Update(SHA256_CTX*c,const void*p,size_t n){assert(!lock_depth);for(size_t i=0;i<n;i++){c->b[c->n++&63]=((const uint8_t*)p)[i];if(!(c->n&63))sha_block(c);}}
static void SHA256_Final(void*out,SHA256_CTX*c){uint64_t bits=c->n*8;uint8_t one=0x80,zero=0,len[8];for(int i=0;i<8;i++)len[i]=(uint8_t)(bits>>(56-8*i));SHA256_Update(c,&one,1);while((c->n&63)!=56)SHA256_Update(c,&zero,1);SHA256_Update(c,len,8);for(int i=0;i<32;i++)((uint8_t*)out)[i]=(uint8_t)(c->h[i/4]>>(24-8*(i&3)));}
/* round 154, b2l_sandbox_fence.h: which process may not hand on what it names */
static proc_t fenced;static bool may_issue(proc_t p,const char*path,bool write){return p!=fenced||(!write&&strncmp(path,"/private/var/own",16)==0);}
#define B2L_EXT_MAY_ISSUE(p,path,write) may_issue(p,path,write)
'''+f'\n#include "{header.parent}/b2l_fence_rules.h"\n#include "@HEADER@"\n'+r'''
static struct b2l_ext_issue_args issueargs;
#define TOKEN ((char*)memory+0x4000)
static void putargs(const void*a,size_t n){memcpy(memory+0x1000,a,n);}
static void setup(void){memset(memory,0,sizeof(memory));fail_write=false;strcpy((char*)memory+0x2000,"com.apple.app-sandbox.read-write");strcpy((char*)memory+0x3000,"/private/var/mobile/Library/Test");issueargs=(struct b2l_ext_issue_args){0x2000,0,0x3000,0,0x4000,0,0};}
static int issue(proc_t p){putargs(&issueargs,sizeof(issueargs));return b2l_extension_syscall(p,5,0x1000);}
static int consume_as(proc_t p,uint64_t length,uint64_t*out){struct b2l_ext_consume_args a={0x4000,length,0x5000};putargs(&a,sizeof(a));int e=b2l_extension_syscall(p,6,0x1000);if(!e)memcpy(out,memory+0x5000,8);return e;}
static int consume(proc_t p,uint64_t*out){return consume_as(p,strlen(TOKEN)+1,out);}
static int release(proc_t p,uint64_t handle){struct b2l_ext_release_args a={handle,0,0};putargs(&a,sizeof(a));return b2l_extension_syscall(p,7,0x1000);}
static int release_path(proc_t p,const char*path){struct b2l_ext_release_args a={0,0,0x3000};strcpy((char*)memory+0x3000,path);putargs(&a,sizeof(a));return b2l_extension_syscall(p,7,0x1000);}
static unsigned handle_count(void){unsigned n=0;for(unsigned i=0;i<B2L_EXT_HANDLES;i++)n+=B2L_EXT_HANDLE_AT(i).used;return n;}
static const struct b2l_ext_handle_entry*held(uint64_t handle){for(unsigned i=0;i<B2L_EXT_HANDLES;i++)if(B2L_EXT_HANDLE_AT(i).used&&B2L_EXT_HANDLE_AT(i).handle==handle)return &B2L_EXT_HANDLE_AT(i);return NULL;}
/* nothing is held, and no memory either */
static void empty(void){if(handle_count()||live)printf("%u held, %ld pieces of memory\n",handle_count(),(long)live);assert(!handle_count()&&!live);}
static void for_process(unsigned i){issueargs.flags=0x30000;issueargs.target_pid=processes[i].pid;issueargs.target_version=processes[i].version;}
static void test_digest(void){
 SHA256_CTX c;uint8_t d[32];SHA256_Init(&c);SHA256_Update(&c,"abc",3);SHA256_Final(d,&c);assert(d[0]==0xba&&d[1]==0x78&&d[30]==0x15&&d[31]==0xad);
 uint8_t key[32]={0};memset(key,0x0b,20);b2l_ext_digest(key,"Hi There",8,d);  /* RFC 4231, 4.2 */
 static const uint8_t is[32]={0xb0,0x34,0x4c,0x61,0xd8,0xdb,0x38,0x53,0x5c,0xa8,0xaf,0xce,0xaf,0x0b,0xf1,0x2b,0x88,0x1d,0xc2,0x00,0xc9,0x83,0x3d,0xa7,0x26,0xe9,0x37,0x6c,0x2e,0x32,0xcf,0xf7};
 assert(!memcmp(d,is,32));
}
static void test_basic(void){
 uint64_t h,h2;setup();assert(!issue(&processes[0]));static const uint8_t none[32];assert(b2l_ext_keyed&&memcmp(b2l_ext_key,none,32));assert(!live&&!memcmp(TOKEN,"b2l-dev-",8)&&strlen(TOKEN)+1<=B2L_EXT_TOKEN);
 assert(strstr(TOKEN,";0;0000000000000000;com.apple.app-sandbox.read-write;/private/var/mobile/Library/Test")==TOKEN+B2L_EXT_HEAD);
 assert(!consume(&processes[1],&h)&&h>0&&h<=INT64_MAX);assert(!consume(&processes[1],&h2)&&h2!=h);assert(handle_count()==2&&live==2);
 assert(release(&processes[2],h)==ENOENT&&handle_count()==2);assert(!release(&processes[1],h));assert(release(&processes[1],h)==ENOENT);
 assert(!release(&processes[1],h2));empty();
 /* good until the restart: after a release, after the end of who issued it, for anyone */
 b2l_extension_process_exit(&processes[0]);assert(!consume(&processes[2],&h)&&!consume(&processes[3],&h2)&&!release(&processes[2],h));
 b2l_extension_process_exit(&processes[3]);assert(release(&processes[3],h2)==ENOENT);empty();
 assert(!consume(&processes[1],&h)&&!release(&processes[1],h));empty();
 /* the same is asked twice: the same token, as with the native provider */
 char first[200];strcpy(first,TOKEN);setup();assert(!issue(&processes[5])&&!strcmp(first,TOKEN));
}
/* Not one character of it may be another, and what is no token is not read past its end. */
static void test_forged(void){
 uint64_t h;setup();for_process(1);assert(!issue(&processes[0]));char good[400];strcpy(good,TOKEN);const size_t n=strlen(good);
 for(size_t i=0;i<n;i++){strcpy(TOKEN,good);TOKEN[i]=good[i]=='a'?'b':'a';const int e=consume(&processes[1],&h);assert(e==(i<8?EINVAL:ENOENT));}
 for(size_t i=0;i<=n;i++){strcpy(TOKEN,good);TOKEN[i]=0;assert(i==n?!consume(&processes[1],&h):consume(&processes[1],&h)==(i<72?EINVAL:ENOENT));}
 assert(!release(&processes[1],h));
 for(size_t i=8;i<72;i++){strcpy(TOKEN,good);TOKEN[i]=i&1?'A':'g';assert(consume(&processes[1],&h)==EINVAL);}
 strcpy(TOKEN,good);strcpy(TOKEN+n,"/x");assert(consume(&processes[1],&h)==ENOENT);
 /* meant for another: only with its number changed, and then it is none of ours */
 strcpy(TOKEN,good);assert(consume(&processes[2],&h)==EPERM);snprintf(TOKEN+75,17,"%016llx",(unsigned long long)processes[2].unique);TOKEN[91]=';';assert(strlen(TOKEN)==n&&consume(&processes[2],&h)==ENOENT);
 /* lengths that lie */
 strcpy(TOKEN,good);TOKEN[n+1]=0;assert(consume_as(&processes[1],n,&h)==EINVAL&&consume_as(&processes[1],n+2,&h)==EINVAL&&consume_as(&processes[1],72,&h)==EINVAL&&consume_as(&processes[1],0,&h)==EINVAL&&consume_as(&processes[1],B2L_EXT_TOKEN+1,&h)==EINVAL&&consume_as(&processes[1],UINT64_MAX,&h)==EINVAL);
 /* another start's: another key */
 const uint8_t was=b2l_ext_key[31];b2l_ext_key[31]^=1;assert(consume(&processes[1],&h)==ENOENT);b2l_ext_key[31]=was;assert(!consume(&processes[1],&h));b2l_extension_process_exit(&processes[1]);empty();
 /* the longest there are */
 setup();memset(memory+0x2000,'c',95);memory[0x3000]='/';memset(memory+0x3001,'p',1022);assert(!issue(&processes[0]));assert(strlen(TOKEN)+1<=B2L_EXT_TOKEN&&strlen(TOKEN)>1200);
 assert(!consume(&processes[1],&h)&&strlen(held(h)->path)==1023&&!release(&processes[1],h));empty();
 setup();memset(memory+0x2000,'c',96);assert(issue(&processes[0])==ENAMETOOLONG);setup();memory[0x3000]='/';memset(memory+0x3001,'p',1023);assert(issue(&processes[0])==ENAMETOOLONG);
 /* what parts a token's words, in a class: no; in a path, which is the last: yes */
 setup();strcpy((char*)memory+0x2000,"com.apple;read");assert(issue(&processes[0])==EINVAL);
 setup();strcpy((char*)memory+0x3000,"/private/a;b;/c");assert(!issue(&processes[0])&&!consume(&processes[1],&h)&&!strcmp(held(h)->path,"/private/a;b;/c")&&!release(&processes[1],h));empty();
}
/* Boot 198: an index asks for one for every file there is, gives them to nobody, and lives on. */
static void test_as_many_as_wanted(void){
 uint64_t h;for(unsigned i=0;i<70000;i++){if(i%64==0)setup();strcpy((char*)memory+0x2000,"com.apple.spotlight-indexable");assert(!issue(&processes[0]));}
 assert(!live&&b2l_ext_handle_capacity==B2L_EXT_HANDLE_CHUNK);
 setup();strcpy((char*)memory+0x2000,"com.apple.tcc.kTCCServiceCamera");issueargs.type=B2L_EXT_GENERIC;issueargs.resource=0;
 assert(!issue(&processes[2])&&!consume(&processes[1],&h)&&!release(&processes[1],h));empty();
}
/* Round 154: what an extension reaches for the fence, and that an app hands on only its own. */
static void test_reaches(void){
 uint64_t h;setup();strcpy((char*)memory+0x3000,"/var/mobile/Media/DCIM/");
 assert(!issue(&processes[0])&&!b2l_ext_reaches(processes[1].unique,"/private/var/mobile/Media/DCIM/a",false));   /* issued, not held */
 assert(!consume(&processes[1],&h));
 assert(b2l_ext_reaches(processes[1].unique,"/private/var/mobile/Media/DCIM/a",true)&&b2l_ext_reaches(processes[1].unique,"/private/var/mobile/Media/DCIM",false));
 assert(!b2l_ext_reaches(processes[2].unique,"/private/var/mobile/Media/DCIM/a",false)&&!b2l_ext_reaches(processes[1].unique,"/private/var/mobile/Media/DCIMx",false));
 assert(!release(&processes[1],h)&&!b2l_ext_reaches(processes[1].unique,"/private/var/mobile/Media/DCIM/a",false));
 /* one that says read lets read; one for a service, or for "/", opens no file */
 const char*readers[]={"com.apple.app-sandbox.read","com.apple.quicklook.readonly","com.apple.assets.read"};
 for(unsigned i=0;i<3;i++){setup();strcpy((char*)memory+0x2000,readers[i]);strcpy((char*)memory+0x3000,"/private/var/x");
  assert(!issue(&processes[0])&&!consume(&processes[1],&h)&&b2l_ext_reaches(processes[1].unique,"/private/var/x/y",false)&&!b2l_ext_reaches(processes[1].unique,"/private/var/x/y",true)&&!release(&processes[1],h));}
 setup();strcpy((char*)memory+0x2000,"com.apple.tcc.kTCCServicePhotos");strcpy((char*)memory+0x3000,"/");
 assert(!issue(&processes[0])&&!consume(&processes[1],&h)&&!b2l_ext_reaches(processes[1].unique,"/private/var/mobile/Media/a",false)&&!release(&processes[1],h));
 setup();issueargs.type=B2L_EXT_MACH;assert(!issue(&processes[0])&&!consume(&processes[1],&h)&&!b2l_ext_reaches(processes[1].unique,"/private/var/mobile/Library/Test",false)&&!release(&processes[1],h));
 setup();fenced=&processes[4];strcpy((char*)memory+0x3000,"/private/var/mobile/Media");assert(issue(fenced)==EPERM&&!TOKEN[0]);
 setup();strcpy((char*)memory+0x3000,"/private/var/own/a");assert(issue(fenced)==EPERM);
 setup();strcpy((char*)memory+0x2000,"com.apple.app-sandbox.read");strcpy((char*)memory+0x3000,"/private/var/own/a");assert(!issue(fenced));
 fenced=NULL;empty();
}
static void test_classes(void){
 const char*names[]={"com.apple.sandbox.container","com.apple.sandbox.application-group","com.apple.sandbox.system-container","com.apple.sandbox.system-group"};uint64_t handle;
 for(unsigned i=0;i<4;i++){
  setup();strcpy((char*)memory+0x2000,names[i]);strcpy((char*)memory+0x3000,"/private/var/mobile/Containers/Shared/AppGroup/FIXTURE");for_process(1);
  assert(!issue(&processes[0]));assert(consume(&processes[2],&handle)==EPERM);assert(!consume(&processes[1],&handle));
  assert(held(handle)->class_id==i+3&&held(handle)->writable);assert(!release(&processes[1],handle));empty();
 }
 /* Any other well-formed name is issued as such; a malformed one is refused. */
 const char*others[]={"com.apple.sandbox.application-group.extra","com.apple.logd.read-only","com.apple.assets.read"};
 for(unsigned i=0;i<3;i++){setup();strcpy((char*)memory+0x2000,others[i]);assert(!issue(&processes[0])&&!consume(&processes[1],&handle)&&held(handle)->class_id==B2L_EXT_OTHER_CLASS&&held(handle)->writable==(i==0)&&!release(&processes[1],handle));}
 const char*malformed[]={"","with space","new\nline","caf\xc3\xa9"};
 for(unsigned i=0;i<4;i++){setup();strcpy((char*)memory+0x2000,malformed[i]);assert(issue(&processes[0])==EINVAL&&!TOKEN[0]);}
 setup();strcpy((char*)memory+0x2000,"com.apple.app-sandbox.read");assert(!issue(&processes[0])&&!consume(&processes[1],&handle));assert(held(handle)->class_id==1&&!held(handle)->writable&&!release(&processes[1],handle));empty();
}
static void test_tcc_native_file_class(void){
 const char*classes[]={"com.apple.tcc.kTCCServiceAddressBook","com.apple.tcc.kTCCServicePhotos","com.apple.tcc.kTCCServiceMediaLibrary","com.apple.tcc.kTCCServicePhotosAdd","com.apple.tcc.kTCCServiceCalendar"};uint64_t h;
 for(unsigned i=0;i<5;i++){
 setup();strcpy((char*)memory+0x2000,classes[i]);strcpy((char*)memory+0x3000,"/");assert(!issue(&processes[0])&&!consume(&processes[1],&h));
 assert(held(h)->class_id==(i<2?i+B2L_EXT_ADDRESSBOOK_CLASS:B2L_EXT_TCC_CLASS)&&!strcmp(held(h)->path,"/"));assert(!release(&processes[1],h));
 assert(!consume(&processes[1],&h));assert(release_path(&processes[2],"/")==ENOENT);assert(!release_path(&processes[1],"/"));empty();
 }
 const char*bad[]={"com.apple.tcc.","com.apple.tcc.kTCCService","com.apple.assets.read"};
 for(unsigned i=0;i<3;i++){setup();strcpy((char*)memory+0x2000,bad[i]);strcpy((char*)memory+0x3000,"/");assert(issue(&processes[0])==EINVAL);}
 setup();strcpy((char*)memory+0x2000,"com.apple.tcc.kTCCServiceAddressBook");strcpy((char*)memory+0x3000,"/../");assert(issue(&processes[0])==EINVAL);
 setup();strcpy((char*)memory+0x3000,"/");assert(issue(&processes[0])==EINVAL);
 /* Root path release cannot retire a different class, even for its owner. */
 setup();assert(!issue(&processes[0]));assert(!consume(&processes[1],&h));assert(release_path(&processes[1],"/")==ENOENT);assert(handle_count()==1&&!release(&processes[1],h));empty();
}
/* The kinds libsystem_sandbox asks for: 1 a service, 2 a driver class, 3 no resource. */
static void test_resource_kinds(void){
 uint64_t h;setup();strcpy((char*)memory+0x2000,"com.apple.tcc.kTCCServiceMediaLibrary");issueargs.type=B2L_EXT_GENERIC;issueargs.resource=0;
 assert(!issue(&processes[0])&&!consume(&processes[1],&h)&&!held(h)->path[0]&&held(h)->type==B2L_EXT_GENERIC&&!release(&processes[1],h));empty();
 for(unsigned type=B2L_EXT_MACH;type<=B2L_EXT_IOKIT_CLASS;type++){
  setup();strcpy((char*)memory+0x2000,"com.apple.app-sandbox.mach");strcpy((char*)memory+0x3000,"com.apple.Sharing.AirDrop");issueargs.type=type;for_process(1);
  assert(!issue(&processes[0]));assert(consume(&processes[2],&h)==EPERM);assert(!consume(&processes[1],&h)&&held(h)->type==type);
  /* a release by path retires files only */
  assert(release_path(&processes[1],"/private/var")==ENOENT);assert(!release(&processes[1],h));empty();
  setup();issueargs.type=type;issueargs.resource=0;assert(issue(&processes[0])==EINVAL);
  setup();issueargs.type=type;strcpy((char*)memory+0x3000,"");assert(issue(&processes[0])==EINVAL);
  setup();issueargs.type=type;strcpy((char*)memory+0x3000,"a\nb");assert(issue(&processes[0])==EINVAL);
 }
 /* a service whose name is a path's is no file */
 setup();strcpy((char*)memory+0x3000,"/private/var");issueargs.type=B2L_EXT_MACH;assert(!issue(&processes[0])&&!consume(&processes[1],&h)&&release_path(&processes[1],"/private/var")==ENOENT&&!release(&processes[1],h));
 setup();issueargs.type=B2L_EXT_TYPES;assert(issue(&processes[0])==ENOTSUP);setup();issueargs.type=UINT64_MAX;assert(issue(&processes[0])==ENOTSUP);
 const char*paths[][2]={{"/private//var","/private/var"},{"/private/var/","/private/var"},{"//private///var//","/private/var"}};
 for(unsigned i=0;i<3;i++){setup();strcpy((char*)memory+0x3000,paths[i][0]);assert(!issue(&processes[0])&&!consume(&processes[1],&h)&&!strcmp(held(h)->path,paths[i][1])&&!release_path(&processes[1],paths[i][0]));}
 empty();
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
static uint64_t release_during_copy_handle;
static void release_during_copy(void){assert(!release(&processes[1],release_during_copy_handle));}
static void exit_during_copy(void){b2l_extension_process_exit(&processes[1]);}
static void test_copies_that_fail(void){
 uint64_t h;setup();fail_write=true;assert(issue(&processes[0])==EFAULT);fail_write=false;assert(!issue(&processes[0]));
 fail_write=true;assert(consume(&processes[1],&h)==EFAULT);fail_write=false;empty();
 setup();issueargs.token=UINT64_MAX;assert(issue(&processes[0])==EFAULT);assert(b2l_extension_syscall(&processes[0],5,UINT64_MAX)==EFAULT);
 struct b2l_ext_consume_args a={UINT64_MAX-50,100,0x5000};putargs(&a,sizeof(a));assert(b2l_extension_syscall(&processes[1],6,0x1000)==EFAULT);empty();
 setup();assert(!issue(&processes[0])&&!consume(&processes[1],&release_during_copy_handle));
 on_copyout=release_during_copy;fail_write=true;assert(consume(&processes[1],&h)==EFAULT);fail_write=false;empty();
 on_copyout=exit_during_copy;assert(consume(&processes[1],&h)==ESRCH);empty();
 allocation_fail=true;assert(consume(&processes[1],&h)==ENOMEM&&issue(&processes[0])==ENOMEM);allocation_fail=false;empty();
}
static void test_bindings_and_exit(void){
 uint64_t h;setup();for_process(1);issueargs.target_version++;assert(issue(&processes[0])==ESRCH);
 issueargs.target_version--;assert(!issue(&processes[0]));assert(consume(&processes[2],&h)==EPERM);assert(!consume(&processes[1],&h));
 b2l_extension_process_exit(&processes[1]);empty();assert(release(&processes[1],h)==ENOENT);
 setup();assert(!issue(&processes[0])&&!consume(&processes[1],&h));b2l_extension_process_exit(&processes[0]);assert(handle_count()==1);b2l_extension_process_exit(&processes[1]);empty();
 setup();issueargs.flags=0x10000;issueargs.target_pid=processes[1].pid;assert(!issue(&processes[0]));processes[1].unique++;
 assert(consume(&processes[1],&h)==EPERM);processes[1].unique--;
}
static void test_validation(void){
 const char*bad[]={"","relative","/","//","/private/./var","/private/../var","/private/var/..","/private/var\n"};uint64_t h;
 for(unsigned i=0;i<sizeof(bad)/sizeof(bad[0]);i++){setup();strcpy((char*)memory+0x3000,bad[i]);assert(issue(&processes[0])==EINVAL);}
 setup();issueargs.flags=0x20000;assert(issue(&processes[0])==EINVAL);setup();issueargs.flags=0x40000;assert(issue(&processes[0])==EINVAL);
 setup();active=false;assert(issue(&processes[0])==ENOPOLICY);active=true;processes[0].is64=false;assert(issue(&processes[0])==ENOPOLICY);processes[0].is64=true;
 assert(b2l_extension_syscall(NULL,5,0x1000)==ENOPOLICY);assert(b2l_extension_syscall(&processes[0],99,0)==ENOTSUP);
 setup();assert(!issue(&processes[0]));struct b2l_ext_consume_args a={0x4000,strlen(TOKEN)+1,0};putargs(&a,sizeof(a));assert(b2l_extension_syscall(&processes[1],6,0x1000)==EINVAL);(void)h;empty();
}
static void test_many_held(void){
 uint64_t h,mine;setup();assert(!issue(&processes[0])&&!consume(&processes[2],&mine));
 for(unsigned i=0;i<9000;i++)assert(!consume(&processes[1],&h));
 assert(strstr(diag_output,"B2L EXT: 4096 extensions are held, 4095 of them by pid 101\n")&&strstr(diag_output,"B2L EXT: 8192 extensions are held, 8191 of them by pid 101\n"));
 while(handle_count()<B2L_EXT_HANDLES)assert(!consume(&processes[1],&h));
 allocation_fail=true;assert(consume(&processes[1],&h)==ENOMEM);allocation_fail=false;
 assert(!release_path(&processes[1],"/private/var/mobile/Library/Test"));assert(handle_count()==1&&live==1);
 setup();assert(!issue(&processes[0]));for(unsigned i=0;i<16*3;i++)assert(!consume(&processes[1],&h));b2l_extension_process_exit(&processes[1]);assert(handle_count()==1);
 assert(!release(&processes[2],mine));empty();
 struct b2l_ext_last_args last={1,0,0,0x6000};putargs(&last,sizeof(last));assert(b2l_extension_syscall(&processes[1],0x50,0x1000)==ENOTSUP);
 /* as many at once as there can be, and one more */
 b2l_ext_handle_capacity=B2L_EXT_HANDLE_CHUNK*B2L_EXT_CHUNKS;struct b2l_ext_handle_entry*was[B2L_EXT_CHUNKS];memcpy(was,b2l_ext_handle_chunks,sizeof(was));
 static struct b2l_ext_handle_entry full[B2L_EXT_HANDLE_CHUNK];for(unsigned i=0;i<B2L_EXT_HANDLE_CHUNK;i++)full[i]=(struct b2l_ext_handle_entry){.handle=1,.used=true};
 for(unsigned i=0;i<B2L_EXT_CHUNKS;i++)b2l_ext_handle_chunks[i]=full;setup();assert(!issue(&processes[0])&&consume(&processes[1],&h)==ENOSPC&&!live);
 memcpy(b2l_ext_handle_chunks,was,sizeof(was));unsigned n=0;while(n<B2L_EXT_CHUNKS&&was[n])n++;b2l_ext_handle_capacity=n*B2L_EXT_HANDLE_CHUNK;empty();
}
static void *worker(void*arg){unsigned i=(unsigned)(uintptr_t)arg;
 for(unsigned n=0;n<300;n++){setup();struct b2l_ext_issue_args a=issueargs;putargs(&a,sizeof(a));assert(!b2l_extension_syscall(&processes[i],5,0x1000));uint64_t h;assert(!consume(&processes[i],&h));if(n%3)assert(!release(&processes[i],h));}
 b2l_extension_process_exit(&processes[i]);return NULL;}
static void test_concurrency(void){pthread_t ts[8];b2l_ext_keyed=false;for(unsigned i=0;i<8;i++)assert(!pthread_create(&ts[i],NULL,worker,(void*)(uintptr_t)i));for(unsigned i=0;i<8;i++)assert(!pthread_join(ts[i],NULL));empty();}
int main(void){for(unsigned i=0;i<12;i++)processes[i]=(struct proc){10000+i,100+(int)i,20+i,true};test_digest();test_issue_trace_budgets();test_basic();test_forged();test_as_many_as_wanted();test_classes();test_tcc_native_file_class();test_resource_kinds();test_reaches();test_copies_that_fail();test_bindings_and_exit();test_validation();test_many_held();test_concurrency();puts("sandbox extensions: ok");return 0;}
'''
def works(text):
    with tempfile.TemporaryDirectory(prefix='b2l-ext-test-') as td:
        d=pathlib.Path(td);(d/'b2l_sandbox_extensions.h').write_text(text,encoding='utf-8');(d/'test.c').write_text(body.replace('@HEADER@',(d/'b2l_sandbox_extensions.h').as_posix()),encoding='utf-8')
        compiler=os.getenv('CLANG') or shutil.which('clang');assert compiler
        subprocess.run([compiler,'-std=gnu11','-Wall','-Wextra','-Wno-unused-function','-Wno-unused-parameter','-Werror','-g','-pthread','-fsanitize=address,undefined','-fno-omit-frame-pointer',str(d/'test.c'),'-o',str(d/'test')],check=True)
        r=subprocess.run([str(d/'test')],capture_output=True,text=True,errors='replace',timeout=120)
        return r.returncode==0 and 'sandbox extensions: ok' in r.stdout,r.stdout+r.stderr
good=header.read_text(encoding='utf-8')
assert '#include <libkern/crypto/sha2.h>\n' in (header.parent/'b2l_sandbox.c').read_text(encoding='utf-8')
fine,said=works(good);assert fine,said[-3000:];print(said.strip())
BROKEN=[
 ('if (wrong) return ENOENT;','if (wrong && length == 0) return ENOENT;'),
 ('wrong |= (unsigned)','wrong = (unsigned)'),
 ('said.target && said.target != owner','said.target == 1'),
 ('turn ? 0x5c : 0x36','turn ? 0x36 : 0x36'),
 ('strlen(token) != length || ',''),
 ('!class_id || strchr(class_name, \';\')','!class_id'),
 ('    b2l_ext_forget_text(path);\n    return error;\n}\n\n/* Drop','    return error;\n}\n\n/* Drop'),
 ('for (unsigned i = 0; i < n; i++) b2l_ext_forget_text(texts[i]);',''),
 ('while (n == at_once)','while (0)'),
 ('!h->used || h->owner != owner) continue;\n            if (handle','!h->used) continue;\n            if (handle'),
 ('h->type != B2L_EXT_FILE || strcmp(h->path, path)','strcmp(h->path, path)'),
 ('reaches = h->type == B2L_EXT_FILE && ','reaches = '),
 ('(h->writable || !write) && ',''),
 ('if (!b2l_ext_keyed) {           /*','if (0) {           /*'),
]
missed=[]
for old,new in BROKEN:
    assert good.count(old)==1,(good.count(old),old)
    if works(good.replace(old,new))[0]: missed.append(old)
assert not missed,missed
print(f'{len(BROKEN)} broken variants noticed')

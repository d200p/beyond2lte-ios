#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""The DER evaluator and the 0x66 callback: iOS 26's and iOS 27's requirements, matches and refusals, stale identity."""
import os,pathlib,shutil,subprocess,tempfile
root=pathlib.Path(__file__).resolve().parents[1]
def der(tag,value):
 n=len(value);b=n.to_bytes((n.bit_length()+7)//8 or 1,'big');return bytes([tag])+(bytes([n]) if n<128 else bytes([0x80|len(b)])+b)+value
def integer(n):return der(2,bytes([n]))
def text(s):return der(12,s.encode())
def dictionary(items):return der(0xb0,b''.join(der(0x30,text(k)+v) for k,v in items))
def fixture(key='fixture.entitlement',op=1,extra=False):
 predicate=der(0x30,der(0x30,integer(op)+text(key)))
 ent=dictionary([('$query',predicate)])
 req=dictionary([('entitlements',ent)])
 fields=[('ccat',integer(0)),('comp',integer(1)),('reqs',req),('vers',integer(1))]
 if extra:fields.append(('extra',integer(1)))
 return der(0x70,integer(1)+dictionary(fields))
def number(n):
 size=1
 while not -(1<<(8*size-1))<=n<1<<(8*size-1):size+=1
 return der(2,n.to_bytes(size,'big',signed=True))
def boolean(b):return der(1,b'\xff' if b else b'\0')
def array(items):return der(0x30,b''.join(items))
def pair(key,value):return array([text(key),value])
def requirement(reqs,**change):
 fields={'ccat':number(0),'comp':number(1),'reqs':dictionary(reqs),'vers':number(1),**change}
 return der(0x70,number(1)+dictionary(sorted(fields.items())))
def query(*operations):return ('entitlements',dictionary([('$query',array([array([number(code),value]) for code,value in operations]))]))
def category(*values):return ('validation-category',dictionary([('$in',array([number(v) for v in values]))]))
fixtures=[fixture(),fixture(op=2),fixture(extra=True),fixture('x'*255)]
# What each requirement says of the fixture process: a platform binary named
# com.example.fixture with the DER entitlements below; 1 and 0 are verdicts,
# the others errors. The first four are libxpc's own constructors (24B156).
me=('signing-identifier',text('com.example.fixture'));other=('signing-identifier',text('com.example.other'))
deep=dictionary([me])
for _ in range(9):deep=dictionary([('$and',deep)])
cases=[
 ('platform identity',requirement([me,category(1)]),1),
 ('platform identity of another',requirement([other,category(1)]),0),
 ('platform identity without a name',requirement([category(1)]),1),
 ('team identity',requirement([me,('team-identifier-for-current-process',boolean(True)),category(2,3,4,5,6)]),0),
 ('category as a literal',requirement([('validation-category',number(1))]),1),
 ('other category',requirement([('validation-category',number(4))]),0),
 ('name among several',requirement([('signing-identifier',dictionary([('$in',array([text('a'),text('com.example.fixture')]))]))]),1),
 ('name not among several',requirement([('signing-identifier',dictionary([('$in',array([text('a'),text('b')]))]))]),0),
 ('a longer name',requirement([('signing-identifier',text('com.example.fixture2'))]),0),
 ('a shorter name',requirement([('signing-identifier',text('com.example'))]),0),
 ('any of, second',requirement([('$or',dictionary([other,category(1)]))]),1),
 ('any of, none',requirement([('$or',dictionary([other,category(4)]))]),0),
 ('all of, one fails',requirement([('$and',dictionary([other,category(1)]))]),0),
 ('any-of array, second',requirement([('$or-array',array([pair('signing-identifier',text('b')),pair('signing-identifier',text('com.example.fixture'))]))]),1),
 ('any-of array, none',requirement([('$or-array',array([pair('signing-identifier',text('b')),pair('signing-identifier',text('c'))]))]),0),
 ('all-of array',requirement([('$and-array',array([pair('signing-identifier',text('com.example.fixture')),pair('$or',dictionary([category(1)]))]))]),1),
 ('all-of array, one fails',requirement([('$and-array',array([pair('signing-identifier',text('com.example.fixture')),pair('$or',dictionary([category(2)]))]))]),0),
 ('category above',requirement([('validation-category',dictionary([('$gte',number(1)),('$lt',number(2))]))]),1),
 ('category below',requirement([('validation-category',dictionary([('$gt',number(1))]))]),0),
 ('init',requirement([('is-init-proc',boolean(False))]),1),
 ('not init',requirement([('is-init-proc',boolean(True))]),0),
 ('unknown fact, all of',requirement([me,('cdhash',der(4,b'x'*20))]),0),
 ('unknown fact, any of',requirement([('$or',dictionary([me,('os-environment',text('x'))]))]),1),
 ('entitlement is there',requirement([query((1,text('fixture.entitlement')))]),1),
 ('entitlement is not there',requirement([query((1,text('fixture.absent')))]),0),
 ('entitlement is true',requirement([query((1,text('fixture.true')),(5,boolean(True)))]),1),
 ('entitlement is not false',requirement([query((1,text('fixture.true')),(5,boolean(False)))]),0),
 ('entitlement has the text',requirement([query((1,text('fixture.text')),(3,text('value')))]),1),
 ('entitlement has other text',requirement([query((1,text('fixture.text')),(3,text('valu')))]),0),
 ('entitlement begins so',requirement([query((1,text('fixture.text')),(4,text('valu')))]),1),
 ('entitlement does not begin so',requirement([query((1,text('fixture.text')),(4,text('value2')))]),0),
 ('entitlement array has it',requirement([query((1,text('fixture.list')),(6,text('two')))]),1),
 ('entitlement array has it not',requirement([query((1,text('fixture.list')),(6,text('three')))]),0),
 ('entitlement text is allowed',requirement([query((1,text('fixture.text')),(6,text('value')))]),1),
 ('entitlement array by index',requirement([query((1,text('fixture.list')),(2,number(1)),(3,text('two')))]),1),
 ('entitlement array past its end',requirement([query((1,text('fixture.list')),(2,number(2)),(3,text('two')))]),0),
 ('entitlement array before its start',requirement([query((1,text('fixture.list')),(2,number(-1)),(3,text('two')))]),0),
 ('entitlement number',requirement([query((1,text('fixture.number')),(7,number(-300)))]),1),
 ('entitlement other number',requirement([query((1,text('fixture.number')),(7,number(300)))]),0),
 ('entitlement number allowed',requirement([query((1,text('fixture.number')),(10,number(-300)))]),1),
 ('entitlement of another type',requirement([query((1,text('fixture.true')),(3,text('value')))]),0),
 ('absent entitlement with a value',requirement([query((1,text('fixture.absent')),(5,boolean(True)))]),0),
 ('two facts of a kind hold',requirement([query((1,text('fixture.true')),(5,boolean(True))),me]),1),
 ('unknown operation',requirement([query((1,text('fixture.absent')),(9,text('x')))]),'ENOTSUP'),
 ('a test twice',requirement([query((1,text('fixture.text')),(3,text('value')),(3,text('value')))]),'ENOTSUP'),
 ('unknown name',requirement([me,('no-such-fact',text('x'))]),'ENOTSUP'),
 ('unknown name where it would not matter',requirement([('$or',dictionary([me,('no-such-fact',text('x'))]))]),'ENOTSUP'),
 ('unknown operator',requirement([('validation-category',dictionary([('$flag-check',number(1))]))]),'ENOTSUP'),
 ('unknown junction',requirement([('$not',dictionary([me]))]),'ENOTSUP'),
 ('wrong type',requirement([('signing-identifier',number(1))]),'ENOTSUP'),
 ('other version',requirement([me],comp=number(2)),'ENOTSUP'),
 ('other constraint category',requirement([me],ccat=number(1)),'ENOTSUP'),
 ('too deep',requirement([('$and',deep)]),'ENOTSUP'),
 ('nothing asked',requirement([]),'EINVAL'),
 ('nothing in any of',requirement([('$or',dictionary([]))]),'EINVAL'),
 ('a third element',requirement([('$and-array',array([array([text('$and'),dictionary([me]),number(1)])]))]),'EINVAL'),
 ('a truth value of two',requirement([('is-init-proc',der(1,b'\2'))]),'EINVAL'),
]
entitlements=der(0x70,number(1)+dictionary([('fixture.entitlement',boolean(True)),('fixture.list',array([text('one'),text('two')])),
 ('fixture.number',number(-300)),('fixture.text',text('value')),('fixture.true',boolean(True))]))
entitlements=bytes.fromhex('fade7172')+(len(entitlements)+8).to_bytes(4,'big')+entitlements
arrays='\n'.join('static const uint8_t fixture%d[]={%s};'%(i,','.join(map(str,b))) for i,b in enumerate(fixtures))
arrays+='\nstatic const uint8_t der_entitlements[]={%s};'%','.join(map(str,entitlements))
for i,(name,blob,verdict) in enumerate(cases):arrays+='\nstatic const uint8_t case%d[]={%s};'%(i,','.join(map(str,blob)))
arrays+='\nstatic const struct {const char *name;const uint8_t *bytes;size_t length;int verdict;} cases[]={%s};'%','.join(
 '{"%s",case%d,sizeof(case%d),%s}'%(name,i,i,verdict if isinstance(verdict,int) else '-'+verdict) for i,(name,blob,verdict) in enumerate(cases))
body=r'''
#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#define ENOPOLICY 103
#define Z_WAITOK 0
typedef uint64_t user_addr_t,user64_addr_t;
typedef unsigned mac_policy_handle_t;
typedef struct {uint32_t val[8];} audit_token_t;
struct proc {bool is64;bool setugid;};typedef struct proc *proc_t;
struct mac_policy_ops {int (*mpo_policy_syscall)(struct proc*,int,user_addr_t);};
struct mac_policy_conf {const char *mpc_name,*mpc_fullname;const struct mac_policy_ops *mpc_ops;};
static bool active=true,found=true,present=true,noent,allocation_failure,no_der,third_party;
static unsigned references,objects,allocations,reads,writes,fail_read;
static uint32_t current_version=9;
static struct proc process={true,false};
static uint8_t memory[0x10000];
static bool fail_write;
static bool b2l_amfi_active(void){return active;}
static bool proc_is64bit(proc_t p){return p&&p->is64;}
static int proc_issetugid(proc_t p){return p->setugid;}
typedef struct mock_vnode *vnode_t;
#define NULLVP ((vnode_t)0)
static int gpu_ui_ready;static const char *exe_path="/usr/libexec/other";static int vnode_refs;
int b2l_gpu_ui_is_ready(void);int b2l_gpu_ui_is_ready(void){return gpu_ui_ready;}
static int kbd_ready;int b2l_kbd_is_ready(void);int b2l_kbd_is_ready(void){return kbd_ready;}
static int bt_ready,cam_ready;int b2l_bt_tool_is_ready(void);int b2l_bt_tool_is_ready(void){return bt_ready;}
int b2l_cam_is_ready(void);int b2l_cam_is_ready(void){return cam_ready;}
static int vtenc_ready;int b2l_vtenc_is_ready(void);int b2l_vtenc_is_ready(void){return vtenc_ready;}
static int tells;int b2l_shub_tells_locationd(void);int b2l_shub_tells_locationd(void){return tells;}
static int gnss_ready;int b2l_gnss_is_ready(void);int b2l_gnss_is_ready(void){return gnss_ready;}
static int ipa_ready;int b2l_ipa_is_ready(void);int b2l_ipa_is_ready(void){return ipa_ready;}
static int nfc_ready;int b2l_nfc_is_ready(void);int b2l_nfc_is_ready(void){return nfc_ready;}
static vnode_t proc_getexecutablevnode(proc_t p){(void)p;if(!exe_path)return NULLVP;vnode_refs++;return (vnode_t)&vnode_refs;}
static int vn_getpath(vnode_t v,char *path,int *length){(void)v;if((int)strlen(exe_path)>=*length)return 63;strcpy(path,exe_path);return 0;}
static int vnode_put(vnode_t v){(void)v;vnode_refs--;return 0;}
static int copyin(user_addr_t a,void *p,size_t n){reads++;if(reads==fail_read||a>sizeof(memory)||n>sizeof(memory)-a)return EFAULT;memcpy(p,memory+a,n);return 0;}
static int copyout(const void *p,user_addr_t a,size_t n){writes++;if(fail_write||a>sizeof(memory)||n>sizeof(memory)-a)return EFAULT;memcpy(memory+a,p,n);return 0;}
static void *kalloc_data(size_t n,int flags){(void)flags;if(allocation_failure)return NULL;allocations++;return malloc(n);}
static void kfree_data(void*p,size_t n){(void)n;assert(allocations);allocations--;free(p);}
static proc_t proc_find_audit_token(audit_token_t a){if(!found||a.val[5]!=7||a.val[7]!=9)return NULL;references++;return &process;}
static uint32_t proc_pidversion(proc_t p){assert(p==&process);return current_version;}
static int proc_pid(proc_t p){assert(p==&process);return 77;}
static void proc_name(int pid,char *buf,int size){assert(pid==77&&size>=8);strcpy(buf,"fixture");}
static void proc_rele(proc_t p){assert(p==&process&&references);references--;}
static void *proc_copy_ent(proc_t p){assert(p==&process);if(noent)return NULL;objects++;return (void*)1;}
static void *b2l_ent_copy_object(const void *e,const char*k){if(!e||!present||strcmp(k,"fixture.entitlement"))return NULL;objects++;return (void*)2;}
static bool b2l_ent_platform(const void*e){assert(e);return !third_party;}
static int b2l_ent_copy_identity(const void*e,void**out,size_t*n){assert(e);*n=sizeof("com.example.fixture");*out=kalloc_data(*n,0);if(!*out){*n=0;return ENOMEM;}memcpy(*out,"com.example.fixture",*n);return 0;}
static bool b2l_ent_copy_der(const void*e,void**out,size_t*n);
static void b2l_ent_release(void*p){if(p){assert(objects);objects--;}}
#define strlcpy test_strlcpy
static size_t test_strlcpy(char*d,const char*s,size_t n){size_t l=strlen(s);if(n){size_t z=l<n-1?l:n-1;memcpy(d,s,z);d[z]=0;}return l;}
static unsigned registration_calls;
static int registration_error;
static struct mac_policy_conf *existing;
static int mac_policy_register(struct mac_policy_conf*c,mac_policy_handle_t*h,void*p){
 (void)p;registration_calls++;if(registration_error)return registration_error;
 if(existing)return EEXIST;assert(!strcmp(c->mpc_name,"AMFI"));existing=c;*h=1;return 0;
}
'''+arrays+'\nstatic bool b2l_ent_copy_der(const void*e,void**out,size_t*n){assert(e);if(no_der){*out=NULL;*n=0;return false;}*n=sizeof(der_entitlements);*out=kalloc_data(*n,0);if(!*out){*n=0;return false;}memcpy(*out,der_entitlements,*n);return true;}'+'\n#include "'+str(root/'xnu-overlay/bsd/kern/b2l_amfi_constraint.h')+'"\n'+r'''
static struct b2l_amfi_constraint_args args;
static void reset(const uint8_t *bytes,size_t n){
 assert(!references&&!objects&&!allocations);memset(memory,0xa5,sizeof(memory));memset(&args,0,sizeof(args));
 args.audit_token[5]=7;args.audit_token[7]=9;args.constraint=0x2000;args.constraint_size=(uint32_t)n;args.result=0x8000;args.result_size=0x404;
 memcpy(memory+0x2000,bytes,n);memcpy(memory+0x1000,&args,sizeof(args));
 current_version=9;active=found=present=process.is64=true;noent=allocation_failure=fail_write=false;reads=writes=fail_read=0;
}
static int call(void){int r=b2l_amfi_constraint_syscall(&process,0x66,0x1000);assert(!references&&!objects&&!allocations);return r;}
static unsigned code(void){struct b2l_amfi_constraint_result r;memcpy(&r,memory+0x8000,sizeof(r));return r.error_code;}
int main(void){
 struct b2l_lwcr_facts facts={.identity="com.example.fixture",.identity_length=19,.category=1,.der=der_entitlements,.der_length=sizeof(der_entitlements),
  .entitlements=(void*)1,.has_entitlement=b2l_amfi_constraint_has_entitlement};
 bool match;
 for(size_t i=0;i<sizeof(cases)/sizeof(cases[0]);i++){
  int error=b2l_lwcr_evaluate(cases[i].bytes,cases[i].length,&facts,&match),expected=cases[i].verdict<0?-cases[i].verdict:0;
  if(error!=expected||match!=(cases[i].verdict==1)){printf("%s: error %d match %d\n",cases[i].name,error,match);return 1;}
  /* The same through the call, and with a process that says nothing of itself. */
  reset(cases[i].bytes,cases[i].length);error=call();
  assert(error==expected&&code()==(expected==ENOTSUP?3u:expected?5u:cases[i].verdict?0u:1u));
  struct b2l_lwcr_facts nothing={0};
  assert(b2l_lwcr_evaluate(cases[i].bytes,cases[i].length,&nothing,&match)==expected);
  /* Every truncation is rejected; no prefix becomes a requirement. Changed
   * bytes give some answer, and stay within the buffer. */
  uint8_t *copy=malloc(cases[i].length);assert(copy);
  for(size_t n=0;n<cases[i].length;n++){
   uint8_t *part=malloc(n?n:1);memcpy(part,cases[i].bytes,n);assert(b2l_lwcr_evaluate(part,n,&facts,&match)&&!match);free(part);
   for(unsigned bit=0;bit<8;bit++){memcpy(copy,cases[i].bytes,cases[i].length);copy[n]^=(uint8_t)(1u<<bit);(void)b2l_lwcr_evaluate(copy,cases[i].length,&facts,&match);}
  }
  free(copy);
 }
 /* The entitlements of the process are not trusted to be well formed either. */
 for(size_t i=0;i<sizeof(cases)/sizeof(cases[0]);i++){
  uint8_t *copy=malloc(sizeof(der_entitlements));assert(copy);
  for(size_t n=0;n<sizeof(der_entitlements);n++){memcpy(copy,der_entitlements,sizeof(der_entitlements));copy[n]^=0x80;facts.der=copy;facts.der_length=sizeof(der_entitlements);
   (void)b2l_lwcr_evaluate(cases[i].bytes,cases[i].length,&facts,&match);
   facts.der_length=n;uint8_t *part=malloc(n?n:1);memcpy(part,der_entitlements,n);facts.der=part;(void)b2l_lwcr_evaluate(cases[i].bytes,cases[i].length,&facts,&match);free(part);}
  free(copy);
 }
 assert(!objects);
 /* Not a binary of the root file system: no category, so no platform identity. */
 reset(case0,sizeof(case0));assert(!call()&&code()==0);
 reset(case0,sizeof(case0));third_party=true;assert(!call()&&code()==1);third_party=false;
 reset(case0,sizeof(case0));noent=true;assert(!call()&&code()==1);
 reset(case0,sizeof(case0));current_version=10;assert(!call()&&code()==1);
 reset(case0,sizeof(case0));found=false;assert(!call()&&code()==1);
 /* Without the DER slot existence is still answered, a value is not. */
 reset(fixture0,sizeof(fixture0));no_der=true;assert(!call()&&code()==0);
 facts.der=NULL;facts.der_length=0;
 for(size_t i=0;i<sizeof(cases)/sizeof(cases[0]);i++)if(!strcmp(cases[i].name,"entitlement is true"))assert(!b2l_lwcr_evaluate(cases[i].bytes,cases[i].length,&facts,&match)&&!match);
 no_der=false;
 facts.der=der_entitlements;facts.der_length=sizeof(der_entitlements);
 assert(!b2l_lwcr_evaluate(fixture3,sizeof(fixture3),&facts,&match)&&!match);
 uint8_t changed[sizeof(fixture0)+4];
 memcpy(changed,fixture0,sizeof(fixture0));changed[sizeof(fixture0)]=0;assert(b2l_lwcr_evaluate(changed,sizeof(fixture0)+1,&facts,&match)==EINVAL);
 const uint8_t indefinite[]={0x70,0x80,0,0},noncanonical[]={0x70,0x81,0};
 assert(b2l_lwcr_evaluate(indefinite,sizeof(indefinite),&facts,&match)==EINVAL);
 assert(b2l_lwcr_evaluate(noncanonical,sizeof(noncanonical),&facts,&match)==EINVAL);
 reset(fixture0,sizeof(fixture0));assert(!call()&&code()==0&&writes==1);
 reset(fixture0,sizeof(fixture0));present=false;assert(!call()&&code()==1);
 reset(fixture0,sizeof(fixture0));noent=true;assert(!call()&&code()==1);
 reset(fixture0,sizeof(fixture0));found=false;assert(!call()&&code()==1);
 reset(fixture0,sizeof(fixture0));current_version=10;assert(!call()&&code()==1);
 reset(fixture0,sizeof(fixture0));args.audit_token[7]++;memcpy(memory+0x1000,&args,sizeof(args));assert(!call()&&code()==1);
 reset(fixture1,sizeof(fixture1));assert(call()==ENOTSUP&&code()==3);
 reset(fixture2,sizeof(fixture2));assert(call()==ENOTSUP&&code()==3);
 reset(indefinite,sizeof(indefinite));assert(call()==EINVAL&&code()==5);
 reset(fixture0,sizeof(fixture0));fail_read=2;assert(call()==EFAULT&&code()==5);
 reset(fixture0,sizeof(fixture0));fail_write=true;assert(call()==EFAULT);
 reset(fixture0,sizeof(fixture0));allocation_failure=true;assert(call()==ENOMEM&&writes==1&&code()==5);
 reset(fixture0,sizeof(fixture0));active=false;assert(call()==ENOPOLICY&&!reads&&!writes);
 reset(fixture0,sizeof(fixture0));process.is64=false;assert(call()==ENOPOLICY&&!reads&&!writes);
 reset(fixture0,sizeof(fixture0));args.constraint=UINT64_MAX-2;memcpy(memory+0x1000,&args,sizeof(args));assert(call()==EFAULT&&code()==5);
 reset(fixture0,sizeof(fixture0));args.constraint_size=0;memcpy(memory+0x1000,&args,sizeof(args));assert(call()==EINVAL&&code()==5);
 reset(fixture0,sizeof(fixture0));args.constraint_size=0x4001;memcpy(memory+0x1000,&args,sizeof(args));assert(call()==EINVAL&&code()==5);
 reset(fixture0,sizeof(fixture0));args.constraint=0;memcpy(memory+0x1000,&args,sizeof(args));assert(call()==EINVAL&&code()==5);
 reset(fixture0,sizeof(fixture0));fail_read=1;assert(call()==EFAULT&&!writes);
 reset(fixture0,sizeof(fixture0));args.result=UINT64_MAX;memcpy(memory+0x1000,&args,sizeof(args));assert(call()==EFAULT&&writes==1);
 reset(fixture0,sizeof(fixture0));args.constraint=0x8000;memcpy(memory+0x8000,fixture0,sizeof(fixture0));memcpy(memory+0x1000,&args,sizeof(args));assert(!call()&&code()==0);
 reset(fixture0,sizeof(fixture0));args.result_size=0x403;memcpy(memory+0x1000,&args,sizeof(args));assert(call()==EINVAL&&!writes);
 reset(fixture0,sizeof(fixture0));assert(b2l_amfi_constraint_syscall(&process,0x67,0x1000)==ENOTSUP&&!reads);
 /* Round 126. Operation 0x60, the state of AMFI's boot arguments: one 64-bit word, none set. */
 {uint64_t out;reset(fixture0,sizeof(fixture0));memset(memory+0x3000,0xa5,16);
  assert(!b2l_amfi_constraint_syscall(&process,0x60,0x3000)&&!reads&&writes==1);memcpy(&out,memory+0x3000,8);assert(out==0);
  assert(memory[0x3008]==0xa5);                 /* the word and nothing after it */
  reset(fixture0,sizeof(fixture0));assert(b2l_amfi_constraint_syscall(&process,0x60,UINT64_MAX)==EFAULT);
  reset(fixture0,sizeof(fixture0));active=false;assert(b2l_amfi_constraint_syscall(&process,0x60,0x3000)==ENOPOLICY&&!writes);active=true;
  /* 0x5f, a hash looked up in the trust cache: there is none, and nothing is read or written. */
  reset(fixture0,sizeof(fixture0));assert(b2l_amfi_constraint_syscall(&process,0x5f,0x1000)==ENOTSUP&&!reads&&!writes);}
 /* Operation 90, dyld policy: {input flags, output pointer} -> @-path allowed only. */
 {uint64_t in[2]={0,0x3000},out;
  reset(fixture0,sizeof(fixture0));memcpy(memory+0x1000,in,16);memset(memory+0x3000,0xa5,8);
  assert(!b2l_amfi_constraint_syscall(&process,90,0x1000));memcpy(&out,memory+0x3000,8);assert(out==1);
  reset(fixture0,sizeof(fixture0));process.setugid=true;memcpy(memory+0x1000,in,16);
  assert(!b2l_amfi_constraint_syscall(&process,90,0x1000));memcpy(&out,memory+0x3000,8);assert(out==0);process.setugid=false;
  /* The GPU library: backboardd only, only once published, and never set-uid. */
  #define POLICY() (reset(fixture0,sizeof(fixture0)),memcpy(memory+0x1000,in,16),assert(!b2l_amfi_constraint_syscall(&process,90,0x1000)),memcpy(&out,memory+0x3000,8),out)
  gpu_ui_ready=1;assert(POLICY()==1&&!vnode_refs);
  exe_path="/usr/libexec/backboardd";assert(POLICY()==(1|2|32)&&!vnode_refs);
  exe_path="/usr/libexec/backboardd2";assert(POLICY()==1);
  exe_path="/private/var/tmp/a/very/long/path/that/does/not/fit/in/the/sixty/four/byte/buffer/backboardd";assert(POLICY()==1&&!vnode_refs);
  /* The keyboard relief library: every app bundle, only once it is there. */
  exe_path="/Applications/MobileCal.app/MobileCal";assert(POLICY()==1);
  kbd_ready=1;assert(POLICY()==(1|2|32)&&!vnode_refs);kbd_ready=0;
  exe_path=NULL;assert(POLICY()==1);
  exe_path="/usr/libexec/backboardd";gpu_ui_ready=0;assert(POLICY()==1);
  gpu_ui_ready=1;process.setugid=true;assert(POLICY()==0);process.setugid=false;gpu_ui_ready=0;
  /* Round 126, the devices' programs: each only once its library is published, with
   * interposing as well (64), which backboardd and the apps do not get; never set-uid. */
  exe_path="/usr/sbin/bluetoothd";assert(POLICY()==1&&!vnode_refs);
  cam_ready=1;assert(POLICY()==1&&!vnode_refs);cam_ready=0;
  bt_ready=1;assert(POLICY()==(1|2|32|64)&&!vnode_refs);
  exe_path="/usr/sbin/BlueTool";assert(POLICY()==(1|2|32|64));
  exe_path="/usr/sbin/BlueTool2";assert(POLICY()==1);
  exe_path="/usr/libexec/cameracaptured";assert(POLICY()==1);
  cam_ready=1;assert(POLICY()==(1|2|32|64)&&!vnode_refs);bt_ready=0;assert(POLICY()==(1|2|32|64));
  exe_path="/usr/sbin/bluetoothd";assert(POLICY()==1);
  exe_path="/usr/libexec/backboardd";gpu_ui_ready=1;assert(POLICY()==(1|2|32));gpu_ui_ready=0;assert(POLICY()==1);
  exe_path="/usr/libexec/cameracaptured";process.setugid=true;assert(POLICY()==0);process.setugid=false;cam_ready=0;
  exe_path=NULL;bt_ready=1;assert(POLICY()==1&&!vnode_refs);bt_ready=0;
  /* Round 130, videocodecd: its library may be inserted once it is published, and it gets no interposing
   * (no 64): the library replaces no call. The other programs' libraries do not open it, nor it them. */
  exe_path="/usr/libexec/videocodecd";assert(POLICY()==1&&!vnode_refs);
  bt_ready=1;cam_ready=1;assert(POLICY()==1&&!vnode_refs);bt_ready=0;cam_ready=0;
  vtenc_ready=1;assert(POLICY()==(1|2|32)&&!vnode_refs);
  exe_path="/usr/libexec/videocodecd2";assert(POLICY()==1);
  exe_path="/usr/libexec/cameracaptured";assert(POLICY()==1);
  exe_path="/usr/sbin/bluetoothd";assert(POLICY()==1&&!vnode_refs);
  exe_path="/usr/libexec/videocodecd";process.setugid=true;assert(POLICY()==0);process.setugid=false;
  exe_path=NULL;assert(POLICY()==1&&!vnode_refs);vtenc_ready=0;
  /* Round 146, airplayd: the same library, the same rights. */
  exe_path="/usr/libexec/airplayd";assert(POLICY()==1&&!vnode_refs);
  vtenc_ready=1;assert(POLICY()==(1|2|32)&&!vnode_refs);
  exe_path="/usr/libexec/airplayd2";assert(POLICY()==1);
  exe_path="/usr/libexec/airplayd";process.setugid=true;assert(POLICY()==0);process.setugid=false;
  exe_path=NULL;vtenc_ready=0;
  /* Round 177, mediaplaybackd: the same library, the same rights. */
  exe_path="/usr/libexec/mediaplaybackd";assert(POLICY()==1&&!vnode_refs);
  vtenc_ready=1;assert(POLICY()==(1|2|32)&&!vnode_refs);
  exe_path="/usr/libexec/mediaplaybackd2";assert(POLICY()==1);
  exe_path=NULL;vtenc_ready=0;
  /* Round 144, locationd: the apps' library may be inserted while the sensor hub has something to tell it; no interposing. */
  exe_path="/usr/libexec/locationd";assert(POLICY()==1&&!vnode_refs);
  kbd_ready=1;assert(POLICY()==1&&!vnode_refs);kbd_ready=0;tells=1;assert(POLICY()==1&&!vnode_refs);
  kbd_ready=1;assert(POLICY()==(1|2|32)&&!vnode_refs);
  exe_path="/usr/libexec/locationd2";assert(POLICY()==1&&!vnode_refs);
  exe_path="/usr/libexec/videocodecd";assert(POLICY()==1&&!vnode_refs);
  exe_path="/usr/libexec/locationd";process.setugid=true;assert(POLICY()==0);process.setugid=false;
  exe_path=NULL;tells=0;kbd_ready=0;
  /* Round 144, gpsd: as videocodecd. */
  exe_path="/usr/libexec/gpsd";assert(POLICY()==1&&!vnode_refs);
  vtenc_ready=1;assert(POLICY()==1&&!vnode_refs);vtenc_ready=0;
  gnss_ready=1;assert(POLICY()==(1|2|32)&&!vnode_refs);
  exe_path="/usr/libexec/videocodecd";assert(POLICY()==1);
  exe_path="/usr/libexec/gpsd";process.setugid=true;assert(POLICY()==0);process.setugid=false;gnss_ready=0;
  /* Round 153, installd: as gpsd. */
  exe_path="/usr/libexec/installd";assert(POLICY()==1&&!vnode_refs);ipa_ready=1;assert(POLICY()==(1|2|32)&&!vnode_refs);
  exe_path="/usr/libexec/installd2";assert(POLICY()==1&&!vnode_refs);ipa_ready=0;
  /* Round 177, nfcd: its library replaces calls, so it gets the interposing too (64), and nobody else through it. */
  exe_path="/usr/libexec/nfcd";assert(POLICY()==1&&!vnode_refs);ipa_ready=1;assert(POLICY()==1&&!vnode_refs);ipa_ready=0;
  nfc_ready=1;assert(POLICY()==(1|2|32|64)&&!vnode_refs);
  exe_path="/usr/libexec/installd";assert(POLICY()==1&&!vnode_refs);exe_path="/usr/libexec/nfcd2";assert(POLICY()==1&&!vnode_refs);
  exe_path="/usr/libexec/nfcd";process.setugid=true;assert(POLICY()==0);process.setugid=false;nfc_ready=0;
  reset(fixture0,sizeof(fixture0));in[1]=0;memcpy(memory+0x1000,in,16);assert(b2l_amfi_constraint_syscall(&process,90,0x1000)==EINVAL&&!writes);
  reset(fixture0,sizeof(fixture0));in[1]=UINT64_MAX;memcpy(memory+0x1000,in,16);assert(b2l_amfi_constraint_syscall(&process,90,0x1000)==EFAULT);
  reset(fixture0,sizeof(fixture0));fail_read=1;assert(b2l_amfi_constraint_syscall(&process,90,0x1000)==EFAULT&&!writes);
  reset(fixture0,sizeof(fixture0));active=false;assert(b2l_amfi_constraint_syscall(&process,90,0x1000)==ENOPOLICY&&!reads);}
 active=false;b2l_amfi_constraint_register();assert(!registration_calls);
 active=true;registration_error=ENOMEM;b2l_amfi_constraint_register();assert(!b2l_amfi_constraint_registered&&!existing);
 registration_error=0;b2l_amfi_constraint_register();assert(b2l_amfi_constraint_registered&&existing==&b2l_amfi_constraint_conf);
 unsigned calls=registration_calls;b2l_amfi_constraint_register();assert(registration_calls==calls);
 struct mac_policy_conf real={"AMFI","native",NULL};existing=&real;b2l_amfi_constraint_registered=false;
 b2l_amfi_constraint_register();assert(!b2l_amfi_constraint_registered&&existing==&real);
 puts("LWCR: iOS 26's and iOS 27's requirements, genuine match/nonmatch, stale audit identity, metadata ownership, malformed/unknown predicates and bounded copies passed");
}
'''
with tempfile.TemporaryDirectory(prefix='b2l-lwcr-') as td:
 p=pathlib.Path(td);(p/'test.c').write_text(body)
 subprocess.run([os.getenv('CLANG') or shutil.which('clang'),'-std=c11','-Wall','-Wextra','-Werror','-fsanitize=address,undefined','-fno-omit-frame-pointer',str(p/'test.c'),'-o',str(p/'test')],check=True)
 subprocess.run([str(p/'test')],check=True)

/* SPDX-License-Identifier: BSD-2-Clause */
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include "b2l_aks_core.h"
static void zero_reply(const struct b2l_aks_reply*r){
 assert(!r->scalar_count&&!r->structure_size);
 for(size_t i=0;i<4;i++)assert(!r->scalars[i]);
 for(size_t i=0;i<256;i++)assert(!r->structure[i]);
}
int main(void){
 struct b2l_aks_client s;struct b2l_aks_reply r;struct b2l_aks_call c={0};
 uint64_t n=0;b2l_aks_client_init(&s);
 c.selector=14;c.scalar_output_capacity=1;
 assert(b2l_aks_dispatch(&s,&c,&r)==B2L_AKS_NOT_OPEN);zero_reply(&r);
 c.selector=0;c.scalar_output_capacity=0;
 assert(b2l_aks_dispatch(&s,&c,&r)==B2L_AKS_SUCCESS&&s.opened);zero_reply(&r);
 assert(b2l_aks_dispatch(&s,&c,&r)==B2L_AKS_SUCCESS);
 c.selector=14;c.scalar_output_capacity=1;
 assert(b2l_aks_dispatch(&s,&c,&r)==B2L_AKS_SUCCESS&&r.scalar_count==1&&r.scalars[0]==0);
 c.scalar_input=&n;c.scalar_input_count=1;
 assert(b2l_aks_dispatch(&s,&c,&r)==B2L_AKS_SUCCESS);
 n=1;assert(b2l_aks_dispatch(&s,&c,&r)==B2L_AKS_NOT_FOUND);zero_reply(&r);
 n=UINT64_MAX;assert(b2l_aks_dispatch(&s,&c,&r)==B2L_AKS_NOT_FOUND);
 n=0;c.selector=7;assert(b2l_aks_dispatch(&s,&c,&r)==B2L_AKS_SUCCESS&&r.scalars[0]==4);
 /* Round 151: the user's bag is as open as the system's; an assertion on a bag that never locks holds by itself. */
 n=UINT64_MAX;assert(b2l_aks_dispatch(&s,&c,&r)==B2L_AKS_SUCCESS&&r.scalar_count==1&&r.scalars[0]==4);n=0;
 {
   uint64_t in[3]={UINT64_MAX,9,60};
   c=(struct b2l_aks_call){26,in,3,0,0,0,0};assert(b2l_aks_dispatch(&s,&c,&r)==B2L_AKS_SUCCESS);zero_reply(&r);
   c.scalar_input_count=2;assert(b2l_aks_dispatch(&s,&c,&r)==B2L_AKS_BAD_ARGUMENT);
   c.selector=27;assert(b2l_aks_dispatch(&s,&c,&r)==B2L_AKS_SUCCESS);zero_reply(&r);
   c.structure_output_capacity=8;assert(b2l_aks_dispatch(&s,&c,&r)==B2L_AKS_BAD_ARGUMENT);zero_reply(&r);
 }
 for(unsigned sel=17;sel<=35;sel+=18){
   c=(struct b2l_aks_call){sel,&n,1,0,0,0,4096};n=0;
   assert(b2l_aks_dispatch(&s,&c,&r)==B2L_AKS_SUCCESS&&r.scalar_count==0&&r.structure_size==12);
   /* Independent TLV walk for native field identity/type/value. */
   assert(r.structure[0]==0x31&&r.structure[1]+2==r.structure_size);
   assert(r.structure[2]==0x30&&r.structure[3]+4==r.structure_size);
   assert(r.structure[4]==0x0c&&r.structure[5]==3&&!memcmp(r.structure+6,"sls",3));
   assert(r.structure[9]==2&&r.structure[10]==1&&r.structure[11]==3);
   for(size_t i=12;i<256;i++)assert(r.structure[i]==0);
   for(size_t cap=0;cap<12;cap++){c.structure_output_capacity=cap;assert(b2l_aks_dispatch(&s,&c,&r)==B2L_AKS_NO_SPACE);zero_reply(&r);}
   /* Round 115: the user and session bags get the same answer as bag 0. */
   c.structure_output_capacity=12;n=1;assert(b2l_aks_dispatch(&s,&c,&r)==B2L_AKS_SUCCESS&&r.structure_size==12);
   n=UINT64_MAX;assert(b2l_aks_dispatch(&s,&c,&r)==B2L_AKS_SUCCESS&&r.structure_size==12);
   n=0;c.scalar_input_count=0;assert(b2l_aks_dispatch(&s,&c,&r)==B2L_AKS_BAD_ARGUMENT);zero_reply(&r);
   c.scalar_input_count=1;c.scalar_output_capacity=1;assert(b2l_aks_dispatch(&s,&c,&r)==B2L_AKS_BAD_ARGUMENT);zero_reply(&r);
   c.scalar_output_capacity=0;c.structure_input=&n;c.structure_input_size=1;assert(b2l_aks_dispatch(&s,&c,&r)==B2L_AKS_BAD_ARGUMENT);zero_reply(&r);
 }
 /* Round 115: the keychain's wrap and unwrap, every key length. */
 for(size_t len=1;len<=64;len++){
   uint8_t key[64],wrapped[72];uint64_t in[2]={UINT64_MAX,7};
   for(size_t i=0;i<len;i++)key[i]=(uint8_t)(i*29+len);
   c=(struct b2l_aks_call){10,in,2,key,len,1,len+8};
   assert(b2l_aks_dispatch(&s,&c,&r)==B2L_AKS_SUCCESS&&r.structure_size==len+8&&r.scalar_count==1&&r.scalars[0]==7);
   assert(r.structure[4]==7&&memcmp(r.structure+8,key,len));
   memcpy(wrapped,r.structure,len+8);
   c.structure_output_capacity=len+7;assert(b2l_aks_dispatch(&s,&c,&r)==B2L_AKS_NO_SPACE);zero_reply(&r);
   c=(struct b2l_aks_call){11,in,2,wrapped,len+8,0,len};
   assert(b2l_aks_dispatch(&s,&c,&r)==B2L_AKS_SUCCESS&&r.structure_size==len&&!memcmp(r.structure,key,len));
   c.structure_output_capacity=len-1;assert(b2l_aks_dispatch(&s,&c,&r)==B2L_AKS_NO_SPACE);zero_reply(&r);
   c.structure_output_capacity=len;
   for(size_t i=0;i<4;i++){wrapped[i]^=1;assert(b2l_aks_dispatch(&s,&c,&r)==B2L_AKS_BAD_ARGUMENT);zero_reply(&r);wrapped[i]^=1;}
   c.structure_input_size=8;assert(b2l_aks_dispatch(&s,&c,&r)==B2L_AKS_BAD_ARGUMENT);zero_reply(&r);
 }
 {
   uint8_t big[73]={'B','2','w','r'};uint64_t in[2]={0,7};
   c=(struct b2l_aks_call){10,in,2,big,65,1,256};assert(b2l_aks_dispatch(&s,&c,&r)==B2L_AKS_BAD_ARGUMENT);zero_reply(&r);
   c=(struct b2l_aks_call){10,in,1,big,32,1,256};assert(b2l_aks_dispatch(&s,&c,&r)==B2L_AKS_BAD_ARGUMENT);zero_reply(&r);
   c=(struct b2l_aks_call){10,in,2,0,0,1,256};assert(b2l_aks_dispatch(&s,&c,&r)==B2L_AKS_BAD_ARGUMENT);zero_reply(&r);
   c=(struct b2l_aks_call){11,in,2,big,73,1,256};assert(b2l_aks_dispatch(&s,&c,&r)==B2L_AKS_BAD_ARGUMENT);zero_reply(&r);
 }
 c=(struct b2l_aks_call){0};
 c.selector=6;assert(b2l_aks_dispatch(&s,&c,&r)==B2L_AKS_UNSUPPORTED);zero_reply(&r);
 /* Exhaust actual shapes; zero structure capacity: only the shapes without one may succeed. */
 for(unsigned sel=0;sel<256;sel++)for(unsigned in=0;in<6;in++)for(unsigned out=0;out<6;out++)for(unsigned st=0;st<3;st++){
   uint64_t a[6]={0};uint8_t bytes[2]={0};struct b2l_aks_client q={1,0};
   struct b2l_aks_call x={sel,a,in,bytes,st,out,0};memset(&r,0xa5,sizeof r);
   enum b2l_aks_result z=b2l_aks_dispatch(&q,&x,&r);
   int expected=(sel==0&&in==0&&out==0&&st==0)||(sel==14&&in<=1&&out==1&&st==0)||(sel==7&&in==1&&out==1&&st==0)||
    (sel==26&&in==3&&out==0&&st==0)||(sel==27&&in==2&&out==0&&st==0);
   assert((z==B2L_AKS_SUCCESS)==expected);if(!expected)zero_reply(&r);
 }
 b2l_aks_client_close(&s);c=(struct b2l_aks_call){0};assert(b2l_aks_dispatch(&s,&c,&r)==B2L_AKS_NOT_OPEN);
 b2l_aks_client_init(&s);c.scalar_input_count=1;c.scalar_input=&n;
 assert(b2l_aks_dispatch(&s,&c,&r)==B2L_AKS_BAD_ARGUMENT&&!s.opened);
 c=(struct b2l_aks_call){0};c.structure_output_capacity=1;
 assert(b2l_aks_dispatch(&s,&c,&r)==B2L_AKS_BAD_ARGUMENT&&!s.opened);
 assert(b2l_aks_dispatch(0,&c,&r)==B2L_AKS_BAD_ARGUMENT);zero_reply(&r);
 assert(b2l_aks_dispatch(&s,0,&r)==B2L_AKS_BAD_ARGUMENT);
 assert(b2l_aks_dispatch(&s,&c,0)==B2L_AKS_BAD_ARGUMENT);
 return 0;
}

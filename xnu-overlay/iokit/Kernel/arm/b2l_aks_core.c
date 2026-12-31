/* SPDX-License-Identifier: BSD-2-Clause
 * Original minimal iOS 26 no-passcode development state service.
 * State queries, plus (round 115) a reversible stand-in for the key wrap the
 * keychain needs. Nothing here is cryptography: see b2l_aks_wrap. A phone with
 * an unlock code: b2l_code_aks.h, at the end.
 */
#include "b2l_aks_core.h"

void b2l_aks_client_init(struct b2l_aks_client *s)
{ if(s){s->opened=0;s->closed=0;} }
void b2l_aks_client_close(struct b2l_aks_client *s)
{ if(s){s->opened=0;s->closed=1;} }
static void clear_reply(struct b2l_aks_reply *r)
{
    size_t i;for(i=0;i<B2L_AKS_MAX_SCALARS;i++)r->scalars[i]=0;
    for(i=0;i<B2L_AKS_MAX_STRUCTURE;i++)r->structure[i]=0;
    r->scalar_count=0;r->structure_size=0;
}
/* The scalar ABI carries handles as sign-extended int32 values. Only the
 * preloaded volatile system bag (handle zero) exists in this development mode. */
static int system_handle(uint64_t n){return n==0;}
/* Round 115. The keychain stores every item with a key of its own and asks this
 * service to wrap that key (selector 10) and to give it back (selector 11);
 * refused, it stores nothing: "ks_crypt: e00002c7 failed", and Wi-Fi asked for
 * its password at every boot. There is no SEP and no key to wrap with here, so
 * the "wrapped" key is a mark, the protection class and the key mixed with a
 * fixed pattern, 8 bytes longer as RFC 3394 would make it, and the same at every
 * boot. IT PROTECTS NOTHING: whoever reads the phone's storage, which is not
 * encrypted either, can read the keychain. The scheme is malthiscode/ios-b1lte's
 * (build B1L-0206, BSD-2-Clause), which has it from ios-pipa 0134; proved there
 * on this phone and this iOS. Boot argument b2l_aks_wrap=0 refuses both again. */
#define B2L_AKS_WRAP_HEAD 8u
#define B2L_AKS_WRAP_KEY  64u
static const uint8_t wrap_mark[4]={'B','2','w','r'};
static uint8_t wrap_pattern(size_t i){return (uint8_t)(0x5a+37*i);}
static enum b2l_aks_result b2l_aks_wrap(const struct b2l_aks_call *c,struct b2l_aks_reply *r)
{
    const uint8_t *key=(const uint8_t *)c->structure_input;
    size_t n=c->structure_input_size,i;
    if(c->scalar_input_count<2||n==0||n>B2L_AKS_WRAP_KEY)return B2L_AKS_BAD_ARGUMENT;
    if(c->structure_output_capacity<n+B2L_AKS_WRAP_HEAD)return B2L_AKS_NO_SPACE;
    for(i=0;i<sizeof(wrap_mark);i++)r->structure[i]=wrap_mark[i];
    r->structure[4]=(uint8_t)c->scalar_input[1];
    for(i=0;i<n;i++)r->structure[B2L_AKS_WRAP_HEAD+i]=key[i]^wrap_pattern(i);
    r->structure_size=n+B2L_AKS_WRAP_HEAD;
    if(c->scalar_output_capacity>=1){r->scalars[0]=c->scalar_input[1];r->scalar_count=1;}
    return B2L_AKS_SUCCESS;
}
static enum b2l_aks_result b2l_aks_unwrap(const struct b2l_aks_call *c,struct b2l_aks_reply *r)
{
    const uint8_t *in=(const uint8_t *)c->structure_input;
    size_t n=c->structure_input_size,i;
    /* Wrapped while there was a code, and asked for with b2l_code=0: not "damaged", for which securityd would delete it. */
    if(n>B2L_AKS_WRAP_HEAD&&in[0]=='B'&&in[1]=='2'&&in[2]=='c'&&in[3]=='w')return B2L_AKS_NOT_PERMITTED;
    if(n<=B2L_AKS_WRAP_HEAD||n>B2L_AKS_WRAP_HEAD+B2L_AKS_WRAP_KEY)return B2L_AKS_BAD_ARGUMENT;
    for(i=0;i<sizeof(wrap_mark);i++)if(in[i]!=wrap_mark[i])return B2L_AKS_BAD_ARGUMENT;
    n-=B2L_AKS_WRAP_HEAD;
    if(c->structure_output_capacity<n)return B2L_AKS_NO_SPACE;
    for(i=0;i<n;i++)r->structure[i]=in[B2L_AKS_WRAP_HEAD+i]^wrap_pattern(i);
    r->structure_size=n;
    return B2L_AKS_SUCCESS;
}
enum b2l_aks_result b2l_aks_dispatch(struct b2l_aks_client *s,
    const struct b2l_aks_call *c,struct b2l_aks_reply *r)
{
    if(r)clear_reply(r);
    if(!s||!c||!r)return B2L_AKS_BAD_ARGUMENT;
    if(c->scalar_input_count>B2L_AKS_MAX_SCALARS||
       c->scalar_output_capacity>B2L_AKS_MAX_SCALARS||
       (c->scalar_input_count&&!c->scalar_input)||
       c->structure_input_size>B2L_AKS_MAX_STRUCTURE||
       (c->structure_input_size&&!c->structure_input))return B2L_AKS_BAD_ARGUMENT;
    if(s->closed)return B2L_AKS_NOT_OPEN;
    /* iOS 26 selector 0 is an empty IOConnectCallMethod after type-0 open. */
    if(c->selector==0){
        if(c->scalar_input_count||c->scalar_output_capacity||
           c->structure_input_size||c->structure_output_capacity)return B2L_AKS_BAD_ARGUMENT;
        s->opened=1;return B2L_AKS_SUCCESS;
    }
    if(!s->opened)return B2L_AKS_NOT_OPEN;
    switch(c->selector){
    case 14: /* aks_get_system: default ID omits the input scalar. */
        if(c->scalar_input_count>1||c->structure_input_size||c->structure_output_capacity)
            return B2L_AKS_BAD_ARGUMENT;
        if(c->scalar_input_count&&!system_handle(c->scalar_input[0]))return B2L_AKS_NOT_FOUND;
        if(c->scalar_output_capacity!=1)return B2L_AKS_BAD_ARGUMENT;
        r->scalars[0]=0;r->scalar_count=1;return B2L_AKS_SUCCESS;
    case 17: /* aks_get_device_state: DER dictionary, not a C structure. */
    case 35: /* aks_get_device_state_extended: same DER transport. */
        if(c->scalar_input_count!=1||c->scalar_output_capacity||c->structure_input_size)
            return B2L_AKS_BAD_ARGUMENT;
        /* Round 115: any bag gets the one answer there is. iOS asks for its user
         * and session bags too, and was refused about 60 times a boot (ios-b1lte
         * B1L-0208, ios-pipa 0055). */
        {
            /* Native SBF maps sls=3 to Disabled (no passcode). Its decoder
             * initializes omitted optional fields to zero. Report only the
             * established state of our existing volatile no-passcode bag0;
             * no keys, secrets, UUID, SEP or hardware state are invented.
             * SET { SEQUENCE { UTF8String "sls", INTEGER 3 } }. */
            static const uint8_t no_passcode[]={0x31,0x0a,0x30,0x08,0x0c,0x03,
                's','l','s',0x02,0x01,0x03};
            if(c->structure_output_capacity<sizeof(no_passcode))return B2L_AKS_NO_SPACE;
            for(size_t i=0;i<sizeof(no_passcode);i++)r->structure[i]=no_passcode[i];
            r->structure_size=sizeof(no_passcode);
            return B2L_AKS_SUCCESS;
        }
    case 7: /* aks_get_lock_state: 1 handle -> 1 state scalar, no structures. */
        if(c->scalar_input_count!=1||c->scalar_output_capacity!=1||
           c->structure_input_size||c->structure_output_capacity)return B2L_AKS_BAD_ARGUMENT;
        /* Round 151: any bag, as selectors 17 and 35 (the user's was refused 7 times in boots 160 and 161).
         * locked bits clear, unlocked-since-boot bit set (no passcode). */
        r->scalars[0]=4;r->scalar_count=1;return B2L_AKS_SUCCESS;
    case 10:return b2l_aks_wrap(c,r);   /* {handle, class}, key -> wrapped key */
    case 11:return b2l_aks_unwrap(c,r); /* wrapped key -> key */
    case 26: /* aks_assert_hold: {handle, kind, for how long}; nothing comes back. */
    case 27: /* aks_assert_drop: {handle, kind} */
        /* Round 151. Who holds one asks that the bag not lock meanwhile. Without a passcode it never locks: held by itself,
         * and there is nothing to count. */
        if(c->scalar_input_count!=(c->selector==26?3u:2u)||c->scalar_output_capacity||
           c->structure_input_size||c->structure_output_capacity)return B2L_AKS_BAD_ARGUMENT;
        return B2L_AKS_SUCCESS;
    default:
        /* Includes create/load/save and unproved state selectors. */
        return B2L_AKS_UNSUPPORTED;
    }
}
#include "b2l_code_aks.h"

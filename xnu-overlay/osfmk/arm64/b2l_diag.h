/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef B2L_DIAG_H
#define B2L_DIAG_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Keys below are already obfuscated scalar snapshots, never label pointers. */
void b2l_diag_mach_construct(uint32_t,uint32_t,uint32_t,uint32_t,uint64_t,uint64_t,int);
void b2l_diag_mach_validate(uint32_t,uint32_t,uint32_t,uint64_t,uint64_t,uint32_t,uint64_t,uint64_t,int,unsigned);
void b2l_diag_progress(void);
void b2l_diag_record(const char*,...) __attribute__((format(printf,1,2)));
void b2l_diag_wait(const char*,uint64_t,uint64_t,uint64_t);
void b2l_diag_ipc(int,uint64_t,uint32_t,uint32_t,int32_t,uint32_t,uint32_t,uint32_t);
void b2l_diag_receive(uint64_t,uint32_t,uint32_t,uint64_t,uint32_t,uint64_t);
void b2l_diag_ports(int,int32_t,uint32_t,uint64_t,uint64_t,uint32_t,uint32_t);
void b2l_diag_sonce(uint64_t,uint32_t,uint64_t);
void b2l_diag_checkpoint(void);
void b2l_diag_syscall(unsigned,int,const uint64_t*);
void b2l_diag_service(const char*,const char*,uint64_t);
/* Round 171: the six that stand in every system call and Mach message. With b2l_diag=0, as always but for a diagnosis, they were six
 * calls a message that looked at one word and came back; now the word is looked at on the spot. It is not 0 until the boot argument
 * was read. A system call this kernel has not got is told in any case (b2l_miss). b2l_diag.c, which has the bodies, wants none of this. */
extern unsigned b2l_diag_awake;
#ifndef B2L_DIAG_BODIES
#define B2L_DIAG_AWAKE                  __builtin_expect(__atomic_load_n(&b2l_diag_awake,__ATOMIC_RELAXED)!=0,0)
#define b2l_diag_wait(...)              do{if(B2L_DIAG_AWAKE)(b2l_diag_wait)(__VA_ARGS__);}while(0)
#define b2l_diag_ipc(...)               do{if(B2L_DIAG_AWAKE)(b2l_diag_ipc)(__VA_ARGS__);}while(0)
#define b2l_diag_receive(...)           do{if(B2L_DIAG_AWAKE)(b2l_diag_receive)(__VA_ARGS__);}while(0)
#define b2l_diag_ports(...)             do{if(B2L_DIAG_AWAKE)(b2l_diag_ports)(__VA_ARGS__);}while(0)
#define b2l_diag_sonce(...)             do{if(B2L_DIAG_AWAKE)(b2l_diag_sonce)(__VA_ARGS__);}while(0)
#define b2l_diag_syscall(code,error,args) do{if((error)==78/*ENOSYS*/||B2L_DIAG_AWAKE)(b2l_diag_syscall)((code),(error),(args));}while(0)
#endif
/* Round 126: a request iOS made that this kernel cannot serve (bsd/kern/b2l_miss.h). */
void b2l_miss(const char *kind,const char *what,const char *detail,uint64_t a,uint64_t b);
#ifdef __cplusplus
}
#endif
#endif

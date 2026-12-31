/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef B2L_DIAG_H
#define B2L_DIAG_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
void b2l_diag_record(const char*,...) __attribute__((format(printf,1,2)));
/* Round 126: a request iOS made that this kernel cannot serve (bsd/kern/b2l_miss.h). */
void b2l_miss(const char *kind,const char *what,const char *detail,uint64_t a,uint64_t b);
/* The looks at every Mach message and system call of builds 53 to 94 (patches 0042 to 0049) are over since round 177, and their bodies are gone. Those
 * patches' lines still name them, and the compiler still reads their arguments; nothing is called and nothing is built. A system call this kernel
 * has not got (ENOSYS) is told as before. */
void b2l_diag_mach_construct(uint32_t,uint32_t,uint32_t,uint32_t,uint64_t,uint64_t,int);
void b2l_diag_mach_validate(uint32_t,uint32_t,uint32_t,uint64_t,uint64_t,uint32_t,uint64_t,uint64_t,int,unsigned);
void b2l_diag_wait(const char*,uint64_t,uint64_t,uint64_t);
void b2l_diag_ipc(int,uint64_t,uint32_t,uint32_t,int32_t,uint32_t,uint32_t,uint32_t);
void b2l_diag_receive(uint64_t,uint32_t,uint32_t,uint64_t,uint32_t,uint64_t);
void b2l_diag_ports(int,int32_t,uint32_t,uint64_t,uint64_t,uint32_t,uint32_t);
void b2l_diag_sonce(uint64_t,uint32_t,uint64_t);
void b2l_diag_checkpoint(void);
void b2l_diag_service(const char*,const char*,uint64_t);
#define b2l_diag_mach_construct(...)    do{if(0)(b2l_diag_mach_construct)(__VA_ARGS__);}while(0)
#define b2l_diag_mach_validate(...)     do{if(0)(b2l_diag_mach_validate)(__VA_ARGS__);}while(0)
#define b2l_diag_wait(...)              do{if(0)(b2l_diag_wait)(__VA_ARGS__);}while(0)
#define b2l_diag_ipc(...)               do{if(0)(b2l_diag_ipc)(__VA_ARGS__);}while(0)
#define b2l_diag_receive(...)           do{if(0)(b2l_diag_receive)(__VA_ARGS__);}while(0)
#define b2l_diag_ports(...)             do{if(0)(b2l_diag_ports)(__VA_ARGS__);}while(0)
#define b2l_diag_sonce(...)             do{if(0)(b2l_diag_sonce)(__VA_ARGS__);}while(0)
#define b2l_diag_checkpoint()           do{if(0)(b2l_diag_checkpoint)();}while(0)
#define b2l_diag_service(...)           do{if(0)(b2l_diag_service)(__VA_ARGS__);}while(0)
#define b2l_diag_syscall(code,error,args) do{if((error)==78/*ENOSYS*/)b2l_miss("syscall",0,0,(uint64_t)(code),(args)[0]);}while(0)
#ifdef __cplusplus
}
#endif
#endif

#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Exercise the actual kernel-owned early renderer with host-backed scanout."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def main():
    if len(sys.argv) != 2:
        raise SystemExit("usage: test_early_console.py /path/to/patched/xnu")
    body = (Path(sys.argv[1]) / "osfmk/arm64/b2l_early.c").read_text()
    body = "\n".join(line for line in body.splitlines() if not line.startswith("#include"))
    # Substitute only MMIO mapping and architectural barrier for a host test.
    # Geometry validation, rendering, cursor state and ring behavior are unchanged.
    body = body.replace("b2l_fb = (volatile uint32_t *)(uintptr_t)physical;",
                        "b2l_fb = host_framebuffer;")
    body = body.replace('__asm__ volatile("dsb sy" ::: "memory");', '(void)0;')
    body = body.replace('__builtin_arm_rsr64("MPIDR_EL1")', 'host_mpidr')
    pre = r'''
#include <stdint.h>
#include <stdarg.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <assert.h>
#define B2L 1
#define B2L_BOOTSTRAP_TABLE_PAGES 16
#define B2L_FB_RESERVED_BASE 0xCA000000ULL
#define B2L_FB_RESERVED_SIZE 0x01400000ULL
struct video { uint64_t v_baseAddr,v_display,v_rowBytes,v_width,v_height,v_depth; };
typedef struct { struct video Video; uint64_t memSize; } boot_args;
void b2l_early_putc(char c);
void b2l_boot_stage(const char *);
void b2l_early_trace(const char *,...);
static int host_quiet_arg;
static int PE_parse_boot_argn(const char *name,void *out,size_t size){
 assert(size==sizeof(int));*(int*)out=!strcmp(name,"b2l_console_quiet")?host_quiet_arg:0;return 1;
}
#define __startup_func __attribute__((unused))
#define STARTUP(phase,rank,function)
enum {B2L_LOG_BAD_ARGUMENT=-1};
static uint64_t mach_absolute_time(void){return 123000000;}
static void absolutetime_to_nanoseconds(uint64_t ticks,uint64_t *ns){*ns=ticks;}
static _Thread_local unsigned long long host_mpidr;
void b2l_smp_dump(void) { b2l_early_putc('S'); b2l_early_putc('\n'); }
static uint64_t host_log_count;static unsigned char host_log_last;
void b2l_log_append(char c){++host_log_count;host_log_last=(unsigned char)c;}
unsigned char iso_font[256*16];
static volatile uint32_t *host_framebuffer;
void b2l_early_panic(const char *, va_list *);
typedef uintptr_t vm_offset_t;
#define FALSE 0
static int host_interrupts=1,host_flushes,host_flush_error,host_recovery,host_guarded;
static int ml_set_interrupts_enabled(int on){int was=host_interrupts;host_interrupts=on;return was;}
static int ml_validate_nofault(vm_offset_t at,size_t size){(void)at;(void)size;return 0;}
int b2l_log_panic_flush(void){assert(!host_interrupts);host_flushes++;return host_flush_error;}
void b2l_guard_panic(void){assert(host_flushes==1);host_guarded++;}     /* round 171: what the watchers kept, after the first flush */
void b2l_power_panic_recovery(void){assert(host_flushes==2);host_recovery++;}
static int host_shown,host_unsaved;
void b2l_power_init(void){}
void b2l_fb_panic_show(void){host_shown++;}
void b2l_power_panic_unsaved(void){assert(host_shown);host_unsaved++;}
void b2l_early_putc(char c);
static void _doprnt(const char *fmt,va_list *args,void (*putc_fn)(char),int radix) {
 char text[512]; (void)radix; vsnprintf(text,sizeof(text),fmt,*args);
 for(const char*p=text;*p;++p)putc_fn(*p);
}
'''
    post = r'''
static void canaries(const uint8_t *raw,size_t size,unsigned width,unsigned height,unsigned stride) {
 for(size_t i=0;i<64;++i){assert(raw[i]==0x5a);assert(raw[64+size+i]==0x5a);}
 for(unsigned y=0;y<height;++y)for(unsigned x=width*4;x<stride;++x)
  assert(raw[64+(size_t)y*stride+x]==0x5a);
}
static void panic_format(const char *fmt,...) { va_list ap;va_start(ap,fmt);b2l_early_panic(fmt,&ap);va_end(ap); }
int main(void) {
 const unsigned width=1440,height=3040,stride=width*4+64;
 const size_t size=(size_t)height*stride;
 uint8_t *raw=malloc(size+128),*second=malloc(size+128);
 memset(raw,0x5a,size+128);memset(second,0x5a,size+128);
 host_framebuffer=(volatile uint32_t *)(raw+64);
 memset(iso_font,0x81,sizeof(iso_font));
 boot_args args={.Video={.v_baseAddr=B2L_FB_RESERVED_BASE|1,.v_width=width,
  .v_height=height,.v_rowBytes=stride,.v_depth=32}};
 b2l_early_init(&args);assert(b2l_early_available());assert(b2l_scale==3);
 assert(b2l_early_virtual()==(uintptr_t)(raw+64));
 uint64_t pa,bytes;assert(b2l_early_range(&pa,&bytes));assert(pa==B2L_FB_RESERVED_BASE&&bytes==size);
 b2l_col=0;b2l_row=b2l_rows-1;
 uint64_t logged=host_log_count;
 b2l_early_putc((char)0xff);assert(b2l_col==1);
 assert(host_log_count==logged+1&&host_log_last==0xff);
 unsigned y=b2l_row*16*b2l_scale;
 const uint32_t *line=(const uint32_t *)(raw+64+(size_t)y*stride);
 for(unsigned x=0;x<24;++x)assert(line[x]==((x<3||x>=21)?0xffffffff:0xff000000));
 b2l_early_putc('\r');assert(b2l_col==0);
 b2l_early_putc('\n');assert(b2l_row==0&&b2l_col==0);
 for(unsigned i=0;i<1500;++i)b2l_early_putc(i%43==0?'\n':(char)(i&255));
 canaries(raw,size,width,height,stride);
 b2l_early_relocate((uintptr_t)(second+64));
 assert(b2l_early_virtual()==(uintptr_t)(second+64));
 b2l_early_mark(19,"relocated");
 b2l_early_fault("first",0x1234,0x5678,0xabcd,4);
 b2l_early_fault("second",0,0,0,0);
 assert(b2l_first_fault.ready&&b2l_first_fault.pc==0x1234&&b2l_first_fault.lr==0x5678);
 /* Quiet startup keeps every log byte, does not touch scanout and can be
  * disabled. A panic below must still draw while quiet is enabled. */
 uint8_t *quiet_copy=malloc(size);memcpy(quiet_copy,second+64,size);
 host_quiet_arg=1;b2l_early_console_policy();logged=host_log_count;
 b2l_early_trace("persistent log while quiet\n");
 assert(host_log_count>logged&&!memcmp(quiet_copy,second+64,size));
 host_quiet_arg=0;b2l_early_console_policy();assert(!b2l_console_quiet);
 host_quiet_arg=1;b2l_early_console_policy();free(quiet_copy);
 panic_format("test %u",17U);
 canaries(second,size,width,height,stride);
 /* The first panic owns output; a second CPU cannot modify scanout or log.
  * Later output by the owner may wrap, but cannot erase the retained header. */
 assert(b2l_panic_owner==1&&b2l_panic_floor>0);
 size_t band=(size_t)b2l_panic_floor*16*b2l_scale*stride;
 uint8_t *snapshot=malloc(size),*header=malloc(band);
 memcpy(snapshot,second+64,size);memcpy(header,second+64,band);
 logged=host_log_count;host_mpidr=1;
 b2l_early_putc('X');b2l_early_trace("foreign CPU\n");panic_format("nested foreign");
 assert(host_log_count==logged&&memcmp(snapshot,second+64,size)==0);
 /* The log was saved twice, before and after the message, and recovery asked for once. */
 assert(host_flushes==2&&host_recovery==1);
 host_mpidr=0;panic_format("nested owner");
 assert(host_flushes==2&&host_recovery==1);
 assert(memcmp(snapshot,second+64,size)==0);
 assert(!host_shown&&!host_unsaved);
 for(unsigned i=0;i<200;++i)b2l_early_trace("later panic detail %u\n",i);
 assert(memcmp(header,second+64,band)==0);
 free(snapshot);free(header);
 /* The log has no disk yet: the text is shown and the phone restarts by itself later; an error of the disk itself
  * leaves it on the screen; a second save that works restarts at once. */
 b2l_panic_owner=0;host_flushes=0;host_flush_error=B2L_LOG_BAD_ARGUMENT;panic_format("too early");
 assert(host_flushes==2&&host_recovery==1&&host_shown==1&&host_unsaved==1);
 b2l_panic_owner=0;host_flushes=0;host_flush_error=5;panic_format("disk error");
 assert(host_flushes==2&&host_recovery==1&&host_shown==2&&host_unsaved==1);
 host_flush_error=0;
 const uint64_t bad_bases[]={B2L_FB_RESERVED_BASE-4096,B2L_FB_RESERVED_BASE+B2L_FB_RESERVED_SIZE-4096,UINT64_MAX-8};
 for(unsigned i=0;i<sizeof(bad_bases)/sizeof(bad_bases[0]);++i){
  b2l_active=0;args.Video.v_baseAddr=bad_bases[i];b2l_early_init(&args);assert(!b2l_active);
 }
 args.Video.v_baseAddr=B2L_FB_RESERVED_BASE;args.Video.v_rowBytes=width*4-4;
 b2l_early_init(&args);assert(!b2l_active);
 args.Video.v_rowBytes=stride;args.Video.v_depth=16;
 b2l_early_init(&args);assert(!b2l_active);
 canaries(raw,size,width,height,stride);canaries(second,size,width,height,stride);
 b2l_active=0;logged=host_log_count;b2l_early_putc('X');assert(host_log_count==logged+1&&host_log_last=='X');
 free(raw);free(second);puts("B2L early console geometry/ring/CR/relocation, first-panic owner and retained header passed");
}
'''
    with tempfile.TemporaryDirectory(prefix="b2l-early-console-") as temporary:
        root = Path(temporary)
        source, binary = root / "test.c", root / "test"
        source.write_text(pre + body + post)
        compiler = shlex.split(os.environ.get("CC", "clang"))
        subprocess.run(compiler + ["-std=c11", "-Wall", "-Wextra", "-Werror",
            "-fsanitize=address,undefined", str(source), "-o", str(binary)], check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    main()

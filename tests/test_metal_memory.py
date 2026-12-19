#!/usr/bin/env python3
"""Round 121 (boot 120): what the Metal library does as the GPU's memory fills.

Boot 120: backboardd held 1466 MB, every create was refused, Mesa wrote through
a NULL pointer and the screen was gone. This compiles the parts as they are:

- b2l_mtl.c: the budget a texture is refused at (compressed formats counted in
  blocks), the census by Core Animation's names, the label of a texture;
- b2l-metal.c: the purge of Core Animation's caches, its threshold and pace;

and checks that the limits stand in order: the purge, the budget, the kernel's
limit, and past it the reserve for Mesa's small objects.
"""
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
s = (ROOT / "scripts/mesa/b2l-target/b2l_mtl.c").read_text(encoding="utf-8")
m = (ROOT / "userspace/b2l-metal.c").read_text(encoding="utf-8")
k = (ROOT / "xnu-overlay/iokit/Kernel/arm/B2LMali.cpp").read_text(encoding="utf-8")


def cut(text, start, end="\n}\n"):
    at = text.index(start)
    return text[at:text.index(end, at) + len(end)]


def size(text, name):
    value = re.search(r"#define " + name + r"\s+\((\d+)ull << (\d+)\)", text)
    return int(value[1]) << int(value[2])


assert size(m, "MEMORY_HIGH") < size(s, "TEXTURE_BUDGET") < size(k, "B2L_RT_BO_LIMIT")
assert size(k, "B2L_RT_BO_LIMIT") - size(s, "TEXTURE_BUDGET") >= 512 << 20      # Mesa's own: 300 MB in boot 120
assert size(k, "B2L_RT_BO_RESERVE") >= 128 << 20 and size(k, "B2L_RT_BO_SMALL") >= 80 << 10
assert "B2L_RT_BO_LIMIT + (bytes <= B2L_RT_BO_SMALL ? B2L_RT_BO_RESERVE : 0)" in k

src = '''#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define MAX2(a,b) ((a)>(b)?(a):(b))
#define CENSUS_GROUPS 64
static uint64_t alive_texture_bytes, alive_buffer_bytes;
static int census_lock;
#define pthread_mutex_lock(l) assert((*(l))++==0)
#define pthread_mutex_unlock(l) assert(--(*(l))==0)
struct pipe_resource { unsigned width0,height0,depth0,array_size,nr_samples,last_level; int format; };
#define DIV_ROUND_UP(a,b) (((a)+(b)-1)/(b))
#define u_minify(v,l) MAX2((v)>>(l),1u)
/* 99: ASTC 4x4 */
static unsigned util_format_get_blocksize(int f){return f==99?16u:(unsigned)f;}
static unsigned util_format_get_nblocksx(int f,unsigned x){return f==99?DIV_ROUND_UP(x,4u):x;}
static unsigned util_format_get_nblocksy(int f,unsigned y){return f==99?DIV_ROUND_UP(y,4u):y;}
struct b2l_mtl_texture { struct b2l_mtl_texture *census_next; uint64_t own_bytes, born_us; char label[40]; };
static struct b2l_mtl_texture *census_textures;
static char notes[40000];
static void addnl(char *s,const char *a){size_t n=strlen(s); memcpy(s+n,a,strlen(a)+1);}
#define b2l_drm_note(...) do { snprintf(notes+strlen(notes),sizeof(notes)-strlen(notes),__VA_ARGS__); addnl(notes,"\\n"); } while(0)
''' + cut(s,'#define TEXTURE_BUDGET','\n') + cut(s,'static uint64_t\nresource_bytes(') + cut(s,'static bool\nbudget_has(') + cut(s,'static void\ncensus_labels(') + cut(s,'static void\ntexture_label(') + cut(s,'static uint64_t\nalive_bytes(') + '''
/* b2l-metal.c */
typedef unsigned mach_port_t;
#define MACH_PORT_NULL 0
#define RTLD_DEFAULT NULL
#define QOS_CLASS_DEFAULT 0
static struct { int version; uint64_t (*alive_bytes)(void); } table = { 7, alive_bytes }, *mtl = &table;
static uint64_t clock_us = 1000; static uint64_t now_us(void){return clock_us;}
static const char *prog = "backboardd";
#define getprogname() prog
static int purges, queued;
static void purge_call(mach_port_t p){assert(p==0); purges++; alive_texture_bytes/=2;}
static void *find(void *h,const char *n){(void)h; assert(strcmp(n,"CARenderServerPurgeServer")==0); return (void*)purge_call;}
#define dlsym find
#define usleep(x) (clock_us += (x))
#define say(...) do { snprintf(notes+strlen(notes),sizeof(notes)-strlen(notes),__VA_ARGS__); addnl(notes,"\\n"); } while(0)
#define dispatch_get_global_queue(a,b) 0
static void run(int q,void*c,void(*f)(void*)){(void)q; queued++; f(c);}
#define dispatch_async_f run
''' + cut(m,'#define MEMORY_HIGH','\n') + cut(m,'static void\nmemory_purge(') + cut(m,'static void\nmemory_watch(') + '''
int main(void)
{
	struct pipe_resource astc={1026,1024,1,2,0,1,99}, vol={64,64,8,1,0,3,4}, ms={10,10,1,1,4,0,8};
	assert(resource_bytes(&astc) == 257ull * 256 * 16 * 2 + 129ull * 128 * 16 * 2);
	assert(resource_bytes(&vol) == 131072 + 16384 + 2048 + 256 && resource_bytes(&ms) == 3200);
	struct pipe_resource full={1180,2406,1,1,0,0,8}, small={128,128,1,1,0,0,4}, mip={640,224,1,1,0,5,4};
	assert(budget_has(&full)&&budget_has(&small));
	alive_texture_bytes=TEXTURE_BUDGET-(21u<<20); assert(!budget_has(&full)&&budget_has(&small)&&budget_has(&mip));
	alive_buffer_bytes=21u<<20; assert(!budget_has(&mip)&&budget_has(&small));
	static struct b2l_mtl_texture t[200];
	for(int i=0;i<200;i++){t[i].census_next=i?&t[i-1]:NULL;t[i].own_bytes=1u<<20;t[i].born_us=i<100?0:99000000;char n[60];snprintf(n,sizeof n,i<150?"backdrop":"a name longer than what the structure has room for %d",i);texture_label(&t[i],n);}
	census_textures=&t[199]; census_labels(100000000); puts(notes);
	assert(strstr(notes,"named \\"backdrop\\": 150 textures, 150 MB; older than 30 s 100, 100 MB"));
	assert(strlen(t[199].label)==39);
	for(int i=0;i<200;i++) snprintf(t[i].label,40,"n%d",i);
	notes[0]=0; census_labels(100000000); assert(strstr(notes,"136 MB under more than 64 other names"));
	census_textures=NULL; notes[0]=0; census_labels(1); assert(notes[0]==0);
	texture_label(NULL,"x"); texture_label(&t[0],NULL);
	alive_buffer_bytes=0; alive_texture_bytes=MEMORY_HIGH-1; memory_watch(); assert(queued==0);
	notes[0]=0; alive_texture_bytes=1500ull<<20; memory_watch(); assert(queued==1&&purges==1); puts(notes); assert(strstr(notes,"750 MB a second later"));
	alive_texture_bytes=1500ull<<20; memory_watch(); assert(queued==1); clock_us+=20000000; memory_watch(); assert(queued==2);
	table.version=6; clock_us+=50000000; alive_texture_bytes=1500ull<<20; memory_watch(); assert(queued==2);
	puts("metal memory: the budget, the census by name and the purge: ok"); return 0;
}
'''
with tempfile.TemporaryDirectory() as folder:
    code, program = Path(folder) / "metal_memory.c", Path(folder) / "metal_memory"
    code.write_text(src)
    subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", str(code), "-o",
                    str(program)], check=True)
    subprocess.run([str(program)], check=True)

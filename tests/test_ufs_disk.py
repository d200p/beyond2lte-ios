#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Actual bounded byte/GPT code plus BSD strategy/ioctl bodies, ASan/UBSan.

All disk fixtures are synthetic and generated in the test. No device sectors,
GUIDs, serials or private headers are included.
"""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def function(text, name):
    start = text.index("\n" + name + "(") + 1
    # Include the immediately preceding return type, e.g. static int.
    start = text.rfind("\n", 0, start - 1) + 1
    if text[start:].startswith("b2l_"):
        raise AssertionError(name)
    opening = text.index("{", start)
    depth = 1
    end = opening + 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end] + "\n"


def main():
    xnu = Path(sys.argv[1]).resolve()
    dev_root = (Path(__file__).resolve().parent.parent / "xnu-overlay/bsd/dev"
                if "--overlay" in sys.argv[2:] else xnu / "bsd/dev")
    source = (dev_root / "b2l_ufs_disk.c").read_text()
    pre = r'''
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/fcntl.h>
#define PAGE_SIZE 16384
#include "b2l_ufs_core.h"
#include "b2l_ufs_transport.h"
#include "b2l_root_slot.h"
#include "b2l_data_volume.h"
#include "b2l_vault.h"
#ifndef FWRITE
#define FWRITE 2
#endif
#ifndef __unused
#define __unused __attribute__((unused))
#endif
#undef minor
#undef major
#undef makedev
#define major(x) ((int)((unsigned)(x) >> 16))
#define minor(x) ((unsigned)(x) & 0xffffU)
#define makedev(m,n) ((dev_t)(((unsigned)(m)<<16)|(n)))
#define B_READ 1
#undef VM_PROT_READ
#undef VM_PROT_WRITE
#define VM_PROT_READ 1
#define VM_PROT_WRITE 2
#define B_ASYNC 2
#define DKIOCGETBLOCKSIZE 1
#define DKIOCGETPHYSICALBLOCKSIZE 2
#define DKIOCGETBLOCKCOUNT 3
#define DKIOCSETBLOCKSIZE 4
#define DKIOCISWRITABLE 5
#define DKIOCISSOLIDSTATE 6
#define DKIOCGETBASE 7
#define DKIOCGETFEATURES 8
#define DKIOCGETMAXBLOCKCOUNTREAD 9
#define DKIOCGETMAXBYTECOUNTREAD 10
#define DKIOCGETMAXSEGMENTCOUNTREAD 11
#define DKIOCGETMAXBLOCKCOUNTWRITE 12
#define DKIOCGETMAXBYTECOUNTWRITE 13
#define DKIOCGETMAXSEGMENTCOUNTWRITE 14
#define DKIOCSYNCHRONIZE 15
#define DKIOCSYNCHRONIZECACHE 16
#define DKIOCGETMAXSEGMENTBYTECOUNTREAD 17
#define DKIOCGETMAXSEGMENTBYTECOUNTWRITE 18
#define DKIOCGETMINSEGMENTALIGNMENTBYTECOUNT 19
#define DKIOCGETCOMMANDPOOLSIZE 20
#define UIO_READ 0
#define UIO_WRITE 1
struct proc;
struct uio { int64_t offset, resid; int rw; unsigned char *data; size_t cursor; size_t iov_len[8]; unsigned iov_index,iov_count; };
struct buf { dev_t dev; uint32_t count,resid; int flags,error,completed,mapped; int64_t blkno; unsigned char *data; uint64_t mark; };
static unsigned held, read_calls, write_calls, sync_calls, map_calls, fault_call, fault_write_call;
static int map_error, sync_error, move_error, move_calls, fault_move_call, b2l_ufs_disk_lock, b2l_io_lock, listed, woken;
static unsigned char image[256*4096], scratch[4096];
static uint32_t bs=4096;
static struct b2l_ufs_reader b2l_reader;
static struct b2l_gpt b2l_partitions;
static unsigned b2l_root_index, b2l_aux_cache_index;
static uint64_t b2l_aux_cache_size;
static int b2l_block_major = 42, b2l_char_major = 43;
static const char *boot_rd;static int boot_apfs=1;
static int PE_parse_boot_argn(const char*name,void*out,size_t n){if(!strcmp(name,"b2l_root_apfs")){assert(n==sizeof(int));*(int*)out=boot_apfs;return 1;}assert(!strcmp(name,"rd"));if(!boot_rd)return 0;assert(n);size_t len=strlen(boot_rd);if(len>=n)len=n-1;memcpy(out,boot_rd,len);((char*)out)[len]=0;return 1;}
#define DEVFS_BLOCK 1
#define DEVFS_CHAR 2
#define UID_ROOT 0
#define GID_OPERATOR 5
static unsigned published_mode[2][B2L_GPT_MAX_ENTRIES+3];
static void*devfs_make_node(dev_t dev,int type,int uid,int gid,unsigned mode,const char*fmt,...){(void)fmt;assert(uid==UID_ROOT&&gid==GID_OPERATOR);assert(type==DEVFS_BLOCK||type==DEVFS_CHAR);published_mode[type-1][minor(dev)]=mode;return (void*)(uintptr_t)(minor(dev)+1);}
static void devfs_remove(void*node){assert(node);}
static char last_log[512];
static int host_printf(const char *fmt,...){va_list ap;va_start(ap,fmt);int n=vsnprintf(last_log,sizeof(last_log),fmt,ap);va_end(ap);return n;}
#define printf host_printf
struct b2l_ufs_view { uint64_t base,size; uint32_t sector_size; int ready,writable; void *block_node,*char_node; };
#define B2L_DATA_VIEW (B2L_GPT_MAX_ENTRIES + 1)
#define B2L_SYSTEM_VIEW (B2L_GPT_MAX_ENTRIES + 2)
static struct b2l_ufs_view b2l_views[B2L_GPT_MAX_ENTRIES+3];
static struct b2l_data_volume b2l_data, b2l_system;
static struct b2l_ufs_reader b2l_data_reader[B2L_DATA_PIECES], b2l_system_reader[B2L_DATA_PIECES];
static int b2l_system_no;
/* 1: with others; 2: alone. The list of the later requests has a lock of its own, never held around the disk's. */
static void lck_rw_lock_shared(int *l){assert(l==&b2l_ufs_disk_lock&&!held&&!listed);held=1;}
static void lck_rw_unlock_shared(int *l){(void)l;assert(held==1);held=0;}
static void lck_rw_lock_exclusive(int *l){assert(l==&b2l_ufs_disk_lock&&!held&&!listed);held=2;}
static void lck_rw_unlock_exclusive(int *l){(void)l;assert(held==2);held=0;}
static void lck_mtx_lock(int *l){assert(l==&b2l_io_lock&&!held&&!listed);listed=1;}
static void lck_mtx_unlock(int *l){(void)l;assert(listed);listed=0;}
typedef void*event_t;
static void thread_wakeup_one(event_t e){(void)e;assert(listed);woken++;}
int b2l_ufs_transport_queued(void){return 1;}
static dev_t buf_device(struct buf*b){return b->dev;}
static uint32_t buf_count(struct buf*b){return b->count;}
static void buf_setresid(struct buf*b,uint32_t n){b->resid=n;}
static int buf_flags(struct buf*b){return b->flags;}
static int64_t buf_blkno(struct buf*b){return b->blkno;}
static void buf_seterror(struct buf*b,int e){b->error=e;}
#define buf_attr(b) (b)
#define bufattr_cpoff(b) ((b)->mark)
/* (the real one has a test of its own, tests/test_vault.py: here, that a marked request goes that way, and no other does) */
static unsigned sealed_calls;
static int b2l_seal_request(int(*io)(const void*,uint64_t,size_t,int,void*,size_t*),const void*view,uint64_t mark,uint64_t offset,size_t count,int write,void*data,size_t*done){
 *done=0;sealed_calls++;if((mark^B2L_SEAL_MARK)!=B2L_SEAL_FILES)return EINVAL;
 for(size_t i=0;write&&i<count;i++)((unsigned char*)data)[i]^=0x5a;
 const int error=io(view,offset,count,write,data,done);
 for(size_t i=0;i<count;i++)((unsigned char*)data)[i]^=0x5a;
 return error;}
static void buf_biodone(struct buf*b){assert(!b->completed);b->completed=1;}
/* (to be read when they go out: a page mapped writable is a modified one) */
static int buf_map_range_with_prot(struct buf*b,caddr_t*out,int prot){map_calls++;assert(prot==(b->flags&B_READ?3:1));if(map_error)return map_error;b->mapped=1;*out=(void*)b->data;return 0;}
static int buf_unmap_range(struct buf*b){assert(b->mapped&&!b->completed);b->mapped=0;return 0;}
static int uio_rw(struct uio*u){return u->rw;}
static int64_t uio_resid(struct uio*u){return u->resid;}
static int64_t uio_offset(struct uio*u){return u->offset;}
static size_t uio_curriovlen(struct uio*u){return u->iov_index<u->iov_count?u->iov_len[u->iov_index]:0;}
static struct uio*uio_duplicate(struct uio*u){struct uio*p=malloc(sizeof(*p));if(p)*p=*u;return p;}
static void uio_free(struct uio*u){free(u);}
/* Faithful XNU contract: update ONLY current iovec but subtract full n/resid. */
static void uio_update(struct uio*u,size_t n){
 if(u->iov_index>=u->iov_count)return;assert(n<=(uint64_t)u->resid);
 size_t take=n>u->iov_len[u->iov_index]?u->iov_len[u->iov_index]:n;
 u->iov_len[u->iov_index]-=take;u->cursor+=take;u->offset+=n;u->resid-=n;
 while(u->iov_index<u->iov_count&&!u->iov_len[u->iov_index])u->iov_index++;
}
static int uiomove(caddr_t data,int count,struct uio*u){
 assert(!held);move_calls++;if(move_error)return move_error;
 assert(count>=0&&count<=u->resid);size_t remaining=(size_t)count;
 while(remaining){uio_update(u,0);size_t n=uio_curriovlen(u);assert(n);if(n>remaining)n=remaining;
  if(fault_move_call&&move_calls==fault_move_call){if(n>1)n/=2;
   if(u->rw==UIO_WRITE)memcpy(data,u->data+u->cursor,n);else memcpy(u->data+u->cursor,data,n);
   uio_update(u,n);return EFAULT;}
  if(u->rw==UIO_WRITE)memcpy(data,u->data+u->cursor,n);else memcpy(u->data+u->cursor,data,n);
  uio_update(u,n);data+=n;remaining-=n;
 }return 0;
}
static struct uio make_uio(int64_t offset,int64_t count,unsigned char*data){
 struct uio u={.offset=offset,.resid=count,.rw=UIO_WRITE,.data=data,.iov_len={(size_t)count},.iov_count=1};return u;
}
static int media_read(uint64_t lba,uint32_t count,void*out){
 read_calls++;assert(!listed&&(out!=scratch||held!=1));if(fault_call&&read_calls==fault_call)return EIO;
 assert(count&&count*bs<=65536&&lba<256&&count<=256-lba);
 memcpy(out,image+lba*bs,count*bs);return 0;
}
static int media_write(uint64_t lba,uint32_t count,const void*in){
 write_calls++;assert(!listed&&(in!=scratch||held!=1));if(fault_write_call&&write_calls==fault_write_call)return EIO;
 assert(count&&count*bs<=65536&&lba<256&&count<=256-lba);
 assert(lba*bs>=b2l_reader.writable_base&&(lba+count)*bs<=b2l_reader.writable_base+b2l_reader.writable_size);
 memcpy(image+lba*bs,in,count*bs);return 0;
}
int b2l_ufs_transport_sync(void){assert(!held);sync_calls++;return sync_error;}
'''
    listed = source[source.index("#define B2L_IO_THREADS"):source.index("/* The next one, or none that may be done now")]
    listed = "\n".join(line for line in listed.splitlines() if "LCK_MTX_DECLARE" not in line) + "\n"
    bodies = "static uint64_t b2l_io_edges, b2l_io_later, b2l_io_full;\n" + listed + "\n".join(function(source, name) for name in
                         ("b2l_view", "b2l_io", "b2l_view_pieces", "b2l_view_io", "b2l_sealed_view_io", "b2l_open", "b2l_strategy_now", "b2l_io_next", "b2l_strategy", "b2l_write", "b2l_ioctl_common", "b2l_probe_data", "b2l_probe_system", "b2l_select_root_slot", "b2l_probe_selected", "b2l_ufs_root_device",
                          "b2l_ufs_is_system", "b2l_ufs_system_refused", "b2l_ufs_root_name", "b2l_ufs_system_in_data",
                          "b2l_ufs_data_disk", "b2l_publish"))
    post = r'''
static void w32(unsigned char*p,uint32_t n){for(unsigned i=0;i<4;i++)p[i]=(unsigned char)(n>>(8*i));}
static void w64(unsigned char*p,uint64_t n){w32(p,(uint32_t)n);w32(p+4,(uint32_t)(n>>32));}
static uint32_t crc(const unsigned char*p,size_t n){uint32_t c=UINT32_MAX;while(n--){c^=*p++;for(unsigned j=0;j<8;j++)c=(c>>1)^(0xedb88320U&(0U-(c&1)));}return c^UINT32_MAX;}
static uint64_t backup_table(void){return 255-(8*128+bs-1)/bs;}
static unsigned char*entry(unsigned index){return image+2*bs+index*128;}
static void fix_header(unsigned char*h){w32(h+16,0);w32(h+16,crc(h,92));}
static void retable(void){
 uint32_t c=crc(image+2*bs,8*128);memcpy(image+backup_table()*bs,image+2*bs,8*128);
 w32(image+bs+88,c);w32(image+255*bs+88,c);
 fix_header(image+bs);fix_header(image+255*bs);
}
static void fixture(uint32_t block_size){
 bs=block_size;read_calls=write_calls=sync_calls=fault_call=fault_write_call=map_calls=map_error=sync_error=move_error=move_calls=fault_move_call=held=0;memset(image,0,sizeof(image));
 b2l_reader=(struct b2l_ufs_reader){.block_count=256,.block_size=bs,.read=media_read,.scratch=scratch,.write=media_write};
 b2l_root_index=0;boot_rd=NULL;
 for(unsigned k=0;k<2;k++){
  unsigned char*h=image+(k?255:1)*bs;memcpy(h,"EFI PART",8);w32(h+8,0x10000);w32(h+12,92);
  w64(h+24,k?255:1);w64(h+32,k?1:255);w64(h+40,8);w64(h+48,252);
  /* Deliberately synthetic GUID, never derived from a device. */
  h[56]=0x11;w64(h+72,k?backup_table():2);w32(h+80,8);w32(h+84,128);
 }
 for(unsigned k=0;k<2;k++){
  unsigned char*p=entry(k);p[0]=0x22;p[16]=(unsigned char)(k+1);
  w64(p+32,k?32:16);w64(p+40,k?47:23);
  const char*name=k?"super":"SYSTEM";for(unsigned i=0;name[i];i++)p[56+2*i]=(unsigned char)name[i];
 }
 retable();
}
static void gpt_tests(void){
 struct b2l_gpt*g=malloc(sizeof(*g));assert(g);
 for(unsigned n=0;n<2;n++){
  fixture(n?4096:512);assert(!b2l_gpt_read(&b2l_reader,g));
  assert(g->entry_count==8&&g->partition_count==2&&g->partitions[0].first_lba==16&&g->partitions[0].block_count==8);
  assert(b2l_gpt_label_equal(g->partitions[0].name,"system"));assert(!b2l_gpt_label_equal(g->partitions[0].name,"system_a"));
  assert(g->partitions[1].index==2&&!strcmp(g->partitions[1].name,"super"));
 }
 fixture(4096);image[bs+16]^=1;assert(b2l_gpt_read(&b2l_reader,g)==EINVAL&&g->partition_count==0);
 fixture(4096);image[255*bs+16]^=1;assert(b2l_gpt_read(&b2l_reader,g)==EINVAL);
 fixture(4096);image[2*bs+100]^=1;assert(b2l_gpt_read(&b2l_reader,g)==EINVAL);
 fixture(4096);image[backup_table()*bs+100]^=1;assert(b2l_gpt_read(&b2l_reader,g)==EINVAL);
 fixture(4096);w64(image+bs+72,8);fix_header(image+bs);assert(b2l_gpt_read(&b2l_reader,g)==EINVAL);
 fixture(4096);w64(image+255*bs+72,252);fix_header(image+255*bs);assert(b2l_gpt_read(&b2l_reader,g)==EINVAL);
 fixture(4096);w64(image+bs+24,2);fix_header(image+bs);assert(b2l_gpt_read(&b2l_reader,g)==EINVAL);
 fixture(4096);w64(image+bs+32,254);fix_header(image+bs);assert(b2l_gpt_read(&b2l_reader,g)==EINVAL);
 fixture(4096);w32(image+bs+80,UINT32_MAX);fix_header(image+bs);assert(b2l_gpt_read(&b2l_reader,g)==EINVAL);
 fixture(4096);w32(image+bs+84,384);fix_header(image+bs);assert(b2l_gpt_read(&b2l_reader,g)==EINVAL);
 fixture(4096);w64(entry(0)+32,253);w64(entry(0)+40,254);retable();assert(b2l_gpt_read(&b2l_reader,g)==EINVAL&&g->partition_count==0);
 fixture(4096);w64(entry(0)+40,15);retable();assert(b2l_gpt_read(&b2l_reader,g)==EINVAL);
 fixture(4096);w64(entry(1)+32,20);retable();assert(b2l_gpt_read(&b2l_reader,g)==EINVAL&&g->partition_count==0);
 fixture(4096);memset(entry(0)+16,0,16);retable();assert(b2l_gpt_read(&b2l_reader,g)==EINVAL);
 fixture(4096);entry(0)[57]=0xd8;retable();assert(!b2l_gpt_read(&b2l_reader,g)&&g->partitions[0].name[0]=='?');
 fixture(4096);fault_call=3;assert(b2l_gpt_read(&b2l_reader,g)==EIO&&g->partition_count==0);
 fixture(4096);b2l_reader.block_count=UINT64_MAX;assert(b2l_gpt_read(&b2l_reader,g)==EINVAL);
 fixture(4096);b2l_reader.block_size=768;assert(b2l_gpt_read(&b2l_reader,g)==EINVAL);
 free(g);
}
static void read_tests(void){
 fixture(4096);for(size_t i=0;i<sizeof(image);i++)image[i]=(unsigned char)(i*17+i/4096);
 unsigned char out[8200];size_t done;memset(out,0xa5,sizeof(out));
 assert(!b2l_ufs_read_bytes(&b2l_reader,4095,8192,out+1,&done)&&done==8192);
 assert(!memcmp(out+1,image+4095,8192)&&out[0]==0xa5&&out[8193]==0xa5);
 unsigned before=read_calls;assert(b2l_ufs_read_view(&b2l_reader,UINT64_MAX,UINT64_MAX,UINT64_MAX,SIZE_MAX,1,NULL,&done)==EROFS&&done==0&&read_calls==before);
 assert(b2l_ufs_read_view(&b2l_reader,UINT64_MAX,1,0,1,0,out,&done)==EINVAL);
 assert(b2l_ufs_read_view(&b2l_reader,4096,4096,4097,1,0,out,&done)==EINVAL);
 assert(!b2l_ufs_read_view(&b2l_reader,4096,4096,4096,1,0,out,&done)&&done==0);
 assert(!b2l_ufs_read_view(&b2l_reader,4096,4096,4090,100,0,out,&done)&&done==6&&!memcmp(out,image+8186,6));
 /* Failed tail read preserves the completed unaligned prefix. */
 before=read_calls;fault_call=before+2;assert(b2l_ufs_read_view(&b2l_reader,0,sizeof(image),1,8192,0,out,&done)==EIO&&done==4095);
 fault_call=0;assert(b2l_ufs_read_bytes(&b2l_reader,0,1,NULL,&done)==EINVAL);
 /* Both native sector sizes, unaligned output, 64 KiB ceiling and
  * successful-prefix accounting when the second large command fails. */
 unsigned char *large=malloc(131074);assert(large);
 for(unsigned sector=512;sector<=4096;sector*=8){
  fixture(sector);for(size_t i=0;i<sizeof(image);i++)image[i]=(unsigned char)(i*13+i/sector);
  memset(large,0xa5,131074);
  assert(!b2l_ufs_read_bytes(&b2l_reader,0,131072,large+1,&done));
  assert(done==131072&&read_calls==2&&!memcmp(large+1,image,131072));
  assert(large[0]==0xa5&&large[131073]==0xa5);
  read_calls=0;fault_call=2;memset(large,0xa5,131074);
  assert(b2l_ufs_read_bytes(&b2l_reader,0,131072,large+1,&done)==EIO);
  assert(done==65536&&!memcmp(large+1,image,65536)&&large[65537]==0xa5);
  read_calls=0;fault_call=1;
  assert(b2l_ufs_read_bytes(&b2l_reader,0,65536,large+1,&done)==EIO&&done==0);
 }
 free(large);
}
static void write_view_tests(void){
 fixture(4096);for(size_t i=0;i<sizeof(image);i++)image[i]=(unsigned char)(i*23+i/4096);
 unsigned char *before=malloc(sizeof(image));assert(before);memcpy(before,image,sizeof(image));
 unsigned char data[131072];for(size_t i=0;i<sizeof(data);i++)data[i]=(unsigned char)(i*11+19);
 size_t done=99;
 assert(b2l_ufs_write_view(&b2l_reader,4096,131072,0,512,data,&done)==EROFS&&done==0&&!write_calls);
 b2l_reader.writable_base=4096;b2l_reader.writable_size=131072;
 /* Whole-LU aliases and any neighboring partition remain read-only. */
 assert(b2l_ufs_write_view(&b2l_reader,0,sizeof(image),4096,512,data,&done)==EROFS&&!write_calls&&!read_calls);
 assert(b2l_ufs_write_view(&b2l_reader,8192,4096,0,512,data,&done)==EROFS&&!write_calls);
 /* Request crosses the end: fail BEFORE writing even the in-range prefix. */
 assert(b2l_ufs_write_view(&b2l_reader,4096,131072,131071,2,data,&done)==EINVAL&&done==0&&!write_calls&&!read_calls);
 assert(b2l_ufs_write_view(&b2l_reader,4096,131072,UINT64_MAX,SIZE_MAX,data,&done)==EINVAL&&!write_calls);
 assert(b2l_ufs_write_view(&b2l_reader,4096,131072,0,1,NULL,&done)==EINVAL&&!write_calls);
 /* Cross two 4KiB boundaries; preserve every byte outside requested payload. */
 assert(!b2l_ufs_write_view(&b2l_reader,4096,131072,4095,8192,data,&done)&&done==8192);
 assert(write_calls==3&&read_calls==2&&!memcmp(image+8191,data,8192));
 assert(!memcmp(image,before,8191)&&!memcmp(image+16383,before+16383,sizeof(image)-16383));
 /* Native aligned multi-block writes batch at the transport's 64KiB ceiling. */
 read_calls=write_calls=0;assert(!b2l_ufs_write_view(&b2l_reader,4096,131072,0,sizeof(data),data,&done));
 assert(done==sizeof(data)&&write_calls==2&&!read_calls);
 unsigned prev=write_calls;fault_call=read_calls+1;
 assert(b2l_ufs_write_view(&b2l_reader,4096,131072,1,1,data,&done)==EIO&&done==0&&write_calls==prev);
 fault_call=0;read_calls=write_calls=0;fault_write_call=2;
 assert(b2l_ufs_write_view(&b2l_reader,4096,131072,4095,8192,data,&done)==EIO&&done==1&&write_calls==2);
 fault_write_call=0;assert(!b2l_ufs_write_view(&b2l_reader,4096,131072,131072,0,NULL,&done)&&done==0);
 free(before);
}
static void strategy_tests(void){
 fixture(4096);for(size_t i=0;i<sizeof(image);i++)image[i]=(unsigned char)(i*7+i/512);
 memset(b2l_views,0,sizeof(b2l_views));b2l_views[1]=(struct b2l_ufs_view){.base=4096,.size=8192,.sector_size=512,.ready=1};
 unsigned char out[10000];memset(out,0xa5,sizeof(out));
 struct buf b={.dev=1,.count=1024,.flags=B_READ,.blkno=1,.data=out+1};b2l_strategy(&b);
 assert(b.completed&&!b.error&&!b.resid&&!b.mapped&&!held&&!memcmp(out+1,image+4608,1024)&&out[0]==0xa5&&out[1025]==0xa5);
 unsigned before=read_calls,maps=map_calls;b=(struct buf){.dev=1,.count=512,.flags=0,.data=out};b2l_strategy(&b);
 assert(b.completed&&b.error==EROFS&&b.resid==512&&read_calls==before&&map_calls==maps);
 b=(struct buf){.dev=1,.count=512,.flags=B_READ,.blkno=-1,.data=out};b2l_strategy(&b);assert(b.error==EINVAL&&read_calls==before);
 b=(struct buf){.dev=1,.count=512,.flags=B_READ,.blkno=INT64_MAX,.data=out};b2l_strategy(&b);assert(b.error==EINVAL&&read_calls==before);
 b=(struct buf){.dev=999,.count=512,.flags=B_READ,.data=out};b2l_strategy(&b);assert(b.error==ENXIO&&b.resid==512);
 b=(struct buf){.dev=1,.count=1024,.flags=B_READ,.blkno=15,.data=out};b2l_strategy(&b);assert(!b.error&&b.resid==512);
 b=(struct buf){.dev=1,.count=512,.flags=B_READ,.blkno=16,.data=out};b2l_strategy(&b);assert(!b.error&&b.resid==512);
 b=(struct buf){.dev=1,.count=512,.flags=B_READ,.blkno=17,.data=out};b2l_strategy(&b);assert(b.error==EINVAL&&b.resid==512);
 map_error=ENOMEM;b=(struct buf){.dev=1,.count=512,.flags=B_READ,.data=out};b2l_strategy(&b);assert(b.error==ENOMEM&&!b.mapped&&!held);map_error=0;
 fault_call=read_calls+2;b=(struct buf){.dev=1,.count=7680,.flags=B_READ,.blkno=1,.data=out};b2l_strategy(&b);assert(b.error==EIO&&b.resid==4096&&!b.mapped&&!held);fault_call=0;
 assert(b2l_open(1,FWRITE,0,NULL)==EROFS&&b2l_open(999,0,0,NULL)==ENXIO&&!b2l_open(1,0,0,NULL));
 assert(b2l_write(1,NULL,0)==EROFS);
 uint64_t value=99;assert(!b2l_ioctl_common(1,DKIOCISWRITABLE,(void*)&value,0)&&value==0);
 assert(!b2l_ioctl_common(1,DKIOCGETPHYSICALBLOCKSIZE,(void*)&value,0)&&value==4096);
 value=0;assert(!b2l_ioctl_common(1,DKIOCGETBLOCKCOUNT,(void*)&value,0)&&value==16);
 value=4096;assert(!b2l_ioctl_common(1,DKIOCSETBLOCKSIZE,(void*)&value,0));
 value=0;assert(!b2l_ioctl_common(1,DKIOCGETBLOCKCOUNT,(void*)&value,0)&&value==2);
 value=1024;assert(b2l_ioctl_common(1,DKIOCSETBLOCKSIZE,(void*)&value,0)==EINVAL);
 value=512;assert(b2l_ioctl_common(1,DKIOCSETBLOCKSIZE,(void*)&value,1)==ENODEV);
 assert(!b2l_ioctl_common(1,DKIOCSETBLOCKSIZE,(void*)&value,0));
 assert(b2l_ioctl_common(1,999,(void*)&value,0)==ENOTTY&&!held);
}
static void write_adapter_tests(void){
 fixture(4096);memset(b2l_views,0,sizeof(b2l_views));
 b2l_views[0]=(struct b2l_ufs_view){.base=0,.size=sizeof(image),.sector_size=512,.ready=1};
 b2l_views[1]=(struct b2l_ufs_view){.base=4096,.size=8192,.sector_size=512,.ready=1,.writable=1};
 b2l_reader.writable_base=4096;b2l_reader.writable_size=8192;
 unsigned char in[9000];for(size_t i=0;i<sizeof(in);i++)in[i]=(unsigned char)(i*13);
 struct buf b={.dev=1,.count=1024,.flags=0,.blkno=1,.data=in};b2l_strategy(&b);
 assert(b.completed&&!b.error&&!b.resid&&!held&&!memcmp(image+4608,in,1024));
 /* round 179: what is marked is sealed on its way, by its place in the view, and opened on the way back; no other request is */
 assert(!sealed_calls);b=(struct buf){.dev=1,.count=4096,.flags=0,.blkno=0,.data=in,.mark=B2L_SEAL_MARK^B2L_SEAL_FILES};b2l_strategy(&b);
 assert(b.completed&&!b.error&&!b.resid&&sealed_calls==1&&image[4096]==(unsigned char)(0^0x5a)&&image[4097]==(unsigned char)(13^0x5a));
 b=(struct buf){.dev=1,.count=4096,.flags=B_READ,.blkno=0,.data=in,.mark=B2L_SEAL_MARK^B2L_SEAL_FILES};b2l_strategy(&b);
 assert(!b.error&&sealed_calls==2&&in[0]==0&&in[1]==13&&!held);
 b=(struct buf){.dev=1,.count=4096,.flags=B_READ,.blkno=0,.data=in,.mark=B2L_SEAL_MARK^9};b2l_strategy(&b);assert(b.error==EINVAL&&b.resid==4096&&!b.mapped);
 b=(struct buf){.dev=1,.count=1024,.flags=0,.blkno=1,.data=in};b2l_strategy(&b);assert(!b.error&&sealed_calls==3&&!memcmp(image+4608,in,1024));
 unsigned before=write_calls,reads=read_calls;
 b=(struct buf){.dev=0,.count=512,.flags=0,.blkno=8,.data=in};b2l_strategy(&b);
 assert(b.completed&&b.error==EROFS&&write_calls==before&&read_calls==reads);
 b=(struct buf){.dev=1,.count=1024,.flags=0,.blkno=15,.data=in};b2l_strategy(&b);
 assert(b.completed&&b.error==EINVAL&&b.resid==1024&&write_calls==before&&read_calls==reads);
 assert(!b2l_open(1,FWRITE,0,NULL)&&b2l_open(0,FWRITE,0,NULL)==EROFS);
 uint64_t value=0;assert(!b2l_ioctl_common(1,DKIOCISWRITABLE,(void*)&value,0)&&value==1);
 assert(!b2l_ioctl_common(1,DKIOCGETMAXBYTECOUNTWRITE,(void*)&value,0)&&value==65536);
 assert(!b2l_ioctl_common(1,DKIOCGETMAXBLOCKCOUNTWRITE,(void*)&value,0)&&value==128);
 assert(!b2l_ioctl_common(1,DKIOCGETMAXSEGMENTCOUNTWRITE,(void*)&value,0)&&value==4);
 assert(!b2l_ioctl_common(1,DKIOCSYNCHRONIZECACHE,NULL,0)&&sync_calls==1);
 sync_error=EIO;assert(b2l_ioctl_common(1,DKIOCSYNCHRONIZE,NULL,0)==EIO&&sync_calls==2);sync_error=0;
 assert(b2l_ioctl_common(0,DKIOCSYNCHRONIZECACHE,NULL,0)==EROFS&&sync_calls==2);
 /* Character copyin is unlocked; original UIO advances only for completed writes. */
 struct uio u=make_uio(4095,4097,in);
 assert(!b2l_write(1,&u,0)&&u.resid==0&&u.offset==8192&&u.cursor==4097&&!held);
 assert(!memcmp(image+8191,in,4097));
 before=write_calls;u=make_uio(8191,2,in);
 assert(b2l_write(1,&u,0)==EINVAL&&u.resid==2&&u.offset==8191&&write_calls==before);
 move_error=EFAULT;u=make_uio(0,512,in);
 assert(b2l_write(1,&u,0)==EFAULT&&u.resid==512&&write_calls==before);move_error=0;
 fault_write_call=write_calls+1;u=make_uio(0,512,in);
 assert(b2l_write(1,&u,0)==EIO&&u.resid==512&&u.offset==0);fault_write_call=0;
 /* Leading/embedded zero iovecs and fragments smaller than the 4KiB bounce. */
 u=(struct uio){.offset=0,.resid=4097,.rw=UIO_WRITE,.data=in,.iov_len={0,1,0,1000,3096},.iov_count=5};
 assert(!b2l_write(1,&u,0)&&!u.resid&&u.offset==4097&&u.cursor==4097&&u.iov_index==5);
 assert(!memcmp(image+4096,in,4097));
 /* Fault halfway through the second iovec: only first iovec reaches media. */
 u=(struct uio){.offset=0,.resid=1024,.rw=UIO_WRITE,.data=in,.iov_len={512,512},.iov_count=2};
 move_calls=0;fault_move_call=2;before=write_calls;
 assert(b2l_write(1,&u,0)==EFAULT&&u.resid==512&&u.offset==512&&u.cursor==512&&u.iov_index==1);
 assert(write_calls==before+1&&u.iov_len[1]==512);fault_move_call=0;
}
/* Round 140: whole blocks with others, the edges of a block alone; what nobody waits for goes to the list. */
static void side_by_side_tests(void){
 fixture(4096);for(size_t i=0;i<sizeof(image);i++)image[i]=(unsigned char)(i*5+i/4096);
 memset(b2l_views,0,sizeof(b2l_views));b2l_views[1]=(struct b2l_ufs_view){.base=4096,.size=131072,.sector_size=512,.ready=1,.writable=1};
 b2l_reader.writable_base=4096;b2l_reader.writable_size=131072;
 int wr;static unsigned char data[B2L_IO_ROOM+1][8192];struct buf list[B2L_IO_ROOM+1];
 uint64_t edges=b2l_io_edges;
 struct buf b={.dev=1,.count=8192,.flags=B_READ,.blkno=8,.data=data[0]};b2l_strategy(&b);
 assert(b.completed&&!b.error&&b2l_io_edges==edges&&!memcmp(data[0],image+8192,8192));
 b=(struct buf){.dev=1,.count=8192,.flags=B_READ,.blkno=9,.data=data[0]};b2l_strategy(&b);
 assert(b.completed&&!b.error&&b2l_io_edges==edges+1&&!memcmp(data[0],image+8704,8192));
 b=(struct buf){.dev=1,.count=512,.flags=0,.blkno=9,.data=data[0]};b2l_strategy(&b);assert(!b.error&&b2l_io_edges==edges+2);
 /* No threads (the old path, or before they are started): done at once, whatever its flags. */
 b2l_io_threads=0;b=(struct buf){.dev=1,.count=4096,.flags=B_READ|B_ASYNC,.blkno=0,.data=data[0]};b2l_strategy(&b);assert(b.completed&&!b2l_io_later);
 b2l_io_threads=B2L_IO_THREADS;
 for(unsigned round=0;round<3;round++){
  /* A few come and go first: the ring begins elsewhere every time. */
  for(unsigned i=0;i<=round;i++){b=(struct buf){.dev=1,.count=4096,.flags=B_READ|B_ASYNC,.data=data[0]};b2l_strategy(&b);assert(!b.completed&&b2l_io_next(&wr)==&b);b2l_strategy_now(&b);assert(b.completed);}
  unsigned calls=read_calls;woken=0;
  for(unsigned i=0;i<B2L_IO_ROOM;i++){list[i]=(struct buf){.dev=1,.count=4096,.flags=B_READ|B_ASYNC,.blkno=8*(i%32),.data=data[i]};b2l_strategy(&list[i]);assert(!list[i].completed);}
  assert(read_calls==calls&&woken==B2L_IO_ROOM&&b2l_io_list[0].held==B2L_IO_ROOM&&b2l_io_full==round);
  /* Full: whoever asks does it, and so does whoever waits. */
  list[B2L_IO_ROOM]=(struct buf){.dev=1,.count=4096,.flags=B_READ|B_ASYNC,.data=data[B2L_IO_ROOM]};b2l_strategy(&list[B2L_IO_ROOM]);
  assert(list[B2L_IO_ROOM].completed&&b2l_io_full==round+1);
  b=(struct buf){.dev=1,.count=4096,.flags=B_READ,.data=data[B2L_IO_ROOM]};b2l_strategy(&b);assert(b.completed);
  for(unsigned i=0;i<B2L_IO_ROOM;i++){struct buf*n=b2l_io_next(&wr);assert(n==&list[i]);b2l_strategy_now(n);assert(n->completed&&!n->error&&!memcmp(data[i],image+4096+4096*(i%32),4096));}
  for(unsigned i=0;i<B2L_IO_ROOM;i++)assert(list[i].completed==1);
  assert(!b2l_io_next(&wr));
 }
 assert(b2l_io_later==3*B2L_IO_ROOM+6);
 /* Reads and writes: a read first, a write for every eight of them, four writers at most, each kind in its own order. */
 {
  struct buf r[20],w[20];unsigned rd=0,wt=0,run=0;
  for(unsigned i=0;i<20;i++){
   w[i]=(struct buf){.dev=1,.count=4096,.flags=B_ASYNC,.blkno=8*i,.data=data[i]};b2l_strategy(&w[i]);
   r[i]=(struct buf){.dev=1,.count=4096,.flags=B_READ|B_ASYNC,.blkno=8*i,.data=data[i]};b2l_strategy(&r[i]);
  }
  while(rd<20){struct buf*n=b2l_io_next(&wr);if(wr){assert(n==&w[wt]&&run==8);wt++;run=0;b2l_io_writers--;}else{assert(n==&r[rd]);rd++;run++;}}
  assert(wt==2);for(unsigned i=0;i<B2L_IO_WRITERS;i++){assert(b2l_io_next(&wr)==&w[wt]&&wr);wt++;}
  assert(!b2l_io_next(&wr)&&!wr&&b2l_io_list[1].held==14&&b2l_io_writers==B2L_IO_WRITERS);          /* the fifth waits for an end */
  b2l_strategy(&r[0]);assert(b2l_io_next(&wr)==&r[0]&&!wr);                                  /* a read does not */
  while(wt<20){b2l_io_writers--;assert(b2l_io_next(&wr)==&w[wt]&&wr);wt++;}
  b2l_io_writers=0;assert(!b2l_io_next(&wr));b2l_io_later-=41;
 }
 /* An error is the request's own, told when it is done. */
 fault_call=read_calls+1;b=(struct buf){.dev=1,.count=4096,.flags=B_READ|B_ASYNC,.data=data[0]};b2l_strategy(&b);assert(!b.completed&&!b.error);
 b2l_strategy_now(b2l_io_next(&wr));assert(b.completed&&b.error==EIO&&b.resid==4096);fault_call=0;b2l_io_threads=0;
 /* Every question of vfs_init_io_attributes has an answer. */
 uint64_t v=99;assert(!b2l_ioctl_common(1,DKIOCGETMAXBYTECOUNTREAD,(void*)&v,0)&&v==B2L_UFS_MAX_IO_BYTES);
 assert(!b2l_ioctl_common(1,DKIOCGETMAXSEGMENTCOUNTREAD,(void*)&v,0)&&v==B2L_UFS_MAX_IO_BYTES/PAGE_SIZE);
 assert(!b2l_ioctl_common(1,DKIOCGETMAXSEGMENTBYTECOUNTREAD,(void*)&v,0)&&!v);v=99;
 assert(!b2l_ioctl_common(1,DKIOCGETMAXSEGMENTBYTECOUNTWRITE,(void*)&v,0)&&!v);v=99;
 assert(!b2l_ioctl_common(1,DKIOCGETMINSEGMENTALIGNMENTBYTECOUNT,(void*)&v,0)&&!v);
 uint32_t pool=0;assert(!b2l_ioctl_common(1,DKIOCGETCOMMANDPOOLSIZE,(void*)&pool,0)&&pool==B2L_IO_THREADS);
}
static void be32(unsigned char*p,uint32_t n){for(unsigned i=0;i<4;i++)p[i]=(unsigned char)(n>>(24-8*i));}
static void hfs_header(unsigned lba,unsigned version){
 unsigned char *h=image+lba*bs+1024;h[0]='H';h[1]=version==5?'X':'+';h[2]=0;h[3]=(unsigned char)version;
 be32(h+40,512);be32(h+44,8*bs/512);be32(h+48,0);
}
static void signature_tests(void){
 fixture(4096);assert(!b2l_gpt_read(&b2l_reader,&b2l_partitions));
 /* A partition named SYSTEM can really be the Android dynamic container. */
 unsigned char *magic=image+16*bs+4096;magic[0]=0x67;magic[1]=0x44;magic[2]=0x6c;magic[3]=0x61;
 b2l_probe_selected();assert(strstr(last_log,"SYSTEM p1")&&strstr(last_log,"container signature=Android LP geometry"));
 memset(magic,0,4);image[16*bs+1024]='H';image[16*bs+1025]='+';
 b2l_probe_selected();assert(strstr(last_log,"partition signature=HFS+/HFSX"));
 image[16*bs+1024]=0;image[16*bs+1025]=0;image[16*bs+1080]=0x53;image[16*bs+1081]=0xef;
 b2l_probe_selected();assert(strstr(last_log,"signature=ext4-family"));
 strcpy(b2l_partitions.partitions[1].name,"system");unsigned before=read_calls;
 b2l_probe_selected();assert(strstr(last_log,"matches=2")&&read_calls==before);
 assert(!b2l_root_index&&!b2l_reader.writable_size);
 fixture(4096);assert(!b2l_gpt_read(&b2l_reader,&b2l_partitions));hfs_header(16,4);
 b2l_probe_selected();assert(b2l_root_index==1&&b2l_reader.writable_base==16*bs&&b2l_reader.writable_size==8*bs);
 /* SYSTEM is selected, not a separate super or the containing whole-LU alias. */
 assert(strstr(last_log,"SYSTEM read-write authorized"));
 memset(b2l_views,0,sizeof(b2l_views));b2l_views[1]=(struct b2l_ufs_view){.ready=1,.writable=1};
 dev_t dev=0;assert(!b2l_ufs_root_device(&dev)&&dev==makedev(42,1));
 b2l_views[1].writable=0;assert(b2l_ufs_root_device(&dev)==ENXIO);assert(b2l_ufs_root_device(NULL)==EINVAL);
 /* Invalid geometry and wrong HFS version do not grant any writes. */
 be32(image+16*bs+1024+44,UINT32_MAX);b2l_probe_selected();assert(!b2l_root_index&&!b2l_reader.writable_size);
 hfs_header(16,4);image[16*bs+1024+3]=5;b2l_probe_selected();assert(!b2l_root_index);
 /* A uniquely named super is allowed only as the absence-of-SYSTEM fallback. */
 fixture(4096);assert(!b2l_gpt_read(&b2l_reader,&b2l_partitions));strcpy(b2l_partitions.partitions[0].name,"VENDOR");hfs_header(32,5);
 b2l_probe_selected();assert(b2l_root_index==2&&b2l_reader.writable_base==32*bs);
 strcpy(b2l_partitions.partitions[0].name,"super");before=read_calls;b2l_probe_selected();
 assert(!b2l_root_index&&!b2l_reader.writable_size&&read_calls==before);
}
static void userdata_selector_tests(void){
 fixture(4096);assert(!b2l_gpt_read(&b2l_reader,&b2l_partitions));
 strcpy(b2l_partitions.partitions[1].name,"UsErDaTa");hfs_header(16,4);hfs_header(32,5);
 /* Without an explicit USERDATA alias, the existing SYSTEM choice remains. */
 b2l_probe_selected();assert(b2l_root_index==1&&b2l_reader.writable_base==16*bs);
 boot_rd="b2l-system";b2l_probe_selected();assert(b2l_root_index==1);
 /* Both volumes are valid HFS. Only the explicitly selected USERDATA is writable. */
 boot_rd="b2l-userdata";b2l_probe_selected();assert(b2l_root_index==2&&b2l_reader.writable_base==32*bs&&b2l_reader.writable_size==16*bs);
 assert(strstr(last_log,"USERDATA read-write authorized"));
 memset(b2l_views,0,sizeof(b2l_views));assert(!b2l_publish(0,0,sizeof(image)));
 assert(!b2l_publish(1,16*bs,8*bs)&&!b2l_publish(2,32*bs,16*bs));
 assert(!b2l_views[0].writable&&!b2l_views[1].writable&&b2l_views[2].writable);
 assert(published_mode[0][0]==0400&&published_mode[1][0]==0400&&published_mode[0][1]==0400&&published_mode[1][1]==0400&&published_mode[0][2]==0600&&published_mode[1][2]==0600);
 dev_t root=0;assert(!b2l_ufs_root_device(&root)&&root==makedev(42,2));
 assert(b2l_open(0,FWRITE,0,NULL)==EROFS&&b2l_open(1,FWRITE,0,NULL)==EROFS&&!b2l_open(2,FWRITE,0,NULL));
 unsigned char data[512];memset(data,0x73,sizeof(data));unsigned before=write_calls,reads=read_calls;
 struct buf b={.dev=0,.count=512,.blkno=32*bs/512,.data=data};b2l_strategy(&b);assert(b.error==EROFS&&write_calls==before&&read_calls==reads);
 b=(struct buf){.dev=1,.count=512,.blkno=0,.data=data};b2l_strategy(&b);assert(b.error==EROFS&&write_calls==before&&read_calls==reads);
 b=(struct buf){.dev=2,.count=512,.blkno=1,.data=data};b2l_strategy(&b);assert(!b.error&&!b.resid&&!memcmp(image+32*bs+512,data,512));
 before=write_calls;reads=read_calls;b=(struct buf){.dev=2,.count=512,.blkno=16*bs/512,.data=data};b2l_strategy(&b);assert(b.error==EINVAL&&b.resid==512&&write_calls==before&&read_calls==reads);
 size_t done=99;assert(b2l_ufs_write_view(&b2l_reader,16*bs,8*bs,0,sizeof(data),data,&done)==EROFS&&done==0&&write_calls==before&&read_calls==reads);
 /* USERDATA absence or ambiguity never falls back to the valid SYSTEM volume. */
 strcpy(b2l_partitions.partitions[1].name,"VENDOR");before=read_calls;b2l_probe_selected();assert(!b2l_root_index&&!b2l_reader.writable_size&&read_calls==before);
 strcpy(b2l_partitions.partitions[1].name,"userdata");strcpy(b2l_partitions.partitions[0].name,"USERDATA");before=read_calls;b2l_probe_selected();assert(!b2l_root_index&&!b2l_reader.writable_size&&read_calls==before);
 strcpy(b2l_partitions.partitions[0].name,"SYSTEM");image[32*bs+1024]='x';b2l_probe_selected();assert(!b2l_root_index&&!b2l_reader.writable_size);
 hfs_header(32,5);be32(image+32*bs+1024+44,UINT32_MAX);b2l_probe_selected();assert(!b2l_root_index&&!b2l_reader.writable_size);
}
static void auxiliary_view_test(void){
 fixture(4096);b2l_root_index=2;b2l_aux_cache_index=1;b2l_aux_cache_size=4096;
 assert(!b2l_publish(1,16*bs,8*bs));assert(b2l_views[1].size==4096&&!b2l_views[1].writable);
 unsigned before=write_calls;unsigned char data[512]={0};struct buf b={.dev=1,.count=512,.data=data};
 b2l_strategy(&b);assert(b.error==EROFS&&before==write_calls);b2l_aux_cache_index=0;b2l_aux_cache_size=0;
}
/* A 70 GiB LUN of which only five 16 KiB windows exist: the partition starts at
 * 1 GiB; the rest reads as zeroes and must never be written. */
#define GIB (1ULL<<30)
static unsigned char window[5][16384];
static const uint64_t window_at[5]={1*GIB,33*GIB-16384,33*GIB,34*GIB,66*GIB};
static unsigned char*big_page(uint64_t at){
 for(unsigned i=0;i<5;i++)if(at>=window_at[i]&&at<window_at[i]+sizeof(window[i]))return window[i]+(at-window_at[i]);
 return NULL;
}
static int big_read(uint64_t lba,uint32_t count,void*out){
 read_calls++;if(fault_call&&read_calls==fault_call)return EIO;
 for(uint32_t i=0;i<count;i++){unsigned char*p=big_page((lba+i)*4096);if(p)memcpy((char*)out+i*4096,p,4096);else memset((char*)out+i*4096,0,4096);}
 return 0;
}
static int big_write(uint64_t lba,uint32_t count,const void*in){
 write_calls++;for(uint32_t i=0;i<count;i++){unsigned char*p=big_page((lba+i)*4096);assert(p);memcpy(p,(const char*)in+i*4096,4096);}
 return 0;
}
static void big_hfs(unsigned w,uint64_t bytes){
 unsigned char*h=window[w]+1024;memset(h,0,512);h[0]='H';h[1]='X';h[3]=5;be32(h+40,4096);be32(h+44,(uint32_t)(bytes/4096));
}
static void big_fixture(const char*selector,uint64_t part){
 memset(window,0,sizeof(window));read_calls=write_calls=fault_call=0;
 b2l_reader=(struct b2l_ufs_reader){.block_count=70*GIB/4096,.block_size=4096,.read=big_read,.scratch=scratch,.write=big_write};
 memset(&b2l_partitions,0,sizeof(b2l_partitions));b2l_partitions.partition_count=1;
 b2l_partitions.partitions[0].index=31;strcpy(b2l_partitions.partitions[0].name,"userdata");
 b2l_partitions.partitions[0].first_lba=GIB/4096;b2l_partitions.partitions[0].block_count=part/4096;
 big_hfs(0,32*GIB);big_hfs(3,32*GIB);if(selector)memcpy(window[2],selector,strlen(selector));
 memset(b2l_views,0,sizeof(b2l_views));boot_rd="b2l-userdata";b2l_root_index=0;
}
static void big_expect(uint64_t base,uint64_t size){
 b2l_probe_selected();assert(b2l_root_index==31&&b2l_reader.writable_base==base&&b2l_reader.writable_size==size);
 assert(!b2l_publish(31,GIB,b2l_partitions.partitions[0].block_count*4096));
 assert(b2l_views[31].writable&&b2l_views[31].base==base&&b2l_views[31].size==size);
}
static void root_slot_tests(void){
 const uint64_t part=69*GIB;size_t done;unsigned char data[4096];memset(data,0x5a,sizeof(data));
 /* No selector, or a damaged one: the whole partition, as before. */
 big_fixture(NULL,part);big_expect(GIB,part);
 big_fixture("B2L-ROOT-SLOT=2\n",part);big_expect(GIB,part);
 big_fixture("B2L-ROOT-SLOT=1",part);big_expect(GIB,part);
 /* Two roots, the first one: bounded, the selector and the second unreachable. */
 big_fixture("B2L-ROOT-SLOT=0\n",part);big_expect(GIB,32*GIB);
 struct buf b={.dev=31,.count=4096,.blkno=(int64_t)(32*GIB/512),.data=data};b2l_strategy(&b);
 assert(b.error==EINVAL&&!write_calls);
 b=(struct buf){.dev=31,.count=4096,.blkno=(int64_t)((32*GIB-4096)/512),.data=data};b2l_strategy(&b);
 assert(!b.error&&!memcmp(window[1]+sizeof(window[1])-4096,data,4096)&&!memcmp(window[2],"B2L-ROOT-SLOT=0\n",16));
 /* The second one: its own start, nothing of the first writable. */
 big_fixture("B2L-ROOT-SLOT=1\n",part);big_expect(34*GIB,36*GIB);
 assert(strstr(last_log,"USERDATA read-write authorized"));
 b=(struct buf){.dev=31,.count=4096,.blkno=0,.data=data};b2l_strategy(&b);
 assert(!b.error&&!memcmp(window[3],data,4096)&&window[0][0]==0&&!memcmp(window[2],"B2L-ROOT-SLOT=1\n",16));
 unsigned before=write_calls;
 assert(b2l_ufs_write_view(&b2l_reader,GIB,part,0,sizeof(data),data,&done)==EROFS&&write_calls==before);
 b=(struct buf){.dev=31,.count=4096,.blkno=(int64_t)(36*GIB/512),.data=data};b2l_strategy(&b);assert(b.error==EINVAL&&write_calls==before);
 /* Nothing there: the first root boots. */
 big_fixture("B2L-ROOT-SLOT=1\n",part);window[3][1024]=0;big_expect(GIB,32*GIB);
 /* A first volume reaching the selector owns those bytes. */
 big_fixture("B2L-ROOT-SLOT=1\n",part);big_hfs(0,32*GIB+4096);big_expect(GIB,part);
 /* A partition without room, an unreadable selector or header: one root. */
 big_fixture("B2L-ROOT-SLOT=1\n",33*GIB);big_expect(GIB,33*GIB);
 big_fixture("B2L-ROOT-SLOT=1\n",part);fault_call=1;big_expect(GIB,part);
 big_fixture("B2L-ROOT-SLOT=1\n",part);fault_call=3;big_expect(GIB,part);
 /* An explicit SYSTEM root never looks at it. */
 big_fixture("B2L-ROOT-SLOT=1\n",part);strcpy(b2l_partitions.partitions[0].name,"system");boot_rd=NULL;big_expect(GIB,part);
}
static void describe_at(unsigned char*d,const char*what,char slot,unsigned pieces,const uint64_t at[][2]){
 uint64_t sum=0;memset(d,0,4096);
 memcpy(d,what,16);d[14]=(unsigned char)slot;w32(d+16,1);w32(d+20,pieces);
 for(unsigned i=0;i<pieces&&i<4;i++){w64(d+32+16*i,at[i][0]);w64(d+40+16*i,at[i][1]);sum+=at[i][1];}
 w64(d+24,sum);w32(d+4092,crc(d,4092));
}
static void describe(char slot,unsigned pieces,const uint64_t at[][2]){describe_at(window[2]+4096,"B2L-DATA-APFS=1\n",slot,pieces,at);}
static void describe_system(char slot,unsigned pieces,const uint64_t at[][2]){describe_at(window[2]+8192,"B2L-ROOT-APFS=1\n",slot,pieces,at);}
/* A root 1 of 32 GiB: 65 to 69 GiB of the partition are nobody's, and the first 32 when there is no root 0. */
static void data_refused(const char*why){
 const uint64_t part=69*GIB;uint64_t bytes=1;
 big_expect(34*GIB,36*GIB);assert(!b2l_data.pieces&&!b2l_ufs_data_disk(&bytes)&&!bytes);
 unsigned char*d=window[2]+4096;struct b2l_data_volume v;
 const char*said=b2l_data_volume_read(d,window[0]+1024,window[3]+1024,1,part,&v);
 assert(said&&!strcmp(said,why));
}
static void data_volume_tests(void){
 const uint64_t part=69*GIB,both[2][2]={{0,32*GIB},{65*GIB,4*GIB}},end[1][2]={{65*GIB,4*GIB}};
 static unsigned char data[16384],back[16384];uint64_t bytes=0;size_t done;
 for(unsigned i=0;i<sizeof(data);i++)data[i]=(unsigned char)(i*7+i/251);
 /* Beside the first root: only what neither has; the root's view ends with its volume. */
 big_fixture("B2L-ROOT-SLOT=1\n",part);describe('1',1,end);big_expect(34*GIB,32*GIB);
 assert(b2l_data.pieces==1&&b2l_data.bytes==4*GIB&&!b2l_publish(B2L_DATA_VIEW,0,b2l_data.bytes));
 assert(b2l_ufs_data_disk(&bytes)&&bytes==4*GIB&&published_mode[0][B2L_DATA_VIEW]==0600&&published_mode[1][B2L_DATA_VIEW]==0600);
 /* In its place, and across the two pieces. */
 big_fixture("B2L-ROOT-SLOT=1\n",part);memset(window[0],0,sizeof(window[0]));describe('1',2,both);big_expect(34*GIB,32*GIB);
 assert(b2l_data.pieces==2&&!b2l_publish(B2L_DATA_VIEW,0,b2l_data.bytes)&&b2l_ufs_data_disk(&bytes)&&bytes==36*GIB);
 const dev_t disk=makedev(42,B2L_DATA_VIEW);uint32_t sector=0;uint64_t count=0;
 assert(!b2l_ioctl_common(disk,DKIOCGETBLOCKSIZE,(void*)&sector,0)&&sector==4096);
 assert(!b2l_ioctl_common(disk,DKIOCGETBLOCKCOUNT,(void*)&count,0)&&count==36*GIB/4096);
 assert(!b2l_ioctl_common(disk,DKIOCSYNCHRONIZE,NULL,0)&&sync_calls);
 assert(!b2l_open(disk,FWRITE,0,NULL));
 struct buf b={.dev=disk,.count=16384,.blkno=(int64_t)((32*GIB-8192)/4096),.data=data};b2l_strategy(&b);
 assert(!b.error&&!b.resid&&!memcmp(window[1]+8192,data,8192)&&!memcmp(window[4],data+8192,8192)&&!window[4][8192]);
 b=(struct buf){.dev=disk,.count=16384,.blkno=(int64_t)((32*GIB-8192)/4096),.data=back,.flags=B_READ};b2l_strategy(&b);
 assert(!b.error&&!b.resid&&!memcmp(back,data,16384));
 b=(struct buf){.dev=disk,.count=4096,.blkno=0,.data=data};b2l_strategy(&b);assert(!b.error&&!memcmp(window[0],data,4096));
 /* The bytes of a character write, inside a block and over the seam. */
 memset(back,0x3c,sizeof(back));struct uio u=make_uio((int64_t)(32*GIB-100),300,back);
 assert(!b2l_write(disk,&u,0)&&!u.resid&&window[1][16383]==0x3c&&window[1][16284]==0x3c&&window[1][16283]!=0x3c&&window[4][199]==0x3c&&window[4][200]!=0x3c);
 /* Never past the end, nor a byte of the gap, of the root or of the description. */
 unsigned before=write_calls;
 b=(struct buf){.dev=disk,.count=8192,.blkno=(int64_t)((36*GIB-4096)/4096),.data=data};b2l_strategy(&b);assert(b.error==EINVAL&&b.resid==8192);
 b=(struct buf){.dev=disk,.count=4096,.blkno=(int64_t)(36*GIB/4096),.data=data};b2l_strategy(&b);assert(b.error==EINVAL);
 u=make_uio((int64_t)(36*GIB-4096),8192,data);assert(b2l_write(disk,&u,0)==EINVAL&&u.resid==8192);
 b=(struct buf){.dev=31,.count=4096,.blkno=(int64_t)(32*GIB/512),.data=data};b2l_strategy(&b);assert(b.error==EINVAL&&write_calls==before);
 b=(struct buf){.dev=31,.count=4096,.blkno=0,.data=data};b2l_strategy(&b);assert(!b.error&&!memcmp(window[3],data,4096));
 assert(!memcmp(window[2],"B2L-ROOT-SLOT=1\n",16)&&!memcmp(window[2]+4096,"B2L-DATA-APFS=1\n",16));
 /* A device error in the second piece: what was done is told. */
 fault_write_call=0;memset(back,1,sizeof(back));read_calls=0;fault_call=2;
 assert(b2l_view_io(&b2l_views[B2L_DATA_VIEW],32*GIB-8192,16384,0,back,&done)==EIO&&done==8192);fault_call=0;
 /* Round 176: the second root made small, and what it was a third piece (grow-volume.py): beside the four MiB, never in them. */
 const uint64_t three[3][2]={{0,32*GIB},{65*GIB,4*GIB},{33*GIB+(16<<20),32*GIB-(16<<20)}},in_it[3][2]={{0,32*GIB},{65*GIB,4*GIB},{33*GIB+(4<<20)-4096,GIB}};
 big_fixture("B2L-ROOT-SLOT=1\n",part);memset(window[0],0,sizeof(window[0]));big_hfs(3,4<<20);describe('1',3,three);big_expect(34*GIB,4<<20);
 assert(b2l_data.pieces==3&&b2l_data.bytes==68*GIB-(16<<20)&&!b2l_publish(B2L_DATA_VIEW,0,b2l_data.bytes)&&b2l_ufs_data_disk(&bytes)&&bytes==68*GIB-(16<<20));
 describe('1',2,both);big_expect(34*GIB,4<<20);assert(b2l_data.pieces==2);               /* (a power cut before the description: as before) */
 { struct b2l_data_volume v;describe('1',3,in_it);
 const char*said=b2l_data_volume_read(window[2]+4096,window[0]+1024,window[3]+1024,1,part,&v);assert(said&&!strcmp(said,"a piece reaches a root that is there")); }
 big_fixture("B2L-ROOT-SLOT=1\n",part);memset(window[0],0,sizeof(window[0]));describe('1',3,three);data_refused("a piece reaches a root that is there");
 big_fixture("B2L-ROOT-SLOT=1\n",part);memset(window[0],0,sizeof(window[0]));describe('1',2,both);big_expect(34*GIB,32*GIB);
 /* The first root: nothing described for it. */
 window[2][14]='0';big_hfs(0,32*GIB);big_expect(GIB,32*GIB);assert(!b2l_data.pieces);
 /* What is refused, and that the root is then as before. */
 big_fixture("B2L-ROOT-SLOT=1\n",part);data_refused("");
 describe('1',2,both);data_refused("a piece reaches a root that is there");
 describe('0',1,end);data_refused("it belongs to the other root");
 describe('x',1,end);data_refused("");
 describe('1',1,end);window[2][4096+200]^=1;data_refused("its description is damaged");
 describe('1',1,end);w32(window[2]+4096+16,2);w32(window[2]+4096+4092,crc(window[2]+4096,4092));data_refused("its description is of another version");
 describe('1',1,end);w64(window[2]+4096+24,5*GIB);w32(window[2]+4096+4092,crc(window[2]+4096,4092));data_refused("the pieces do not make its size");
 describe('1',0,end);data_refused("no pieces, or too many");
 describe('1',5,(const uint64_t[4][2]){{65*GIB,GIB},{66*GIB,GIB},{67*GIB,GIB},{68*GIB,GIB}});data_refused("no pieces, or too many");
 describe('1',1,(const uint64_t[1][2]){{65*GIB,4*GIB+4096}});data_refused("a piece ends after the partition");
 describe('1',1,(const uint64_t[1][2]){{UINT64_MAX-4095,8192}});data_refused("a piece ends after the partition");
 describe('1',1,(const uint64_t[1][2]){{65*GIB+512,GIB}});data_refused("a piece is not of whole blocks");
 describe('1',1,(const uint64_t[1][2]){{65*GIB,0}});data_refused("a piece is not of whole blocks");
 describe('1',1,(const uint64_t[1][2]){{65*GIB-4096,GIB}});data_refused("a piece reaches a root that is there");
 describe('1',2,(const uint64_t[2][2]){{65*GIB,GIB},{66*GIB-4096,GIB}});data_refused("two pieces overlap");
 memset(window[0],0,sizeof(window[0]));
 describe('1',1,(const uint64_t[1][2]){{0,32*GIB+4096}});data_refused("a piece reaches the gap between the roots");
 describe('1',1,(const uint64_t[1][2]){{33*GIB-4096,4096}});data_refused("a piece reaches the gap between the roots");
}
/* Round 152: the system on APFS, inside the data volume. */
#define SYSTEM_ON(where) do{big_fixture("B2L-ROOT-SLOT=1\n",part);memset(window[0],0,sizeof(window[0]));memset(window[4],0,sizeof(window[4]));\
 describe('1',2,both);describe_system('1',1,where);memcpy(window[4]+4096+32,"NXSB",4);b2l_system_no=0;boot_apfs=1;}while(0)
static void system_refused(const char*why){
 dev_t root=0;uint64_t a,b;
 big_expect(34*GIB,32*GIB);assert(!b2l_system.pieces&&!b2l_ufs_system_in_data(0,&a,&b));
 assert(!b2l_ufs_root_device(&root)&&root==makedev(42,31)&&!b2l_ufs_is_system(root));
 struct b2l_data_volume v;const char*said=b2l_system_volume_read(window[2]+8192,window[0]+1024,window[3]+1024,1,69*GIB,&b2l_data,&v);
 assert(why?said&&!strcmp(said,why):!said);
}
static void system_volume_tests(void){
 const uint64_t part=69*GIB,both[2][2]={{0,32*GIB},{65*GIB,4*GIB}},place[1][2]={{65*GIB+4096,8192}};
 static unsigned char data[8192],back[8192];uint64_t at=0,bytes=0;dev_t root=0;char name[32];
 for(unsigned i=0;i<sizeof(data);i++)data[i]=(unsigned char)(i*5+i/253);
 SYSTEM_ON(place);b2l_probe_selected();
 assert(b2l_root_index==31&&b2l_system.pieces==1&&b2l_system.bytes==8192&&b2l_data.pieces==2);
 /* The HFS root, still there, is read and no more; the root is the other one. */
 assert(!b2l_publish(31,GIB,part)&&!b2l_views[31].writable&&b2l_views[31].base==34*GIB&&published_mode[0][31]==0400);
 assert(b2l_ufs_root_device(&root)==ENXIO);              /* (none until its node is there) */
 assert(!b2l_publish(B2L_DATA_VIEW,0,b2l_data.bytes)&&!b2l_publish(B2L_SYSTEM_VIEW,0,b2l_system.bytes));
 assert(b2l_views[B2L_SYSTEM_VIEW].writable&&published_mode[0][B2L_SYSTEM_VIEW]==0600);
 const dev_t disk=makedev(42,B2L_SYSTEM_VIEW);uint32_t sector=0;
 assert(!b2l_ufs_root_device(&root)&&root==disk&&b2l_ufs_is_system(disk)&&!b2l_ufs_is_system(makedev(42,B2L_DATA_VIEW))&&!b2l_ufs_is_system(makedev(42,31)));
 b2l_ufs_root_name(root,name,sizeof(name));assert(!strcmp(name,"disk1s1"));
 assert(!b2l_ioctl_common(disk,DKIOCGETBLOCKSIZE,(void*)&sector,0)&&sector==4096);
 assert(b2l_ufs_system_in_data(0,&at,&bytes)&&at==32*GIB+4096&&bytes==8192&&!b2l_ufs_system_in_data(1,&at,&bytes));
 /* Written in its place, and not a byte beside it. */
 memset(window[4],0x11,4096);memset(window[4]+12288,0x22,4096);
 struct buf b={.dev=disk,.count=8192,.blkno=0,.data=data};b2l_strategy(&b);
 assert(!b.error&&!b.resid&&!memcmp(window[4]+4096,data,8192)&&window[4][4095]==0x11&&window[4][12288]==0x22);
 b=(struct buf){.dev=disk,.count=8192,.blkno=0,.data=back,.flags=B_READ};b2l_strategy(&b);assert(!b.error&&!memcmp(back,data,8192));
 unsigned before=write_calls;
 b=(struct buf){.dev=disk,.count=8192,.blkno=1,.data=data};b2l_strategy(&b);assert(b.error==EINVAL&&write_calls==before);
 struct uio u=make_uio(4096,8192,data);assert(b2l_write(disk,&u,0)==EINVAL&&u.resid==8192);
 b=(struct buf){.dev=31,.count=4096,.blkno=0,.data=data};b2l_strategy(&b);assert(b.error==EROFS&&write_calls==before);
 assert(b2l_open(31,FWRITE,0,NULL)==EROFS&&!b2l_open(disk,FWRITE,0,NULL));
 /* The data volume's disk is as before (its file system keeps off those blocks). */
 b=(struct buf){.dev=makedev(42,B2L_DATA_VIEW),.count=4096,.blkno=(int64_t)(32*GIB/4096),.data=data};b2l_strategy(&b);assert(!b.error&&!memcmp(window[4],data,4096));
 /* Its volume does not mount: the HFS root is the one, and written again. */
 b2l_ufs_system_refused(EIO);
 assert(!b2l_ufs_root_device(&root)&&root==makedev(42,31)&&b2l_views[31].writable&&!b2l_ufs_is_system(disk)&&!b2l_ufs_system_in_data(0,&at,&bytes));
 b2l_ufs_root_name(root,name,sizeof(name));assert(!strcmp(name,"b2lufs0p31"));
 before=write_calls;b=(struct buf){.dev=disk,.count=4096,.blkno=0,.data=data};b2l_strategy(&b);assert(b.error==EROFS&&write_calls==before);
 b=(struct buf){.dev=31,.count=4096,.blkno=0,.data=data};b2l_strategy(&b);assert(!b.error&&!memcmp(window[3],data,4096));
 /* What is refused; the HFS root then starts, written as ever. */
 SYSTEM_ON(place);boot_apfs=0;system_refused(NULL);boot_apfs=1;
 SYSTEM_ON(place);window[4][4096+32]='x';system_refused(NULL);
 SYSTEM_ON(place);memset(window[2]+8192,0,4096);system_refused("");
 SYSTEM_ON(place);window[2][8192+99]^=1;system_refused("its description is damaged");
 SYSTEM_ON(place);memcpy(window[2]+8192,"B2L-DATA-APFS=1\n",16);w32(window[2]+8192+4092,crc(window[2]+8192,4092));system_refused("");
 SYSTEM_ON(place);describe_system('0',1,place);system_refused("it belongs to the other root");
 SYSTEM_ON(((const uint64_t[1][2]){{65*GIB-4096,8192}}));system_refused("a piece reaches a root that is there");
 SYSTEM_ON(((const uint64_t[1][2]){{33*GIB-4096,4096}}));system_refused("a piece reaches the gap between the roots");
 SYSTEM_ON(place);describe('1',1,(const uint64_t[1][2]){{65*GIB+8192,GIB}});system_refused("a piece is not inside the data volume's");
 SYSTEM_ON(place);describe('1',1,(const uint64_t[1][2]){{65*GIB,8192}});system_refused("a piece is not inside the data volume's");
 /* With no data volume described it may be anywhere one could be; nobody keeps its place then. */
 SYSTEM_ON(place);memset(window[2]+4096,0,4096);b2l_probe_selected();
 assert(b2l_system.pieces==1&&!b2l_data.pieces&&!b2l_publish(B2L_SYSTEM_VIEW,0,b2l_system.bytes)&&!b2l_ufs_system_in_data(0,&at,&bytes));
 /* Unreadable: as if there were none. */
 SYSTEM_ON(place);fault_call=5;system_refused(NULL);
 memset(&b2l_system,0,sizeof(b2l_system));
}
int main(void){root_slot_tests();data_volume_tests();system_volume_tests();auxiliary_view_test();gpt_tests();read_tests();write_view_tests();strategy_tests();write_adapter_tests();side_by_side_tests();signature_tests();userdata_selector_tests();puts("UFS GPT/SYSTEM/USERDATA selection, root slots, the data volume of pieces, the system volume inside it, write boundaries, RMW, strategy, later requests and flush tests passed");return 0;}
'''
    with tempfile.TemporaryDirectory(prefix="b2l-ufs-test-") as td:
        path = Path(td)
        cfile = path / "test.c"
        cfile.write_text(pre + bodies + post)
        binary = path / "test"
        compiler = shlex.split(os.environ.get("CC", "clang"))
        subprocess.run(compiler + ["-std=c11", "-D_DARWIN_C_SOURCE", "-DB2L_UFS_HOST_TEST",
                       # the tests' own ceiling, to see it work on a small disk
                       "-DB2L_UFS_MAX_IO_BYTES=65536U",
                       "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-g", "-O1",
                       "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
                       "-I" + str(dev_root), str(cfile),
                       str(dev_root / "b2l_ufs_core.c"), "-o", str(binary)], check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    main()

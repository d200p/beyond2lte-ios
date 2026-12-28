/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef B2L_LOG_CORE_H
#define B2L_LOG_CORE_H
#include <stddef.h>
#include <stdint.h>
#ifndef B2L_LOG_TEXT_CAPACITY
#define B2L_LOG_TEXT_CAPACITY (1024u*1024u)
#endif
#define B2L_LOG_PAGE_BYTES 4096u
#define B2L_LOG_REGION_BYTES (16u*1024u*1024u)
#define B2L_LOG_DATA_OFFSET (2u*B2L_LOG_PAGE_BYTES)
#define B2L_LOG_RECORD_COUNT ((B2L_LOG_REGION_BYTES-B2L_LOG_DATA_OFFSET)/B2L_LOG_PAGE_BYTES)
#define B2L_LOG_RECORD_SPAN 3584u
#define B2L_LOG_BITMAP_BYTES 448u
#define B2L_LOG_SEQUENCE_LIMIT UINT64_C(0x00ffffffffffffff)
/* 1 MiB of retained text occupies 8 MiB of atomic sequence-tagged storage (round 171; it was four times as much, for ever). It is emptied
 * every 1, 5 or 20 seconds: only what is said before the disk is there has to find room, and that is a tenth of it. */
struct b2l_log_ring {
    uint64_t next;
    uint64_t dropped;
    uint64_t slots[B2L_LOG_TEXT_CAPACITY];
};
struct b2l_log_sink {
    int (*read)(void*,uint64_t,void*,size_t);
    int (*write)(void*,uint64_t,const void*,size_t);
    int (*sync)(void*);
    void *context;
    uint64_t region_bytes;
};
struct b2l_log_writer {
    struct b2l_log_sink sink;
    uint64_t epoch,cursor,record_index,overwritten;
    uint8_t page[B2L_LOG_PAGE_BYTES];
    uint8_t active;
};
enum {B2L_LOG_BAD_ARGUMENT=-1,B2L_LOG_INVALID_HEADER=-2,B2L_LOG_EXHAUSTED=-3};
void b2l_log_ring_append(struct b2l_log_ring*,uint8_t);
void b2l_log_ring_append_bytes(struct b2l_log_ring*,const void*,size_t);
/* Pure bounded publication operation exposed to test delayed writer ordering. */
int b2l_log_ring_publish(struct b2l_log_ring*,uint64_t zero_based_sequence,uint8_t);
uint64_t b2l_log_ring_end(const struct b2l_log_ring*);
uint64_t b2l_log_ring_drops(const struct b2l_log_ring*);
int b2l_log_ring_read(const struct b2l_log_ring*,uint64_t,uint8_t*);
uint32_t b2l_log_page_crc(const uint8_t page[B2L_LOG_PAGE_BYTES]);
void b2l_log_make_header(uint8_t page[B2L_LOG_PAGE_BYTES],uint64_t epoch);
int b2l_log_parse_header(const uint8_t page[B2L_LOG_PAGE_BYTES],uint64_t*epoch);
int b2l_log_writer_open(struct b2l_log_writer*,const struct b2l_log_sink*);
/*
 * Round 144: a start goes on after the last record of the start before, instead of at the first one, so the region keeps
 * the last few starts (boot 148's console, the one of a car test, was lost under boot 149's). The records are looked
 * through once, by the worker, buffer_bytes at a time (whole pages); until then the writer begins at record 0. The
 * layout on disk is the same: every record already names its epoch and its index.
 */
int b2l_log_writer_resume(struct b2l_log_writer*,void*buffer,size_t buffer_bytes);
/* Single worker only. Cursor/index commit only after the entire batch syncs. */
int b2l_log_writer_drain(struct b2l_log_writer*,const struct b2l_log_ring*,unsigned max_records);
#endif

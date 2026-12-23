/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2025-2026 the HakiOS authors
 * From Scion-Project/scion-kernel, userland/src/gnss_chip.h at 87eb1fbed (MIT, LICENSE.MIT.txt here).
 * gnss_chip: the BCM4775/47752's GNSS side through the kernel's /dev/hakios-gnss: the external LNA's pin mux, the
 * receiver's stream, the ESW through the measurement engine's PASSTHROUGH and the baseband's boot ROM (bri, every block
 * checked), RESET, esw_ctrl (retain), IDLE, ON.
 *
 * S10 port, changed: the ESW comes from the kernel's slot (gc_pieces()) and not from files; the device is read with a
 * wait of its own, without polling; gc_ready() asks whether the hub may be asked yet, gc_state_asked() what state the
 * engine is in; no reading or writing of the hub's memory (the MiniMe's AR table stays as this phone's program has it).
 *
 * Records from the kernel: [u8 kind][u8 flags][u16 id][u16 len][len bytes], kinds 'R' (an RPC from the hub), 'A' (a
 * raw RPC sent; flags 1: acknowledged), 'E' (a piece of the ESW). MEIF: [u16 id][u16 len][u16 serial][payload][u16 sum],
 * framed A5 93 ... A5 68 (A5 doubled) in RPC 0x1E to the chip and 0x1F back.
 *
 * Not thread-safe: one thread owns the device. Nothing here prints; what it has to say goes to the log callback, and
 * the hub's text goes to the text callback as it is: it can hold positions, so a caller never logs it.
 */
#ifndef GNSS_CHIP_H
#define GNSS_CHIP_H
#include <stddef.h>
#include <stdint.h>

struct gc_events {
	void (*text)(const char *line, void *ctx);                      /* a hub log line (RPC 0x19), unmasked */
	void (*log)(const char *line, void *ctx);                       /* what the library has to say */
	void *ctx;
};

/* MEIF states (STATE_REPORT, CONTROL) */
enum { GC_RESET = 0, GC_SETUP = 1, GC_OFF = 2, GC_IDLE = 4, GC_ON = 5, GC_ERROR = 9, GC_PASSTHROUGH = 10, GC_WHICH = 11 };

int gc_open(const struct gc_events *ev);        /* 0, or -1 (errno) */
void gc_close(void);
int gc_poll(double seconds);                    /* take and hand on records for up to `seconds`; -1 when the device failed */
int gc_ready(void);                             /* 1: the hub takes calls, 0: not yet, -1: the device failed */
int gc_rpc(unsigned id, const uint8_t *data, size_t n);         /* a reliable RPC; 0 when acknowledged */
int gc_pvt(const char *text);                   /* RPC 0x401 GnssPvtDebugRequest, built right ([u16 n][text NUL][u8 0]) */
int gc_log_facility(unsigned facility);         /* RPC 0x2B: one hub log facility on (few, 2 s apart) */
int gc_meif(unsigned id, const uint8_t *payload, unsigned n);   /* one MEIF message; 0 when every RPC was acknowledged */
int gc_wait_state(unsigned state, double seconds);              /* 0 when a STATE_REPORT to `state` came */
int gc_pieces(void);                            /* the ESW's pieces taken from the kernel: their count, 0 none, -1 failed */
int gc_esw_load(void);                          /* RESET, PASSTHROUGH, bri, checked blocks, GetOutOfLegacy */
int gc_engine_on(void);                         /* RESET, esw_ctrl (retain), CONFIG_SET (no EXT_OSC), EXT_LNA, IDLE, ON */
int gc_engine_rest(void);                       /* S10 port: back to IDLE; 0 when the engine says so */
int gc_state_asked(void);                       /* the engine's state, asked for without changing it; -1: no answer */
void gc_say(const char *line);                  /* a line for the kernel's log (never a position) */

#endif

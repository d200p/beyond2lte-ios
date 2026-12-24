#!/usr/bin/env python3
"""Round 128: what passes between iOS and the Bluetooth chip, counted.

Boot 128's log could not say whether iOS ever scanned or the chip ever heard
a device. b2l_bt_traffic.h counts the packets the H4 worker of
B2LBluetooth.cpp sees; it is compiled here and fed packets as the worker
gives them (the first 8 bytes, the H4 type first). And the worker's text:
both directions are counted, the sums are said, and a refusal says the
subcode the chip gives back and iOS's first parameter (0xfce9, Apple's LE
Meta command, was refused 73 times and nothing said which of its commands).
"""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
CORE = ROOT / "xnu-overlay/iokit/Kernel/arm"
driver = (CORE / "B2LBluetooth.cpp").read_text(encoding="utf-8")
assert "b2l_bt_traffic_in(&traffic, rx.cap);" in driver and "b2l_bt_traffic_out(&traffic, tx.cap);" in driver
assert "b2l_bt_traffic_moved(&traffic, &said) && sums < 120" in driver and "said = traffic;" in driver
assert "c[1] == 0x0e && c[2] >= 5 ? c[7] : 0xfff, op == vsc_op ? vsc_p0 : 0xfff" in driver
# the answers this tree gives in the chip's place are as they were: 0xfce9 stays refused, as ios-b1lte left it
assert "st == 0x01 && (op >> 10) == 0x3f && got - start == 7" in driver
# Round 135 (boot 138): the registry entry "bluetooth" is there from start(), before the chip's thread, with an address
# of six zeros (bluetoothd ends on that, as it did on finding no entry); MobileBluetooth's attach, which refuses at once
# when no service has that name, is then taken and tried again by itself. The chip's address comes when it is up, on
# the same entry, never a second one.
start = driver[driver.index("B2LBluetooth::start(IOService *provider)"):driver.index("B2LBluetooth::auditPins")]
assert "static const uint8_t none[6] = { 0 };" in start and "publishEntry(none, false)" in start
assert start.index("publishEntry(none, false)") < start.index("kernel_thread_start(&B2LBluetooth::btThread")
assert start.index('b2l_diag_record("B2L BLUETOOTH: off (b2l_bt=0)') < start.index("publishEntry(none, false)")
assert 'PE_parse_boot_argn("b2l_bt_early", &early, sizeof(early));' in start
publish = driver[driver.index("B2LBluetooth::publishEntry(const uint8_t address[6], bool ready)"):
                 driver.index("B2LBluetooth::h4Serve(void)\n{")]
assert publish.index("if (btEntry) {") < publish.index("new IOService")
assert publish.count('setName("bluetooth")') == 1 and publish.count("registerService()") == 1
assert publish.count('setProperty("local-mac-address", d)') == 2 and "btEntry = entry;" in publish
serve = driver[driver.index("B2LBluetooth::h4Serve(void)\n{"):driver.index("B2LBluetooth::hciTest(uint32_t rate, bool faster)")]
assert "const bool published = !e && publishEntry(bt_addr, true);" in serve and "new IOService" not in serve
assert driver.count("new IOService") == 1 and driver.count('setName("bluetooth")') == 1

TEST = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "b2l_bt_traffic.h"
#define OUT(...) do { const uint8_t p[8] = { __VA_ARGS__ }; b2l_bt_traffic_out(&t, p); } while (0)
#define IN(...) do { const uint8_t p[8] = { __VA_ARGS__ }; b2l_bt_traffic_in(&t, p); } while (0)
int main(void) {
 struct b2l_bt_traffic t, before;
 memset(&t, 0, sizeof(t)); before = t;
 assert(!b2l_bt_traffic_moved(&t, &before));
 OUT(1, 0x03, 0x0c, 0);                         /* Reset */
 OUT(1, 0xe9, 0xfc, 3, 0x17, 1, 2);             /* LE Meta */
 assert(t.commands == 2 && t.vendor == 1 && b2l_bt_traffic_moved(&t, &before));
 OUT(1, 0x0c, 0x20, 2, 1, 0);                   /* LE scan on, off, on (extended) */
 assert(t.scanning == 1 && t.scans == 1);
 OUT(1, 0x0c, 0x20, 2, 0, 0);
 assert(t.scanning == 0 && t.scans == 1);
 OUT(1, 0x42, 0x20, 6, 1, 0, 0, 0);
 assert(t.scanning == 1 && t.scans == 2);
 OUT(1, 0x42, 0x20, 0, 1);                      /* no parameter: the byte after is not one */
 assert(t.scanning == 0 && t.scans == 2);
 OUT(1, 0x39, 0x20, 6, 1, 1);
 OUT(1, 0x0a, 0x20, 1, 0);
 assert(t.advertises == 1 && t.advertising == 0);
 OUT(1, 0x01, 0x04, 5, 0x33, 0x8b, 0x9e, 8);    /* inquiry */
 OUT(1, 0x0d, 0x20, 25, 0x60);
 OUT(1, 0x43, 0x20, 26, 0);
 OUT(1, 0x05, 0x04, 13, 0);
 assert(t.inquiries == 1 && t.connects == 3 && t.commands == 12 && t.vendor == 1);
 OUT(2, 0x40, 0x20, 7, 0);                      /* data */
 OUT(3, 0, 0, 0);                               /* SCO: not counted */
 assert(t.data_out == 1 && t.commands == 12);
 before = t;
 IN(4, 0x0e, 4, 1, 0x03, 0x0c, 0);              /* command complete */
 IN(4, 0x3e, 20, 0x02, 1);                      /* advertising report */
 IN(4, 0x3e, 30, 0x0d, 1);
 IN(4, 0x3e, 18, 0x0b, 1);
 IN(4, 0x3e, 19, 0x01, 0, 0x40, 0);             /* LE connection */
 IN(4, 0x3e, 31, 0x0a, 0x3e);                   /* ... one that failed */
 IN(4, 0x3e, 4, 0x04, 0);                       /* another subevent */
 IN(4, 0x22, 15, 1);                            /* inquiry results */
 IN(4, 0x2f, 255, 1);
 IN(4, 0x02, 15, 1);
 IN(4, 0x03, 11, 0);                            /* connection, one failed, one ended */
 IN(4, 0x03, 11, 4);
 IN(4, 0x05, 4, 0);
 IN(2, 0x40, 0x20, 5, 0);
 IN(9, 0, 0);                                   /* not a packet type */
 assert(t.events == 13 && t.reports == 3 && t.connected == 2 && t.failed == 2 && t.disconnected == 1);
 assert(t.inquiry_results == 3 && t.data_in == 1 && b2l_bt_traffic_moved(&t, &before));
 assert(t.commands == 12 && t.scans == 2);      /* what iOS sent is untouched by what came in */
 puts("PASS");
 return 0;
}
'''
with tempfile.TemporaryDirectory() as tmp:
    src, exe = Path(tmp) / "traffic.c", Path(tmp) / "traffic"
    src.write_text(TEST)
    subprocess.run(["clang", "-std=gnu11", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", "-I", str(CORE),
                    str(src), "-o", str(exe)], check=True)
    run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
    assert run.returncode == 0 and run.stdout.strip() == "PASS", run.stdout + run.stderr[-1500:]
print("test_bt_traffic: ok")

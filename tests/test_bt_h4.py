#!/usr/bin/env python3
"""H4's record in bluetoothd's data and the function it lacks (userspace/b2l_bt_h4.h, userspace/b2l-bluetool.c).

The records are made here; no byte of bluetoothd is in this test.
"""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
TEST = r"""
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "b2l_bt_h4.h"
static char text[256] = "USB\0H4\0H4BC\0H4DS\0";   /* names at 0, 4, 7, 12; "code" after them */
static uint64_t data[96];
#define T(off) ((uint64_t)(uintptr_t)(text + (off)))
#define LO T(0)
#define HI T(sizeof(text))
static void record(unsigned at, uint64_t number, unsigned name, unsigned functions, uint64_t down) {
 data[at] = number; data[at + 1] = T(name);
 for (unsigned k = 0; k < 14; k++) data[at + 2 + k] = k < functions ? T(64 + 4 * k) : 0;
 data[at + 12] = down;
}
static void usual(void) {
 memset(data, 0, sizeof(data));
 record(0, 0, 0, 5, 0);            /* USB: nothing at 0x60, and never asked */
 record(16, 3, 7, 11, T(128));     /* H4BC: has one */
 record(32, 1, 4, 8, 0);           /* H4 */
 record(48, 2, 12, 8, 0);          /* H4DS: lacks it too, not ours */
}
int main(void) {
 usual();
 assert(b2l_bt_h4_slot(data, 96, LO, HI) == &data[32 + 12]);
 assert((char *)&data[44] - (char *)&data[32] == 0x60);
 /* given one: nothing left to find, so a second look changes nothing */
 data[44] = T(200);
 assert(b2l_bt_h4_slot(data, 96, LO, HI) == NULL);
 /* signed pointers: the bits above a user address are not part of the address */
 usual();
 for (unsigned k = 33; k < 42; k++) data[k] |= 0x8031000000000000ull;
 assert(b2l_bt_h4_slot(data, 96, LO, HI) == &data[44]);
 /* number 1 with another name, or H4's name with another number */
 usual(); data[33] = T(7);
 assert(b2l_bt_h4_slot(data, 96, LO, HI) == NULL);
 usual(); data[32] = 4;
 assert(b2l_bt_h4_slot(data, 96, LO, HI) == NULL);
 usual(); data[32] = 0x100000001ull;       /* not the number 1 with nothing after it */
 assert(b2l_bt_h4_slot(data, 96, LO, HI) == NULL);
 /* a name that is not in bluetoothd's text is not read at all */
 usual(); data[33] = 8;
 assert(b2l_bt_h4_slot(data, 96, LO, HI) == NULL);
 usual(); data[33] = HI;
 assert(b2l_bt_h4_slot(data, 96, LO, HI) == NULL);
 usual(); data[33] = HI - 2;               /* three bytes would not fit */
 assert(b2l_bt_h4_slot(data, 96, LO, HI) == NULL);
 /* one of the always called functions missing, or not code of bluetoothd's */
 usual(); data[32 + 9] = 0;
 assert(b2l_bt_h4_slot(data, 96, LO, HI) == NULL);
 usual(); data[32 + 2] = (uint64_t)(uintptr_t)data;
 assert(b2l_bt_h4_slot(data, 96, LO, HI) == NULL);
 /* two records of that shape: neither is touched */
 usual(); record(64, 1, 4, 8, 0);
 assert(b2l_bt_h4_slot(data, 96, LO, HI) == NULL);
 /* the record at the very end of the data, and data that ends inside it */
 memset(data, 0, sizeof(data)); record(83, 1, 4, 8, 0);
 assert(b2l_bt_h4_slot(data, 96, LO, HI) == &data[95]);
 assert(b2l_bt_h4_slot(data, 95, LO, HI) == NULL);
 assert(b2l_bt_h4_slot(data, 12, LO, HI) == NULL);
 assert(b2l_bt_h4_slot(data, 0, LO, HI) == NULL);
 puts("bluetooth H4 record tests passed");
 return 0;
}
"""
with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    (tmp / "t.c").write_text(TEST)
    exe = tmp / "t"
    subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "userspace"),
                    str(tmp / "t.c"), "-o", str(exe)], check=True)
    print(subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout.strip())

tool = (ROOT / "userspace/b2l-bluetool.c").read_text(encoding="utf-8")
init = tool[tool.index("static void h4_init(void)"):tool.index("/* B1L-0274")]
assert '#include "b2l_bt_h4.h"' in tool
assert "is_bluetoothd_file(_dyld_get_image_name(i))" in init        # bluetoothd's image by its name, not image 0
assert '"__DATA") && (sg->initprot & 2)' in init                    # only data that can be written
assert "data->filesize / 8" in init
assert init.index("if (!slot)") < init.index("\t*slot = (uint64_t)")  # nothing written without the record
assert "b2l_h4_down & B2L_BT_H4_ADDRESS" in init
start = tool[tool.index("static void plat_init(void)"):tool.index("static bool b2l_MGIsDeviceOneOfType")]
assert start.index('strcmp(getprogname(), "bluetoothd")) return;') < start.index("h4_init();")   # in bluetoothd only
print("test_bt_h4: ok")

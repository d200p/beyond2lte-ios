#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Round 145: two answers of the kernel iOS 27 reads differently from XNU 12377.

1. Patch 0093. NetworkStatistics of iOS 27.2.1 reads the report about a TCP
   connection with one more identifier, "muuid", after "fuuid": 360 bytes
   instead of 344. A plain report was below its least size and dropped, and one
   with the site's name after it was read 16 bytes out of step: symptomsd logged
   28,000 errors in two boots and took every connection for one on an unknown
   interface. The structure is taken from the patch and measured here.
2. Patch 0094. CS_OPS_VALIDATION_CATEGORY of a program of the system answers
   "platform", as CS_OPS_STATUS of the same program does, instead of EINVAL.
"""
import re
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
stats = (ROOT / "patches/0093-b2l-ios27-network-statistics.patch").read_text(encoding="utf-8")
category = (ROOT / "patches/0094-b2l-platform-validation-category.patch").read_text(encoding="utf-8")
prepare = (ROOT / "scripts/prepare-xnu.sh").read_text(encoding="utf-8")

# Both are applied, in their order.
places = [prepare.index(f"patches/{name}") for name in (
    "0092-b2l-cameras.patch", "0093-b2l-ios27-network-statistics.patch", "0094-b2l-platform-validation-category.patch",
    "0095-b2l-copy-window-faults.patch", "0096-b2l-connect-before-address.patch", "0097-b2l-processors-down.patch",
    "0098-b2l-kept-program.patch", "0100-b2l-try-mark.patch", "0101-b2l-sensors-and-reports.patch", "0102-b2l-wait-without-power.patch",
    "0103-b2l-video-encoder.patch",
    "0104-b2l-nfc.patch", "0105-b2l-apfs-root.patch", "0106-b2l-webkit-jit.patch", "0107-b2l-kernel-room.patch",
    "0108-b2l-home-screen.patch", "0109-b2l-clock24.patch",
    "0110-b2l-as-an-iphone.patch", "0111-b2l-whose-memory.patch",
    "0112-b2l-usb-send.patch",
    "0113-b2l-memory-answers.patch", "0114-b2l-after-scion.patch",
    "0116-b2l-ripetuti.patch")]
assert places == sorted(places)

added = [line[1:] for line in stats.splitlines() if line.startswith("+") and not line.startswith("+++")]
assert not [line for line in stats.splitlines() if line.startswith("-") and not line.startswith("---")]
assert "\tuuid_t          muuid;" in added
order = [line[1:].strip() for line in stats.splitlines() if re.match(r"[ +]\tu(uid|id)_t", line)]
assert order == ["uuid_t          euuid;", "uuid_t          vuuid;", "uuid_t          fuuid;", "uuid_t          muuid;",
                 "uid_t           persona_id;", "uid_t           uid;"], order
checks = [line for line in added if line.startswith("static_assert(")]
assert len(checks) >= 15

# The structure as XNU 12377 writes it, with the patch's line in it: the places iOS 27 reads.
SOURCE = r'''
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <assert.h>
typedef unsigned char uuid_t[16];
typedef uint32_t uid_t_;
#define uid_t uid_t_
typedef struct { uint64_t start, bitmap[2]; } activity_bitmap_t;
typedef struct { uint8_t bytes[28]; } address_t;             /* sockaddr_in6, aligned to 4 */
typedef struct { uint64_t rxp, rxb, txp, txb; activity_bitmap_t map; } traffic_stats_t;
typedef struct {
	uint64_t upid, eupid, start_timestamp, timestamp, rx_transfer_size, tx_transfer_size;
	activity_bitmap_t activity_bitmap;
	uint32_t ifindex, state, sndbufsize, sndbufused, rcvbufsize, rcvbufused, txunacked, txwindow, txcwindow,
	    traffic_class, traffic_mgt_flags, pid, epid;
	address_t local, remote;
	char cc_algo[16], pname[64];
	uuid_t uuid, euuid, vuuid, fuuid;
	@MUUID@
	uid_t persona_id, uid;
	uint32_t connstatus, ifnet_properties;
	uint8_t fallback_mode, reserved[3];
} nstat_tcp_descriptor;
int main(void)
{
	printf("%zu %zu %zu %zu\n", sizeof(nstat_tcp_descriptor), offsetof(nstat_tcp_descriptor, persona_id),
	    offsetof(nstat_tcp_descriptor, connstatus), offsetof(nstat_tcp_descriptor, ifnet_properties));
	return 0;
}
'''
with tempfile.TemporaryDirectory() as folder:
    for line, want in (("uuid_t muuid;", "360 340 348 352"), ("", "344 324 332 336")):
        source, program = Path(folder) / "t.c", Path(folder) / ("t%d.exe" % len(line))
        source.write_text(SOURCE.replace("@MUUID@", line))
        subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", str(source), "-o", str(program)], check=True)
        assert subprocess.run([str(program)], check=True, capture_output=True, text=True).stdout.strip() == want
# ... and the kernel's own compiler is told the same places.
for text in ("sizeof(nstat_tcp_descriptor) == 0x168", "offsetof(nstat_tcp_descriptor, muuid) == 0x144",
             "offsetof(nstat_tcp_descriptor, ifnet_properties) == 0x160", "sizeof(nstat_udp_descriptor) == 0x118",
             "sizeof(nstat_connection_descriptor) == 0xc8", "sizeof(nstat_ifnet_descriptor) == 0xf8",
             "sizeof(nstat_msg_src_details_hdr) == 0x1e8"):
    assert f"static_assert({text});" in checks, text

# The category: only where the kernel refused with EINVAL, only for the system's programs.
body = "\n".join(line[1:] for line in category.splitlines() if line[:1] in (" ", "+") and not line.startswith("+++"))
fix = body[body.index("if (error == EINVAL && b2l_amfi_active())"):body.index("#endif")]
assert fix.index("proc_lock(pt)") < fix.index("if (csproc_get_platform_binary(pt))") < fix.index(
    "validation_category = CS_VALIDATION_CATEGORY_PLATFORM;") < fix.index("proc_unlock(pt)")
assert body.index("csproc_get_validation_category(pt") < body.index("#if defined(ARM64_BOARD_CONFIG_B2L)")
assert not [line for line in category.splitlines() if line.startswith("-") and not line.startswith("---")]
print("ios27 answers: ok")

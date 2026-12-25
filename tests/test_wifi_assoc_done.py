#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 133: the event that ends a join, in the form of the system that reads it (b2l_assoc_done.h).

Boot 133, the third try with a car: iOS asked for the join of the car's network, the radio joined, and iOS wrote
the join down as failed with its "unknown" error. Its framework reads the result of a join from the event's data,
after ten records about the tries; iOS 27 made a record 52 bytes where iOS 26 has 44, so the result moved from 452
to 532, and this port still sent iOS 26's 464 bytes. Run on the host: both forms byte for byte, which system a
request's size tells of, and that no room means nothing written. Then, as text, that the driver notes who asks on
every request, fills the event for that system and sends as many bytes as that form has, and that the kernel takes
an event of that length.
"""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
SRC = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "b2l_assoc_done.h"
static uint32_t word(const uint8_t *data, size_t at)
{
	return data[at] | (uint32_t)data[at + 1] << 8 | (uint32_t)data[at + 2] << 16 | (uint32_t)data[at + 3] << 24;
}
/* everything in a filled event is zero but the result and the word after it */
static void only_those(const uint8_t *data, size_t size, size_t result_at)
{
	for (size_t i = 0; i < size; i++) {
		assert(i >= result_at && i < result_at + 8 ? 1 : data[i] == 0);
	}
}
int main(void)
{
	static uint8_t data[B2L_ASSOC_DONE_MOST + 16];

	/* the two forms: ten records, then six words of which the fourth is the result and the fifth "it is here" */
	assert(b2l_assoc_done_record(B2L_ASSOC_DONE_IOS26) == 44 && b2l_assoc_done_record(B2L_ASSOC_DONE_IOS27) == 52);
	assert(b2l_assoc_done_size(B2L_ASSOC_DONE_IOS26) == 464 && b2l_assoc_done_size(B2L_ASSOC_DONE_IOS27) == 544);
	assert(b2l_assoc_done_result_at(B2L_ASSOC_DONE_IOS26) == 452 && b2l_assoc_done_result_at(B2L_ASSOC_DONE_IOS27) == 0x214);
	assert(b2l_assoc_done_size(B2L_ASSOC_DONE_IOS27) <= B2L_ASSOC_DONE_MOST && B2L_ASSOC_DONE_MOST == 544);
	/* a system not known yet gets what this port has always sent */
	assert(b2l_assoc_done_size(0) == 464 && b2l_assoc_done_result_at(0) == 452 && b2l_assoc_done_size(28) == 464);

	/* iOS 26: 464 bytes, the result at 452, the word at 456 (what round 111 sent) */
	memset(data, 0xaa, sizeof(data));
	assert(b2l_assoc_done_fill(data, B2L_ASSOC_DONE_MOST, B2L_ASSOC_DONE_IOS26, 1) == 464);
	assert(word(data, 448) == 0 && word(data, 452) == 1 && word(data, 456) == 1 && word(data, 460) == 0);
	only_those(data, 464, 452);
	for (size_t i = 464; i < sizeof(data); i++) {
		assert(data[i] == 0xaa);        /* nothing past the form's end */
	}

	/* iOS 27: 544 bytes, a status at 0x210 left at zero, the result at 0x214, the word at 0x218 */
	memset(data, 0xaa, sizeof(data));
	assert(b2l_assoc_done_fill(data, B2L_ASSOC_DONE_MOST, B2L_ASSOC_DONE_IOS27, 1) == 544);
	assert(word(data, 0x208) == 0 && word(data, 0x210) == 0 && word(data, 0x214) == 1 && word(data, 0x218) == 1);
	assert(word(data, 0x21c) == 0);
	only_those(data, 544, 0x214);
	for (size_t i = 544; i < sizeof(data); i++) {
		assert(data[i] == 0xaa);
	}
	/* what boot 133 had: iOS 27 reading iOS 26's form finds no result where it looks (464 bytes end before 532) */
	assert(b2l_assoc_done_size(B2L_ASSOC_DONE_IOS26) <= b2l_assoc_done_result_at(B2L_ASSOC_DONE_IOS27));
	/* and where iOS 26 looks, iOS 27's form has a record's zeroes: the two cannot share one event */
	assert(b2l_assoc_done_result_at(B2L_ASSOC_DONE_IOS26) < B2L_ASSOC_DONE_TRIES * b2l_assoc_done_record(B2L_ASSOC_DONE_IOS27));

	/* the other results go the same way, low byte first: 21 a wrong key, 9 a timeout, 2 anything else */
	assert(b2l_assoc_done_fill(data, sizeof(data), B2L_ASSOC_DONE_IOS27, 21) == 544 && word(data, 0x214) == 21);
	assert(b2l_assoc_done_fill(data, sizeof(data), B2L_ASSOC_DONE_IOS26, 9) == 464 && word(data, 452) == 9);
	assert(b2l_assoc_done_fill(data, sizeof(data), B2L_ASSOC_DONE_IOS27, 0x04030201) == 544);
	assert(data[0x214] == 1 && data[0x215] == 2 && data[0x216] == 3 && data[0x217] == 4 && data[0x218] == 1 && data[0x219] == 0);

	/* without room, or without a buffer, nothing */
	memset(data, 0x55, sizeof(data));
	assert(b2l_assoc_done_fill(data, 543, B2L_ASSOC_DONE_IOS27, 1) == 0 && b2l_assoc_done_fill(data, 463, B2L_ASSOC_DONE_IOS26, 1) == 0);
	assert(b2l_assoc_done_fill(data, 0, 0, 1) == 0 && b2l_assoc_done_fill(NULL, 4096, B2L_ASSOC_DONE_IOS27, 1) == 0);
	for (size_t i = 0; i < sizeof(data); i++) {
		assert(data[i] == 0x55);
	}
	assert(b2l_assoc_done_fill(data, 464, B2L_ASSOC_DONE_IOS26, 1) == 464 && b2l_assoc_done_fill(data, 544, B2L_ASSOC_DONE_IOS27, 1) == 544);

	/* who asks: the sizes its own requests come with (a scan's result, the network joined, a join) */
	assert(b2l_assoc_done_reader(0, 11, 2280) == 27 && b2l_assoc_done_reader(0, 11, 2272) == 26);
	assert(b2l_assoc_done_reader(0, 103, 2280) == 27 && b2l_assoc_done_reader(27, 103, 2272) == 26);
	assert(b2l_assoc_done_reader(0, 20, 656) == 27 && b2l_assoc_done_reader(0, 20, 908) == 26);
	assert(b2l_assoc_done_reader(26, 20, 656) == 27 && b2l_assoc_done_reader(27, 20, 908) == 26);
	/* boot 133's join of the car's network: asked with 656 bytes, after scans' results of 2280 */
	assert(b2l_assoc_done_size(b2l_assoc_done_reader(b2l_assoc_done_reader(0, 11, 2280), 20, 656)) == 544);
	/* a request that says nothing leaves what was known: another size, another request, Darwin 16.5's sizes */
	assert(b2l_assoc_done_reader(27, 11, 1164) == 27 && b2l_assoc_done_reader(26, 11, 0) == 26 && b2l_assoc_done_reader(0, 11, 4096) == 0);
	assert(b2l_assoc_done_reader(27, 20, 904) == 27 && b2l_assoc_done_reader(0, 20, 2280) == 0 && b2l_assoc_done_reader(0, 11, 656) == 0);
	assert(b2l_assoc_done_reader(27, 19, 2272) == 27 && b2l_assoc_done_reader(26, 21, 2280) == 26 && b2l_assoc_done_reader(0, 4, 908) == 0);
	assert(b2l_assoc_done_reader(27, -1, 2272) == 27 && b2l_assoc_done_reader(0, 0, 0) == 0);
	printf("wifi join's end: iOS 26's and iOS 27's forms, who asks and no room PASS\n");
	return 0;
}
'''
head = (ROOT / "xnu-overlay/bsd/net/b2l_assoc_done.h").read_text()
assert "SPDX-License-Identifier: BSD-2-Clause" in head and "#include <stdint.h>" in head
ios = (ROOT / "xnu-overlay/bsd/net/b2l_hakios_apple80211.c").read_text()
assert '#include "b2l_assoc_done.h"' in ios and "static unsigned asks_as;" in ios
# every request says who asks, before it is answered
entry = ios[ios.index("\nhakios_apple80211_ioctl(u_long command, void *data)"):]
assert entry.index("asks_as = b2l_assoc_done_reader(asks_as, request->req_type, request->req_len);") < \
    entry.index("error = is_set ? set(request, what, sizeof(what)) : get(request);")
assert ios.count("asks_as =") == 1
# the event: filled for that system, with the join's result, and sent as long as that form is
done = ios[ios.index("\tcase HAKIOS_STA_JOIN_DONE:"):ios.index("\tcase HAKIOS_STA_LINK: {")]
assert "uint8_t done[B2L_ASSOC_DONE_MOST];" in done and "uint32_t done[116]" not in ios
assert done.index("join_result = status == 0 ? 1 : status == EAUTH ? 21 : status == ETIMEDOUT ? 9 : 2;") < \
    done.index("size = b2l_assoc_done_fill(done, sizeof(done), form, join_result);") < \
    done.index("post(EVENT_ASSOC_DONE, done, (uint32_t)size);")
assert "form = asks_as;" in done and "sizeof(done));" not in done.split("b2l_assoc_done_fill")[1].split("post(")[1]
# the numbers a join's result has for iOS: 1 joined, 21 a wrong key, 9 a timeout, 2 anything else
assert "EVENT_ASSOC_DONE = 9" in ios
# the log says the form and the length, nothing of the network
line = done[done.index('printf("apple80211: a join\'s end is told'):]
line = line[:line.index(";")]
assert "ssid" not in line and "bssid" not in line and "%u bytes" in line
# an event of 16 bytes of name and 544 of data, with its header, fits what the kernel takes for one (a cluster)
patch = (ROOT / "patches/0072-b2l-wifi-apple80211.patch").read_text()
assert "+\tif (total_size > MCLBYTES) {" in patch and "m_getcl(wait, MT_DATA, 0)" in patch
assert 24 + 16 + 544 <= 2048
assert "python3 tests/test_wifi_assoc_done.py" in (ROOT / "scripts/ci/host-tests.sh").read_text()
# The driver's own code, run: its statics, the function that sends an event and the one the station calls, with the
# kernel's side of an event kept to look at.
import sys
sys.path.insert(0, str(Path(__file__).resolve().parent))
from test_wifi_scan_results import PRE, between
EVENT = r'''
#define KEV_VENDOR_APPLE 1
#define KEV_IEEE80211_CLASS 6
#undef EAUTH                           /* (macOS's own headers may have these) */
#undef ETIMEDOUT
#undef __DECONST
#define EAUTH 80
#define ETIMEDOUT 60
#define __DECONST(type, pointer) ((type)(uintptr_t)(pointer))
struct kev_msg { uint32_t vendor_code, kev_class, kev_subclass, event_code; struct { uint32_t data_length; void *data_ptr; } dv[5]; };
static struct { uint32_t code, length; char name[16]; uint8_t data[1024]; } sent;
static unsigned events;
static int kev_post_msg(struct kev_msg *message)
{
    assert(message->vendor_code == KEV_VENDOR_APPLE && message->kev_class == 6 && message->kev_subclass == 1);
    assert(message->dv[0].data_length == 16 && message->dv[1].data_length <= sizeof(sent.data) && message->dv[2].data_length == 0);
    events++;
    sent.code = message->event_code;
    sent.length = message->dv[1].data_length;
    memcpy(sent.name, message->dv[0].data_ptr, 16);
    memset(sent.data, 0xaa, sizeof(sent.data));
    if (sent.length != 0)
        memcpy(sent.data, message->dv[1].data_ptr, sent.length);
    return 0;
}
void hakios_sta_state(struct hakios_sta_state *state) { memset(state, 0, sizeof(*state)); }
'''
RUN = r'''
static uint32_t word(size_t at)
{
    return sent.data[at] | (uint32_t)sent.data[at + 1] << 8 | (uint32_t)sent.data[at + 2] << 16 | (uint32_t)sent.data[at + 3] << 24;
}
static void over(int status, uint32_t length, size_t result_at, uint32_t result)
{
    const unsigned before = events;

    hakios_apple80211_event(HAKIOS_STA_JOIN_DONE, status);
    assert(events == before + 1 && sent.code == 9 && !strcmp(sent.name, "en0") && !apple80211_lock.held);
    assert(sent.length == length && word(result_at) == result && word(result_at + 4) == 1 && join_result == result);
    for (size_t i = 0; i < sizeof(sent.data); i++)
        assert(i >= result_at && i < result_at + 8 ? 1 : sent.data[i] == (i < length ? 0 : 0xaa));
}
int main(void)
{
    /* nobody has asked anything yet (the join the kernel makes by itself at boot): the form always sent */
    over(0, 464, 452, 1);
    /* iOS 27 has asked for a scan's result: its form, and the same for a join that did not work */
    asks_as = b2l_assoc_done_reader(asks_as, 11, 2280);
    over(0, 544, 0x214, 1);
    over(EAUTH, 544, 0x214, 21);
    over(ETIMEDOUT, 544, 0x214, 9);
    over(EIO, 544, 0x214, 2);
    /* a join asked the way iOS 27 asks keeps it; iOS 26's requests bring its form back */
    asks_as = b2l_assoc_done_reader(asks_as, 20, 656);
    over(0, 544, 0x214, 1);
    asks_as = b2l_assoc_done_reader(asks_as, 103, 2272);
    over(0, 464, 452, 1);
    asks_as = b2l_assoc_done_reader(asks_as, 20, 908);
    over(EAUTH, 464, 452, 21);
    /* the other events are as they were: a scan's end has no data, a link's change has its own */
    hakios_apple80211_event(HAKIOS_STA_SCAN_DONE, 0);
    assert(sent.code == 10 && sent.length == 0);
    hakios_apple80211_event(HAKIOS_STA_LINK, 1);
    assert(sent.code == 4 && sent.length == sizeof(struct apple80211_link_changed));
    /* round 144: the signal of the network joined, told to iOS 27 alone and kept for whoever asks until the link changes */
    const struct b2l_wifi_signal heard = { .rssi = -61, .noise = -90, .rate = 866500, .sent = 3, .heard = 9, .channel = 5280 };
    const unsigned so_far = events;
    hakios_apple80211_signal(&heard);
    assert(events == so_far && signal_now.noise == -90 && signal_now.rate == 866500 && !apple80211_lock.held);
    asks_as = B2L_ASSOC_DONE_IOS27;
    hakios_apple80211_signal(&heard);
    assert(events == so_far + 1 && sent.code == 39 && sent.length == 592 && sent.data[0] == 1 && word(4) == (uint32_t)-61);
    assert(word(0x6c) == 3 && word(0x74) == 9 && word(0x90) == 866500 && word(0x244) == 56 && word(0x248) == 0x92);
    hakios_apple80211_event(HAKIOS_STA_LINK, 0);
    assert(signal_now.rssi == 0 && signal_now.noise == 0 && signal_now.rate == 0);
    puts("wifi join's end, the driver's own code: the event in the asking system's form PASS");
    return 0;
}
'''
source = between(ios, 'struct apple80211req {', '/* (as far as they have come by')
source += between(ios, '#define CHANNEL_20MHZ', '/* ---- get ----')
source += between(ios, 'static void\npost(uint32_t code, const void *data, uint32_t length)', '/* ---- the requests as they arrive')
NET = ROOT / "xnu-overlay/bsd/net"
with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    (tmp / "e.c").write_text((NET / "b2l_hakios_sta.h").read_text() + (NET / "b2l_scan_result_time.h").read_text() +
                             (NET / "b2l_assoc_done.h").read_text() + (NET / "b2l_wifi_signal.h").read_text() + PRE + EVENT + source + RUN)
    exe = tmp / "e"
    subprocess.run(["cc", "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-unused-variable",
                    "-Wno-unused-const-variable", "-fsanitize=address,undefined", str(tmp / "e.c"), "-o", str(exe)], check=True)
    out = subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout
    assert "a join's end is told in the form of iOS 26 (who asks is not known yet), 464 bytes" in out
    assert "a join's end is told in the form of iOS 27, 544 bytes" in out and "in the form of iOS 26, 464 bytes" in out
    print(out.splitlines()[-1])
with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    (tmp / "t.c").write_text(SRC)
    exe = tmp / "t"
    subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-g", "-fsanitize=address,undefined",
                    "-fno-omit-frame-pointer", "-I", str(ROOT / "xnu-overlay/bsd/net"), str(tmp / "t.c"), "-o", str(exe)], check=True)
    print(subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout, end="")

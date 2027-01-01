#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""awdl0 (round 171): what iOS is told of it (xnu-overlay/bsd/net/b2l_awdl.h as it is), and that the three files that make it agree:
found by its name and role, down whatever is asked, never in en0's way."""
import pathlib
import re
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
NET = ROOT / 'xnu-overlay/bsd/net'
HEADER = (NET / 'b2l_awdl.h').read_text(encoding='utf-8')
STACK = (NET / 'b2l_net.c').read_text(encoding='utf-8')
IOS = (NET / 'b2l_hakios_apple80211.c').read_text(encoding='utf-8')
REGISTRY = (ROOT / 'xnu-overlay/iokit/Kernel/arm/B2LNetRegistry.cpp').read_text(encoding='utf-8')
PROGRAM = r'''
#include "b2l_awdl.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define NEED(x) do { if (!(x)) { printf("%d: %s\n", __LINE__, #x); exit(1); } } while (0)
int main(void)
{
	uint8_t d[16]; uint32_t n; int32_t v = -5;
	memset(d, 0xaa, 16);
	NEED(b2l_awdl_get(96, 0, &v, d, &n) == B2L_AWDL_VALUE && v == 6 && n == 0 && d[0] == 0xaa);
	v = -5;
	NEED(b2l_awdl_get(97, 16, &v, d, &n) == B2L_AWDL_DATA && n == 16 && !memcmp(d, "en0\0\0\0\0\0\0\0\0\0\0\0\0\0", 16) && v == -5);
	NEED(b2l_awdl_get(97, 15, &v, d, &n) == B2L_AWDL_REFUSED && n == 0);            /* no room: nothing is written past it */
	/* round 179: without an answer to this one CoreWiFi binds to nothing, and never comes as far as the two above */
	memset(d, 0xaa, 16);
	NEED(b2l_awdl_get(12, 23, &v, d, &n) == B2L_AWDL_DATA && n == 13 && v == -5 && d[13] == 0xaa);
	for (unsigned i = 0; i < 13; i++) NEED(d[i] == 0);                              /* it can do nothing, and says so */
	memset(d, 0xaa, 16);
	NEED(b2l_awdl_get(12, 4, &v, d, &n) == B2L_AWDL_DATA && n == 4 && d[3] == 0 && d[4] == 0xaa);
	for (int32_t t = -3; t < 700; t++) if (t != 12 && t != 96 && t != 97) NEED(b2l_awdl_get(t, 4096, &v, d, &n) == B2L_AWDL_REFUSED && n == 0 && v == -5);
	for (unsigned i = 0; i < 256; i++) {
		uint8_t a[6] = { (uint8_t)i, 1, 2, 3, 4, 5 };
		b2l_awdl_address(a);
		NEED((a[0] & 3) == 2 && (a[0] & 0xfc) == (i & 0xfc) && a[1] == 1 && a[5] == 5);
	}
	return 0;
}
'''


def runs(header):
    with tempfile.TemporaryDirectory() as d:
        d = pathlib.Path(d)
        (d / 'b2l_awdl.h').write_text(header, encoding='utf-8')
        (d / 't.c').write_text(PROGRAM, encoding='utf-8')
        subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-I', str(d), str(d / 't.c'), '-o', str(d / 't')], check=True)
        return subprocess.run([str(d / 't')], capture_output=True).returncode == 0


def body(text, name):
    at = re.search(r'^' + name + r'\(.*?^}', text, re.S | re.M)
    assert at, name
    return at.group(0)


assert runs(HEADER)
for old, new in (('B2L_AWDL_ROLE           6', 'B2L_AWDL_ROLE           7'), ('room >= sizeof(parent)', 'room != 0'),
                 ('if (type == B2L_AWDL_IOC_CAPS) {', 'if (0) {'), ('data[i] = 0;', 'data[i] = 1;'),
                 ('room < B2L_AWDL_CAPS_SIZE ? room : B2L_AWDL_CAPS_SIZE', 'B2L_AWDL_CAPS_SIZE'),
                 ('0xfcu) | 2u', '0xfcu) | 3u'), ('B2L_AWDL_PARENT         "en0"', 'B2L_AWDL_PARENT         "en1"')):
    assert HEADER.count(old) == 1, old
    assert not runs(HEADER.replace(old, new)), old

# down, whatever is asked
ioctl = body(STACK, 'b2l_awdl_ioctl')
assert 'ifnet_set_flags(ifp, 0, IFF_UP | IFF_RUNNING);\n\t\t\treturn ENETDOWN;' in ioctl and 'IFM_ACTIVE' not in ioctl and 'SIOCSIFADDR' not in ioctl
assert 'mbuf_freem_list(packet);\n\treturn ENETDOWN;' in body(STACK, 'b2l_awdl_output')
attach = body(STACK, 'b2l_awdl_attach')
assert 'IFF_UP' not in attach and 'KEV_DL_LINK_ON' not in attach and 'b2l_net_ifp' not in attach and 'bpfattach' not in attach
assert 'PE_parse_boot_argn("b2l_awdl"' in attach and attach.count('ifnet_release(ifp)') == 1
# only where en0 is a radio, and after en0 has its own entries: under the same controller, which must still be there
start = body(STACK, 'b2l_net_attach')
assert start.index('B2LNetRegistryStart("en0"') < start.index('b2l_awdl_attach();') and 'if (b2l_net_wireless) {\n\t\tb2l_awdl_attach();' in start
assert 'gB2LNetController = controller;' in body(REGISTRY, 'B2LNetRegistryStart') and 'controller->release();\n}' not in body(REGISTRY, 'B2LNetRegistryStart')
entry = body(REGISTRY, 'B2LNetRegistryVirtual')
for said in ('"IOInterfaceName", name', '"IO80211VirtualInterfaceRole", role', '"IOInterfaceUnit", 0', 'gB2LNetController'):
    assert said in entry, said
assert 'IO80211InterfaceRole' not in entry              # that is the network's own interface: there is one
assert 'B2LNetRegistryVirtual(B2L_AWDL_NAME, "awdl", "AirLink"' in attach
# the requests for awdl0 do not touch what en0's change
asked = body(IOS, 'b2l_awdl_apple80211')
for not_there in ('note(', 'asks_as', 'set(request', ' get(request'):
    assert not_there not in asked, not_there
print('awdl0 host tests: PASS')

#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""A network without a key (round 171), and that one with a key is joined as before, against a small access point.

The driver's own text (osfmk/arm64/b2l_wifi_diag.c): what a scan's result is taken for, and the join. The access point
here says what it heard set (cipher, key management, our element), brings the link up, and in one case sends a key's first
message on a network that has none: nobody is to answer it, or whoever stands near could give the phone a key of theirs.
"""
import os
from pathlib import Path
import re
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
TEXT = (ROOT / "xnu-overlay/osfmk/arm64/b2l_wifi_diag.c").read_text(encoding="utf-8")


def function(name):
    at = re.search(r"\nstatic [^\n]*\n" + name + r"\(", TEXT).start() + 1
    return TEXT[at:TEXT.index("\n}\n", at) + 3]


def struct(name):
    at = TEXT.index("\nstruct " + name + " {\n") + 1
    return TEXT[at:TEXT.index("\n};\n", at) + 4]


PARTS = {n: function(n) for n in ("wifi_scan_event", "wifi_ip_sum", "wifi_join_end", "wifi_host_join", "wifi_join_handshake")}

PROGRAM = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "b2l_wifi_chanspec.h"
#define wlog(...) (void)snprintf(said, sizeof(said), __VA_ARGS__)
static char said[600];
#define WIFI_TX_ITEMS 64
#define WIFI_HOST_IOVAR_IN 0
#define WIFI_ENOENT 2
#define WIFI_EIO 5
#define WIFI_EOPNOTSUPP 45
#define WIFI_ETIMEDOUT 60
#define WIFI_EAUTH 80
#define NSEC_PER_MSEC 1000000
typedef uint64_t vm_offset_t;
struct wifi_region { int x; };
struct wifi_host_view { uint32_t d2h_write[3]; };
static const struct { unsigned items; } wifi_rings[5] = { { 0 }, { 512 }, { 0 }, { 512 }, { 512 } };
STRUCTS
static const uint8_t *wifi_join;
static uint8_t record[128], wifi_host[0x2000];
static int wifi_sta_error, wifi_quick, wifi_quick_base;
static unsigned wifi_rx_ready = 1, wifi_sta_mode = 1, wifi_service_mode = 1, wifi_brcmfmac = 1, wifi_hostcap, wifi_band_pref, wifi_rx_posted, wifi_rxbufs = 255;
static struct wifi_join_state *wifi_joining;
static uint32_t wifi_le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint32_t wifi_be32(const uint8_t *p) { return p[3] | p[2] << 8 | p[1] << 16 | (uint32_t)p[0] << 24; }
static uint8_t wifi_lower(uint8_t c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static void wifi_put(uint8_t *p, uint32_t v, unsigned n) { for (unsigned i = 0; i < n; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static void wifi_name_verdicts(const uint8_t *a, unsigned n, const uint8_t *b, unsigned m, unsigned v[4]) { (void)a; (void)n; (void)b; (void)m; memset(v, 0, 16); }
static void b2l_wifi_sta_heard_add(const uint8_t *a, const uint8_t *s, unsigned sl, unsigned c, int r, unsigned b, unsigned cap, const uint8_t *i, unsigned il)
{ (void)a; (void)s; (void)sl; (void)c; (void)r; (void)b; (void)cap; (void)i; (void)il; }
static int wifi_chosen_mac(uint8_t m[6]) { memset(m, 0x22, 6); return 1; }
static uint64_t mach_absolute_time(void) { return 0; }
static void absolutetime_to_nanoseconds(uint64_t a, uint64_t *b) { *b = a; }
static void clock_interval_to_deadline(uint32_t a, uint32_t b, uint64_t *c) { (void)a; (void)b; *c = 0; }
static void delay_for_interval(uint32_t a, uint32_t b) { (void)a; (void)b; }
static void CleanPoC_DcacheRegion(vm_offset_t a, unsigned b) { (void)a; (void)b; }
static void wifi_cpl_skip(int a, uint32_t b) { (void)a; (void)b; }
static int wifi_bp_read(struct wifi_region *r, uint32_t a, uint32_t *v, uint64_t d) { (void)r; (void)a; (void)d; *v = 0; return 0; }
static void read_frandom(void *p, unsigned n) { memset(p, 0x5a, n); }
static unsigned derived;
static void b2l_pbkdf2_sha1(const uint8_t *p, unsigned pl, const uint8_t *s, unsigned sl, unsigned n, uint8_t *o, unsigned ol)
{ (void)p; (void)s; (void)n; assert(pl >= 8 && sl); derived++; memset(o, 0x77, ol); }
static void b2l_prf_sha1(const uint8_t *k, unsigned kl, const char *l, const uint8_t *d, unsigned dl, uint8_t *o, unsigned ol)
{ (void)k; (void)kl; (void)l; (void)d; (void)dl; memset(o, 0x33, ol); }
static void wifi_eapol_mic(const uint8_t *k, const uint8_t *f, unsigned n, uint8_t m[16]) { (void)k; (void)f; (void)n; memset(m, 0x44, 16); }
static int b2l_aes_unwrap(const uint8_t *k, const uint8_t *in, unsigned n, uint8_t *out) { (void)k; (void)in; (void)n; (void)out; return 0; }

/* the access point, and what the firmware was told */
static struct { int auth, wsec, wpa_auth, ie_len, joins, keys, served, sent, deaf, tells, leaves, open; } ap;
static int wifi_join_set(struct wifi_region *g, const uint32_t *i, uint32_t mb, struct wifi_host_view *l, unsigned *n, unsigned cmd,
    const char *name, const uint8_t *v, unsigned len, unsigned off, int *status)
{
    (void)g; (void)i; (void)mb; (void)l; (void)n; (void)off;
    *status = 0;
    if (cmd == 22) ap.auth = (int)wifi_le32(v);
    if (!strcmp(name, "wsec")) ap.wsec = (int)wifi_le32(v);
    if (!strcmp(name, "wpa_auth")) ap.wpa_auth = (int)wifi_le32(v);
    if (!strcmp(name, "wpaie")) { ap.ie_len = (int)len; assert(!len || v[0] == 48); }
    if (cmd == 26) { ap.joins++; assert(ap.ie_len >= 0 && ap.wsec >= 0 && ap.wpa_auth >= 0 && ap.auth == 0); }
    if (cmd == 52) { ap.leaves++; wifi_joining->link = -1; }
    return 0;
}
static int wifi_join_look(struct wifi_region *g, const uint32_t *i, uint32_t mb, struct wifi_host_view *l, unsigned *n, struct wifi_join_state *j)
{
    (void)g; (void)i; (void)mb; (void)l; (void)n;
    if (ap.deaf || !ap.joins || j->link == -1) return 0;
    j->set_ssid = 1;
    j->link = 1;
    if (j->flow_asked && !j->flow_done) { j->flow_done = 1; j->flow_status = 0; }
    if (ap.tells && !j->eapol_len) {                    /* message 1 of a handshake */
        memset(j->eapol, 0, sizeof(j->eapol));
        j->eapol[1] = 3; j->eapol[3] = 95; j->eapol[4] = 2; j->eapol[6] = 0x8a;
        j->eapol_len = 99;
    }
    return 0;
}
static int wifi_join_flow(struct wifi_region *g, const uint32_t *i, unsigned *n, struct wifi_join_state *j) { (void)g; (void)i; (void)n; j->flow_asked = 1; return 0; }
static int wifi_join_flow_delete(struct wifi_region *g, const uint32_t *i, uint32_t mb, struct wifi_host_view *l, unsigned *n, struct wifi_join_state *j)
{ (void)g; (void)i; (void)mb; (void)l; (void)n; (void)j; return 0; }
static int wifi_join_send(struct wifi_region *g, const uint32_t *i, struct wifi_join_state *j, const uint8_t *to, unsigned type, const uint8_t *d, unsigned n)
{ (void)g; (void)i; (void)j; (void)to; (void)type; (void)d; (void)n; ap.sent++; return 0; }
static int wifi_join_key(struct wifi_region *g, const uint32_t *i, uint32_t mb, struct wifi_host_view *l, unsigned *n, unsigned id, const uint8_t *k,
    unsigned kl, unsigned a, unsigned f, const uint8_t *r, const uint8_t *e, int *s)
{ (void)g; (void)i; (void)mb; (void)l; (void)n; (void)id; (void)k; (void)kl; (void)a; (void)f; (void)r; (void)e; ap.keys++; *s = 0; return 0; }
static void wifi_join_sniff(struct wifi_join_state *j) { assert(!j->open); }
static void wifi_join_counters(struct wifi_region *g, const uint32_t *i, uint32_t mb, struct wifi_host_view *l, unsigned *n, const char *w)
{ (void)g; (void)i; (void)mb; (void)l; (void)n; (void)w; }
static void wifi_rx_scan(const char *w) { (void)w; }
static void wifi_join_dump(struct wifi_region *g, const uint32_t *i, uint32_t mb, struct wifi_host_view *l, unsigned *n, const char *d, const uint8_t *s, unsigned sl)
{ (void)g; (void)i; (void)mb; (void)l; (void)n; (void)d; (void)s; (void)sl; }
static int wifi_join_handshake(struct wifi_region *regions, const uint32_t *info, struct wifi_join_state *j);
static int wifi_service(struct wifi_region *g, const uint32_t *i, uint32_t mb, struct wifi_host_view *l, unsigned *n, struct wifi_join_state *j, const struct wifi_scan *s)
{
    (void)mb; (void)l; (void)n; (void)s;
    ap.served++;
    assert(j->keyed && j->open == (unsigned)ap.open);
    if (j->open) {                                      /* and later, with the link in use */
        const int sent = ap.sent;
        memset(j->eapol, 0, sizeof(j->eapol));
        j->eapol[1] = 3; j->eapol[3] = 95; j->eapol[4] = 2; j->eapol[6] = 0x8a;
        j->eapol_len = 99;
        assert(!wifi_join_handshake(g, i, j) && ap.sent == sent && !j->have_new && !j->have_ptk);
    }
    return 0;
}
PARTS

/* One result: its name, its level, a security element or not, the privacy bit. */
static void hears(struct wifi_scan *s, unsigned n, const char *name, int rssi, int rsn, int privacy)
{
    static const uint8_t element[22] = { 48, 20, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 2, 0, 0 };
    uint8_t p[400];
    uint8_t *m = p + 24, *e = m + 48, *bi = e + 12;
    const unsigned size = 124 + (rsn ? 22 : 0);
    memset(p, 0, sizeof(p));
    m[7] = 69; m[11] = 8;
    m[22] = (uint8_t)((12 + size) >> 8); m[23] = (uint8_t)(12 + size);
    e[10] = 1;
    wifi_put(bi + 4, size, 4);
    bi[8] = 2; bi[13] = (uint8_t)n;
    bi[16] = privacy ? 0x11 : 0x01;
    bi[18] = (uint8_t)strlen(name);
    memcpy(bi + 19, name, strlen(name));
    wifi_put(bi + 72, 0x1006, 2);
    wifi_put(bi + 78, (uint32_t)rssi, 2);
    wifi_put(bi + 116, 124, 2);
    wifi_put(bi + 120, rsn ? 22 : 0, 4);
    if (rsn) memcpy(bi + 124, element, 22);
    wifi_scan_event(s, p, 72 + 12 + size);
}
static void asked(const char *name, const char *pass)
{
    memset(record, 0, sizeof(record));
    memcpy(record, "B2LJOIN1", 8);
    record[8] = (uint8_t)strlen(name);
    record[9] = (uint8_t)strlen(pass);
    memcpy(record + 12, name, strlen(name));
    memcpy(record + 44, pass, strlen(pass));
    wifi_join = record;
    memset(&ap, 0, sizeof(ap));
    ap.auth = ap.wsec = ap.wpa_auth = ap.ie_len = -1;
    derived = 0;
}
static int joins(struct wifi_scan *s)
{
    static struct wifi_region g[4];
    static const uint32_t info[8];
    static struct wifi_host_view l;
    unsigned next = 0;
    return wifi_host_join(g, info, 0, &l, &next, s);
}

int main(void)
{
    struct wifi_scan s;
    /* open, asked without a key: a stronger one of the same name with a key, and one with the old cipher, are passed over */
    for (int tells = 0; tells < 2; tells++) {
        asked("Bar", "");
        ap.open = 1; ap.tells = tells;
        memset(&s, 0, sizeof(s));
        hears(&s, 1, "Bar", -40, 1, 1);
        assert(!s.target);
        hears(&s, 2, "Bar", -45, 0, 1);
        assert(!s.target);
        hears(&s, 3, "Bar", -70, 0, 0);
        assert(s.target && s.target_bssid[5] == 3 && !s.target_rsn_len);
        hears(&s, 4, "Bar", -40, 1, 1);
        assert(s.target_bssid[5] == 3);
        assert(!joins(&s));
        assert(ap.wsec == 0 && ap.wpa_auth == 0 && ap.ie_len == 0 && ap.joins == 1 && ap.served == 1 && !ap.keys && !derived && !ap.sent);
    }
    /* only one with a key about: nothing to join */
    asked("Bar", "");
    memset(&s, 0, sizeof(s));
    hears(&s, 1, "Bar", -40, 1, 1);
    assert(!joins(&s) && wifi_sta_error == WIFI_ENOENT && !ap.joins);
    /* a security element without the privacy bit: refused, not taken for open */
    asked("Bar", "");
    memset(&s, 0, sizeof(s));
    hears(&s, 1, "Bar", -40, 1, 0);
    assert(s.target && !joins(&s) && wifi_sta_error == WIFI_EOPNOTSUPP && !ap.joins);
    /* an open one that does not answer: three tries, timed out, not "a wrong passphrase" */
    asked("Bar", "");
    ap.open = 1; ap.deaf = 1;
    memset(&s, 0, sizeof(s));
    hears(&s, 1, "Bar", -40, 0, 0);
    assert(!joins(&s) && ap.joins == 3 && !ap.served && wifi_sta_error == WIFI_ETIMEDOUT);
    /* with a key: a stranger's open network of the same name, louder, is not it; the settings are the ones it always had */
    asked("Home", "a passphrase");
    ap.tells = 1;
    memset(&s, 0, sizeof(s));
    hears(&s, 1, "Home", -30, 0, 0);
    assert(!s.target);
    hears(&s, 2, "Home", -70, 1, 1);
    assert(s.target && s.target_bssid[5] == 2 && s.target_rsn_len == 22);
    hears(&s, 3, "Home", -30, 0, 0);
    assert(s.target_bssid[5] == 2);
    assert(!joins(&s));
    assert(ap.wsec == 4 && ap.wpa_auth == 0x80 && ap.ie_len == 22 && derived == 1 && ap.sent && !ap.served && wifi_sta_error == WIFI_EAUTH);
    puts("an open network, and the ones with a key: ok");
    return 0;
}
'''

BROKEN = [
    ("wifi_host_join", "j.open ? 0 : 0x80u", "0x80u"),
    ("wifi_host_join", "j.open ? 0 : group == 2 ? 6u : 4u", "group == 2 ? 6u : 4u"),
    ("wifi_host_join", "j.ie_len = j.open ? 0 : sizeof(base);", "j.ie_len = sizeof(base);"),
    ("wifi_host_join", "if (j.open && n != 0) {", "if (0 && j.open && n != 0) {"),
    ("wifi_host_join", "        if (!j.open)\n            r = wifi_join_key(", "            r = wifi_join_key("),
    ("wifi_scan_event", "nocase && suits &&", "nocase && (suits || 1) &&"),
    ("wifi_join_handshake", "if (j->open || len < 99", "if (len < 99"),
]


def build(folder, name, parts):
    text = PROGRAM.replace("STRUCTS", struct("wifi_scan") + struct("wifi_join_state")).replace("PARTS", "\n".join(parts.values()))
    source, binary = Path(folder, name + ".c"), Path(folder, name)
    source.write_text(text, encoding="utf-8")
    subprocess.run(shlex.split(os.environ.get("CC", "cc")) + ["-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Wno-unused-function",
                   "-Wno-sign-compare", "-fsanitize=address,undefined", "-I", str(ROOT / "xnu-overlay/osfmk/arm64"), str(source), "-o", str(binary)], check=True)
    return subprocess.run([str(binary)], capture_output=name != "whole").returncode


with tempfile.TemporaryDirectory() as d:
    assert build(d, "whole", PARTS) == 0
    for k, (part, old, new) in enumerate(BROKEN):
        assert PARTS[part].count(old) == 1, old
        assert build(d, "broken%d" % k, {**PARTS, part: PARTS[part].replace(old, new)}) != 0, (old, new)
print("test_wifi_open: PASS (%d broken variants noticed)" % len(BROKEN))

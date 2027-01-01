#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 176: a network interface whose other end is a program (bluetoothd's network over Bluetooth). b2l_user_ethernet.h and
b2l_user_ethernet_if.h as they are, on a made-up kernel (interfaces, packets, a kernel control): an interface is made, tied to the
socket of the program that asked and to nobody else's, frames go both ways only while the link is up and in the right sizes, no
packet is lost sight of or freed twice, a program that dies leaves nothing, and the next one gets the same interface. Then the files
broken in each way that matters, and what the service in IOKit says to them."""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
RULES = (ROOT / "xnu-overlay/bsd/net/b2l_user_ethernet.h").read_text(encoding="utf-8")
GLUE = (ROOT / "xnu-overlay/bsd/net/b2l_user_ethernet_if.h").read_text(encoding="utf-8")
NET = (ROOT / "xnu-overlay/bsd/net/b2l_net.c").read_text(encoding="utf-8")
SERVICE = (ROOT / "xnu-overlay/iokit/Kernel/arm/B2LUserEthernet.h").read_text(encoding="utf-8")
SRC = r"""
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static void wrong_at(int line, const char *what) { printf("%d: %s\n", line, what); exit(1); }
static int right(void) { printf("ok\n"); return 0; }
#define NEED(x) do { if (!(x)) wrong_at(__LINE__, #x); } while (0)
#ifndef ENOBUFS
#define ENOBUFS 55
#endif
#ifndef EOPNOTSUPP
#define EOPNOTSUPP 102
#endif
#undef EINVAL
#define EINVAL 22
#undef ENOENT
#define ENOENT 2
#undef EFAULT
#define EFAULT 14
#undef ENOMEM
#define ENOMEM 12
#undef __unused          /* a Mac has its own */
#define __unused __attribute__((unused))
typedef int errno_t; typedef unsigned long u_long; typedef uint64_t user_addr_t; typedef void *kern_ctl_ref;
#undef USER_ADDR_NULL     /* a Mac has these, and bzero is a macro there */
#undef CAST_USER_ADDR_T
#undef bzero
#define USER_ADDR_NULL 0
#define CAST_USER_ADDR_T(x) ((uint64_t)(uintptr_t)(x))
/* packets */
typedef struct packet { uint8_t bytes[2048], *data; size_t length, whole; void *from; char *header; struct packet *next; bool live, cluster; } *mbuf_t;
static struct packet pool[8]; static int no_room;
static int alive(void) { int n = 0; for (int i = 0; i < 8; i++) n += pool[i].live; return n; }
enum { MBUF_WAITOK, MBUF_DONTWAIT, MBUF_TYPE_DATA, MBUF_EXT = 1 };
static errno_t mbuf_gethdr(int w, int t, mbuf_t *m) { (void)w; (void)t; if (no_room == 1) return ENOMEM; for (int i = 0; i < 8; i++) if (!pool[i].live) { memset(&pool[i], 0, sizeof(pool[i])); pool[i].live = true; pool[i].data = pool[i].bytes; *m = &pool[i]; return 0; } return ENOMEM; }
static errno_t mbuf_mclget(int w, int t, mbuf_t *m) { (void)w; (void)t; if (no_room == 2) return ENOMEM; (*m)->cluster = true; return 0; }
static int mbuf_flags(mbuf_t m) { return m->cluster ? MBUF_EXT : 0; } static size_t mbuf_maxlen(mbuf_t m) { (void)m; return 2048; }
static void mbuf_freem(mbuf_t m) { NEED(m->live); m->live = false; }
static size_t mbuf_pkthdr_len(mbuf_t m) { NEED(m->live); return m->whole; } static void *mbuf_data(mbuf_t m) { return m->data; }
static errno_t mbuf_copydata(mbuf_t m, size_t o, size_t n, void *to) { NEED(m->live); if (o + n > m->length) return EINVAL; memcpy(to, m->data + o, n); return 0; }
static void mbuf_setlen(mbuf_t m, size_t n) { m->length = n; } static void mbuf_pkthdr_setlen(mbuf_t m, size_t n) { m->whole = n; }
static void mbuf_pkthdr_adjustlen(mbuf_t m, int by) { m->whole += (size_t)(long long)by; } static void mbuf_setdata(mbuf_t m, void *d, size_t n) { m->data = d; m->length = n; }
static void mbuf_pkthdr_setheader(mbuf_t m, void *h) { m->header = h; }
/* interfaces */
typedef struct interface { const char *name; uint32_t unit, mtu, flags; void *softc; uint8_t address[6]; bool attached; const struct ifnet_init_eparams *from; } *ifnet_t;
struct ifnet_stat_increment_param { uint32_t packets_in, bytes_in; };
struct ifnet_init_eparams { int ver; size_t len; int flags; const char *uniqueid; uint32_t uniqueid_len; const char *name; uint32_t unit; void *softc; int family, subfamily, type; errno_t (*output)(ifnet_t, mbuf_t); void *demux, *add_proto, *del_proto, *check_multi, *framer_extended; errno_t (*ioctl)(ifnet_t, u_long, void *); const void *broadcast_addr; int broadcast_len; };
enum { IFNET_INIT_CURRENT_VERSION, IFNET_INIT_LEGACY = 1, IFNET_INIT_NX_NOAUTO = 2, IFNET_FAMILY_ETHERNET = 2, IFNET_SUBFAMILY_BLUETOOTH = 2, IFT_ETHER = 6, ETHER_ADDR_LEN = 6, ETHER_HDR_LEN = 14, DLT_EN10MB = 1 };
enum { IFF_UP = 1, IFF_BROADCAST = 2, IFF_RUNNING = 0x40, IFF_SIMPLEX = 0x800, IFF_MULTICAST = 0x8000, IFM_ETHER = 0x20, IFM_AUTO = 0, IFM_AVALID = 1, IFM_ACTIVE = 2, IF_MINMTU = 72, KEV_DL_LINK_OFF = 12, KEV_DL_LINK_ON = 13 };
enum { SIOCSIFADDR = 1, SIOCSIFFLAGS, SIOCGIFMEDIA32, SIOCGIFMEDIA64, SIOCGIFDEVMTU, SIOCSIFMTU, SIOCADDMULTI, SIOCDELMULTI };
struct ifreq { int ifr_mtu; struct { uint32_t ifdm_current, ifdm_max, ifdm_min; } ifr_devmtu; };
struct ifmediareq { int ifm_current, ifm_mask, ifm_status, ifm_active, ifm_count; }; struct ifmediareq64 { struct ifmediareq m; uint64_t ifmu_ulist; }; struct ifmediareq32 { struct ifmediareq m; uint32_t ifmu_ulist; };
static int copyout(const void *a, uint64_t b, size_t c) { (void)a; (void)b; (void)c; return 0; }
static void *ether_demux, *ether_add_proto, *ether_del_proto, *ether_check_multi, *ether_frameout_extended; static const uint8_t etherbroadcastaddr[6];
static struct interface made[4]; static unsigned interfaces, no_interface; static struct ifnet_init_eparams made_of; static char made_id[4][32];
static errno_t ifnet_allocate_extended(struct ifnet_init_eparams *p, ifnet_t *i) { if (no_interface) return ENOMEM; NEED(interfaces < 4 && p->uniqueid_len == 19); memcpy(made_id[interfaces], p->uniqueid, 20); made_of = *p; *i = &made[interfaces++]; (*i)->name = p->name; (*i)->unit = p->unit; (*i)->softc = p->softc; return 0; }
static errno_t ifnet_attach(ifnet_t i, void *a) { (void)a; i->attached = true; return 0; } static void ifnet_release(ifnet_t i) { (void)i; NEED(false); }
static void ifnet_set_capabilities_enabled(ifnet_t i, int a, int b) { (void)i; (void)a; (void)b; } static void ifnet_set_addrlen(ifnet_t i, int a) { (void)i; (void)a; } static void ifnet_set_hdrlen(ifnet_t i, int a) { (void)i; (void)a; }
static void ifnet_set_baudrate(ifnet_t i, uint64_t b) { (void)i; (void)b; } static void ifnet_set_offload(ifnet_t i, int a) { (void)i; (void)a; }
static errno_t ifnet_set_mtu(ifnet_t i, uint32_t m) { i->mtu = m; return 0; } static uint32_t ifnet_mtu(ifnet_t i) { return i->mtu; } static void ifnet_set_flags(ifnet_t i, uint32_t f, uint32_t m) { i->flags = (i->flags & ~m) | (f & m); } static uint32_t ifnet_flags(ifnet_t i) { return i->flags; }
static void *ifnet_softc(ifnet_t i) { return i->softc; } static uint32_t ifnet_unit(ifnet_t i) { return i->unit; } static const char *ifnet_name(ifnet_t i) { return i->name; } static errno_t ifnet_set_lladdr(ifnet_t i, const void *a, size_t n) { memcpy(i->address, a, n); return 0; }
static unsigned heard_in, tapped, lost_said; static uint8_t last_in[2048]; static size_t last_length; static ifnet_t last_from;
static errno_t ifnet_input(ifnet_t i, mbuf_t m, struct ifnet_stat_increment_param *s) { NEED(m->live && m->whole == m->length && m->whole + 14 == s->bytes_in && m->data == (uint8_t *)m->header + 14 && m->from == i); heard_in++; last_from = i; last_length = s->bytes_in; memcpy(last_in, m->header, s->bytes_in); mbuf_freem(m); return 0; }
static void mbuf_pkthdr_setrcvif(mbuf_t m, ifnet_t i) { m->from = i; }
static void ifnet_stat_increment_out(ifnet_t i, uint32_t p, uint32_t b, uint32_t e) { (void)i; NEED((p == 1) == (b != 0) && p + e == 1); lost_said += e; }
static void bpf_tap_in(ifnet_t i, int d, mbuf_t m, void *h, size_t n) { (void)i; (void)d; (void)m; (void)h; (void)n; tapped++; } static void bpf_tap_out(ifnet_t i, int d, mbuf_t m, void *h, size_t n) { bpf_tap_in(i, d, m, h, n); } static unsigned bpfs; static void bpfattach(ifnet_t i, int d, int n) { (void)i; bpfs += d == 1 && n == 14; }
/* locks, a kernel control, the rest */
static int held; typedef int lck_mtx_t; static int b2l_net_lck_grp;
#define LCK_MTX_DECLARE(n, g) lck_mtx_t n; static int *n##_group __unused = (g)
static void lck_mtx_lock(lck_mtx_t *l) { NEED(!*l); *l = 1; held++; } static void lck_mtx_unlock(lck_mtx_t *l) { NEED(*l); *l = 0; held--; }
#define CTL_DATA_EOR 2
struct sockaddr_ctl; struct kern_ctl_reg { char ctl_name[96]; uint32_t ctl_flags, ctl_sendsize, ctl_recvsize; errno_t (*ctl_connect)(kern_ctl_ref, struct sockaddr_ctl *, void **); errno_t (*ctl_disconnect)(kern_ctl_ref, uint32_t, void *); errno_t (*ctl_send)(kern_ctl_ref, uint32_t, void *, mbuf_t, int); errno_t (*ctl_setopt)(kern_ctl_ref, uint32_t, void *, int, void *, size_t); };
static struct kern_ctl_reg ctl; static unsigned registered; static int no_control;
static errno_t ctl_register(struct kern_ctl_reg *c, kern_ctl_ref *r) { if (no_control) return EINVAL; NEED(!strcmp(c->ctl_name, "com.apple.userspace_ethernet")); ctl = *c; registered++; *r = &ctl; return 0; }
static unsigned read_by[8]; static int full; static uint8_t last_out[2048]; static size_t last_out_length;
static errno_t ctl_enqueuembuf(kern_ctl_ref r, uint32_t unit, mbuf_t m, int flags) { NEED(r == &ctl && held == 0 && flags == CTL_DATA_EOR && m->live); if (full) return ENOBUFS; read_by[unit]++; last_out_length = m->whole; memcpy(last_out, m->data, m->length); mbuf_freem(m); return 0; }
static int pid = 100; static int proc_selfpid(void) { return pid; }
#define bzero(a, n) memset((a), 0, (n))
static unsigned events; static uint32_t last_event; static void b2l_net_link_event(ifnet_t i, uint32_t code) { NEED(i && held == 0); events++; last_event = code; }
static unsigned told[4]; void b2l_user_ethernet_changed(void *client);
static int said; 
#define printf(...) (said++)
#include "b2l_user_ethernet_if.h"
#undef printf
void b2l_user_ethernet_changed(void *client) { told[(uintptr_t)client]++; }
#define CLIENT(n) ((void *)(uintptr_t)(n))
static mbuf_t frame(size_t n, uint8_t first) { mbuf_t m; NEED(mbuf_gethdr(0, 0, &m) == 0); for (size_t i = 0; i < n && i < 2048; i++) m->data[i] = (uint8_t)(first + i); m->length = m->whole = n; return m; }
int main(void)
{
	const uint8_t mine[6] = { 0x3c, 1, 2, 3, 4, 5 }, other[6] = { 0x3c, 9, 9, 9, 9, 9 };
	const uint8_t none[6] = { 0 }, group[6] = { 1, 2, 3, 4, 5, 6 };
	char name[16] = ""; unsigned unit = 0; uint64_t id = 0x1234; void *info = CLIENT(3);

	NEED(b2l_user_ethernet_address(mine, 6) && !b2l_user_ethernet_address(none, 6) && !b2l_user_ethernet_address(group, 6) && !b2l_user_ethernet_address(mine, 5) && !b2l_user_ethernet_address(NULL, 6));
	NEED(b2l_ueth_mtu(0) == 1500 && b2l_ueth_mtu(1000) == 1000 && b2l_ueth_mtu(9000) == 1500 && b2l_ueth_mtu(3) == 576);
	no_control = 1; NEED(b2l_ueth_make(CLIENT(1), mine, 0, name, sizeof(name), &unit) == -1); no_control = 0;
	no_interface = 1; NEED(b2l_ueth_make(CLIENT(1), mine, 0, name, sizeof(name), &unit) == -1); no_interface = 0;
	NEED(b2l_ueth_make(CLIENT(1), mine, 0, name, sizeof(name), &unit) == 0 && !strcmp(name, "en2") && unit == 2 && registered == 1 && bpfs == 1 && made[0].attached);
	NEED(made[0].mtu == 1500 && !memcmp(made[0].address, mine, 6) && !strcmp(made_id[0], "b2l-user-ethernet-0") && made_of.subfamily == IFNET_SUBFAMILY_BLUETOOTH && !b2l_ueth_enabled(0));
	uint64_t nothing = 0; NEED(ctl.ctl_setopt(&ctl, 1, NULL, 12, &nothing, 8) == ENOENT);        /* its number is not known yet */
	b2l_ueth_known(0, id);
	/* the socket: somebody else's, a wrong number, a wrong option, then ours, and only one */
	NEED(ctl.ctl_connect(&ctl, NULL, &info) == 0 && info == NULL);
	pid = 200; NEED(ctl.ctl_setopt(&ctl, 1, NULL, 12, &id, 8) == ENOENT); pid = 100;
	uint64_t wrong = id + 1; NEED(ctl.ctl_setopt(&ctl, 1, NULL, 12, &wrong, 8) == ENOENT); wrong = 0; NEED(ctl.ctl_setopt(&ctl, 1, NULL, 12, &wrong, 8) == ENOENT);
	NEED(ctl.ctl_setopt(&ctl, 1, NULL, 11, &id, 8) == EINVAL && ctl.ctl_setopt(&ctl, 1, NULL, 12, &id, 4) == EINVAL && ctl.ctl_setopt(&ctl, 1, NULL, 12, NULL, 8) == EINVAL);
	NEED(ctl.ctl_setopt(&ctl, 1, NULL, 12, &id, 8) == 0 && ctl.ctl_setopt(&ctl, 2, NULL, 12, &id, 8) == ENOENT);
	/* nothing goes through before the link is up, and nothing is kept */
	NEED(made_of.output(&made[0], frame(60, 1)) == 0 && read_by[1] == 0 && alive() == 0 && tapped == 0 && lost_said == 1);
	NEED(ctl.ctl_send(&ctl, 1, NULL, frame(60, 1), 0) == 0 && heard_in == 0 && alive() == 0);
	b2l_ueth_link(0, 1); b2l_ueth_link(0, 1); NEED(events == 1 && last_event == KEV_DL_LINK_ON);
	struct ifmediareq64 q; memset(&q, 0, sizeof(q)); NEED(made_of.ioctl(&made[0], SIOCGIFMEDIA64, &q) == 0 && q.m.ifm_status == 3 && q.m.ifm_count == 1);
	NEED(made_of.ioctl(&made[0], SIOCSIFADDR, NULL) == 0 && b2l_ueth_enabled(0) && made_of.ioctl(&made[0], SIOCSIFFLAGS, NULL) == 0 && told[1] == 1 && (made[0].flags & IFF_RUNNING));
	/* both ways, the shortest and the longest */
	for (size_t n = 14; n <= 1514; n += 100) {
		NEED(made_of.output(&made[0], frame(n, 7)) == 0 && last_out_length == n && last_out[13] == 20 && alive() == 0);
		NEED(ctl.ctl_send(&ctl, 1, NULL, frame(n, 9), 0) == 0 && last_length == n && last_from == &made[0] && last_in[0] == 9 && last_in[n - 1] == (uint8_t)(9 + n - 1) && alive() == 0);
	}
	NEED(read_by[1] == 16 && heard_in == 16 && tapped == 32);
	for (int bad = 0; bad < 2; bad++) { const size_t n = bad ? 1515 : 13; NEED(made_of.output(&made[0], frame(n, 1)) == 0 && ctl.ctl_send(&ctl, 1, NULL, frame(n, 1), 0) == 0 && read_by[1] == 16 && heard_in == 16 && alive() == 0); }
	full = 1; NEED(made_of.output(&made[0], frame(60, 1)) == 0 && alive() == 0); full = 0;
	mbuf_t m = frame(60, 1); for (no_room = 1; no_room <= 2; no_room++) { NEED(ctl.ctl_send(&ctl, 1, NULL, m, 0) == 0 && heard_in == 16 && alive() == 0); no_room = 0 * no_room + no_room; int k = no_room; no_room = 0; m = frame(60, 1); no_room = k; } no_room = 0; mbuf_freem(m);
	NEED(ctl.ctl_send(&ctl, 5, NULL, frame(60, 1), 0) == 0 && heard_in == 16 && alive() == 0);         /* a socket that is nobody's */
	struct ifreq r; r.ifr_mtu = 1501; NEED(made_of.ioctl(&made[0], SIOCSIFMTU, &r) == EINVAL); r.ifr_mtu = 1000; NEED(made_of.ioctl(&made[0], SIOCSIFMTU, &r) == 0 && made[0].mtu == 1000);
	NEED(made_of.output(&made[0], frame(1015, 1)) == 0 && read_by[1] == 16 && made_of.ioctl(&made[0], 77, NULL) == EOPNOTSUPP);
	/* a second program: a place of its own, not the first one's frames; a third has none */
	pid = 300; NEED(b2l_ueth_make(CLIENT(2), other, 1000, name, sizeof(name), &unit) == 1 && !strcmp(name, "en3") && registered == 1 && made[1].mtu == 1000 && !strcmp(made_id[1], "b2l-user-ethernet-1"));
	b2l_ueth_known(1, id + 7); wrong = id + 7; NEED(ctl.ctl_setopt(&ctl, 3, NULL, 12, &wrong, 8) == 0); b2l_ueth_link(1, 1);
	NEED(made_of.output(&made[1], frame(60, 1)) == 0 && read_by[3] == 1 && read_by[1] == 16 && b2l_ueth_make(CLIENT(3), other, 0, name, sizeof(name), &unit) == -1);
	/* the first one's socket ends, then it: down, nothing more goes, and nobody is told any more */
	NEED(ctl.ctl_disconnect(&ctl, 1, NULL) == 0 && made_of.output(&made[0], frame(60, 1)) == 0 && read_by[1] == 16 && alive() == 0);
	events = 0; b2l_ueth_leave(0); NEED(events == 1 && last_event == KEV_DL_LINK_OFF && !b2l_ueth_enabled(0) && !(made[0].flags & IFF_RUNNING));
	const unsigned before = told[1]; NEED(made_of.ioctl(&made[0], SIOCSIFFLAGS, NULL) == 0 && told[1] == before);
	/* whoever comes next gets the same interface, with an address of its own, and has to say again whose socket it is */
	pid = 400; NEED(b2l_ueth_make(CLIENT(3), other, 0, name, sizeof(name), &unit) == 0 && !strcmp(name, "en2") && interfaces == 2 && !memcmp(made[0].address, other, 6) && made[0].mtu == 1500);
	b2l_ueth_link(0, 1); NEED(made_of.output(&made[0], frame(60, 1)) == 0 && read_by[1] == 16 && ctl.ctl_setopt(&ctl, 4, NULL, 12, &id, 8) == ENOENT);
	b2l_ueth_known(0, id + 9); wrong = id + 9; NEED(ctl.ctl_setopt(&ctl, 4, NULL, 12, &wrong, 8) == 0 && made_of.output(&made[0], frame(60, 1)) == 0 && read_by[4] == 1);
	NEED(alive() == 0 && held == 0);
	return right();
}
"""
BROKEN = [
    ("rules", "p[i].pid == pid && ", ""), ("rules", "p[i].id == id && ", ""), ("rules", " && p[i].unit == 0) {\n\t\t\tp[i].unit", ") {\n\t\t\tp[i].unit"), ("rules", "p->unit != 0 && p->link", "p->unit != 0"),
    ("rules", "bytes >= B2L_UETH_HEADER && ", ""), ("rules", "(size_t)mtu + B2L_UETH_HEADER", "(size_t)mtu + 18"), ("rules", "(a[0] & 1) == 0 && ", ""), ("rules", "id != 0 && unit != 0 && i < places", "unit != 0 && i < places"),
    ("glue", "\t\tifnet_stat_increment_out(ifp, 0, 0, 1);\n\t\tmbuf_freem(packet);\n", "\t\tifnet_stat_increment_out(ifp, 0, 0, 1);\n"),
    ("glue", "\tmbuf_freem(message);\n\tmbuf_setlen(", "\tmbuf_setlen("), ("glue", "\tmbuf_freem(message);\n\treturn 0;", "\treturn 0;"), ("glue", "\t\tmbuf_freem(packet);\n\t\tgoto lost;", "\t\tgoto lost;"),
    ("glue", "\tif (changed) {\n", "\tif (true) {\n"), ("glue", "\t\tb2l_ueth[place].unit = 0;\n", ""), ("glue", "\t\tb2l_ueth_link(place, 0);\n", ""),
    ("glue", "\tifnet_set_lladdr(b2l_ueth_ifp[place], address, ETHER_ADDR_LEN);\n", ""), ("glue", "if (b2l_ueth_ifp[place] == NULL && (", "if (("),
    ("glue", "\tuniqueid[sizeof(uniqueid) - 2] = (char)('0' + place);\n", ""), ("glue", "\t\tifnet_set_flags(ifp, 0, IFF_UP | IFF_RUNNING);\n", ""),
]


def run(rules, glue):
    with tempfile.TemporaryDirectory() as d:
        d = Path(d)
        (d / "sys").mkdir()
        (d / "sys/kern_control.h").write_text("")
        (d / "b2l_user_ethernet.h").write_text(rules, encoding="utf-8")
        (d / "b2l_user_ethernet_if.h").write_text(glue, encoding="utf-8")
        (d / "t.c").write_text(SRC, encoding="utf-8")
        subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-unused-function", "-Wno-unused-variable", "-Wno-missing-field-initializers", "-I", str(d),
                        str(d / "t.c"), "-o", str(d / "t")], check=True)
        return subprocess.run([str(d / "t")], capture_output=True, text=True, errors="replace", timeout=20)


r = run(RULES, GLUE)
assert r.returncode == 0 and "ok" in r.stdout, r.stdout + (r.stderr or "")
for where, old, new in BROKEN:
    text = {"rules": RULES, "glue": GLUE}[where]
    assert text.count(old) == 1, (text.count(old), old)
    r = run(RULES.replace(old, new) if where == "rules" else RULES, GLUE.replace(old, new) if where == "glue" else GLUE)
    assert r.returncode != 0, f"not noticed: {old!r}"
# round 177: IOKit's library looks for the interface the moment method 0 has answered; what registerService() leaves to another thread is not
# found then, and bluetoothd gives it up. Both entries are matched on the caller's thread, the answer comes after.
# Round 179: and an entry has no number before it is attached (IORegistryEntry::attachToParent gives it one), which publish() does: the number the
# socket is known by is written down between the two. (This test asked for the opposite until boot 197.)
def at_once(service, registry):
    make = service[service.index("IOUserEthernetResourceUserClient::make("):service.index("IOUserEthernetResourceUserClient::externalMethod(")]
    calls = [line for line in make.splitlines() if "publish(controller, " in line or "publish(interface, " in line]
    publish = registry[registry.index("\npublish(IOService * service"):registry.index("\nsetNumber(")]
    return (len(calls) == 2 and all("kIOServiceSynchronous)" in line for line in calls) and "service->registerService(how);" in publish and
            make.count("getRegistryEntryID()") == 2 and
            make.index(calls[1]) < make.index("b2l_ueth_known(fPlace, interface->getRegistryEntryID());") < make.index("args->scalarOutput[0] ="))


REGISTRY = (ROOT / "xnu-overlay/iokit/Kernel/arm/B2LNetRegistry.cpp").read_text(encoding="utf-8")
assert at_once(SERVICE, REGISTRY)
for old in ('"IOUserEthernetController", kIOServiceSynchronous', '"IOUserEthernetInterface", kIOServiceSynchronous'):
    assert SERVICE.count(old) == 1 and not at_once(SERVICE.replace(old, old.split(",")[0]), REGISTRY), old
assert not at_once(SERVICE, REGISTRY.replace("registerService(how)", "registerService()"))
KNOWN = "b2l_ueth_known(fPlace, interface->getRegistryEntryID());\n"
EARLY = SERVICE.replace(KNOWN, "").replace("\t\t\tif (publish(interface, ", "\t\t\t" + KNOWN + "\t\t\tif (publish(interface, ")
assert SERVICE.count(KNOWN) == 1 and EARLY.count(KNOWN) == 1 and not at_once(EARLY, REGISTRY)
# the service: who may, one interface a client, its end; and that both sides are there
assert SERVICE.index("copyClientEntitlement(owner, B2L_UETH_MAY)") < SERVICE.index("if (!allowed || !IOUserClient::initWithTask(")
assert "fPlace >= 0 ? kIOReturnBusy : make(args)" in SERVICE and SERVICE.count("b2l_ueth_leave(place);") == 1
stop = SERVICE[SERVICE.index("IOUserEthernetResourceUserClient::stop("):SERVICE.index("IOUserEthernetResourceUserClient::free(")]
assert "\tleave();\n" in stop and "releaseNotificationPort" not in stop
assert "MACH64_SEND_TIMEOUT, MACH_MSG_TIMEOUT_NONE" in SERVICE
assert NET.index("b2l_net_link_event(ifnet_t ifp") < NET.index('#include "b2l_user_ethernet_if.h"') < NET.index("\nb2l_net_attach(const uint8_t address[6])\n")
print(f"test_user_ethernet: whose, both ways, and gone without a trace; {len(BROKEN)} broken variants noticed: PASS")

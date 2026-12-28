/*
 * SPDX-License-Identifier: APSL-2.0
 *
 * S10 port, round 110: en0, the Wi-Fi link as a network interface for iOS.
 *
 * Adapted from Scion's drivers/net/hakios.net.c (github.com/Scion-Project/scion-kernel, APSL-2.0, "Claudius for
 * Scion"), for the same XNU (12377): the interface is made through the kernel's interface KPI, as bsd/net/if_fake.c
 * makes its "feth": family Ethernet, the stock Ethernet framing and demultiplexing, an output function for frames
 * from the stack, and a call that passes received frames up. Darwin's user space finds it through the registry
 * objects of iokit/Kernel/arm/B2LNetRegistry.cpp (adapted from Scion's drivers/wifi/hakios.wlan.cpp).
 *
 * The link is osfmk/arm64/b2l_wifi_diag.c, mode 25: its service loop, one kernel thread, is the only code that
 * touches the chip. Once the 4-way handshake is done and the keys are in, it calls b2l_net_attach (once) and
 * b2l_net_link; then b2l_net_input for every frame the network sends, and b2l_net_dequeue for the frames the stack
 * queued here. The stack's output only copies a frame into a queue of 64, so the stack never waits on the chip.
 *
 * Mode 25 shows it to iOS as wired Ethernet: configd names it and gives it a network service with DHCP, and the
 * system can route through it. Round 111, mode 26 (b2l_net_attach_wireless): en0 is a Wi-Fi interface (subfamily
 * Wi-Fi, registry entries under an IO80211Controller), made as soon as the radio is up with its link down, and
 * Apple80211's ioctls (SIOCGA80211/SIOCSA80211, from wifid) go to b2l_hakios_apple80211.c.
 *
 * Logged: counts, and of each link's first frames what kind they are (b2l_net_trace.h). No address (hardware, IPv4
 * or IPv6), no network name, no host name, ever.
 */
#include <kern/clock.h>
#include <kern/locks.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <net/bpf.h>
#include <net/ethernet.h>
#include <net/if.h>
#include <net/if_ether.h>
#include <net/if_media.h>
#include <net/if_types.h>
#include <net/if_var.h>
#include <net/kpi_interface.h>
#include <netinet/in.h>
#include <pexpert/pexpert.h>
#include <sys/kern_event.h>
#include <sys/kpi_mbuf.h>
#include <sys/proc.h>
#include <sys/proc_internal.h>
#include <sys/random.h>
#include <sys/signalvar.h>
#include <sys/socket.h>
#include <sys/sockio.h>
#include <sys/systm.h>

#include "b2l_awdl.h"
#include "b2l_net_kinds.h"
#include "b2l_net_trace.h"

extern void B2LNetRegistryStart(const char *name, const uint8_t *address, int wireless);
extern void B2LNetRegistryVirtual(const char *name, const char *prefix, const char *role, const uint8_t *address, unsigned mtu);
extern errno_t hakios_apple80211_ioctl(u_long command, void *data);
extern errno_t b2l_awdl_apple80211(u_long command, void *data);
/* Round 135: the long lines go straight into the port's log, 640 characters each at most. Through printf a line ends
 * at 255: the report of en0's counts had always lost its end there (boot 138: "... addresses: IPv4 1, IPv6", and the
 * next record glued to it), and the counts by kind, with their lists of ports, would have lost the TCP ones. */
extern void b2l_diag_record(const char *format, ...) __attribute__((format(printf, 1, 2)));

#define B2L_SIOCSA80211         0x802869c8u     /* _IOW('i', 200, struct apple80211req) */
#define B2L_SIOCGA80211         0xc02869c9u     /* _IOWR('i', 201, struct apple80211req) */

int b2l_net_attach(const uint8_t address[6]);
int b2l_net_attach_wireless(const uint8_t address[6]);
void b2l_net_link(int up);
void b2l_net_input(const uint8_t *frame, unsigned length);
unsigned b2l_net_dequeue(uint8_t *frame, unsigned room);
unsigned b2l_net_waiting(void);
extern void b2l_wake_pin_kick(unsigned pin);                    /* iokit/Kernel/arm/B2LWakePins.h */
void b2l_net_report(void);

#define B2L_NET_FRAME_MAX       (ETHER_HDR_LEN + ETHERMTU)      /* 1514: no VLAN tag, no jumbo frame */
/* Round 117 (boot 116): 64 filled while a video came in (500,000 frames in two minutes) and 29,907 of the
 * phone's frames, TCP acknowledgements mostly, were dropped here; 256 holds such bursts (390 KB). */
/* Round 136 (boot 139): 256 filled again. While 565 MB came in within a minute the radio's thread took about 630
 * frames a second from here and the stack gave it about 930: 18,212 of the phone's frames were dropped in that
 * minute, and whatever else the phone meant to send then went with them. 1024 (1.5 MB) holds a second of that;
 * why the thread takes so few is counted there now (b2l_wifi_diag.c, "sending:"), and here what a drop was for. */
#define B2L_NET_QUEUE           1024u

static LCK_GRP_DECLARE(b2l_net_lck_grp, "b2l-net");
static LCK_MTX_DECLARE(b2l_net_lock, &b2l_net_lck_grp);

static ifnet_t b2l_net_ifp;
static int b2l_net_up;
static int b2l_net_wireless;            /* mode 26: en0 is shown as Wi-Fi and answers Apple80211 */

/* Frames from the stack, waiting for the service thread. Under b2l_net_lock. */
static uint8_t b2l_net_frames[B2L_NET_QUEUE][B2L_NET_FRAME_MAX];
static uint16_t b2l_net_lengths[B2L_NET_QUEUE];
static unsigned b2l_net_head, b2l_net_count;
/* Round 136: why a frame was dropped (the link down, the queue full, or its size or its copy), and the most that waited. */
static uint64_t b2l_net_drop_down, b2l_net_drop_full, b2l_net_drop_other;
static unsigned b2l_net_deepest;

/* What went through, by kind. Counted when a frame is queued (out) or handed up (in). */
static struct b2l_net_counts {
	uint64_t frames, bytes, dropped;
	uint32_t arp, ipv4, ipv6, other, dhcp, dns, tcp_open;
} b2l_net_out, b2l_net_in;

/* Round 135 (b2l_net_kinds.h): the frames of the link that is up, or of the last one, by kind: whom they are for,
 * mDNS, connections opened, accepted and refused, the ports meant. They start again when a link comes up, so a
 * report made at a link's end is that link's own. */
static struct b2l_net_kinds b2l_net_kinds_out, b2l_net_kinds_in;
static unsigned b2l_net_links;

/*
 * Round 135, after boot 138 (b2l_net_trace.h): the first frames of each link, each as a few words, a handful to a
 * line: "B2L NET: link 2 frames: 0.412< one 4 UDP 67>68 DHCP offer 342b; 0.431> all ARP ask (about itself) 42b".
 * The number is the seconds since the link came up; "<" came in, ">" went out. Of each link the first
 * B2L_NET_TRACE_FIRST frames of each direction, and after those the notable ones (a connection asked for, accepted
 * or refused, "cannot be reached") up to B2L_NET_TRACE_LATER; of a whole boot B2L_NET_TRACE_BOOT at most. The car's
 * link of boot 138 was 70 frames in all. Boot argument b2l_net_trace=0: none.
 */
#define B2L_NET_TRACE_FIRST     160u
#define B2L_NET_TRACE_LATER     64u
#define B2L_NET_TRACE_BOOT      1600u
#define B2L_NET_TRACE_LINE      512u    /* a line of the log is 640 at most */
static LCK_MTX_DECLARE(b2l_net_trace_lock, &b2l_net_lck_grp);     /* one says at a time; taken before b2l_net_lock */
static char b2l_net_trace_line[B2L_NET_TRACE_LINE];               /* under b2l_net_lock, as the counts below */
static char b2l_net_trace_said[B2L_NET_TRACE_LINE];               /* under b2l_net_trace_lock */
static unsigned b2l_net_trace_used, b2l_net_trace_first[2], b2l_net_trace_later, b2l_net_trace_boot;
static uint64_t b2l_net_trace_since;
static int b2l_net_trace_on = 1;

/* With b2l_net_lock held: a frame of the link that is up. 1 when the line is long enough to be said. */
static int
b2l_net_trace_note(const uint8_t *frame, size_t length, int out)
{
	char words[B2L_NET_TRACE_WORDS];
	uint64_t now = 0, ns = 0;

	if (!b2l_net_trace_on || b2l_net_trace_boot >= B2L_NET_TRACE_BOOT ||
	    (b2l_net_trace_first[out] >= B2L_NET_TRACE_FIRST && b2l_net_trace_later >= B2L_NET_TRACE_LATER)) {
		return 0;
	}
	const unsigned notable = b2l_net_trace(frame, length, words, sizeof(words));
	if (b2l_net_trace_first[out] < B2L_NET_TRACE_FIRST) {
		b2l_net_trace_first[out]++;
	} else if (notable & B2L_NET_TRACE_NOTABLE) {
		b2l_net_trace_later++;
	} else {
		return 0;
	}
	b2l_net_trace_boot++;
	clock_get_uptime(&now);
	absolutetime_to_nanoseconds(now - b2l_net_trace_since, &ns);
	const unsigned ms = (unsigned)(ns / 1000000u);
	const int w = snprintf(b2l_net_trace_line + b2l_net_trace_used, sizeof(b2l_net_trace_line) - b2l_net_trace_used,
	    "%s%u.%03u%c %s", b2l_net_trace_used ? "; " : "", ms / 1000u, ms % 1000u, out ? '>' : '<', words);
	if (w > 0) {
		b2l_net_trace_used += (unsigned)w;
		if (b2l_net_trace_used >= sizeof(b2l_net_trace_line)) {
			b2l_net_trace_used = sizeof(b2l_net_trace_line) - 1;
		}
	}
	/* (room left for one more frame's words and its time, or the line is said) */
	return b2l_net_trace_used + B2L_NET_TRACE_WORDS + 24 > sizeof(b2l_net_trace_line);
}

/* Say the frames that wait in the line. Never with b2l_net_lock held. */
static void
b2l_net_trace_say(void)
{
	unsigned link;

	lck_mtx_lock(&b2l_net_trace_lock);
	lck_mtx_lock(&b2l_net_lock);
	memcpy(b2l_net_trace_said, b2l_net_trace_line, sizeof(b2l_net_trace_said));
	b2l_net_trace_line[0] = 0;
	b2l_net_trace_used = 0;
	link = b2l_net_links;
	lck_mtx_unlock(&b2l_net_lock);
	if (b2l_net_trace_said[0] != 0) {
		b2l_diag_record("B2L NET: link %u frames: %s\n", link, b2l_net_trace_said);
	}
	lck_mtx_unlock(&b2l_net_trace_lock);
}

/*
 * Count a frame by kind: ARP, IPv4, IPv6 or other; among IPv4 frames, DHCP (UDP 68 to 67 out, 67 to 68 in), DNS
 * (UDP to port 53 out, from it in) and, going out, TCP connections opened (SYN without ACK). Only the kind is kept.
 */
static void
b2l_net_tally(struct b2l_net_counts *c, const uint8_t *frame, size_t length, int out)
{
	c->frames++;
	c->bytes += length;
	if (length < ETHER_HDR_LEN + 20) {
		c->other++;
		return;
	}
	const unsigned type = (unsigned)(frame[12] << 8 | frame[13]);
	const uint8_t *ip = frame + ETHER_HDR_LEN;
	if (type == ETHERTYPE_ARP) {
		c->arp++;
	} else if (type == ETHERTYPE_IPV6) {
		c->ipv6++;
	} else if (type != ETHERTYPE_IP) {
		c->other++;
	} else {
		c->ipv4++;
		const size_t ihl = 4u * (ip[0] & 15u);
		if (ihl < 20 || ETHER_HDR_LEN + ihl + 20 > length) {
			return;
		}
		const uint8_t *l4 = ip + ihl;
		const unsigned from = (unsigned)(l4[0] << 8 | l4[1]), to = (unsigned)(l4[2] << 8 | l4[3]);
		if (ip[9] == IPPROTO_UDP) {
			if ((out && from == 68 && to == 67) || (!out && from == 67 && to == 68)) {
				c->dhcp++;
			} else if ((out && to == 53) || (!out && from == 53)) {
				c->dns++;
			}
		} else if (ip[9] == IPPROTO_TCP && out && (l4[13] & 0x12u) == 0x02u) {
			c->tcp_open++;
		}
	}
}

/*
 * Output callback: a frame from the stack, an mbuf chain that starts with the Ethernet header. It is copied into the
 * queue for the service thread, or dropped when the link is down or the queue is full, and freed here either way.
 */
static errno_t
b2l_net_output(ifnet_t ifp, mbuf_t packet)
{
	const size_t length = mbuf_pkthdr_len(packet);
	int queued = 0, say = 0;

	if (b2l_net_up) {
		bpf_tap_out(ifp, DLT_EN10MB, packet, NULL, 0);
	}
	lck_mtx_lock(&b2l_net_lock);
	if (b2l_net_up && length >= ETHER_HDR_LEN && length <= B2L_NET_FRAME_MAX && b2l_net_count < B2L_NET_QUEUE) {
		const unsigned slot = (b2l_net_head + b2l_net_count) % B2L_NET_QUEUE;
		if (mbuf_copydata(packet, 0, length, b2l_net_frames[slot]) == 0) {
			b2l_net_lengths[slot] = (uint16_t)length;
			b2l_net_count++;
			b2l_net_tally(&b2l_net_out, b2l_net_frames[slot], length, 1);
			b2l_net_kind(&b2l_net_kinds_out, b2l_net_frames[slot], length);
			say = b2l_net_trace_note(b2l_net_frames[slot], length, 1);
			queued = 1;
			if (b2l_net_count > b2l_net_deepest) {
				b2l_net_deepest = b2l_net_count;
			}
		}
	}
	if (!queued) {
		b2l_net_out.dropped++;
		if (!b2l_net_up) {
			b2l_net_drop_down++;
		} else if (b2l_net_count >= B2L_NET_QUEUE) {
			b2l_net_drop_full++;
		} else {
			b2l_net_drop_other++;
		}
	}
	lck_mtx_unlock(&b2l_net_lock);
	if (say) {
		b2l_net_trace_say();
	}
	if (queued) {
		b2l_wake_pin_kick(7);           /* round 171: the radio's chip may be asleep, and its thread with it */
		ifnet_stat_increment_out(ifp, 1, (uint32_t)length, 0);
	} else {
		ifnet_stat_increment_out(ifp, 0, 0, 1);
	}
	mbuf_freem(packet);
	return 0;
}

/* How many frames wait for the network. */
unsigned
b2l_net_waiting(void)
{
	lck_mtx_lock(&b2l_net_lock);
	const unsigned waiting = b2l_net_count;
	lck_mtx_unlock(&b2l_net_lock);
	return waiting;
}

/* The next frame for the network, copied into `frame`: its length, or 0 when none waits. */
unsigned
b2l_net_dequeue(uint8_t *frame, unsigned room)
{
	unsigned length = 0;

	lck_mtx_lock(&b2l_net_lock);
	if (b2l_net_count != 0) {
		length = b2l_net_lengths[b2l_net_head];
		if (length <= room) {
			memcpy(frame, b2l_net_frames[b2l_net_head], length);
		} else {
			length = 0;             /* cannot happen: room is a whole frame */
		}
		b2l_net_head = (b2l_net_head + 1) % B2L_NET_QUEUE;
		b2l_net_count--;
	}
	lck_mtx_unlock(&b2l_net_lock);
	return length;
}

/*
 * A frame from the network, passed up to the stack. It is copied into one mbuf with a cluster (2048 bytes, more than
 * a frame), so the header and what follows are always in one piece: from mbuf_allocpacket the first mbuf can be empty,
 * and stepping over the header then goes wrong (seen by ios-pipa 0076 and malthiscode/ios-b1lte B1L-0185).
 */
void
b2l_net_input(const uint8_t *frame, unsigned length)
{
	struct ifnet_stat_increment_param stats = { .packets_in = 1, .bytes_in = length };
	mbuf_t packet = NULL;
	char *header;

	if (b2l_net_ifp == NULL || !b2l_net_up) {
		return;
	}
	if (length < ETHER_HDR_LEN || length > B2L_NET_FRAME_MAX ||
	    mbuf_gethdr(MBUF_DONTWAIT, MBUF_TYPE_DATA, &packet) != 0) {
		b2l_net_in.dropped++;
		return;
	}
	if (mbuf_mclget(MBUF_DONTWAIT, MBUF_TYPE_DATA, &packet) != 0 || !(mbuf_flags(packet) & MBUF_EXT) ||
	    mbuf_maxlen(packet) < length) {
		mbuf_freem(packet);
		b2l_net_in.dropped++;
		return;
	}
	memcpy(mbuf_data(packet), frame, length);
	mbuf_setlen(packet, length);
	mbuf_pkthdr_setlen(packet, length);
	b2l_net_tally(&b2l_net_in, frame, length, 0);
	b2l_net_kind(&b2l_net_kinds_in, frame, length);
	lck_mtx_lock(&b2l_net_lock);
	const int say = b2l_net_up && b2l_net_trace_note(frame, length, 0);
	lck_mtx_unlock(&b2l_net_lock);
	if (say) {
		b2l_net_trace_say();
	}
	/* As Ethernet drivers do before ifnet_input: note the header, then step over it. */
	header = mbuf_data(packet);
	mbuf_pkthdr_setrcvif(packet, b2l_net_ifp);
	mbuf_pkthdr_setheader(packet, header);
	mbuf_pkthdr_adjustlen(packet, -ETHER_HDR_LEN);
	mbuf_setdata(packet, header + ETHER_HDR_LEN, length - ETHER_HDR_LEN);
	bpf_tap_in(b2l_net_ifp, DLT_EN10MB, packet, header, ETHER_HDR_LEN);
	ifnet_input(b2l_net_ifp, packet, &stats);
}

/*
 * Round 115. geod loads its resource manifest once, when it starts, which is before Wi-Fi has an address; it fails
 * and is not tried again, so Maps and Weather get instant failures all day. Once the interface has its first IPv4
 * address the running geod is ended, and launchd starts it again when someone asks for it, with the network there.
 * As malthiscode/ios-b1lte does (B1L-0210, its drivers/wifi/b2l_hakios_net.c, APSL 2.0). Boot argument
 * b2l_geod_restart=0 leaves it alone.
 */
static int
b2l_net_end_geod(proc_t p, __unused void *arg)
{
	if (strncmp(proc_best_name(p), "geod", sizeof("geod")) == 0) {
		printf("B2L NET: first IPv4 address: geod %d ended, launchd starts it again with the network up\n", proc_pid(p));
		psignal(p, SIGKILL);
	}
	return PROC_RETURNED;
}

/* (chosen with the list locked: no other process is waited for, b2l_sandbox.c's b2l_launchd_named) */
static int
b2l_net_is_geod(proc_t p, __unused void *arg)
{
	return strncmp(proc_best_name(p), "geod", sizeof("geod")) == 0;
}

static void
b2l_net_first_address(void)
{
	static int done;
	int on = 1;

	if (__atomic_exchange_n(&done, 1, __ATOMIC_RELAXED)) {
		return;
	}
	PE_parse_boot_argn("b2l_geod_restart", &on, sizeof(on));
	printf("B2L NET: en0 has its first IPv4 address\n");   /* that it has one, never which */
	if (on) {
		proc_iterate(PROC_ALLPROCLIST, b2l_net_end_geod, NULL, b2l_net_is_geod, NULL);
	}
}

static errno_t
b2l_net_ioctl(ifnet_t ifp, u_long command, void *data)
{
	const int media[] = { (b2l_net_wireless ? IFM_IEEE80211 : IFM_ETHER) | IFM_AUTO };     /* mode 26: Wi-Fi media */
	struct ifreq *request = data;
	struct ifmediareq *media_request = data;
	user_addr_t list;
	errno_t error = 0;

	switch (command) {
	case SIOCSIFADDR:
		ifnet_set_flags(ifp, IFF_UP, IFF_UP);
		if (b2l_net_wireless && data != NULL && ifaddr_address_family((ifaddr_t)data) == AF_INET) {
			struct sockaddr_in in4;
			bzero(&in4, sizeof(in4));
			/* 169.254/16 is what iOS gives itself when DHCP got no answer: not yet a network */
			if (ifaddr_address((ifaddr_t)data, (struct sockaddr *)&in4, sizeof(in4)) == 0 &&
			    !IN_LINKLOCAL(ntohl(in4.sin_addr.s_addr))) {
				b2l_net_first_address();
			}
		}
		break;
	case SIOCSIFFLAGS:
		/* IFF_RUNNING follows IFF_UP. The link's state is reported through the media status instead. */
		ifnet_set_flags(ifp, (ifnet_flags(ifp) & IFF_UP) ? IFF_RUNNING : 0, IFF_RUNNING);
		break;
	case SIOCGIFMEDIA32:
	case SIOCGIFMEDIA64:
		/* Media status for configd: IFM_ACTIVE follows the link. */
		list = command == SIOCGIFMEDIA64 ? ((struct ifmediareq64 *)media_request)->ifmu_ulist :
		    CAST_USER_ADDR_T(((struct ifmediareq32 *)media_request)->ifmu_ulist);
		media_request->ifm_active = media_request->ifm_current = media[0];
		media_request->ifm_mask = 0;
		media_request->ifm_status = IFM_AVALID | (b2l_net_up ? IFM_ACTIVE : 0);
		if (list != USER_ADDR_NULL && media_request->ifm_count > 0) {
			error = copyout(media, list, sizeof(media));
		}
		media_request->ifm_count = 1;
		break;
	case SIOCGIFDEVMTU:
		request->ifr_devmtu.ifdm_current = ifnet_mtu(ifp);
		request->ifr_devmtu.ifdm_max = ETHERMTU;
		request->ifr_devmtu.ifdm_min = IF_MINMTU;
		break;
	case SIOCSIFMTU:
		error = request->ifr_mtu > ETHERMTU || request->ifr_mtu < IF_MINMTU ? EINVAL :
		    ifnet_set_mtu(ifp, request->ifr_mtu);
		break;
	case SIOCADDMULTI:
	case SIOCDELMULTI:
		break;                  /* nothing to program: the chip passes all multicast ("allmulti") */
	default:
		if (b2l_net_wireless && (command == B2L_SIOCSA80211 || command == B2L_SIOCGA80211)) {
			error = hakios_apple80211_ioctl(command, data);
		} else {
			error = EOPNOTSUPP;
		}
		break;
	}
	return error;
}

/* A kernel network event (link on or off) for en0. configd listens for these. */
static void
b2l_net_link_event(ifnet_t ifp, uint32_t code)
{
	_Alignas(struct kern_event_msg) char message[sizeof(struct kern_event_msg) + sizeof(struct net_event_data)] = { 0 };
	struct kern_event_msg *header = (struct kern_event_msg *)message;
	struct net_event_data *about = (struct net_event_data *)(header + 1);

	header->total_size = sizeof(message);
	header->vendor_code = KEV_VENDOR_APPLE;
	header->kev_class = KEV_NETWORK_CLASS;
	header->kev_subclass = KEV_DL_SUBCLASS;
	header->event_code = code;
	about->if_family = ifnet_family(ifp);
	about->if_unit = ifnet_unit(ifp);
	strlcpy(about->if_name, ifnet_name(ifp), IFNAMSIZ);
	ifnet_event(ifp, header);
}

void
b2l_net_link(int up)
{
	if (b2l_net_ifp == NULL || !up == !b2l_net_up) {
		return;
	}
	b2l_net_trace_say();            /* what waits is the link's that was: said under its number */
	lck_mtx_lock(&b2l_net_lock);
	b2l_net_up = up != 0;
	if (!up) {
		b2l_net_out.dropped += b2l_net_count;   /* what waited goes nowhere */
		b2l_net_drop_down += b2l_net_count;
		b2l_net_head = b2l_net_count = 0;
	} else {
		/* round 135: this link's own counts by kind */
		bzero(&b2l_net_kinds_out, sizeof(b2l_net_kinds_out));
		bzero(&b2l_net_kinds_in, sizeof(b2l_net_kinds_in));
		b2l_net_links++;
		/* and its own first frames, timed from now */
		PE_parse_boot_argn("b2l_net_trace", &b2l_net_trace_on, sizeof(b2l_net_trace_on));
		b2l_net_trace_first[0] = b2l_net_trace_first[1] = b2l_net_trace_later = 0;
		clock_get_uptime(&b2l_net_trace_since);
	}
	lck_mtx_unlock(&b2l_net_lock);
	uint64_t now, ns;
	clock_get_uptime(&now);
	absolutetime_to_nanoseconds(now, &ns);
	const unsigned ms = (unsigned)(ns / NSEC_PER_MSEC);
	printf("B2L NET: en0's link is %s at %u.%03u s\n", up ? "up" : "down", ms / 1000u, ms % 1000u);
	b2l_net_link_event(b2l_net_ifp, up ? KEV_DL_LINK_ON : KEV_DL_LINK_OFF);
}

/*
 * Round 144: how good the link is (b2l_wifi_signal_quality; 0: there is no link, -1: not known), told to XNU, which
 * tells configd, dasd and whoever listens when it changes. From the radio's thread, with no lock held.
 * b2l_wifi_lqm=0: never, as before.
 */
void b2l_net_quality(int quality);
void
b2l_net_quality(int quality)
{
	static int told = -1, on = -1;
	static unsigned said;

	if (on < 0) {
		on = 1;
		PE_parse_boot_argn("b2l_wifi_lqm", &on, sizeof(on));
	}
	if (b2l_net_ifp == NULL || on == 0 || quality == told) {
		return;
	}
	const errno_t error = ifnet_set_link_quality(b2l_net_ifp, quality == 0 ? IFNET_LQM_THRESH_OFF :
	    quality < 0 ? IFNET_LQM_THRESH_UNKNOWN : quality);
	if (error == 0) {
		told = quality;
	}
	if (said < 40 || error != 0) {
		said++;
		printf("B2L NET: en0's quality for iOS's scheduler: %d (100 good, 50 poor, 20 just enough, 0 no link)%s\n",
		    quality, error == 0 ? "" : ", not taken");
	}
}

/* ---- awdl0 (round 171, b2l_awdl.h) ------------------------------------------------------------------------ */

/* Nothing is sent: the link does not exist. */
static errno_t
b2l_awdl_output(__unused ifnet_t ifp, mbuf_t packet)
{
	mbuf_freem_list(packet);
	return ENETDOWN;
}

static errno_t
b2l_awdl_ioctl(ifnet_t ifp, u_long command, void *data)
{
	const int media[] = { IFM_IEEE80211 | IFM_AUTO };
	struct ifreq *request = data;
	struct ifmediareq *media_request = data;
	user_addr_t list;

	switch (command) {
	case SIOCSIFFLAGS:
		/* down it stays, and who asked is told */
		if ((ifnet_flags(ifp) & (IFF_UP | IFF_RUNNING)) != 0) {
			ifnet_set_flags(ifp, 0, IFF_UP | IFF_RUNNING);
			return ENETDOWN;
		}
		return 0;
	case SIOCGIFMEDIA32:
	case SIOCGIFMEDIA64:
		list = command == SIOCGIFMEDIA64 ? ((struct ifmediareq64 *)media_request)->ifmu_ulist :
		    CAST_USER_ADDR_T(((struct ifmediareq32 *)media_request)->ifmu_ulist);
		media_request->ifm_active = media_request->ifm_current = media[0];
		media_request->ifm_mask = 0;
		media_request->ifm_status = IFM_AVALID;         /* known, and not active */
		if (list != USER_ADDR_NULL && media_request->ifm_count > 0 && copyout(media, list, sizeof(media)) != 0) {
			return EFAULT;
		}
		media_request->ifm_count = 1;
		return 0;
	case SIOCGIFDEVMTU:
		request->ifr_devmtu.ifdm_current = request->ifr_devmtu.ifdm_max = ifnet_mtu(ifp);
		request->ifr_devmtu.ifdm_min = IF_MINMTU;
		return 0;
	case SIOCADDMULTI:
	case SIOCDELMULTI:
		return 0;
	default:
		return command == B2L_SIOCSA80211 || command == B2L_SIOCGA80211 ? b2l_awdl_apple80211(command, data) : EOPNOTSUPP;
	}
}

/* Once, behind en0. Nothing depends on it: when it cannot be made the phone is as it was. */
static void
b2l_awdl_attach(void)
{
	static const char uniqueid[] = "b2l-wifi-awdl0";
	struct ifnet_init_eparams init = {
		.ver = IFNET_INIT_CURRENT_VERSION,
		.len = sizeof(init),
		.flags = IFNET_INIT_LEGACY | IFNET_INIT_NX_NOAUTO,
		.uniqueid = uniqueid,
		.uniqueid_len = sizeof(uniqueid) - 1,
		.name = "awdl",
		.unit = 0,
		.softc = NULL,
		.family = IFNET_FAMILY_ETHERNET,
		.subfamily = IFNET_SUBFAMILY_WIFI,
		.type = IFT_ETHER,
		.output = b2l_awdl_output,
		.demux = ether_demux,
		.add_proto = ether_add_proto,
		.del_proto = ether_del_proto,
		.check_multi = ether_check_multi,
		.framer_extended = ether_frameout_extended,
		.ioctl = b2l_awdl_ioctl,
		.broadcast_addr = etherbroadcastaddr,
		.broadcast_len = ETHER_ADDR_LEN,
	};
	uint8_t address[ETHER_ADDR_LEN];
	ifnet_t ifp = NULL;
	errno_t error;
	int on = 1;

	PE_parse_boot_argn("b2l_awdl", &on, sizeof(on));
	if (on == 0) {
		printf("B2L NET: no awdl0 (b2l_awdl=0)\n");
		return;
	}
	if ((error = ifnet_allocate_extended(&init, &ifp)) != 0) {
		printf("B2L NET: awdl0 cannot be made: error %d\n", error);
		return;
	}
	ifnet_set_capabilities_enabled(ifp, 0, -1);
	ifnet_set_addrlen(ifp, ETHER_ADDR_LEN);
	ifnet_set_mtu(ifp, B2L_AWDL_MTU);
	ifnet_set_flags(ifp, IFF_BROADCAST | IFF_MULTICAST | IFF_SIMPLEX, 0xffff);
	ifnet_set_hdrlen(ifp, ETHER_HDR_LEN);
	ifnet_set_offload(ifp, 0);
	if ((error = ifnet_attach(ifp, NULL)) != 0) {
		printf("B2L NET: awdl0 cannot be attached: error %d\n", error);
		ifnet_release(ifp);
		return;
	}
	read_random(address, sizeof(address));
	b2l_awdl_address(address);
	ifnet_set_lladdr(ifp, address, ETHER_ADDR_LEN);
	/* what it is, for XNU and for whoever asks: never routed through, and for those of iOS's own programs that may */
	error = ifnet_set_eflags(ifp, IFEF_AWDL | IFEF_AWDL_RESTRICTED, IFEF_AWDL | IFEF_AWDL_RESTRICTED);
	printf("B2L NET: awdl0 attached: iOS finds it, and that it is down (the radio's firmware does not know Apple's protocol)%s\n",
	    error == 0 ? "" : "; its kind was not taken");
	B2LNetRegistryVirtual(B2L_AWDL_NAME, "awdl", "AirLink", address, B2L_AWDL_MTU);
}

/* en0, once: 0 when it is there (now or from before), -1 when it cannot be made. */
int
b2l_net_attach(const uint8_t address[6])
{
	static const char uniqueid[] = "b2l-wifi-en0";
	struct ifnet_init_eparams init = {
		.ver = IFNET_INIT_CURRENT_VERSION,
		.len = sizeof(init),
		/*
		 * Legacy model: every frame goes straight to b2l_net_output(). No Skywalk nexus is made for the
		 * interface; only sockets use it.
		 */
		.flags = IFNET_INIT_LEGACY | IFNET_INIT_NX_NOAUTO,
		.uniqueid = uniqueid,
		.uniqueid_len = sizeof(uniqueid) - 1,
		.name = "en",
		.unit = 0,
		.softc = NULL,
		.family = IFNET_FAMILY_ETHERNET,
		.subfamily = IFNET_SUBFAMILY_ANY,      /* IFNET_SUBFAMILY_WIFI below, for mode 26 */
		.type = IFT_ETHER,
		.output = b2l_net_output,
		.demux = ether_demux,
		.add_proto = ether_add_proto,
		.del_proto = ether_del_proto,
		.check_multi = ether_check_multi,
		.framer_extended = ether_frameout_extended,
		.ioctl = b2l_net_ioctl,
		.broadcast_addr = etherbroadcastaddr,
		.broadcast_len = ETHER_ADDR_LEN,
	};
	ifnet_t ifp = NULL;
	errno_t error;

	if (b2l_net_ifp != NULL) {
		return 0;
	}
	if (b2l_net_wireless) {
		init.subfamily = IFNET_SUBFAMILY_WIFI;
	}
	error = ifnet_allocate_extended(&init, &ifp);
	if (error != 0) {
		printf("B2L NET: en0 cannot be made: error %d\n", error);
		return -1;
	}
	ifnet_set_capabilities_enabled(ifp, 0, -1);
	ifnet_set_addrlen(ifp, ETHER_ADDR_LEN);
	ifnet_set_baudrate(ifp, 100 * 1000 * 1000);
	ifnet_set_mtu(ifp, ETHERMTU);
	ifnet_set_flags(ifp, IFF_BROADCAST | IFF_MULTICAST | IFF_SIMPLEX, 0xffff);
	ifnet_set_hdrlen(ifp, ETHER_HDR_LEN);
	ifnet_set_offload(ifp, 0);
	error = ifnet_attach(ifp, NULL);
	if (error != 0) {
		printf("B2L NET: en0 cannot be attached: error %d\n", error);
		ifnet_release(ifp);
		return -1;
	}
	ifnet_set_lladdr(ifp, address, ETHER_ADDR_LEN);
	/*
	 * Round 114: iOS's DHCP client (configd's IPConfiguration) sends and receives through BPF, so without this en0
	 * could never be given an IPv4 address.
	 */
	bpfattach(ifp, DLT_EN10MB, ETHER_HDR_LEN);
	b2l_net_ifp = ifp;
	/* The hardware address is not logged. The registry objects are given the name and the address. */
	printf("B2L NET: en0 attached (the Wi-Fi link, shown as %s), link down\n", b2l_net_wireless ? "Wi-Fi" :
	    "wired Ethernet");
	B2LNetRegistryStart("en0", address, b2l_net_wireless);
	if (b2l_net_wireless) {
		b2l_awdl_attach();
	}
	return 0;
}

/* Mode 26: en0 as a Wi-Fi interface, before any network is joined (wifid needs it to power the radio and scan). */
int
b2l_net_attach_wireless(const uint8_t address[6])
{
	if (b2l_net_ifp == NULL) {
		b2l_net_wireless = 1;
	}
	return b2l_net_attach(address);
}

static unsigned
b2l_net_addresses(sa_family_t family)
{
	ifaddr_t *list = NULL;
	unsigned n = 0;

	if (b2l_net_ifp != NULL && ifnet_get_address_list_family(b2l_net_ifp, &list, family) == 0 && list != NULL) {
		while (list[n] != NULL) {
			n++;
		}
		ifnet_free_address_list(list);
	}
	return n;
}

/* Round 164: en0's first IPv4 address, for the radio's filter in the dark (b2l_wifi_sleep.h). 0: it has none. */
int
b2l_net_address4(uint8_t ip[4])
{
	ifaddr_t *list = NULL;
	struct sockaddr_in at = {};
	int has = 0;

	if (b2l_net_ifp != NULL && ifnet_get_address_list_family(b2l_net_ifp, &list, AF_INET) == 0 && list != NULL) {
		if (list[0] != NULL && ifaddr_address(list[0], (struct sockaddr *)&at, sizeof(at)) == 0 && at.sin_family == AF_INET &&
		    at.sin_addr.s_addr != 0) {
			memcpy(ip, &at.sin_addr.s_addr, 4);
			has = 1;
		}
		ifnet_free_address_list(list);
	}
	return has;
}

/* en0's counts so far, and how many addresses it has (never which). */
void
b2l_net_report(void)
{
	struct b2l_net_counts out, in;
	uint64_t drop_down, drop_full, drop_other;
	unsigned deepest;
	static struct b2l_net_kinds kinds[2];   /* (only the radio's thread reports) */
	static char opened[2][96], udp[2][96];
	static unsigned told_link, told;
	unsigned links;
	int up;

	if (b2l_net_ifp == NULL) {
		return;
	}
	b2l_net_trace_say();            /* a line that is not full does not wait past a report */
	lck_mtx_lock(&b2l_net_lock);
	out = b2l_net_out;
	in = b2l_net_in;
	kinds[0] = b2l_net_kinds_in;
	kinds[1] = b2l_net_kinds_out;
	links = b2l_net_links;
	up = b2l_net_up;
	drop_down = b2l_net_drop_down;
	drop_full = b2l_net_drop_full;
	drop_other = b2l_net_drop_other;
	deepest = b2l_net_deepest;
	lck_mtx_unlock(&b2l_net_lock);
	/* Round 135: the link's own frames by kind, what came first. "Opened": a connection asked for (TCP SYN);
	 * "accepted": the yes to one (SYN with ACK); "refused": a reset. So a car that asks for the phone's CarPlay
	 * port shows as "in: ... opened 1 (to ports 49153 x1)" and the phone's answer as "out: ... accepted 1" or
	 * "refused 1". */
	if (told_link != links) {
		told_link = links;
		told = 0;
	}
	told++;
	/* (a report a minute while a link is up: its first five, then every tenth; and always the one at its end) */
	for (unsigned d = 0; d < 2 && (!up || told <= 5 || told % 10 == 0); d++) {
		const struct b2l_net_kinds *k = &kinds[d];
		b2l_net_ports_text(k->opened_to, k->opened_to_more, opened[d], sizeof(opened[d]));
		b2l_net_ports_text(k->udp_to, k->udp_to_more, udp[d], sizeof(udp[d]));
		b2l_diag_record("B2L NET: link %u, %s: for one station %u, for everyone %u, for groups %u; UDP %u (mDNS %u; to ports%s); "
		    "TCP %u (opened %u, to ports%s; accepted %u, refused %u); ICMP %u, IGMP %u, later pieces %u\n", links,
		    d ? "out" : "in", k->alone, k->everyone, k->groups, k->udp, k->mdns, udp[d], k->tcp, k->tcp_opened,
		    opened[d], k->tcp_accepted, k->tcp_refused, k->icmp, k->igmp, k->pieces);
	}
	b2l_diag_record("B2L NET: en0 link %s; out %llu frames (%llu bytes, %llu dropped: ARP %u, IPv4 %u, IPv6 %u, other %u; "
	    "DHCP %u, DNS %u, TCP opened %u); in %llu frames (%llu bytes, %llu dropped: ARP %u, IPv4 %u, IPv6 %u, "
	    "other %u; DHCP %u, DNS %u); addresses: IPv4 %u, IPv6 %u (none logged)\n", b2l_net_up ? "up" : "down",
	    out.frames, out.bytes, out.dropped, out.arp, out.ipv4, out.ipv6, out.other, out.dhcp, out.dns, out.tcp_open,
	    in.frames, in.bytes, in.dropped, in.arp, in.ipv4, in.ipv6, in.other, in.dhcp, in.dns,
	    b2l_net_addresses(AF_INET), b2l_net_addresses(AF_INET6));
	if (out.dropped != 0) {         /* round 136 */
		b2l_diag_record("B2L NET: en0 out drops: %llu with the link down, %llu with the queue full, %llu for their size or "
		    "copy; the queue holds %u, the most that waited %u\n", drop_down, drop_full, drop_other, B2L_NET_QUEUE,
		    deepest);
	}
}
